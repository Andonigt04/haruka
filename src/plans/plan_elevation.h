#pragma once
/**
 * @file plan_elevation.h
 * @brief A plan seen from the side: the elevation an architect draws, made from the SAME 3D the export writes
 * (plan_mesh.h planMesh: every visible level, references, moldings, openings, pieces by views).
 *
 * Views, as the view levels name them (plan_model.h Level::view):
 *  - "front": from the south looking north — across = plan x, up = height.
 *  - "side":  from the east looking west   — across = plan y, up = height.
 * So a view level's drawing and the elevation share their axes: what is drawn there lines up with what is shown.
 *
 * The drawing: each face turned towards the viewer filled with its material's colour or texture (shaded by how much it
 * faces the viewer; the canvas shows it as one rasterized image, so a texture per triangle costs nothing a frame), farthest first so the near ones cover the far ones; and its edges — the outline of
 * what is seen and the creases (where two faces meet at an angle) — drawn with it, so they are hidden like it.
 * GL- and ImGui-free (tested by haruka_plan_tests).
 */
#include "plans/plan_drawing.h"
#include "plans/plan_mesh.h"

#include <string>
#include <vector>

namespace plans {

/// A point in 3D (plan axes) to the 2D of a view: (across, up). `view` "front" or "side"; anything else: (x, y).
Vec2 elevationPoint(const std::string& view, const Vec3& p);

/// The elevation of `mesh` seen from `view`, as primitives in the view's 2D (metres). `crease`: the angle (degrees)
/// between two faces above which their shared edge is drawn. `textures`: faces of a textured material carry its PNG
/// (Prim::texture, tiled every `tile` metres across and up the view, Prim::shade = the face's light) — a rasterizer
/// or PDF that can tile it shows it, anything else the shaded colour.
std::vector<Prim> elevationDrawing(const Mesh& mesh, const std::string& view, double creaseDeg = 15.0, bool textures = false);

} // namespace plans
