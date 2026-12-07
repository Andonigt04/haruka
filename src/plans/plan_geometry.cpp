#include "plans/plan_geometry.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace plans {

namespace {
constexpr double kPi = 3.14159265358979323846;
Vec2 lerp(const Vec2& a, const Vec2& b, double t) { return a + (b - a) * t; }
Vec2 rotate(const Vec2& p, const Vec2& c, double rad) {
    const double cs = std::cos(rad), sn = std::sin(rad);
    const Vec2 d = p - c;
    return { c.x + d.x * cs - d.y * sn, c.y + d.x * sn + d.y * cs };
}
int segCount(size_t n, bool closed) { return n < 2 ? 0 : (int)(closed ? n : n - 1); }
} // namespace

double polylineLength(const std::vector<Vec2>& pts, bool closed) {
    double s = 0.0;
    const int m = segCount(pts.size(), closed);
    for (int i = 0; i < m; ++i) s += length(pts[(size_t)(i + 1) % pts.size()] - pts[(size_t)i]);
    return s;
}

double polygonArea(const Polygon& poly) {
    double a = 0.0;
    for (size_t i = 0; i < poly.size(); ++i) a += cross(poly[i], poly[(i + 1) % poly.size()]);
    return 0.5 * a;
}

Vec2 polygonCentroid(const Polygon& poly) {
    const double A = polygonArea(poly);
    if (std::abs(A) < 1e-12) {
        Vec2 c;
        for (const Vec2& p : poly) c += p;
        return poly.empty() ? c : c / (double)poly.size();
    }
    Vec2 c;
    for (size_t i = 0; i < poly.size(); ++i) {
        const Vec2& a = poly[i];
        const Vec2& b = poly[(i + 1) % poly.size()];
        const double k = cross(a, b);
        c += (a + b) * k;
    }
    return c / (6.0 * A);
}

bool pointInPolygon(const Vec2& p, const Polygon& poly) {
    bool in = false;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const Vec2& a = poly[i];
        const Vec2& b = poly[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) in = !in;
    }
    return in;
}

double distToSegment(const Vec2& p, const Vec2& a, const Vec2& b, double* t) {
    const Vec2 ab = b - a;
    const double l2 = dot(ab, ab);
    double u = l2 > 1e-18 ? dot(p - a, ab) / l2 : 0.0;
    u = std::clamp(u, 0.0, 1.0);
    if (t) *t = u;
    return length(p - (a + ab * u));
}

double distToPolyline(const Vec2& p, const std::vector<Vec2>& pts, bool closed, double* along) {
    if (pts.size() == 1) { if (along) *along = 0.0; return length(p - pts[0]); }
    double best = 1e300, bestAlong = 0.0, s = 0.0;
    const int m = segCount(pts.size(), closed);
    for (int i = 0; i < m; ++i) {
        const Vec2& a = pts[(size_t)i];
        const Vec2& b = pts[(size_t)(i + 1) % pts.size()];
        double t = 0.0;
        const double d = distToSegment(p, a, b, &t);
        const double L = length(b - a);
        if (d < best) { best = d; bestAlong = s + t * L; }
        s += L;
    }
    if (along) *along = bestAlong;
    return best;
}

PathPoint pointAlong(const std::vector<Vec2>& pts, bool closed, double s) {
    PathPoint r;
    const int m = segCount(pts.size(), closed);
    if (m == 0) { if (!pts.empty()) r.pos = pts[0]; return r; }
    double acc = 0.0;
    for (int i = 0; i < m; ++i) {
        const Vec2& a = pts[(size_t)i];
        const Vec2& b = pts[(size_t)(i + 1) % pts.size()];
        const double L = length(b - a);
        if (s <= acc + L || i == m - 1) {
            const double t = L > 1e-12 ? std::clamp((s - acc) / L, 0.0, 1.0) : 0.0;
            r.pos = lerp(a, b, t); r.dir = normalize(b - a); r.segment = i;
            return r;
        }
        acc += L;
    }
    return r;
}

// ── Bandas ──────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────

