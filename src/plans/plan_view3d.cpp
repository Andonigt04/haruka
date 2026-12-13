#include "plans/plan_view3d.h"

#include <algorithm>
#include <cmath>

namespace plans {

namespace {
constexpr double kPi = 3.14159265358979323846;
double rad(double d) { return d * kPi / 180.0; }
Vec3 sub(const Vec3& a, const Vec3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
Vec3 crs(const Vec3& a, const Vec3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
double dot3(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 unit(const Vec3& a) { const double l = std::sqrt(dot3(a, a)); return l > 1e-300 ? Vec3{ a.x / l, a.y / l, a.z / l } : Vec3{ 0, 0, 1 }; }
} // namespace

View3DData view3DData(const Mesh& m, const TextureLookup& textures) {
    View3DData d;
    Vec3 lo, hi;
    m.bounds(lo, hi);
    if (m.empty() || lo.x > hi.x) { d.lo = { 1, 1, 1 }; d.hi = { 0, 0, 0 }; return d; }
    d.origin = { 0.5 * (lo.x + hi.x), 0.5 * (lo.y + hi.y), 0.5 * (lo.z + hi.z) };
    d.lo = sub(lo, d.origin);
    d.hi = sub(hi, d.origin);
    size_t nv = 0, ni = 0;
    for (const MeshPart& p : m.parts) { nv += p.pos.size(); ni += p.idx.size(); }
    d.vertices.reserve(nv * View3DData::kFloats);
    d.indices.reserve(ni);
    for (const MeshPart& p : m.parts) {
        if (p.idx.empty()) continue;
        View3DData::Batch b;
        if (auto it = m.materials.find(p.key); it != m.materials.end()) {
            b.color = it->second.color;
            if (textures && !it->second.texture.empty()) b.texture = textures(it->second.texture);
        }
        const uint32_t base = (uint32_t)(d.vertices.size() / View3DData::kFloats);
        for (size_t i = 0; i < p.pos.size(); ++i) {
            const Vec3 q = sub(p.pos[i], d.origin);
            const Vec3 n = i < p.nrm.size() ? p.nrm[i] : Vec3{ 0, 0, 1 };
            const Vec2 uv = i < p.uv.size() ? p.uv[i] : Vec2{};
            for (double f : { q.x, q.y, q.z, n.x, n.y, n.z, uv.x, uv.y }) d.vertices.push_back((float)f);
        }
        b.first = (uint32_t)d.indices.size();
        for (uint32_t k : p.idx) d.indices.push_back(base + k);
        b.count = (uint32_t)p.idx.size();
        d.batches.push_back(b);
    }
    return d;
}

void OrbitCamera::fit(const Vec3& lo, const Vec3& hi, double aspect) {
    if (lo.x > hi.x) return;
    target = { 0.5 * (lo.x + hi.x), 0.5 * (lo.y + hi.y), 0.5 * (lo.z + hi.z) };
    const Vec3 half = sub(hi, target);
    const double r = std::max(std::sqrt(dot3(half, half)), 0.5);
    const double fov = std::atan(std::tan(0.5 * rad(fovDeg)) * std::min(1.0, std::max(aspect, 1e-3)));   // the narrower field
    distance = r / std::sin(fov) * 1.05;   // the bounding sphere inside it
}

void OrbitCamera::orbit(double dYawDeg, double dPitchDeg) {
    yaw = std::fmod(yaw + dYawDeg, 360.0);
    pitch = std::clamp(pitch + dPitchDeg, -89.0, 89.0);
}

void OrbitCamera::pan(double dxPx, double dyPx, double viewportH) {
    const double perPx = 2.0 * distance * std::tan(0.5 * rad(fovDeg)) / std::max(viewportH, 1.0);
    const Vec3 fwd = unit(sub(target, eye()));
    const Vec3 right = unit(crs(fwd, { 0, 0, 1 }));
    const Vec3 up = crs(right, fwd);
    // The scene follows the mouse: the target moves the other way.
    target = { target.x - (right.x * dxPx - up.x * dyPx) * perPx,
               target.y - (right.y * dxPx - up.y * dyPx) * perPx,
               target.z - (right.z * dxPx - up.z * dyPx) * perPx };
}

void OrbitCamera::zoom(double steps) {
    distance = std::clamp(distance * std::pow(0.85, steps), 0.05, 1e8);
}

Vec3 OrbitCamera::eye() const {
    const double cp = std::cos(rad(pitch));
    return { target.x + distance * cp * std::cos(rad(yaw)), target.y + distance * cp * std::sin(rad(yaw)),
             target.z + distance * std::sin(rad(pitch)) };
}

void OrbitCamera::viewProj(double aspect, float out[16]) const {
    const Vec3 e = eye();
    const Vec3 f = unit(sub(target, e));
    Vec3 s = crs(f, { 0, 0, 1 });
    if (dot3(s, s) < 1e-12) s = { 1, 0, 0 };
    s = unit(s);
    const Vec3 u = crs(s, f);
    // View (row-major here, written column-major below).
    const double V[4][4] = {
        { s.x, s.y, s.z, -dot3(s, e) },
        { u.x, u.y, u.z, -dot3(u, e) },
        { -f.x, -f.y, -f.z, dot3(f, e) },
        { 0, 0, 0, 1 } };
    const double n = std::max(distance * 0.002, 0.01), fa = distance * 50.0 + 1000.0;
    const double t = 1.0 / std::tan(0.5 * rad(fovDeg));
    const double P[4][4] = {
        { t / std::max(aspect, 1e-6), 0, 0, 0 },
        { 0, t, 0, 0 },
        { 0, 0, -(fa + n) / (fa - n), -2.0 * fa * n / (fa - n) },
        { 0, 0, -1, 0 } };
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) {
            double v = 0.0;
            for (int k = 0; k < 4; ++k) v += P[r][k] * V[k][c];
            out[c * 4 + r] = (float)v;
        }
}

} // namespace plans
