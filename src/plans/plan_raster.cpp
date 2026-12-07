#include "plans/plan_raster.h"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

namespace plans {

namespace {
constexpr int kSS = 2;   // suavizado: 2×2 muestras por píxel

// Relleno par-impar de un polígono en una rejilla de cobertura (1 byte por muestra) y su color por muestra.
struct Canvas {
    int w, h;
    std::vector<uint32_t> col;     // 0xRRGGBB por muestra
    std::vector<uint8_t>  cov;     // 1 = pintada
    Canvas(int w_, int h_) : w(w_), h(h_), col((size_t)w_ * h_, 0), cov((size_t)w_ * h_, 0) {}
    void fill(const std::vector<std::pair<double, double>>& poly, uint32_t c) { fillWith(poly, [c](int, int) { return c; }); }
    // The same, each sample's colour from `colorAt(x, y)` (sample coordinates).
    template <class ColorAt> void fillWith(const std::vector<std::pair<double, double>>& poly, const ColorAt& colorAt) {
        if (poly.size() < 3) return;
        double ymin = 1e300, ymax = -1e300;
        for (const auto& p : poly) { ymin = std::min(ymin, p.second); ymax = std::max(ymax, p.second); }
        const int y0 = std::max(0, (int)std::floor(ymin)), y1 = std::min(h - 1, (int)std::ceil(ymax));
        std::vector<double> xs;
        for (int y = y0; y <= y1; ++y) {
            const double yc = y + 0.5;
            xs.clear();
            for (size_t i = 0; i < poly.size(); ++i) {
                const auto& a = poly[i];
                const auto& b = poly[(i + 1) % poly.size()];
                if ((a.second <= yc && yc < b.second) || (b.second <= yc && yc < a.second))
                    xs.push_back(a.first + (yc - a.second) / (b.second - a.second) * (b.first - a.first));
            }
            std::sort(xs.begin(), xs.end());
            for (size_t i = 0; i + 1 < xs.size(); i += 2) {
                const int xa = std::max(0, (int)std::ceil(xs[i] - 0.5)), xb = std::min(w - 1, (int)std::floor(xs[i + 1] - 0.5));
                for (int x = xa; x <= xb; ++x) { col[(size_t)y * w + x] = colorAt(x, y); cov[(size_t)y * w + x] = 1; }
            }
        }
    }
    // Un trazo: cada tramo como un rectángulo de su grosor, y un cuadrado en cada unión (que no queden muescas).
    void stroke(const std::vector<std::pair<double, double>>& pts, bool closed, double width, uint32_t c) {
        const double hw = 0.5 * std::max(width, 1.0);
        const size_t n = pts.size();
        if (n < 2) return;
        const size_t m = closed ? n : n - 1;
        for (size_t i = 0; i < m; ++i) {
            const auto& a = pts[i];
            const auto& b = pts[(i + 1) % n];
            double dx = b.first - a.first, dy = b.second - a.second;
            const double L = std::sqrt(dx * dx + dy * dy);
            if (L < 1e-9) continue;
            dx /= L; dy /= L;
            const double nx = -dy * hw, ny = dx * hw;
            fill({ { a.first + nx, a.second + ny }, { b.first + nx, b.second + ny }, { b.first - nx, b.second - ny }, { a.first - nx, a.second - ny } }, c);
        }
        for (size_t i = 0; i < n; ++i)
            fill({ { pts[i].first - hw, pts[i].second - hw }, { pts[i].first + hw, pts[i].second - hw },
                   { pts[i].first + hw, pts[i].second + hw }, { pts[i].first - hw, pts[i].second + hw } }, c);
    }
};

uint32_t be32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
void put32(std::string& s, uint32_t v) { for (int k = 3; k >= 0; --k) s += (char)((v >> (8 * k)) & 0xFF); }
void chunk(std::string& out, const char* type, const std::string& data) {
    put32(out, (uint32_t)data.size());
    std::string td = std::string(type, 4) + data;
    out += td;
    put32(out, (uint32_t)crc32(0L, (const Bytef*)td.data(), (uInt)td.size()));
}
uint32_t shadeRgb(uint32_t rgb, double k) {
    auto ch = [&](int s) { return (uint32_t)std::clamp((int)std::lround(((rgb >> s) & 0xFF) * k), 0, 255) << s; };
    return ch(16) | ch(8) | ch(0);
}
} // namespace

std::shared_ptr<const Image> ImageCache::get(const std::string& path) {
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(path, ec);
    if (ec) return nullptr;
    std::lock_guard<std::mutex> lock(mutex);
    Entry& e = entries[path];
    if (!e.img || e.time != t) {
        auto img = std::make_shared<Image>();
        if (!readPng(path, *img) || img->empty()) img.reset();
        e.img = std::move(img);
        e.time = t;
    }
    return e.img;
}

Image rasterize(const std::vector<Prim>& prims, const Bounds& view, int maxPx, int scale, const TextureLookup& texture) {
    Image img;
    if (!view.valid() || maxPx <= 0) return img;
    const Vec2 sz = view.size();
    const double ppm = maxPx / std::max(std::max(sz.x, sz.y), 1e-6);   // píxeles por metro
    img.w = std::max(1, (int)std::ceil(sz.x * ppm));
    img.h = std::max(1, (int)std::ceil(sz.y * ppm));
    Canvas cv(img.w * kSS, img.h * kSS);
    const double k = ppm * kSS;
    auto map = [&](const Vec2& p) { return std::make_pair((p.x - view.lo.x) * k, (view.hi.y - p.y) * k); };
    const double pxPerMm = ppm * scale / 1000.0;
    std::vector<std::pair<double, double>> q;
    std::map<const Image*, uint32_t> meanOf;
    for (const Prim& p : prims) {
        if (p.type == Prim::Type::Text || p.type == Prim::Type::Image) continue;   // a ese tamaño ni se leen ni hacen falta
        // Entirely outside the image (a stroke's width as margin): nothing to paint.
        if (!p.pts.empty()) {
            double lx = p.pts[0].x, hx = lx, ly = p.pts[0].y, hy = ly;
            for (const Vec2& v : p.pts) { lx = std::min(lx, v.x); hx = std::max(hx, v.x); ly = std::min(ly, v.y); hy = std::max(hy, v.y); }
            const double m = p.type == Prim::Type::Stroke ? 6.0 / ppm : 0.0;
            if (hx < view.lo.x - m || lx > view.hi.x + m || hy < view.lo.y - m || ly > view.hi.y + m) continue;
        }
        q.clear();
        for (const Vec2& v : p.pts) q.push_back(map(v));
        if (p.type == Prim::Type::Fill) {
            std::shared_ptr<const Image> tex = texture && !p.texture.empty() && p.tileM > 0.0 ? texture(p.texture) : nullptr;
            if (!tex) { cv.fill(q, p.color); continue; }
            const double tileS = p.tileM * k;   // samples per tile
            if (tileS < 2.0 * kSS) {
                auto it = meanOf.find(tex.get());
                if (it == meanOf.end()) it = meanOf.emplace(tex.get(), averageColor(*tex, p.color)).first;
                cv.fill(q, shadeRgb(it->second, p.shade));
                continue;
            }
            const Image& T = *tex;
            const double inv = 1.0 / tileS, ox = view.lo.x / p.tileM, oy = view.hi.y / p.tileM;
            const double shadeK = p.shade;
            cv.fillWith(q, [&](int x, int y) {
                // The sample's world point in tiles; the image's row 0 is the tile's top (as in the PDF and the canvas).
                double u = ox + (x + 0.5) * inv, v = oy - (y + 0.5) * inv;
                u -= std::floor(u); v -= std::floor(v);
                const int tx = std::min(T.w - 1, (int)(u * T.w)), ty = std::min(T.h - 1, (int)((1.0 - v) * T.h));
                const uint8_t* t = &T.rgba[((size_t)ty * T.w + tx) * 4];
                const uint32_t c = ((uint32_t)t[0] << 16) | ((uint32_t)t[1] << 8) | t[2];
                return shadeK == 1.0 ? c : shadeRgb(c, shadeK);
            });
        }
        else cv.stroke(q, p.closed, std::clamp(p.widthMm * pxPerMm, 0.6, 6.0) * kSS, p.color);
    }
    // De 2×2 muestras a un píxel: color medio de las pintadas, opacidad = cuántas lo están.
    img.rgba.assign((size_t)img.w * img.h * 4, 0);
    for (int y = 0; y < img.h; ++y)
        for (int x = 0; x < img.w; ++x) {
            int n = 0; unsigned r = 0, g = 0, b = 0;
            for (int sy = 0; sy < kSS; ++sy)
                for (int sx = 0; sx < kSS; ++sx) {
                    const size_t i = (size_t)(y * kSS + sy) * cv.w + (x * kSS + sx);
                    if (!cv.cov[i]) continue;
                    ++n; r += (cv.col[i] >> 16) & 0xFF; g += (cv.col[i] >> 8) & 0xFF; b += cv.col[i] & 0xFF;
                }
            if (!n) continue;
            uint8_t* o = &img.rgba[((size_t)y * img.w + x) * 4];
            o[0] = (uint8_t)(r / n); o[1] = (uint8_t)(g / n); o[2] = (uint8_t)(b / n); o[3] = (uint8_t)(255 * n / (kSS * kSS));
        }
    return img;
}

std::vector<char> seenPrims(const std::vector<Prim>& prims, const Bounds& view, double ppm) {
    std::vector<char> seen(prims.size(), 1);
    if (!view.valid() || !(ppm > 0.0)) return seen;
    const int w = std::max(1, (int)std::ceil(view.size().x * ppm)), h = std::max(1, (int)std::ceil(view.size().y * ppm));
    if ((double)w * h > 4.0e8) return seen;   // too big to check: all of it
    Canvas cv(w, h);
    std::vector<std::pair<double, double>> q;
    for (size_t i = 0; i < prims.size(); ++i) {
        const Prim& p = prims[i];
        if (p.type != Prim::Type::Fill) continue;
        q.clear();
        for (const Vec2& v : p.pts) q.push_back({ (v.x - view.lo.x) * ppm, (view.hi.y - v.y) * ppm });
        cv.fill(q, (uint32_t)i);
    }
    std::vector<char> top(prims.size(), 0);
    for (size_t k = 0; k < cv.col.size(); ++k) if (cv.cov[k]) top[cv.col[k]] = 1;
    char face = 1;   // strokes before any fill: kept
    for (size_t i = 0; i < prims.size(); ++i) {
        const Prim& p = prims[i];
        if (p.type == Prim::Type::Fill) seen[i] = face = top[i];
        else if (p.type == Prim::Type::Stroke) seen[i] = face;
    }
    return seen;
}

Image planPreview(const Plan& plan, int level, int maxPx, Bounds* outView, const DrawOptions& base) {
    DrawOptions o = base;
    o.color = false; o.ghost = false; o.labels = false;
    o.scale = plan.scale;
    o.expandRef = nullptr;
    const std::vector<Prim> prims = buildDrawing(plan, level, o);
    Bounds view;
    for (const Prim& p : prims) for (const Vec2& v : p.pts) view.add(v);
    if (!view.valid()) { view.add({ -1, -1 }); view.add({ 1, 1 }); }
    const Vec2 m = view.size() * 0.02 + Vec2{ 0.05, 0.05 };   // un margen: que el trazo del borde no se corte
    view.lo -= m; view.hi += m;
    if (outView) *outView = view;
    return rasterize(prims, view, maxPx, plan.scale);
}

Image halve(const Image& src) {
    Image o;
    if (src.empty()) return o;
    o.w = std::max(1, src.w / 2); o.h = std::max(1, src.h / 2);
    o.rgba.assign((size_t)o.w * o.h * 4, 0);
    for (int y = 0; y < o.h; ++y)
        for (int x = 0; x < o.w; ++x) {
            unsigned r = 0, g = 0, b = 0, a = 0;
            for (int sy = 0; sy < 2; ++sy)
                for (int sx = 0; sx < 2; ++sx) {
                    const int X = std::min(src.w - 1, 2 * x + sx), Y = std::min(src.h - 1, 2 * y + sy);
                    const uint8_t* c = &src.rgba[((size_t)Y * src.w + X) * 4];
                    r += c[0] * c[3]; g += c[1] * c[3]; b += c[2] * c[3]; a += c[3];
                }
            uint8_t* d = &o.rgba[((size_t)y * o.w + x) * 4];
            if (a) { d[0] = (uint8_t)(r / a); d[1] = (uint8_t)(g / a); d[2] = (uint8_t)(b / a); }
            d[3] = (uint8_t)(a / 4);
        }
    return o;
}

std::string encodePng(const Image& img, const Bounds* extent) {
    std::string out("\x89PNG\r\n\x1a\n", 8);
    std::string ihdr;
    put32(ihdr, (uint32_t)img.w); put32(ihdr, (uint32_t)img.h);
    ihdr += (char)8; ihdr += (char)6; ihdr += (char)0; ihdr += (char)0; ihdr += (char)0;   // 8 bits, RGBA
    chunk(out, "IHDR", ihdr);
    if (extent) {
        char b[160];
        std::snprintf(b, sizeof b, "%.6f %.6f %.6f %.6f", extent->lo.x, extent->lo.y, extent->hi.x, extent->hi.y);
        chunk(out, "tEXt", std::string("haruka-extent") + '\0' + b);
    }
    std::string raw;
    raw.reserve((size_t)img.h * (1 + (size_t)img.w * 4));
    for (int y = 0; y < img.h; ++y) {
        raw += '\0';   // filtro 0 por fila
        raw.append((const char*)&img.rgba[(size_t)y * img.w * 4], (size_t)img.w * 4);
    }
    uLongf zlen = compressBound((uLong)raw.size());
    std::string z(zlen, '\0');
    compress2((Bytef*)z.data(), &zlen, (const Bytef*)raw.data(), (uLong)raw.size(), 6);
    z.resize(zlen);
    chunk(out, "IDAT", z);
    chunk(out, "IEND", "");
    return out;
}

bool decodePng(const std::string& d, Image& out, Bounds* extent, std::string* error) {
    auto fail = [&](const char* m) { if (error) *error = m; return false; };
    if (d.size() < 8 || std::memcmp(d.data(), "\x89PNG\r\n\x1a\n", 8) != 0) return fail("not a PNG");
    size_t pos = 8;
    int w = 0, h = 0, colorType = -1, bitDepth = 0, interlace = 0;
    std::string idat;
    while (pos + 12 <= d.size()) {
        const uint32_t len = be32((const uint8_t*)d.data() + pos);
        if (pos + 12 + len > d.size()) return fail("truncated PNG");
        const std::string type = d.substr(pos + 4, 4);
        const uint8_t* data = (const uint8_t*)d.data() + pos + 8;
        if (type == "IHDR" && len >= 13) {
            w = (int)be32(data); h = (int)be32(data + 4); bitDepth = data[8]; colorType = data[9]; interlace = data[12];
        } else if (type == "IDAT") {
            idat.append((const char*)data, len);
        } else if (type == "tEXt" && extent) {
            const std::string t((const char*)data, len);
            const size_t z = t.find('\0');
            if (z != std::string::npos && t.substr(0, z) == "haruka-extent") {
                Bounds b;
                if (std::sscanf(t.c_str() + z + 1, "%lf %lf %lf %lf", &b.lo.x, &b.lo.y, &b.hi.x, &b.hi.y) == 4) *extent = b;
            }
        } else if (type == "IEND") break;
        pos += 12 + len;
    }
    if (w <= 0 || h <= 0 || bitDepth != 8 || interlace != 0 || (colorType != 6 && colorType != 2)) return fail("unsupported PNG (8-bit RGB/RGBA only)");
    const int bpp = colorType == 6 ? 4 : 3;
    const size_t stride = (size_t)w * bpp;
    std::string raw((size_t)h * (stride + 1), '\0');
    uLongf rlen = (uLongf)raw.size();
    if (uncompress((Bytef*)raw.data(), &rlen, (const Bytef*)idat.data(), (uLong)idat.size()) != Z_OK || rlen != raw.size()) return fail("PNG: corrupt data");
    // Deshacer los filtros de cada fila (0 nada · 1 izquierda · 2 arriba · 3 media · 4 Paeth).
    std::vector<uint8_t> px((size_t)h * stride);
    for (int y = 0; y < h; ++y) {
        const uint8_t f = (uint8_t)raw[(size_t)y * (stride + 1)];
        const uint8_t* src = (const uint8_t*)raw.data() + (size_t)y * (stride + 1) + 1;
        uint8_t* row = &px[(size_t)y * stride];
        const uint8_t* up = y > 0 ? &px[(size_t)(y - 1) * stride] : nullptr;
        for (size_t x = 0; x < stride; ++x) {
            const int a = x >= (size_t)bpp ? row[x - bpp] : 0, b = up ? up[x] : 0, c = (up && x >= (size_t)bpp) ? up[x - bpp] : 0;
            int v = src[x];
            switch (f) {
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) / 2; break;
            case 4: { const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c); v += (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c); break; }
            default: break;
            }
            row[x] = (uint8_t)v;
        }
    }
    out.w = w; out.h = h;
    out.rgba.assign((size_t)w * h * 4, 255);
    for (size_t i = 0; i < (size_t)w * h; ++i)
        for (int k = 0; k < bpp; ++k) out.rgba[i * 4 + k] = px[i * bpp + k];
    return true;
}

