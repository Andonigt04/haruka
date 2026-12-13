#pragma once
/**
 * @file plan_view3d_gl.h
 * @brief The plans panel's 3D view drawn with OpenGL by the editor (the panel has no graphics API: it hands over the
 *        data and the camera, PlanView3DHost). Renders into its own multisampled framebuffer and gives back the image's
 *        texture for ImGui. Saves and restores every GL state it touches: the engine's renderer and ImGui draw in the
 *        same context and keep their own idea of what is bound.
 */
#include "plans/plan_panel.h"

#include <cstdint>
#include <map>
#include <memory>
#include <vector>

class PlanView3DGL final : public PlanView3DHost {
public:
    ~PlanView3DGL() override = default;
    void     setScene(std::shared_ptr<const plans::View3DData> data) override;
    uint64_t render(int width, int height, const float viewProj[16], const float sunDir[3]) override;
    /// Frees the GL objects; call with the context still current (before it is destroyed).
    void     shutdown();

private:
    std::shared_ptr<const plans::View3DData> pending;   ///< uploaded on the next render (the context is current there)
    bool     hasPending = false;
    unsigned prog = 0, vao = 0, vbo = 0, ebo = 0;
    unsigned msFbo = 0, msColor = 0, msDepth = 0, fbo = 0, colorTex = 0;
    int      fbW = 0, fbH = 0;
    int      locViewProj = -1, locColor = -1, locHasTex = -1, locSun = -1, locTex = -1;
    struct Batch { unsigned tex = 0; float color[3] = { 0.7f, 0.7f, 0.7f }; uint32_t first = 0, count = 0; };
    std::vector<Batch> batches;
    std::map<const plans::Image*, unsigned> textures;
    std::vector<std::shared_ptr<const plans::Image>> keepAlive;   ///< the images behind `textures` keys
    bool     ensureProgram();
    void     ensureTargets(int w, int h);
    void     upload();
    void     freeScene();
};
