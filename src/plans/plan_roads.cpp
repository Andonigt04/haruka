/**
 * @file plan_roads.cpp
 * @brief Roads of a plan: axis with turned corners, pieces in road coordinates, cut at crossings. See plan_roads.h.
 */
#include "plans/plan_roads.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <numeric>
#include <unordered_map>

namespace plans {

namespace {

constexpr double kPi = 3.14159265358979323846;

double srgbToLinear(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }

double num(const Element& e, const char* key, double def) {
    const auto it = e.data.find(key);
    if (it == e.data.end() || it->second.empty()) return def;
    char* end = nullptr;
    const double v = std::strtod(it->second.c_str(), &end);
    return end != it->second.c_str() ? v : def;
}

const Material* findMaterial(const Plan& plan, const std::string& id) {
    if (const Material* m = plan.material(id)) return m;
    static const std::vector<Material> palette = defaultMaterials();
    for (const Material& m : palette) if (m.id == id) return &m;
    return nullptr;
}

// ── Convex clipping in (s, o) ───────────────────────────────────────────────────────────────────────────────────────
// A half-plane {p : dot(p, n) <= d}.
struct Half { Vec2 n; double d; };

std::vector<Vec2> clip(const std::vector<Vec2>& poly, const Half& h) {
    std::vector<Vec2> out;
    const size_t n = poly.size();
    if (n < 3) return out;
    out.reserve(n + 2);
    for (size_t i = 0; i < n; ++i) {
        const Vec2& a = poly[i];
        const Vec2& b = poly[(i + 1) % n];
        const double da = dot(a, h.n) - h.d, db = dot(b, h.n) - h.d;
        if (da <= 0.0) out.push_back(a);
        if ((da < 0.0 && db > 0.0) || (da > 0.0 && db < 0.0)) out.push_back(a + (b - a) * (da / (da - db)));
    }
    return out.size() >= 3 ? out : std::vector<Vec2>{};
}

double area(const std::vector<Vec2>& p) {
    double a = 0.0;
    for (size_t i = 0; i < p.size(); ++i) a += cross(p[i], p[(i + 1) % p.size()]);
    return 0.5 * a;
}

// The segments of the roads already laid, by cells: who may cut a new piece.
struct SegGrid {
    static constexpr double kCell = 16.0;
    struct Seg { uint32_t road, i; };
    std::unordered_map<uint64_t, std::vector<Seg>> cells;
    double maxHalf = 0.0;
    static uint64_t key(int64_t x, int64_t y) { return ((uint64_t)(uint32_t)x << 32) | (uint32_t)y; }
    void add(const RoadLayout& r, uint32_t ri) {
        maxHalf = std::max(maxHalf, 0.5 * r.width);
        for (size_t i = 0; i + 1 < r.axis.size(); ++i) {
            const Vec2 a = r.axis[i], b = r.axis[i + 1];
            const int64_t x0 = (int64_t)std::floor(std::min(a.x, b.x) / kCell), x1 = (int64_t)std::floor(std::max(a.x, b.x) / kCell);
            const int64_t y0 = (int64_t)std::floor(std::min(a.y, b.y) / kCell), y1 = (int64_t)std::floor(std::max(a.y, b.y) / kCell);
            for (int64_t x = x0; x <= x1; ++x)
                for (int64_t y = y0; y <= y1; ++y) cells[key(x, y)].push_back({ ri, (uint32_t)i });
        }
    }
};

} // namespace

bool isRoad(const Element& e) {
    if (e.kind != Kind::Line || e.pts.size() < 2) return false;
    const auto it = e.data.find("road");
    return it != e.data.end() && !it->second.empty();
}

// ── Axis ────────────────────────────────────────────────────────────────────────────────────────────────────────────

std::vector<Vec2> filletAxis(const std::vector<Vec2>& in, bool closed, double radiusCap, double maxStepM, double maxTurnDeg) {
    // Drop repeated points (and a closing point equal to the first).
    std::vector<Vec2> P;
    for (const Vec2& v : in) if (P.empty() || length(v - P.back()) > 1e-6) P.push_back(v);
    if (closed && P.size() > 1 && length(P.front() - P.back()) < 1e-6) P.pop_back();
    const size_t n = P.size();
    if (n < 2) return P;
    if (n < 3) closed = false;
    const size_t segs = closed ? n : n - 1;
    auto segLen = [&](size_t i) { return length(P[(i + 1) % n] - P[i]); };
    // Each corner: where its arc starts and ends (A on the incoming segment, B on the outgoing), its centre and radius.
    struct Corner { bool arc = false; Vec2 A, B, C; double R = 0, a0 = 0, sweep = 0; };
    std::vector<Corner> K(n);
    for (size_t i = 0; i < n; ++i) {
        if (!closed && (i == 0 || i == n - 1)) continue;
        const size_t ip = (i + n - 1) % n, in_ = (i + 1) % n;
        const Vec2 d1 = normalize(P[i] - P[ip]), d2 = normalize(P[in_] - P[i]);
        const double turn = std::atan2(cross(d1, d2), dot(d1, d2));   // signed, left positive
        const double th = std::abs(turn);
        if (th < 1e-4 || th > kPi - 1e-3) continue;
        // The arc's tangent length: at most half of each neighbouring segment (a whole one where it ends the line).
        const double lp = segLen(ip) * ((!closed && ip == 0) ? 1.0 : 0.5);
        const double ln = segLen(i) * ((!closed && i + 1 == n - 1) ? 1.0 : 0.5);
        const double tanH = std::tan(0.5 * th);
        double R = std::min(lp, ln) / tanH;
        if (radiusCap > 0.0) R = std::min(R, radiusCap);
        const double t = R * tanH;
        Corner& c = K[i];
        c.arc = true; c.R = R;
        c.A = P[i] - d1 * t; c.B = P[i] + d2 * t;
        const Vec2 toC = perp(d1) * (turn > 0 ? 1.0 : -1.0);
        c.C = c.A + toC * R;
        const Vec2 r0 = c.A - c.C;
        c.a0 = std::atan2(r0.y, r0.x);
        c.sweep = turn;   // the radius turns as the tangent does
    }
    const double maxTurn = maxTurnDeg * kPi / 180.0;
    std::vector<Vec2> out;
    auto push = [&](const Vec2& v) { if (out.empty() || length(v - out.back()) > 1e-6) out.push_back(v); };
    auto straight = [&](const Vec2 a, const Vec2 b) {   // a is already in `out` (BY VALUE: `push` may move `out`)
        const double L = length(b - a);
        const int m = std::max(1, (int)std::ceil(L / maxStepM - 1e-9));
        for (int k = 1; k <= m; ++k) push(a + (b - a) * ((double)k / m));
    };
    auto arc = [&](const Corner& c) {   // from A (already in `out`) to B
        const int m = std::max(1, (int)std::ceil(std::max(std::abs(c.sweep) / maxTurn, std::abs(c.sweep) * c.R / maxStepM) - 1e-9));
        for (int k = 1; k <= m; ++k) {
            const double a = c.a0 + c.sweep * ((double)k / m);
            push(c.C + Vec2{ std::cos(a), std::sin(a) } * c.R);
        }
        out.back() = c.B;
    };
    auto entry = [&](size_t i) { return K[i].arc ? K[i].A : P[i]; };
    auto exit_ = [&](size_t i) { return K[i].arc ? K[i].B : P[i]; };
    if (!closed) {
        push(P[0]);
        for (size_t i = 1; i < n; ++i) {
            straight(out.back(), entry(i));
            if (K[i].arc) arc(K[i]);
        }
    } else {
        push(exit_(0));
        for (size_t k = 1; k <= segs; ++k) {
            const size_t i = k % n;
            straight(out.back(), entry(i));
            if (K[i].arc) arc(K[i]);
        }
        out.back() = out.front();   // exactly closed
    }
    return out;
}

static void fillFrames(RoadLayout& r) {
    const size_t m = r.axis.size();
    r.S.assign(m, 0.0);
    for (size_t i = 1; i < m; ++i) r.S[i] = r.S[i - 1] + length(r.axis[i] - r.axis[i - 1]);
    r.normal.assign(m, Vec2{ 0.0, 1.0 });
    for (size_t i = 0; i < m; ++i) {
        Vec2 d{ 0.0, 0.0 };
        if (i + 1 < m) d += normalize(r.axis[i + 1] - r.axis[i]);
        if (i > 0) d += normalize(r.axis[i] - r.axis[i - 1]);
        if (r.closed && m > 2 && (i == 0 || i + 1 == m)) d = normalize(r.axis[1] - r.axis[0]) + normalize(r.axis[m - 1] - r.axis[m - 2]);
        r.normal[i] = perp(normalize(d));
    }
}

Vec2 RoadLayout::at(double s, double o) const {
    Vec2 p, t, n;
    frame(s, p, t, n);
    return p + n * o;
}

void RoadLayout::frame(double s, Vec2& p, Vec2& t, Vec2& n) const {
    const size_t m = axis.size();
    if (m < 2) { p = m ? axis[0] : Vec2{}; t = { 1, 0 }; n = { 0, 1 }; return; }
    size_t i = (size_t)(std::upper_bound(S.begin(), S.end(), s) - S.begin());
    i = std::clamp<size_t>(i, 1, m - 1) - 1;
    const double d = S[i + 1] - S[i];
    const double u = d > 1e-12 ? (s - S[i]) / d : 0.0;   // beyond the ends: straight on
    p = axis[i] + (axis[i + 1] - axis[i]) * u;
    n = normalize(normal[i] + (normal[i + 1] - normal[i]) * std::clamp(u, 0.0, 1.0));
    t = Vec2{ n.y, -n.x };
}

std::vector<Vec2> RoadLayout::outline(const RoadPiece& pc) const {
    std::vector<Vec2> so = pc.rect ? std::vector<Vec2>{ { pc.s0, pc.o0 }, { pc.s1, pc.o0 }, { pc.s1, pc.o1 }, { pc.s0, pc.o1 } } : pc.poly;
    std::vector<Vec2> out;
    for (size_t k = 0; k < so.size(); ++k) {
        const Vec2 a = so[k], b = so[(k + 1) % so.size()];
        out.push_back(at(a.x, a.y));
        // Split where an axis point falls inside the edge's s range: the edge follows the curve.
        const double lo = std::min(a.x, b.x), hi = std::max(a.x, b.x);
        if (hi - lo < 1e-9) continue;
        auto i0 = std::upper_bound(S.begin(), S.end(), lo + 1e-9), i1 = std::lower_bound(S.begin(), S.end(), hi - 1e-9);
        if (i0 >= i1) continue;
        std::vector<double> cuts(i0, i1);
        if (a.x > b.x) std::reverse(cuts.begin(), cuts.end());
        for (double s : cuts) { const double u = (s - a.x) / (b.x - a.x); out.push_back(at(s, a.y + (b.y - a.y) * u)); }
    }
    return out;
}

RoadLayout roadAxis(const Plan& plan, const Element& e, const RoadLayoutOptions& opt) {
    RoadLayout r;
    if (!isRoad(e)) return r;
    r.id = e.id;
    r.kind = e.data.at("road");
    r.name = e.name;
    r.width = e.thickness > 0.0 ? e.thickness : 6.0;
    r.closed = e.closed && e.pts.size() >= 3;
    r.axis = filletAxis(e.pts, r.closed, num(e, "radius", 0.0), opt.maxStepM, opt.maxTurnDeg);
    if (r.axis.size() < 2) { r.axis.clear(); return r; }
    fillFrames(r);
    // Its materials: laid in pieces only if its paving has a unit.
    const std::string fieldId = e.material.empty() ? std::string("paving") : e.material;
    const Material* field = findMaterial(plan, fieldId);
    if (field && field->unit.laid()) {
        const Material* mortar = findMaterial(plan, field->unit.mortar);
        r.mats.push_back({ field->unit.mortar, mortar ? mortar->color : 0xC9C3B5, 0.05, 0.05 });
        r.mats.push_back({ fieldId, field->color, 0.05, 0.10 });
        if (auto ed = e.data.find("edge"); ed != e.data.end() && !ed->second.empty())
            if (const Material* edge = findMaterial(plan, ed->second); edge && edge->unit.laid())
                r.mats.push_back({ ed->second, edge->color, 0.05, 0.10 });
    }
    return r;
}

double roadEdgeWidth(const Element& e) { return num(e, "edgeWidth", 1.2); }

std::vector<RoadLayout> layoutRoadAxes(const Plan& plan, const Level& level, const RoadLayoutOptions& opt) {
    std::vector<RoadLayout> roads;
    for (size_t k = 0; k < level.elements.size(); ++k) {
        RoadLayout r = roadAxis(plan, level.elements[k], opt);
        if (r.axis.size() < 2) continue;
        r.element = k;
        roads.push_back(std::move(r));
    }
    // Widest first: at a crossing the major road keeps its paving whole.
    std::stable_sort(roads.begin(), roads.end(), [](const RoadLayout& a, const RoadLayout& b) { return a.width > b.width; });
    return roads;
}

void layRoadPieces(std::vector<RoadLayout>& roads, size_t index, const Plan& plan, const RoadLayoutOptions& opt) {
    if (index >= roads.size()) return;
    RoadLayout& r = roads[index];
    r.pieces.clear();
    r.laid = true;
    if (r.mats.empty() || !(r.length() > 1e-6) || !std::isfinite(r.length())) return;
    const Element* e = nullptr;
    // (the element is found by id: the level is not kept)
    for (const Level& L : plan.levels)
        for (const Element& x : L.elements) if (x.id == r.id && isRoad(x)) e = &x;
    const Material* field = findMaterial(plan, r.mats[1].id);
    const Material* edge = r.mats.size() > 2 ? findMaterial(plan, r.mats[2].id) : nullptr;
    const double half = 0.5 * r.width, total = r.length();
    double ew = edge ? (e ? num(*e, "edgeWidth", 1.2) : 1.2) : 0.0;
    if (edge && r.width <= 3.0 * ew) { ew = 0.0; edge = nullptr; }

    std::vector<RoadPiece> raw;
    // A band of rows between o0 and o1 of `mat`'s unit: rows of its course height (stretched to a whole number), its
    // pieces end to end along the road, every other row shifted half a piece (running bond).
    auto band = [&](uint8_t mi, const Material& m, double o0, double o1) {
        const double bw = o1 - o0;
        if (bw <= 1e-6) return;
        const int rows = std::max(1, (int)std::lround(bw / m.unit.height));
        const double rh = bw / rows, L = m.unit.len, j = std::max(0.0, m.unit.joint);
        for (int k = 0; k < rows; ++k) {
            const double ra = o0 + k * rh, rb = ra + rh;
            const double shift = (m.unit.bond && (k % 2)) ? 0.5 * L : 0.0;
            for (double s = -shift; s < total - 1e-9; s += L) {
                const double a = std::max(0.0, s) + 0.5 * j, b = std::min(total, s + L) - 0.5 * j;
                if (b - a < std::max(0.02, j)) continue;
                RoadPiece p;
                p.mat = mi; p.s0 = a; p.s1 = b; p.o0 = ra + 0.5 * j; p.o1 = rb - 0.5 * j;
                raw.push_back(p);
            }
        }
    };
    // The bed under everything (mortar: what shows in the joints), in short pieces (they follow the curve and are cut).
    for (double s = 0.0; s < total - 1e-9; s += opt.bedPieceM) {
        RoadPiece p;
        p.mat = 0; p.s0 = s; p.s1 = std::min(total, s + opt.bedPieceM); p.o0 = -half; p.o1 = half;
        raw.push_back(p);
    }
    if (edge) {
        band(2, *edge, -half, -half + ew);
        band(2, *edge, half - ew, half);
    }
    if (field) band(1, *field, -half + ew, half - ew);

    // CUT by the roads laid before (wider ones): each piece minus their bands, near it.
    SegGrid grid;
    for (size_t k = 0; k < index; ++k) grid.add(roads[k], (uint32_t)k);
    std::vector<RoadPiece> out;
    out.reserve(raw.size());
    for (RoadPiece& p : raw) {
        const double sc = p.centerS(), oc = 0.5 * (p.o0 + p.o1);
        Vec2 P, T, N;
        r.frame(sc, P, T, N);
        const Vec2 c = P + N * oc;
        const double rad = 0.5 * std::hypot(p.s1 - p.s0, p.o1 - p.o0) + 0.5;
        // Candidate roads: their nearest segment to the piece's centre, if their band can reach it.
        std::unordered_map<uint32_t, std::pair<double, uint32_t>> near;   // road → (distance, segment)
        if (!grid.cells.empty()) {
            const double reach = rad + grid.maxHalf;
            const int64_t x0 = (int64_t)std::floor((c.x - reach) / SegGrid::kCell), x1 = (int64_t)std::floor((c.x + reach) / SegGrid::kCell);
            const int64_t y0 = (int64_t)std::floor((c.y - reach) / SegGrid::kCell), y1 = (int64_t)std::floor((c.y + reach) / SegGrid::kCell);
            for (int64_t x = x0; x <= x1; ++x)
                for (int64_t y = y0; y <= y1; ++y) {
                    const auto it = grid.cells.find(SegGrid::key(x, y));
                    if (it == grid.cells.end()) continue;
                    for (const SegGrid::Seg& g : it->second) {
                        const RoadLayout& A = roads[g.road];
                        const Vec2 a = A.axis[g.i], b = A.axis[g.i + 1], ab = b - a;
                        const double t = std::clamp(dot(c - a, ab) / std::max(dot(ab, ab), 1e-12), 0.0, 1.0);
                        const double d = length(c - (a + ab * t));
                        if (d > 0.5 * A.width + rad) continue;
                        auto [itn, fresh] = near.try_emplace(g.road, d, g.i);
                        if (!fresh && d < itn->second.first) itn->second = { d, g.i };
                    }
                }
        }
        if (near.empty()) { out.push_back(std::move(p)); continue; }
        // The piece in its local frame (the road's (s, o) around its centre, rigid): the bands' edges as half-planes.
        auto dirLocal = [&](const Vec2& v) { return Vec2{ dot(v, T), dot(v, N) }; };
        std::vector<std::vector<Vec2>> parts = { { { p.s0, p.o0 }, { p.s1, p.o0 }, { p.s1, p.o1 }, { p.s0, p.o1 } } };
        for (const auto& [ri, ds] : near) {
            const RoadLayout& A = roads[ri];
            const uint32_t i = ds.second;
            const Vec2 a = A.axis[i], b = A.axis[i + 1];
            const Vec2 tA = normalize(b - a), nA = perp(tA);
            const double hA = 0.5 * A.width;
            // A's band, inside = all of these (plan: dot(q, n) <= d), to the piece's local frame.
            std::vector<Half> R;
            auto add = [&](const Vec2& nPlan, double dPlan) {
                // dot(q, nPlan) <= dPlan  ⇔  dot(L(q), nL) <= dPlan − dot(P, nPlan) + sc·nL.x  (L rigid: q = P + T(s−sc) + N o)
                const Vec2 nL = dirLocal(nPlan);
                R.push_back({ nL, dPlan - dot(P, nPlan) + sc * nL.x });
            };
            add(nA, dot(a, nA) + hA);
            add(nA * -1.0, -dot(a, nA) + hA);
            if (!A.closed && i == 0) add(tA * -1.0, -dot(a, tA));
            if (!A.closed && i + 2 == A.axis.size()) add(tA, dot(b, tA));
            // part − R = ∪_k (part ∩ inside(R_0..R_k−1) ∩ outside(R_k)): disjoint convex pieces.
            std::vector<std::vector<Vec2>> next;
            for (const auto& part : parts) {
                std::vector<Vec2> in = part;
                for (size_t k = 0; k < R.size() && !in.empty(); ++k) {
                    std::vector<Vec2> o = clip(in, Half{ R[k].n * -1.0, -R[k].d });
                    if (!o.empty() && std::abs(area(o)) > 1e-4) next.push_back(std::move(o));
                    in = clip(in, R[k]);
                }
            }
            parts = std::move(next);
            if (parts.empty()) break;
        }
        const double whole = (p.s1 - p.s0) * (p.o1 - p.o0);
        for (auto& part : parts) {
            const double a = std::abs(area(part));
            if (a < std::min(0.01, 0.05 * whole)) continue;   // a sliver: no stone is cut that thin
            if (std::abs(a - whole) < 1e-6 * std::max(1.0, whole) && parts.size() == 1) { out.push_back(p); break; }
            RoadPiece q;
            q.mat = p.mat; q.rect = false;
            if (area(part) < 0) std::reverse(part.begin(), part.end());
            q.poly = std::move(part);
            q.s0 = q.s1 = q.poly[0].x; q.o0 = q.o1 = q.poly[0].y;
            for (const Vec2& v : q.poly) { q.s0 = std::min(q.s0, v.x); q.s1 = std::max(q.s1, v.x); q.o0 = std::min(q.o0, v.y); q.o1 = std::max(q.o1, v.y); }
            out.push_back(std::move(q));
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const RoadPiece& a, const RoadPiece& b) { return a.centerS() < b.centerS(); });
    r.pieces = std::move(out);
}

std::vector<RoadLayout> layoutRoads(const Plan& plan, const Level& level, const RoadLayoutOptions& opt) {
    std::vector<RoadLayout> roads = layoutRoadAxes(plan, level, opt);
    for (size_t i = 0; i < roads.size(); ++i) layRoadPieces(roads, i, plan, opt);
    return roads;
}

bool writeRoadPieces(const RoadLayout& r, double scale, const std::string& path, std::string* error) {
    std::ofstream f(path, std::ios::binary);
    if (!f) { if (error) *error = "cannot write " + path; return false; }
    auto u32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto f32 = [&](double v) { const float x = (float)v; f.write((const char*)&x, 4); };
    f.write("HPP1", 4);
    u32(1);
    u32((uint32_t)r.S.size());
    u32((uint32_t)r.mats.size());
    u32((uint32_t)r.pieces.size());
    for (double s : r.S) f32(s * scale);
    for (const RoadMaterial& m : r.mats) {
        f32(srgbToLinear(((m.color >> 16) & 255) / 255.0));
        f32(srgbToLinear(((m.color >> 8) & 255) / 255.0));
        f32(srgbToLinear((m.color & 255) / 255.0));
        f32(m.bottom); f32(m.top);
        f32(m.bottom == m.top ? 0.0 : 0.06);   // laid pieces vary a little from one to the next
    }
    for (const RoadPiece& p : r.pieces) {
        const uint8_t head[4] = { p.mat, (uint8_t)(p.rect ? 0 : std::min<size_t>(p.poly.size(), 255)), 0, 0 };
        f.write((const char*)head, 4);
        if (p.rect) { f32(p.s0 * scale); f32(p.s1 * scale); f32(p.o0 * scale); f32(p.o1 * scale); }
        else for (size_t k = 0; k < std::min<size_t>(p.poly.size(), 255); ++k) { f32(p.poly[k].x * scale); f32(p.poly[k].y * scale); }
    }
    if (!f) { if (error) *error = "write failed: " + path; return false; }
    return true;
}

} // namespace plans
