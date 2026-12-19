#include "plans/plan_game.h"
#include "plans/plan_roads.h"
#include "plans/plan_geometry.h"
#include "plans/plan_gltf.h"
#include "plans/plan_library.h"

#include <cstdio>
#include <cstdlib>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

namespace plans {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

// A similarity in plan axes: scale, turn about z (degrees), then move. Height is scaled with the rest (as
// Mesh::transform does for a reference).
struct Sim {
    double rotDeg = 0.0, scale = 1.0;
    Vec3   t{};
    Vec3 apply(const Vec3& v) const {
        const double c = std::cos(rotDeg * kDeg), s = std::sin(rotDeg * kDeg);
        return { t.x + scale * (c * v.x - s * v.y), t.y + scale * (s * v.x + c * v.y), t.z + scale * v.z };
    }
    Sim then(const Sim& child) const {   // first `child`, then this
        Sim r;
        r.rotDeg = rotDeg + child.rotDeg;
        r.scale = scale * child.scale;
        r.t = apply(child.t);
        return r;
    }
};

// ── The sphere (the game's conventions: longitude atan2(z, x), latitude asin(y), +y the north pole) ────────────────
struct W3 {
    double x = 0, y = 0, z = 0;
    W3 operator+(const W3& o) const { return { x + o.x, y + o.y, z + o.z }; }
    W3 operator-(const W3& o) const { return { x - o.x, y - o.y, z - o.z }; }
    W3 operator*(double s) const { return { x * s, y * s, z * s }; }
};
double dot(const W3& a, const W3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
W3 crossW(const W3& a, const W3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
W3 normalizeW(const W3& a) { const double l = std::sqrt(dot(a, a)); return l > 0.0 ? a * (1.0 / l) : a; }
W3 dirFromLatLon(double latDeg, double gameLonDeg) {
    const double la = latDeg * kDeg, lo = gameLonDeg * kDeg;
    return { std::cos(la) * std::cos(lo), std::sin(la), std::cos(la) * std::sin(lo) };
}
/// East (of the map) and north at a point of the sphere; east × north = up.
void tangentFrame(const W3& dir, W3& east, W3& north) {
    const W3 up = normalizeW(dir);
    W3 e = crossW({ 0.0, 1.0, 0.0 }, up);
    if (dot(e, e) < 1e-20) e = { 1.0, 0.0, 0.0 };
    east = normalizeW(e);
    north = crossW(up, east);
}
/// The exact step along the great circle from `a` (unitary) by (e, n) metres on its tangent plane (E, N).
W3 greatCircle(const W3& a, const W3& E, const W3& N, double e, double n, double R) {
    const double d = std::sqrt(e * e + n * n);
    if (d < 1e-12) return a;
    const double t = d / R;
    return normalizeW(a * std::cos(t) + (E * (e / d) + N * (n / d)) * std::sin(t));
}
/// The rotation whose columns are the axes X, Y, Z (orthonormal, right-handed) as a quaternion (w, x, y, z).
std::array<double, 4> quatFromAxes(const W3& X, const W3& Y, const W3& Z) {
    const double m00 = X.x, m11 = Y.y, m22 = Z.z, tr = m00 + m11 + m22;
    std::array<double, 4> q{};
    if (tr > 0.0) {
        const double s = std::sqrt(tr + 1.0) * 2.0;
        q = { 0.25 * s, (Y.z - Z.y) / s, (Z.x - X.z) / s, (X.y - Y.x) / s };
    } else if (m00 > m11 && m00 > m22) {
        const double s = std::sqrt(1.0 + m00 - m11 - m22) * 2.0;
        q = { (Y.z - Z.y) / s, 0.25 * s, (Y.x + X.y) / s, (Z.x + X.z) / s };
    } else if (m11 > m22) {
        const double s = std::sqrt(1.0 + m11 - m00 - m22) * 2.0;
        q = { (Z.x - X.z) / s, (Y.x + X.y) / s, 0.25 * s, (Z.y + Y.z) / s };
    } else {
        const double s = std::sqrt(1.0 + m22 - m00 - m11) * 2.0;
        q = { (X.y - Y.x) / s, (Z.x + X.z) / s, (Z.y + Y.z) / s, 0.25 * s };
    }
    const double l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (double& c : q) c /= l;
    return q;
}
double signedArea(const std::vector<Vec2>& p) {
    double s = 0.0;
    for (size_t i = 0; i < p.size(); ++i) s += cross(p[i], p[(i + 1) % p.size()]);
    return 0.5 * s;
}

double levelZ(const Plan& p, int l) { return l >= 0 && l < (int)p.levels.size() ? p.levels[(size_t)l].elevation : 0.0; }

Sim refSim(const Plan& parent, int level, const Element& e) {
    Sim s;
    s.rotDeg = e.rotation;
    s.scale = refScale(e);
    s.t = { e.pts[0].x, e.pts[0].y, levelZ(parent, level) + e.base };   // `base`: raised over its level's floor (a house on pillars)
    return s;
}

std::string absOf(const std::string& baseDir, const std::string& ref) {
    return fs::path(resolveRefPath(baseDir, ref)).lexically_normal().string();
}

// A path of references from `abs` down to `target` (depth-first, cycles cut). Each step: the parent, the level, the reference.
struct Step { const Plan* parent; int level; const Element* ref; std::string childAbs; };
bool findPath(const Plan& plan, const std::string& abs, const std::string& target,
              const std::function<const Plan*(const std::string&)>& resolver, std::vector<std::string>& stack,
              std::vector<Step>& path) {
    if (abs == target) return true;
    if (stack.size() > 12) return false;
    const std::string dir = fs::path(abs).parent_path().string();
    for (int l = 0; l < (int)plan.levels.size(); ++l)
        for (const Element& e : plan.levels[(size_t)l].elements) {
            if (e.kind != Kind::Ref || e.ref.empty() || e.pts.empty()) continue;
            const std::string c = absOf(dir, e.ref);
            if (std::find(stack.begin(), stack.end(), c) != stack.end()) continue;
            const Plan* child = resolver ? resolver(c) : nullptr;
            if (!child) continue;
            stack.push_back(c);
            path.push_back({ &plan, l, &e, c });
            if (findPath(*child, c, target, resolver, stack, path)) return true;
            path.pop_back();
            stack.pop_back();
        }
    return false;
}
} // namespace

bool isGeoreferenced(const Plan& plan, double* radiusM) {
    auto p = plan.data.find("projection");
    auto r = plan.data.find("radius_m");
    if (p == plan.data.end() || r == plan.data.end() || p->second.rfind("equirectangular", 0) != 0) return false;
    double R = 0.0;
    try { R = std::stod(r->second); } catch (...) { return false; }
    if (!(R > 0.0)) return false;
    if (radiusM) *radiusM = R;
    return true;
}

GeoAnchor findGeoAnchor(const std::string& rootAbs, const std::string& targetAbs,
                        const std::function<const Plan*(const std::string& absPath)>& resolver) {
    GeoAnchor a;
    const std::string root = fs::path(rootAbs).lexically_normal().string(), target = fs::path(targetAbs).lexically_normal().string();
    const Plan* rp = resolver ? resolver(root) : nullptr;
    if (!rp) { a.error = "cannot open " + root; return a; }
    if (!isGeoreferenced(*rp, &a.radiusM)) { a.error = root + " is not georeferenced (data.projection equirectangular + data.radius_m)"; return a; }
    std::vector<std::string> stack{ root };
    std::vector<Step> path;
    if (!findPath(*rp, root, target, resolver, stack, path)) { a.error = target + " is not referenced from " + root; return a; }
    a.chain = stack;
    // Down the georeferenced plans: equirectangular metres of the root.
    Sim geo;
    size_t i = 0;
    for (; i < path.size(); ++i) {
        const Plan* child = resolver(path[i].childAbs);
        if (!child || !isGeoreferenced(*child)) break;
        geo = geo.then(refSim(*path[i].parent, path[i].level, *path[i].ref));
    }
    if (i == path.size()) {   // the target is georeferenced itself: its 0,0 where the chain puts it, axes east/north
        const Vec3 o = geo.apply({ 0, 0, 0 });
        a.lonDeg = o.x / a.radiusM / kDeg; a.latDeg = o.y / a.radiusM / kDeg;
        a.headingDeg = geo.rotDeg; a.scale = 1.0;
        a.ok = true;
        return a;
    }
    // The first local plan: anchored where its reference is, turned and scaled by it.
    const Element& e = *path[i].ref;
    const Vec3 at = geo.apply({ e.pts[0].x, e.pts[0].y, 0.0 });
    GeoAnchor first = a;
    first.lonDeg = at.x / a.radiusM / kDeg;
    first.latDeg = at.y / a.radiusM / kDeg;
    first.headingDeg = geo.rotDeg + e.rotation;
    first.scale = refScale(e);
    // Below it, plain 2D composition in the first local plan's axes.
    Sim local;
    for (size_t k = i + 1; k < path.size(); ++k) local = local.then(refSim(*path[k].parent, path[k].level, *path[k].ref));
    const Vec3 o = local.apply({ 0, 0, 0 });
    const double c = std::cos(first.headingDeg * kDeg), s = std::sin(first.headingDeg * kDeg);
    const double east = first.scale * (c * o.x - s * o.y), north = first.scale * (s * o.x + c * o.y);
    offsetToLatLon(first, east, north, a.latDeg, a.lonDeg);
    a.headingDeg = first.headingDeg + local.rotDeg;
    a.scale = first.scale * local.scale;
    a.ok = true;
    return a;
}

void offsetToLatLon(const GeoAnchor& a, double eastM, double northM, double& latDeg, double& lonDeg) {
    const double d = std::sqrt(eastM * eastM + northM * northM) / std::max(a.radiusM, 1.0);
    if (d < 1e-15) { latDeg = a.latDeg; lonDeg = a.lonDeg; return; }
    const double th = std::atan2(eastM, northM);   // bearing: from north, towards east
    const double p1 = a.latDeg * kDeg, l1 = a.lonDeg * kDeg;
    const double p2 = std::asin(std::clamp(std::sin(p1) * std::cos(d) + std::cos(p1) * std::sin(d) * std::cos(th), -1.0, 1.0));
    const double l2 = l1 + std::atan2(std::sin(th) * std::sin(d) * std::cos(p1), std::cos(d) - std::sin(p1) * std::sin(p2));
    latDeg = p2 / kDeg;
    lonDeg = std::remainder(l2 / kDeg, 360.0);
}

bool findScenePlanet(const std::string& projectRoot, double radiusM, double center[3], double& planetRadiusM, std::string* error) {
    std::error_code ec;
    double best = 1e300;
    for (fs::directory_iterator it(fs::path(projectRoot) / "scenes", ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".scene") continue;
        std::ifstream f(it->path());
        const json j = json::parse(f, nullptr, false);
        if (!j.is_object() || !j.contains("objects") || !j["objects"].is_array()) continue;
        for (const json& o : j["objects"]) {
            if (!o.is_object() || !o.contains("surface") || !o.contains("position") || !o.contains("scale")) continue;
            const json& p = o["position"], & sc = o["scale"];
            if (!p.is_array() || p.size() != 3 || !sc.is_array() || sc.empty()) continue;
            const double r = sc[0].get<double>();
            if (std::abs(r - radiusM) >= best) continue;
            best = std::abs(r - radiusM);
            for (int k = 0; k < 3; ++k) center[k] = p[(size_t)k].get<double>();
            planetRadiusM = r;
        }
    }
    if (best < 1e300) return true;
    if (error) *error = "no planet (an object with a `surface`) in " + (fs::path(projectRoot) / "scenes").string();
    return false;
}

std::string findProjectRoot(const std::string& path) {
    std::error_code ec;
    for (fs::path p = fs::absolute(path).lexically_normal(); !p.empty(); p = p.parent_path()) {
        if (fs::is_directory(p / "scenes", ec)) return p.string();
        if (p == p.parent_path()) break;
    }
    return {};
}

bool setScenePlanet(GameExportOptions& o, const std::string& outDir, std::string* error) {
    const Plan* root = o.resolver && !o.geoRoot.empty() ? o.resolver(o.geoRoot) : nullptr;
    double R = 0.0;
    if (!root || !isGeoreferenced(*root, &R)) { if (error) *error = "no georeferenced plan contains it"; return false; }
    const std::string proj = findProjectRoot(outDir);
    if (proj.empty()) { if (error) *error = "no game project (a folder with `scenes`) holds " + outDir; return false; }
    if (!findScenePlanet(proj, R, o.planetCenter, o.planetRadiusM, error)) return false;
    o.havePlanet = true;
    return true;
}

GameExportResult exportForGame(const Plan& plan, const std::string& planPath, const std::string& outDir, const GameExportOptions& opt) {
    GameExportResult r;
    const std::string planAbs = planPath.empty() ? (fs::current_path() / "plan.plan").string() : fs::absolute(planPath).lexically_normal().string();
    std::error_code ec;
    fs::create_directories(fs::path(outDir) / "models", ec);
    if (ec) { r.error = "cannot create " + outDir + ": " + ec.message(); return r; }
    std::vector<int> lods = opt.lods;
    if (lods.empty()) lods = { 0 };
    int collision = (int)lods.size() - 1;
    for (size_t k = 0; k < lods.size(); ++k) if (lods[k] == opt.collisionLod) collision = (int)k;

    struct Model { std::string name; std::vector<std::string> files; std::vector<size_t> tris, pieces; Vec3 lo, hi; std::vector<Vec2> footprint; };
    std::vector<Model> models;
    std::map<std::string, int> modelOf;   // absolute plan path → model (−1: gives no geometry of its own)
    std::set<std::string> names;
    auto build = [&](const Plan& p, const std::string& abs) -> int {
        if (auto it = modelOf.find(abs); it != modelOf.end()) return it->second;
        Model m;
        std::string stem = templateFileStem(fs::path(abs).stem().string());
        m.name = stem;
        for (int n = 2; names.count(m.name); ++n) m.name = stem + "_" + std::to_string(n);
        int index = -1;
        for (size_t k = 0; k < lods.size(); ++k) {
            MeshOptions mo;
            mo.resolver = opt.resolver;
            mo.baseDir = fs::path(abs).parent_path().string();
            mo.planKey = abs;
            mo.visibleOnly = opt.visibleOnly;
            mo.stack = { abs };
            mo.refs = false;   // its references are placements of their own models
            mo.detail = lods[k];
            mo.pieces = lods[k] == 0;   // nearest: laid walls as their pieces (`.glb.pieces`), the game bakes them
            Mesh mesh = planMesh(p, mo);
            mesh.name = p.name.empty() ? m.name : p.name;
            if (k == 0 && mesh.empty()) break;
            const std::string rel = "models/" + m.name + ".lod" + std::to_string(lods[k]) + ".glb";
            std::string err;
            if (!writeGlbFile((fs::path(outDir) / rel).string(), { mesh }, {}, &err)) { r.error = err; return -2; }
            ++r.files;
            m.files.push_back(rel);
            m.tris.push_back(mesh.triangles());
            m.pieces.push_back(mesh.pieces.size());
            if (k + 1 == lods.size()) {   // the coarsest: its box and footprint (the same outline as the finer ones)
                mesh.bounds(m.lo, m.hi);
                std::vector<Vec2> xy;
                for (const MeshPart& part : mesh.parts) for (const Vec3& v : part.pos) xy.push_back({ v.x, v.y });
                m.footprint = convexHull(std::move(xy));
            }
        }
        if (!m.files.empty()) {
            names.insert(m.name);
            index = (int)models.size();
            models.push_back(std::move(m));
        }
        modelOf[abs] = index;
        return index;
    };

    // A DOOR LEAF (an opening of style "door"): a model of its own per size and head, placed like any other piece,
    // child of its building, with a HINGE (`joint`): its pivot is the model's 0 (the hinge edge, mid-thickness, at the
    // sill), the axis the model's z, and it opens toward the face the plan's symbol draws (`flip`), up to 100°.
    constexpr double kLeafThick = 0.08, kLeafOpenDeg = 100.0;
    std::map<std::string, int> leafOf;
    auto buildLeaf = [&](const Plan& p, const std::string& abs, double w, double h, const std::string& head) -> int {
        char key[96];
        std::snprintf(key, sizeof key, "door_%.2fx%.2f_%s", w, h, head.c_str());
        if (auto it = leafOf.find(key); it != leafOf.end()) return it->second;
        Model m;
        m.name = key;
        for (size_t k = 0; k < lods.size(); ++k) {
            MeshOptions mo;
            mo.baseDir = fs::path(abs).parent_path().string();
            mo.planKey = abs;
            mo.detail = lods[k];
            Mesh mesh = doorLeafMesh(p, w, h, head, kLeafThick, "wood", mo);
            if (mesh.empty()) break;
            const std::string rel = "models/" + m.name + ".lod" + std::to_string(lods[k]) + ".glb";
            std::string err;
            if (!writeGlbFile((fs::path(outDir) / rel).string(), { mesh }, {}, &err)) { r.error = err; return -2; }
            ++r.files;
            m.files.push_back(rel);
            m.tris.push_back(mesh.triangles());
            if (k + 1 == lods.size()) {
                mesh.bounds(m.lo, m.hi);
                m.footprint = { { 0.0, -0.5 * kLeafThick }, { w, -0.5 * kLeafThick }, { w, 0.5 * kLeafThick }, { 0.0, 0.5 * kLeafThick } };
            }
        }
        int index = -1;
        if (!m.files.empty()) { names.insert(m.name); index = (int)models.size(); models.push_back(std::move(m)); }
        leafOf[key] = index;
        return index;
    };

    struct Placement { int model; Sim at; int parent; int depth; json joint; };
    std::vector<Placement> placements;
    std::vector<std::string> stack;
    std::function<bool(const Plan&, const std::string&, const Sim&, int, int)> place =
        [&](const Plan& p, const std::string& abs, const Sim& at, int parent, int depth) -> bool {
        // The exported plan itself (the site) is never drawn as one model: what stands on it is (its placements, its
        // roads, its walls by runs). Building it anyway cost the whole site laid in pieces (12-12: 635 MB unused).
        if (parent < 0 && depth == 0) {
            placements.push_back({ -1, at, -1, 0, json() });
            const int me = 0;
            stack.push_back(abs);
            const std::string dir = fs::path(abs).parent_path().string();
            for (int l = 0; l < (int)p.levels.size(); ++l) {
                const Level& L = p.levels[(size_t)l];
                if ((opt.visibleOnly && !L.visible) || L.isView()) continue;
                for (const Element& e : L.elements) {
                    if (e.kind != Kind::Ref || e.ref.empty() || e.pts.empty()) continue;
                    const std::string c = absOf(dir, e.ref);
                    if (std::find(stack.begin(), stack.end(), c) != stack.end()) continue;
                    const Plan* child = opt.resolver ? opt.resolver(c) : nullptr;
                    if (!child) continue;
                    if (!place(*child, c, at.then(refSim(p, l, e)), me, depth + 1)) return false;
                }
            }
            stack.pop_back();
            return true;
        }
        const int mi = build(p, abs);
        if (mi == -2) return false;
        int me = parent;
        if (mi >= 0) { placements.push_back({ mi, at, parent, depth, json() }); me = (int)placements.size() - 1; }
        if (depth > 12) return true;
        if (mi >= 0) {   // its doors
            for (int l = 0; l < (int)p.levels.size(); ++l) {
                const Level& L = p.levels[(size_t)l];
                if ((opt.visibleOnly && !L.visible) || L.isView()) continue;
                for (const Element& o : L.elements) {
                    if (o.kind != Kind::Opening || o.style != "door" || o.width <= 0.0) continue;
                    const Element* host = p.find(o.host);
                    if (!host || host->kind != Kind::Line || host->thickness <= 0.0) continue;
                    const OpeningFrame f = openingFrame(o, *host);
                    if (!f.valid) continue;
                    const double H = host->height > 0.0 ? host->height : L.height;
                    const double sill = std::clamp(o.base, 0.0, H);
                    const double h = (o.height > 0.0 ? std::min(H, sill + o.height) : H) - sill;
                    const int li = buildLeaf(p, abs, o.width, h, o.head);
                    if (li == -2) return false;
                    if (li < 0) continue;
                    // The hinge: on the jamb (`mirror`: the other one), the leaf inside the face it opens toward.
                    const Vec2 side = o.flip ? f.normal * -1.0 : f.normal;
                    const Vec2 hingeJamb = o.mirror ? f.jambB : f.jambA, otherJamb = o.mirror ? f.jambA : f.jambB;
                    const Vec2 x = normalize(otherJamb - hingeJamb);
                    const Vec2 pivot = hingeJamb + side * std::max(0.0, f.halfThick - 0.5 * kLeafThick);
                    Sim s;
                    s.rotDeg = std::atan2(x.y, x.x) / kDeg;
                    s.t = { pivot.x, pivot.y, L.elevation + host->base + sill };
                    // Opening toward the model's +y (its left) is a positive turn about z.
                    const bool left = cross(x, side) > 0.0;
                    json joint = { { "type", "hinge" }, { "pivot", { 0.0, 0.0, 0.0 } }, { "axis", { 0.0, 0.0, 1.0 } },
                                   { "limitsDeg", left ? json::array({ 0.0, kLeafOpenDeg }) : json::array({ -kLeafOpenDeg, 0.0 }) } };
                    placements.push_back({ li, at.then(s), me, depth + 1, joint });
                }
            }
        }
        stack.push_back(abs);
        const std::string dir = fs::path(abs).parent_path().string();
        for (int l = 0; l < (int)p.levels.size(); ++l) {
            const Level& L = p.levels[(size_t)l];
            if ((opt.visibleOnly && !L.visible) || L.isView()) continue;
            for (const Element& e : L.elements) {
                if (e.kind != Kind::Ref || e.ref.empty() || e.pts.empty()) continue;
                const std::string c = absOf(dir, e.ref);
                if (std::find(stack.begin(), stack.end(), c) != stack.end()) continue;   // a plan inside itself
                const Plan* child = opt.resolver ? opt.resolver(c) : nullptr;
                if (!child) continue;
                if (!place(*child, c, at.then(refSim(p, l, e)), me, depth + 1)) return false;
            }
        }
        stack.pop_back();
        return true;
    };
    if (!place(plan, planAbs, Sim{}, -1, 0)) return r;

    // ── THE PLAN ON THE PLANET: every placement an ordinary WORLD OBJECT ────────────────────────────────────────
    // The game knows no plans: what it gets is objects with their place in the world (`objects.json`, a scene's
    // `objects` array that a scene entry brings with `"include"`). So everything a plan means is decided HERE:
    // where each piece is on the sphere, how it turns, the ground under it.
    if (opt.geoRoot.empty()) { r.error = "no georeferenced plan contains it: it has no place on the planet"; return r; }
    r.geo = findGeoAnchor(opt.geoRoot, planAbs, opt.resolver);
    if (!r.geo.ok) { r.error = r.geo.error; return r; }
    if (!opt.havePlanet) { r.error = "no planet to put it on (GameExportOptions::planetCenter: the game scene's planet)"; return r; }
    const double R = opt.planetRadiusM > 0.0 ? opt.planetRadiusM : r.geo.radiusM;
    const W3 PC{ opt.planetCenter[0], opt.planetCenter[1], opt.planetCenter[2] };
    const W3 A = dirFromLatLon(r.geo.latDeg, -r.geo.lonDeg);   // the game's longitude grows WEST: −(east as seen)
    W3 EA, NA; tangentFrame(A, EA, NA);
    const double h = r.geo.headingDeg * kDeg, S = r.geo.scale;
    auto toMap = [&](double x, double y) { return Vec2(S * (x * std::cos(h) - y * std::sin(h)), S * (x * std::sin(h) + y * std::cos(h))); };
    auto onSphere = [&](const Vec2& m) { return greatCircle(A, EA, NA, m.x, m.y, R); };

    // THE GROUND OF THE PLAN: its zones of the terrain (outlines with `data.ground`, plan_mesh `isTerrainZone`), in plan
    // order (a later zone wins where both hold, as the 2D draws it). Each becomes terrain shapes (`TerrainPad`
    // objects: convex pieces of ≤ 8 corners, the ground inside, a slope outside), and the buildings stand on it. The
    // same blend the game applies (TerrainPads: weight (1 − d²/m²)² outside), here in the plan's own plane, over the
    // ground the plan does not draw (0: the editor does not see the game's terrain yet).
    // A RAMP: `data.ramp` = "x0 y0 x1 y1 h1" (plan units): the ground is `ground` across (x0, y0) and h1 across (x1, y1),
    // a plane between and beyond (the game's TerrainPad `slope`). Without it, flat at `ground`.
    struct Zone {
        std::string name; double ground, margin; std::vector<std::vector<Vec2>> pieces;   // pieces in map metres
        Vec2 at0{ 0.0, 0.0 }, slope{ 0.0, 0.0 };                                         // map metres, m per m
        double groundAt(const Vec2& p) const { return ground + slope.x * (p.x - at0.x) + slope.y * (p.y - at0.y); }
    };
    std::vector<Zone> zones;
    auto blend = [&](const Vec2& p, size_t upTo) {
        double g = 0.0;
        for (size_t zi = 0; zi < upTo && zi < zones.size(); ++zi) {
            const Zone& z = zones[zi];
            for (const auto& pc : z.pieces) {
                bool inside = true;
                double d2 = 1e300;
                for (size_t k = 0; k < pc.size(); ++k) {
                    const Vec2 a = pc[k], b = pc[(k + 1) % pc.size()], ab = b - a, ap = p - a;
                    if (cross(ab, ap) < 0.0) inside = false;
                    const double t = std::clamp((ap.x * ab.x + ap.y * ab.y) / std::max(ab.x * ab.x + ab.y * ab.y, 1e-30), 0.0, 1.0);
                    const Vec2 e = ap - ab * t;
                    d2 = std::min(d2, e.x * e.x + e.y * e.y);
                }
                if (inside) d2 = 0.0;
                const double m2 = z.margin * z.margin;
                if (d2 >= m2) continue;
                const double s = 1.0 - d2 / m2;
                g += (z.groundAt(p) - g) * s * s;
            }
        }
        return g;
    };
    for (const Level& L : plan.levels) {
        if (L.isView()) continue;
        for (const Element& e : L.elements) {
            if (!isTerrainZone(e)) continue;
            Zone z;
            z.name = e.name;
            z.ground = std::strtod(e.data.at("ground").c_str(), nullptr);
            for (const std::vector<Vec2>& pc : convexPieces(e.pts, 8)) {
                std::vector<Vec2> m;
                for (const Vec2& v : pc) m.push_back(toMap(v.x, v.y));
                if (signedArea(m) < 0.0) std::reverse(m.begin(), m.end());
                z.pieces.push_back(std::move(m));
            }
            if (z.pieces.empty()) continue;
            if (auto rp = e.data.find("ramp"); rp != e.data.end()) {
                double x0, y0, x1, y1, h1;
                if (std::sscanf(rp->second.c_str(), "%lf %lf %lf %lf %lf", &x0, &y0, &x1, &y1, &h1) == 5) {
                    const Vec2 a = toMap(x0, y0), b = toMap(x1, y1), d = b - a;
                    const double L2 = d.x * d.x + d.y * d.y;
                    if (L2 > 1e-9) { z.at0 = a; z.slope = d * ((h1 - z.ground) / L2); }
                }
            }
            // Its slope: the data's, or 1.5 m of run per metre of drop from what is there before it (the median of the
            // ground at its corners with the earlier zones), at least 4 m.
            if (auto mg = e.data.find("margin"); mg != e.data.end()) z.margin = std::max(std::strtod(mg->second.c_str(), nullptr), 0.5);
            else {
                std::vector<double> rise;   // at each corner: its own ground over what is there before it (flat: ground − each)
                for (const auto& pc : z.pieces) for (const Vec2& v : pc) rise.push_back(z.groundAt(v) - blend(v, zones.size()));
                std::sort(rise.begin(), rise.end());
                z.margin = std::max(kMinMarginM, kSlopeRun * std::abs(rise[(rise.size() - 1) - rise.size() / 2]));
            }
            zones.push_back(std::move(z));
        }
    }
    r.terrainZones = (int)zones.size();

    json objs = json::array();
    const std::string stem = templateFileStem(fs::path(planAbs).stem().string());
    // A frame on the sphere as the object's turn: glTF axes (+X east turned by `a`, +Y up, +Z south turned).
    auto frameQuat = [](double a, const W3& E, const W3& N, const W3& U) {
        const W3 X = E * std::cos(a) + N * std::sin(a), Yp = E * -std::sin(a) + N * std::cos(a);
        return quatFromAxes(X, U, Yp * -1.0);
    };
    // Rounded to what matters (0.1 mm; 1e-12 of a turn: nanometres at a kilometre): the shortest numbers that say it,
    // and a file a third smaller to read (tens of thousands of objects).
    auto rnd = [](double v, double q) { return std::round(v / q) * q; };
    auto pos3 = [&](const W3& p) { return json::array({ rnd(p.x, 1e-4), rnd(p.y, 1e-4), rnd(p.z, 1e-4) }); };
    auto quat4 = [&](const std::array<double, 4>& q) { return json::array({ rnd(q[0], 1e-12), rnd(q[1], 1e-12), rnd(q[2], 1e-12), rnd(q[3], 1e-12) }); };
    // The terrain shapes of the zones (in plan order, first: a building's own shape comes after and wins under it).
    for (const Zone& z : zones)
        for (size_t k = 0; k < z.pieces.size(); ++k) {
            Vec2 c(0.0, 0.0);
            for (const Vec2& v : z.pieces[k]) c = c + v;
            c = c * (1.0 / (double)z.pieces[k].size());
            const W3 dc = onSphere(c);
            W3 E, N; tangentFrame(dc, E, N);
            const double hc = z.groundAt(c);   // the ground at the piece's point (a ramp: its plane there)
            const W3 at = dc * (R + hc);
            json poly = json::array();
            for (const Vec2& v : z.pieces[k]) {   // each corner where the plan puts it on the sphere: pieces share them exactly
                const W3 d = onSphere(v) * R - dc * R;
                poly.push_back({ dot(d, E), -dot(d, N) });   // the object's x (east) and z (south)
            }
            json props = { { "heightM", hc }, { "marginM", z.margin }, { "polygon", poly } };
            if (z.slope.x != 0.0 || z.slope.y != 0.0) {
                // The map's gradient in the piece's own axes (x east, z south): through the map→tangent frame there
                // (J: map metres → east/north metres; a gradient goes by J^-T).
                const W3 ux = (onSphere(c + Vec2(1.0, 0.0)) - dc) * R, uy = (onSphere(c + Vec2(0.0, 1.0)) - dc) * R;
                const double a11 = dot(ux, E), a21 = dot(ux, N), a12 = dot(uy, E), a22 = dot(uy, N), det = a11 * a22 - a12 * a21;
                const double ge = (a22 * z.slope.x - a21 * z.slope.y) / det, gn = (-a12 * z.slope.x + a11 * z.slope.y) / det;
                props["slope"] = json::array({ ge, -gn });
            }
            objs.push_back({ { "name", stem + "/terrain/" + z.name + "#" + std::to_string(k) }, { "template", "terrain" },
                             { "position", pos3(PC + at) }, { "orientation", quat4(frameQuat(0.0, E, N, dc)) },
                             { "properties", props } });
            ++r.terrainShapes;
        }

    // THE ROADS (plan_roads.h): lines with `data.road` (its kind, as the game names them: principal · secundaria · general
    // · urbana). Their LAYOUT is designed here (13-12, "intersecciones se solapan y curvas con losas pocos pasos de ángulo
    // y no se cortan"): the axis with its corners turned in arcs, sampled every ≤ 2 m — the road object's waypoints, on
    // the sphere at the zones' ground (the game levels its own terrain along them) — and its PIECES in road coordinates
    // (rows of its material's unit, the edge bands of `data.edge`, the mortar bed; cut where an earlier, wider road
    // crosses), written as a path-pieces file (`roads/`, component `pathPieces`). The game lays them on its ground near
    // the eye; a road whose material is not laid in pieces is a plain band of its colour (`color`, linear).
    {
        fs::create_directories(fs::path(outDir) / "roads", ec);
        for (const Level& L : plan.levels) {
            if (L.isView()) continue;
            std::vector<RoadLayout> roads = layoutRoads(plan, L);
            for (const RoadLayout& rl : roads) {
                const Element& e = L.elements[rl.element];
                json way = json::array();
                for (const Vec2& v : rl.axis) {
                    const Vec2 mp = toMap(v.x, v.y);
                    way.push_back(pos3(PC + onSphere(mp) * (R + blend(mp, zones.size()))));
                }
                const std::string mat = e.material.empty() ? std::string("paving") : e.material;
                const Material* mt = plan.material(mat);
                const uint32_t c = mt ? mt->color : 0x7C7A76;
                auto lin = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
                json road = { { "name", stem + "/road/" + (e.name.empty() ? std::to_string(e.id) : e.name) }, { "template", "road" },
                              { "position", way.front() },
                              { "properties", { { "waypoints", way }, { "widthM", S * rl.width }, { "kind", rl.kind }, { "material", mat },
                                                { "color", { lin(((c >> 16) & 255) / 255.0), lin(((c >> 8) & 255) / 255.0), lin((c & 255) / 255.0) } } } } };
                if (!rl.pieces.empty()) {
                    const std::string relp = "roads/" + stem + "_" + std::to_string(e.id) + ".hpp";
                    std::string err;
                    if (!writeRoadPieces(rl, S, (fs::path(outDir) / relp).string(), &err)) { r.error = err; return r; }
                    ++r.files;
                    // Which side is +o in the world: the game's left is up × forward; the plan may be mirrored on the map.
                    const Vec2 m0 = toMap(rl.axis[0].x, rl.axis[0].y), m1 = toMap(rl.axis[1].x, rl.axis[1].y);
                    const Vec2 ml = toMap(rl.axis[0].x + rl.normal[0].x, rl.axis[0].y + rl.normal[0].y);
                    const W3 w0 = onSphere(m0), up = w0, fwd = onSphere(m1) - w0, toL = onSphere(ml) - w0;
                    const W3 leftW = { up.y * fwd.z - up.z * fwd.y, up.z * fwd.x - up.x * fwd.z, up.x * fwd.y - up.y * fwd.x };
                    const double side = dot(toL, leftW) >= 0.0 ? 1.0 : -1.0;
                    road["components"] = { { "pathPieces", { { "file", relp }, { "side", side } } } };
                }
                objs.push_back(std::move(road));
                ++r.roads;
            }
        }
    }

    // THE SITE'S WALLS (12-12, Andoni: "no hay puerto como tal para atracar"): the lines with thickness of the exported plan
    // itself — quays, breakwaters, piers, the harbour and terrace walls — were not drawn (kilometres that must follow the
    // terrain). Each is drawn in RUNS, each a model of its own (laid like any wall, its openings with it) at its own point
    // of the sphere. A run goes from the MIDDLE of one segment to the middle of the next (13-12, "objetos no cortados":
    // runs cut at the corners were two straight bands overlapping inside the corner and gaping outside it): every corner
    // is inside one run, mitred by the wall itself, and two runs meet face to face on a straight line. Its ground:
    // `data.ground` (m over the sea, like a terrain zone's: a quay stands on the sea bed) or the median of the plan's
    // ground along it. It does NOT level the ground under it (a pier's footprint is water; a run's hull would fill the
    // basin).
    std::map<std::string, std::string> siteKeyOf;   // a site tile's canonical content → its model key (see `canon`)
    for (const Level& L : plan.levels) {
        if (L.isView()) continue;
        for (const Element& e : L.elements) {
            if (e.kind != Kind::Line || e.thickness <= 0.0 || e.pts.size() < 2 || e.material.empty() || isMolding(e)) continue;
            if (auto rd = e.data.find("road"); rd != e.data.end() && !rd->second.empty()) continue;   // the road system's
            if (auto dr = e.data.find("draw"); dr != e.data.end() && dr->second == "no") continue;    // drawn elsewhere (its own plan)
            const auto gd = e.data.find("ground");
            const size_t n = e.pts.size();
            const bool closed = e.closed && n >= 3;
            const size_t segs = closed ? n : n - 1;
            std::vector<double> SS(segs + 1, 0.0);   // where each segment starts, along the line
            for (size_t i = 0; i < segs; ++i) SS[i + 1] = SS[i] + length(e.pts[(i + 1) % n] - e.pts[i]);
            const double totalLen = SS[segs];
            // The runs, as (from, to) along the line and their points: closed = one per corner (middle of segment i−1 →
            // corner i → middle of segment i); open = the ends are the line's own, the corners in between as above.
            struct Run { double s0, s1; std::vector<Vec2> pts; };
            std::vector<Run> runs;
            auto mid = [&](size_t i) { return (e.pts[i] + e.pts[(i + 1) % n]) * 0.5; };
            if (closed)
                for (size_t i = 0; i < n; ++i) {
                    const size_t prev = (i + n - 1) % n;
                    double s0 = 0.5 * (SS[prev] + SS[prev + 1]);
                    if (prev == n - 1) s0 -= totalLen;   // the last segment's middle, before the seam
                    runs.push_back({ s0, 0.5 * (SS[i] + SS[i + 1]), { mid(prev), e.pts[i], mid(i) } });
                }
            else if (segs == 1)
                runs.push_back({ 0.0, totalLen, { e.pts[0], e.pts[1] } });
            else
                for (size_t i = 0; i + 1 < n; ++i) {   // around corner i+1; the first and last run reach the ends
                    const Vec2 from = i == 0 ? e.pts[0] : mid(i), to = i + 2 == n ? e.pts[n - 1] : mid(i + 1);
                    std::vector<Vec2> pts = { from, e.pts[i + 1], to };
                    runs.push_back({ i == 0 ? 0.0 : 0.5 * (SS[i] + SS[i + 1]), i + 2 == n ? totalLen : 0.5 * (SS[i + 1] + SS[i + 2]), pts });
                    if (i + 2 >= n) break;
                }
            // ⚠️ IN TILES (13-12, the hitches when turning in the capital): a model's level of detail is chosen by the size on
            // screen of its WHOLE sphere, so a run as one model (a 1.5 km quay, a 258 m-high run of the Cylinder) was drawn
            // stone by stone always, its far end included. Each run is cut into tiles of about `kTileM`, along it and up
            // it, each a model with its levels and its origin in its middle (its sphere is its own size). Along, the cuts
            // fall on whole pieces from the run's start (the bond goes on); up, on an even number of courses (the same
            // course parity); never in a corner's mitre nor through an opening.
            constexpr double kTileM = 48.0;
            const Material* mt = plan.material(e.material);
            static const std::vector<Material> kDefMats = defaultMaterials();
            if (!mt) for (const Material& d : kDefMats) if (d.id == e.material) { mt = &d; break; }
            const bool laid = mt && mt->unit.laid();
            const double H = e.height > 0.0 ? e.height : L.height;
            std::vector<const Element*> ops;
            for (const Element& o : L.elements) if (o.kind == Kind::Opening && o.host == e.id && o.width > 0.0) ops.push_back(&o);
            auto opTop = [&](const Element& o) {   // the top of an opening, its head's rise included
                const double w = o.width, rise = o.head == "arch" ? 0.5 * w : o.head == "pointed" ? w * std::sqrt(3.0) * 0.5 : 0.0;
                return std::min(H, (o.height > 0.0 ? o.base + o.height : H) + rise);
            };
            // The bands up the wall: [bands[k], bands[k+1]).
            std::vector<double> bands = { 0.0 };
            {
                const double rowH = laid ? H / std::max(1, (int)std::llround(H / mt->unit.height)) : 0.0;
                const double step = laid ? 2.0 * rowH * std::max(1.0, std::floor(kTileM / (2.0 * rowH))) : kTileM;
                const double grid = laid ? 2.0 * rowH : 1.0;
                for (double c = step; c < H - 0.5 * step; ) {
                    double cut = c;
                    for (bool moved = true; moved;) {   // above every opening it would cross
                        moved = false;
                        for (const Element* o : ops)
                            if (cut > o->base - 0.05 && cut < opTop(*o) + 0.05) { cut = std::ceil((opTop(*o) + 0.05) / grid) * grid; moved = true; }
                    }
                    if (cut >= H - 0.25 * step) break;
                    if (cut > bands.back() + 1e-6) bands.push_back(cut);
                    c = cut + step;
                }
                bands.push_back(H);
            }
            for (size_t ri = 0; ri < runs.size(); ++ri) {
                const Run& run = runs[ri];
                // Along the run: its corners (lengths from its start) and where the tiles end.
                std::vector<double> cum = { 0.0 };
                for (size_t k = 0; k + 1 < run.pts.size(); ++k) cum.push_back(cum.back() + length(run.pts[k + 1] - run.pts[k]));
                const double Lr = cum.back();
                const double stepA = laid ? mt->unit.len * std::max(1.0, std::round(kTileM / mt->unit.len)) : kTileM;
                const double mitre = 1.5 * e.thickness + 1.0;
                std::vector<double> cuts = { 0.0 };
                for (double t = stepA; t < Lr - 0.25 * stepA; t += stepA) {
                    bool ok = t - cuts.back() > 0.25 * stepA;
                    for (size_t k = 1; ok && k + 1 < cum.size(); ++k) if (std::abs(t - cum[k]) < mitre) ok = false;
                    for (const Element* o : ops)
                        for (const double shift : { 0.0, totalLen, -totalLen }) {
                            const double at = o->along + shift - run.s0;
                            if (ok && t > at - 0.5 * o->width - 0.3 && t < at + 0.5 * o->width + 0.3) ok = false;
                        }
                    if (ok) cuts.push_back(t);
                }
                cuts.push_back(Lr);
                auto pointAt = [&](double t) {
                    for (size_t k = 0; k + 1 < cum.size(); ++k)
                        if (t <= cum[k + 1] || k + 2 == cum.size()) {
                            const double f = cum[k + 1] > cum[k] ? (t - cum[k]) / (cum[k + 1] - cum[k]) : 0.0;
                            return run.pts[k] + (run.pts[k + 1] - run.pts[k]) * std::clamp(f, 0.0, 1.0);
                        }
                    return run.pts.back();
                };
                // Its ground: `data.ground`, or the median of the plan's along the run (the same for all its tiles).
                double ground = 0.0;
                if (gd != e.data.end()) ground = std::strtod(gd->second.c_str(), nullptr);
                else {
                    std::vector<double> gs;
                    for (size_t k = 0; k + 1 < run.pts.size(); ++k)
                        for (int j = 0; j <= 4; ++j) { const Vec2 p = run.pts[k] + (run.pts[k + 1] - run.pts[k]) * (j / 4.0); gs.push_back(blend(toMap(p.x, p.y), zones.size())); }
                    std::sort(gs.begin(), gs.end());
                    ground = gs[gs.size() / 2];
                }
                for (size_t ti = 0; ti + 1 < cuts.size(); ++ti) {
                    const double ta = cuts[ti], tb = cuts[ti + 1];
                    std::vector<Vec2> pts = { pointAt(ta) };
                    for (size_t k = 1; k + 1 < cum.size(); ++k) if (cum[k] > ta + 1e-9 && cum[k] < tb - 1e-9) pts.push_back(run.pts[k]);
                    pts.push_back(pointAt(tb));
                    const Vec2 o0 = pointAt(0.5 * (ta + tb));   // its origin: its middle
                    // ⚠️ REPEATABLE PIECES, NOT ONE MODEL PER TILE (18-12, Andoni: "por cachos específicos reproducibles"): each
                    // tile was a model of its own (418 in the capital, 202 MB, each loaded and baked once for one use). A tile is
                    // laid from its own start (whole pieces, even courses), so two tiles with the same shape, height, material
                    // and openings ARE the same model wherever they stand: its points go in a CANONICAL frame (its middle, its
                    // chord along +x, to 1 µm: coarser moved the last piece of some tiles 6 mm) and the turn goes to the object (`h + theta`, the same turn `toMap` applies).
                    const Vec2 chord = pts.back() - pts.front();
                    const double theta = length(chord) > 1e-9 ? std::atan2(chord.y, chord.x) : 0.0;
                    const double ct = std::cos(theta), st = std::sin(theta);
                    auto canon = [&](const Vec2& v) {
                        const Vec2 d = v - o0;
                        auto q = [](double x) { const double r = std::round(x / 1e-6) * 1e-6; return r == 0.0 ? 0.0 : r; };
                        return Vec2(q(d.x * ct + d.y * st), q(-d.x * st + d.y * ct));
                    };
                    for (size_t bi = 0; bi + 1 < bands.size(); ++bi) {
                        const double b0 = bands[bi], b1 = bands[bi + 1];
                        Plan rp;
                        rp.name = "wall";   // the same for every tile: the model is its content (see `canon`)
                        rp.materials = plan.materials;
                        rp.levels.resize(1);
                        rp.levels[0].height = b1 - b0;
                        Element w = e;
                        w.id = 1;
                        w.closed = false;
                        w.data.clear();
                        w.name.clear();
                        w.pts.clear();
                        w.height = b1 - b0;
                        for (const Vec2& v : pts) w.pts.push_back(canon(v));   // canonical: its middle, its chord along +x
                        rp.levels[0].elements.push_back(w);
                        // Its openings: every one inside this tile and band (the cuts go round them; on a closed line the
                        // one at the seam is reached through ±the length).
                        for (const Element* o : ops) {
                            if (!(o->base < b1 - 1e-6 && opTop(*o) > b0 + 1e-6)) continue;
                            for (const double shift : { 0.0, totalLen, -totalLen }) {
                                if (shift != 0.0 && !closed) continue;
                                const double at = o->along + shift - run.s0 - ta, hw = 0.5 * o->width;
                                if (at + hw <= 0.0 || at - hw >= tb - ta) continue;
                                Element oc = *o;
                                oc.name.clear();
                                oc.id = (uint32_t)rp.levels[0].elements.size() + 1;
                                oc.host = 1;
                                oc.along = at;
                                oc.base = o->base - b0;
                                rp.levels[0].elements.push_back(oc);
                            }
                        }
                        // The model's key is its CONTENT: the same tile anywhere (this wall or another) is the same model.
                        const std::string content = toJson(rp);
                        auto [sk, fresh] = siteKeyOf.emplace(content, std::string());
                        if (fresh) {
                            uint64_t fnv = 1469598103934665603ull;
                            for (const unsigned char c : content) fnv = (fnv ^ c) * 1099511628211ull;
                            char key[64];
                            std::snprintf(key, sizeof key, "site_%016llx", (unsigned long long)fnv);
                            sk->second = key;
                        }
                        ++r.siteTiles;
                        const int mi = build(rp, (fs::path(planAbs).parent_path() / (stem + "_" + sk->second + ".plan")).string());
                        if (mi < 0) continue;
                        const W3 dir = onSphere(toMap(o0.x, o0.y));
                        W3 E, N;
                        tangentFrame(dir, E, N);
                        json o = { { "name", stem + "/site/" + (e.name.empty() ? std::to_string(e.id) : e.name) + "#" + std::to_string(ri) + "." +
                                             std::to_string(ti) + "." + std::to_string(bi) },
                                   { "template", "m/" + models[(size_t)mi].name },
                                   { "position", pos3(PC + dir * (R + ground + S * b0)) }, { "orientation", quat4(frameQuat(h + theta, E, N, dir)) } };
                        if (std::abs(S - 1.0) > 1e-12) o["scale"] = { S, S, S };
                        objs.push_back(std::move(o));
                        ++r.objects;
                        for (size_t k = 0; k < 3 && k < lods.size(); ++k) r.triangles[k] += models[(size_t)mi].tris[std::min(k, models[(size_t)mi].tris.size() - 1)];
                    }
                }
            }
        }
    }

    // Each placement: where the plan puts it. Those standing on the ground (children of the exported plan, the site)
    // go to their own point of the sphere with their own vertical, on the ground there (the zones), and level it under
    // them (a terrain shape of their footprint, `kFloorAboveGroundM` below their floor: at the same height the two
    // fight in the depth buffer). The rest go rigid with their parent: its frame, its height.
    struct World { W3 origin, E, N, U; double groundM = 0.0; bool done = false; };
    std::vector<World> wp(placements.size());
    auto radiusOf = [](const Model& m) {
        double rr = 0.0;
        for (int k = 0; k < 8; ++k) {
            const double x = (k & 1) ? m.hi.x : m.lo.x, y = (k & 2) ? m.hi.y : m.lo.y, zz = (k & 4) ? m.hi.z : m.lo.z;
            rr = std::max(rr, std::sqrt(x * x + y * y + zz * zz));
        }
        return rr;
    };
    auto gltf = [](double x, double y, double z) { return json::array({ x, z, -y }); };   // plan axes → glTF
    std::function<void(size_t)> place3 = [&](size_t i) {
        World& w = wp[i];
        if (w.done) return;
        w.done = true;
        const Placement& p = placements[i];
        const double a = h + p.at.rotDeg * kDeg, s = S * p.at.scale;
        const Vec2 mp = toMap(p.at.t.x, p.at.t.y);
        const bool root = p.parent < 0, onGround = !root && placements[(size_t)p.parent].parent < 0;
        if (root || onGround) {
            const W3 dir = onSphere(mp);
            w.U = dir;
            tangentFrame(dir, w.E, w.N);
            if (root) { w.origin = dir * R; return; }
            const Model& m = models[(size_t)p.model];
            // The ground under its footprint (samples: corners, mid-sides, centre and halfway in).
            std::vector<Vec2> hull = m.footprint;
            if (hull.size() > 8) {   // a terrain shape holds 8 corners: the octagon round it (its 8 supporting lines; a circle +8 %)
                double hk[8];
                for (int k = 0; k < 8; ++k) {
                    const double ang = kPi * k / 4.0, cx = std::cos(ang), cy = std::sin(ang);
                    hk[k] = -1e300;
                    for (const Vec2& v : hull) hk[k] = std::max(hk[k], v.x * cx + v.y * cy);
                }
                std::vector<Vec2> oct;
                for (int k = 0; k < 8; ++k) {   // where support lines k and k+1 meet
                    const double a1 = kPi * k / 4.0, a2 = kPi * (k + 1) / 4.0;
                    const double c1 = std::cos(a1), s1 = std::sin(a1), c2 = std::cos(a2), s2 = std::sin(a2), det = c1 * s2 - s1 * c2;
                    oct.push_back({ (hk[k] * s2 - hk[(k + 1) % 8] * s1) / det, (c1 * hk[(k + 1) % 8] - c2 * hk[k]) / det });
                }
                hull = oct;
            }
            if (hull.size() < 3) hull = { { m.lo.x, m.lo.y }, { m.hi.x, m.lo.y }, { m.hi.x, m.hi.y }, { m.lo.x, m.hi.y } };
            auto local = [&](const Vec2& v) { return Vec2(s * (v.x * std::cos(a) - v.y * std::sin(a)), s * (v.x * std::sin(a) + v.y * std::cos(a))); };
            Vec2 c(0.0, 0.0);
            for (const Vec2& v : hull) c = c + local(v);
            c = c * (1.0 / (double)hull.size());
            std::vector<Vec2> samples = { c };
            for (size_t k = 0; k < hull.size(); ++k) {
                const Vec2 v = local(hull[k]), u = local(hull[(k + 1) % hull.size()]);
                samples.push_back(v); samples.push_back((v + u) * 0.5); samples.push_back((v + c) * 0.5);
            }
            std::vector<double> gs;
            for (const Vec2& q : samples) gs.push_back(blend(mp + q, zones.size()));
            std::sort(gs.begin(), gs.end());
            const double H = gs[gs.size() / 2], spread = gs.back() - gs.front();
            w.groundM = H + S * p.at.t.z;
            w.origin = dir * (R + w.groundM);
            json poly = json::array();
            for (const Vec2& v : hull) poly.push_back({ v.x * s, -v.y * s });
            objs.push_back({ { "name", stem + "/ground/" + m.name + "#" + std::to_string(i) }, { "template", "terrain" },
                             { "position", pos3(PC + dir * (R + H)) }, { "orientation", quat4(frameQuat(a, w.E, w.N, w.U)) },
                             { "properties", { { "heightM", H - kFloorAboveGroundM }, { "marginM", std::max(kMinMarginM, kSlopeRun * spread + 2.0) },
                                               { "polygon", poly } } } });
            ++r.terrainShapes;
            return;
        }
        place3((size_t)p.parent);
        const World& P = wp[(size_t)p.parent];
        const Placement& pp = placements[(size_t)p.parent];
        const Vec2 dm = mp - toMap(pp.at.t.x, pp.at.t.y);
        const double dz = S * (p.at.t.z - pp.at.t.z);
        w.E = P.E; w.N = P.N; w.U = P.U;
        w.origin = P.origin + P.E * dm.x + P.N * dm.y + P.U * dz;
        w.groundM = P.groundM + dz;
    };
    for (size_t i = 0; i < placements.size(); ++i) place3(i);
    std::vector<char> hinged(models.size(), 0);   // models used as doors: no static collider in their template
    std::vector<std::vector<json>> hingeTemplates(models.size());   // per model, its distinct hinges
    for (size_t i = 0; i < placements.size(); ++i) {
        const Placement& p = placements[i];
        if (p.parent < 0) continue;   // the site itself (streets, walls: kilometres that must follow the terrain) is not drawn yet
        const Model& m = models[(size_t)p.model];
        const World& w = wp[i];
        const double a = h + p.at.rotDeg * kDeg, s = S * p.at.scale;
        // What every use of the model shares (its files, levels, radius, collision) is in its TEMPLATE, once.
        json o = { { "name", stem + "/" + m.name + "#" + std::to_string(i) }, { "template", "m/" + m.name },
                   { "position", pos3(PC + w.origin) }, { "orientation", quat4(frameQuat(a, w.E, w.N, w.U)) } };
        if (std::abs(s - 1.0) > 1e-12) o["scale"] = { s, s, s };   // 1 is the default
        if (!p.joint.is_null()) {   // a door: it turns about its hinge (object axes = glTF of the model), no static collider
            // The hinge is the model's and the way it opens: in a template per (model, limits) — 24 505 doors, 2 ways.
            const auto pv = p.joint.value("pivot", json::array({ 0.0, 0.0, 0.0 })), ax = p.joint.value("axis", json::array({ 0.0, 0.0, 1.0 }));
            const json hinge = { { "pivot", gltf(pv[0].get<double>(), pv[1].get<double>(), pv[2].get<double>()) },
                                 { "axis", gltf(ax[0].get<double>(), ax[1].get<double>(), ax[2].get<double>()) },
                                 { "limitsDeg", p.joint.value("limitsDeg", json::array({ 0.0, 90.0 })) },
                                 { "boxMin", { m.lo.x, m.lo.z, -m.hi.y } }, { "boxMax", { m.hi.x, m.hi.z, -m.lo.y } } };
            auto& variants = hingeTemplates[(size_t)p.model];
            size_t v = 0;
            while (v < variants.size() && variants[v] != hinge) ++v;
            if (v == variants.size()) variants.push_back(hinge);
            o["template"] = "m/" + m.name + "/hinge" + std::to_string(v);
            ++r.hinges;
            hinged[(size_t)p.model] = 1;
        }
        objs.push_back(std::move(o));
        ++r.objects;
        for (size_t k = 0; k < 3 && k < lods.size(); ++k) r.triangles[k] += m.tris[std::min(k, m.tris.size() - 1)];
    }
    const W3 origin = PC + A * (R + blend(Vec2(0.0, 0.0), zones.size()));   // the plan's 0,0 on its ground
    r.originWorld[0] = origin.x; r.originWorld[1] = origin.y; r.originWorld[2] = origin.z;

    const json flags = { { "hasChunks", false }, { "isPersistent", false }, { "originShiftingTarget", false }, { "castLight", false } };
    // Paths relative to the objects file: the folder goes into a game's assets, on any machine.
    const fs::path outAbs = fs::absolute(outDir).lexically_normal();
    auto rel = [&](const std::string& p) { std::error_code e; const fs::path q = fs::relative(p, outAbs, e); return e || q.empty() ? p : q.generic_string(); };
    json templates = { { "terrain", { { "type", "TerrainPad" }, { "flags", flags } } }, { "road", { { "type", "Road" }, { "flags", flags } } } };
    for (size_t mi = 0; mi < models.size(); ++mi) {
        const Model& m = models[mi];
        json lodsJ = json::array();
        for (const std::string& f : m.files) lodsJ.push_back(f);
        json t = { { "type", "Model" }, { "flags", flags }, { "properties", { { "building", true } } }, { "modelPath", m.files.front() },
                   { "lod", { { "assets", lodsJ }, { "radius", radiusOf(m) } } } };
        if (!hinged[mi]) t["components"] = { { "collider", { { "mesh", m.files[(size_t)std::min(collision, (int)m.files.size() - 1)] } } } };
        for (size_t v = 0; v < hingeTemplates[mi].size(); ++v) {
            json th = t;
            th["components"] = { { "hinge", hingeTemplates[mi][v] } };
            templates["m/" + m.name + "/hinge" + std::to_string(v)] = th;
        }
        templates["m/" + m.name] = t;
    }
    json doc = { { "sceneName", plan.name.empty() ? stem : plan.name }, { "version", "2.0" },
                 { "source", rel(planAbs) },
                 { "templates", templates },
                 { "objects", objs } };
    std::ofstream f(fs::path(outDir) / kObjectsFile, std::ios::trunc);
    if (!f) { r.error = std::string("cannot write ") + kObjectsFile; return r; }
    f << doc.dump();   // compact: tens of thousands of objects (indentation was a third of the file)
    ++r.files;
    r.models = (int)models.size();
    r.placements = (int)placements.size();
    r.ok = true;
    return r;
}

} // namespace plans
