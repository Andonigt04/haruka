#include "plans/plan_game.h"
#include "plans/plan_geometry.h"
#include "plans/plan_gltf.h"
#include "plans/plan_library.h"

#include <nlohmann/json.hpp>

#include <algorithm>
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

double levelZ(const Plan& p, int l) { return l >= 0 && l < (int)p.levels.size() ? p.levels[(size_t)l].elevation : 0.0; }

Sim refSim(const Plan& parent, int level, const Element& e) {
    Sim s;
    s.rotDeg = e.rotation;
    s.scale = refScale(e);
    s.t = { e.pts[0].x, e.pts[0].y, levelZ(parent, level) };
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

std::vector<Vec2> convexHull(std::vector<Vec2> p) {
    std::sort(p.begin(), p.end(), [](const Vec2& a, const Vec2& b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });
    p.erase(std::unique(p.begin(), p.end(), [](const Vec2& a, const Vec2& b) { return std::abs(a.x - b.x) < 1e-9 && std::abs(a.y - b.y) < 1e-9; }), p.end());
    if (p.size() < 3) return p;
    auto cross = [](const Vec2& o, const Vec2& a, const Vec2& b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); };
    std::vector<Vec2> h(2 * p.size());
    size_t k = 0;
    for (size_t i = 0; i < p.size(); ++i) { while (k >= 2 && cross(h[k - 2], h[k - 1], p[i]) <= 0) --k; h[k++] = p[i]; }
    for (size_t i = p.size() - 1, t = k + 1; i-- > 0;) { while (k >= t && cross(h[k - 2], h[k - 1], p[i]) <= 0) --k; h[k++] = p[i]; }
    h.resize(k - 1);
    return h;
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

    struct Model { std::string name; std::vector<std::string> files; std::vector<size_t> tris; Vec3 lo, hi; std::vector<Vec2> footprint; };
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
            Mesh mesh = planMesh(p, mo);
            mesh.name = p.name.empty() ? m.name : p.name;
            if (k == 0 && mesh.empty()) break;
            const std::string rel = "models/" + m.name + ".lod" + std::to_string(lods[k]) + ".glb";
            std::string err;
            if (!writeGlbFile((fs::path(outDir) / rel).string(), { mesh }, {}, &err)) { r.error = err; return -2; }
            ++r.files;
            m.files.push_back(rel);
            m.tris.push_back(mesh.triangles());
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

    json jm = json::array();
    for (const Model& m : models) {
        json lodsJ = json::array();
        for (size_t k = 0; k < m.files.size(); ++k) lodsJ.push_back({ { "detail", lods[k] }, { "file", m.files[k] }, { "triangles", m.tris[k] } });
        json fp = json::array();
        for (const Vec2& v : m.footprint) fp.push_back({ v.x, v.y });
        jm.push_back({ { "name", m.name }, { "lods", lodsJ }, { "collision", std::min(collision, (int)m.files.size() - 1) },
                       { "bounds", { { "min", { m.lo.x, m.lo.y, m.lo.z } }, { "max", { m.hi.x, m.hi.y, m.hi.z } } } },
                       { "footprint", fp } });
    }
    json jp = json::array();
    for (const Placement& p : placements) {
        json o = { { "model", p.model }, { "position", { p.at.t.x, p.at.t.y, p.at.t.z } }, { "rotationDeg", p.at.rotDeg }, { "parent", p.parent } };
        if (p.at.scale != 1.0) o["scale"] = p.at.scale;
        if (!p.joint.is_null()) o["joint"] = p.joint;
        jp.push_back(o);
        for (size_t k = 0; k < 3 && k < lods.size(); ++k) {
            const Model& m = models[(size_t)p.model];
            r.triangles[k] += m.tris[std::min(k, m.tris.size() - 1)];
        }
    }
    // Paths relative to the export: the folder goes into a game's assets, on any machine.
    const fs::path outAbs = fs::absolute(outDir).lexically_normal();
    auto rel = [&](const std::string& a) { std::error_code e; const fs::path r = fs::relative(a, outAbs, e); return e || r.empty() ? a : r.generic_string(); };
    json doc = { { "format", "haruka-settlement" }, { "version", 1 }, { "name", plan.name }, { "source", rel(planAbs) },
                 { "axes", "placements and footprints in plan axes: x east, y north, z up (metres); models are glTF: +X east, +Y up, -Z north" },
                 { "models", jm }, { "placements", jp } };
    if (!opt.geoRoot.empty()) {
        r.geo = findGeoAnchor(opt.geoRoot, planAbs, opt.resolver);
        if (!r.geo.ok) { r.error = r.geo.error; return r; }
        doc["geo"] = { { "latDeg", r.geo.latDeg }, { "lonDeg", r.geo.lonDeg }, { "headingDeg", r.geo.headingDeg }, { "scale", r.geo.scale },
                       { "radiusM", r.geo.radiusM }, { "root", rel(opt.geoRoot) },
                       { "convention", "lonDeg = east as seen on the map; game longitude atan2(z, x) = -lonDeg; latitude asin(y)" } };
    }
    std::ofstream f(fs::path(outDir) / "settlement.json", std::ios::trunc);
    if (!f) { r.error = "cannot write settlement.json"; return r; }
    f << doc.dump(1);
    ++r.files;
    r.models = (int)models.size();
    r.placements = (int)placements.size();
    r.ok = true;
    return r;
}

} // namespace plans
