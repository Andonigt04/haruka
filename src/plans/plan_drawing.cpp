#include "plans/plan_drawing.h"
#include "plans/plan_roads.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <unordered_map>

namespace plans {

namespace {
constexpr double kPi = 3.14159265358979323846;

uint32_t shade(uint32_t c, double k) {
    auto ch = [&](int s) { return (uint32_t)std::clamp((int)std::lround(((c >> s) & 0xFF) * k), 0, 255); };
    return (ch(16) << 16) | (ch(8) << 8) | ch(0);
}

// Trazos de un dibujo de arquitecto (mm de papel): lo cortado grueso, lo visto fino, las cotas y rayados finísimos.
constexpr double kCut = 0.5, kThin = 0.18, kLine = 0.25, kHatch = 0.1, kDim = 0.13, kTick = 0.35;
} // namespace

std::vector<Prim> buildDrawing(const Plan& plan, int level, const DrawOptions& opt) {
    std::vector<Prim> images, fills, hatches, strokes, texts;
    if (level < 0 || level >= (int)plan.levels.size()) return {};
    const Level& L = plan.levels[(size_t)level];
    const uint32_t ink = opt.ghost ? 0xBDBDBD : 0x000000;
    const double mm = mmToWorld(1.0, opt.scale);
    const double aScale = opt.annotScale > 0 ? opt.annotScale : opt.scale;   // texts: at this plan's scale (see DrawOptions)
    const double textFactor = opt.scale > 0 ? aScale / opt.scale : 1.0;
    // Line weights too: a 1:100 house drawn in a 1:20000 city keeps its walls' weight on the ground, not on the paper
    // (otherwise every house is an ink blot). Never thicker than drawn, never thinner than a hairline.
    auto weight = [&](double w) { return textFactor >= 1.0 ? w : std::max(w * textFactor, kMinRefStrokeMm); };
    // 0) Imágenes de fondo: lo primero, debajo de todo (el gris del nivel de debajo no las lleva).
    if (!opt.ghost)
        for (const Element& e : L.elements) {
            if (e.kind != Kind::Image || e.pts.size() < 2 || e.ref.empty()) continue;
            const Vec2 lo{ std::min(e.pts[0].x, e.pts[1].x), std::min(e.pts[0].y, e.pts[1].y) };
            const Vec2 hi{ std::max(e.pts[0].x, e.pts[1].x), std::max(e.pts[0].y, e.pts[1].y) };
            Prim p;
            p.type = Prim::Type::Image;
            p.pts = { { lo.x, hi.y }, hi, { hi.x, lo.y }, lo };
            p.text = resolveRefPath(opt.baseDir, e.ref);
            p.opacity = e.opacity;
            p.element = e.id;
            images.push_back(std::move(p));
        }

    auto stroke = [&](std::vector<Vec2> pts, double w, uint32_t col, uint32_t el, bool closed = false, bool dashed = false) {
        Prim p; p.type = Prim::Type::Stroke; p.pts = std::move(pts); p.widthMm = weight(w); p.color = col; p.element = el; p.closed = closed; p.dashed = dashed;
        strokes.push_back(std::move(p));
    };
    auto text = [&](const std::string& s, const Vec2& at, double size, double ang, bool center, uint32_t el) {
        if (s.empty() || opt.ghost) return;
        ang = readableAngle(ang);
        Prim p; p.type = Prim::Type::Text; p.text = s; p.at = at; p.sizeMm = size * textFactor; p.angleDeg = ang; p.center = center; p.color = ink; p.element = el; p.mask = !opt.color;
        texts.push_back(std::move(p));
    };
    // Relleno y rayado de unos polígonos con un material.
    auto fillWith = [&](const std::vector<Polygon>& polys, const Material* m, uint32_t el, bool solidBackground) {
        if (opt.ghost) return;
        if (opt.color && opt.textures && m && !m->texture.empty()) {
            const std::string src = resolveRefPath(opt.baseDir, m->texture);
            const std::string png = opt.textureFile ? opt.textureFile(src)
                                  : (std::filesystem::path(src).extension() == ".png" ? src : std::string());
            if (!png.empty()) {   // the texture takes the place of colour and hatch
                for (const Polygon& poly : polys) {
                    Prim p; p.type = Prim::Type::Fill; p.pts = poly; p.color = m->color; p.element = el;
                    p.texture = png; p.tileM = std::max(m->textureSize, 1e-3);
                    fills.push_back(std::move(p));
                }
                return;
            }
        }
        uint32_t bg = 0xFFFFFF;
        if (opt.color && m) bg = m->color;
        const bool solid = m && m->hatch == "solid";
        if (solid && !opt.color) bg = 0x000000;
        if (solidBackground || opt.color || solid)
            for (const Polygon& poly : polys) { Prim p; p.type = Prim::Type::Fill; p.pts = poly; p.color = bg; p.element = el; fills.push_back(std::move(p)); }
        if (!opt.hatch || !m || solid || m->hatch == "none") return;
        const uint32_t hcol = opt.color ? shade(m->color, 0.55) : 0x3C3C3C;
        const double sp = mmToWorld(std::max(m->hatchSpacing, 0.2), opt.scale);
        auto lines = [&](double ang) {
            for (const auto& s : hatchLines(polys, ang, sp)) {
                Prim p; p.type = Prim::Type::Stroke; p.pts = { s.first, s.second }; p.widthMm = weight(kHatch); p.color = hcol; p.element = el;
                hatches.push_back(std::move(p));
            }
        };
        if (m->hatch == "lines") lines(m->hatchAngle);
        else if (m->hatch == "cross") { lines(m->hatchAngle); lines(m->hatchAngle + 90.0); }
        else if (m->hatch == "grid") { lines(m->hatchAngle); lines(m->hatchAngle + 90.0); }
        else if (m->hatch == "dots") {
            // Un punto cada `sp` por cada línea de un rayado horizontal: puntos en retícula dentro del polígono.
            const double dot = 0.25 * mm;
            for (const auto& s : hatchLines(polys, 0.0, sp)) {
                const double u0 = std::ceil(s.first.x / sp) * sp;
                for (double u = u0; u <= s.second.x; u += sp) {
                    Prim p; p.type = Prim::Type::Stroke; p.pts = { { u - dot, s.first.y }, { u + dot, s.first.y } }; p.widthMm = weight(0.35); p.color = hcol; p.element = el;
                    hatches.push_back(std::move(p));
                }
            }
        }
    };

    // Los huecos de cada línea (de este nivel).
    std::map<uint32_t, std::vector<const Element*>> openingsOf;
    for (const Element& e : L.elements)
        if (e.kind == Kind::Opening) openingsOf[e.host].push_back(&e);

    // 1) Contornos: debajo de todo.
    for (const Element& e : L.elements) {
        if (e.kind != Kind::Outline || e.pts.size() < 3) continue;
        fillWith({ e.pts }, plan.material(e.material), e.id, false);
        stroke(e.pts, kThin, ink, e.id, true);
        if (opt.labels && !e.name.empty()) {
            const Vec2 c = polygonCentroid(e.pts);
            text(e.name, c + Vec2{ 0.0, 0.6 * mmToWorld(2.5, aScale) }, 2.5, 0.0, true, e.id);
            text(formatArea(std::abs(polygonArea(e.pts))), c - Vec2{ 0.0, 1.2 * mmToWorld(2.0, aScale) }, 2.0, 0.0, true, e.id);
        }
    }
    // 2a) THE ROADS (plan_roads.h), all of the level's together, as they are laid: their kerb bands, then their fields (a
    // road's field runs on over an earlier road's kerb where it enters it), then their junction corners (field up to the arc,
    // the kerb along it), then their sides — cut where another road or a corner takes over — and the corners' arcs.
    {
        std::vector<RoadLayout> roads = layoutRoadAxes(plan, L);
        if (!roads.empty()) {
            const std::vector<RoadJunctionCorner> js = roadJunctions(roads);
            auto strip = [](const RoadLayout& r, double o0, double o1) {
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
            };
            auto elementOf = [&](const RoadLayout& r) -> const Element& { return L.elements[r.element]; };
            auto fieldMat = [&](const RoadLayout& r) { const Element& e = elementOf(r); return plan.material(e.material.empty() ? std::string("paving") : e.material); };
            for (const RoadLayout& r : roads)
                if (r.kerb > 0.0) {
                    const double h = 0.5 * r.width;
                    const Material* em = plan.material(r.mats[2].id);
                    fillWith(strip(r, -h, -h + r.kerb), em, r.id, true);
                    fillWith(strip(r, h - r.kerb, h), em, r.id, true);
                }
            for (const RoadLayout& r : roads) fillWith(strip(r, -r.fieldHalf(), r.fieldHalf()), fieldMat(r), r.id, true);
            for (const RoadJunctionCorner& j : js) {
                const RoadLayout& B = roads[j.minor];
                fillWith({ junctionField(j) }, fieldMat(B), B.id, true);
                if (j.kerb > 0.0) {
                    const RoadLayout& K = B.kerb > 0.0 ? B : roads[j.major];
                    fillWith({ junctionKerb(j) }, plan.material(K.mats[2].id), B.id, true);
                }
            }
            // The sides: a point drops where another road's band or a junction corner covers it (segments by cells).
            constexpr double kCell = 32.0;
            double maxHalf = 0.0;
            for (const RoadLayout& r : roads) maxHalf = std::max(maxHalf, 0.5 * r.width);
            auto cellKey = [](int64_t x, int64_t y) { return ((uint64_t)(uint32_t)x << 32) | (uint32_t)y; };
            std::unordered_map<uint64_t, std::vector<std::pair<uint32_t, uint32_t>>> segs;
            for (size_t k = 0; k < roads.size(); ++k)
                for (size_t i = 0; i + 1 < roads[k].axis.size(); ++i) {
                    const Vec2 a = roads[k].axis[i], b = roads[k].axis[i + 1];
                    for (int64_t x = (int64_t)std::floor(std::min(a.x, b.x) / kCell); x <= (int64_t)std::floor(std::max(a.x, b.x) / kCell); ++x)
                        for (int64_t y = (int64_t)std::floor(std::min(a.y, b.y) / kCell); y <= (int64_t)std::floor(std::max(a.y, b.y) / kCell); ++y)
                            segs[cellKey(x, y)].push_back({ (uint32_t)k, (uint32_t)i });
                }
            auto covered = [&](size_t self, const Vec2& v) {
                for (int64_t x = (int64_t)std::floor((v.x - maxHalf) / kCell); x <= (int64_t)std::floor((v.x + maxHalf) / kCell); ++x)
                    for (int64_t y = (int64_t)std::floor((v.y - maxHalf) / kCell); y <= (int64_t)std::floor((v.y + maxHalf) / kCell); ++y) {
                        const auto it = segs.find(cellKey(x, y));
                        if (it == segs.end()) continue;
                        for (const auto& [k, i] : it->second) {
                            if (k == self) continue;
                            const RoadLayout& A = roads[k];
                            if (distToSegment(v, A.axis[i], A.axis[i + 1]) < 0.5 * A.width - 1e-3) return true;
                        }
                    }
                for (const RoadJunctionCorner& j : js)
                    if ((j.major == self || j.minor == self) && pointInPolygon(v, { j.Q, j.T1, j.C, j.T2 })) return true;
                return false;
            };
            for (size_t ri = 0; ri < roads.size(); ++ri) {
                const RoadLayout& r = roads[ri];
                for (const double sd : { 1.0, -1.0 }) {
                    std::vector<Vec2> run;
                    auto flush = [&]() { if (run.size() >= 2) stroke(run, kThin, ink, r.id); run.clear(); };
                    for (size_t k = 0; k < r.axis.size(); ++k) {
                        const Vec2 v = r.axis[k] + r.normal[k] * (sd * 0.5 * r.width);
                        if (covered(ri, v)) flush(); else run.push_back(v);
                    }
                    flush();
                }
            }
            for (const RoadJunctionCorner& j : js) {
                const double rr = j.radius - j.kerb;   // the paving's edge: the kerb's outer side
                if (rr <= 0.0) continue;
                std::vector<Vec2> arc;
                const std::vector<Vec2> f = junctionField(j, 2.0);
                for (size_t k = 1; k < f.size(); ++k) arc.push_back(j.C + (f[k] - j.C) * (rr / j.radius));
                stroke(arc, kThin, ink, roads[j.minor].id);
            }
        }
    }
    // 2) Líneas: con grosor, banda cortada por sus huecos; sin grosor, trazo.
    for (const Element& e : L.elements) {
        if (e.kind != Kind::Line || (e.pts.size() < 2 && !(isMolding(e) && e.host))) continue;   // a molding on a wall has no points of its own
        const bool closed = e.closed && e.pts.size() >= 3;
        if (isRoad(e)) continue;   // drawn above, all the level's roads together (their junctions)
        if (e.thickness > 0.0) {
            const auto it = openingsOf.find(e.id);
            const Band band = lineBand(e, it == openingsOf.end() ? std::vector<const Element*>{} : it->second);
            fillWith(band.pieces, plan.material(e.material), e.id, true);
            for (const auto& ed : band.edges) stroke(ed, opt.ghost ? kThin : kCut, ink, e.id);
        } else if (isMolding(e)) {
            // A molding: its outer edge (the profile's farthest x), dashed — it projects from the face. Cut like the 3D.
            const MoldingPath mp = moldingPath(plan, level, e);
            if (!mp.valid) continue;
            if (!mp.host) stroke(e.pts, kThin, ink, e.id, closed);
            const std::string abs = resolveRefPath(opt.baseDir, e.ref);
            const Plan* prof = opt.resolver && !abs.empty() ? opt.resolver(abs) : nullptr;
            double xHi = -1e300, yLo = 1e300, yHi = -1e300;
            if (prof && !prof->levels.empty())
                for (const Element& o : prof->levels[(size_t)std::clamp(e.refLevel, 0, (int)prof->levels.size() - 1)].elements)
                    if (o.kind == Kind::Outline)
                        for (const Vec2& q : o.pts) { xHi = std::max(xHi, q.x * refScale(e)); yLo = std::min(yLo, q.y * refScale(e)); yHi = std::max(yHi, q.y * refScale(e)); }
            if (xHi <= 1e-9) continue;
            std::vector<std::pair<double, double>> cuts;
            if (mp.host) {
                const double H = mp.host->height > 0.0 ? mp.host->height : L.height;
                for (const Element* o : mp.openings) {
                    const double sill = mp.host->base + std::clamp(o->base, 0.0, H);
                    const double top = mp.host->base + (o->height > 0.0 ? std::min(H, o->base + o->height) : H);
                    if (e.base + yHi > sill + 1e-9 && e.base + yLo < top - 1e-9) cuts.push_back({ o->along - 0.5 * o->width, o->along + 0.5 * o->width });
                }
            }
            for (const PathRun& r : cutPath(mp.pts, mp.closed, cuts)) {
                std::vector<Vec2> edge, face;
                for (size_t j = 0; j < r.pos.size(); ++j) {
                    edge.push_back(r.pos[j] + r.off[j] * (mp.side * (mp.face + xHi)));
                    face.push_back(r.pos[j] + r.off[j] * (mp.side * mp.face));
                }
                stroke(edge, kThin, ink, e.id, r.closed, true);
                if (!r.closed) { stroke({ face.front(), edge.front() }, kThin, ink, e.id); stroke({ face.back(), edge.back() }, kThin, ink, e.id); }
            }
        } else {
            const Material* m = plan.material(e.material);
            stroke(e.pts, kLine, opt.color && m && !opt.ghost ? m->color : ink, e.id, closed);
        }
    }
    // 3) Huecos: su símbolo.
    for (const Element& e : L.elements) {
        if (e.kind != Kind::Opening) continue;
        const Element* host = plan.find(e.host);
        if (!host) continue;
        for (const auto& pl : openingSymbol(e, *host)) stroke(pl, kThin, ink, e.id);
    }
    // 4) Puntos: un círculo de su tamaño con una marca hacia donde mira.
    for (const Element& e : L.elements) {
        if (e.kind != Kind::Point || e.pts.empty()) continue;
        const Vec2 c = e.pts[0];
        const double r = 0.5 * std::max(e.width, 0.05);
        std::vector<Vec2> circ;
        for (int k = 0; k < 32; ++k) { const double a = 2.0 * kPi * k / 32.0; circ.push_back(c + Vec2{ std::cos(a), std::sin(a) } * r); }
        if (opt.color && !opt.ghost) if (const Material* m = plan.material(e.material)) { Prim p; p.type = Prim::Type::Fill; p.pts = circ; p.color = m->color; p.element = e.id; fills.push_back(p); }
        stroke(circ, kThin, ink, e.id, true);
        const double a = e.rotation * kPi / 180.0;
        stroke({ c, c + Vec2{ std::cos(a), std::sin(a) } * r }, kThin, ink, e.id);
        if (opt.labels) text(e.name, c + Vec2{ r + mmToWorld(1.0, aScale), r }, 2.0, 0.0, false, e.id);
    }
    // 5) Cotas.
    for (const Element& e : L.elements) {
        if (e.kind != Kind::Dimension || e.pts.size() < 2) continue;
        const DimensionGeom g = dimensionGeom(e, mmToWorld(2.0, aScale));
        for (const auto& l : g.lines) stroke({ l.first, l.second }, kDim, ink, e.id);
        for (const auto& t : g.ticks) stroke({ t.first, t.second }, kTick, ink, e.id);
        text(e.text.empty() ? formatLength(g.value) : e.text, g.textAt, 2.0, g.angleDeg, true, e.id);
    }
    // 5b) Referencias: el nivel del otro plano, girado y movido a su sitio (en sus capas: sus rellenos bajo los trazos de aquí).
    for (const Element& e : L.elements) {
        if (e.kind != Kind::Ref || e.pts.empty()) continue;
        if (opt.expandRef && !opt.expandRef(e)) continue;
        const std::string abs = resolveRefPath(opt.baseDir, e.ref);
        const Plan* child = opt.resolver && !abs.empty() ? opt.resolver(abs) : nullptr;
        const bool cycle = std::find(opt.stack.begin(), opt.stack.end(), abs) != opt.stack.end();
        if (!child || cycle || (int)opt.stack.size() >= opt.maxDepth || child->levels.empty()) {
            // Sin el plano: su caja a trazos y su nombre.
            const auto c = refCorners(e);
            if (c.size() == 4) stroke(c, kThin, ink, e.id, true, true);
            text((e.name.empty() ? e.ref : e.name) + (cycle ? " (cycle)" : child ? "" : " (?)"), e.pts[0], 2.0, e.rotation, false, e.id);
            continue;
        }
        DrawOptions co = opt;
        co.baseDir = std::filesystem::path(abs).parent_path().string();
        co.stack.push_back(abs);
        co.expandRef = nullptr;   // dentro de una referencia, todo
        // The child is drawn in ITS metres, `s` of ours each: its paper scale there is ours / s; its texts keep their
        // own ground size in its metres (so they grow with it), and its hatch spacing stays the same on paper.
        const double s = refScale(e);
        co.scale = opt.scale / s;
        co.annotScale = child->scale > 0 ? child->scale : aScale / s;
        const int lv = std::clamp(e.refLevel, 0, (int)child->levels.size() - 1);
        for (Prim p : buildDrawing(*child, lv, co)) {
            for (Vec2& q : p.pts) q = refToParent(e, q);
            p.tileM *= s;
            if (p.type == Prim::Type::Text) { p.at = refToParent(e, p.at); p.angleDeg = readableAngle(p.angleDeg + e.rotation); }
            p.element = e.id;
            (p.type == Prim::Type::Image ? images : p.type == Prim::Type::Fill ? fills : p.type == Prim::Type::Text ? texts : p.widthMm <= kHatch + 1e-9 ? hatches : strokes).push_back(std::move(p));
        }
        if (opt.labels && !e.name.empty()) text(e.name, e.pts[0], 2.5, e.rotation, false, e.id);
    }
    // 6) Textos.
    for (const Element& e : L.elements)
        if (e.kind == Kind::Text && !e.pts.empty()) text(e.text, e.pts[0], e.textSize, e.rotation, false, e.id);

    std::vector<Prim> out;
    out.reserve(images.size() + fills.size() + hatches.size() + strokes.size() + texts.size());
    for (auto* v : { &images, &fills, &hatches, &strokes, &texts }) for (Prim& p : *v) out.push_back(std::move(p));
    return out;
}

} // namespace plans