Band lineBand(const Element& line, const std::vector<const Element*>& openings) {
    Band band;
    const std::vector<Vec2>& P = line.pts;
    const size_t n = P.size();
    const bool closed = line.closed && n >= 3;
    const int m = segCount(n, closed);
    const double h = 0.5 * line.thickness;
    if (m == 0 || h <= 0.0) return band;

    // Las esquinas: cada vértice da un punto a la izquierda y otro a la derecha, a inglete.
    std::vector<Vec2> L(n), R(n);
    for (size_t i = 0; i < n; ++i) {
        const bool hasIn = closed || i > 0, hasOut = closed || i + 1 < n;
        const Vec2 dIn = hasIn ? normalize(P[i] - P[(i + n - 1) % n]) : Vec2{};
        const Vec2 dOut = hasOut ? normalize(P[(i + 1) % n] - P[i]) : Vec2{};
        if (hasIn && hasOut) {
            const Vec2 n0 = perp(dIn), n1 = perp(dOut);
            Vec2 mdir = n0 + n1;
            if (length(mdir) < 1e-9) mdir = n0;   // vuelta atrás: sin inglete
            mdir = normalize(mdir);
            double c = dot(mdir, n0);
            const double len = h / std::max(c, 0.25);   // tope del inglete: 4 grosores (un pico muy agudo se corta)
            L[i] = P[i] + mdir * len; R[i] = P[i] - mdir * len;
        } else {
            const Vec2 nn = perp(hasOut ? dOut : dIn);
            L[i] = P[i] + nn * h; R[i] = P[i] - nn * h;
        }
    }

    // Los huecos, como intervalos por la línea.
    std::vector<std::pair<double, double>> cuts;
    for (const Element* o : openings)
        if (o && o->width > 0.0) cuts.push_back({ o->along - 0.5 * o->width, o->along + 0.5 * o->width });

    double s0 = 0.0;
    for (int i = 0; i < m; ++i) {
        const size_t a = (size_t)i, b = (size_t)(i + 1) % n;
        const double segL = length(P[b] - P[a]);
        if (segL < 1e-9) continue;
        const double s1 = s0 + segL;
        // Lo que queda macizo de este tramo, en fracción del tramo.
        std::vector<std::pair<double, double>> solid{ { 0.0, 1.0 } };
        for (const auto& c : cuts) {
            const double f0 = (c.first - s0) / segL, f1 = (c.second - s0) / segL;
            if (f1 <= 0.0 || f0 >= 1.0) continue;
            std::vector<std::pair<double, double>> next;
            for (const auto& sp : solid) {
                if (f1 <= sp.first || f0 >= sp.second) { next.push_back(sp); continue; }
                if (f0 > sp.first) next.push_back({ sp.first, f0 });
                if (f1 < sp.second) next.push_back({ f1, sp.second });
            }
            solid.swap(next);
        }
        // Un punto de cada cara a la fracción `f` del eje: en los extremos del tramo, el del inglete; dentro, el perpendicular al
        // eje (las caras son paralelas a él) — interpolar entre los dos ingletes dejaba las jambas torcidas.
        const Vec2 nrm = perp(normalize(P[b] - P[a]));
        auto onL = [&](double f) { return f <= 1e-9 ? L[a] : f >= 1.0 - 1e-9 ? L[b] : lerp(P[a], P[b], f) + nrm * h; };
        auto onR = [&](double f) { return f <= 1e-9 ? R[a] : f >= 1.0 - 1e-9 ? R[b] : lerp(P[a], P[b], f) - nrm * h; };
        for (const auto& sp : solid) {
            if (sp.second - sp.first < 1e-9) continue;
            const Vec2 la = onL(sp.first), lb = onL(sp.second);
            const Vec2 ra = onR(sp.first), rb = onR(sp.second);
            band.pieces.push_back({ la, lb, rb, ra });
            band.edges.push_back({ la, lb });
            band.edges.push_back({ ra, rb });
            // Las jambas (un corte dentro del tramo) y los extremos de una línea abierta.
            const bool startCut = sp.first > 1e-9, endCut = sp.second < 1.0 - 1e-9;
            if (startCut || (!closed && i == 0)) band.edges.push_back({ la, ra });
            if (endCut || (!closed && i == m - 1)) band.edges.push_back({ lb, rb });
        }
        s0 = s1;
    }
    return band;
}

