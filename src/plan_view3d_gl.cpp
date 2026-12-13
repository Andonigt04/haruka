#include "plan_view3d_gl.h"

#include <glad/glad.h>

#include <cstdio>

namespace {

const char* kVertex = R"(#version 460 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNrm;
layout(location = 2) in vec2 aUv;
uniform mat4 uViewProj;
out vec3 vNrm;
out vec2 vUv;
void main() {
    vNrm = aNrm;
    vUv = aUv;
    gl_Position = uViewProj * vec4(aPos, 1.0);
}
)";

// Plain shading to read the shapes: the material's colour (or its texture), a sun, light from the sky above.
const char* kFragment = R"(#version 460 core
in vec3 vNrm;
in vec2 vUv;
uniform vec3 uColor;
uniform sampler2D uTex;
uniform int uHasTex;
uniform vec3 uSun;
out vec4 frag;
void main() {
    vec3 n = normalize(vNrm);
    if (!gl_FrontFacing) n = -n;
    vec3 base = uHasTex == 1 ? texture(uTex, vec2(vUv.x, -vUv.y)).rgb : uColor;   // image rows run down, v runs up
    float sun = max(dot(n, uSun), 0.0);
    float sky = 0.5 + 0.5 * n.z;
    frag = vec4(base * (0.28 + 0.27 * sky + 0.62 * sun), 1.0);
}
)";

unsigned compile(GLenum type, const char* src) {
    const GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        std::fprintf(stderr, "[plans 3D] shader: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

// The GL state this view changes, put back as it was when it is done.
struct SavedState {
    GLint program = 0, vao = 0, arrayBuffer = 0, drawFbo = 0, readFbo = 0, renderbuffer = 0, activeTex = 0, tex0 = 0, sampler0 = 0;
    GLint viewport[4] = {};
    GLfloat clear[4] = {};
    GLboolean depthTest = 0, cull = 0, blend = 0, scissor = 0, depthMask = 0, multisample = 0;
    GLint depthFunc = 0;
    SavedState() {
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &arrayBuffer);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);
        glGetIntegerv(GL_RENDERBUFFER_BINDING, &renderbuffer);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTex);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex0);
        glGetIntegerv(GL_SAMPLER_BINDING, &sampler0);
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
        depthTest = glIsEnabled(GL_DEPTH_TEST); cull = glIsEnabled(GL_CULL_FACE); blend = glIsEnabled(GL_BLEND);
        scissor = glIsEnabled(GL_SCISSOR_TEST); multisample = glIsEnabled(GL_MULTISAMPLE);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
        glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
    }
    ~SavedState() {
        auto set = [](GLenum cap, GLboolean on) { if (on) glEnable(cap); else glDisable(cap); };
        glUseProgram((GLuint)program);
        glBindVertexArray((GLuint)vao);
        glBindBuffer(GL_ARRAY_BUFFER, (GLuint)arrayBuffer);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)drawFbo);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)readFbo);
        glBindRenderbuffer(GL_RENDERBUFFER, (GLuint)renderbuffer);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, (GLuint)tex0);
        glBindSampler(0, (GLuint)sampler0);
        glActiveTexture((GLenum)activeTex);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glClearColor(clear[0], clear[1], clear[2], clear[3]);
        set(GL_DEPTH_TEST, depthTest); set(GL_CULL_FACE, cull); set(GL_BLEND, blend);
        set(GL_SCISSOR_TEST, scissor); set(GL_MULTISAMPLE, multisample);
        glDepthMask(depthMask);
        glDepthFunc((GLenum)depthFunc);
    }
};

} // namespace

void PlanView3DGL::setScene(std::shared_ptr<const plans::View3DData> data) {
    pending = std::move(data);
    hasPending = true;
}

bool PlanView3DGL::ensureProgram() {
    if (prog) return true;
    const GLuint vs = compile(GL_VERTEX_SHADER, kVertex), fs = compile(GL_FRAGMENT_SHADER, kFragment);
    if (!vs || !fs) { if (vs) glDeleteShader(vs); if (fs) glDeleteShader(fs); return false; }
    prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(prog, sizeof log, nullptr, log);
        std::fprintf(stderr, "[plans 3D] link: %s\n", log);
        glDeleteProgram(prog);
        prog = 0;
        return false;
    }
    locViewProj = glGetUniformLocation(prog, "uViewProj");
    locColor = glGetUniformLocation(prog, "uColor");
    locHasTex = glGetUniformLocation(prog, "uHasTex");
    locSun = glGetUniformLocation(prog, "uSun");
    locTex = glGetUniformLocation(prog, "uTex");
    return true;
}

