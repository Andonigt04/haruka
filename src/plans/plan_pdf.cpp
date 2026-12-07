#include "plans/plan_pdf.h"
#include "plans/plan_elevation.h"
#include "plans/plan_mesh.h"
#include "plans/plan_raster.h"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <map>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace plans {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kPt = 72.0 / 25.4;    // puntos PDF por mm
constexpr double kMargin = 10.0;       // mm: del borde del papel al marco
constexpr double kTitleH = 34.0;       // mm: la banda del cajetín (abajo)

// Anchos de Helvetica y Helvetica-Bold (AFM, /1000) de 32 a 126.
const short kHelv[95] = { 278,278,355,556,556,889,667,191,333,333,389,584,278,333,278,278,556,556,556,556,556,556,556,556,556,556,
    278,278,584,584,584,556,1015,667,667,722,722,667,611,778,722,278,500,667,556,833,722,778,667,778,722,667,611,722,667,944,667,667,
    611,278,278,278,469,556,333,556,556,500,556,556,278,556,556,222,222,500,222,833,556,556,556,556,333,500,278,556,500,722,500,500,
    500,334,260,334,584 };
const short kHelvB[95] = { 278,333,474,556,556,889,722,238,333,333,389,584,278,333,278,278,556,556,556,556,556,556,556,556,556,556,
    333,333,584,584,584,611,975,722,722,722,722,667,611,778,722,278,556,722,611,833,722,778,667,778,722,667,611,722,667,944,667,667,
    611,333,278,333,584,556,333,556,611,556,611,556,333,611,611,278,278,556,278,889,611,611,611,611,389,556,333,611,556,778,556,556,
    500,389,280,389,584 };

std::string num(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.3f", v);
    std::string s(b);
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    if (s == "-0" || s.empty()) s = "0";
    return s;
}
std::string rgb(uint32_t c) {
    return num(((c >> 16) & 0xFF) / 255.0) + " " + num(((c >> 8) & 0xFF) / 255.0) + " " + num((c & 0xFF) / 255.0);
}
std::string pdfString(const std::string& winAnsi) {
    std::string s = "(";
    for (unsigned char c : winAnsi) {
        if (c == '(' || c == ')' || c == '\\') { s += '\\'; s += (char)c; }
        else if (c < 32) s += ' ';
        else s += (char)c;
    }
    return s + ")";
}

