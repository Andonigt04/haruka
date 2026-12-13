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

namespace {

// The polyline without repeated points (nor a closing point equal to the first), with each kept point's index in the input.
void dedupe(const std::vector<Vec2>& in, bool& closed, std::vector<Vec2>& P, std::vector<size_t>& from) {
    P.clear(); from.clear();
    for (size_t i = 0; i < in.size(); ++i)
        if (P.empty() || length(in[i] - P.back()) > 1e-6) { P.push_back(in[i]); from.push_back(i); }
    if (closed && P.size() > 1 && length(P.front() - P.back()) < 1e-6) { P.pop_back(); from.pop_back(); }
    if (P.size() < 3) closed = false;
}

// Each corner of P: where its arc starts and ends (A on the incoming segment, B on the outgoing), its centre and radius.
struct CornerGeo { bool arc = false; Vec2 A, B, C; double R = 0, maxR = 0, a0 = 0, sweep = 0, turn = 0; };

// `radii` (per point of P, may be null): < 0 = the default (`radiusCap` if > 0, else as round as the segments allow).
std::vector<CornerGeo> cornerGeometry(const std::vector<Vec2>& P, bool closed, double radiusCap, const std::vector<double>* radii) {
    const size_t n = P.size();
    std::vector<CornerGeo> K(n);
    auto segLen = [&](size_t i) { return length(P[(i + 1) % n] - P[i]); };
    for (size_t i = 0; i < n && n >= 3; ++i) {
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
        CornerGeo& c = K[i];
        c.maxR = std::min(lp, ln) / tanH;
        double R = c.maxR;
        const double own = radii && i < radii->size() ? (*radii)[i] : -1.0;
        if (own >= 0.0) R = std::min(R, own);
        else if (radiusCap > 0.0) R = std::min(R, radiusCap);
        c.turn = turn;
        if (R < 1e-3) continue;   // a sharp corner, as drawn
        const double t = R * tanH;
        c.arc = true; c.R = R;
        c.A = P[i] - d1 * t; c.B = P[i] + d2 * t;
        const Vec2 toC = perp(d1) * (turn > 0 ? 1.0 : -1.0);
        c.C = c.A + toC * R;
        const Vec2 r0 = c.A - c.C;
        c.a0 = std::atan2(r0.y, r0.x);
        c.sweep = turn;   // the radius turns as the tangent does
    }
    return K;
}

std::vector<Vec2> filletAxisR(const std::vector<Vec2>& in, bool closed, double radiusCap, const std::vector<double>* radiiIn,
                              double maxStepM, double maxTurnDeg) {
    std::vector<Vec2> P;
    std::vector<size_t> from;
    dedupe(in, closed, P, from);
    const size_t n = P.size();
    if (n < 2) return P;
    std::vector<double> radii;
    if (radiiIn) for (size_t k : from) radii.push_back(k < radiiIn->size() ? (*radiiIn)[k] : -1.0);
    const std::vector<CornerGeo> K = cornerGeometry(P, closed, radiusCap, radiiIn ? &radii : nullptr);
    const size_t segs = closed ? n : n - 1;
    const double maxTurn = maxTurnDeg * kPi / 180.0;
    std::vector<Vec2> out;
    auto push = [&](const Vec2& v) { if (out.empty() || length(v - out.back()) > 1e-6) out.push_back(v); };
    auto straight = [&](const Vec2 a, const Vec2 b) {   // a is already in `out` (BY VALUE: `push` may move `out`)
        const double L = length(b - a);
        const int m = std::max(1, (int)std::ceil(L / maxStepM - 1e-9));
        for (int k = 1; k <= m; ++k) push(a + (b - a) * ((double)k / m));
    };
    auto arc = [&](const CornerGeo& c) {   // from A (already in `out`) to B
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

} // namespace

std::vector<Vec2> filletAxis(const std::vector<Vec2>& in, bool closed, double radiusCap, double maxStepM, double maxTurnDeg) {
    return filletAxisR(in, closed, radiusCap, nullptr, maxStepM, maxTurnDeg);
}

std::vector<double> roadCornerRadii(const Element& e) {
    std::vector<double> r(e.pts.size(), -1.0);
    const auto it = e.data.find("radii");
    if (it == e.data.end()) return r;
    size_t i = 0, k = 0;
    const std::string& v = it->second;
    while (i <= v.size() && k < r.size()) {
        const size_t j = std::min(v.find(',', i), v.size());
        const std::string tok = v.substr(i, j - i);
        char* end = nullptr;
        const double x = std::strtod(tok.c_str(), &end);
        if (!tok.empty() && end != tok.c_str() && std::isfinite(x) && x >= 0.0) r[k] = x;
        ++k; i = j + 1;
    }
    return r;
}

void setRoadCornerRadius(Element& e, size_t i, double radius) {
    std::vector<double> r = roadCornerRadii(e);
    if (i >= r.size()) return;
    r[i] = radius < 0.0 ? -1.0 : radius;
    bool any = false;
    std::string out;
    for (size_t k = 0; k < r.size(); ++k) {
        if (k) out += ',';
        if (r[k] >= 0.0) { char b[32]; std::snprintf(b, sizeof b, "%.3g", r[k]); out += b; any = true; }
    }
    if (any) e.data["radii"] = out; else e.data.erase("radii");
}

std::vector<RoadCorner> roadCorners(const Element& e) {
    std::vector<RoadCorner> out(e.pts.size());
    bool closed = e.closed && e.pts.size() >= 3;
    std::vector<Vec2> P;
    std::vector<size_t> from;
    dedupe(e.pts, closed, P, from);
    const std::vector<double> all = roadCornerRadii(e);
    std::vector<double> radii;
    for (size_t k : from) radii.push_back(all[k]);
    const std::vector<CornerGeo> K = cornerGeometry(P, closed, num(e, "radius", 0.0), &radii);
    for (size_t k = 0; k < K.size(); ++k) {
        RoadCorner& c = out[from[k]];
        const CornerGeo& g = K[k];
        c.maxRadius = g.maxR;
        if (std::abs(g.turn) < 1e-4) continue;
        const double perR = 1.0 / std::cos(0.5 * std::abs(g.turn)) - 1.0;   // vertex → arc middle, per unit radius
        c.midDistPerRadius = perR;
        // The bisector toward the centre (also for a sharp corner: where its handle is dragged out from).
        const size_t n = P.size(), ip = (k + n - 1) % n, in_ = (k + 1) % n;
        const Vec2 d1 = normalize(P[k] - P[ip]), d2 = normalize(P[in_] - P[k]);
        c.bisector = normalize(d2 - d1);
        c.arc = g.arc;
        c.radius = g.arc ? g.R : 0.0;
        c.mid = P[k] + c.bisector * (c.radius * perR);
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
    const std::vector<double> radii = roadCornerRadii(e);
    r.axis = filletAxisR(e.pts, r.closed, num(e, "radius", 0.0), &radii, opt.maxStepM, opt.maxTurnDeg);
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
    r.kerb = r.mats.size() > 2 ? roadEdgeWidth(e) : 0.0;
    if (r.width <= 3.0 * r.kerb) r.kerb = 0.0;
    r.junctionRadius = std::max(0.0, num(e, "junctionRadius", std::max(3.0, 0.5 * r.width)));
    r.roundabout = num(e, "roundabout", 0.0) != 0.0 && r.closed;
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
    // Roundabouts first, then the widest: at a crossing the major road keeps its paving whole.
    std::stable_sort(roads.begin(), roads.end(), [](const RoadLayout& a, const RoadLayout& b) {
        if (a.roundabout != b.roundabout) return a.roundabout;
        return a.width > b.width;
    });
    return roads;
}

// ── Junctions ───────────────────────────────────────────────────────────────────────────────────────────────────────

namespace {

// Distance from p to a road's axis, looked up near segment `hint` (±`span` segments; the whole axis if hint < 0).
double axisDistance(const RoadLayout& r, const Vec2& p, long hint = -1, long span = 40) {
    const long m = (long)r.axis.size();
    long i0 = 0, i1 = m - 1;
    if (hint >= 0) { i0 = std::max(0L, hint - span); i1 = std::min(m - 1, hint + span + 1); }
    double best = 1e300;
    for (long i = i0; i + 1 <= i1; ++i) {
        const Vec2 a = r.axis[(size_t)i], ab = r.axis[(size_t)i + 1] - a;
        const double t = std::clamp(dot(p - a, ab) / std::max(dot(ab, ab), 1e-12), 0.0, 1.0);
        best = std::min(best, length(p - (a + ab * t)));
    }
    return best;
}

// Where segments ab and cd cross (params u on ab, v on cd); false if they don't (or are parallel).
bool segCross(const Vec2& a, const Vec2& b, const Vec2& c, const Vec2& d, double& u, double& v) {
    const Vec2 r = b - a, q = d - c;
    const double den = cross(r, q);
    if (std::abs(den) < 1e-12) return false;
    u = cross(c - a, q) / den;
    v = cross(c - a, r) / den;
    return u >= 0.0 && u <= 1.0 && v >= 0.0 && v <= 1.0;
}

// A convex polygon (any turn) as half-planes {dot(q, n) <= d}.
std::vector<Half> halvesOf(std::vector<Vec2> poly) {
    std::vector<Half> h;
    if (poly.size() < 3) return h;
    if (area(poly) < 0) std::reverse(poly.begin(), poly.end());
    for (size_t i = 0; i < poly.size(); ++i) {
        const Vec2 a = poly[i], e = poly[(i + 1) % poly.size()] - a;
        if (length(e) < 1e-12) continue;
        const Vec2 n{ e.y, -e.x };
        h.push_back({ n, dot(a, n) });
    }
    return h;
}

// The arc about C from angle a (toward b, the short way) at radius R, points every ≤ maxTurn (both ends included).
std::vector<Vec2> arcPoints(const Vec2& C, double R, const Vec2& from, const Vec2& to, double maxTurnDeg) {
    const double a0 = std::atan2(from.y - C.y, from.x - C.x);
    double sw = std::atan2(to.y - C.y, to.x - C.x) - a0;
    while (sw > kPi) sw -= 2 * kPi;
    while (sw < -kPi) sw += 2 * kPi;
    const int m = std::max(1, (int)std::ceil(std::abs(sw) / (maxTurnDeg * kPi / 180.0) - 1e-9));
    std::vector<Vec2> out;
    for (int k = 0; k <= m; ++k) { const double a = a0 + sw * k / m; out.push_back(C + Vec2{ std::cos(a), std::sin(a) } * R); }
    return out;
}

// One of a road's field edges (side ±1) as a polyline.
std::vector<Vec2> sideLine(const RoadLayout& r, double side) {
    std::vector<Vec2> L(r.axis.size());
    const double o = side * r.fieldHalf();
    for (size_t k = 0; k < r.axis.size(); ++k) L[k] = r.axis[k] + r.normal[k] * o;
    return L;
}

} // namespace

std::vector<Vec2> junctionField(const RoadJunctionCorner& j, double maxTurnDeg) {
    std::vector<Vec2> out = { j.Q };
    for (const Vec2& v : arcPoints(j.C, j.radius, j.T1, j.T2, maxTurnDeg)) out.push_back(v);
    return out;
}

std::vector<Vec2> junctionKerb(const RoadJunctionCorner& j, double maxTurnDeg) {
    if (j.kerb <= 0.0) return {};
    std::vector<Vec2> out = arcPoints(j.C, j.radius, j.T1, j.T2, maxTurnDeg);
    const double ri = j.radius - j.kerb;
    const std::vector<Vec2> in = arcPoints(j.C, ri, j.C + (j.T1 - j.C) * (ri / j.radius), j.C + (j.T2 - j.C) * (ri / j.radius), maxTurnDeg);
    for (size_t k = in.size(); k-- > 0;) out.push_back(in[k]);
    return out;
}

std::vector<RoadJunctionCorner> roadJunctions(const std::vector<RoadLayout>& roads) {
    std::vector<RoadJunctionCorner> out;
    struct Box { Vec2 lo{ 1e300, 1e300 }, hi{ -1e300, -1e300 }; };
    std::vector<Box> box(roads.size());
    for (size_t k = 0; k < roads.size(); ++k)
        for (const Vec2& v : roads[k].axis) {
            const double h = 0.5 * roads[k].width;
            box[k].lo.x = std::min(box[k].lo.x, v.x - h); box[k].lo.y = std::min(box[k].lo.y, v.y - h);
            box[k].hi.x = std::max(box[k].hi.x, v.x + h); box[k].hi.y = std::max(box[k].hi.y, v.y + h);
        }
    constexpr double kCell = 16.0;
    auto key = [](int64_t x, int64_t y) { return ((uint64_t)(uint32_t)x << 32) | (uint32_t)y; };
    for (size_t a = 0; a < roads.size(); ++a) {
        const RoadLayout& A = roads[a];
        if (A.axis.size() < 2) continue;
        // A's two field edges, by cells.
        const std::vector<Vec2> LA[2] = { sideLine(A, 1.0), sideLine(A, -1.0) };
        std::unordered_map<uint64_t, std::vector<std::pair<int, uint32_t>>> grid;   // (side, segment)
        for (int sd = 0; sd < 2; ++sd)
            for (size_t i = 0; i + 1 < LA[sd].size(); ++i) {
                const Vec2 p = LA[sd][i], q = LA[sd][i + 1];
                for (int64_t x = (int64_t)std::floor(std::min(p.x, q.x) / kCell); x <= (int64_t)std::floor(std::max(p.x, q.x) / kCell); ++x)
                    for (int64_t y = (int64_t)std::floor(std::min(p.y, q.y) / kCell); y <= (int64_t)std::floor(std::max(p.y, q.y) / kCell); ++y)
                        grid[key(x, y)].push_back({ sd, (uint32_t)i });
            }
        for (size_t b = a + 1; b < roads.size(); ++b) {
            const RoadLayout& B = roads[b];
            if (B.axis.size() < 2 || B.junctionRadius <= 0.0) continue;
            if (box[b].lo.x > box[a].hi.x || box[b].hi.x < box[a].lo.x || box[b].lo.y > box[a].hi.y || box[b].hi.y < box[a].lo.y) continue;
            for (double sideB : { 1.0, -1.0 }) {
                const std::vector<Vec2> LB = sideLine(B, sideB);
                for (size_t i = 0; i + 1 < LB.size(); ++i) {
                    const Vec2 p = LB[i], q = LB[i + 1];
                    std::vector<std::pair<int, uint32_t>> cand;
                    for (int64_t x = (int64_t)std::floor(std::min(p.x, q.x) / kCell); x <= (int64_t)std::floor(std::max(p.x, q.x) / kCell); ++x)
                        for (int64_t y = (int64_t)std::floor(std::min(p.y, q.y) / kCell); y <= (int64_t)std::floor(std::max(p.y, q.y) / kCell); ++y)
                            if (auto it = grid.find(key(x, y)); it != grid.end()) cand.insert(cand.end(), it->second.begin(), it->second.end());
                    std::sort(cand.begin(), cand.end());
                    cand.erase(std::unique(cand.begin(), cand.end()), cand.end());
                    for (const auto& [sdA, iA] : cand) {
                        const Vec2 c = LA[sdA][iA], d = LA[sdA][iA + 1];
                        double u, v;
                        if (!segCross(p, q, c, d, u, v)) continue;
                        if (u >= 1.0 && i + 2 < LB.size()) continue;   // a crossing exactly at a shared point counts once
                        if (v >= 1.0 && iA + 2 < LA[sdA].size()) continue;
                        const Vec2 Q = p + (q - p) * u;
                        const Vec2 tB = normalize(q - p), tA = normalize(d - c);
                        constexpr double eps = 0.05;
                        // Along each edge, the way that leaves the OTHER road's field: the corner between them is outside both.
                        const Vec2 dB = axisDistance(A, Q + tB * eps, (long)iA) < A.fieldHalf() ? tB * -1.0 : tB;
                        const Vec2 dA = axisDistance(B, Q + tA * eps, (long)i) < B.fieldHalf() ? tA * -1.0 : tA;
                        const Vec2 mid = normalize(dA + dB);
                        if (axisDistance(A, Q + mid * eps, (long)iA) < A.fieldHalf() || axisDistance(B, Q + mid * eps, (long)i) < B.fieldHalf()) continue;
                        const double phi = std::acos(std::clamp(dot(dA, dB), -1.0, 1.0));
                        if (phi < 5.0 * kPi / 180.0 || phi > 175.0 * kPi / 180.0) continue;
                        // How far the arc may reach along each edge: what is left of the road that way (most of it).
                        const double sB = B.S[i] + u * (B.S[i + 1] - B.S[i]);
                        const double sA = A.S[iA] + v * (A.S[iA + 1] - A.S[iA]);
                        const bool fwdB = dot(dB, B.axis[i + 1] - B.axis[i]) > 0.0, fwdA = dot(dA, A.axis[iA + 1] - A.axis[iA]) > 0.0;
                        const double availB = B.closed ? 1e300 : (fwdB ? B.length() - sB : sB);
                        const double availA = A.closed ? 1e300 : (fwdA ? A.length() - sA : sA);
                        const double tanH = std::tan(0.5 * phi);
                        double t = std::min({ B.junctionRadius / tanH, 0.9 * availB, 0.9 * availA });
                        const double R = t * tanH;
                        if (R < 0.3) continue;
                        RoadJunctionCorner jc;
                        jc.major = a; jc.minor = b;
                        jc.Q = Q; jc.T1 = Q + dA * t; jc.T2 = Q + dB * t;
                        jc.C = Q + mid * (R / std::sin(0.5 * phi));
                        jc.radius = R;
                        // On CURVED edges (a ring, a bend) the straight tangents drift off the edge: the arc's centre is
                        // where both edges, moved R into the corner, cross (a road's edge moved is its axis at another
                        // offset: exact on its arcs), and it touches each edge at the point nearest to it.
                        {
                            const double sA = sdA == 0 ? 1.0 : -1.0;
                            const long W = (long)std::ceil((2.0 * t + R) / 1.5) + 4;
                            auto window = [&](const RoadLayout& X, long at, long& lo, long& hi) {
                                lo = std::max(0L, at - W); hi = std::min((long)X.axis.size() - 1, at + W + 1);
                            };
                            long a0, a1, b0, b1;
                            window(A, (long)iA, a0, a1);
                            window(B, (long)i, b0, b1);
                            auto off = [](const RoadLayout& X, long k, double o) { return X.axis[(size_t)k] + X.normal[(size_t)k] * o; };
                            const double oA = sA * (A.fieldHalf() + R), oB = sideB * (B.fieldHalf() + R);
                            Vec2 best = jc.C;
                            double bestD = 0.5 * R;   // accept only near the straight estimate
                            for (long ka = a0; ka < a1; ++ka)
                                for (long kb = b0; kb < b1; ++kb) {
                                    double uu, vv;
                                    const Vec2 p0 = off(A, ka, oA), p1 = off(A, ka + 1, oA), q0 = off(B, kb, oB), q1 = off(B, kb + 1, oB);
                                    if (!segCross(p0, p1, q0, q1, uu, vv)) continue;
                                    const Vec2 X = p0 + (p1 - p0) * uu;
                                    if (length(X - jc.C) < bestD) { bestD = length(X - jc.C); best = X; }
                                }
                            if (bestD < 0.5 * R) {
                                auto nearestOn = [&](const RoadLayout& X, long lo, long hi, double o) {
                                    Vec2 nb = best; double nd = 1e300;
                                    for (long k = lo; k < hi; ++k) {
                                        const Vec2 p0 = off(X, k, o), p1 = off(X, k + 1, o), e = p1 - p0;
                                        const double tt = std::clamp(dot(best - p0, e) / std::max(dot(e, e), 1e-12), 0.0, 1.0);
                                        const Vec2 c = p0 + e * tt;
                                        if (length(best - c) < nd) { nd = length(best - c); nb = c; }
                                    }
                                    return nb;
                                };
                                jc.C = best;
                                jc.T1 = nearestOn(A, a0, a1, sA * A.fieldHalf());
                                jc.T2 = nearestOn(B, b0, b1, sideB * B.fieldHalf());
                            }
                        }
                        const double k = B.kerb > 0.0 ? B.kerb : A.kerb;
                        jc.kerb = std::min(k, 0.8 * R);
                        out.push_back(jc);
                    }
                }
            }
        }
    }
    return out;
}

std::vector<Vec2> roundaboutPoints(const Vec2& center, double radius, int sides) {
    // A regular polygon whose corners turned as round as they go is the circle of `radius`: its inscribed one.
    sides = std::max(6, sides);
    const double Rc = radius / std::cos(kPi / sides);
    std::vector<Vec2> p;
    for (int i = 0; i < sides; ++i) p.push_back(center + Vec2{ std::cos(2 * kPi * i / sides), std::sin(2 * kPi * i / sides) } * Rc);
    return p;
}

// ── Pieces ──────────────────────────────────────────────────────────────────────────────────────────────────────────

namespace {

// A rigid frame of a road at s: plan ↔ its (s, o) there.
struct LocalFrame {
    Vec2 P, T, N; double s = 0.0;
    LocalFrame(const RoadLayout& r, double s_) : s(s_) { r.frame(s, P, T, N); }
    Vec2 toLocal(const Vec2& q) const { return { s + dot(q - P, T), dot(q - P, N) }; }
    // dot(q, n) <= d (plan) as the same inequality on local (s, o): q = P + T(s'−s) + N o.
    Half toLocal(const Half& h) const {
        const Vec2 nL{ dot(h.n, T), dot(h.n, N) };
        return { nL, h.d - dot(P, h.n) + s * nL.x };
    }
    std::vector<Half> toLocal(const std::vector<Half>& hs) const { std::vector<Half> o; for (const Half& h : hs) o.push_back(toLocal(h)); return o; }
};

// parts − region (region = all of `R`, convex): disjoint convex pieces.
void subtract(std::vector<std::vector<Vec2>>& parts, const std::vector<Half>& R) {
    if (R.empty()) return;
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
}
void intersect(std::vector<std::vector<Vec2>>& parts, const std::vector<Half>& R) {
    for (auto& p : parts) for (const Half& h : R) { if (p.empty()) break; p = clip(p, h); }
    parts.erase(std::remove_if(parts.begin(), parts.end(), [](const std::vector<Vec2>& p) { return p.size() < 3 || std::abs(area(p)) < 1e-6; }), parts.end());
}

// A road's band near a segment: {|o| <= half} plus its end caps, as plan half-planes.
std::vector<Half> bandHalves(const RoadLayout& A, uint32_t i, double half) {
    const Vec2 a = A.axis[i], b = A.axis[i + 1];
    const Vec2 tA = normalize(b - a), nA = perp(tA);
    std::vector<Half> R = { { nA, dot(a, nA) + half }, { nA * -1.0, -dot(a, nA) + half } };
    if (!A.closed && i == 0) R.push_back({ tA * -1.0, -dot(a, tA) });
    if (!A.closed && i + 2 == A.axis.size()) R.push_back({ tA, dot(b, tA) });
    return R;
}

// Push the convex parts as pieces of `mat` (slivers dropped; whole = an uncut rectangle kept as one).
void emit(std::vector<RoadPiece>& out, uint8_t mat, std::vector<std::vector<Vec2>>& parts, const RoadPiece* whole) {
    const double wa = whole ? (whole->s1 - whole->s0) * (whole->o1 - whole->o0) : 0.0;
    for (auto& part : parts) {
        const double a = std::abs(area(part));
        if (a < (whole ? std::min(0.01, 0.05 * wa) : 0.005)) continue;   // a sliver: no stone is cut that thin
        if (whole && parts.size() == 1 && std::abs(a - wa) < 1e-6 * std::max(1.0, wa)) { out.push_back(*whole); return; }
        RoadPiece q;
        q.mat = mat; q.rect = false;
        if (area(part) < 0) std::reverse(part.begin(), part.end());
        q.poly = std::move(part);
        q.s0 = q.s1 = q.poly[0].x; q.o0 = q.o1 = q.poly[0].y;
        for (const Vec2& v : q.poly) { q.s0 = std::min(q.s0, v.x); q.s1 = std::max(q.s1, v.x); q.o0 = std::min(q.o0, v.y); q.o1 = std::max(q.o1, v.y); }
        out.push_back(std::move(q));
    }
}

// The axis segment nearest to p.
uint32_t nearestSegment(const RoadLayout& r, const Vec2& p) {
    uint32_t best = 0; double bd = 1e300;
    for (size_t i = 0; i + 1 < r.axis.size(); ++i) {
        const Vec2 a = r.axis[i], ab = r.axis[i + 1] - a;
        const double t = std::clamp(dot(p - a, ab) / std::max(dot(ab, ab), 1e-12), 0.0, 1.0);
        const double d = length(p - (a + ab * t));
        if (d < bd) { bd = d; best = (uint32_t)i; }
    }
    return best;
}

// Where a point lies on a road: its arc length (nearest axis point).
double projectS(const RoadLayout& r, const Vec2& p) {
    double best = 1e300, sb = 0.0;
    for (size_t i = 0; i + 1 < r.axis.size(); ++i) {
        const Vec2 a = r.axis[i], ab = r.axis[i + 1] - a;
        const double t = std::clamp(dot(p - a, ab) / std::max(dot(ab, ab), 1e-12), 0.0, 1.0);
        const double d = length(p - (a + ab * t));
        if (d < best) { best = d; sb = r.S[i] + t * (r.S[i + 1] - r.S[i]); }
    }
    return sb;
}

} // namespace

void layRoadPieces(std::vector<RoadLayout>& roads, size_t index, const Plan& plan, const RoadLayoutOptions& opt) {
    layRoadPieces(roads, index, plan, roadJunctions(roads), opt);
}

void layRoadPieces(std::vector<RoadLayout>& roads, size_t index, const Plan& plan, const std::vector<RoadJunctionCorner>& junctions,
                   const RoadLayoutOptions& opt) {
    if (index >= roads.size()) return;
    RoadLayout& r = roads[index];
    r.pieces.clear();
    r.ground.clear();
    r.laid = true;
    if (r.mats.empty() || !(r.length() > 1e-6) || !std::isfinite(r.length())) return;
    const Material* field = findMaterial(plan, r.mats[1].id);
    const Material* edge = r.mats.size() > 2 ? findMaterial(plan, r.mats[2].id) : nullptr;
    const double half = 0.5 * r.width, total = r.length();
    const double ew = edge ? r.kerb : 0.0;
    if (ew <= 0.0) edge = nullptr;

    std::vector<RoadPiece> raw;
    // A band of rows between o0 and o1 of `mat`'s unit: rows of its course height (stretched to a whole number), its
    // pieces end to end along the road, every other row shifted half a piece (running bond).
    double fieldRow = field ? field->unit.height : 1.0;
    auto band = [&](uint8_t mi, const Material& m, double o0, double o1) {
        const double bw = o1 - o0;
        if (bw <= 1e-6) return;
        const int rows = std::max(1, (int)std::lround(bw / m.unit.height));
        const double rh = bw / rows, L = m.unit.len, j = std::max(0.0, m.unit.joint);
        if (mi == 1) fieldRow = rh;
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

    // The junction corners this road takes part in, as plan half-planes (their quadrilateral Q, T1, C, T2).
    std::vector<std::vector<Half>> cornerQuads;
    for (const RoadJunctionCorner& j : junctions)
        if (j.major == index || j.minor == index) cornerQuads.push_back(halvesOf({ j.Q, j.T1, j.C, j.T2 }));

    // CUT: each piece minus the bands of the earlier roads near it (the field only by their FIELD: it runs on over their
    // kerb where it enters), its kerb also minus the later roads' fields (its kerb opens where they enter) and the
    // junction corners (the corner's arc replaces both kerbs there).
    SegGrid grid;
    for (size_t k = 0; k < roads.size(); ++k) if (k != index) grid.add(roads[k], (uint32_t)k);
    std::vector<RoadPiece> out;
    out.reserve(raw.size());
    for (RoadPiece& p : raw) {
        const double sc = p.centerS(), oc = 0.5 * (p.o0 + p.o1);
        const LocalFrame F(r, sc);
        const Vec2 c = F.P + F.N * oc;
        const double rad = 0.5 * std::hypot(p.s1 - p.s0, p.o1 - p.o0) + 0.5;
        const bool isKerb = p.mat >= 2, isField = p.mat == 1;
        std::vector<std::vector<Half>> cutters;
        if (!grid.cells.empty()) {
            std::unordered_map<uint32_t, std::pair<double, uint32_t>> near;   // road → (distance, segment)
            const double reach = rad + grid.maxHalf;
            const int64_t x0 = (int64_t)std::floor((c.x - reach) / SegGrid::kCell), x1 = (int64_t)std::floor((c.x + reach) / SegGrid::kCell);
            const int64_t y0 = (int64_t)std::floor((c.y - reach) / SegGrid::kCell), y1 = (int64_t)std::floor((c.y + reach) / SegGrid::kCell);
            for (int64_t x = x0; x <= x1; ++x)
                for (int64_t y = y0; y <= y1; ++y) {
                    const auto it = grid.cells.find(SegGrid::key(x, y));
                    if (it == grid.cells.end()) continue;
                    for (const SegGrid::Seg& g : it->second) {
                        if (g.road > index && !isKerb) continue;   // later roads only open this road's kerb
                        const RoadLayout& A = roads[g.road];
                        const Vec2 a = A.axis[g.i], b = A.axis[g.i + 1], ab = b - a;
                        const double t = std::clamp(dot(c - a, ab) / std::max(dot(ab, ab), 1e-12), 0.0, 1.0);
                        const double d = length(c - (a + ab * t));
                        if (d > 0.5 * A.width + rad) continue;
                        auto [itn, fresh] = near.try_emplace(g.road, d, g.i);
                        if (!fresh && d < itn->second.first) itn->second = { d, g.i };
                    }
                }
            for (const auto& [ri, ds] : near) {
                const RoadLayout& A = roads[ri];
                const double hA = (ri > index || isField) ? A.fieldHalf() : 0.5 * A.width;
                cutters.push_back(F.toLocal(bandHalves(A, ds.second, hA)));
            }
        }
        if (isKerb)
            for (const auto& q : cornerQuads) cutters.push_back(F.toLocal(q));
        if (cutters.empty()) { out.push_back(std::move(p)); continue; }
        std::vector<std::vector<Vec2>> parts = { { { p.s0, p.o0 }, { p.s1, p.o0 }, { p.s1, p.o1 }, { p.s0, p.o1 } } };
        for (const auto& R : cutters) { subtract(parts, R); if (parts.empty()) break; }
        emit(out, p.mat, parts, &p);
    }

    // THE JUNCTION CORNERS this road owns (it is the minor): its field rows run into the corner up to the arc, the kerb
    // follows the arc, the bed lies under both (not under the two roads' own beds), and the corner is ground to level.
    for (const RoadJunctionCorner& j : junctions) {
        if (j.minor != index) continue;
        const RoadLayout& A = roads[j.major];
        const LocalFrame F(r, projectS(r, j.Q));
        const std::vector<Half> quad = F.toLocal(halvesOf({ j.Q, j.T1, j.C, j.T2 }));
        std::vector<Vec2> quadL = { F.toLocal(j.Q), F.toLocal(j.T1), F.toLocal(j.C), F.toLocal(j.T2) };
        if (area(quadL) < 0) std::reverse(quadL.begin(), quadL.end());
        r.ground.push_back(quadL);
        // The sector of the disc inside the quadrilateral (C, T1 → arc → T2), at the arc's radius and at the kerb's inner one.
        auto sector = [&](double R) {
            std::vector<Vec2> poly = { j.C };
            for (const Vec2& v : arcPoints(j.C, R, j.C + (j.T1 - j.C) * (R / j.radius), j.C + (j.T2 - j.C) * (R / j.radius), 3.0)) poly.push_back(v);
            return F.toLocal(halvesOf(poly));
        };
        // Bounds of the quadrilateral in (s, o).
        double s0 = 1e300, s1 = -1e300, o0 = 1e300, o1 = -1e300;
        for (const Vec2& v : quadL) { s0 = std::min(s0, v.x); s1 = std::max(s1, v.x); o0 = std::min(o0, v.y); o1 = std::max(o1, v.y); }
        // Field: this road's rows carried on beyond its field edge (same course height, same bond).
        if (field) {
            const double L = field->unit.len, jt = std::max(0.0, field->unit.joint), rh = fieldRow;
            const double base = -half + ew;   // the rows' origin, as in `band`
            for (long k = (long)std::floor((o0 - base) / rh); base + k * rh < o1; ++k) {
                const double ra = base + k * rh, rb = ra + rh;
                const double shift = (field->unit.bond && (((k % 2) + 2) % 2)) ? 0.5 * L : 0.0;
                for (double s = std::floor((s0 + shift) / L) * L - shift; s < s1; s += L) {
                    RoadPiece pc;
                    pc.mat = 1; pc.s0 = s + 0.5 * jt; pc.s1 = s + L - 0.5 * jt; pc.o0 = ra + 0.5 * jt; pc.o1 = rb - 0.5 * jt;
                    std::vector<std::vector<Vec2>> parts = { { { pc.s0, pc.o0 }, { pc.s1, pc.o0 }, { pc.s1, pc.o1 }, { pc.s0, pc.o1 } } };
                    intersect(parts, quad);
                    subtract(parts, sector(j.radius));
                    emit(out, 1, parts, &pc);
                }
            }
        }
        // Kerb: along the arc, pieces of its unit's length (radial joints), outer edge ON the arc (the field's boundary),
        // inner edge a chord.
        if (j.kerb > 0.0) {
            int km = r.mats.size() > 2 ? 2 : -1;
            const Material* km_ = edge;
            if (km < 0 && A.mats.size() > 2) {   // this road has no kerb: the major's carries round the corner
                for (size_t m = 3; m < r.mats.size(); ++m) if (r.mats[m].id == A.mats[2].id) km = (int)m;
                if (km < 0) { r.mats.push_back(A.mats[2]); km = (int)r.mats.size() - 1; }
                km_ = findMaterial(plan, A.mats[2].id);
            }
            if (km >= 0 && km_) {
                const double len = std::max(0.2, km_->unit.len), jt = std::max(0.0, km_->unit.joint);
                const std::vector<Vec2> arc = arcPoints(j.C, j.radius, j.T1, j.T2, 3.0);
                double arcLen = 0.0;
                for (size_t k = 0; k + 1 < arc.size(); ++k) arcLen += length(arc[k + 1] - arc[k]);
                const int n = std::max(1, (int)std::lround(arcLen / len));
                const size_t steps = arc.size() - 1;
                for (int pc = 0; pc < n; ++pc) {
                    // Its outer edge = the arc's points from fraction pc/n to (pc+1)/n, shortened by half a joint each end.
                    const double f0 = (double)pc / n, f1 = (double)(pc + 1) / n;
                    const double gap = arcLen > 0.0 ? 0.5 * jt / arcLen : 0.0;
                    auto atF = [&](double f) {
                        const double x = std::clamp(f, 0.0, 1.0) * steps;
                        const size_t k = std::min(steps - 1, (size_t)x);
                        return arc[k] + (arc[k + 1] - arc[k]) * (x - k);
                    };
                    std::vector<Vec2> poly;
                    const double fa = f0 + gap, fb = f1 - gap;
                    if (fb <= fa) continue;
                    poly.push_back(j.C + (atF(fa) - j.C) * ((j.radius - j.kerb) / j.radius));
                    poly.push_back(atF(fa));
                    for (size_t k = (size_t)std::ceil(fa * steps + 1e-9); k < fb * steps - 1e-9 && k <= steps; ++k) poly.push_back(arc[k]);
                    poly.push_back(atF(fb));
                    poly.push_back(j.C + (atF(fb) - j.C) * ((j.radius - j.kerb) / j.radius));
                    std::vector<Vec2> loc;
                    for (const Vec2& v : poly) loc.push_back(F.toLocal(v));
                    std::vector<std::vector<Vec2>> parts = { loc };
                    emit(out, (uint8_t)km, parts, nullptr);
                }
            }
        }
        // Bed: the quadrilateral minus the unpaved inside of the arc, minus both roads' own beds.
        {
            std::vector<std::vector<Vec2>> parts = { quadL };
            subtract(parts, sector(std::max(0.05, j.radius - j.kerb)));
            subtract(parts, F.toLocal(bandHalves(r, nearestSegment(r, j.Q), half)));
            subtract(parts, F.toLocal(bandHalves(A, nearestSegment(A, j.Q), 0.5 * A.width)));
            emit(out, 0, parts, nullptr);
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const RoadPiece& a, const RoadPiece& b) { return a.centerS() < b.centerS(); });
    r.pieces = std::move(out);
}

std::vector<RoadLayout> layoutRoads(const Plan& plan, const Level& level, const RoadLayoutOptions& opt) {
    std::vector<RoadLayout> roads = layoutRoadAxes(plan, level, opt);
    const std::vector<RoadJunctionCorner> junctions = roadJunctions(roads);
    for (size_t i = 0; i < roads.size(); ++i) layRoadPieces(roads, i, plan, junctions, opt);
    return roads;
}

bool writeRoadPieces(const RoadLayout& r, double scale, const std::string& path, std::string* error) {
    std::ofstream f(path, std::ios::binary);
    if (!f) { if (error) *error = "cannot write " + path; return false; }
    auto u32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto f32 = [&](double v) { const float x = (float)v; f.write((const char*)&x, 4); };
    f.write("HPP1", 4);
    u32(r.ground.empty() ? 1 : 2);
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
    if (!r.ground.empty()) {
        u32((uint32_t)r.ground.size());
        for (const auto& g : r.ground) {
            const uint8_t head[4] = { (uint8_t)std::min<size_t>(g.size(), 255), 0, 0, 0 };
            f.write((const char*)head, 4);
            for (size_t k = 0; k < std::min<size_t>(g.size(), 255); ++k) { f32(g[k].x * scale); f32(g[k].y * scale); }
        }
    }
    if (!f) { if (error) *error = "write failed: " + path; return false; }
    return true;
}

} // namespace plans