namespace {
// Each vertex's unit-left offset, mitred like lineBand (capped at 4×).
std::vector<Vec2> mitres(const std::vector<Vec2>& P, bool closed) {
    const size_t n = P.size();
    std::vector<Vec2> M(n);
    for (size_t i = 0; i < n; ++i) {
        const bool hasIn = closed || i > 0, hasOut = closed || i + 1 < n;
        const Vec2 dIn = hasIn ? normalize(P[i] - P[(i + n - 1) % n]) : Vec2{};
        const Vec2 dOut = hasOut ? normalize(P[(i + 1) % n] - P[i]) : Vec2{};
        if (hasIn && hasOut) {
            const Vec2 n0 = perp(dIn), n1 = perp(dOut);
            Vec2 mdir = n0 + n1;
            if (length(mdir) < 1e-9) mdir = n0;
            mdir = normalize(mdir);
            M[i] = mdir / std::max(dot(mdir, n0), 0.25);
        } else M[i] = perp(hasOut ? dOut : dIn);
    }
    return M;
}
} // namespace

std::vector<PathRun> cutPath(const std::vector<Vec2>& in, bool closedIn, const std::vector<std::pair<double, double>>& cutsIn) {
    std::vector<PathRun> out;
    const bool closed = closedIn && in.size() >= 3;
    if (in.size() < 2) return out;
    std::vector<Vec2> P = in, M = mitres(in, closed);
    if (closed) { P.push_back(in[0]); M.push_back(M[0]); }
    std::vector<double> S(P.size(), 0.0);
    for (size_t i = 1; i < P.size(); ++i) S[i] = S[i - 1] + length(P[i] - P[i - 1]);
    const double L = S.back();
    if (L < 1e-9) return out;
    std::vector<std::pair<double, double>> cuts;
    for (const auto& c : cutsIn) {
        if (!(c.second > c.first)) continue;
        cuts.push_back(c);
        if (closed) { cuts.push_back({ c.first + L, c.second + L }); cuts.push_back({ c.first - L, c.second - L }); }
    }
    std::vector<std::pair<double, double>> solid{ { 0.0, L } };
    for (const auto& c : cuts) {
        std::vector<std::pair<double, double>> next;
        for (const auto& s : solid) {
            if (c.second <= s.first || c.first >= s.second) { next.push_back(s); continue; }
            if (c.first > s.first) next.push_back({ s.first, c.first });
            if (c.second < s.second) next.push_back({ c.second, s.second });
        }
        solid.swap(next);
    }
    if (closed && solid.size() == 1 && solid[0].first <= 1e-9 && solid[0].second >= L - 1e-9) {
        PathRun r;
        r.closed = true;
        r.pos = in;
        r.off.assign(M.begin(), M.begin() + (long)in.size());
        for (size_t i = 0; i < in.size(); ++i) r.dir.push_back(normalize(in[(i + 1) % in.size()] - in[i]));
        out.push_back(std::move(r));
        return out;
    }
    constexpr double eps = 1e-9;
    auto pointAt = [&](double s, Vec2& pos, Vec2& off) {
        size_t k = 0;
        while (k + 2 < P.size() && S[k + 1] < s) ++k;
        if (std::abs(s - S[k]) <= eps) { pos = P[k]; off = M[k]; return; }
        if (std::abs(s - S[k + 1]) <= eps) { pos = P[k + 1]; off = M[k + 1]; return; }
        const double segL = S[k + 1] - S[k];
        pos = lerp(P[k], P[k + 1], segL > 0 ? (s - S[k]) / segL : 0.0);
        off = perp(normalize(P[k + 1] - P[k]));
    };
    for (const auto& sp : solid) {
        if (sp.second - sp.first < eps) continue;
        PathRun r;
        Vec2 pos, off;
        pointAt(sp.first, pos, off);
        r.pos.push_back(pos); r.off.push_back(off);
        for (size_t j = 0; j < P.size(); ++j)
            if (S[j] > sp.first + eps && S[j] < sp.second - eps) { r.pos.push_back(P[j]); r.off.push_back(M[j]); }
        pointAt(sp.second, pos, off);
        r.pos.push_back(pos); r.off.push_back(off);
        for (size_t i = 0; i + 1 < r.pos.size(); ++i) r.dir.push_back(normalize(r.pos[i + 1] - r.pos[i]));
        out.push_back(std::move(r));
    }
    return out;
}