// Una hoja: lo que se escribe en su flujo de contenido, en mm (se pasa a puntos con la matriz del principio).
struct Sheet {
    std::ostringstream o;
    Sheet() { o << num(kPt) << " 0 0 " << num(kPt) << " 0 0 cm\n1 J 1 j\n"; }   // todo lo de abajo en mm
    void stroke(const std::vector<Vec2>& p, bool closed, double wMm, uint32_t col, bool dashed = false) {
        if (p.size() < 2) return;
        o << num(wMm) << " w " << rgb(col) << " RG " << (dashed ? "[2 1.2] 0 d " : "[] 0 d ");
        o << num(p[0].x) << " " << num(p[0].y) << " m";
        for (size_t i = 1; i < p.size(); ++i) o << " " << num(p[i].x) << " " << num(p[i].y) << " l";
        o << (closed ? " s\n" : " S\n");
    }
    void fill(const std::vector<Vec2>& p, uint32_t col) {
        if (p.size() < 3) return;
        o << rgb(col) << " rg " << num(p[0].x) << " " << num(p[0].y) << " m";
        for (size_t i = 1; i < p.size(); ++i) o << " " << num(p[i].x) << " " << num(p[i].y) << " l";
        o << " h f\n";
    }
    void patternFill(const std::vector<Vec2>& p, int pattern) {
        if (p.size() < 3) return;
        o << "q /Pattern cs /P" << pattern << " scn " << num(p[0].x) << " " << num(p[0].y) << " m";
        for (size_t i = 1; i < p.size(); ++i) o << " " << num(p[i].x) << " " << num(p[i].y) << " l";
        o << " h f Q\n";
    }
    void rect(double x, double y, double w, double h, double wMm, uint32_t col, bool filled = false) {
        if (filled) o << rgb(col) << " rg " << num(x) << " " << num(y) << " " << num(w) << " " << num(h) << " re f\n";
        else o << num(wMm) << " w " << rgb(col) << " RG [] 0 d " << num(x) << " " << num(y) << " " << num(w) << " " << num(h) << " re S\n";
    }
    /// Texto: `sizeMm` de alto de letra (≈ el cuerpo), `align` 0 izquierda · 1 centro · 2 derecha.
    void text(const std::string& utf8, double x, double y, double sizeMm, double angDeg, int align, uint32_t col, bool bold = false, bool mask = false) {
        const std::string w = toWinAnsi(utf8);
        if (w.empty()) return;
        const double body = sizeMm / 0.72;   // el alto de las mayúsculas de Helvetica es ~0,72 del cuerpo
        const double width = helveticaWidth(w, bold) * body;
        const double a = angDeg * kPi / 180.0, c = std::cos(a), s = std::sin(a);
        const double dx = align == 1 ? -0.5 * width : align == 2 ? -width : 0.0;
        const double tx = x + c * dx, ty = y + s * dx;
        if (mask) {   // un rectángulo blanco algo mayor que el texto, girado con él
            const double m = 0.25 * sizeMm;
            const Vec2 u{ c, s }, v{ -s, c }, o{ tx, ty };
            fill({ o + u * -m + v * (-0.3 * sizeMm), o + u * (width + m) + v * (-0.3 * sizeMm), o + u * (width + m) + v * (sizeMm + m), o + u * -m + v * (sizeMm + m) }, 0xFFFFFF);
        }
        o << "BT /" << (bold ? "F2 " : "F1 ") << num(body) << " Tf " << rgb(col) << " rg " << num(c) << " " << num(s) << " " << num(-s) << " "
          << num(c) << " " << num(tx) << " " << num(ty) << " Tm " << pdfString(w) << " Tj ET\n";
    }
};
} // namespace

Vec2 paperSize(const std::string& paper, bool landscape) {
    Vec2 s;
    if (paper == "A4") s = { 210, 297 };
    else if (paper == "A3") s = { 297, 420 };
    else if (paper == "A2") s = { 420, 594 };
    else if (paper == "A1") s = { 594, 841 };
    else if (paper == "A0") s = { 841, 1189 };
    else return {};
    return landscape ? Vec2{ s.y, s.x } : s;
}

const std::vector<int>& standardScales() {
    static const std::vector<int> v{ 1, 2, 5, 10, 20, 25, 50, 75, 100, 125, 150, 200, 250, 500, 1000, 2000, 2500, 5000, 10000,
                                     20000, 25000, 50000, 100000, 200000, 250000, 500000, 1000000, 2500000, 5000000,
                                     10000000, 25000000, 50000000, 100000000 };   // hasta un planeta entero en un A3
    return v;
}

