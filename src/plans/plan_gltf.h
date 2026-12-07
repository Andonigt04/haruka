#pragma once
/**
 * @file plan_gltf.h
 * @brief The 3D export of a plan: one `.glb` per object, one per template, and the scene that places them.
 *
 * Output folder:
 *  - `objects/L<level>_<id>_<name>.glb` — each wall, outline… of the plan, its origin at its footprint's centre on the
 *    level floor;
 *  - `templates/<name>.glb` — each referenced plan ONCE (every visible level, nested references flattened), its origin at
 *    the template's 0,0 — every placement of a template shares its model;
 *  - `scene.json` — every object: its model, where it goes and how it is turned (glTF axes, and the plan's);
 *  - `scene.glb` — everything together (one node per object, instances share the mesh), to look at it in any viewer.
 *
 * Axes: glTF is y-up, metres; the plan's x (east) → +X, the plan's y (north) → −Z, height → +Y.
 * GL- and ImGui-free (tested by haruka_plan_tests).
 */
#include "plans/plan_mesh.h"

#include <cstdint>
#include <string>
#include <vector>

namespace plans {

/// One placed mesh in a `.glb`: `mesh` indexes the meshes given, position and turn in PLAN axes (z up, degrees about z),
/// uniform scale.
struct GlbNode {
    std::string name;
    int         mesh = 0;
    Vec3        position;
    double      rotationDeg = 0.0;
    double      scale = 1.0;
};

/// A binary glTF of `meshes` placed by `nodes` (empty nodes = each mesh once at the origin). Textures are embedded.
std::vector<uint8_t> writeGlb(const std::vector<Mesh>& meshes, const std::vector<GlbNode>& nodes, std::string* error = nullptr);
bool writeGlbFile(const std::string& path, const std::vector<Mesh>& meshes, const std::vector<GlbNode>& nodes, std::string* error = nullptr);
/// Splits a `.glb` into its JSON and binary chunks (for tests and tools). False if it is not a valid glTF 2 binary.
bool readGlb(const std::vector<uint8_t>& glb, std::string& json, std::vector<uint8_t>& bin);

struct Export3DOptions {
    std::function<const Plan*(const std::string& absPath)> resolver;   ///< loads referenced plans
    bool visibleOnly = true;    ///< hidden levels are left out
    bool sceneGlb = true;       ///< also write scene.glb
};

struct Export3DResult {
    bool ok = false;
    std::string error;
    int objects = 0;            ///< placed in scene.json
    int models = 0;             ///< .glb files written for objects and templates
    int skipped = 0;            ///< elements that should give geometry but gave none (a reference that does not open…)
    std::vector<std::string> files;
};

/// Exports `plan` (saved at `planPath`: its references and textures are relative to it) into `outDir`.
Export3DResult exportPlan3D(const Plan& plan, const std::string& planPath, const std::string& outDir, const Export3DOptions& opt);

} // namespace plans
