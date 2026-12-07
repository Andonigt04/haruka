#include "plans/plan_elevation.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <tuple>

namespace plans {

namespace {
// From the viewer into the scene, and the depth (larger = farther).
Vec3 lookDir(const std::string& view) { return view == "side" ? Vec3{ -1, 0, 0 } : Vec3{ 0, 1, 0 }; }
double depthOf(const std::string& view, const Vec3& p) { return view == "side" ? -p.x : p.y; }

uint32_t shade(uint32_t rgb, double k) {
    auto ch = [&](int s) { return (uint32_t)std::clamp((int)std::lround(((rgb >> s) & 0xFF) * k), 0, 255) << s; };
    return ch(16) | ch(8) | ch(0);
}

// An edge's key: its two ends rounded to 0.01 mm, in order (faces have their own copies of shared vertices).
using PKey = std::tuple<int64_t, int64_t, int64_t>;
PKey pkey(const Vec3& p) { return { std::llround(p.x * 1e5), std::llround(p.y * 1e5), std::llround(p.z * 1e5) }; }
} // namespace

Vec2 elevationPoint(const std::string& view, const Vec3& p) {
    if (view == "front") return { p.x, p.z };
    if (view == "side") return { p.y, p.z };
    return { p.x, p.y };
}

std::vector<Prim> elevationDrawing(const Mesh& mesh, const std::string& view, double creaseDeg, bool textures) {
    struct Tri { Vec3 a, b, c, n; double depth; const MeshMaterial* mat; };
    const Vec3 look = lookDir(view);
    std::vector<Tri> tris;
    for (const MeshPart& part : mesh.parts) {
        auto mit = mesh.materials.find(part.key);
        const MeshMaterial* mat = mit == mesh.materials.end() ? nullptr : &mit->second;
        for (size_t i = 0; i + 2 < part.idx.size(); i += 3) {
            const Vec3 &a = part.pos[part.idx[i]], &b = part.pos[part.idx[i + 1]], &c = part.pos[part.idx[i + 2]];
            const Vec3 u{ b.x - a.x, b.y - a.y, b.z - a.z }, v{ c.x - a.x, c.y - a.y, c.z - a.z };
            Vec3 n{ u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x };
            const double l = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            if (l < 1e-12) continue;
            n = { n.x / l, n.y / l, n.z / l };
            if (n.x * look.x + n.y * look.y + n.z * look.z > -1e-6) continue;   // facing away or edge-on: not seen
            const Vec3 m{ (a.x + b.x + c.x) / 3, (a.y + b.y + c.y) / 3, (a.z + b.z + c.z) / 3 };
            tris.push_back({ a, b, c, n, depthOf(view, m), mat });
        }
    }
    // Farthest first.
    std::vector<size_t> order(tris.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return tris[x].depth > tris[y].depth; });
    std::vector<size_t> rank(tris.size());
    for (size_t r = 0; r < order.size(); ++r) rank[order[r]] = r;

    // The edges of the seen faces: drawn if only one seen face has it (an outline) or two meet at an angle (a crease).
    // Grouped by sorting (ends rounded and ordered), each drawn edge going with its NEAREST face.
    struct EdgeRec { PKey a, b; uint32_t tri; uint8_t k; };
    std::vector<EdgeRec> recs;
    recs.reserve(tris.size() * 3);
    for (size_t t = 0; t < tris.size(); ++t) {
        const Vec3 v[3] = { tris[t].a, tris[t].b, tris[t].c };
        for (uint8_t k = 0; k < 3; ++k) {
            PKey ka = pkey(v[k]), kb = pkey(v[(k + 1) % 3]);
            if (kb < ka) std::swap(ka, kb);
            recs.push_back({ ka, kb, (uint32_t)t, k });
        }
    }
    std::sort(recs.begin(), recs.end(), [](const EdgeRec& x, const EdgeRec& y) { return x.a != y.a ? x.a < y.a : x.b != y.b ? x.b < y.b : x.tri < y.tri; });
    const double cosCrease = std::cos(creaseDeg * 3.14159265358979323846 / 180.0);
    struct Seg { Vec3 p, q; };
    std::vector<std::vector<Seg>> edgesOf(tris.size());
    for (size_t i = 0; i < recs.size();) {
        size_t j = i + 1;
        while (j < recs.size() && recs[j].a == recs[i].a && recs[j].b == recs[i].b) ++j;
        bool draw = j - i == 1;
        for (size_t x = i; x < j && !draw; ++x)
            for (size_t y = x + 1; y < j && !draw; ++y) {
                const Vec3 &n0 = tris[recs[x].tri].n, &n1 = tris[recs[y].tri].n;
                if (n0.x * n1.x + n0.y * n1.y + n0.z * n1.z < cosCrease) draw = true;
            }
        if (draw) {
            size_t nearest = i;
            for (size_t x = i; x < j; ++x) if (rank[recs[x].tri] > rank[recs[nearest].tri]) nearest = x;
            const Tri& tr = tris[recs[nearest].tri];
            const Vec3 v[3] = { tr.a, tr.b, tr.c };
            const uint8_t k = recs[nearest].k;
            edgesOf[recs[nearest].tri].push_back({ v[k], v[(k + 1) % 3] });
        }
        i = j;
    }

    std::vector<Prim> out;
    out.reserve(tris.size() * 2);
    for (size_t t : order) {
        const Tri& tr = tris[t];
        Prim f;
        f.type = Prim::Type::Fill;
        f.pts = { elevationPoint(view, tr.a), elevationPoint(view, tr.b), elevationPoint(view, tr.c) };
        const double facing = -(tr.n.x * look.x + tr.n.y * look.y + tr.n.z * look.z);   // 1 = square on
        const uint32_t base = tr.mat ? tr.mat->color : 0xB4B4B4;
        const double light = 0.62 + 0.38 * facing;
        f.color = shade(base, light);
        if (textures && tr.mat && !tr.mat->texture.empty()) { f.texture = tr.mat->texture; f.tileM = tr.mat->tile; f.shade = light; }
        out.push_back(std::move(f));
        for (const Seg& e : edgesOf[t]) {
            Prim s;
            s.type = Prim::Type::Stroke;
            s.pts = { elevationPoint(view, e.p), elevationPoint(view, e.q) };
            s.widthMm = 0.13;
            s.color = 0x303030;
            out.push_back(std::move(s));
        }
    }
    return out;
}

} // namespace plans
