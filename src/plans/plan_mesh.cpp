#include "plans/plan_mesh.h"

#include "plans/plan_geometry.h"
#include "plans/plan_roads.h"
#include <functional>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>

namespace plans {

namespace {
constexpr double kPi = 3.14159265358979323846;

Vec3 sub(const Vec3& a, const Vec3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
Vec3 crs(const Vec3& a, const Vec3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
double dot3(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec2 lerp(const Vec2& a, const Vec2& b, double t) { return a + (b - a) * t; }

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

// A solid wall (or a strip of its thickness, faces at `oRight` / `oLeft` from the line): its band raised from the level
// floor, cut through by its openings, with the part under the sill, over the lintel and the spandrels of a curved head.
void solidWall(Mesh& m, const Plan& plan, int level, const Element& e, const std::vector<const Element*>& ops,
               double oRight, double oLeft, const std::string& left, const std::string& right, const MeshOptions& opt) {
    const double z0 = levelElevation(plan, level) + e.base;
    const double H = e.height > 0.0 ? e.height : levelHeight(plan, level);
    const double z1 = z0 + H;
    const bool whole = oRight == -0.5 * e.thickness && oLeft == 0.5 * e.thickness;
    auto band = [&](const std::vector<const Element*>& cuts) { return whole ? lineBand(e, cuts) : bandBetween(e, cuts, oRight, oLeft); };
    // Band pieces are {left start, left end, right end, right start}: sides 0 = left face, 2 = right face, 1 and 3 = ends.
    auto piece = [&](const Polygon& q, double a, double b) {
        if (q.size() == 4) prism(m, q, a, b, { left, left, right, left }, left, left);
        else prism(m, q, a, b, std::vector<std::string>(q.size(), left), left, left);
    };
    for (const Polygon& q : band(ops).pieces) piece(q, z0, z1);
    // Under the sill and over the lintel: the band between the jambs (the rest of the line cut away).
    const double L = polylineLength(e.pts, e.closed && e.pts.size() >= 3);
    for (const Element* o : ops) {
        const double a = std::max(0.0, o->along - 0.5 * o->width), b = std::min(L, o->along + 0.5 * o->width);
        if (b - a < 1e-9) continue;
        Element before, after;
        before.kind = after.kind = Kind::Opening;
        before.width = a + 1.0; before.along = 0.5 * (a - 1.0);
        after.width = L + 1.0 - b; after.along = 0.5 * (b + L + 1.0);
        const Band span = band({ &before, &after });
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

const Material* materialOf(const Plan& plan, const std::string& id) {
    if (const Material* mt = plan.material(id)) return mt;
    static const std::vector<Material> kDefaults = defaultMaterials();
    for (const Material& d : kDefaults) if (d.id == id) return &d;
    return nullptr;
}

// ── Laid walls ──
// A wall whose material has a unit (Material::Unit) is built like the real one: courses of pieces from the floor, every
// other course shifted half a piece, each piece cut flush at the ends and the top and where it meets an opening; arched
// heads turned in voussoirs, flat heads under a lintel; the joints are a mortar core set back from the faces. All of it
// in the line's distance `s` along the wall and the height `y` over its base, then put on the band's faces.

// The line as a path: per vertex the offset that moves it one unit to the left (lineBand's mitre), per segment its start.
struct WallPath {
    std::vector<Vec2> P, off;
    std::vector<double> S;   ///< S[i] = distance where segment i starts; S[segs] = the length
    int segs = 0;
    explicit WallPath(const Element& e) : P(e.pts) {
        const size_t n = P.size();
        const bool closed = e.closed && n >= 3;
        segs = n < 2 ? 0 : (int)(closed ? n : n - 1);
        off.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const bool hasIn = closed || i > 0, hasOut = closed || i + 1 < n;
            const Vec2 dIn = hasIn ? normalize(P[i] - P[(i + n - 1) % n]) : Vec2{};
            const Vec2 dOut = hasOut ? normalize(P[(i + 1) % n] - P[i]) : Vec2{};
            if (hasIn && hasOut) {
                const Vec2 n0 = perp(dIn), n1 = perp(dOut);
                Vec2 md = n0 + n1;
                if (length(md) < 1e-9) md = n0;
                md = normalize(md);
                off[i] = md / std::max(dot(md, n0), 0.25);
            } else off[i] = perp(hasOut ? dOut : dIn);
        }
        S.assign((size_t)segs + 1, 0.0);
        for (int i = 0; i < segs; ++i) S[(size_t)i + 1] = S[(size_t)i] + length(P[(size_t)(i + 1) % n] - P[(size_t)i]);
    }
    double total() const { return S.back(); }
    /// The point at distance `s` (inside segment `i`) moved `o` to the left: like lineBand, the mitre at the segment's ends.
    Vec2 at(int i, double s, double o) const {
        const size_t a = (size_t)i, b = (size_t)(i + 1) % P.size();
        const double segL = S[(size_t)i + 1] - S[(size_t)i];
        const double f = segL > 1e-12 ? (s - S[(size_t)i]) / segL : 0.0;
        if (f <= 1e-9) return P[a] + off[a] * o;
        if (f >= 1.0 - 1e-9) return P[b] + off[b] * o;
        return lerp(P[a], P[b], f) + perp(normalize(P[b] - P[a])) * o;
    }
    /// The segment that holds [a, b] whole, or -1.
    int segmentHolding(double a, double b) const {
        for (int i = 0; i < segs; ++i) if (S[(size_t)i] - 1e-9 <= a && b <= S[(size_t)i + 1] + 1e-9) return i;
        return -1;
    }
};

// What an opening takes out of the courses, in (s, y): between its left and right boundary (each a chain of points going
// up), from its lowest to its highest point. The jambs, then the lintel's or the voussoirs' outline plus a joint.
struct Cut {
    std::vector<Vec2> left, right;
    double lo = 0.0, hi = 0.0, xlo = 0.0, xhi = 0.0;
    void close() {
        lo = 1e300; hi = -1e300; xlo = 1e300; xhi = -1e300;
        for (const auto* c : { &left, &right })
            for (const Vec2& p : *c) { lo = std::min(lo, p.y); hi = std::max(hi, p.y); xlo = std::min(xlo, p.x); xhi = std::max(xhi, p.x); }
    }
};

// The line through the chain's segment that spans y (the first rising one), evaluated at y.
double chainAt(const std::vector<Vec2>& c, double ym, double y) {
    for (size_t k = 0; k + 1 < c.size(); ++k) {
        const Vec2 &p = c[k], &q = c[k + 1];
        if (q.y - p.y > 1e-12 && p.y <= ym && ym <= q.y) return p.x + (q.x - p.x) * (y - p.y) / (q.y - p.y);
    }
    return c.empty() ? 0.0 : c.back().x;
}

// A piece [xa, xb] × [ya, yb] less every cut: the polygons that are left (in (s, y)). Horizontal bands between every height
// where something changes; in each, what is left is a few intervals whose ends move linearly; the same pair of ends in
// consecutive bands is the same polygon, so a piece cut by an arch is one polygon, not a stack.
std::vector<Polygon> cutPiece(double xa, double xb, double ya, double yb, const std::vector<const Cut*>& cuts) {
    std::vector<double> ys{ ya, yb };
    auto addY = [&](double y) { if (y > ya + 1e-9 && y < yb - 1e-9) ys.push_back(y); };
    for (const Cut* c : cuts) {
        for (const auto* ch : { &c->left, &c->right }) {
            for (size_t k = 0; k < ch->size(); ++k) {
                addY((*ch)[k].y);
                if (k + 1 == ch->size()) continue;
                const Vec2 &p = (*ch)[k], &q = (*ch)[k + 1];   // where it crosses the piece's sides
                if (std::abs(q.x - p.x) < 1e-12) continue;
                for (double x : { xa, xb }) {
                    const double t = (x - p.x) / (q.x - p.x);
                    if (t > 0.0 && t < 1.0) addY(p.y + (q.y - p.y) * t);
                }
            }
        }
    }
    std::sort(ys.begin(), ys.end());
    ys.erase(std::unique(ys.begin(), ys.end(), [](double a, double b) { return b - a < 1e-9; }), ys.end());

    struct End { int id; double v0, v1; };                     // a boundary across a band: its x at the bottom and top
    struct Open { int l, r; std::vector<Vec2> lp, rp; bool seen; };
    std::vector<Open> open;
    std::vector<Polygon> out;
    auto finish = [&](Open& o) {
        Polygon poly = o.lp;
        for (size_t i = o.rp.size(); i-- > 0;) poly.push_back(o.rp[i]);
        Polygon clean;
        for (const Vec2& p : poly) if (clean.empty() || length(p - clean.back()) > 1e-9) clean.push_back(p);
        while (clean.size() > 1 && length(clean.front() - clean.back()) < 1e-9) clean.pop_back();
        if (clean.size() >= 3 && std::abs(polygonArea(clean)) > 1e-7) out.push_back(std::move(clean));
    };
    for (size_t k = 0; k + 1 < ys.size(); ++k) {
        const double y0 = ys[k], y1 = ys[k + 1], ym = 0.5 * (y0 + y1);
        std::vector<std::pair<End, End>> iv{ { { -1, xa, xa }, { -2, xb, xb } } };
        for (size_t c = 0; c < cuts.size(); ++c) {
            const Cut& C = *cuts[c];
            if (ym < C.lo || ym > C.hi) continue;
            const End l{ (int)(2 * c), chainAt(C.left, ym, y0), chainAt(C.left, ym, y1) };
            const End r{ (int)(2 * c + 1), chainAt(C.right, ym, y0), chainAt(C.right, ym, y1) };
            const double lm = 0.5 * (l.v0 + l.v1), rm = 0.5 * (r.v0 + r.v1);
            std::vector<std::pair<End, End>> next;
            for (const auto& [A, B] : iv) {
                const double am = 0.5 * (A.v0 + A.v1), bm = 0.5 * (B.v0 + B.v1);
                if (rm <= am || lm >= bm) { next.push_back({ A, B }); continue; }
                if (lm > am) next.push_back({ A, l });
                if (rm < bm) next.push_back({ r, B });
            }
            iv.swap(next);
        }
        for (Open& o : open) o.seen = false;
        for (const auto& [A, B] : iv) {
            if (B.v0 - A.v0 < 1e-9 && B.v1 - A.v1 < 1e-9) continue;
            Open* o = nullptr;
            for (Open& c : open) if (!c.seen && c.l == A.id && c.r == B.id) { o = &c; break; }
            if (!o) {
                open.push_back({ A.id, B.id, { { A.v0, y0 } }, { { B.v0, y0 } }, false });
                o = &open.back();
            }
            o->lp.push_back({ A.v1, y1 });
            o->rp.push_back({ B.v1, y1 });
            o->seen = true;
        }
        for (size_t i = open.size(); i-- > 0;)
            if (!open[i].seen) { finish(open[i]); open.erase(open.begin() + (std::ptrdiff_t)i); }
    }
    for (Open& o : open) finish(o);
    return out;
}

// A polygon in (s, y) lying in segment `i` of `path` → a solid through the strip between `oRight` and `oLeft`: its faces,
// or (opt.pieces) a piece kept as data.
void wallPiece(Mesh& m, const WallPath& path, int i, Polygon poly, double oRight, double oLeft, double z0, const std::string& key,
               const MeshOptions& opt) {
    double lo = 1e300, hi = -1e300;
    for (const Vec2& p : poly) { lo = std::min(lo, p.x); hi = std::max(hi, p.x); }
    if (hi - lo < 1e-6 || poly.size() < 3 || std::abs(polygonArea(poly)) < 1e-12) return;
    for (Vec2& p : poly) p.x -= lo;
    const Vec2 l0 = path.at(i, lo, oLeft), l1 = path.at(i, hi, oLeft), r0 = path.at(i, lo, oRight), r1 = path.at(i, hi, oRight);
    if (!opt.pieces) { profileSolid(m, poly, hi - lo, l0, l1, r0, r1, z0, key, key, key); return; }
    MeshPiece pc;
    pc.key = key;
    const double w = hi - lo;
    for (const Vec2& p : poly) {
        const Vec2 a = l0 + (l1 - l0) * (p.x / w), b = r0 + (r1 - r0) * (p.x / w);
        pc.a.push_back({ a.x, a.y, z0 + p.y });
        pc.b.push_back({ b.x, b.y, z0 + p.y });
    }
    m.pieces.push_back(std::move(pc));
}

// An opening's outline as a cut, `rr` bigger all round (the mortar's), heads in `chords` chords.
Cut openingCut(const Element& o, double L, double H, double rr, int chords) {
    Cut c;
    const double a = std::max(0.0, o.along - 0.5 * o.width) - rr, b = std::min(L, o.along + 0.5 * o.width) + rr;
    const double w = b - a;
    const double sill0 = std::clamp(o.base, 0.0, H);
    const double sill = sill0 <= 1e-9 ? 0.0 : std::max(0.0, sill0 - rr);
    const double top = (o.height > 0.0 ? std::min(H, sill0 + o.height) : H) + rr;
    const double rise = chords <= 0 ? 0.0 : o.head == "arch" ? 0.5 * w : o.head == "pointed" ? w * std::sqrt(3.0) * 0.5 : 0.0;
    c.left = { { a, sill } };
    c.right = { { b, sill } };
    if (rise > 0.0 && top - sill > 1e-6) {
        const double r = std::min(rise, top - sill), zs = top - r;
        std::vector<Vec2> in = headCurve(o.head, w, r, chords);
        for (Vec2& p : in) p = { a + p.x, zs + p.y };
        c.left.push_back({ a, zs });
        c.right.push_back({ b, zs });
        const size_t mid = in.size() / 2;
        for (size_t k = 1; k <= mid; ++k) c.left.push_back(in[k]);
        for (size_t k = in.size() - 2; k >= mid; --k) { c.right.push_back(in[k]); if (k == 0) break; }
    } else {
        c.left.push_back({ a, top });
        c.right.push_back({ b, top });
    }
    c.close();
    return c;
}

// A strip of the wall between `oRight` and `oLeft` (plaster, a mortar core) as PIECES: each segment's whole height, less
// the openings (`rr` bigger). Only with opt.pieces (as faces, solidWall draws it).
void stripPieces(Mesh& m, const Plan& plan, int level, const Element& e, const std::vector<const Element*>& ops, double oRight,
                 double oLeft, const std::string& key, double rr, const MeshOptions& opt) {
    const WallPath path(e);
    const double L = path.total();
    if (path.segs == 0 || L < 1e-9 || oLeft - oRight < 1e-9) return;
    const double z0 = levelElevation(plan, level) + e.base;
    const double H = e.height > 0.0 ? e.height : levelHeight(plan, level);
    std::vector<Cut> cuts;
    for (const Element* o : ops) if (o->width > 1e-9) cuts.push_back(openingCut(*o, L, H, rr, archSegments(opt.detail)));
    for (int i = 0; i < path.segs; ++i) {
        const double sa = path.S[(size_t)i], sb = path.S[(size_t)i + 1];
        std::vector<const Cut*> near;
        for (const Cut& c : cuts) if (c.xhi > sa && c.xlo < sb) near.push_back(&c);
        if (near.empty()) wallPiece(m, path, i, { { sa, 0.0 }, { sb, 0.0 }, { sb, H }, { sa, H } }, oRight, oLeft, z0, key, opt);
        else for (Polygon& p : cutPiece(sa, sb, 0.0, H, near)) wallPiece(m, path, i, std::move(p), oRight, oLeft, z0, key, opt);
    }
}

// The courses of `unit` between the faces at `oRight` / `oLeft`, in material `key`, with their openings.
void laidWythe(Mesh& m, const Plan& plan, int level, const Element& e, const std::vector<const Element*>& ops,
               const Material::Unit& unit, double oRight, double oLeft, const std::string& key, const MeshOptions& opt) {
    const WallPath path(e);
    const double L = path.total();
    if (path.segs == 0 || L < 1e-9) return;
    const double z0 = levelElevation(plan, level) + e.base;
    const double H = e.height > 0.0 ? e.height : levelHeight(plan, level);
    const int rows = std::max(1, (int)std::llround(H / unit.height));
    const double rowH = H / rows, j = unit.joint, jh = 0.5 * j;

    auto emit = [&](int i, Polygon poly) { wallPiece(m, path, i, std::move(poly), oRight, oLeft, z0, key, opt); };

    std::vector<Cut> cuts;
    cuts.reserve(ops.size());
    for (const Element* o : ops) {
        const double a = std::max(0.0, o->along - 0.5 * o->width), b = std::min(L, o->along + 0.5 * o->width);
        if (b - a < 1e-9) continue;
        const double w = b - a;
        const double sill = std::clamp(o->base, 0.0, H);
        const double top = o->height > 0.0 ? std::min(H, sill + o->height) : H;
        const int seg = path.segmentHolding(a, b);
        Cut c;
        c.left = { { a, sill } };
        c.right = { { b, sill } };
        const double rise = o->head == "arch" ? 0.5 * w : o->head == "pointed" ? w * std::sqrt(3.0) * 0.5 : 0.0;
        // The ring of voussoirs: as deep as a piece is long (half of it), never past the top of the wall.
        const double ring = std::min(std::max(unit.height, 0.5 * unit.len), H - top);
        if (rise > 0.0 && seg >= 0 && top - sill > 1e-6) {
            const double r = std::min(rise, top - sill), zs = top - r;
            // Voussoirs about one course thick along the intrados.
            const std::vector<Vec2> probe = headCurve(o->head, w, r, 16);
            double half = 0.0;
            for (size_t k = 0; k + 1 <= probe.size() / 2; ++k) half += length(probe[k + 1] - probe[k]);
            const int n = std::clamp((int)std::llround(half / unit.height), 2, 48);
            std::vector<Vec2> in = headCurve(o->head, w, r, n);
            for (Vec2& p : in) p = { a + p.x, zs + p.y };
            c.left.push_back({ a, zs });
            c.right.push_back({ b, zs });
            if (ring > 0.02) {
                // Outward normals of the intrados (away from the opening): the ring and the cut are offsets along them.
                const Vec2 centre{ a + 0.5 * w, zs };
                std::vector<Vec2> nrm(in.size());
                for (size_t k = 0; k < in.size(); ++k) {
                    const Vec2 t = in[std::min(k + 1, in.size() - 1)] - in[k == 0 ? 0 : k - 1];
                    Vec2 nn = normalize(Vec2{ t.y, -t.x });
                    if (dot(nn, in[k] - centre) < 0.0) nn = nn * -1.0;
                    nrm[k] = nn;
                }
                for (size_t k = 0; k + 1 < in.size(); ++k) {
                    const Vec2 i0 = in[k], i1 = in[k + 1], e0 = in[k] + nrm[k] * ring, e1 = in[k + 1] + nrm[k + 1] * ring;
                    // The joint between voussoirs: each gives up half of it at both sides.
                    auto pull = [&](Vec2 p, Vec2 q) { const double d = length(q - p); return d > j ? p + (q - p) * (jh / d) : p; };
                    emit(seg, { pull(i0, i1), pull(i1, i0), pull(e1, e0), pull(e0, e1) });
                }
                const size_t mid = in.size() / 2;
                for (size_t k = 0; k <= mid; ++k) c.left.push_back(in[k] + nrm[k] * (ring + j));
                for (size_t k = in.size() - 1; k >= mid; --k) { c.right.push_back(in[k] + nrm[k] * (ring + j)); if (k == 0) break; }
            } else {
                const size_t mid = in.size() / 2;
                for (size_t k = 1; k <= mid; ++k) c.left.push_back(in[k]);
                for (size_t k = in.size() - 2; k >= mid; --k) { c.right.push_back(in[k]); if (k == 0) break; }
            }
        } else if (seg >= 0 && ring > 0.02) {
            // A flat head: a lintel one course high, bearing on the wall at both sides.
            const double bear = std::clamp(0.15 * w, 0.1, 0.3);
            const double lh = std::min(rowH, H - top);
            emit(seg, { { a - bear + jh, top }, { b + bear - jh, top }, { b + bear - jh, top + lh - (top + lh < H - 1e-9 ? jh : 0.0) },
                        { a - bear + jh, top + lh - (top + lh < H - 1e-9 ? jh : 0.0) } });
            const double ty = std::min(H, top + lh + jh);
            c.left.insert(c.left.end(), { { a, top }, { a - bear, top }, { a - bear, ty } });
            c.right.insert(c.right.end(), { { b, top }, { b + bear, top }, { b + bear, ty } });
        } else {
            c.left.push_back({ a, top });
            c.right.push_back({ b, top });
        }
        c.close();
        cuts.push_back(std::move(c));
    }

    for (int r = 0; r < rows; ++r) {
        const double y0 = r * rowH + (r > 0 ? jh : 0.0), y1 = (r + 1) * rowH - (r + 1 < rows ? jh : 0.0);
        if (y1 - y0 < 1e-6) continue;
        const double shift = unit.bond && (r & 1) ? 0.5 * unit.len : 0.0;
        for (double x = -shift; x < L - 1e-9; x += unit.len) {
            double xa = std::max(0.0, x + jh), xb = std::min(L, x + unit.len - jh);
            // A joint ON a corner: the piece ends ON the vertex (its mitre), not cut square half a joint off it — that
            // left a triangle of the outer face empty on both sides (always at the seam of a closed wall).
            for (int i = 0; i <= path.segs; ++i) {
                const double s = path.S[(size_t)i];
                if (std::abs(xa - s) <= jh + 1e-9) xa = s;
                if (std::abs(xb - s) <= jh + 1e-9) xb = s;
            }
            if (xb - xa < 0.02) continue;
            std::vector<const Cut*> near;
            for (const Cut& c : cuts) if (c.xhi > xa && c.xlo < xb && c.hi > y0 && c.lo < y1) near.push_back(&c);
            for (int i = 0; i < path.segs; ++i) {   // a piece over a corner: one part on each side of the mitre
                const double sa = std::max(xa, path.S[(size_t)i]), sb = std::min(xb, path.S[(size_t)i + 1]);
                if (sb - sa < 1e-6) continue;
                if (near.empty()) emit(i, { { sa, y0 }, { sb, y0 }, { sb, y1 }, { sa, y1 } });
                else for (Polygon& p : cutPiece(sa, sb, y0, y1, near)) emit(i, std::move(p));
            }
        }
    }
    (void)opt;
}

void wallMesh(Mesh& m, const Plan& plan, int level, const Element& e, const MeshOptions& opt) {
    const std::string left = useMaterial(m, plan, e.material, opt);
    const std::string right = e.material2.empty() ? left : useMaterial(m, plan, e.material2, opt);
    std::vector<const Element*> ops;
    for (const Element& o : plan.levels[(size_t)level].elements)
        if (o.kind == Kind::Opening && o.host == e.id && o.width > 0.0) ops.push_back(&o);
    const double h = 0.5 * e.thickness;

    // Laid in pieces (full detail only: far away a wall is one block with its texture). Each face says what is behind
    // it: its own pieces (a laid material), or a 2 cm finish over the masonry of its `core` (plaster on brick).
    struct Face { const Material* laid = nullptr; bool finish = false; };
    auto faceOf = [&](const std::string& id) {
        Face f;
        const Material* mt = materialOf(plan, id);
        if (!mt) return f;
        if (mt->unit.laid()) { f.laid = mt; return f; }
        if (!mt->core.empty()) if (const Material* c = materialOf(plan, mt->core); c && c->unit.laid()) { f.laid = c; f.finish = true; }
        return f;
    };
    const Face fl = faceOf(e.material), fr = e.material2.empty() ? fl : faceOf(e.material2);
    if (!opt.laid || opt.detail > 0 || (!fl.laid && !fr.laid)) { solidWall(m, plan, level, e, ops, -h, h, left, right, opt); return; }

    // The strips through the thickness: the finishes on their faces (continuous, 2 cm), then the masonry between — one
    // wythe, or two (half each) if the faces are different laid materials; a face of another material that is not laid
    // and has no core is a finish too, over the other face's masonry.
    struct Strip { double oR, oL; const Material* mat; std::string key; };
    std::vector<Strip> strips;
    const double rT = std::min(0.02, 0.25 * e.thickness);
    const bool finL = fl.finish || !fl.laid, finR = fr.finish || !fr.laid;
    const double inL = finL ? h - rT : h, inR = finR ? -h + rT : -h;
    if (finL) strips.push_back({ h - rT, h, nullptr, left });
    if (finR) strips.push_back({ -h, -h + rT, nullptr, right });
    // The masonry: a face laid by itself decides (stone with plaster on it is a stone wall); a core only when no face is.
    const Material* ownL = fl.finish ? nullptr : fl.laid;
    const Material* ownR = fr.finish ? nullptr : fr.laid;
    const Material* ml = ownL ? ownL : ownR ? ownR : (fl.laid ? fl.laid : fr.laid);
    const Material* mr = ownR ? ownR : ml;
    const std::string kl = useMaterial(m, plan, ml->id, opt), kr = useMaterial(m, plan, mr->id, opt);
    if (ml == mr) strips.push_back({ inR, inL, ml, kl });
    else { const double mid = 0.5 * (inL + inR); strips.push_back({ mid, inL, ml, kl }); strips.push_back({ inR, mid, mr, kr }); }

    for (const Strip& st : strips) {
        if (!st.mat) {
            if (opt.pieces) stripPieces(m, plan, level, e, ops, st.oR, st.oL, st.key, 0.0, opt);
            else solidWall(m, plan, level, e, ops, st.oR, st.oL, st.key, st.key, opt);
            continue;
        }
        const Material::Unit& u = st.mat->unit;
        const double rec = u.joint > 0.0 ? std::min(std::max(1.5 * u.joint, 0.008), 0.25 * (st.oL - st.oR)) : 0.0;
        const bool faceL = st.oL >= h - 1e-9, faceR = st.oR <= -h + 1e-9;   // only the faces that show are set back (not under a finish)
        laidWythe(m, plan, level, e, ops, u, st.oR, st.oL, st.key, opt);
        // The mortar: a core set back from the faces by about the joint, so the joints read as recessed lines. Its
        // openings are a little bigger, so it never shows on (or fights with) the jambs and the intrados.
        if (u.joint <= 0.0) continue;
        const double cR = st.oR + (faceR ? rec : 0.0), cL = st.oL - (faceL ? rec : 0.0);
        if (opt.pieces) { stripPieces(m, plan, level, e, ops, cR, cL, useMaterial(m, plan, u.mortar, opt), rec, opt); continue; }
        std::vector<Element> wider;
        wider.reserve(ops.size());
        for (const Element* o : ops) {
            Element w = *o;
            w.width += 2.0 * rec;
            const double top = o->height > 0.0 ? o->base + o->height : 0.0;
            w.base = std::max(0.0, o->base - rec);
            if (top > 0.0) w.height = top + rec - w.base;
            wider.push_back(w);
        }
        std::vector<const Element*> wops;
        for (const Element& w : wider) wops.push_back(&w);
        const std::string mk = useMaterial(m, plan, u.mortar, opt);
        solidWall(m, plan, level, e, wops, cR, cL, mk, mk, opt);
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

// FAR AWAY, LESS (detail > 0): a closed outline simplified (Douglas–Peucker) to `tol`, never losing the points on the
// axis (x = 0: a half profile is mirrored about them). What a view piece's profile keeps at a distance.
std::vector<Vec2> simplifyRing(const std::vector<Vec2>& pts, double tol) {
    const size_t n = pts.size();
    if (n <= 4 || tol <= 0.0) return pts;
    std::vector<char> keep(n, 0);
    for (size_t i = 0; i < n; ++i) keep[i] = std::abs(pts[i].x) < 1e-6;   // on the axis
    // Anchors: the axis points, or else the two farthest apart (a ring needs two to split into chains).
    std::vector<size_t> anchors;
    for (size_t i = 0; i < n; ++i) if (keep[i]) anchors.push_back(i);
    if (anchors.size() < 2) {
        size_t a = 0, b = 0; double best = -1.0;
        for (size_t i = 0; i < n; ++i) for (size_t j = i + 1; j < n; ++j) {
            const double dx = pts[i].x - pts[j].x, dy = pts[i].y - pts[j].y, d = dx * dx + dy * dy;
            if (d > best) { best = d; a = i; b = j; }
        }
        anchors = { a, b };
        keep[a] = keep[b] = 1;
    }
    std::function<void(size_t, size_t)> dp = [&](size_t i, size_t j) {   // the chain i → j going forward (mod n)
        const size_t len = (j + n - i) % n;
        if (len < 2) return;
        const Vec2 a = pts[i], b = pts[j], ab = b - a;
        const double l2 = std::max(ab.x * ab.x + ab.y * ab.y, 1e-30);
        double worst = -1.0; size_t at = i;
        for (size_t k = (i + 1) % n; k != j; k = (k + 1) % n) {
            const Vec2 ap = pts[k] - a;
            const double t = std::clamp((ap.x * ab.x + ap.y * ab.y) / l2, 0.0, 1.0);
            const Vec2 e = ap - ab * t;
            const double d = std::sqrt(e.x * e.x + e.y * e.y);
            if (d > worst) { worst = d; at = k; }
        }
        if (worst > tol) { keep[at] = 1; dp(i, at); dp(at, j); }
    };
    for (size_t k = 0; k < anchors.size(); ++k) dp(anchors[k], anchors[(k + 1) % anchors.size()]);
    std::vector<Vec2> out;
    for (size_t i = 0; i < n; ++i) if (keep[i]) out.push_back(pts[i]);
    return out.size() >= 3 ? out : pts;
}

// FAR AWAY, a section of many points (flutes, a moulded plan) as what it looks like from there: its convex outline,
// `count` points evenly round it (a fluted shaft is a round one at a distance). One already that small stays as is.
std::vector<Vec2> farSection(const std::vector<Vec2>& sec, int count) {
    if ((int)sec.size() <= count) return sec;
    std::vector<Vec2> hull = convexHull(sec);
    if ((int)hull.size() <= count || hull.size() < 3) return hull;
    double per = 0.0;
    for (size_t i = 0; i < hull.size(); ++i) { const Vec2 d = hull[(i + 1) % hull.size()] - hull[i]; per += std::sqrt(d.x * d.x + d.y * d.y); }
    std::vector<Vec2> out;
    size_t e = 0; double at = 0.0, edgeStart = 0.0;
    for (int k = 0; k < count; ++k) {
        const double want = per * k / count;
        for (;;) {
            const Vec2 d = hull[(e + 1) % hull.size()] - hull[e];
            const double l = std::sqrt(d.x * d.x + d.y * d.y);
            if (want <= edgeStart + l || e + 1 >= hull.size()) { const double t = l > 1e-12 ? (want - edgeStart) / l : 0.0; out.push_back(hull[e] + d * std::clamp(t, 0.0, 1.0)); break; }
            edgeStart += l; ++e;
        }
        (void)at;
    }
    return out;
}

Mesh viewSolid(const Plan& plan, const ViewPiece& v, const MeshOptions& opt) {
    Mesh m;
    m.name = v.name;
    if (!v.front && !v.side) return m;
    // The section, counter-clockwise, and its box. Far away (detail > 0) a section of many points becomes its outline
    // with the turned count (16, 8): before, flutes kept every point at every distance (a column 10 k triangles far).
    std::vector<Vec2> sec;
    if (v.section) sec = opt.detail > 0 ? farSection(v.section->pts, turnedSegments(opt.detail)) : v.section->pts;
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

    // The profiles, far away simplified to a share of their height (1 % at detail 1, 3 % at 2): each kept vertex is a
    // ring of the section, so a capital of a hundred heights cost a hundred rings at every distance.
    Element frontFar, sideFar;
    const Element* frontEl = v.front, * sideEl = v.side;
    if (opt.detail > 0) {
        const double share = opt.detail == 1 ? 0.01 : 0.03;
        auto far = [&](const Element* e, Element& out) -> const Element* {
            if (!e) return nullptr;
            double lo = 1e300, hi = -1e300;
            for (const Vec2& q : e->pts) { lo = std::min(lo, q.y); hi = std::max(hi, q.y); }
            out = *e;
            out.pts = simplifyRing(e->pts, share * std::max(hi - lo, 1e-9));
            return &out;
        };
        frontEl = far(v.front, frontFar);
        sideEl = far(v.side, sideFar);
    }
    Profile fp, sp;
    if (frontEl) fp = profileOf(*frontEl);
    if (sideEl) sp = profileOf(*sideEl);
    double y0 = v.front ? fp.ylo : sp.ylo, y1 = v.front ? fp.yhi : sp.yhi;
    if (v.front && v.side) { y0 = std::max(fp.ylo, sp.ylo); y1 = std::min(fp.yhi, sp.yhi); }
    if (y1 - y0 < 1e-9) return m;

    // The heights where something changes: every vertex of the views. At each, the section just below and just above
    // (a step in the outline is a horizontal ring).
    std::vector<double> ys;
    for (const Element* e : { frontEl, sideEl }) if (e) for (const Vec2& p : e->pts) if (p.y >= y0 - 1e-12 && p.y <= y1 + 1e-12) ys.push_back(p.y);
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
// The ground floor's slab: its top at the floor, its edges this far down, no underside (it sits in the ground). The
// game export levels the ground under a building a little BELOW its floor (plan_game.h kFloorAboveGroundM, 10 cm): a
// floor exactly at the levelled ground fought it in the depth buffer and the terrain showed through in patches
// (12-12, Andoni: "terreno que sobrepasa el suelo"); the edges hide the gap between the walls and the ground.
constexpr double kGroundSlab = 0.3;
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
            // Inside a bigger room of its own level (a pool in its hall, a desk): that room's roof covers it. Not an OPEN
            // one (a courtyard): a pavilion in a courtyard has its own roof (the library's rotunda in its cloister, 12-12).
            for (const Element& o : L.elements) {
                if (&o == &e || o.kind != Kind::Outline || o.material.empty() || o.pts.size() < 3) continue;
                if (auto it = o.data.find("roof"); it != o.data.end() && it->second == "open") continue;
                if (std::abs(polygonArea(o.pts)) > area && pointInPolygon(at, o.pts)) { covered = true; break; }
            }
            // Anything over it on a higher level: a FLOOR (its slab is the ceiling) or a VOID. A void is a COURTYARD by
            // default (the upper level's hole over an open patio: no roof). A void marked closed (data roof = closed) is
            // the hole of a DOUBLE-HEIGHT INTERIOR (a rotunda under its gallery ring, an auditorium under its boxes): the
            // room goes up through it and is roofed over the highest such void, at that level's top. ⚠️ Without that
            // mark, every double-height interior drawn with a void was open to the sky (12-12, Andoni: "techos que
            // falta": the library's rotunda, the House of Union's auditorium; plan test `testRealPlans`, ceilings).
            int roofLevel = l;
            for (int h = 0; h < (int)plan.levels.size() && !covered; ++h) {
                if (!planLevel(h) || plan.levels[(size_t)h].elevation <= L.elevation) continue;
                for (const Element& o : plan.levels[(size_t)h].elements) {
                    if (o.kind != Kind::Outline || o.pts.size() < 3 || !pointInPolygon(at, o.pts)) continue;
                    const bool isVoid = o.material.empty() && o.height <= 0.0;
                    auto it = o.data.find("roof");
                    if (!isVoid || it == o.data.end() || it->second != "closed") { covered = true; break; }
                    if (plan.levels[(size_t)h].elevation > plan.levels[(size_t)roofLevel].elevation) roofLevel = h;
                }
            }
            if (covered) continue;
            // The top: the smallest closed wall around it on the level it is roofed at (a double-height hall, a lower lobby).
            const Level& RL = plan.levels[(size_t)roofLevel];
            double top = RL.height, wallArea = 1e300;
            std::string wall;
            for (const Element& w : RL.elements)
                if (w.kind == Kind::Line && w.closed && w.thickness > 0.0 && !isRoad(w) && w.pts.size() >= 3 && pointInPolygon(at, w.pts)) {
                    const double a = std::abs(polygonArea(w.pts));
                    if (a < wallArea) { wallArea = a; top = w.height > 0.0 ? w.height : RL.height; wall = w.material; }
                }
            const double z = RL.elevation + top;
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

// ── Floors ──
// Floor outlines of one level that overlap lay ONE floor: the outline drawn later wins (what the 2D shows on top), the
// earlier ones are cut around it. Two floors at the same height used to be laid on top of each other and fought in the
// depth buffer (12-12, Andoni: "las tablas y suelo se sobreponen": the exchange's wooden stalls on the hall's slab, the
// baths' pools on their mosaic, the library's rotunda on the ambulatory on the cloister). A floor of a LAID material
// (Material::Unit: boards, flagstones, marble) is laid like a wall: its pieces in rows along the room, every other row
// shifted half a piece, on a bed of the unit's mortar (what shows in the joints, and from below the ceiling).

constexpr double kFloorCourse = 0.04;   // the laid pieces of a floor (boards, flagstones): their thickness (m)

// A strip of a floor in a frame (x along the room, y across): between y0 and y1, from the left edge (xl0 at y0 → xl1 at
// y1) to the right edge (xr0 → xr1).
struct FloorTrap { double y0, y1, xl0, xl1, xr0, xr1; };

Vec2 toFrame(const Vec2& p, const Vec2& u) { return { dot(p, u), dot(p, perp(u)) }; }
Vec2 fromFrame(const Vec2& p, const Vec2& u) { return u * p.x + perp(u) * p.y; }

// The part of `polys[0]` that none of `polys[1..]` covers, as strips across y (exact, no overlap): every vertex and
// every crossing of two outlines' edges starts a strip, and so does each y of `breaks` (the rows of laid pieces).
// Within a strip no two edges cross, so who covers what between two neighbouring edges is decided at its middle.
std::vector<FloorTrap> uncoveredStrips(const std::vector<std::vector<Vec2>>& polys, std::vector<double> breaks) {
    struct Edge { Vec2 a, b; int poly; };
    std::vector<Edge> edges;
    double ymin = 1e300, ymax = -1e300;
    for (const Vec2& p : polys[0]) { ymin = std::min(ymin, p.y); ymax = std::max(ymax, p.y); }
    std::vector<double> ys = std::move(breaks);
    for (size_t k = 0; k < polys.size(); ++k) {
        const std::vector<Vec2>& q = polys[k];
        for (size_t i = 0; i < q.size(); ++i) {
            const Vec2 a = q[i], b = q[(i + 1) % q.size()];
            ys.push_back(a.y);
            if (std::abs(b.y - a.y) > 1e-12) edges.push_back({ a, b, (int)k });
        }
    }
    for (size_t i = 0; i < edges.size(); ++i)
        for (size_t j = i + 1; j < edges.size(); ++j) {
            if (edges[i].poly == edges[j].poly) continue;
            const Vec2 p = edges[i].a, r = edges[i].b - p, q = edges[j].a, s = edges[j].b - q;
            const double den = r.x * s.y - r.y * s.x;
            if (std::abs(den) < 1e-15) continue;
            const Vec2 qp = q - p;
            const double t = (qp.x * s.y - qp.y * s.x) / den, w = (qp.x * r.y - qp.y * r.x) / den;
            if (t > 1e-12 && t < 1 - 1e-12 && w > 1e-12 && w < 1 - 1e-12) ys.push_back(p.y + r.y * t);
        }
    std::sort(ys.begin(), ys.end());
    std::vector<double> cuts;
    for (double y : ys)
        if (y > ymin - 1e-12 && y < ymax + 1e-12 && (cuts.empty() || y - cuts.back() > 1e-9)) cuts.push_back(std::clamp(y, ymin, ymax));

    std::vector<FloorTrap> out;
    struct Cross { double x0, x1, xm; int poly; };
    std::vector<Cross> cr;
    std::vector<char> inside(polys.size());
    for (size_t s = 0; s + 1 < cuts.size(); ++s) {
        const double y0 = cuts[s], y1 = cuts[s + 1], ym = 0.5 * (y0 + y1);
        cr.clear();
        for (const Edge& e : edges) {
            const double lo = std::min(e.a.y, e.b.y), hi = std::max(e.a.y, e.b.y);
            if (lo > ym || hi < ym) continue;
            auto xAt = [&](double y) { return e.a.x + (e.b.x - e.a.x) * (y - e.a.y) / (e.b.y - e.a.y); };
            cr.push_back({ xAt(y0), xAt(y1), xAt(ym), e.poly });
        }
        std::sort(cr.begin(), cr.end(), [](const Cross& a, const Cross& b) { return a.xm < b.xm; });
        std::fill(inside.begin(), inside.end(), 0);
        bool open = false;   // the last strip pushed ends at crossing i (extend it)
        for (size_t i = 0; i + 1 < cr.size(); ++i) {
            inside[(size_t)cr[i].poly] ^= 1;
            bool own = inside[0] != 0;
            for (size_t k = 1; own && k < inside.size(); ++k) own = !inside[k];
            if (!own || cr[i + 1].xm - cr[i].xm < 1e-12) { open = own && open; continue; }
            if (open) { out.back().xr0 = cr[i + 1].x0; out.back().xr1 = cr[i + 1].x1; }
            else out.push_back({ y0, y1, cr[i].x0, cr[i].x1, cr[i + 1].x0, cr[i + 1].x1 });
            open = true;
        }
    }
    return out;
}

// A convex polygon (in the frame) cut to xa ≤ x ≤ xb.
std::vector<Vec2> clipX(const std::vector<Vec2>& poly, double xa, double xb) {
    auto half = [](const std::vector<Vec2>& in, double x, double sgn) {
        std::vector<Vec2> o;
        for (size_t i = 0; i < in.size(); ++i) {
            const Vec2 a = in[i], b = in[(i + 1) % in.size()];
            const double da = sgn * (a.x - x), db = sgn * (b.x - x);
            if (da >= 0) o.push_back(a);
            if ((da >= 0) != (db >= 0)) o.push_back(a + (b - a) * (da / (da - db)));
        }
        return o;
    };
    std::vector<Vec2> p = half(poly, xa, 1.0);
    return p.size() < 3 ? p : half(p, xb, -1.0);
}

std::vector<Vec2> trapPoly(const FloorTrap& t) { return { { t.xl0, t.y0 }, { t.xr0, t.y0 }, { t.xr1, t.y1 }, { t.xl1, t.y1 } }; }

// A floor piece: `poly` (frame, convex) from z0 to z1 — kept as data (opt.pieces) or as its faces.
void floorPiece(Mesh& m, const std::vector<Vec2>& poly, const Vec2& u, double z0, double z1, const std::string& key,
                const MeshOptions& opt) {
    if (poly.size() < 3 || std::abs(polygonArea(poly)) < 1e-8 || z1 - z0 < 1e-9) return;
    std::vector<Vec2> w;
    w.reserve(poly.size());
    for (const Vec2& p : poly) w.push_back(fromFrame(p, u));
    if (!opt.pieces) { prism(m, w, z0, z1, std::vector<std::string>(w.size(), key), key, key); return; }
    MeshPiece pc;
    pc.key = key;
    for (const Vec2& p : w) { pc.a.push_back({ p.x, p.y, z0 }); pc.b.push_back({ p.x, p.y, z1 }); }
    m.pieces.push_back(std::move(pc));
}

// The floor outline `e` (index `idx` of `level`): its top at `z0`, `slab` deep; `underside` = closed below (an upper floor,
// whose underside is the ceiling of the room below) or open (the ground floor, which sits in the ground).
void floorMesh(Mesh& m, const Plan& plan, int level, size_t idx, const Element& e, double z0, double slab, bool underside,
               const std::string& key, const MeshOptions& opt) {
    const std::vector<Element>& els = plan.levels[(size_t)level].elements;
    const int lowest = lowestLevel(plan);
    // What covers it: every LATER floor outline of the level, not above it (a raised one stands on it), and every later
    // VOID (no floor there: the light well).
    Bounds bb;
    for (const Vec2& p : e.pts) bb.add(p);
    std::vector<const Element*> cuts;
    std::vector<bool> isVoid;
    for (size_t j = idx + 1; j < els.size(); ++j) {
        const Element& o = els[j];
        if (o.kind != Kind::Outline || o.pts.size() < 3 || o.height > 0.0 || o.base > e.base + 1e-6 || isViewSection(plan, o)) continue;
        if (isTerrainZone(o) && o.material.empty()) continue;   // shapes the terrain, lays no floor
        Bounds ob;
        for (const Vec2& p : o.pts) ob.add(p);
        if (ob.hi.x <= bb.lo.x || ob.lo.x >= bb.hi.x || ob.hi.y <= bb.lo.y || ob.lo.y >= bb.hi.y) continue;
        cuts.push_back(&o);
        isVoid.push_back(o.material.empty() && level != lowest);
    }

    const Material* mt = materialOf(plan, e.material);
    const bool laid = opt.laid && opt.detail == 0 && mt && mt->unit.laid() && slab > kFloorCourse;
    if (!laid && cuts.empty()) {   // the plain floor (unchanged)
        if (underside) prism(m, e.pts, z0 - slab, z0, std::vector<std::string>(e.pts.size(), key), key, key);
        else {
            std::vector<Vec2> poly = e.pts;
            if (polygonArea(poly) < 0) std::reverse(poly.begin(), poly.end());
            horizontalFace(m, key, poly, z0, true);
            for (size_t i = 0; i < poly.size(); ++i) verticalFace(m, key, poly[i], poly[(i + 1) % poly.size()], z0 - slab, z0);
        }
        return;
    }

    // The frame: x along the room's long side (the rows of a laid floor run along it).
    Vec2 c, u{ 1.0, 0.0 };
    double hu = 0, hv = 0;
    if (laid && !roomRect(e.pts, c, u, hu, hv)) u = { 1.0, 0.0 };
    std::vector<std::vector<Vec2>> polys;
    polys.reserve(cuts.size() + 1);
    auto addPoly = [&](const std::vector<Vec2>& pts) { polys.emplace_back(); for (const Vec2& p : pts) polys.back().push_back(toFrame(p, u)); };
    addPoly(e.pts);
    for (const Element* o : cuts) addPoly(o->pts);
    const std::vector<FloorTrap> whole = uncoveredStrips(polys, {});

    if (laid) {
        const Material::Unit& un = mt->unit;
        const double jh = 0.5 * un.joint;
        double xmin = 1e300, xmax = -1e300, ymin = 1e300, ymax = -1e300;
        for (const Vec2& p : polys[0]) { xmin = std::min(xmin, p.x); xmax = std::max(xmax, p.x); ymin = std::min(ymin, p.y); ymax = std::max(ymax, p.y); }
        const int rows = std::max(1, (int)std::ceil((ymax - ymin) / un.height - 1e-9));
        std::vector<double> breaks;
        for (int r = 0; r < rows; ++r) { breaks.push_back(ymin + r * un.height + jh); breaks.push_back(ymin + (r + 1) * un.height - jh); }
        const std::vector<FloorTrap> strips = uncoveredStrips(polys, std::move(breaks));
        for (const FloorTrap& t : strips) {
            const double ym = 0.5 * (t.y0 + t.y1) - ymin;
            const int r = (int)std::floor(ym / un.height);
            const double inRow = ym - r * un.height;
            if (inRow < jh || inRow > un.height - jh) continue;   // a joint between rows
            const double off = un.bond && (r & 1) ? 0.5 * un.len : 0.0;
            const std::vector<Vec2> tp = trapPoly(t);
            const double lo = std::min(t.xl0, t.xl1), hi = std::max(t.xr0, t.xr1);
            for (double x = xmin - off + std::floor((lo - xmin + off) / un.len) * un.len; x < hi; x += un.len)
                floorPiece(m, clipX(tp, x + jh, x + un.len - jh), u, z0 - kFloorCourse, z0, key, opt);
        }
        // The bed under the pieces, in the unit's mortar.
        const std::string bed = useMaterial(m, plan, un.mortar, opt);
        // Every piece has its own sides (kept as data, the game bakes away the buried ones), the void's rim included.
        for (const FloorTrap& t : whole) floorPiece(m, trapPoly(t), u, z0 - slab, z0 - kFloorCourse, bed, opt);
        return;
    }
    for (const FloorTrap& t : whole) {
        std::vector<Vec2> w;
        for (const Vec2& p : trapPoly(t)) w.push_back(fromFrame(p, u));
        horizontalFace(m, key, w, z0, true);
        if (underside) horizontalFace(m, key, w, z0 - slab, false);
    }

    // The sides of a solid floor: its own edges where no later floor covers them, and the rim of every void cut out.
    auto coveredAt = [&](const Vec2& p) {
        for (const Element* o : cuts) if (pointInPolygon(p, o->pts) && distToPolyline(p, o->pts, true) > 1e-6) return true;
        return false;
    };
    auto pieces = [&](const std::vector<Vec2>& poly, std::vector<const std::vector<Vec2>*> against, auto&& emit) {
        for (size_t i = 0; i < poly.size(); ++i) {
            const Vec2 a = poly[i], b = poly[(i + 1) % poly.size()], r = b - a;
            std::vector<double> ts{ 0.0, 1.0 };
            for (const std::vector<Vec2>* q : against)
                for (size_t j = 0; j < q->size(); ++j) {
                    const Vec2 p = (*q)[j], s = (*q)[(j + 1) % q->size()] - p, qp = p - a;
                    const double den = r.x * s.y - r.y * s.x;
                    if (std::abs(den) < 1e-15) continue;
                    const double t = (qp.x * s.y - qp.y * s.x) / den, w = (qp.x * r.y - qp.y * r.x) / den;
                    if (t > 0 && t < 1 && w >= 0 && w <= 1) ts.push_back(t);
                }
            std::sort(ts.begin(), ts.end());
            for (size_t k = 0; k + 1 < ts.size(); ++k)
                if (ts[k + 1] - ts[k] > 1e-9) emit(a + r * ts[k], a + r * ts[k + 1]);
        }
    };
    std::vector<Vec2> own = e.pts;
    if (polygonArea(own) < 0) std::reverse(own.begin(), own.end());
    std::vector<const std::vector<Vec2>*> cutPts;
    for (const Element* o : cuts) cutPts.push_back(&o->pts);
    pieces(own, cutPts, [&](const Vec2& a, const Vec2& b) {
        if (!coveredAt((a + b) * 0.5)) verticalFace(m, key, a, b, z0 - slab, z0);
    });
    for (size_t k = 0; k < cuts.size(); ++k) {
        if (!isVoid[k]) continue;
        std::vector<Vec2> rim = cuts[k]->pts;
        if (polygonArea(rim) > 0) std::reverse(rim.begin(), rim.end());   // clockwise: each face looks into the void
        std::vector<const std::vector<Vec2>*> against{ &e.pts };
        for (size_t j = 0; j < cuts.size(); ++j) if (j != k) against.push_back(&cuts[j]->pts);
        pieces(rim, against, [&](const Vec2& a, const Vec2& b) {
            const Vec2 mid = (a + b) * 0.5;
            if (!pointInPolygon(mid, e.pts) || distToPolyline(mid, e.pts, true) < 1e-6) return;
            for (size_t j = k + 1; j < cuts.size(); ++j) if (pointInPolygon(mid, cuts[j]->pts)) return;   // a later floor fills it again
            verticalFace(m, key, a, b, z0 - slab, z0);
        });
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

// A ROAD (plan_roads.h): its paving as it lies on the ground — the field and the edge bands along its turned axis, in
// their materials, a hand above the level's floor. The pieces themselves are the game's (the plan draws them zoomed in).
static std::vector<Polygon> roadStrip(const RoadLayout& r, double o0, double o1) {
    std::vector<Polygon> out;
    const size_t m = r.axis.size();
    for (size_t i = 0; i + 1 < m; i += 24) {
        const size_t j = std::min(m - 1, i + 24);
        Polygon p;
        for (size_t k = i; k <= j; ++k) p.push_back(r.axis[k] + r.normal[k] * o0);
        for (size_t k = j + 1; k-- > i;) p.push_back(r.axis[k] + r.normal[k] * o1);
        out.push_back(std::move(p));
    }
    return out;
}

void roadMesh(Mesh& m, const Plan& plan, int level, const Element& e, const MeshOptions& opt) {
    const RoadLayout r = roadAxis(plan, e);
    if (r.axis.size() < 2) return;
    const double z = levelElevation(plan, level) + e.base + 0.10, h = 0.5 * r.width;
    double ew = r.mats.size() > 2 ? roadEdgeWidth(e) : 0.0;
    if (r.width <= 3.0 * ew) ew = 0.0;
    const std::string field = useMaterial(m, plan, e.material.empty() ? std::string("paving") : e.material, opt);
    for (const Polygon& p : roadStrip(r, -h + ew, h - ew)) horizontalFace(m, field, p, z, true);
    if (ew > 0.0) {
        const std::string edge = useMaterial(m, plan, r.mats[2].id, opt);
        for (const Polygon& p : roadStrip(r, -h, -h + ew)) horizontalFace(m, edge, p, z, true);
        for (const Polygon& p : roadStrip(r, h - ew, h)) horizontalFace(m, edge, p, z, true);
    }
    // Its JUNCTION CORNERS (it is the later road there): the field up to the arc, the kerb along it — a hair above the
    // bands they meet.
    const std::vector<RoadLayout> roads = layoutRoadAxes(plan, plan.levels[(size_t)level]);
    size_t self = roads.size();
    for (size_t k = 0; k < roads.size(); ++k) if (roads[k].id == e.id) self = k;
    if (self == roads.size()) return;
    for (const RoadJunctionCorner& j : roadJunctions(roads)) {
        if (j.minor != self) continue;
        horizontalFace(m, field, junctionField(j), z + 0.005, true);
        if (j.kerb > 0.0) {
            const RoadLayout& K = roads[self].kerb > 0.0 ? roads[self] : roads[j.major];
            horizontalFace(m, useMaterial(m, plan, K.mats[2].id, opt), junctionKerb(j), z + 0.005, true);
        }
    }
}

Mesh elementMesh(const Plan& plan, int level, const Element& e, const MeshOptions& opt) {
    Mesh m;
    m.name = e.name;
    if (level < 0 || level >= (int)plan.levels.size() || !hasGeometry(e)) return m;
    if (plan.levels[(size_t)level].isView() || isViewSection(plan, e)) return m;   // part of a piece by views
    switch (e.kind) {
    case Kind::Line:
        if (isMolding(e)) { if (opt.detail < 2) moldingMesh(m, plan, level, e, opt); }
        else if (isRoad(e)) roadMesh(m, plan, level, e, opt);
        else wallMesh(m, plan, level, e, opt);
        break;
    case Kind::Outline: {
        if (isTerrainZone(e) && e.material.empty()) break;   // a zone of the terrain: it shapes the ground, lays no floor
        // A VOID: flat and without a material on an upper floor (the courtyard, the light well seen from that floor):
        // there is no floor there. On the lowest level an outline without a material is still ground (default grey).
        if (e.material.empty() && e.height <= 0.0 && level != lowestLevel(plan)) break;
        const std::string k = useMaterial(m, plan, e.material, opt);
        const double z0 = levelElevation(plan, level) + e.base;
        if (e.height > 0.0) prism(m, e.pts, z0, z0 + e.height, std::vector<std::string>(e.pts.size(), k), k, k);
        else {
            // Its place in the level decides what lies on top of it (floorMesh: the later outline wins); a copy of an
            // element not in the plan has nothing over it.
            const std::vector<Element>& els = plan.levels[(size_t)level].elements;
            size_t idx = els.size();
            for (size_t i = 0; i < els.size() && idx == els.size(); ++i) if (&els[i] == &e || (els[i].id == e.id && els[i].kind == e.kind)) idx = i;
            // An upper floor: a slab whose underside is the ceiling below; the ground floor: the slab's top and edges
            // (see kGroundSlab).
            const bool upper = level != lowestLevel(plan);
            floorMesh(m, plan, level, idx, e, z0, upper ? kFloorSlab : kGroundSlab, upper, k, opt);
        }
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
        m.transform(e.rotation, { e.pts[0].x, e.pts[0].y, levelElevation(plan, level) + e.base }, refScale(e));   // `base`: raised (on pillars)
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

bool Mesh::empty() const { return triangles() == 0 && pieces.empty(); }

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
    pieces.insert(pieces.end(), o.pieces.begin(), o.pieces.end());
}

void Mesh::transform(double deg, const Vec3& d, double scale) {
    const double r = deg * kPi / 180.0, c = std::cos(r) * scale, s = std::sin(r) * scale;
    for (MeshPart& p : parts) {
        for (Vec3& v : p.pos) v = { c * v.x - s * v.y + d.x, s * v.x + c * v.y + d.y, v.z * scale + d.z };   // normals: unchanged by a uniform scale
        for (Vec3& n : p.nrm) n = { (c * n.x - s * n.y) / scale, (s * n.x + c * n.y) / scale, n.z };
    }
    for (MeshPiece& p : pieces)
        for (auto* cap : { &p.a, &p.b })
            for (Vec3& v : *cap) v = { c * v.x - s * v.y + d.x, s * v.x + c * v.y + d.y, v.z * scale + d.z };
}

void Mesh::bounds(Vec3& lo, Vec3& hi) const {
    lo = { 1e300, 1e300, 1e300 }; hi = { -1e300, -1e300, -1e300 };
    auto add = [&](const Vec3& v) {
        lo = { std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z) };
        hi = { std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z) };
    };
    for (const MeshPart& p : parts) for (const Vec3& v : p.pos) add(v);
    for (const MeshPiece& p : pieces) { for (const Vec3& v : p.a) add(v); for (const Vec3& v : p.b) add(v); }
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

bool isTerrainZone(const Element& e) {
    if (e.kind != Kind::Outline || e.pts.size() < 3) return false;
    const auto it = e.data.find("ground");
    if (it == e.data.end()) return false;
    char* end = nullptr;
    const double v = std::strtod(it->second.c_str(), &end);
    return end != it->second.c_str() && std::isfinite(v);
}

std::vector<std::vector<Vec2>> convexPieces(const std::vector<Vec2>& polyIn, size_t maxVerts) {
    std::vector<Vec2> poly = polyIn;
    if (poly.size() < 3 || maxVerts < 3) return {};
    if (polygonArea(poly) < 0) std::reverse(poly.begin(), poly.end());
    const std::vector<uint32_t> tri = triangulate(poly);
    std::vector<std::vector<uint32_t>> parts;
    for (size_t i = 0; i + 2 < tri.size(); i += 3) parts.push_back({ tri[i], tri[i + 1], tri[i + 2] });
    auto convex = [&](const std::vector<uint32_t>& q) {
        for (size_t i = 0; i < q.size(); ++i) {
            const Vec2 a = poly[q[i]], b = poly[q[(i + 1) % q.size()]], c = poly[q[(i + 2) % q.size()]];
            if ((b.x - a.x) * (c.y - b.y) - (b.y - a.y) * (c.x - b.x) < -1e-9) return false;
        }
        return true;
    };
    // Merge two parts across a shared edge (a→b in one, b→a in the other) while convex and small enough.
    for (bool merged = true; merged;) {
        merged = false;
        for (size_t p = 0; p < parts.size() && !merged; ++p)
            for (size_t q = p + 1; q < parts.size() && !merged; ++q) {
                const std::vector<uint32_t> &P = parts[p], &Q = parts[q];
                if (P.size() + Q.size() - 2 > maxVerts) continue;
                for (size_t i = 0; i < P.size() && !merged; ++i) {
                    const uint32_t a = P[i], b = P[(i + 1) % P.size()];
                    for (size_t j = 0; j < Q.size(); ++j) {
                        if (Q[j] != b || Q[(j + 1) % Q.size()] != a) continue;
                        std::vector<uint32_t> m;
                        for (size_t k = 0; k < P.size(); ++k) m.push_back(P[(i + 1 + k) % P.size()]);          // b … a
                        for (size_t k = 2; k < Q.size(); ++k) m.push_back(Q[(j + k) % Q.size()]);              // after a … before b
                        if (convex(m)) { parts[p] = std::move(m); parts.erase(parts.begin() + (long)q); merged = true; }
                        break;
                    }
                }
            }
    }
    std::vector<std::vector<Vec2>> out;
    for (const auto& q : parts) { out.emplace_back(); for (uint32_t i : q) out.back().push_back(poly[i]); }
    return out;
}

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