void PlanView3DGL::ensureTargets(int w, int h) {
    if (fbo && w == fbW && h == fbH) return;
    if (fbo) { glDeleteFramebuffers(1, &fbo); glDeleteFramebuffers(1, &msFbo); glDeleteTextures(1, &colorTex);
               glDeleteRenderbuffers(1, &msColor); glDeleteRenderbuffers(1, &msDepth); }
    fbW = w; fbH = h;
    GLint maxSamples = 4;
    glGetIntegerv(GL_MAX_SAMPLES, &maxSamples);
    const GLsizei samples = maxSamples < 4 ? maxSamples : 4;
    glGenRenderbuffers(1, &msColor);
    glBindRenderbuffer(GL_RENDERBUFFER, msColor);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_RGBA8, w, h);
    glGenRenderbuffers(1, &msDepth);
    glBindRenderbuffer(GL_RENDERBUFFER, msDepth);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_DEPTH_COMPONENT32F, w, h);
    glGenFramebuffers(1, &msFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, msFbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, msColor);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, msDepth);
    // The resolved image ImGui draws.
    glGenTextures(1, &colorTex);
    glBindTexture(GL_TEXTURE_2D, colorTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, colorTex, 0);
}

void PlanView3DGL::freeScene() {
    if (vao) { glDeleteVertexArrays(1, &vao); vao = 0; }
    if (vbo) { glDeleteBuffers(1, &vbo); vbo = 0; }
    if (ebo) { glDeleteBuffers(1, &ebo); ebo = 0; }
    for (auto& [img, tex] : textures) glDeleteTextures(1, &tex);
    textures.clear();
    keepAlive.clear();
    batches.clear();
}

void PlanView3DGL::upload() {
    hasPending = false;
    std::shared_ptr<const plans::View3DData> d = std::move(pending);
    freeScene();
    if (!d || d->empty()) return;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(d->vertices.size() * sizeof(float)), d->vertices.data(), GL_STATIC_DRAW);
    glGenBuffers(1, &ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);   // recorded in the VAO
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(d->indices.size() * sizeof(uint32_t)), d->indices.data(), GL_STATIC_DRAW);
    const GLsizei stride = plans::View3DData::kFloats * sizeof(float);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, (void*)(3 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, (void*)(6 * sizeof(float)));
    for (const plans::View3DData::Batch& b : d->batches) {
        Batch g;
        g.first = b.first; g.count = b.count;
        g.color[0] = ((b.color >> 16) & 0xFF) / 255.0f;
        g.color[1] = ((b.color >> 8) & 0xFF) / 255.0f;
        g.color[2] = (b.color & 0xFF) / 255.0f;
        if (b.texture && !b.texture->empty()) {
            auto it = textures.find(b.texture.get());
            if (it == textures.end()) {
                GLuint t = 0;
                glGenTextures(1, &t);
                glBindTexture(GL_TEXTURE_2D, t);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, b.texture->w, b.texture->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, b.texture->rgba.data());
                glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                glGenerateMipmap(GL_TEXTURE_2D);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
                it = textures.emplace(b.texture.get(), t).first;
                keepAlive.push_back(b.texture);
            }
            g.tex = it->second;
        }
        batches.push_back(g);
    }
}

uint64_t PlanView3DGL::render(int width, int height, const float viewProj[16], const float sunDir[3]) {
    if (width < 2 || height < 2) return 0;
    SavedState saved;
    if (!ensureProgram()) return 0;
    if (hasPending) upload();
    ensureTargets(width, height);
    glBindFramebuffer(GL_FRAMEBUFFER, msFbo);
    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);   // faces of open pieces (a floor seen from below) still show
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_MULTISAMPLE);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glClearColor(0.80f, 0.84f, 0.89f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (vao && !batches.empty()) {
        glUseProgram(prog);
        glUniformMatrix4fv(locViewProj, 1, GL_FALSE, viewProj);
        glUniform3f(locSun, sunDir[0], sunDir[1], sunDir[2]);
        glUniform1i(locTex, 0);
        glActiveTexture(GL_TEXTURE0);
        glBindSampler(0, 0);
        glBindVertexArray(vao);
        for (const Batch& b : batches) {
            glUniform3f(locColor, b.color[0], b.color[1], b.color[2]);
            glUniform1i(locHasTex, b.tex ? 1 : 0);
            glBindTexture(GL_TEXTURE_2D, b.tex);
            glDrawElements(GL_TRIANGLES, (GLsizei)b.count, GL_UNSIGNED_INT, (void*)(uintptr_t)(b.first * sizeof(uint32_t)));
        }
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, msFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    return colorTex;
}

void PlanView3DGL::shutdown() {
    freeScene();
    if (prog) { glDeleteProgram(prog); prog = 0; }
    if (fbo) { glDeleteFramebuffers(1, &fbo); glDeleteFramebuffers(1, &msFbo); glDeleteTextures(1, &colorTex);
               glDeleteRenderbuffers(1, &msColor); glDeleteRenderbuffers(1, &msDepth); fbo = msFbo = colorTex = msColor = msDepth = 0; }
    pending.reset();
    hasPending = false;
}
