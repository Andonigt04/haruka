#pragma once
/**
 * @file plan_roads.h
 * @brief ROADS of a plan (13-12): a Line with `data.road` (its kind: principal · secundaria · general · urbana) is a road,
 * not a wall. Its width is the line's thickness, its paving the line's material, `data.edge` another material for a band
 * along both sides (kerb setts, `data.edgeWidth` m, default 1.2) and `data.radius` caps how round its corners are turned
 * (default: as round as its segments allow).
 *
 * THE LAYOUT is designed HERE, once, and it is what the plan draws, the 3D shows and the game lays:
 *   · its AXIS: the line with every corner turned in an arc (fillet), sampled every ≤ 2 m and ≤ 2°: a ring road is a
 *     circle, not a polygon of straight runs ("curvas con losas pocos pasos de ángulo").
 *   · its PIECES in ROAD COORDINATES (s along the axis, o across it, left positive): rows of its material's unit (the
 *     long side along the road, every other row shifted half a piece), the edge bands, and the mortar BED under them.
 *     Placed by (s, o), a piece bends with the road: on a curve it is a trapezoid, the joints keep their width and nothing
 *     opens or overlaps.
 *   · its CROSSINGS: the roads are laid widest first; a later one's pieces are CUT by the bands of the earlier ones (cut
 *     stones, the bed too): two roads never lie one inside the other ("intersecciones se solapan").
 *
 * The game receives the axis (its points on the planet) and the pieces (`writeRoadPieces`, a path-pieces file): it only
 * puts them on its ground.
 */
#include "plans/plan_model.h"

#include <cstdint>
#include <string>
#include <vector>

namespace plans {

/// A Line with `data.road`: drawn and exported as a road, never as a wall.
bool isRoad(const Element& e);

/// One piece of a road, in ROAD COORDINATES (s along the axis from its start, o across it, left positive; metres).
struct RoadPiece {
    uint8_t mat = 0;            ///< index in `RoadLayout::mats`
    bool    rect = true;        ///< uncut: the rectangle [s0, s1] × [o0, o1]; cut: `poly` (convex, counter-clockwise)
    double  s0 = 0, s1 = 0, o0 = 0, o1 = 0;
    std::vector<Vec2> poly;     ///< (s, o) when cut
    double  centerS() const { return 0.5 * (s0 + s1); }
};

/// What a road's pieces are made of: 0 = the bed (mortar, flat), 1 = the field, 2 = the edge bands.
struct RoadMaterial {
    std::string id;
    uint32_t    color = 0xB4B4B4;   ///< 0xRRGGBB (sRGB, as the plan's)
    double      bottom = 0.0, top = 0.0;   ///< over the road's bed (m): a flat piece has bottom == top
};

struct RoadLayout {
    uint32_t          id = 0;              ///< the line's
    size_t            element = 0;         ///< its index in the level
    std::string       kind, name;
    double            width = 0.0;
    bool              closed = false;
    std::vector<Vec2> axis;                ///< plan coordinates; closed: the last point repeats the first
    std::vector<Vec2> normal;              ///< unit, to the left, per axis point
    std::vector<double> S;                 ///< arc length at each axis point
    std::vector<RoadMaterial> mats;        ///< empty = not laid in pieces (its material has no unit): a plain band
    std::vector<RoadPiece> pieces;         ///< sorted by `centerS`
    bool              laid = false;        ///< `pieces` computed (`layRoadPieces`)

    double length() const { return S.empty() ? 0.0 : S.back(); }
    /// The plan point at (s, o).
    Vec2 at(double s, double o) const;
    /// Axis point, unit tangent and normal at s.
    void frame(double s, Vec2& p, Vec2& t, Vec2& n) const;
    /// A piece's corners in plan coordinates (each edge split where it crosses an axis point: it follows the curve).
    std::vector<Vec2> outline(const RoadPiece& pc) const;
};

struct RoadLayoutOptions {
    double maxStepM = 2.0;      ///< axis samples at most this far apart
    double maxTurnDeg = 2.0;    ///< and at most this turn between two
    double bedPieceM = 4.0;     ///< the bed (mortar) in pieces this long
    double raise = 0.0;         ///< reserved
};

/// One road line's axis and materials (no pieces). Empty axis = not a road.
RoadLayout roadAxis(const Plan& plan, const Element& e, const RoadLayoutOptions& opt = {});
/// Its edge bands' width (`data.edgeWidth`, default 1.2 m).
double roadEdgeWidth(const Element& e);

/// The roads of a level, widest first (then in the plan's order): axes only, `pieces` empty (cheap: for drawing bands).
std::vector<RoadLayout> layoutRoadAxes(const Plan& plan, const Level& level, const RoadLayoutOptions& opt = {});
/// Lays road `index` (its pieces, cut by the bands of roads[0 .. index-1]).
void layRoadPieces(std::vector<RoadLayout>& roads, size_t index, const Plan& plan, const RoadLayoutOptions& opt = {});
/// Both: every road laid.
std::vector<RoadLayout> layoutRoads(const Plan& plan, const Level& level, const RoadLayoutOptions& opt = {});

/// The filleted axis of a polyline (exposed for tests): `closed` repeats the first point at the end.
std::vector<Vec2> filletAxis(const std::vector<Vec2>& pts, bool closed, double radiusCap, double maxStepM, double maxTurnDeg);

/**
 * @brief Writes a road's pieces as a PATH-PIECES file (the engine's `World/Paths/PathPieces.h`, little endian):
 *   "HPP1" · u32 version (1) · u32 nPath · u32 nMat · u32 nPieces
 *   nPath × f32 S (arc length of each axis point: the game's waypoints, the same count)
 *   nMat  × { f32 r, g, b (linear) · f32 bottom · f32 top · f32 variation }
 *   nPieces × { u8 mat · u8 n (0 = rectangle) · u16 0 · n == 0: f32 s0, s1, o0, o1 · else n × (f32 s, f32 o) }
 * Every length × `scale` (the export's). Sorted by s.
 */
bool writeRoadPieces(const RoadLayout& road, double scale, const std::string& path, std::string* error = nullptr);

} // namespace plans