MoldingPath moldingPath(const Plan& plan, int level, const Element& e) {
    MoldingPath mp;
    if (!isMolding(e)) return mp;
    mp.side = e.flip ? -1.0 : 1.0;
    const Element* h = e.host ? plan.find(e.host) : nullptr;
    if (h && h->kind == Kind::Line && h->thickness > 0.0 && h->pts.size() >= 2) {
        mp.host = h;
        mp.pts = h->pts;
        mp.closed = h->closed && h->pts.size() >= 3;
        mp.face = 0.5 * h->thickness;
        if (level >= 0 && level < (int)plan.levels.size())
            for (const Element& o : plan.levels[(size_t)level].elements)
                if (o.kind == Kind::Opening && o.host == h->id && o.width > 0.0) mp.openings.push_back(&o);
    } else {
        mp.pts = e.pts;
        mp.closed = e.closed && e.pts.size() >= 3;
    }
    mp.valid = mp.pts.size() >= 2;
    return mp;
}

std::vector<Vec2> moldingFaceLine(const MoldingPath& mp) {
    std::vector<Vec2> out;
    if (!mp.valid) return out;
    const std::vector<Vec2> M = mitres(mp.pts, mp.closed);
    for (size_t i = 0; i < mp.pts.size(); ++i) out.push_back(mp.pts[i] + M[i] * (mp.side * mp.face));
    return out;
}

OpeningFrame openingFrame(const Element& opening, const Element& host) {
    OpeningFrame f;
    if (host.pts.size() < 2) return f;
    const PathPoint pp = pointAlong(host.pts, host.closed && host.pts.size() >= 3, opening.along);
    if (pp.segment < 0) return f;
    f.center = pp.pos; f.dir = pp.dir; f.normal = perp(pp.dir);
    f.jambA = f.center - f.dir * (0.5 * opening.width);
    f.jambB = f.center + f.dir * (0.5 * opening.width);
    f.halfThick = 0.5 * host.thickness;
    f.valid = true;
    return f;
}

std::vector<std::vector<Vec2>> openingSymbol(const Element& opening, const Element& host) {
    std::vector<std::vector<Vec2>> out;
    const OpeningFrame f = openingFrame(opening, host);
    if (!f.valid) return out;
    const double h = std::max(f.halfThick, 0.0);
    if (opening.style == "window") {
        // Ventana: las dos caras del muro (el marco) y el vidrio en medio.
        out.push_back({ f.jambA + f.normal * h, f.jambB + f.normal * h });
        out.push_back({ f.jambA - f.normal * h, f.jambB - f.normal * h });
        out.push_back({ f.jambA, f.jambB });
    } else if (opening.style == "door") {
        // Puerta: la hoja abierta a 90° desde la bisagra y el arco que barre hasta la otra jamba, por la cara hacia donde abre.
        const Vec2 side = opening.flip ? f.normal * -1.0 : f.normal;
        const Vec2 hingeAxis = opening.mirror ? f.jambB : f.jambA;
        const Vec2 otherAxis = opening.mirror ? f.jambA : f.jambB;
        const Vec2 hinge = hingeAxis + side * h, other = otherAxis + side * h;
        const double w = opening.width;
        const Vec2 tip = hinge + side * w;
        out.push_back({ hinge, tip });
        const double a0 = std::atan2(side.y, side.x);
        const Vec2 to = other - hinge;
        double a1 = std::atan2(to.y, to.x);
        double da = a1 - a0;
        while (da > kPi) da -= 2.0 * kPi;
        while (da < -kPi) da += 2.0 * kPi;
        std::vector<Vec2> arc;
        const int steps = 24;
        for (int k = 0; k <= steps; ++k) {
            const double a = a0 + da * (double)k / steps;
            arc.push_back(hinge + Vec2{ std::cos(a), std::sin(a) } * w);
        }
        out.push_back(arc);
    }
    return out;
}

// ── Rayado ──────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────

