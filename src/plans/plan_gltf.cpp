#include "plans/plan_gltf.h"

#include "plans/plan_geometry.h"
#include "plans/plan_library.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

namespace plans {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {
constexpr double kPi = 3.14159265358979323846;

// Plan (x east, y north, z up) → glTF (y up, −z north).
void toGltf(const Vec3& p, float out[3]) { out[0] = (float)p.x; out[1] = (float)p.z; out[2] = (float)-p.y; }

double srgbToLinear(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }

bool readFile(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

struct Bin {
    std::vector<uint8_t> data;
    json views = json::array();
    size_t add(const void* p, size_t n, int target = 0) {
        while (data.size() % 4) data.push_back(0);
        const size_t off = data.size();
        data.insert(data.end(), (const uint8_t*)p, (const uint8_t*)p + n);
        json v = { { "buffer", 0 }, { "byteOffset", off }, { "byteLength", n } };
        if (target) v["target"] = target;
        views.push_back(v);
        return views.size() - 1;
    }
};
} // namespace

std::vector<uint8_t> writeGlb(const std::vector<Mesh>& meshes, const std::vector<GlbNode>& nodesIn, std::string* error,
                              std::map<std::string, int>* materialIndexOut) {
    Bin bin;
    json accessors = json::array(), jmeshes = json::array(), materials = json::array(), images = json::array(), textures = json::array();
    std::map<std::string, int> materialIndex;   // mesh material key → glTF material
    std::map<std::string, int> imageIndex;      // texture file → glTF texture

    auto material = [&](const Mesh& m, const std::string& key) -> int {
        if (auto it = materialIndex.find(key); it != materialIndex.end()) return it->second;
        MeshMaterial mm;
        if (auto it = m.materials.find(key); it != m.materials.end()) mm = it->second;
        json mat = { { "name", mm.name } };
        json pbr = { { "metallicFactor", 0.0 }, { "roughnessFactor", 0.9 } };
        const double r = ((mm.color >> 16) & 0xFF) / 255.0, g = ((mm.color >> 8) & 0xFF) / 255.0, b = (mm.color & 0xFF) / 255.0;
        pbr["baseColorFactor"] = { srgbToLinear(r), srgbToLinear(g), srgbToLinear(b), 1.0 };
        if (!mm.texture.empty()) {
            int tex = -1;
            if (auto it = imageIndex.find(mm.texture); it != imageIndex.end()) tex = it->second;
            else {
                std::vector<uint8_t> png;
                if (readFile(mm.texture, png) && png.size() > 8) {
                    const size_t view = bin.add(png.data(), png.size());
                    images.push_back({ { "bufferView", view }, { "mimeType", "image/png" }, { "name", fs::path(mm.texture).stem().string() } });
                    textures.push_back({ { "sampler", 0 }, { "source", images.size() - 1 } });
                    tex = (int)textures.size() - 1;
                }
                imageIndex[mm.texture] = tex;
            }
            if (tex >= 0) { pbr["baseColorTexture"] = { { "index", tex } }; pbr["baseColorFactor"] = { 1.0, 1.0, 1.0, 1.0 }; }
        }
        mat["pbrMetallicRoughness"] = pbr;
        materials.push_back(mat);
        return materialIndex[key] = (int)materials.size() - 1;
    };

    for (const Mesh& m : meshes) {
        json prims = json::array();
        for (const MeshPart& p : m.parts) {
            if (p.idx.empty() || p.pos.empty()) continue;
            const size_t nv = p.pos.size();
            std::vector<float> pos(nv * 3), nrm(nv * 3), uv(nv * 2);
            float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
            for (size_t i = 0; i < nv; ++i) {
                toGltf(p.pos[i], &pos[i * 3]);
                toGltf(i < p.nrm.size() ? p.nrm[i] : Vec3{ 0, 0, 1 }, &nrm[i * 3]);
                for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], pos[i * 3 + k]); hi[k] = std::max(hi[k], pos[i * 3 + k]); }
                const Vec2 t = i < p.uv.size() ? p.uv[i] : Vec2{};
                uv[i * 2] = (float)t.x; uv[i * 2 + 1] = (float)-t.y;   // glTF's v goes down the image: up the wall = up the image
            }
            const size_t vp = bin.add(pos.data(), pos.size() * 4, 34962), vn = bin.add(nrm.data(), nrm.size() * 4, 34962);
            const size_t vt = bin.add(uv.data(), uv.size() * 4, 34962), vi = bin.add(p.idx.data(), p.idx.size() * 4, 34963);
            accessors.push_back({ { "bufferView", vp }, { "componentType", 5126 }, { "count", nv }, { "type", "VEC3" },
                                  { "min", { lo[0], lo[1], lo[2] } }, { "max", { hi[0], hi[1], hi[2] } } });
            const size_t ap = accessors.size() - 1;
            accessors.push_back({ { "bufferView", vn }, { "componentType", 5126 }, { "count", nv }, { "type", "VEC3" } });
            const size_t an = accessors.size() - 1;
            accessors.push_back({ { "bufferView", vt }, { "componentType", 5126 }, { "count", nv }, { "type", "VEC2" } });
            const size_t at = accessors.size() - 1;
            accessors.push_back({ { "bufferView", vi }, { "componentType", 5125 }, { "count", p.idx.size() }, { "type", "SCALAR" } });
            const size_t ai = accessors.size() - 1;
            prims.push_back({ { "attributes", { { "POSITION", ap }, { "NORMAL", an }, { "TEXCOORD_0", at } } }, { "indices", ai },
                              { "material", material(m, p.key) }, { "mode", 4 } });
        }
        // The pieces' materials: the game draws the baked pieces in these. A material no primitive uses is DROPPED by
        // importers (Assimp: the indices after it shift), so each gets a primitive of one zero-area triangle.
        std::set<std::string> used;
        for (const MeshPart& p : m.parts) if (!p.idx.empty() && !p.pos.empty()) used.insert(p.key);
        for (const MeshPiece& pc : m.pieces) {
            if (pc.a.empty() || !used.insert(pc.key).second) continue;
            float pos[9], nrm[9] = { 0, 1, 0, 0, 1, 0, 0, 1, 0 }, uv[6] = { 0, 0, 0, 0, 0, 0 };
            toGltf(pc.a[0], pos);
            for (int k = 3; k < 9; ++k) pos[k] = pos[k % 3];
            const uint32_t idx[3] = { 0, 1, 2 };
            const size_t vp = bin.add(pos, sizeof pos, 34962), vn = bin.add(nrm, sizeof nrm, 34962), vt = bin.add(uv, sizeof uv, 34962), vi = bin.add(idx, sizeof idx, 34963);
            accessors.push_back({ { "bufferView", vp }, { "componentType", 5126 }, { "count", 3 }, { "type", "VEC3" },
                                  { "min", { pos[0], pos[1], pos[2] } }, { "max", { pos[0], pos[1], pos[2] } } });
            const size_t ap = accessors.size() - 1;
            accessors.push_back({ { "bufferView", vn }, { "componentType", 5126 }, { "count", 3 }, { "type", "VEC3" } });
            accessors.push_back({ { "bufferView", vt }, { "componentType", 5126 }, { "count", 3 }, { "type", "VEC2" } });
            accessors.push_back({ { "bufferView", vi }, { "componentType", 5125 }, { "count", 3 }, { "type", "SCALAR" } });
            prims.push_back({ { "attributes", { { "POSITION", ap }, { "NORMAL", ap + 1 }, { "TEXCOORD_0", ap + 2 } } }, { "indices", ap + 3 },
                              { "material", material(m, pc.key) }, { "mode", 4 } });
        }
        jmeshes.push_back({ { "name", m.name }, { "primitives", prims } });
    }
    if (materialIndexOut) *materialIndexOut = materialIndex;

    std::vector<GlbNode> nodes = nodesIn;
    if (nodes.empty())
        for (int i = 0; i < (int)meshes.size(); ++i) nodes.push_back({ meshes[(size_t)i].name, i, {}, 0.0 });
    json jnodes = json::array(), sceneNodes = json::array();
    for (const GlbNode& n : nodes) {
        if (n.mesh < 0 || n.mesh >= (int)meshes.size()) { if (error) *error = "node with no mesh"; return {}; }
        // A mesh with no triangles has no primitives: glTF wants at least one, so such a node carries no mesh.
        json jn = { { "name", n.name } };
        if (!jmeshes[(size_t)n.mesh]["primitives"].empty()) jn["mesh"] = n.mesh;
        float t[3];
        toGltf(n.position, t);
        if (t[0] != 0 || t[1] != 0 || t[2] != 0) jn["translation"] = { t[0], t[1], t[2] };
        if (std::abs(n.rotationDeg) > 1e-12) {
            const double h = 0.5 * n.rotationDeg * kPi / 180.0;   // about +Y: the plan's counter-clockwise turn
            jn["rotation"] = { 0.0, std::sin(h), 0.0, std::cos(h) };
        }
        if (n.scale != 1.0) jn["scale"] = { n.scale, n.scale, n.scale };
        jnodes.push_back(jn);
        sceneNodes.push_back(jnodes.size() - 1);
    }

    while (bin.data.size() % 4) bin.data.push_back(0);
    json doc = { { "asset", { { "version", "2.0" }, { "generator", "Haruka plans" } } },
                 { "scene", 0 }, { "scenes", { { { "nodes", sceneNodes } } } }, { "nodes", jnodes } };
    // Meshes without primitives are invalid glTF: they are dropped and the nodes' mesh indices remapped.
    bool anyEmpty = false;
    for (const json& jm : jmeshes) if (jm["primitives"].empty()) anyEmpty = true;
    if (anyEmpty) {
        json kept = json::array();
        std::vector<int> remap(jmeshes.size(), -1);
        for (size_t i = 0; i < jmeshes.size(); ++i) if (!jmeshes[i]["primitives"].empty()) { remap[i] = (int)kept.size(); kept.push_back(jmeshes[i]); }
        for (json& jn : doc["nodes"]) if (jn.contains("mesh")) jn["mesh"] = remap[(size_t)jn["mesh"].get<int>()];
        jmeshes = kept;
    }
    if (!jmeshes.empty()) doc["meshes"] = jmeshes;
    if (!accessors.empty()) doc["accessors"] = accessors;
    if (!bin.views.empty()) doc["bufferViews"] = bin.views;
    if (!materials.empty()) doc["materials"] = materials;
    if (!images.empty()) {
        doc["images"] = images;
        doc["textures"] = textures;
        doc["samplers"] = { { { "magFilter", 9729 }, { "minFilter", 9987 }, { "wrapS", 10497 }, { "wrapT", 10497 } } };
    }
    if (!bin.data.empty()) doc["buffers"] = { { { "byteLength", bin.data.size() } } };

    std::string js = doc.dump();
    while (js.size() % 4) js.push_back(' ');
    std::vector<uint8_t> out;
    auto u32 = [&](uint32_t v) { for (int k = 0; k < 4; ++k) out.push_back((uint8_t)(v >> (8 * k))); };
    const uint32_t total = 12 + 8 + (uint32_t)js.size() + (bin.data.empty() ? 0 : 8 + (uint32_t)bin.data.size());
    u32(0x46546C67); u32(2); u32(total);
    u32((uint32_t)js.size()); u32(0x4E4F534A);
    out.insert(out.end(), js.begin(), js.end());
    if (!bin.data.empty()) {
        u32((uint32_t)bin.data.size()); u32(0x004E4942);
        out.insert(out.end(), bin.data.begin(), bin.data.end());
    }
    return out;
}

