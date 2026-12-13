#pragma once
/**
 * @file plan_mesh.h
 * @brief A plan's elements as 3D meshes: what the 3D export (plan_gltf.h) writes.
 *
 * Plan coordinates: x east, y north, z up (metres). One rule per kind, nothing per use (a pillar, a shop and a city
 * wall come out of the same rules):
 *  - Line with thickness: its band (plan_geometry's lineBand, mitred corners) raised from the level floor + `base` to
 *    `height` (0 = the level's). Each opening cuts it through, leaving the part below the sill and above the lintel.
 *    Left face (left of the line's direction) = `material`; right face = `material2` if set. An opening's `head` shapes
 *    its top: "arch" (a half circle, rise = width / 2) or "pointed" (equilateral: two arcs of radius = width, rise =
 *    width·√3/2); the wall fills the spandrels between the curve and the top. If the opening is lower than the rise,
 *    the curve is squashed to fit between the sill and the top.
 *  - Molding (a Line without thickness whose `ref` is a profile plan, plan_geometry.h isMolding): the profile's outlines
 *    swept along the path (a wall's face if it has a `host`) from the level floor + `base`, mitred at corners, capped at
 *    the ends and where the host's openings cut it. Material: the line's, else each profile outline's.
 *  - Outline: with `height` a solid prism from `base`; without, a floor face at `base`.
 *  - Reference: the referenced plan, every visible level, stacked by elevation, turned and moved like in 2D.
 *  - A piece by VIEWS (levels whose `view` is "front" or "side"): outlines with the SAME NAME in the front view, the side
 *    view and a plan level are one solid. At each height its section — the plan outline, or a circle if there is none
 *    (a turned piece) — is fitted to the width the front view gives across x and the side view across y; with only one
 *    of the two, the section keeps its proportions (symmetric). The solid therefore looks exactly like each view.
 *    A view outline lying on x ≥ 0 and touching x = 0 is a HALF profile: mirrored about the axis. Unnamed view outlines
 *    are pieces of their own. The plan outline of a piece is its section only (its height does not count).
 *    Elements in view levels give no geometry by themselves.
 *  - Other lines without thickness, openings (they are holes), points, texts, dimensions, images: no geometry.
 *
 * GL- and ImGui-free (tested by haruka_plan_tests).
 */
#include "plans/plan_model.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace plans {

struct Vec3 { double x = 0, y = 0, z = 0; };

/// A material as the 3D sees it: colour, and a PNG to tile at `tile` metres (absolute path, empty = none).
struct MeshMaterial {
    std::string name;
    uint32_t    color = 0xB4B4B4;
    std::string texture;
    double      tile = 1.0;
};

/// The triangles of one material. Flat-shaded: each face has its own vertices.
struct MeshPart {
    std::string key;                   ///< into Mesh::materials
    std::vector<Vec3> pos, nrm;
    std::vector<Vec2> uv;              ///< in tiles (already divided by the material's tile size)
    std::vector<uint32_t> idx;
};

/// A piece kept AS DATA (MeshOptions::pieces): a prism between two parallel caps, `a[i]` and `b[i]` the same corner on
/// each. A brick, a voussoir, a run of mortar, a sheet of plaster. The game bakes them without their buried faces.
struct MeshPiece {
    std::string key;                   ///< into Mesh::materials
    std::vector<Vec3> a, b;
};

struct Mesh {
    std::string name;
    std::vector<MeshPart> parts;
    std::vector<MeshPiece> pieces;     ///< only with MeshOptions::pieces (not counted in triangles(), volume(), area())
    std::map<std::string, MeshMaterial> materials;   ///< key → material (keys are unique across plans: id@plan)

    bool   empty() const;
    size_t triangles() const;
    void   append(const Mesh& other);                ///< parts of the same material are merged
    /// Scale uniformly about the origin, turn `deg` about z, then move by `d` (what a reference does).
    void   transform(double deg, const Vec3& d, double scale = 1.0);
    void   bounds(Vec3& lo, Vec3& hi) const;
    double volume() const;                           ///< signed (closed solids with outward faces → positive)
    double area() const;
};