std::vector<std::pair<Vec2, Vec2>> hatchLines(const std::vector<Polygon>& polys, double angleDeg, double spacing) {
    std::vector<std::pair<Vec2, Vec2>> out;
    if (!(spacing > 0.0)) return out;
    const double a = angleDeg * kPi / 180.0;
    const Vec2 du{ std::cos(a), std::sin(a) }, dv{ -std::sin(a), std::cos(a) };
    double vmin = 1e300, vmax = -1e300;
    for (const Polygon& poly : polys) for (const Vec2& p : poly) { const double v = dot(p, dv); vmin = std::min(vmin, v); vmax = std::max(vmax, v); }
    if (vmin > vmax) return out;
    const long k0 = (long)std::ceil(vmin / spacing), k1 = (long)std::floor(vmax / spacing);
    if (k1 - k0 > 20000) return out;   // un rayado de más de 20 000 líneas no se lee: se deja sin rayar
    std::vector<double> us;
    for (long k = k0; k <= k1; ++k) {
        const double v = (double)k * spacing;
        us.clear();
        for (const Polygon& poly : polys)
            for (size_t i = 0; i < poly.size(); ++i) {
                const Vec2& p = poly[i];
                const Vec2& q = poly[(i + 1) % poly.size()];
                const double v1 = dot(p, dv), v2 = dot(q, dv);
                if ((v1 <= v && v < v2) || (v2 <= v && v < v1)) {
                    const double t = (v - v1) / (v2 - v1);
                    us.push_back(dot(p, du) + t * (dot(q, du) - dot(p, du)));
                }
            }
        std::sort(us.begin(), us.end());
        for (size_t i = 0; i + 1 < us.size(); i += 2)
            if (us[i + 1] - us[i] > 1e-9) out.push_back({ du * us[i] + dv * v, du * us[i + 1] + dv * v });
    }
    return out;
}

// ── Cotas y textos ──────────────────────────────────────────────────────────────────────────────────────────────────────────────────

DimensionGeom dimensionGeom(const Element& dim, double tick) {
    DimensionGeom g;
    if (dim.pts.size() < 2) return g;
    const Vec2 a = dim.pts[0], b = dim.pts[1];
    g.value = length(b - a);
    const Vec2 d = normalize(b - a), nn = perp(d);
    const double off = dim.offset;
    const Vec2 A = a + nn * off, B = b + nn * off;
    const double sgn = off >= 0.0 ? 1.0 : -1.0;
    // Las líneas de referencia: desde un poco fuera del punto medido hasta un poco más allá de la línea de cota.
    g.lines.push_back({ a + nn * (sgn * std::min(std::abs(off), tick * 0.6)), A + nn * (sgn * tick) });
    g.lines.push_back({ b + nn * (sgn * std::min(std::abs(off), tick * 0.6)), B + nn * (sgn * tick) });
    g.lines.push_back({ A - d * tick, B + d * tick });
    const Vec2 sl = normalize(d + nn) * (0.5 * tick * 1.4142);
    g.ticks.push_back({ A - sl, A + sl });
    g.ticks.push_back({ B - sl, B + sl });
    double ang = std::atan2(d.y, d.x) * 180.0 / kPi;
    Vec2 up = nn;
    // Que el texto se lea de abajo arriba o de izquierda a derecha.
    if (ang > 90.0 + 1e-6 || ang <= -90.0 + 1e-6) { ang += ang > 0 ? -180.0 : 180.0; up = up * -1.0; }
    g.angleDeg = ang;
    g.textAt = (A + B) * 0.5 + up * (tick * 0.5);
    return g;
}

std::string formatLength(double m) {
    char b[48];
    std::snprintf(b, sizeof b, "%.2f", m);
    std::string s(b);
    for (char& c : s) if (c == '.') c = ',';
    return s;
}

std::string formatArea(double m2) {
    if (std::abs(m2) < 1e6) return formatLength(m2) + " m²";
    // Un territorio: km², sin decimales a partir de mil y con los miles separados (20.154.000 km²).
    const double km2 = m2 / 1e6;
    if (std::abs(km2) < 1000.0) return formatLength(km2) + " km²";
    std::string d = std::to_string((long long)std::llround(std::abs(km2))), out;
    for (size_t i = 0; i < d.size(); ++i) { if (i && (d.size() - i) % 3 == 0) out += '.'; out += d[i]; }
    return (km2 < 0 ? "-" : "") + out + " km²";
}

// ── Cajas, selección ────────────────────────────────────────────────────────────────────────────────────────────────────────────────