std::vector<uint8_t> writePieces(const std::vector<Mesh>& meshes, const std::map<std::string, int>& materialIndex) {
    std::vector<uint8_t> out;
    auto put = [&](const void* p, size_t n) { out.insert(out.end(), (const uint8_t*)p, (const uint8_t*)p + n); };
    auto u32 = [&](uint32_t v) { for (int k = 0; k < 4; ++k) out.push_back((uint8_t)(v >> (8 * k))); };
    auto f32 = [&](float v) { uint32_t b; std::memcpy(&b, &v, 4); u32(b); };
    std::map<std::string, uint32_t> slot;   // key → index in the file's material table
    std::vector<std::pair<int, float>> table;
    size_t n = 0;
    for (const Mesh& m : meshes)
        for (const MeshPiece& p : m.pieces) {
            if (p.a.size() < 3 || p.a.size() != p.b.size()) continue;
            ++n;
            if (slot.count(p.key)) continue;
            auto it = materialIndex.find(p.key);
            auto mt = m.materials.find(p.key);
            slot[p.key] = (uint32_t)table.size();
            table.push_back({ it == materialIndex.end() ? -1 : it->second, mt == m.materials.end() ? 1.0f : (float)mt->second.tile });
        }
    if (n == 0) return out;
    put("HKPIECE1", 8);
    u32((uint32_t)table.size());
    for (const auto& t : table) { u32((uint32_t)t.first); f32(t.second); }
    u32((uint32_t)n);
    for (const Mesh& m : meshes)
        for (const MeshPiece& p : m.pieces) {
            if (p.a.size() < 3 || p.a.size() != p.b.size()) continue;
            u32(slot[p.key]);
            u32((uint32_t)p.a.size());
            for (const auto* cap : { &p.a, &p.b })
                for (const Vec3& v : *cap) { float g[3]; toGltf(v, g); f32(g[0]); f32(g[1]); f32(g[2]); }
        }
    return out;
}

