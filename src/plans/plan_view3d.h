#pragma once
/**
 * @file plan_view3d.h
 * @brief What the plans panel's 3D view needs, without a graphics API: the plan's mesh (the same the export writes)
 *        flattened into one vertex/index buffer with a draw batch per material, and an orbiting camera.
 *
 * The panel builds the data on a worker and hands it to whoever draws (the editor that owns the panel has the GPU; see
 * PlanView3DHost in plan_panel.h). Coordinates: plan axes (x east, y north, z up), metres, moved by `origin` so that
 * floats keep their precision on a plan placed far from 0,0 (a city on a world map).
 *
 * GL- and ImGui-free (tested by haruka_plan_tests).
 */
#include "plans/plan_mesh.h"
#include "plans/plan_raster.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace plans {

struct View3DData {
    /// The triangles of one material: indices [first, first + count) of `indices`.
    struct Batch {
        uint32_t color = 0xB4B4B4;                 ///< 0xRRGGBB
        std::shared_ptr<const Image> texture;      ///< tiled by the vertices' uv (in tiles); null = plain colour
        uint32_t first = 0, count = 0;
    };
    static constexpr int kFloats = 8;              ///< per vertex: x y z (minus origin), nx ny nz, u v
    std::vector<float> vertices;
    std::vector<uint32_t> indices;
    std::vector<Batch> batches;
    Vec3 origin;                                   ///< added back to get plan coordinates
    Vec3 lo, hi;                                   ///< bounds, relative to origin (lo > hi: empty)
    bool empty() const { return indices.empty(); }
    size_t triangles() const { return indices.size() / 3; }
};

/// The mesh as one buffer, origin at the centre of its bounds. `textures` loads a material's PNG (null: plain colours).
View3DData view3DData(const Mesh& m, const TextureLookup& textures = {});

/// A camera that turns about a target: yaw from +x towards +y, pitch above the horizon (degrees), z up.
struct OrbitCamera {
    double yaw = -60.0, pitch = 30.0;
    double distance = 30.0;
    double fovDeg = 45.0;
    Vec3   target;

    /// Frames the box (relative to whatever origin the data uses) from the current direction, in an image `aspect`
    /// (width / height) wide: a tall view is fitted by its narrower, horizontal field.
    void fit(const Vec3& lo, const Vec3& hi, double aspect = 1.0);
    void orbit(double dYawDeg, double dPitchDeg);          ///< pitch kept within ±89°
    void pan(double dxPx, double dyPx, double viewportH);   ///< moves the target with the image (drag right → scene right)
    void zoom(double steps);                                ///< > 0 closer (each step 15 %)
    Vec3 eye() const;
    /// Projection × view, column-major (OpenGL), depth −1..1; near/far follow the distance.
    void viewProj(double aspect, float out[16]) const;
};

} // namespace plans