Bounds elementBounds(const Plan& plan, const Element& e) {
    Bounds b;
    switch (e.kind) {
    case Kind::Line:
        if (isMolding(e) && e.host) {
            const int lv = plan.levelOf(e.id);
            for (const Vec2& p : moldingFaceLine(moldingPath(plan, lv, e))) b.add(p);
            if (b.valid()) break;
        }
        for (const Vec2& p : e.pts) b.add(p);
        if (b.valid() && e.thickness > 0.0) { b.lo -= Vec2{ e.thickness, e.thickness }; b.hi += Vec2{ e.thickness, e.thickness }; }
        break;
    case Kind::Opening:
        if (const Element* host = plan.find(e.host)) {
            const OpeningFrame f = openingFrame(e, *host);
            if (f.valid) {
                b.add(f.jambA + f.normal * f.halfThick); b.add(f.jambA - f.normal * f.halfThick);
                b.add(f.jambB + f.normal * f.halfThick); b.add(f.jambB - f.normal * f.halfThick);
                for (const auto& pl : openingSymbol(e, *host)) for (const Vec2& p : pl) b.add(p);
            }
        }
        break;
    case Kind::Outline:
        for (const Vec2& p : e.pts) b.add(p);
        break;
    case Kind::Point:
        if (!e.pts.empty()) { const double r = 0.5 * std::max(e.width, 0.1); b.add(e.pts[0] - Vec2{ r, r }); b.add(e.pts[0] + Vec2{ r, r }); }
        break;
    case Kind::Text:
        if (!e.pts.empty()) {
            // Aproximada: el texto mide en papel; a la escala de trabajo, su alto y ~0,6 alto por letra.
            const double hgt = e.textSize * plan.scale / 1000.0, w = hgt * 0.6 * (double)std::max<size_t>(e.text.size(), 1);
            b.add(e.pts[0]); b.add(e.pts[0] + Vec2{ w, hgt });
        }
        break;
    case Kind::Dimension:
        if (e.pts.size() >= 2) {
            const DimensionGeom g = dimensionGeom(e, 0.2);
            for (const auto& l : g.lines) { b.add(l.first); b.add(l.second); }
        }
        break;
    case Kind::Image:
        for (const Vec2& c : e.pts) b.add(c);
        break;
    case Kind::Ref:
        if (!e.pts.empty()) {
            for (const Vec2& c : refCorners(e)) b.add(c);
            b.add(e.pts[0]);
        }
        break;
    }
    return b;
}

Vec2 refToParent(const Element& ref, const Vec2& q) {
    const Vec2 at = ref.pts.empty() ? Vec2{} : ref.pts[0];
    return rotate(q * refScale(ref), {}, ref.rotation * kPi / 180.0) + at;
}

Vec2 parentToRef(const Element& ref, const Vec2& p) {
    const Vec2 at = ref.pts.empty() ? Vec2{} : ref.pts[0];
    return rotate(p - at, {}, -ref.rotation * kPi / 180.0) * (1.0 / refScale(ref));
}

std::vector<Vec2> refCorners(const Element& ref) {
    const Vec2 lo = ref.extentLo, hi = ref.extentHi;
    if (!(lo.x < hi.x && lo.y < hi.y)) return {};
    return { refToParent(ref, lo), refToParent(ref, { hi.x, lo.y }), refToParent(ref, hi), refToParent(ref, { lo.x, hi.y }) };
}

std::string resolveRefPath(const std::string& baseDir, const std::string& ref) {
    namespace fs = std::filesystem;
    if (ref.empty()) return {};
    const fs::path r(ref);
    if (r.is_absolute() || baseDir.empty()) return r.lexically_normal().string();
    return (fs::path(baseDir) / r).lexically_normal().string();
}

std::string relativeRefPath(const std::string& baseDir, const std::string& absPath) {
    namespace fs = std::filesystem;
    if (baseDir.empty()) return absPath;
    const fs::path rel = fs::path(absPath).lexically_relative(fs::path(baseDir));
    return rel.empty() ? absPath : rel.generic_string();
}

Bounds levelBounds(const Plan& plan, int level) {
    Bounds b;
    if (level < 0 || level >= (int)plan.levels.size()) return b;
    for (const Element& e : plan.levels[(size_t)level].elements) b.add(elementBounds(plan, e));
    return b;
}

