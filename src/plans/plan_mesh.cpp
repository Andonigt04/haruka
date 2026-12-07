#include "plans/plan_mesh.h"

#include "plans/plan_geometry.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace plans {

namespace {
constexpr double kPi = 3.14159265358979323846;

Vec3 sub(const Vec3& a, const Vec3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
Vec3 crs(const Vec3& a, const Vec3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
double dot3(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

std::string materialKey(const std::string& id, const MeshOptions& opt) { return (id.empty() ? std::string("default") : id) + "@" + opt.planKey; }

// The material of `id` in `plan` registered in the mesh (the default grey if the plan has none by that id).
std::string useMaterial(Mesh& m, const Plan& plan, const std::string& id, const MeshOptions& opt) {
    const std::string key = materialKey(id, opt);
    if (m.materials.count(key)) return key;
    MeshMaterial mm;
    const Material* src = plan.material(id);
    static const std::vector<Material> kDefaults = defaultMaterials();   // a plan without it: the starting palette's
    if (!src) for (const Material& d : kDefaults) if (d.id == id) { src = &d; break; }
    if (src) {
        mm.name = src->name.empty() ? src->id : src->name;
        mm.color = src->color;
        mm.tile = src->textureSize > 1e-6 ? src->textureSize : 1.0;
        if (!src->texture.empty()) {
            // A PNG as is; another source (a .graph) through the PNG the editor bakes next to it (`<source>.png`).
            std::string abs = resolveRefPath(opt.baseDir, src->texture);
            if (std::filesystem::path(abs).extension() != ".png") abs += ".png";
            std::error_code ec;
            if (std::filesystem::is_regular_file(abs, ec)) mm.texture = std::filesystem::absolute(abs).lexically_normal().string();
        }
    } else {
        mm.name = id.empty() ? "Default" : id;
    }
    m.materials[key] = mm;
    return key;
}

MeshPart& partOf(Mesh& m, const std::string& key) {
    for (MeshPart& p : m.parts) if (p.key == key) return p;
    m.parts.push_back(MeshPart{});
    m.parts.back().key = key;
    return m.parts.back();
}

double tileOf(const Mesh& m, const std::string& key) {
    auto it = m.materials.find(key);
    return it == m.materials.end() ? 1.0 : it->second.tile;
}

// A horizontal face at height z: up (normal +z) or down. `poly` any orientation.
void horizontalFace(Mesh& m, const std::string& key, std::vector<Vec2> poly, double z, bool up) {
    if (poly.size() < 3) return;
    if (polygonArea(poly) < 0) std::reverse(poly.begin(), poly.end());
    const std::vector<uint32_t> tri = triangulate(poly);
    if (tri.empty()) return;
    MeshPart& p = partOf(m, key);
    const double t = tileOf(m, key);
    const uint32_t base = (uint32_t)p.pos.size();
    for (const Vec2& v : poly) {
        p.pos.push_back({ v.x, v.y, z });
        p.nrm.push_back({ 0, 0, up ? 1.0 : -1.0 });
        p.uv.push_back({ v.x / t, v.y / t });
    }
    for (size_t i = 0; i + 2 < tri.size(); i += 3) {
        if (up) { p.idx.push_back(base + tri[i]); p.idx.push_back(base + tri[i + 1]); p.idx.push_back(base + tri[i + 2]); }
        else    { p.idx.push_back(base + tri[i]); p.idx.push_back(base + tri[i + 2]); p.idx.push_back(base + tri[i + 1]); }
    }
}

// A vertical quad over the edge a→b from z0 to z1, facing to the right of a→b.
void verticalFace(Mesh& m, const std::string& key, const Vec2& a, const Vec2& b, double z0, double z1) {
    const Vec2 d = b - a;
    const double L = length(d);
    if (L < 1e-9 || z1 - z0 < 1e-9) return;
    const Vec2 dir = d / L;
    const Vec3 n{ dir.y, -dir.x, 0.0 };
    MeshPart& p = partOf(m, key);
    const double t = tileOf(m, key);
    const double ua = dot(a, dir) / t, ub = dot(b, dir) / t;
    const uint32_t base = (uint32_t)p.pos.size();
    p.pos.push_back({ a.x, a.y, z0 }); p.uv.push_back({ ua, z0 / t });
    p.pos.push_back({ b.x, b.y, z0 }); p.uv.push_back({ ub, z0 / t });
    p.pos.push_back({ b.x, b.y, z1 }); p.uv.push_back({ ub, z1 / t });
    p.pos.push_back({ a.x, a.y, z1 }); p.uv.push_back({ ua, z1 / t });
    for (int i = 0; i < 4; ++i) p.nrm.push_back(n);
    for (uint32_t k : { 0u, 1u, 2u, 0u, 2u, 3u }) p.idx.push_back(base + k);
}

// A prism: `poly` from z0 to z1; side i (poly[i]→poly[i+1]) in `sideKeys[i]`, top and bottom in their own.
void prism(Mesh& m, std::vector<Vec2> poly, double z0, double z1, std::vector<std::string> sideKeys,
           const std::string& topKey, const std::string& bottomKey) {
    const size_t n = poly.size();
    if (n < 3 || z1 - z0 < 1e-9 || std::abs(polygonArea(poly)) < 1e-12) return;
    if (polygonArea(poly) < 0) {
        // Counter-clockwise, so that the right of each edge is outside; the sides keep their keys.
        std::vector<Vec2> q(poly.rbegin(), poly.rend());
        std::vector<std::string> k(n);
        for (size_t i = 0; i < n; ++i) k[i] = sideKeys[i + 1 < n ? n - 2 - i : n - 1];
        poly.swap(q); sideKeys.swap(k);
    }
    horizontalFace(m, bottomKey, poly, z0, false);
    horizontalFace(m, topKey, poly, z1, true);
    for (size_t i = 0; i < n; ++i) verticalFace(m, sideKeys[i], poly[i], poly[(i + 1) % n], z0, z1);
}

double levelElevation(const Plan& plan, int level) {
    return level >= 0 && level < (int)plan.levels.size() ? plan.levels[(size_t)level].elevation : 0.0;
}
double levelHeight(const Plan& plan, int level) {
    return level >= 0 && level < (int)plan.levels.size() ? plan.levels[(size_t)level].height : 3.0;
}

// An opening head's intrados, in (along, above the springing line): from (0, 0) over the apex to (w, 0), the apex in
// the middle point. arch: a half circle of rise `r`; pointed: two arcs of radius w meeting at the apex; both squashed
// vertically to rise r if r is less than their own.
std::vector<Vec2> headCurve(const std::string& head, double w, double r, int kSeg) {
    std::vector<Vec2> c;
    const bool pointed = head == "pointed";
    const double own = pointed ? w * std::sqrt(3.0) * 0.5 : 0.5 * w;
    const double k = own > 0.0 ? r / own : 1.0;
    for (int i = 0; i <= 2 * kSeg; ++i) {
        const bool second = i > kSeg;
        const double t = second ? (double)(2 * kSeg - i) / kSeg : (double)i / kSeg;   // 0 at a springer, 1 at the apex
        Vec2 p;
        if (pointed) {   // the left half is the arc centred on the RIGHT springer (w, 0), from angle 180° to 120°
            const double ang = kPi - t * kPi / 3.0;
            p = { w + w * std::cos(ang), w * std::sin(ang) };
        } else {
            const double ang = kPi - t * kPi * 0.5;
            p = { 0.5 * w + 0.5 * w * std::cos(ang), 0.5 * w * std::sin(ang) };
        }
        if (second) p.x = w - p.x;   // mirrored
        if (i == kSeg) p.x = 0.5 * w;
        c.push_back({ p.x, p.y * k });
    }
    return c;
}

// A planar face (triangles `tri` over `v`), flat-shaded, turned to look along `want`.
void addFace(Mesh& m, const std::string& key, const std::vector<Vec3>& v, const std::vector<Vec2>& uv, const std::vector<uint32_t>& tri, const Vec3& want) {
    if (v.size() < 3) return;
    // The face's normal from its largest triangle (thin slivers give a noisy one).
    Vec3 n{};
    for (size_t i = 0; i + 2 < tri.size(); i += 3) {
        const Vec3 c = crs(sub(v[tri[i + 1]], v[tri[i]]), sub(v[tri[i + 2]], v[tri[i]]));
        if (dot3(c, c) > dot3(n, n)) n = c;
    }
    if (dot3(n, n) < 1e-24) return;
    const bool flip = dot3(n, want) < 0.0;
    const double len = std::sqrt(dot3(n, n));
    n = { n.x / len, n.y / len, n.z / len };
    if (flip) n = { -n.x, -n.y, -n.z };
    MeshPart& p = partOf(m, key);
    const uint32_t base = (uint32_t)p.pos.size();
    for (size_t i = 0; i < v.size(); ++i) { p.pos.push_back(v[i]); p.nrm.push_back(n); p.uv.push_back(uv[i]); }
    for (size_t i = 0; i + 2 < tri.size(); i += 3) {
        p.idx.push_back(base + tri[i]);
        p.idx.push_back(base + (flip ? tri[i + 2] : tri[i + 1]));
        p.idx.push_back(base + (flip ? tri[i + 1] : tri[i + 2]));
    }
}

// A solid made by sweeping `prof` — a polygon in (along, height) with along in [0, w] — through a wall's thickness:
// on the left face the along axis runs l0→l1, on the right face r0→r1; heights from z. Caps in the faces' materials,
// the sides (intrados, joints) in `sideKey`. Each face is turned to look out of the solid.
void profileSolid(Mesh& m, Polygon prof, double w, const Vec2& l0, const Vec2& l1, const Vec2& r0, const Vec2& r1, double z,
                  const std::string& leftKey, const std::string& rightKey, const std::string& sideKey) {
    if (prof.size() < 3 || w <= 0.0 || std::abs(polygonArea(prof)) < 1e-12) return;
    if (polygonArea(prof) < 0) std::reverse(prof.begin(), prof.end());
    auto at = [&](const Vec2& p, bool leftSide) {
        const Vec2 a = leftSide ? l0 : r0, b = leftSide ? l1 : r1;
        const Vec2 q = a + (b - a) * (p.x / w);
        return Vec3{ q.x, q.y, z + p.y };
    };
    const Vec2 d2 = (l1 - l0) / std::max(length(l1 - l0), 1e-12);
    const Vec3 along{ d2.x, d2.y, 0.0 };
    const Vec2 out2 = ((l0 + l1) - (r0 + r1)) * 0.5;
    const Vec3 outLeft{ out2.x, out2.y, 0.0 };   // from the right face to the left one
    auto addPoly = [&](const std::string& key, const std::vector<Vec3>& v, const std::vector<Vec2>& uv, const std::vector<uint32_t>& tri, Vec3 want) {
        addFace(m, key, v, uv, tri, want);
    };
    const std::vector<uint32_t> tri = triangulate(prof);
    for (int s = 0; s < 2; ++s) {   // the two caps, on the wall faces
        const bool lf = s == 0;
        const std::string& key = lf ? leftKey : rightKey;
        const double t = tileOf(m, key);
        std::vector<Vec3> v; std::vector<Vec2> uv;
        for (const Vec2& p : prof) { v.push_back(at(p, lf)); uv.push_back({ dot(Vec2{ v.back().x, v.back().y }, d2) / t, v.back().z / t }); }
        addPoly(key, v, uv, tri, lf ? outLeft : Vec3{ -outLeft.x, -outLeft.y, 0.0 });
    }
    const double t = tileOf(m, sideKey);
    for (size_t i = 0; i < prof.size(); ++i) {   // the sides: each profile edge through the thickness
        const Vec2 a = prof[i], b = prof[(i + 1) % prof.size()];
        if (length(b - a) < 1e-12) continue;
        // Counter-clockwise profile: outside is to the right of a→b, i.e. (db.y, −db.x) in (along, up).
        const Vec2 e = b - a;
        const Vec3 want{ along.x * e.y, along.y * e.y, -e.x };
        const std::vector<Vec3> v{ at(a, true), at(b, true), at(b, false), at(a, false) };
        const double run = length(e) / t, depth = length(out2) / t;
        addPoly(sideKey, v, { { 0, 0 }, { run, 0 }, { run, depth }, { 0, depth } }, { 0, 1, 2, 0, 2, 3 }, want);
    }
}

// The profile of a molding: the outlines on the profile plan's level (x out from the face, y up), each made
// counter-clockwise, with its material key.
struct ProfileShape { Polygon poly; std::string key; };
std::vector<ProfileShape> moldingProfile(Mesh& m, const Plan& plan, const Element& e, const MeshOptions& opt, double& yLo, double& yHi) {
    std::vector<ProfileShape> out;
    yLo = 1e300; yHi = -1e300;
    if (!opt.resolver) return out;
    const std::string abs = std::filesystem::path(resolveRefPath(opt.baseDir, e.ref)).lexically_normal().string();
    if (std::find(opt.stack.begin(), opt.stack.end(), abs) != opt.stack.end()) return out;
    const Plan* prof = opt.resolver(abs);
    if (!prof || prof->levels.empty()) return out;
    const Level& L = prof->levels[(size_t)std::clamp(e.refLevel, 0, (int)prof->levels.size() - 1)];
    MeshOptions po = opt;
    po.planKey = abs;
    po.baseDir = std::filesystem::path(abs).parent_path().string();
    const double s = refScale(e);
    for (const Element& o : L.elements) {
        if (o.kind != Kind::Outline || o.pts.size() < 3) continue;
        ProfileShape ps;
        for (const Vec2& q : o.pts) { ps.poly.push_back(q * s); yLo = std::min(yLo, q.y * s); yHi = std::max(yHi, q.y * s); }
        if (std::abs(polygonArea(ps.poly)) < 1e-12) continue;
        if (polygonArea(ps.poly) < 0) std::reverse(ps.poly.begin(), ps.poly.end());
        ps.key = !e.material.empty() ? useMaterial(m, plan, e.material, opt) : useMaterial(m, *prof, o.material, po);
        out.push_back(std::move(ps));
    }
    return out;
}

void moldingMesh(Mesh& m, const Plan& plan, int level, const Element& e, const MeshOptions& opt) {
    const MoldingPath mp = moldingPath(plan, level, e);
    if (!mp.valid) return;
    double yLo, yHi;
    const std::vector<ProfileShape> shapes = moldingProfile(m, plan, e, opt, yLo, yHi);
    if (shapes.empty()) return;
    const double z0 = levelElevation(plan, level) + e.base;
    // The host's openings cut it where their heights meet the profile's.
    std::vector<std::pair<double, double>> cuts;
    if (mp.host) {
        const double H = mp.host->height > 0.0 ? mp.host->height : levelHeight(plan, level);
        for (const Element* o : mp.openings) {
            const double sill = mp.host->base + std::clamp(o->base, 0.0, H);
            const double top = mp.host->base + (o->height > 0.0 ? std::min(H, o->base + o->height) : H);
            if (e.base + yHi > sill + 1e-9 && e.base + yLo < top - 1e-9) cuts.push_back({ o->along - 0.5 * o->width, o->along + 0.5 * o->width });
        }
    }
    for (const PathRun& run : cutPath(mp.pts, mp.closed, cuts)) {
        const size_t N = run.pos.size();
        if (N < 2) continue;
        const size_t segs = run.closed ? N : N - 1;
        // Distance along the run, for the texture.
        std::vector<double> acc(N + 1, 0.0);
        for (size_t j = 1; j <= N; ++j) acc[j] = acc[j - 1] + length(run.pos[j % N] - run.pos[j - 1]);
        for (const ProfileShape& ps : shapes) {
            const size_t K = ps.poly.size();
            const double t = tileOf(m, ps.key);
            auto at = [&](size_t j, const Vec2& q) {
                const Vec2 p = run.pos[j % N] + run.off[j % N] * (mp.side * (mp.face + q.x));
                return Vec3{ p.x, p.y, z0 + q.y };
            };
            for (size_t j = 0; j < segs; ++j) {
                const Vec2 nrm = perp(run.dir[j]) * mp.side;   // out of the face, on this segment
                const double u0 = acc[j] / t, u1 = acc[j + 1] / t;
                double v = 0.0;
                for (size_t k = 0; k < K; ++k) {
                    const Vec2 a = ps.poly[k], b = ps.poly[(k + 1) % K];
                    const Vec2 d = b - a;
                    const double vl = length(d) / t;
                    if (vl * t < 1e-12) continue;
                    // Counter-clockwise profile: its outside is to the right of a→b, (d.y, −d.x) in (out, up).
                    const Vec3 want{ nrm.x * d.y, nrm.y * d.y, -d.x };
                    addFace(m, ps.key, { at(j, a), at(j + 1, a), at(j + 1, b), at(j, b) },
                            { { u0, v }, { u1, v }, { u1, v + vl }, { u0, v + vl } }, { 0, 1, 2, 0, 2, 3 }, want);
                    v += vl;
                }
            }
            if (!run.closed) {   // the two ends
                const std::vector<uint32_t> tri = triangulate(ps.poly);
                for (int end = 0; end < 2; ++end) {
                    const size_t j = end == 0 ? 0 : N - 1;
                    const Vec2 d = end == 0 ? run.dir.front() * -1.0 : run.dir.back();
                    std::vector<Vec3> v; std::vector<Vec2> uv;
                    for (const Vec2& q : ps.poly) { v.push_back(at(j, q)); uv.push_back({ q.x / t, q.y / t }); }
                    addFace(m, ps.key, v, uv, tri, { d.x, d.y, 0.0 });
                }
            }
        }
    }
}

void wallMesh(Mesh& m, const Plan& plan, int level, const Element& e, const MeshOptions& opt) {
    const double z0 = levelElevation(plan, level) + e.base;
    const double H = e.height > 0.0 ? e.height : levelHeight(plan, level);
    const double z1 = z0 + H;
    const std::string left = useMaterial(m, plan, e.material, opt);
    const std::string right = e.material2.empty() ? left : useMaterial(m, plan, e.material2, opt);
    // Band pieces are {left start, left end, right end, right start}: sides 0 = left face, 2 = right face, 1 and 3 = ends.
    auto piece = [&](const Polygon& q, double a, double b) {
        if (q.size() == 4) prism(m, q, a, b, { left, left, right, left }, left, left);
        else prism(m, q, a, b, std::vector<std::string>(q.size(), left), left, left);
    };
    std::vector<const Element*> ops;
    for (const Element& o : plan.levels[(size_t)level].elements)
        if (o.kind == Kind::Opening && o.host == e.id && o.width > 0.0) ops.push_back(&o);
    for (const Polygon& q : lineBand(e, ops).pieces) piece(q, z0, z1);
    // Under the sill and over the lintel: the band between the jambs (the rest of the line cut away).
    const double L = polylineLength(e.pts, e.closed && e.pts.size() >= 3);
    for (const Element* o : ops) {
        const double a = std::max(0.0, o->along - 0.5 * o->width), b = std::min(L, o->along + 0.5 * o->width);
        if (b - a < 1e-9) continue;
        Element before, after;
        before.kind = after.kind = Kind::Opening;
        before.width = a + 1.0; before.along = 0.5 * (a - 1.0);
        after.width = L + 1.0 - b; after.along = 0.5 * (b + L + 1.0);
        const Band span = lineBand(e, { &before, &after });
        const double sill = std::clamp(o->base, 0.0, H);
        const double top = o->height > 0.0 ? std::min(H, sill + o->height) : H;
        for (const Polygon& q : span.pieces) {
            if (sill > 1e-6) piece(q, z0, z0 + sill);
            if (H - top > 1e-6) piece(q, z0 + top, z1);
        }
        // A curved head: the spandrels, between the curve and the top. Only on a straight span (one band quad).
        const double w = b - a;
        const int chords = archSegments(opt.detail);   // 0: the head drawn flat (far away)
        const double rise = chords <= 0 ? 0.0 : o->head == "arch" ? 0.5 * w : o->head == "pointed" ? w * std::sqrt(3.0) * 0.5 : 0.0;
        if (rise > 0.0 && span.pieces.size() == 1 && span.pieces[0].size() == 4 && top - sill > 1e-6) {
            const double r = std::min(rise, top - sill);       // squashed if the opening is lower than the rise
            const double zs = z0 + top - r;                     // the springing line
            const std::vector<Vec2> curve = headCurve(o->head, w, r, chords);
            const Polygon& q = span.pieces[0];
            const size_t mid = curve.size() / 2;                // the apex
            // (along, height) → each face: left face q0→q1, right face q3→q2.
            Polygon leftHalf{ { 0.0, r } }, rightHalf{ { w, r } };
            for (size_t i = mid; ; --i) { leftHalf.push_back(curve[i]); if (i == 0) break; }
            for (size_t i = mid; i < curve.size(); ++i) rightHalf.push_back(curve[i]);
            for (const Polygon* half : { &leftHalf, &rightHalf })
                profileSolid(m, *half, w, q[0], q[1], q[3], q[2], zs, left, right, left);
        }
    }
}
} // namespace

// ── Pieces by views ──

namespace {
struct ViewPiece {
    std::string name, material;
    uint32_t id = 0;                         // the first view outline's
    const Element* section = nullptr;        // in a plan level
    const Element* front = nullptr;
    const Element* side = nullptr;
};

bool levelUsed(const Level& l, bool visibleOnly) { return !visibleOnly || l.visible; }

std::vector<ViewPiece> viewPieces(const Plan& plan, bool visibleOnly) {
    std::vector<ViewPiece> out;
    std::map<std::string, size_t> byName;
    for (const Level& l : plan.levels) {
        if (!l.isView() || !levelUsed(l, visibleOnly)) continue;
        for (const Element& e : l.elements) {
            if (e.kind != Kind::Outline || e.pts.size() < 3) continue;
            size_t k;
            auto it = e.name.empty() ? byName.end() : byName.find(e.name);
            if (it != byName.end()) k = it->second;
            else {
                out.push_back(ViewPiece{});
                k = out.size() - 1;
                out[k].name = e.name; out[k].id = e.id;
                if (!e.name.empty()) byName[e.name] = k;
            }
            ViewPiece& v = out[k];
            const Element*& slot = l.view == "front" ? v.front : v.side;
            if (!slot) slot = &e;                // a second one with the same name in the same view is ignored
            if (v.material.empty()) v.material = e.material;
        }
    }
    for (const Level& l : plan.levels) {
        if (l.isView() || !levelUsed(l, visibleOnly)) continue;
        for (const Element& e : l.elements) {
            if (e.kind != Kind::Outline || e.pts.size() < 3 || e.name.empty()) continue;
            auto it = byName.find(e.name);
            if (it == byName.end() || out[it->second].section) continue;
            out[it->second].section = &e;
            if (!e.material.empty()) out[it->second].material = e.material;
        }
    }
    return out;
}

// Where the outline is at height `y`, just above it (`side` > 0) or just below (`side` < 0): the leftmost and rightmost
// crossing of the edges that go on that way from `y`, evaluated AT `y` (a step — a horizontal edge — belongs to neither
// side: below it the span is the lower one, above it the upper one). False if the outline is not there.
// Heights closer than this are the same height: the breakpoints are merged with it, so the edges must be chosen with
// it too (two vertices meant to be level often differ by rounding, and then no edge would be "on" at the merged height).
constexpr double kSameHeight = 1e-9;

bool spanAt(const std::vector<Vec2>& poly, double y, int side, double& lo, double& hi) {
    lo = 1e300; hi = -1e300;
    const size_t n = poly.size();
    for (size_t i = 0; i < n; ++i) {
        const Vec2 &a = poly[i], &b = poly[(i + 1) % n];
        const double ylo = std::min(a.y, b.y), yhi = std::max(a.y, b.y);
        if (yhi - ylo < kSameHeight) continue;
        if (side > 0 ? !(ylo <= y + kSameHeight && y + kSameHeight < yhi) : !(ylo < y - kSameHeight && y - kSameHeight <= yhi)) continue;
        const double t = std::clamp((y - a.y) / (b.y - a.y), 0.0, 1.0);
        const double x = a.x + (b.x - a.x) * t;
        lo = std::min(lo, x); hi = std::max(hi, x);
    }
    return lo <= hi;
}

struct Profile {
    std::vector<Vec2> pts;
    bool half = false;                         // on x ≥ 0 touching the axis: mirrored
    double ylo = 0, yhi = 0;
    bool at(double y, int side, double& lo, double& hi) const {
        if (!spanAt(pts, y, side, lo, hi)) return false;
        if (half) lo = -hi;
        return true;
    }
};
Profile profileOf(const Element& e) {
    Profile p;
    p.pts = e.pts;
    double xmin = 1e300;
    p.ylo = 1e300; p.yhi = -1e300;
    for (const Vec2& v : e.pts) { xmin = std::min(xmin, v.x); p.ylo = std::min(p.ylo, v.y); p.yhi = std::max(p.yhi, v.y); }
    p.half = xmin > -1e-6 && xmin < 1e-6;
    return p;
}

Mesh viewSolid(const Plan& plan, const ViewPiece& v, const MeshOptions& opt) {
    Mesh m;
    m.name = v.name;
    if (!v.front && !v.side) return m;
    // The section, counter-clockwise, and its box.
    std::vector<Vec2> sec;
    if (v.section) sec = v.section->pts;
    else {
        const int n = turnedSegments(opt.detail);
        for (int i = 0; i < n; ++i) { const double a = 2 * kPi * i / n; sec.push_back({ 0.5 * std::cos(a), 0.5 * std::sin(a) }); }
    }
    if (polygonArea(sec) < 0) std::reverse(sec.begin(), sec.end());
    Bounds sb;
    for (const Vec2& p : sec) sb.add(p);
    const Vec2 ss = sb.size();
    if (ss.x < 1e-9 || ss.y < 1e-9) return m;
    const Vec2 sc = v.section ? sb.center() : Vec2{ 0, 0 };

    Profile fp, sp;
    if (v.front) fp = profileOf(*v.front);
    if (v.side) sp = profileOf(*v.side);
    double y0 = v.front ? fp.ylo : sp.ylo, y1 = v.front ? fp.yhi : sp.yhi;
    if (v.front && v.side) { y0 = std::max(fp.ylo, sp.ylo); y1 = std::min(fp.yhi, sp.yhi); }
    if (y1 - y0 < 1e-9) return m;

    // The heights where something changes: every vertex of the views. At each, the section just below and just above
    // (a step in the outline is a horizontal ring).
    std::vector<double> ys;
    for (const Element* e : { v.front, v.side }) if (e) for (const Vec2& p : e->pts) if (p.y >= y0 - 1e-12 && p.y <= y1 + 1e-12) ys.push_back(p.y);
    ys.push_back(y0); ys.push_back(y1);
    std::sort(ys.begin(), ys.end());
    ys.erase(std::unique(ys.begin(), ys.end(), [](double a, double b) { return std::abs(a - b) < kSameHeight; }), ys.end());

    struct Slice { double z; Vec2 xr, yr; };   // the box the section fills at z
    auto boxAt = [&](double y, int side, Slice& s) {
        double a = 0, b = 0, c = 0, d = 0;
        const bool hf = v.front && fp.at(y, side, a, b), hs = v.side && sp.at(y, side, c, d);
        if (!hf && !hs) return false;
        if (!hf) { const double w = (d - c) * ss.x / ss.y; a = sc.x - 0.5 * w; b = sc.x + 0.5 * w; }
        if (!hs) { const double w = (b - a) * ss.y / ss.x; c = sc.y - 0.5 * w; d = sc.y + 0.5 * w; }
        s = { y, { a, b }, { c, d } };
        return true;
    };
    std::vector<Slice> slices;
    for (size_t i = 0; i < ys.size(); ++i) {
        Slice below, above;
        const bool hb = i > 0 && boxAt(ys[i], -1, below), ha = i + 1 < ys.size() && boxAt(ys[i], +1, above);
        if (hb) slices.push_back(below);
        if (ha) {
            const bool same = hb && std::abs(above.xr.x - below.xr.x) < 1e-9 && std::abs(above.xr.y - below.xr.y) < 1e-9 &&
                              std::abs(above.yr.x - below.yr.x) < 1e-9 && std::abs(above.yr.y - below.yr.y) < 1e-9;
            if (!same) slices.push_back(above);
        }
    }
    if (slices.size() < 2) return m;

    const std::string key = useMaterial(m, plan, v.material, opt);
    const double tile = tileOf(m, key);
    const size_t n = sec.size(), S = slices.size();
    std::vector<std::vector<Vec3>> P(S, std::vector<Vec3>(n));
    for (size_t s = 0; s < S; ++s)
        for (size_t i = 0; i < n; ++i) {
            const Slice& c = slices[s];
            P[s][i] = { c.xr.x + (sec[i].x - sb.lo.x) / ss.x * (c.xr.y - c.xr.x), c.yr.x + (sec[i].y - sb.lo.y) / ss.y * (c.yr.y - c.yr.x), c.z };
        }
    // Face normals of the side quads (band s between slices s and s+1, edge i), zero where the quad has no area.
    std::vector<std::vector<Vec3>> F(S - 1, std::vector<Vec3>(n));
    for (size_t s = 0; s + 1 < S; ++s)
        for (size_t i = 0; i < n; ++i) {
            const size_t j = (i + 1) % n;
            const Vec3 c = crs(sub(P[s + 1][j], P[s][i]), sub(P[s + 1][i], P[s][j]));
            const double l = std::sqrt(dot3(c, c));
            F[s][i] = l > 1e-14 ? Vec3{ c.x / l, c.y / l, c.z / l } : Vec3{};
        }
    // Smooth across edges flatter than 40° (a round shaft, a torus), sharp otherwise (flute arrises, steps).
    const double crease = std::cos(40.0 * kPi / 180.0);
    auto vertexNormal = [&](size_t s, size_t i, const Vec3& own) {
        Vec3 acc{};
        for (int ds = -1; ds <= 0; ++ds) {
            const long b = (long)s + ds;
            if (b < 0 || b >= (long)S - 1) continue;
            for (int di = -1; di <= 0; ++di) {
                const Vec3& f = F[(size_t)b][(i + n - (size_t)(-di)) % n];
                if (dot3(f, own) > crease) { acc.x += f.x; acc.y += f.y; acc.z += f.z; }
            }
        }
        const double l = std::sqrt(dot3(acc, acc));
        return l > 1e-12 ? Vec3{ acc.x / l, acc.y / l, acc.z / l } : own;
    };
    MeshPart& part = partOf(m, key);
    for (size_t s = 0; s + 1 < S; ++s) {
        double u0 = 0.0, u1 = 0.0;
        for (size_t i = 0; i < n; ++i) {
            const size_t j = (i + 1) % n;
            const Vec3& f = F[s][i];
            const Vec3 e0 = sub(P[s][j], P[s][i]), e1 = sub(P[s + 1][j], P[s + 1][i]);
            const double du0 = std::sqrt(dot3(e0, e0)), du1 = std::sqrt(dot3(e1, e1));
            if (dot3(f, f) < 0.5) { u0 += du0; u1 += du1; continue; }
            const uint32_t base = (uint32_t)part.pos.size();
            const Vec3 q[4] = { P[s][i], P[s][j], P[s + 1][j], P[s + 1][i] };
            const Vec2 t[4] = { { u0 / tile, q[0].z / tile }, { (u0 + du0) / tile, q[1].z / tile }, { (u1 + du1) / tile, q[2].z / tile }, { u1 / tile, q[3].z / tile } };
            const size_t si[4] = { s, s, s + 1, s + 1 }, ii[4] = { i, j, j, i };
            for (int k = 0; k < 4; ++k) { part.pos.push_back(q[k]); part.uv.push_back(t[k]); part.nrm.push_back(vertexNormal(si[k], ii[k], f)); }
            // Two triangles, each kept only if it has area (a section shrunk to a point leaves one).
            auto tri = [&](int a, int b, int c) {
                const Vec3 x = crs(sub(q[b], q[a]), sub(q[c], q[a]));
                if (dot3(x, x) > 1e-24) { part.idx.push_back(base + (uint32_t)a); part.idx.push_back(base + (uint32_t)b); part.idx.push_back(base + (uint32_t)c); }
            };
            tri(0, 1, 2); tri(0, 2, 3);
            u0 += du0; u1 += du1;
        }
    }
    auto cap = [&](size_t s, bool up) {
        std::vector<Vec2> poly(n);
        for (size_t i = 0; i < n; ++i) poly[i] = { P[s][i].x, P[s][i].y };
        if (std::abs(polygonArea(poly)) > 1e-12) horizontalFace(m, key, poly, slices[s].z, up);
    };
    cap(0, false);
    cap(S - 1, true);
    return m;
}
} // namespace

bool isViewSection(const Plan& plan, const Element& e) {
    if (e.kind != Kind::Outline || e.name.empty()) return false;
    const int l = plan.levelOf(e.id);
    if (l < 0 || plan.levels[(size_t)l].isView()) return false;
    for (const Level& L : plan.levels)
        if (L.isView())
            for (const Element& o : L.elements)
                if (o.kind == Kind::Outline && o.name == e.name) return true;
    return false;
}

std::vector<Mesh> viewSolids(const Plan& plan, const MeshOptions& opt) {
    std::vector<Mesh> out;
    for (const ViewPiece& v : viewPieces(plan, opt.visibleOnly)) {
        Mesh m = viewSolid(plan, v, opt);
        if (m.empty()) continue;
        if (m.name.empty()) m.name = "piece " + std::to_string(v.id);
        out.push_back(std::move(m));
    }
    return out;
}

bool hasGeometry(const Element& e) {
    switch (e.kind) {
    case Kind::Line: return (e.thickness > 0.0 && e.pts.size() >= 2) || (isMolding(e) && (e.host || e.pts.size() >= 2));
    case Kind::Outline: return e.pts.size() >= 3;
    case Kind::Ref: return !e.ref.empty() && !e.pts.empty();
    default: return false;
    }
}

namespace {

constexpr double kFloorSlab = 0.2;      // an upper floor's slab (m)
constexpr double kRoofSlab = 0.25;      // a flat roof
constexpr double kRoofSkin = 0.12;      // a slope of a gable roof
constexpr double kEaves = 0.3;          // the gable's overhang past the walls, across the ridge

// The plan level with the lowest floor (views do not count): its outlines lie on the ground.
int lowestLevel(const Plan& plan) {
    int best = -1;
    for (int l = 0; l < (int)plan.levels.size(); ++l)
        if (!plan.levels[(size_t)l].isView() && (best < 0 || plan.levels[(size_t)l].elevation < plan.levels[(size_t)best].elevation)) best = l;
    return best;
}

// The smallest rectangle around `poly` along one of its own edges: centre, long axis (unit), half length, half width.
bool roomRect(const std::vector<Vec2>& poly, Vec2& c, Vec2& u, double& hu, double& hv) {
    double bestA = 1e300;
    for (size_t i = 0; i < poly.size(); ++i) {
        const Vec2 d = poly[(i + 1) % poly.size()] - poly[i];
        if (length(d) < 1e-9) continue;
        const Vec2 a = normalize(d), b = perp(a);
        double lo0 = 1e300, hi0 = -1e300, lo1 = 1e300, hi1 = -1e300;
        for (const Vec2& p : poly) { lo0 = std::min(lo0, dot(p, a)); hi0 = std::max(hi0, dot(p, a)); lo1 = std::min(lo1, dot(p, b)); hi1 = std::max(hi1, dot(p, b)); }
        const double A = (hi0 - lo0) * (hi1 - lo1);
        if (A < bestA - 1e-9) {
            bestA = A;
            const bool longA = hi0 - lo0 >= hi1 - lo1;
            u = longA ? a : b;
            hu = 0.5 * (longA ? hi0 - lo0 : hi1 - lo1);
            hv = 0.5 * (longA ? hi1 - lo1 : hi0 - lo0);
            c = a * (0.5 * (lo0 + hi0)) + b * (0.5 * (lo1 + hi1));
        }
    }
    return bestA < 1e300 && hv > 1e-6;
}

void quad(Mesh& m, const std::string& key, const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d, const Vec3& want) {
    const double t = tileOf(m, key);
    // UV: the face's own plane (two in-plane axes), in tiles.
    const Vec3 e0 = sub(b, a), e1 = sub(d, a);
    const double l0 = std::sqrt(dot3(e0, e0)), l1 = std::sqrt(dot3(e1, e1));
    auto uvOf = [&](const Vec3& p) {
        const Vec3 q = sub(p, a);
        return Vec2{ (l0 > 0 ? dot3(q, e0) / l0 : 0.0) / t, (l1 > 0 ? dot3(q, e1) / l1 : 0.0) / t };
    };
    addFace(m, key, { a, b, c, d }, { uvOf(a), uvOf(b), uvOf(c), uvOf(d) }, { 0, 1, 2, 0, 2, 3 }, want);
}

// A point inside a room (its rectangle's centre if inside, else a vertex-weighted interior sample).
Vec2 roomPoint(const std::vector<Vec2>& poly) {
    Vec2 c{};
    for (const Vec2& p : poly) c += p;
    c = c / (double)poly.size();
    if (pointInPolygon(c, poly)) return c;
    for (size_t i = 1; i + 1 < poly.size(); ++i) {
        const Vec2 t = (poly[0] + poly[i] + poly[i + 1]) / 3.0;
        if (pointInPolygon(t, poly)) return t;
    }
    return c;
}

// The ROOF of the plan (`Plan::roof`): over every room nothing covers.
void roofMesh(Mesh& m, const Plan& plan, const MeshOptions& opt) {
    const bool gable = plan.roof == "gable";
    const std::string rk = useMaterial(m, plan, !plan.roofMaterial.empty() ? plan.roofMaterial : gable ? "roof_tile" : "concrete", opt);
    const double slope = std::tan(std::clamp(plan.roofPitch, 5.0, 70.0) * 3.14159265358979323846 / 180.0);
    auto planLevel = [&](int l) { return (!opt.visibleOnly || plan.levels[(size_t)l].visible) && !plan.levels[(size_t)l].isView(); };
    for (int l = 0; l < (int)plan.levels.size(); ++l) {
        if (!planLevel(l)) continue;
        const Level& L = plan.levels[(size_t)l];
        for (const Element& e : L.elements) {
            if (e.kind != Kind::Outline || e.pts.size() < 3 || e.material.empty() || e.height > 0.0) continue;
            if (auto it = e.data.find("roof"); it != e.data.end() && it->second == "open") continue;
            const Vec2 at = roomPoint(e.pts);
            const double area = std::abs(polygonArea(e.pts));
            bool covered = false;
            // Inside a bigger room of its own level (a pool in its hall, a desk): that room's roof covers it.
            for (const Element& o : L.elements)
                if (&o != &e && o.kind == Kind::Outline && !o.material.empty() && o.pts.size() >= 3 &&
                    std::abs(polygonArea(o.pts)) > area && pointInPolygon(at, o.pts)) { covered = true; break; }
            // Anything over it on a higher level (a room, a void).
            for (int h = 0; h < (int)plan.levels.size() && !covered; ++h) {
                if (!planLevel(h) || plan.levels[(size_t)h].elevation <= L.elevation) continue;
                for (const Element& o : plan.levels[(size_t)h].elements)
                    if (o.kind == Kind::Outline && o.pts.size() >= 3 && pointInPolygon(at, o.pts)) { covered = true; break; }
            }
            if (covered) continue;
            // The top: the smallest closed wall of its level around it (a double-height hall, a lower lobby).
            double top = L.height, wallArea = 1e300;
            std::string wall;
            for (const Element& w : L.elements)
                if (w.kind == Kind::Line && w.closed && w.thickness > 0.0 && w.pts.size() >= 3 && pointInPolygon(at, w.pts)) {
                    const double a = std::abs(polygonArea(w.pts));
                    if (a < wallArea) { wallArea = a; top = w.height > 0.0 ? w.height : L.height; wall = w.material; }
                }
            const double z = L.elevation + top;
            const std::string wk = useMaterial(m, plan, wall.empty() ? (gable ? "roof_tile" : "concrete") : wall, opt);
            if (!gable) { prism(m, e.pts, z, z + kRoofSlab, std::vector<std::string>(e.pts.size(), rk), rk, rk); continue; }
            Vec2 c, u; double hu = 0.0, hv = 0.0;
            if (!roomRect(e.pts, c, u, hu, hv)) continue;
            const Vec2 v = perp(u);
            const double rise = hv * slope;                           // the ridge above the wall top
            const double we = hv + kEaves, ze = z - kEaves * slope;   // the eaves, past the walls
            auto P = [&](double a, double b, double hgt) { const Vec2 p = c + u * a + v * b; return Vec3{ p.x, p.y, hgt }; };
            auto down = [&](const Vec3& p) { return Vec3{ p.x, p.y, p.z - kRoofSkin }; };
            for (int side : { -1, 1 }) {
                // A slope: from its eave (v = side·we) up to the ridge (v = 0), the whole room long; under it the
                // ceiling of the slope and along the eave its fascia.
                const Vec3 a = P(-hu, side * we, ze), b = P(hu, side * we, ze), r1 = P(hu, 0.0, z + rise), r0 = P(-hu, 0.0, z + rise);
                const Vec3 outward{ side * v.x, side * v.y, 1.0 };
                quad(m, rk, a, b, r1, r0, outward);
                quad(m, rk, down(a), down(b), down(r1), down(r0), Vec3{ -outward.x, -outward.y, -1.0 });
                quad(m, rk, a, b, down(b), down(a), Vec3{ side * v.x, side * v.y, 0.0 });
            }
            // The two gable ends: triangles from the wall top to the ridge, in the wall's material, both faces.
            const double t = tileOf(m, wk);
            for (int end : { -1, 1 }) {
                const Vec3 a = P(end * hu, -hv, z), b = P(end * hu, hv, z), r = P(end * hu, 0.0, z + rise);
                const std::vector<Vec2> uv{ { -hv / t, z / t }, { hv / t, z / t }, { 0.0, (z + rise) / t } };
                addFace(m, wk, { a, b, r }, uv, { 0, 1, 2 }, Vec3{ end * u.x, end * u.y, 0.0 });
                addFace(m, wk, { a, b, r }, uv, { 0, 1, 2 }, Vec3{ -end * u.x, -end * u.y, 0.0 });
            }
        }
    }
}

} // namespace

Mesh doorLeafMesh(const Plan& plan, double width, double height, const std::string& head, double thickness,
                  const std::string& material, const MeshOptions& opt) {
    Mesh m;
    m.name = "Door leaf";
    if (width <= 0.0 || height <= 0.0 || thickness <= 0.0) return m;
    const std::string k = useMaterial(m, plan, material, opt);
    // The outline in (along, up): the jambs, and over the springing line the opening's head.
    const int chords = archSegments(opt.detail);
    const double own = head == "arch" ? 0.5 * width : head == "pointed" ? width * std::sqrt(3.0) * 0.5 : 0.0;
    const double rise = chords <= 0 ? 0.0 : std::min(own, height);
    const double spring = height - rise;
    std::vector<Vec2> poly{ { 0.0, 0.0 }, { width, 0.0 } };
    if (rise > 1e-9) {
        const std::vector<Vec2> c = headCurve(head, width, rise, chords);   // (0,0) → apex → (w,0)
        for (size_t i = c.size(); i-- > 0;) poly.push_back({ c[i].x, spring + c[i].y });
    } else {
        poly.push_back({ width, height });
        poly.push_back({ 0.0, height });
    }
    // Extruded through its thickness in the plane, then turned upright: (x, y, z) → (x, z, y). Swapping two axes mirrors,
    // so the triangles turn the other way round to keep facing out.
    prism(m, poly, -0.5 * thickness, 0.5 * thickness, std::vector<std::string>(poly.size(), k), k, k);
    for (MeshPart& part : m.parts) {
        for (Vec3& v : part.pos) std::swap(v.y, v.z);
        for (Vec3& n : part.nrm) std::swap(n.y, n.z);
        for (size_t i = 0; i + 2 < part.idx.size(); i += 3) std::swap(part.idx[i + 1], part.idx[i + 2]);
    }
    return m;
}

Mesh elementMesh(const Plan& plan, int level, const Element& e, const MeshOptions& opt) {
    Mesh m;
    m.name = e.name;
    if (level < 0 || level >= (int)plan.levels.size() || !hasGeometry(e)) return m;
    if (plan.levels[(size_t)level].isView() || isViewSection(plan, e)) return m;   // part of a piece by views
    switch (e.kind) {
    case Kind::Line:
        if (isMolding(e)) { if (opt.detail < 2) moldingMesh(m, plan, level, e, opt); }
        else wallMesh(m, plan, level, e, opt);
        break;
    case Kind::Outline: {
        // A VOID: flat and without a material on an upper floor (the courtyard, the light well seen from that floor):
        // there is no floor there. On the lowest level an outline without a material is still ground (default grey).
        if (e.material.empty() && e.height <= 0.0 && level != lowestLevel(plan)) break;
        const std::string k = useMaterial(m, plan, e.material, opt);
        const double z0 = levelElevation(plan, level) + e.base;
        if (e.height > 0.0) prism(m, e.pts, z0, z0 + e.height, std::vector<std::string>(e.pts.size(), k), k, k);
        else if (level != lowestLevel(plan)) prism(m, e.pts, z0 - kFloorSlab, z0, std::vector<std::string>(e.pts.size(), k), k, k);   // a floor carried over the one below: a slab, its underside the ceiling
        else horizontalFace(m, k, e.pts, z0, true);
        break;
    }
    case Kind::Ref: {
        if (!opt.resolver || !opt.refs) break;
        const std::string abs = std::filesystem::path(resolveRefPath(opt.baseDir, e.ref)).lexically_normal().string();
        if (std::find(opt.stack.begin(), opt.stack.end(), abs) != opt.stack.end()) break;   // a plan inside itself
        const Plan* child = opt.resolver(abs);
        if (!child) break;
        MeshOptions co = opt;
        co.baseDir = std::filesystem::path(abs).parent_path().string();
        co.planKey = abs;
        co.stack.push_back(abs);
        m = planMesh(*child, co);
        m.name = e.name;
        m.transform(e.rotation, { e.pts[0].x, e.pts[0].y, levelElevation(plan, level) }, refScale(e));
        break;
    }
    default: break;
    }
    return m;
}

Mesh planMesh(const Plan& plan, const MeshOptions& opt) {
    Mesh m;
    m.name = plan.name;
    for (int l = 0; l < (int)plan.levels.size(); ++l) {
        if (opt.visibleOnly && !plan.levels[(size_t)l].visible) continue;
        if (plan.levels[(size_t)l].isView()) continue;
        for (const Element& e : plan.levels[(size_t)l].elements)
            if (hasGeometry(e)) m.append(elementMesh(plan, l, e, opt));
    }
    if (!plan.roof.empty()) roofMesh(m, plan, opt);
    for (const Mesh& v : viewSolids(plan, opt)) m.append(v);
    return m;
}

// ── Mesh ──

bool Mesh::empty() const { return triangles() == 0; }

size_t Mesh::triangles() const {
    size_t n = 0;
    for (const MeshPart& p : parts) n += p.idx.size() / 3;
    return n;
}

void Mesh::append(const Mesh& o) {
    for (const auto& kv : o.materials) materials.emplace(kv.first, kv.second);
    for (const MeshPart& src : o.parts) {
        MeshPart& p = partOf(*this, src.key);
        const uint32_t base = (uint32_t)p.pos.size();
        p.pos.insert(p.pos.end(), src.pos.begin(), src.pos.end());
        p.nrm.insert(p.nrm.end(), src.nrm.begin(), src.nrm.end());
        p.uv.insert(p.uv.end(), src.uv.begin(), src.uv.end());
        for (uint32_t i : src.idx) p.idx.push_back(base + i);
    }
}

void Mesh::transform(double deg, const Vec3& d, double scale) {
    const double r = deg * kPi / 180.0, c = std::cos(r) * scale, s = std::sin(r) * scale;
    for (MeshPart& p : parts) {
        for (Vec3& v : p.pos) v = { c * v.x - s * v.y + d.x, s * v.x + c * v.y + d.y, v.z * scale + d.z };   // normals: unchanged by a uniform scale
        for (Vec3& n : p.nrm) n = { (c * n.x - s * n.y) / scale, (s * n.x + c * n.y) / scale, n.z };
    }
}

void Mesh::bounds(Vec3& lo, Vec3& hi) const {
    lo = { 1e300, 1e300, 1e300 }; hi = { -1e300, -1e300, -1e300 };
    for (const MeshPart& p : parts)
        for (const Vec3& v : p.pos) {
            lo = { std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z) };
            hi = { std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z) };
        }
}

double Mesh::volume() const {
    double v = 0.0;
    for (const MeshPart& p : parts)
        for (size_t i = 0; i + 2 < p.idx.size(); i += 3)
            v += dot3(p.pos[p.idx[i]], crs(p.pos[p.idx[i + 1]], p.pos[p.idx[i + 2]]));
    return v / 6.0;
}

double Mesh::area() const {
    double a = 0.0;
    for (const MeshPart& p : parts)
        for (size_t i = 0; i + 2 < p.idx.size(); i += 3) {
            const Vec3 c = crs(sub(p.pos[p.idx[i + 1]], p.pos[p.idx[i]]), sub(p.pos[p.idx[i + 2]], p.pos[p.idx[i]]));
            a += 0.5 * std::sqrt(dot3(c, c));
        }
    return a;
}

// ── Triangulation ──

std::vector<uint32_t> triangulate(const std::vector<Vec2>& poly) {
    std::vector<uint32_t> out;
    const size_t n = poly.size();
    if (n < 3) return out;
    std::vector<uint32_t> V(n);
    for (size_t i = 0; i < n; ++i) V[i] = (uint32_t)i;
    if (polygonArea(poly) < 0) std::reverse(V.begin(), V.end());
    auto inside = [&](const Vec2& p, const Vec2& a, const Vec2& b, const Vec2& c) {
        return cross(b - a, p - a) >= -1e-12 && cross(c - b, p - b) >= -1e-12 && cross(a - c, p - c) >= -1e-12;
    };
    size_t guard = 0;
    while (V.size() > 3 && guard++ < n * n) {
        bool clipped = false;
        for (size_t i = 0; i < V.size(); ++i) {
            const size_t ip = (i + V.size() - 1) % V.size(), in = (i + 1) % V.size();
            const Vec2 &a = poly[V[ip]], &b = poly[V[i]], &c = poly[V[in]];
            const double cr = cross(b - a, c - b);
            if (cr <= 1e-14) {
                if (std::abs(cr) <= 1e-14 && length(c - a) > 0) { V.erase(V.begin() + (long)i); clipped = true; break; }   // collinear: drop it
                continue;   // reflex
            }
            bool ear = true;
            for (size_t k = 0; k < V.size() && ear; ++k) {
                if (k == ip || k == i || k == in) continue;
                const Vec2& p = poly[V[k]];
                if (p == a || p == b || p == c) continue;
                if (inside(p, a, b, c)) ear = false;
            }
            if (!ear) continue;
            out.push_back(V[ip]); out.push_back(V[i]); out.push_back(V[in]);
            V.erase(V.begin() + (long)i);
            clipped = true;
            break;
        }
        if (!clipped) break;   // not simple: give the rest as a fan
    }
    if (V.size() >= 3)
        for (size_t i = 1; i + 1 < V.size(); ++i) { out.push_back(V[0]); out.push_back(V[i]); out.push_back(V[i + 1]); }
    return out;
}

} // namespace plans