struct MeshOptions {
    /// Loads a referenced plan (absolute path) — like DrawOptions::resolver. Without it references give nothing.
    std::function<const Plan*(const std::string& absPath)> resolver;
    std::string baseDir;                 ///< the plan's folder (references, textures are relative to it)
    std::string planKey;                 ///< makes material keys unique (usually the plan's path)
    bool        visibleOnly = true;      ///< skip hidden levels (of referenced plans too)
    /// How fine curved things are (levels of detail for far away): 0 = full (turned pieces kTurnedSegments sides,
    /// arches kArchSegments chords a half); 1 = fewer (16 sides, 6 chords); 2 = coarse (8 sides, heads flat, no moldings).
    int         detail = 0;
    /// Walls laid in their pieces (the real model: courses, voussoirs, lintels, mortar). false: each wall a solid block
    /// in its materials (a PREVIEW: the editor's 3D view; the pieces are for the game, which bakes away their buried faces).
    bool        laid = true;
    /// Laid walls as PIECES (Mesh::pieces: every brick, voussoir, lintel, the mortar and the plaster), not faces: for a
    /// game that bakes them itself (the export's nearest LOD, `<model>.glb.pieces`).
    bool        pieces = false;
    /// false: references give no geometry (an export that places each referenced plan as an instance of its own model).
    bool        refs = true;
    std::vector<std::string> stack;      ///< (internal) plans being built: a cycle is cut
};

/// True if the element gives geometry (see the rules above).
bool hasGeometry(const Element& e);

/// True if `e` is a plan-level outline used as the section of a piece by views (it gives no prism or floor itself).
bool isViewSection(const Plan& plan, const Element& e);

/// The pieces by views of `plan` (see above), each a named mesh in the plan's coordinates (z = the views' height).
std::vector<Mesh> viewSolids(const Plan& plan, const MeshOptions& opt);

/// Segments of the circle used as the section of a turned piece.
constexpr int kTurnedSegments = 72;
/// Chords of half an arched or pointed head.
constexpr int kArchSegments = 24;
/// The sides of a turned piece and the chords of half a head at a level of detail (MeshOptions::detail).
inline int turnedSegments(int detail) { return detail <= 0 ? kTurnedSegments : detail == 1 ? 16 : 8; }
inline int archSegments(int detail) { return detail <= 0 ? kArchSegments : detail == 1 ? 6 : 0; }

/// One element of `plan` on level `level`, in the plan's coordinates (z = absolute: the level's elevation included).
Mesh elementMesh(const Plan& plan, int level, const Element& e, const MeshOptions& opt);

/// A whole plan (visible levels), in its own coordinates: what a reference to it places.
Mesh planMesh(const Plan& plan, const MeshOptions& opt);

/// A DOOR LEAF: `width` × `height` (its head shaped like the opening's: flat · arch · pointed, the rise clipped to the
/// height) and `thickness` thick, in `material` of `plan` (or the default palette). Its axes: x along the closed leaf from
/// the hinge (0 … width), y across (−thickness/2 … thickness/2), z up from the sill: the hinge is the z axis.
Mesh doorLeafMesh(const Plan& plan, double width, double height, const std::string& head, double thickness,
                  const std::string& material, const MeshOptions& opt);

/// Polygon triangulation (ear clipping; any orientation, no holes). Indices into `poly`, counter-clockwise.
std::vector<uint32_t> triangulate(const std::vector<Vec2>& poly);

/// A simple polygon (any orientation, no holes) cut into CONVEX pieces of at most `maxVerts` corners, counter-
/// clockwise, that cover it exactly and do not overlap (triangulated, then neighbours merged while the result stays
/// convex and small: Hertel–Mehlhorn). For whoever needs convex shapes (a game's terrain pads take 8 corners).
std::vector<std::vector<Vec2>> convexPieces(const std::vector<Vec2>& poly, size_t maxVerts);

/// True if `e` is a ZONE OF THE TERRAIN: an outline whose data says the ground under it (`data.ground`, metres). With
/// no material it gives no floor: it only shapes the terrain of a game export (plan_game.h).
bool isTerrainZone(const Element& e);

} // namespace plans