bool writePng(const std::string& path, const Image& img, const Bounds* extent, std::string* error) {
    if (img.empty()) { if (error) *error = "empty image"; return false; }
    const std::string data = encodePng(img, extent);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) { if (error) *error = "cannot write " + path; return false; }
    f.write(data.data(), (std::streamsize)data.size());
    return (bool)f;
}

bool readPng(const std::string& path, Image& out, Bounds* extent, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (error) *error = "cannot open " + path; return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    return decodePng(ss.str(), out, extent, error);
}

uint32_t averageColor(const Image& img, uint32_t fallback) {
    double r = 0, g = 0, b = 0, w = 0;
    for (size_t i = 0; i + 3 < img.rgba.size(); i += 4) {
        const double a = img.rgba[i + 3];
        r += img.rgba[i] * a; g += img.rgba[i + 1] * a; b += img.rgba[i + 2] * a; w += a;
    }
    if (w <= 0.0) return fallback;
    auto c = [&](double v) { return (uint32_t)std::clamp((long)std::lround(v / w), 0L, 255L); };
    return (c(r) << 16) | (c(g) << 8) | c(b);
}

std::string previewPath(const std::string& planPath) {
    std::filesystem::path p(planPath);
    return (p.parent_path() / (p.stem().string() + ".preview.png")).string();
}

} // namespace plans
