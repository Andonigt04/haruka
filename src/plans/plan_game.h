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
 *    the nearest (d = 0) keeps its laid walls as PIECES in `<that>.glb.pieces` (MeshOptions::pieces): the game bakes
 *    them without their buried faces (haruka-cpp Game/Construction/PieceBake.h), in the `.glb`'s materials;
 *  - `objects.json`: ORDINARY WORLD OBJECTS, a scene's `objects` array (a game scene brings it with one entry,
 *    `{"include": ".../objects.json"}`). The game knows no plans: everything a plan means is decided here, on the
 *    planet of the game scene (GameExportOptions::planetCenter):
 *      · every placement (nested references flattened) a `Model` at its place in the world, turned (`orientation`),
 *        scaled, with its levels of detail (`lod`: files and radius; which level is drawn is the engine's) and its collision mesh
 *        (`components.collider`); a door leaf turns about its hinge instead (`components.hinge`);
 *      · the plan's ZONES OF THE TERRAIN (outlines with `data.ground`, plan_mesh `isTerrainZone`) as `TerrainPad`
 *        objects (convex pieces of ≤ 8 corners, the ground inside, a slope outside), in plan order;
 *      · every building on the ground stands on that ground (the zones' blend at its footprint, the median) and levels
 *        it under itself: a `TerrainPad` of its footprint `kFloorAboveGroundM` below its floor.
 *    Paths inside it are relative to it.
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
#include "plans/plan_geometry.h"   // convexHull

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


/// The ground rules of the export (the same numbers the game used when it laid plans itself).
constexpr double kFloorAboveGroundM = 0.10;   ///< a building's floor over the ground levelled under it (no z-fighting)
constexpr double kMinMarginM = 4.0;           ///< least slope of a terrain shape (m)
constexpr double kSlopeRun = 1.5;             ///< metres of slope per metre of drop
constexpr const char* kObjectsFile = "objects.json";

struct GameExportOptions {
    std::function<const Plan*(const std::string& absPath)> resolver;   ///< loads referenced plans
    std::string geoRoot;              ///< the georeferenced plan that contains this one (absolute): required
    bool   havePlanet = false;        ///< `planetCenter` set (required: the objects have world positions)
    double planetCenter[3] = { 0.0, 0.0, 0.0 };   ///< where the game scene's planet is (`findScenePlanet`)
    double planetRadiusM = 0.0;       ///< its radius (0 = the georeferenced plan's `radius_m`)
    std::vector<int> lods{ 0, 1, 2 }; ///< the details written (MeshOptions::detail), nearest first
    int  collisionLod = 1;            ///< the detail whose mesh is the collision mesh (if written; else the coarsest)
    bool visibleOnly = true;
};

struct GameExportResult {
    bool ok = false;
    std::string error;
    int models = 0;                   ///< distinct models
    int placements = 0;
    int objects = 0;                  ///< models placed as objects (the site is not)
    int hinges = 0;                   ///< of them, doors (turning about a hinge)
    int terrainShapes = 0;            ///< `TerrainPad` objects (zones' pieces + buildings' footprints)
    int roads = 0;                    ///< `Road` objects (lines with `data.road`: the game's road system builds them)
    int siteTiles = 0;                ///< the site's walls as placed tiles (their models are shared: same tile, same model)
    int files = 0;
    int terrainZones = 0;             ///< outlines that shape the game's terrain
    size_t triangles[3] = { 0, 0, 0 };   ///< of the whole export as placed, per LOD 0..2
    double originWorld[3] = { 0.0, 0.0, 0.0 };   ///< the plan's 0,0 in the world, on its ground
    GeoAnchor geo;
};

/// The planet of a game project's scenes (`<projectRoot>/scenes/*.scene`): the object with a `surface` whose radius
/// (its scale) is nearest `radiusM`. False (with `error`) if there is none.
bool findScenePlanet(const std::string& projectRoot, double radiusM, double center[3], double& planetRadiusM, std::string* error = nullptr);
/// The game project that holds `path` (the first folder up with a `scenes` folder), or empty.
std::string findProjectRoot(const std::string& path);
/// Sets `o.planetCenter`/`planetRadiusM` from the game project holding `outDir` (its planet of the radius of
/// `o.geoRoot`, read through `o.resolver`). False (with `error`) if it cannot.
bool setScenePlanet(GameExportOptions& o, const std::string& outDir, std::string* error = nullptr);

/// Exports `plan` (saved at `planPath`) for a game into `outDir`.
GameExportResult exportForGame(const Plan& plan, const std::string& planPath, const std::string& outDir, const GameExportOptions& opt);

} // namespace plans