bool writeGlbFile(const std::string& path, const std::vector<Mesh>& meshes, const std::vector<GlbNode>& nodes, std::string* error) {
    std::map<std::string, int> matIndex;
    const std::vector<uint8_t> glb = writeGlb(meshes, nodes, error, &matIndex);
    if (glb.empty()) return false;
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    {
        std::ofstream f(path, std::ios::binary);
        if (!f) { if (error) *error = "cannot write " + path; return false; }
        f.write((const char*)glb.data(), (std::streamsize)glb.size());
        if (!f) { if (error) *error = "cannot write " + path; return false; }
    }
    const std::string pp = path + ".pieces";
    bool any = false;
    for (const Mesh& m : meshes) any = any || !m.pieces.empty();
    if (!any) { fs::remove(pp, ec); return true; }
    if (!nodes.empty()) { if (error) *error = "pieces need each mesh at its origin (no nodes)"; return false; }
    const std::vector<uint8_t> pc = writePieces(meshes, matIndex);
    std::ofstream f(pp, std::ios::binary);
    if (!f) { if (error) *error = "cannot write " + pp; return false; }
    f.write((const char*)pc.data(), (std::streamsize)pc.size());
    return (bool)f;
}

bool readGlb(const std::vector<uint8_t>& g, std::string& js, std::vector<uint8_t>& bin) {
    auto u32 = [&](size_t o) { uint32_t v = 0; for (int k = 0; k < 4; ++k) v |= (uint32_t)g[o + (size_t)k] << (8 * k); return v; };
    if (g.size() < 20 || u32(0) != 0x46546C67 || u32(4) != 2 || u32(8) != g.size()) return false;
    const uint32_t jl = u32(12);
    if (u32(16) != 0x4E4F534A || 20 + (size_t)jl > g.size() || jl % 4) return false;
    js.assign((const char*)g.data() + 20, jl);
    bin.clear();
    const size_t o = 20 + jl;
    if (o == g.size()) return true;
    if (o + 8 > g.size()) return false;
    const uint32_t bl = u32(o);
    if (u32(o + 4) != 0x004E4942 || o + 8 + bl != g.size() || bl % 4) return false;
    bin.assign(g.begin() + (long)o + 8, g.end());
    return true;
}