namespace {
std::vector<int> levelsToPrint(const Plan& plan, const PdfOptions& opt) {
    std::vector<int> v;
    if (!opt.levels.empty()) { for (int l : opt.levels) if (l >= 0 && l < (int)plan.levels.size()) v.push_back(l); }
    else for (int l = 0; l < (int)plan.levels.size(); ++l) if (plan.levels[(size_t)l].visible) v.push_back(l);
    if (v.empty() && !plan.levels.empty()) v.push_back(0);
    return v;
}
// El área de dibujo de la hoja (mm): dentro del marco, sobre la banda del cajetín.
void drawArea(const Vec2& paper, bool titleBlock, Vec2& lo, Vec2& hi) {
    lo = { kMargin + 4.0, kMargin + 4.0 + (titleBlock ? kTitleH : 0.0) };
    hi = { paper.x - kMargin - 4.0, paper.y - kMargin - 4.0 };
}
bool isLook(const PdfOptions& opt) { return opt.look == "front" || opt.look == "side"; }
// The elevation to print: the one given, else made from the plan's 3D (as the editor makes it).
std::shared_ptr<const std::vector<Prim>> lookPrims(const Plan& plan, const PdfOptions& opt) {
    if (opt.lookPrims) return opt.lookPrims;
    MeshOptions mo;
    mo.resolver = opt.resolver;
    if (!opt.planPath.empty()) {
        const std::filesystem::path abs = std::filesystem::absolute(opt.planPath).lexically_normal();
        mo.baseDir = abs.parent_path().string();
        mo.planKey = abs.string();
        mo.stack = { abs.string() };
    }
    return std::make_shared<const std::vector<Prim>>(elevationDrawing(planMesh(plan, mo), opt.look, 15.0, true));
}
Bounds primsBounds(const std::vector<Prim>& prims) {
    Bounds b;
    for (const Prim& p : prims) for (const Vec2& v : p.pts) b.add(v);
    return b;
}
Bounds printBounds(const Plan& plan, const std::vector<int>& lv) {
    Bounds b;
    for (int l : lv) b.add(levelBounds(plan, l));
    if (!b.valid()) { b.add({ -5, -5 }); b.add({ 5, 5 }); }
    return b;
}
Bounds printBounds(const Plan& plan, const PdfOptions& opt, const std::vector<Prim>* look) {
    if (!isLook(opt)) return printBounds(plan, levelsToPrint(plan, opt));
    Bounds b = opt.lookExtent.valid() ? opt.lookExtent : look ? primsBounds(*look) : primsBounds(*lookPrims(plan, opt));
    if (!b.valid()) { b.add({ -5, -5 }); b.add({ 5, 5 }); }
    return b;
}
uint32_t shadeRgb(uint32_t rgb, double k) {
    auto ch = [&](int s) { return (uint32_t)std::clamp((int)std::lround(((rgb >> s) & 0xFF) * k), 0, 255) << s; };
    return ch(16) | ch(8) | ch(0);
}
} // namespace

int pdfScale(const Plan& plan, const PdfOptions& opt) {
    if (opt.scale > 0) return opt.scale;
    const Vec2 paper = paperSize(opt.paper, opt.landscape);
    Vec2 lo, hi;
    drawArea(paper, opt.titleBlock, lo, hi);
    const Bounds b = printBounds(plan, opt, nullptr);
    const Vec2 need = b.size() * 1.05;   // un 5 % de aire
    for (int s : standardScales())
        if (need.x * 1000.0 / s <= hi.x - lo.x && need.y * 1000.0 / s <= hi.y - lo.y) return s;
    return standardScales().back();
}