uint32_t pickElement(const Plan& plan, int level, const Vec2& p, double tol) {
    if (level < 0 || level >= (int)plan.levels.size()) return 0;
    const auto& els = plan.levels[(size_t)level].elements;
    // Por orden: huecos, luego lo pequeño (puntos, textos, cotas), luego las líneas y por último el interior de un contorno
    // (si no, dentro de una habitación no se podría tocar nada más).
    for (int pass = 0; pass < 5; ++pass)
        for (auto it = els.rbegin(); it != els.rend(); ++it) {
            const Element& e = *it;
            switch (pass) {
            case 0:
                if (e.kind == Kind::Opening)
                    if (const Element* host = plan.find(e.host)) {
                        const OpeningFrame f = openingFrame(e, *host);
                        if (f.valid && distToSegment(p, f.jambA, f.jambB) <= std::max(tol, f.halfThick)) return e.id;
                    }
                break;
            case 1:
                if (e.kind == Kind::Point && !e.pts.empty() && length(p - e.pts[0]) <= std::max(tol, 0.5 * e.width)) return e.id;
                if (e.kind == Kind::Text || e.kind == Kind::Dimension) {
                    const Bounds b = elementBounds(plan, e);
                    if (e.kind == Kind::Dimension) {
                        const DimensionGeom g = dimensionGeom(e, 0.2);
                        for (const auto& l : g.lines) if (distToSegment(p, l.first, l.second) <= tol) return e.id;
                    } else if (b.valid() && p.x >= b.lo.x - tol && p.x <= b.hi.x + tol && p.y >= b.lo.y - tol && p.y <= b.hi.y + tol) {
                        return e.id;
                    }
                }
                break;
            case 2:
                if (e.kind == Kind::Line && isMolding(e) && e.host) {   // a molding on a wall: picked on its face
                    const MoldingPath mp = moldingPath(plan, level, e);
                    if (mp.valid && distToPolyline(p, moldingFaceLine(mp), mp.closed) <= tol) return e.id;
                    if (mp.host) break;
                }
                if (e.kind == Kind::Line && distToPolyline(p, e.pts, e.closed && e.pts.size() >= 3) <= std::max(tol, 0.5 * e.thickness)) return e.id;
                if (e.kind == Kind::Outline && e.pts.size() >= 2 && distToPolyline(p, e.pts, true) <= tol) return e.id;
                // Una imagen es el fondo: se coge por su borde (por dentro se dibuja encima de ella).
                if (e.kind == Kind::Image && e.pts.size() >= 2) {
                    const Vec2 lo = e.pts[0], hi = e.pts[1];
                    if (distToPolyline(p, { lo, { hi.x, lo.y }, hi, { lo.x, hi.y } }, true) <= tol) return e.id;
                }
                break;
            case 3:
                if (e.kind == Kind::Ref) {
                    const auto c = refCorners(e);
                    if ((c.size() == 4 && pointInPolygon(p, c)) || (!e.pts.empty() && length(p - e.pts[0]) <= tol)) return e.id;
                }
                break;
            case 4:
                if (e.kind == Kind::Outline && e.pts.size() >= 3 && pointInPolygon(p, e.pts)) return e.id;
                break;
            }
        }
    return 0;
}

std::vector<uint32_t> elementsInBox(const Plan& plan, int level, const Bounds& box) {
    std::vector<uint32_t> out;
    if (level < 0 || level >= (int)plan.levels.size()) return out;
    for (const Element& e : plan.levels[(size_t)level].elements) {
        const Bounds b = elementBounds(plan, e);
        if (b.valid() && b.lo.x >= box.lo.x && b.lo.y >= box.lo.y && b.hi.x <= box.hi.x && b.hi.y <= box.hi.y) out.push_back(e.id);
    }
    return out;
}

// ── Ajustes ─────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────

const char* snapLabel(SnapKind k) {
    switch (k) {
    case SnapKind::Grid: return "grid";
    case SnapKind::Endpoint: return "endpoint";
    case SnapKind::Midpoint: return "midpoint";
    case SnapKind::OnLine: return "on line";
    case SnapKind::Ortho: return "angle";
    default: return "";
    }
}

