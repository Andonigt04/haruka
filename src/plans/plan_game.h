#pragma once
/**
 * @file plan_game.h
 * @brief A plan exported for a GAME: every plan it references becomes ONE model (with levels of detail and a collision
 * mesh) placed as many times as it is used, and the whole is anchored on the planet through the georeferenced plan
 * that contains it (world.plan → island.plan → capital.plan).
 *
 * Output folder:
 *  - `models/<name>.lod<d>.glb` — each plan used (the exported one included, as the "site"), its OWN elements only
 *    (references are placements, not geometry), at MeshOptions::detail d (0 near … 2 far); origin = the plan's 0,0;
 *  - `settlement.json` (format "haruka-settlement" 1): `geo` (where the plan's 0,0 is on the planet), `models`
 *    (their LOD files and triangles, which LOD is the collision mesh, the footprint and heights) and `placements`
 *    (every use of every model, nested references flattened: position/turn/scale in the EXPORTED plan's axes, and
 *    `parent` = the placement it stands on, −1 for those standing on the ground).
 *
 * GEOREFERENCE. A plan is georeferenced when its `data.projection` starts with "equirectangular" and `data.radius_m`
 * is set: its x is the longitude east AS SEEN × R, its y the latitude × R (world.plan, island.plan). Plans referenced
 * from it that are not georeferenced are LOCAL: true metres, x east, y north, anchored where the reference puts their
 * 0,0, turned by the reference's rotation. Below a local plan everything composes as in 2D (move, turn, scale).
 * "East as seen" is the map's east: the game's longitude atan2(z, x) grows to the WEST, so longitude_game = −lonDeg
 * (see Survival/tools/mapa_planeta.py).
 *
 * GL- and ImGui-free (tested by haruka_plan_tests).
 */
#include "plans/plan_mesh.h"

#include <functional>
#include <string>
#include <vector>

namespace plans {

/// Where a plan's 0,0 is on the planet, and how its axes lie there.
struct GeoAnchor {
    bool   ok = false;
    double latDeg = 0.0;
    double lonDeg = 0.0;        ///< east AS SEEN (the map's); the game's longitude is −lonDeg
    double headingDeg = 0.0;    ///< the plan's +x, counter-clockwise from east (towards north)
    double scale = 1.0;         ///< real metres per plan metre (references' scales)
    double radiusM = 0.0;       ///< the planet's radius the georeferenced plan uses
    std::vector<std::string> chain;   ///< the plans from the root down to the target (absolute paths)
    std::string error;
};

/// True if `plan` is georeferenced (see above); its radius in `radiusM`.
bool isGeoreferenced(const Plan& plan, double* radiusM = nullptr);

/// The anchor of the plan at `targetAbs`, found through the references of the georeferenced `rootAbs`.
GeoAnchor findGeoAnchor(const std::string& rootAbs, const std::string& targetAbs,
                        const std::function<const Plan*(const std::string& absPath)>& resolver);

/// A local offset (metres east, north of an anchor's 0,0 — not turned) to latitude and longitude (east as seen),
/// on the sphere of the anchor's radius (exact great-circle step).
void offsetToLatLon(const GeoAnchor& a, double eastM, double northM, double& latDeg, double& lonDeg);

/// Convex hull (counter-clockwise) of points.
std::vector<Vec2> convexHull(std::vector<Vec2> pts);

struct GameExportOptions {
    std::function<const Plan*(const std::string& absPath)> resolver;   ///< loads referenced plans
    std::string geoRoot;              ///< the georeferenced plan that contains this one (absolute); empty = no `geo`
    std::vector<int> lods{ 0, 1, 2 }; ///< the details written (MeshOptions::detail), nearest first
    int  collisionLod = 1;            ///< the detail whose mesh is the collision mesh (if written; else the coarsest)
    bool visibleOnly = true;
};

struct GameExportResult {
    bool ok = false;
    std::string error;
    int models = 0;                   ///< distinct models
    int placements = 0;
    int files = 0;
    size_t triangles[3] = { 0, 0, 0 };   ///< of the whole settlement as placed, per LOD 0..2
    GeoAnchor geo;
};

/// Exports `plan` (saved at `planPath`) for a game into `outDir`.
GameExportResult exportForGame(const Plan& plan, const std::string& planPath, const std::string& outDir, const GameExportOptions& opt);

} // namespace plans