std::string buildPdf(const Plan& plan, const PdfOptions& opt, int* usedScale) {
    const Vec2 paper = paperSize(opt.paper.empty() ? "A3" : opt.paper, opt.landscape);
    const bool look = isLook(opt);
    const std::shared_ptr<const std::vector<Prim>> elevation = look ? lookPrims(plan, opt) : nullptr;
    PdfOptions sopt = opt;
    if (look && !sopt.lookExtent.valid()) sopt.lookExtent = primsBounds(*elevation);
    const int scale = pdfScale(plan, sopt);
    if (usedScale) *usedScale = scale;
    // A look is one sheet (level −1 below); a plan, one per level.
    const std::vector<int> lv = look ? std::vector<int>{ -1 } : levelsToPrint(plan, opt);
    Vec2 lo, hi;
    drawArea(paper, opt.titleBlock, lo, hi);
    // Todas las hojas con el MISMO encuadre: las plantas se superponen al pasar de hoja (como en un juego de planos).
    const Bounds b = printBounds(plan, sopt, elevation.get());
    const Vec2 wc = b.center(), pc = (lo + hi) * 0.5;
    const double k = 1000.0 / scale;   // mm de papel por metro
    auto P = [&](const Vec2& w) { return pc + (w - wc) * k; };

    std::string date = opt.date;
    if (date.empty()) {
        const std::time_t t = std::time(nullptr);
        char buf[16];
        std::strftime(buf, sizeof buf, "%d-%m-%Y", std::localtime(&t));
        date = buf;
    }

    // Imágenes de fondo: cada fichero una vez (un XObject), con lo más grande que se imprime para no meter más
    // resolución de la que el papel da (300 ppp); y un estado gráfico por cada opacidad.
    struct PdfImage { Image img; double maxMm = 0.0; };
    std::vector<PdfImage> images;
    std::map<std::string, int> imageIndex;      // ruta → índice (−1: no se pudo leer)
    std::vector<double> opacities;
    auto imageOf = [&](const std::string& path) {
        auto it = imageIndex.find(path);
        if (it != imageIndex.end()) return it->second;
        PdfImage pi;
        const int k = readPng(path, pi.img) && !pi.img.empty() ? (int)images.size() : -1;
        if (k >= 0) images.push_back(std::move(pi));
        return imageIndex[path] = k;
    };
    // Textured fills: one tiling pattern per (image, tile size). A tile under 2 mm on paper is filled with the image's
    // mean colour instead (thousands of tiles per page make viewers crawl, and the texture can't be seen anyway).
    struct PdfPattern { int image = 0; double tileMm = 0.0; Vec2 origin; };
    std::vector<PdfPattern> patterns;
    std::map<std::pair<int, long long>, int> patternIndex;
    auto patternOf = [&](int image, double tileMm, const Vec2& origin) {
        const auto key = std::make_pair(image, (long long)std::llround(tileMm * 1e6));
        if (auto it = patternIndex.find(key); it != patternIndex.end()) return it->second;
        const Vec2 phase{ origin.x - std::floor(origin.x / tileMm) * tileMm, origin.y - std::floor(origin.y / tileMm) * tileMm };
        patterns.push_back({ image, tileMm, phase });
        images[(size_t)image].maxMm = std::max(images[(size_t)image].maxMm, tileMm);
        return patternIndex[key] = (int)patterns.size() - 1;
    };
    auto opacityOf = [&](double a) {
        for (size_t i = 0; i < opacities.size(); ++i) if (std::abs(opacities[i] - a) < 1e-3) return (int)i;
        opacities.push_back(a);
        return (int)opacities.size() - 1;
    };

    std::vector<std::string> contents;
    for (size_t pi = 0; pi < lv.size(); ++pi) {
        const int level = lv[pi];
        Sheet sh;
        // El dibujo, recortado al área.
        sh.o << "q " << num(lo.x) << " " << num(lo.y) << " " << num(hi.x - lo.x) << " " << num(hi.y - lo.y) << " re W n\n";
        DrawOptions dopt;
        dopt.color = opt.color; dopt.hatch = opt.hatch; dopt.scale = scale;
        dopt.textures = opt.textures; dopt.textureFile = opt.textureFile;
        dopt.resolver = opt.resolver;
        if (!opt.planPath.empty()) {
            dopt.baseDir = std::filesystem::path(opt.planPath).parent_path().string();
            dopt.stack = { std::filesystem::path(opt.planPath).lexically_normal().string() };
        }
        std::vector<Prim> own;
        if (!look) {
            if (opt.ghostBelow && level > 0) {
                DrawOptions g = dopt; g.ghost = true; g.labels = false;
                own = buildDrawing(plan, level - 1, g);
            }
            for (Prim& p : buildDrawing(plan, level, dopt)) own.push_back(std::move(p));
        }
        const std::vector<Prim>& prims = look ? *elevation : own;
        // An elevation is painted farthest first: most of a big one is covered. Only what shows on the paper at
        // 0.1 mm (finer than print) is written.
        std::vector<char> seen;
        if (look) {
            Bounds area;
            area.add(wc + (lo - pc) * (1.0 / k)); area.add(wc + (hi - pc) * (1.0 / k));
            seen = seenPrims(prims, area, k / 0.1);
        }
        std::vector<Vec2> q;
        for (size_t pi2 = 0; pi2 < prims.size(); ++pi2) {
            if (!seen.empty() && !seen[pi2]) continue;
            const Prim& p = prims[pi2];
            q.clear();
            for (const Vec2& w : p.pts) q.push_back(P(w));
            switch (p.type) {
            case Prim::Type::Fill: {
                if (look && !opt.color) { sh.fill(q, 0xFFFFFF); break; }   // a sober elevation: white faces, ink edges
                const int im = p.texture.empty() || (look && !opt.textures) ? -1 : imageOf(p.texture);
                if (im < 0) { sh.fill(q, p.color); break; }
                const double tileMm = p.tileM * k;
                if (tileMm < 2.0) { sh.fill(q, shadeRgb(averageColor(images[(size_t)im].img, p.color), p.shade)); break; }
                sh.patternFill(q, patternOf(im, tileMm, P({ 0.0, 0.0 })));
                // The face's light: black over the texture (opacities in steps of 2 %: few graphics states).
                const double dark = std::round((1.0 - std::clamp(p.shade, 0.0, 1.0)) * 50.0) / 50.0;
                if (dark > 0.0) {
                    sh.o << "q /GS" << opacityOf(dark) << " gs ";
                    sh.fill(q, 0x000000);
                    sh.o << "Q\n";
                }
                break;
            }
            case Prim::Type::Stroke: sh.stroke(q, p.closed, p.widthMm, p.color, p.dashed); break;
            case Prim::Type::Text: { if (p.sizeMm < kMinPrintTextMm) break; const Vec2 a = P(p.at); sh.text(p.text, a.x, a.y, p.sizeMm, p.angleDeg, p.center ? 1 : 0, p.color, false, p.mask); break; }
            case Prim::Type::Image: {
                const int k = q.size() == 4 ? imageOf(p.text) : -1;
                if (k < 0) break;
                // El cuadrado unidad de la imagen (0,0 abajo-izq) a sus esquinas: x por abajo, y por la izquierda.
                const Vec2 ex = q[2] - q[3], ey = q[0] - q[3];
                images[(size_t)k].maxMm = std::max(images[(size_t)k].maxMm, std::max(length(ex), length(ey)));
                sh.o << "q ";
                if (p.opacity < 0.999) sh.o << "/GS" << opacityOf(std::clamp(p.opacity, 0.0, 1.0)) << " gs ";
                sh.o << num(ex.x) << " " << num(ex.y) << " " << num(ey.x) << " " << num(ey.y) << " " << num(q[3].x) << " " << num(q[3].y) << " cm /Im" << k << " Do Q\n";
                break;
            }
            }
        }
        sh.o << "Q\n";

        // El marco.
        sh.rect(kMargin, kMargin, paper.x - 2 * kMargin, paper.y - 2 * kMargin, 0.5, 0x000000);
        // El norte (arriba a la derecha del área): el plano tiene +y al norte. An elevation has no north.
        if (!look) {
            const Vec2 c{ hi.x - 8.0, hi.y - 10.0 };
            sh.fill({ c + Vec2{ 0, 6 }, c + Vec2{ -2.5, -3 }, c + Vec2{ 0, -1.5 } }, 0x000000);
            sh.stroke({ c + Vec2{ 0, 6 }, c + Vec2{ 2.5, -3 }, c + Vec2{ 0, -1.5 } }, false, 0.25, 0x000000);
            sh.text("N", c.x, c.y + 7.5, 3.0, 0.0, 1, 0x000000, true);
        }
        if (opt.titleBlock) {
            // Escala gráfica (abajo a la izquierda): unos 50 mm redondeados a 1-2-5 × 10^n metros, en 5 tramos.
            {
                const double want = 50.0 * scale / 1000.0;
                const double p10 = std::pow(10.0, std::floor(std::log10(want)));
                double nice = p10;
                for (double m : { 1.0, 2.0, 5.0, 10.0 }) if (m * p10 <= want) nice = m * p10;
                const double len = nice * k, x0 = kMargin + 6.0, y0 = kMargin + 8.0;
                for (int s = 0; s < 5; ++s) {
                    const double xs = x0 + len * s / 5.0;
                    if (s % 2 == 0) sh.rect(xs, y0, len / 5.0, 1.6, 0.0, 0x000000, true);
                }
                sh.rect(x0, y0, len, 1.6, 0.2, 0x000000);
                sh.text("0", x0, y0 + 3.0, 2.0, 0.0, 1, 0x000000);
                sh.text(nice >= 1000.0 ? std::to_string((long long)std::llround(nice / 1000.0)) + " km" : formatLength(nice).append(" m"),
                        x0 + len, y0 + 3.0, 2.0, 0.0, 1, 0x000000);
                sh.text("Scale 1:" + std::to_string(scale), x0, y0 - 5.0, 2.5, 0.0, 0, 0x000000);
            }
            // El cajetín (abajo a la derecha).
            const double w = 130.0, h = kTitleH - 4.0;
            const double x = paper.x - kMargin - w - 2.0, y = kMargin + 2.0;
            sh.rect(x, y, w, h, 0.35, 0x000000);
            sh.stroke({ { x, y + h - 11 }, { x + w, y + h - 11 } }, false, 0.2, 0x000000);
            sh.stroke({ { x, y + 9 }, { x + w, y + 9 } }, false, 0.2, 0x000000);
            sh.stroke({ { x + 80, y }, { x + 80, y + h - 11 } }, false, 0.2, 0x000000);
            // Tres filas: el título · el nivel (con su cota) y la escala · el autor y la fecha, y la hoja.
            sh.text(plan.name, x + 3, y + h - 7.5, 4.0, 0.0, 0, 0x000000, true);
            const std::string what = look ? (opt.look == "front" ? "Front elevation" : "Side elevation") : plan.levels[(size_t)level].name;
            const std::string detail = look ? (opt.look == "front" ? "from the south" : "from the east")
                                            : "elevation " + formatLength(plan.levels[(size_t)level].elevation) + " m";
            sh.text(what, x + 3, y + 13.0, 3.0, 0.0, 0, 0x000000, true);
            sh.text(detail, x + 3 + helveticaWidth(toWinAnsi(what), true) * 3.0 / 0.72 + 3.0, y + 13.0, 2.2, 0.0, 0, 0x000000);
            sh.text("Scale 1:" + std::to_string(scale), x + 83, y + 13.0, 3.0, 0.0, 0, 0x000000, true);
            sh.text((plan.author.empty() ? std::string("—") : plan.author) + "   ·   " + date, x + 3, y + 3.2, 2.2, 0.0, 0, 0x000000);
            sh.text("Sheet " + std::to_string(pi + 1) + "/" + std::to_string(lv.size()), x + 83, y + 3.2, 2.2, 0.0, 0, 0x000000);
        }
        contents.push_back(sh.o.str());
    }

    // El fichero: catálogo, páginas, dos fuentes, y por hoja su página y su contenido.
    std::string out = "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n";
    std::vector<size_t> offs;
    auto obj = [&](const std::string& body) {
        offs.push_back(out.size());
        out += std::to_string(offs.size()) + " 0 obj\n" + body + "\nendobj\n";
    };
    const size_t n = contents.size();
    // Los objetos de las imágenes van tras las páginas: su número se sabe ya (página i = 6+2i, contenido = 7+2i).
    struct ImgObj { std::string rgb, alpha; int w = 0, h = 0; int obj = 0, smask = 0; };
    std::vector<ImgObj> imgObjs;
    int next = 6 + 2 * (int)n;
    for (PdfImage& im : images) {
        Image img = std::move(im.img);
        const double wantPx = im.maxMm / 25.4 * 300.0;
        while (std::max(img.w, img.h) > 2.0 * wantPx && std::max(img.w, img.h) > 64) img = halve(img);
        ImgObj o; o.w = img.w; o.h = img.h;
        std::string rgb((size_t)img.w * img.h * 3, '\0'), alpha((size_t)img.w * img.h, '\0');
        bool opaque = true;
        for (size_t i = 0; i < (size_t)img.w * img.h; ++i) {
            rgb[i * 3] = (char)img.rgba[i * 4]; rgb[i * 3 + 1] = (char)img.rgba[i * 4 + 1]; rgb[i * 3 + 2] = (char)img.rgba[i * 4 + 2];
            alpha[i] = (char)img.rgba[i * 4 + 3];
            if (img.rgba[i * 4 + 3] != 255) opaque = false;
        }
        auto deflate = [](const std::string& raw) {
            uLongf zlen = compressBound((uLong)raw.size());
            std::string z(zlen, '\0');
            compress2((Bytef*)z.data(), &zlen, (const Bytef*)raw.data(), (uLong)raw.size(), 6);
            z.resize(zlen);
            return z;
        };
        o.rgb = deflate(rgb);
        if (!opaque) o.alpha = deflate(alpha);
        o.obj = next++;
        if (!opaque) o.smask = next++;
        imgObjs.push_back(std::move(o));
    }
    const int firstPattern = next;
    next += (int)patterns.size();
    const int firstGs = next;
    std::string resources = "/Font << /F1 3 0 R /F2 4 0 R >>";
    if (!imgObjs.empty()) {
        resources += " /XObject <<";
        for (size_t k = 0; k < imgObjs.size(); ++k) resources += " /Im" + std::to_string(k) + " " + std::to_string(imgObjs[k].obj) + " 0 R";
        resources += " >>";
    }
    if (!patterns.empty()) {
        resources += " /Pattern <<";
        for (size_t k = 0; k < patterns.size(); ++k) resources += " /P" + std::to_string(k) + " " + std::to_string(firstPattern + (int)k) + " 0 R";
        resources += " >>";
    }
    if (!opacities.empty()) {
        resources += " /ExtGState <<";
        for (size_t k = 0; k < opacities.size(); ++k) resources += " /GS" + std::to_string(k) + " " + std::to_string(firstGs + (int)k) + " 0 R";
        resources += " >>";
    }
    std::string kids;
    for (size_t i = 0; i < n; ++i) kids += std::to_string(6 + 2 * i) + " 0 R ";
    obj("<< /Type /Catalog /Pages 2 0 R >>");
    obj("<< /Type /Pages /Kids [ " + kids + "] /Count " + std::to_string(n) + " >>");
    obj("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
    obj("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold /Encoding /WinAnsiEncoding >>");
    obj("<< /Title " + pdfString(toWinAnsi(plan.name)) + " /Author " + pdfString(toWinAnsi(plan.author)) + " /Producer (Haruka Editor - plans) >>");
    for (size_t i = 0; i < n; ++i) {
        obj("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " + num(paper.x * kPt) + " " + num(paper.y * kPt) + "] /Resources << " + resources + " >> /Contents " +
            std::to_string(7 + 2 * i) + " 0 R >>");
        obj("<< /Length " + std::to_string(contents[i].size()) + " >>\nstream\n" + contents[i] + "endstream");
    }
    for (const ImgObj& o : imgObjs) {
        const std::string dims = " /Width " + std::to_string(o.w) + " /Height " + std::to_string(o.h) + " /BitsPerComponent 8 /Filter /FlateDecode /Length ";
        obj("<< /Type /XObject /Subtype /Image /ColorSpace /DeviceRGB" + dims + std::to_string(o.rgb.size()) +
            (o.smask ? " /SMask " + std::to_string(o.smask) + " 0 R" : std::string()) + " >>\nstream\n" + o.rgb + "\nendstream");
        if (o.smask) obj("<< /Type /XObject /Subtype /Image /ColorSpace /DeviceGray" + dims + std::to_string(o.alpha.size()) + " >>\nstream\n" + o.alpha + "\nendstream");
    }
    for (const PdfPattern& pt : patterns) {
        // The image fills the unit square; the matrix (to the page's default space, in points) makes it one tile of
        // `tileMm`, anchored at the world origin so neighbouring fills line up.
        const std::string body = "/Im" + std::to_string(pt.image) + " Do";
        const double s = pt.tileMm * kPt;
        obj("<< /Type /Pattern /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 1 1] /XStep 1 /YStep 1 /Matrix [" + num(s) + " 0 0 " + num(s) + " " +
            num(pt.origin.x * kPt) + " " + num(pt.origin.y * kPt) + "] /Resources << /XObject << /Im" + std::to_string(pt.image) + " " +
            std::to_string(imgObjs[(size_t)pt.image].obj) + " 0 R >> >> /Length " + std::to_string(body.size()) + " >>\nstream\n" + body + "\nendstream");
    }
    for (double a : opacities) obj("<< /Type /ExtGState /ca " + num(a) + " /CA " + num(a) + " >>");
    const size_t xref = out.size();
    out += "xref\n0 " + std::to_string(offs.size() + 1) + "\n0000000000 65535 f \n";
    for (size_t o : offs) { char b[24]; std::snprintf(b, sizeof b, "%010zu 00000 n \n", o); out += b; }
    out += "trailer\n<< /Size " + std::to_string(offs.size() + 1) + " /Root 1 0 R /Info 5 0 R >>\nstartxref\n" + std::to_string(xref) + "\n%%EOF\n";
    return out;
}

bool exportPdf(const Plan& plan, const PdfOptions& opt, const std::string& path, std::string* error, int* usedScale) {
    if (paperSize(opt.paper, opt.landscape).x <= 0.0) { if (error) *error = "unknown paper: " + opt.paper; return false; }
    const std::string pdf = buildPdf(plan, opt, usedScale);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) { if (error) *error = "cannot write " + path; return false; }
    f.write(pdf.data(), (std::streamsize)pdf.size());
    if (!f) { if (error) *error = "error writing " + path; return false; }
    return true;
}