SnapResult snapPoint(const Plan& plan, int level, const Vec2& raw, const SnapOptions& opt) {
    SnapResult best{ raw, SnapKind::None };
    double bestD = opt.radius;
    const bool inLevel = level >= 0 && level < (int)plan.levels.size();
    auto consider = [&](const Vec2& c, SnapKind k) {
        const double d = length(c - raw);
        if (d < bestD) { bestD = d; best = { c, k }; }
    };
    if (inLevel && (opt.endpoints || opt.midpoints)) {
        for (const Element& e : plan.levels[(size_t)level].elements) {
            if (e.id == opt.ignore) continue;
            const bool closed = e.kind == Kind::Outline || (e.kind == Kind::Line && e.closed && e.pts.size() >= 3);
            if (opt.endpoints) for (const Vec2& p : e.pts) consider(p, SnapKind::Endpoint);
            if (opt.midpoints && (e.kind == Kind::Line || e.kind == Kind::Outline)) {
                const int m = segCount(e.pts.size(), closed);
                for (int i = 0; i < m; ++i) consider((e.pts[(size_t)i] + e.pts[(size_t)(i + 1) % e.pts.size()]) * 0.5, SnapKind::Midpoint);
            }
        }
    }
    if (best.kind != SnapKind::None) return best;
    if (opt.ortho && opt.from) {
        const Vec2 d = raw - *opt.from;
        const double L = length(d);
        if (L > 1e-9) {
            const double step = std::max(opt.angleStep, 1.0) * kPi / 180.0;
            const double a = std::round(std::atan2(d.y, d.x) / step) * step;
            const Vec2 dir{ std::cos(a), std::sin(a) };
            double t = dot(d, dir);
            if (opt.grid && opt.gridStep > 0.0) t = std::round(t / opt.gridStep) * opt.gridStep;   // la longitud, a la rejilla
            return { *opt.from + dir * t, SnapKind::Ortho };
        }
    }
    if (inLevel && opt.onLine) {
        for (const Element& e : plan.levels[(size_t)level].elements) {
            if (e.id == opt.ignore || (e.kind != Kind::Line && e.kind != Kind::Outline)) continue;
            const bool closed = e.kind == Kind::Outline || (e.closed && e.pts.size() >= 3);
            double along = 0.0;
            if (distToPolyline(raw, e.pts, closed, &along) < bestD) {
                const PathPoint pp = pointAlong(e.pts, closed, along);
                consider(pp.pos, SnapKind::OnLine);
            }
        }
        if (best.kind != SnapKind::None) return best;
    }
    if (opt.grid && opt.gridStep > 0.0)
        return { { std::round(raw.x / opt.gridStep) * opt.gridStep, std::round(raw.y / opt.gridStep) * opt.gridStep }, SnapKind::Grid };
    return best;
}

double openingAlongAt(const Element& host, const Vec2& p, double width) {
    const bool closed = host.closed && host.pts.size() >= 3;
    const double L = polylineLength(host.pts, closed);
    if (L < width) return -1.0;
    double along = 0.0;
    distToPolyline(p, host.pts, closed, &along);
    return closed ? along : std::clamp(along, 0.5 * width, L - 0.5 * width);
}

void translateElement(Element& e, const Vec2& d) { for (Vec2& p : e.pts) p += d; }

void rotateElement(Element& e, const Vec2& c, double deg) {
    const double r = deg * kPi / 180.0;
    if (e.kind == Kind::Image && e.pts.size() >= 2) {   // va a ejes: se mueve su centro, no se gira
        const Vec2 m = (e.pts[0] + e.pts[1]) * 0.5;
        translateElement(e, rotate(m, c, r) - m);
        return;
    }
    for (Vec2& p : e.pts) p = rotate(p, c, r);
    if (e.kind == Kind::Point || e.kind == Kind::Text || e.kind == Kind::Ref) e.rotation = std::fmod(e.rotation + deg, 360.0);
}

void mirrorElement(Element& e, const Vec2& c, bool vertical) {
    if (e.kind == Kind::Image && e.pts.size() >= 2) {   // tampoco se voltea (el mapa no se lee al revés): se mueve
        const Vec2 m = (e.pts[0] + e.pts[1]) * 0.5;
        translateElement(e, vertical ? Vec2{ 2.0 * (c.x - m.x), 0.0 } : Vec2{ 0.0, 2.0 * (c.y - m.y) });
        return;
    }
    for (Vec2& p : e.pts) { if (vertical) p.x = 2.0 * c.x - p.x; else p.y = 2.0 * c.y - p.y; }
    if (e.kind == Kind::Point) e.rotation = vertical ? 180.0 - e.rotation : -e.rotation;
    // Un contorno queda del revés (horario): da igual para el área (se toma en valor absoluto) y para el dibujo.
    if (e.kind == Kind::Dimension) e.offset = -e.offset;   // la cota sigue al mismo lado de lo que mide
}

} // namespace plans