Export3DResult exportPlan3D(const Plan& plan, const std::string& planPath, const std::string& outDir, const Export3DOptions& opt) {
    Export3DResult r;
    const std::string planAbs = planPath.empty() ? std::string() : fs::absolute(planPath).lexically_normal().string();
    MeshOptions mo;
    mo.resolver = opt.resolver;
    mo.baseDir = planAbs.empty() ? fs::current_path().string() : fs::path(planAbs).parent_path().string();
    mo.planKey = planAbs.empty() ? std::string("plan") : planAbs;
    mo.visibleOnly = opt.visibleOnly;
    if (!planAbs.empty()) mo.stack = { planAbs };
    std::error_code ec;
    fs::create_directories(outDir, ec);
    if (ec) { r.error = "cannot create " + outDir + ": " + ec.message(); return r; }

    struct Tpl { std::string file; int mesh = -1; };
    std::map<std::string, Tpl> templates;    // absolute template path → its model
    std::set<std::string> usedNames;
    std::vector<Mesh> sceneMeshes;
    std::vector<GlbNode> sceneNodes;
    json objects = json::array();

    auto unique = [&](const std::string& folder, const std::string& stem) {
        std::string name = folder + "/" + stem + ".glb";
        for (int n = 2; usedNames.count(name); ++n) name = folder + "/" + stem + "_" + std::to_string(n) + ".glb";
        usedNames.insert(name);
        return name;
    };
    auto writeModel = [&](const std::string& rel, const Mesh& m) {
        std::string err;
        const std::string abs = (fs::path(outDir) / rel).string();
        if (!writeGlbFile(abs, { m }, {}, &err)) { r.error = err; return false; }
        r.files.push_back(abs);
        ++r.models;
        return true;
    };

    for (int l = 0; l < (int)plan.levels.size(); ++l) {
        const Level& L = plan.levels[(size_t)l];
        if (opt.visibleOnly && !L.visible) continue;
        if (L.isView()) continue;                  // the views make pieces (below), not objects of their own
        for (const Element& e : L.elements) {
            if (!hasGeometry(e) || isViewSection(plan, e)) continue;
            const std::string label = e.name.empty() ? std::string(kindName(e.kind)) : e.name;
            std::string model;
            Vec3 at;
            double rot = 0.0, scale = 1.0;
            int meshIndex = -1;
            std::string templateRel;
            if (e.kind == Kind::Ref) {
                const std::string abs = fs::path(resolveRefPath(mo.baseDir, e.ref)).lexically_normal().string();
                auto it = templates.find(abs);
                if (it == templates.end()) {
                    Tpl t;
                    const Plan* child = opt.resolver && abs != planAbs ? opt.resolver(abs) : nullptr;
                    if (child) {
                        MeshOptions co = mo;
                        co.baseDir = fs::path(abs).parent_path().string();
                        co.planKey = abs;
                        co.stack.push_back(abs);
                        Mesh m = planMesh(*child, co);
                        m.name = child->name.empty() ? fs::path(abs).stem().string() : child->name;
                        if (!m.empty()) {
                            t.file = unique("templates", templateFileStem(fs::path(abs).stem().string()));
                            if (!writeModel(t.file, m)) return r;
                            t.mesh = (int)sceneMeshes.size();
                            sceneMeshes.push_back(std::move(m));
                        }
                    }
                    it = templates.emplace(abs, t).first;
                }
                if (it->second.mesh < 0) { ++r.skipped; continue; }
                model = it->second.file;
                meshIndex = it->second.mesh;
                at = { e.pts[0].x, e.pts[0].y, L.elevation };
                rot = e.rotation;
                scale = refScale(e);
                templateRel = mo.baseDir.empty() ? abs : relativeRefPath(mo.baseDir, abs);
            } else {
                Mesh m = elementMesh(plan, l, e, mo);
                if (m.empty()) { ++r.skipped; continue; }
                // Its origin: the middle of its footprint, on the level floor.
                Vec3 lo, hi;
                m.bounds(lo, hi);
                at = { 0.5 * (lo.x + hi.x), 0.5 * (lo.y + hi.y), L.elevation };
                m.transform(0.0, { -at.x, -at.y, -at.z });
                m.name = label;
                model = unique("objects", "L" + std::to_string(l) + "_" + std::to_string(e.id) + "_" + templateFileStem(label));
                if (!writeModel(model, m)) return r;
                meshIndex = (int)sceneMeshes.size();
                sceneMeshes.push_back(std::move(m));
            }
            sceneNodes.push_back({ label, meshIndex, at, rot, scale });
            float t[3];
            toGltf(at, t);
            const double h = 0.5 * rot * kPi / 180.0;
            json o = { { "id", e.id }, { "name", label }, { "kind", kindName(e.kind) }, { "level", L.name }, { "model", model },
                       { "position", { t[0], t[1], t[2] } }, { "rotation", { 0.0, std::sin(h), 0.0, std::cos(h) } },
                       { "plan", { { "x", at.x }, { "y", at.y }, { "z", at.z }, { "rotationDeg", rot } } } };
            if (scale != 1.0) { o["scale"] = scale; o["plan"]["scale"] = scale; }
            if (!templateRel.empty()) o["template"] = templateRel;
            if (!e.data.empty()) o["data"] = e.data;
            objects.push_back(o);
            ++r.objects;
        }
    }

    // The pieces by views of the plan itself: each its own object, its origin under the middle of its footprint.
    for (Mesh& m : viewSolids(plan, mo)) {
        Vec3 lo, hi;
        m.bounds(lo, hi);
        const Vec3 at{ 0.5 * (lo.x + hi.x), 0.5 * (lo.y + hi.y), 0.0 };
        m.transform(0.0, { -at.x, -at.y, 0.0 });
        const std::string model = unique("objects", "V_" + templateFileStem(m.name));
        if (!writeModel(model, m)) return r;
        sceneNodes.push_back({ m.name, (int)sceneMeshes.size(), at, 0.0 });
        float t[3];
        toGltf(at, t);
        objects.push_back({ { "name", m.name }, { "kind", "piece" }, { "model", model }, { "position", { t[0], t[1], t[2] } },
                            { "rotation", { 0.0, 0.0, 0.0, 1.0 } }, { "plan", { { "x", at.x }, { "y", at.y }, { "z", 0.0 }, { "rotationDeg", 0.0 } } } });
        sceneMeshes.push_back(std::move(m));
        ++r.objects;
    }

    json scene = { { "format", "haruka-plan-scene" }, { "version", 1 }, { "plan", plan.name },
                   { "units", "m" }, { "up", "+Y" }, { "north", "-Z" }, { "objects", objects } };
    const std::string scenePath = (fs::path(outDir) / "scene.json").string();
    {
        std::ofstream f(scenePath);
        if (!f) { r.error = "cannot write " + scenePath; return r; }
        f << scene.dump(2) << "\n";
        r.files.push_back(scenePath);
    }
    if (opt.sceneGlb && !sceneNodes.empty()) {
        std::string err;
        const std::string p = (fs::path(outDir) / "scene.glb").string();
        if (!writeGlbFile(p, sceneMeshes, sceneNodes, &err)) { r.error = err; return r; }
        r.files.push_back(p);
    }
    r.ok = true;
    return r;
}

} // namespace plans
