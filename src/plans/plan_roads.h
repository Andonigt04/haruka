#pragma once
/**
 * @file plan_roads.h
 * @brief ROADS of a plan (13-12): a Line with `data.road` (its kind: principal · secundaria · general · urbana) is a road,
 * not a wall. Its width is the line's thickness, its paving the line's material, `data.edge` another material for a band
 * along both sides (kerb setts, `data.edgeWidth` m, default 1.2) and `data.radius` caps how round its corners are turned
 * (default: as round as its segments allow); `data.radii` = one radius per point ("" = that default; edited with the
 * canvas handles), `data.junctionRadius` = how round the corners where it meets an earlier road are (default half its
 * width), `data.roundabout` = a ring laid before every other road (the roads that reach it meet it in junctions).
 *
 * THE LAYOUT is designed HERE, once, and it is what the plan draws, the 3D shows and the game lays:
 *   · its AXIS: the line with every corner turned in an arc (fillet), sampled every ≤ 2 m and ≤ 2°: a ring road is a
 *     circle, not a polygon of straight runs ("curvas con losas pocos pasos de ángulo").
 *   · its PIECES in ROAD COORDINATES (s along the axis, o across it, left positive): rows of its material's unit (the
 *     long side along the road, every other row shifted half a piece), the edge bands, and the mortar BED under them.
 *     Placed by (s, o), a piece bends with the road: on a curve it is a trapezoid, the joints keep their width and nothing
 *     opens or overlaps.
 *   · its CROSSINGS: the roads are laid widest first (a roundabout's ring before all); a later one's pieces are CUT by the
 *     bands of the earlier ones (cut stones, the bed too): two roads never lie one inside the other ("intersecciones se
 *     solapan"). Its field runs on over the earlier road's kerb (the kerb opens where it enters).
 *   · its JUNCTIONS (13-12): where a later road's side meets an earlier road's side, the corner is turned in an arc of
 *     `junctionRadius` (a curb return): the later road owns it — its field rows run into the corner, its kerb follows the
 *     arc, its bed under them — and both roads' straight kerbs stop where the arc starts. Its ground (the corner's
 *     quadrilateral) goes to the game to be levelled with the road.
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
    double            kerb = 0.0;          ///< its edge bands' width (0: none)
    double            junctionRadius = 0.0;   ///< the curb returns where it meets an earlier road
    bool              roundabout = false;
    /// GROUND the game levels besides its band (its junction corners), in road coordinates (s, o), convex.
    std::vector<std::vector<Vec2>> ground;

    double fieldHalf() const { return 0.5 * width - kerb; }   ///< from the axis to where its field ends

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

/// A road's corners as they are turned (for the canvas handles): per point of the line.
struct RoadCorner {
    bool   arc = false;       ///< turned (an end, a straight point or a reversal is not)
    double radius = 0.0;      ///< the arc's
    double maxRadius = 0.0;   ///< the most its segments allow
    Vec2   mid;               ///< the arc's middle point
    Vec2   bisector;          ///< unit, from the point toward the arc's centre
    double midDistPerRadius = 0.0;   ///< |point − mid| = radius × this
};
std::vector<RoadCorner> roadCorners(const Element& e);
/// Per point: its own radius (< 0 = the road's default). Sized like `e.pts`.
std::vector<double> roadCornerRadii(const Element& e);
/// Sets point `i`'s radius (< 0: back to the default) in `data.radii`.
void setRoadCornerRadius(Element& e, size_t i, double radius);

/**
 * @brief A JUNCTION CORNER (curb return): where a later road (`minor`) meets an earlier one (`major`). Q is where their
 * field edges cross; the arc of radius `radius` about C is tangent to the major's field edge at T1 and to the minor's at
 * T2. Paved: quadrilateral(Q, T1, C, T2) minus the disc (C, radius); kerb: the disc's ring of width `kerb` inside it.
 */
struct RoadJunctionCorner {
    size_t major = 0, minor = 0;   ///< indices in the roads vector
    Vec2   Q, T1, T2, C;
    double radius = 0.0, kerb = 0.0;
    int    kerbMat = -1;           ///< the major's kerb is used when the minor has none: index in the minor's `mats`
};
/// Every junction corner among `roads` (laid order: the major is always the earlier).
std::vector<RoadJunctionCorner> roadJunctions(const std::vector<RoadLayout>& roads);
/// Its paved outline (Q → T1 → the arc → T2), plan coordinates; and its kerb's (the ring part), each a closed polygon.
std::vector<Vec2> junctionField(const RoadJunctionCorner& j, double maxTurnDeg = 3.0);
std::vector<Vec2> junctionKerb(const RoadJunctionCorner& j, double maxTurnDeg = 3.0);

/// A ROUNDABOUT's ring: a closed road whose turned axis is the circle of `radius` about `center` (`sides` points).
std::vector<Vec2> roundaboutPoints(const Vec2& center, double radius, int sides = 16);

/// The roads of a level, roundabouts first, then widest first (then in the plan's order): axes only, `pieces` empty
/// (cheap: for drawing bands).
std::vector<RoadLayout> layoutRoadAxes(const Plan& plan, const Level& level, const RoadLayoutOptions& opt = {});
/// Lays road `index`: its pieces cut by the bands of roads[0 .. index-1], its kerb opened where later roads enter, its
/// junction corners (it owns those where it is the minor), and its `ground`. Needs every road's AXIS only.
void layRoadPieces(std::vector<RoadLayout>& roads, size_t index, const Plan& plan, const RoadLayoutOptions& opt = {});
/// The same with the junctions already found (`roadJunctions(roads)`: once for every road).
void layRoadPieces(std::vector<RoadLayout>& roads, size_t index, const Plan& plan, const std::vector<RoadJunctionCorner>& junctions,
                   const RoadLayoutOptions& opt = {});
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
 *   version 2 adds: u32 nGround · nGround × { u8 n · u8 0 · u16 0 · n × (f32 s, f32 o) }   (`ground`: to level, convex)
 * Every length × `scale` (the export's). Sorted by s. Written as version 2 only when there is ground.
 */
bool writeRoadPieces(const RoadLayout& road, double scale, const std::string& path, std::string* error = nullptr);

} // namespace plans