std::string toWinAnsi(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        uint32_t cp = 0; int len = 1;
        if (c < 0x80) cp = c;
        else if ((c >> 5) == 0x6 && i + 1 < s.size()) { cp = ((c & 0x1F) << 6) | (s[i + 1] & 0x3F); len = 2; }
        else if ((c >> 4) == 0xE && i + 2 < s.size()) { cp = ((c & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F); len = 3; }
        else if ((c >> 3) == 0x1E && i + 3 < s.size()) { cp = 0xFFFF; len = 4; }
        else { cp = '?'; }
        i += (size_t)len;
        if (cp < 0x80 || (cp >= 0xA0 && cp <= 0xFF)) out += (char)cp;
        else if (cp == 0x2014) out += (char)0x97;   // —
        else if (cp == 0x2013) out += (char)0x96;   // –
        else if (cp == 0x20AC) out += (char)0x80;   // €
        else if (cp == 0x2026) out += (char)0x85;   // …
        else if (cp == 0x201C) out += (char)0x93;
        else if (cp == 0x201D) out += (char)0x94;
        else if (cp == 0x2018) out += (char)0x91;
        else if (cp == 0x2019) out += (char)0x92;
        else if (cp == 0x2022) out += (char)0x95;   // •
        else out += '?';
    }
    return out;
}

double helveticaWidth(const std::string& w, bool bold) {
    const short* t = bold ? kHelvB : kHelv;
    double s = 0.0;
    for (unsigned char c : w) s += (c >= 32 && c <= 126) ? t[c - 32] : 556;   // las acentuadas, como una letra media
    return s / 1000.0;
}

} // namespace plans
