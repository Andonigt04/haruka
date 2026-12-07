// Tests de los PLANOS (sin ventana): el modelo y su fichero, la geometría (bandas, huecos, rayado, cotas, selección,
// ajustes) y el PDF (estructura válida, a escala, una hoja por nivel). `haruka_plan_tests [carpeta]`: con una carpeta
// deja allí el plano y el PDF de ejemplo para mirarlos.
#include "plans/plan_drawing.h"
#include "plans/plan_elevation.h"
#include "plans/plan_geometry.h"
#include "plans/plan_library.h"
#include "plans/plan_gltf.h"
#include "plans/plan_game.h"
#include "plans/plan_mesh.h"

#include <fstream>
#include <nlohmann/json.hpp>
#include "plans/plan_model.h"
#include "plans/plan_pdf.h"
#include "plans/plan_raster.h"

#include <chrono>
#include <filesystem>
#include <map>

#include <cmath>
#include <cstdio>
#include <string>

using namespace plans;

static int g_fail = 0, g_ok = 0;
#define CHECK(cond, what)                                                                         \
    do {                                                                                          \
        if (cond) { ++g_ok; }                                                                     \
        else { ++g_fail; std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, what); }          \
    } while (0)
static bool near(double a, double b, double eps = 1e-6) { return std::abs(a - b) <= eps; }

// Una casita: 4 muros de ladrillo de 0,3 m como una línea cerrada de 8 × 6 m, una puerta, una ventana, una habitación,
// un tabique, una cota, un texto, un punto; y una planta alta.
static Plan sampleHouse() {
    Plan p = defaultPlan();
    p.name = "Blacksmith's house";
    p.author = "Andoni";
    p.scale = 50;
    Level& g = p.levels[0];
    Element walls; walls.id = p.newId(); walls.kind = Kind::Line; walls.name = "Walls"; walls.closed = true; walls.thickness = 0.3;
    walls.material = "brick"; walls.pts = { { 0, 0 }, { 8, 0 }, { 8, 6 }, { 0, 6 } };
    g.elements.push_back(walls);
    Element door; door.id = p.newId(); door.kind = Kind::Opening; door.host = walls.id; door.along = 4.0; door.width = 1.0; door.style = "door";
    door.height = 2.1;
    g.elements.push_back(door);
    Element win; win.id = p.newId(); win.kind = Kind::Opening; win.host = walls.id; win.along = 8.0 + 3.0; win.width = 1.2; win.style = "window";
    win.base = 0.9; win.height = 1.2;
    g.elements.push_back(win);
    Element part; part.id = p.newId(); part.kind = Kind::Line; part.thickness = 0.12; part.material = "plaster"; part.pts = { { 5, 0 }, { 5, 6 } };
    g.elements.push_back(part);
    Element room; room.id = p.newId(); room.kind = Kind::Outline; room.name = "Workshop"; room.material = "earth";
    room.pts = { { 0, 0 }, { 5, 0 }, { 5, 6 }, { 0, 6 } };
    g.elements.insert(g.elements.begin(), room);
    Element dim; dim.id = p.newId(); dim.kind = Kind::Dimension; dim.pts = { { 0, 0 }, { 8, 0 } }; dim.offset = -1.2;
    g.elements.push_back(dim);
    Element txt; txt.id = p.newId(); txt.kind = Kind::Text; txt.text = "Forge — year 3:RE"; txt.pts = { { 1, 4.5 } }; txt.textSize = 3.0;
    g.elements.push_back(txt);
    Element anvil; anvil.id = p.newId(); anvil.kind = Kind::Point; anvil.name = "Anvil"; anvil.pts = { { 2.5, 2 } }; anvil.width = 0.8;
    anvil.ref = "prefabs/anvil"; anvil.data["lore"] = "forged with Ferralma";
    g.elements.push_back(anvil);
    Level up; up.name = "Floor 1"; up.elevation = 3.0;
    Element w2 = walls; w2.id = p.newId(); w2.material = "wood"; w2.thickness = 0.2;
    up.elements.push_back(w2);
    p.levels.push_back(up);
    return p;
}

static void testModel() {
    std::printf("model and file\n");
    const Plan p = sampleHouse();
    const std::string js = toJson(p);
    Plan q;
    std::string err;
    CHECK(fromJson(js, q, &err), "the JSON reads back");
    CHECK(toJson(q) == js, "round trip: same text");
    CHECK(q.levels.size() == 2 && q.levels[0].elements.size() == 8, "levels and elements");
    const Element* a = q.find(8);
    CHECK(a && a->kind == Kind::Point && a->data.count("lore") && a->ref == "prefabs/anvil", "free data and reference");
    CHECK(q.nextId == p.nextId, "the next id is saved");
    CHECK(!fromJson("{\"levels\":[]}", q, &err), "without \"format\" it is not a plan");
    // Ids repetidos o que faltan: se renumeran, y nextId queda por encima.
    Plan r;
    CHECK(fromJson("{\"format\":\"haruka-plan\",\"levels\":[{\"elements\":[{\"id\":3,\"kind\":\"line\"},{\"id\":3,\"kind\":\"text\"},{\"kind\":\"point\"},{\"kind\":\"nothing\"}]}]}", r, &err),
          "hand-written file");
    CHECK(r.levels[0].elements.size() == 3, "the unknown kind is ignored");
    CHECK(r.levels[0].elements[0].id == 3 && r.levels[0].elements[1].id != 3 && r.levels[0].elements[2].id != 0, "unique ids");
    CHECK(r.nextId > r.levels[0].elements[1].id && r.nextId > r.levels[0].elements[2].id, "nextId above");
}

static void testGeometry() {
    std::printf("geometry\n");
    Plan p = sampleHouse();
    const Element& walls = *p.find(1);
    const Element& door = *p.find(2);
    const Element& win = *p.find(3);
    CHECK(near(polylineLength(walls.pts, true), 28.0), "perimeter");
    // La banda: 4 tramos, la puerta parte el 1.º y la ventana el 2.º → 6 piezas; área = perímetro × grosor − huecos.
    const Band b = lineBand(walls, { &door, &win });
    CHECK(b.pieces.size() == 6, "band pieces");
    double area = 0.0;
    for (const auto& pc : b.pieces) area += std::abs(polygonArea(pc));
    // Banda cerrada a inglete de una línea de eje 8 × 6 y grosor t: área = perímetro del eje × t. Los huecos quitan ancho × t.
    CHECK(near(area, 28.0 * 0.3 - (1.0 + 1.2) * 0.3, 1e-9), "band area (with the openings)");
    const OpeningFrame f = openingFrame(win, walls);
    CHECK(f.valid && near(f.center.x, 8.0) && near(f.center.y, 3.0), "the window falls on the 2nd segment, at 3 m");
    CHECK(near(f.jambA.y, 2.4) && near(f.jambB.y, 3.6), "its jambs");
    const auto sym = openingSymbol(door, walls);
    CHECK(sym.size() == 2 && near(length(sym[0][1] - sym[0][0]), 1.0), "the door leaf measures its width");
    // Rayado a 45° de un cuadrado de 1 m cada 0,1 m: líneas de v = k·0,1 dentro de [0, 1,414].
    const auto h = hatchLines({ { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } } }, 45.0, 0.1);
    CHECK(h.size() == 15, "number of hatch lines (v = −0.7 … 0.7)");
    double hl = 0.0;
    for (const auto& s : h) hl += length(s.second - s.first);
    CHECK(near(hl * 0.1, 1.0, 0.02), "hatch: length × spacing ≈ area");
    // Un agujero (par-impar) no se raya.
    const auto hh = hatchLines({ { { 0, 0 }, { 4, 0 }, { 4, 4 }, { 0, 4 } }, { { 1, 1 }, { 3, 1 }, { 3, 3 }, { 1, 3 } } }, 0.0, 0.5);
    bool insideHole = false;
    for (const auto& s : hh) { const Vec2 m = (s.first + s.second) * 0.5; if (m.x > 1.01 && m.x < 2.99 && m.y > 1.01 && m.y < 2.99) insideHole = true; }
    CHECK(!insideHole && !hh.empty(), "the hole stays unhatched");
    // Cota.
    const DimensionGeom dg = dimensionGeom(*p.find(6), 0.1);
    CHECK(near(dg.value, 8.0) && formatLength(dg.value) == "8,00", "dimension value");
    CHECK(near(dg.angleDeg, 0.0), "horizontal text");
    Element vd; vd.kind = Kind::Dimension; vd.pts = { { 0, 5 }, { 0, 0 } };
    CHECK(near(dimensionGeom(vd, 0.1).angleDeg, 90.0), "a downward dimension reads bottom-up");
    CHECK(formatArea(30.0) == "30,00 m²", "area");
    CHECK(formatArea(2.5e6) == "2,50 km²" && formatArea(2.0154e13) == "20.154.000 km²", "area of a territory, in km²");
    // Selección.
    CHECK(pickElement(p, 0, { 4.0, 0.05 }, 0.05) == 2, "on the door the door is picked, not the wall");
    CHECK(pickElement(p, 0, { 6.5, 0.1 }, 0.05) == 1, "on the wall, the wall");
    CHECK(pickElement(p, 0, { 2.5, 2.0 }, 0.05) == 8, "the anvil inside the room");
    CHECK(pickElement(p, 0, { 1.0, 1.0 }, 0.05) == 5, "inside the room, the room");
    CHECK(pickElement(p, 0, { 20, 20 }, 0.05) == 0, "outside, nothing");
    Bounds box; box.add({ 2.0, 1.5 }); box.add({ 3.0, 2.5 });
    const auto inBox = elementsInBox(p, 0, box);
    CHECK(inBox.size() == 1 && inBox[0] == 8, "box: only what fits whole");
    // Ajustes.
    SnapOptions so; so.gridStep = 0.5; so.radius = 0.3;
    CHECK(snapPoint(p, 0, { 8.1, 6.1 }, so).kind == SnapKind::Endpoint, "endpoint");
    CHECK(snapPoint(p, 0, { 4.1, 6.1 }, so).kind == SnapKind::Midpoint, "midpoint");
    const SnapResult g = snapPoint(p, 0, { 12.3, 12.6 }, so);
    CHECK(g.kind == SnapKind::Grid && near(g.p.x, 12.5) && near(g.p.y, 12.5), "grid");
    const Vec2 from{ 20, 20 };
    so.ortho = true; so.from = &from; so.angleStep = 45.0;
    const SnapResult o = snapPoint(p, 0, { 23.1, 20.4 }, so);
    CHECK(o.kind == SnapKind::Ortho && near(o.p.y, 20.0) && near(o.p.x, 23.0), "angle: horizontal and length on the grid");
    // Hueco puesto con el cursor: recortado para que quepa.
    Element line; line.kind = Kind::Line; line.thickness = 0.2; line.pts = { { 0, 0 }, { 3, 0 } };
    CHECK(near(openingAlongAt(line, { 0.1, 0.0 }, 1.0), 0.5), "the opening does not overrun the end");
    CHECK(openingAlongAt(line, { 1.0, 0.0 }, 4.0) < 0.0, "an opening wider than the line does not fit");
    // Transformaciones.
    Element t = walls;
    rotateElement(t, { 0, 0 }, 90.0);
    CHECK(near(t.pts[1].x, 0.0, 1e-9) && near(t.pts[1].y, 8.0, 1e-9), "rotate 90°");
    mirrorElement(t, { 0, 0 }, true);
    CHECK(near(t.pts[2].x, 6.0, 1e-9), "mirror");
}

static void testDrawing() {
    std::printf("drawing\n");
    const Plan p = sampleHouse();
    DrawOptions o; o.scale = 50;
    const auto prims = buildDrawing(p, 0, o);
    int fills = 0, strokes = 0, texts = 0;
    bool area = false;
    for (const Prim& pr : prims) {
        fills += pr.type == Prim::Type::Fill;
        strokes += pr.type == Prim::Type::Stroke;
        texts += pr.type == Prim::Type::Text;
        if (pr.type == Prim::Type::Text && pr.text == "30,00 m²") area = true;
    }
    CHECK(fills >= 6 && strokes > 20 && texts >= 4, "fills, strokes and texts");
    CHECK(area, "the room carries its area");
    // El orden: rellenos antes que trazos, textos al final.
    bool order = true; int stage = 0;
    for (const Prim& pr : prims) {
        const int s = pr.type == Prim::Type::Fill ? 0 : pr.type == Prim::Type::Stroke ? 1 : 2;
        if (s < stage && !(s == 1 && stage == 1)) order = false;
        stage = std::max(stage, s);
    }
    CHECK(order, "paint order");
    DrawOptions gh = o; gh.ghost = true;
    bool grey = true;
    for (const Prim& pr : buildDrawing(p, 0, gh)) if (pr.type != Prim::Type::Stroke || pr.color != 0xBDBDBD) grey = false;
    CHECK(grey, "the ghost level: grey strokes only");
}

static void testPdf(const char* outDir) {
    std::printf("pdf\n");
    Plan p = sampleHouse();
    PdfOptions o; o.paper = "A3"; o.landscape = true; o.date = "06-12-2026"; o.ghostBelow = true;
    int scale = 0;
    const std::string pdf = buildPdf(p, o, &scale);
    CHECK(pdf.rfind("%PDF-1.4", 0) == 0 && pdf.find("%%EOF") != std::string::npos, "header and trailer");
    CHECK(scale == 50, "scale that fits A3 (an 8 × 6 m house with its dimension: 1:50)");
    // La tabla xref apunta a cada objeto.
    const size_t sx = pdf.rfind("startxref");
    const size_t xref = (size_t)std::stoul(pdf.substr(sx + 10));
    CHECK(pdf.compare(xref, 4, "xref") == 0, "startxref → xref");
    bool offsets = true;
    size_t pos = pdf.find('\n', pdf.find('\n', xref) + 1) + 1;   // tras "xref" y "0 N"
    pos = pdf.find('\n', pos) + 1;                               // tras la entrada 0
    for (int i = 1; i <= 9; ++i) {
        const size_t off = (size_t)std::stoul(pdf.substr(pos, 10));
        const std::string head = std::to_string(i) + " 0 obj";
        if (pdf.compare(off, head.size(), head) != 0) offsets = false;
        pos += 20;
    }
    CHECK(offsets, "xref offsets land on their objects");
    CHECK(pdf.find("/Count 2") != std::string::npos, "one sheet per level");
    CHECK(pdf.find("Scale 1:50") != std::string::npos, "the scale in the title block");
    CHECK(pdf.find(toWinAnsi("Forge — year 3:RE")) != std::string::npos, "accents and dash in WinAnsi");
    CHECK(toWinAnsi("añó²") == std::string("a\xF1\xF3\xB2"), "WinAnsi: ñ, ó, ²");
    CHECK(near(helveticaWidth("Hi"), 0.722 + 0.222), "Helvetica widths");
    o.scale = 20;
    CHECK(pdfScale(p, o) == 20, "requested scale");
    o.scale = 0; o.paper = "A4"; o.landscape = false;
    CHECK(pdfScale(p, o) == 50, "on A4 portrait also 1:50 (9.03 m × 20 = 181 mm in 182)");
    if (outDir) {
        o.paper = "A3"; o.landscape = true; o.scale = 25;   // más grande: para mirar el detalle
        std::string err;
        const std::string base = std::string(outDir) + "/blacksmith_house";
        CHECK(saveFile(p, base + ".plan", &err), "save the plan");
        CHECK(exportPdf(p, o, base + ".pdf", &err), "write the PDF");
        o.color = true;
        CHECK(exportPdf(p, o, base + "_color.pdf", &err), "write the colour PDF");
        Plan back;
        CHECK(loadFile(base + ".plan", back, &err) && toJson(back) == toJson(p), "read the saved plan");
        std::printf("  samples in %s\n", outDir);
    }
}

// Una manzana: dos casas (la de `sampleHouse`) como REFERENCIAS, una girada 90°, en sus parcelas; y una calle.
static Plan sampleBlock(const std::string& houseRef) {
    Plan p = defaultPlan();
    p.name = "Blacksmith's block";
    p.scale = 200;
    p.grid = 1.0;
    Level& g = p.levels[0];
    g.name = "Street";
    Element street; street.id = p.newId(); street.kind = Kind::Line; street.thickness = 6.0; street.material = "paving"; street.pts = { { -5, -6 }, { 40, -6 } };
    g.elements.push_back(street);
    Element a; a.id = p.newId(); a.kind = Kind::Ref; a.name = "House A"; a.ref = houseRef; a.pts = { { 0, 0 } };
    g.elements.push_back(a);
    Element b; b.id = p.newId(); b.kind = Kind::Ref; b.name = "House B"; b.ref = houseRef; b.pts = { { 25, 0 } }; b.rotation = 90.0;
    g.elements.push_back(b);
    return p;
}

static void testRefsAndPreview(const char* outDir) {
    std::printf("references and preview\n");
    namespace fs = std::filesystem;
    const std::string dir = outDir ? outDir : fs::temp_directory_path().string();
    const Plan house = sampleHouse();
    const std::string housePath = (fs::path(dir) / "houses" / "blacksmith.plan").lexically_normal().string();
    fs::create_directories(fs::path(housePath).parent_path());
    std::string err;
    CHECK(saveFile(house, housePath, &err), "save the house");
    Plan block = sampleBlock("houses/blacksmith.plan");
    const std::string blockPath = (fs::path(dir) / "block.plan").string();

    // Resolver con caché (lo que hace el panel).
    std::map<std::string, Plan> cache;
    int loads = 0;
    auto resolver = [&](const std::string& abs) -> const Plan* {
        auto it = cache.find(abs);
        if (it != cache.end()) return &it->second;
        Plan q;
        if (!loadFile(abs, q)) return nullptr;
        ++loads;
        return &(cache[abs] = std::move(q));
    };
    CHECK(resolveRefPath(dir, "houses/blacksmith.plan") == housePath, "path relative to the plan's folder");
    CHECK(relativeRefPath(dir, housePath) == "houses/blacksmith.plan", "and back");

    // Lo que ocupa cada casa (sus coordenadas): el de su nivel 0.
    const Bounds hb = levelBounds(house, 0);
    for (Element& e : block.levels[0].elements) if (e.kind == Kind::Ref) { e.extentLo = hb.lo; e.extentHi = hb.hi; }
    const Element& b = block.levels[0].elements[2];
    const Vec2 corner = refToParent(b, { 8, 0 });   // la esquina (8, 0) de la casa, girada 90° y en (25, 0)
    CHECK(near(corner.x, 25.0, 1e-9) && near(corner.y, 8.0, 1e-9), "child point in the parent");
    CHECK(near(length(parentToRef(b, corner) - Vec2{ 8, 0 }), 0.0, 1e-9), "and back again");
    CHECK(pickElement(block, 0, { 24.0, 4.0 }, 0.05) == b.id, "inside the rotated house the reference is picked");
    CHECK(pickElement(block, 0, { 10.0, -6.0 }, 0.05) == 1, "on the street, the street");

    // Dibujo: sin resolver, cajas a trazos; con él, las casas dentro (rellenos de sus muros y su dibujo girado).
    DrawOptions o; o.scale = 200; o.baseDir = dir;
    size_t boxes = 0;
    for (const Prim& pr : buildDrawing(block, 0, o)) if (pr.dashed) ++boxes;
    CHECK(boxes == 2, "without opening them: two boxes");
    o.resolver = resolver;
    const auto prims = buildDrawing(block, 0, o);
    size_t ofB = 0; bool rotated = false;
    for (const Prim& pr : prims)
        if (pr.element == b.id) {
            ++ofB;
            for (const Vec2& q : pr.pts) if (near(q.x, 25.0 - 6.0, 0.2) && near(q.y, 8.0, 0.2)) rotated = true;   // la esquina (8, 6) → (19, 8)
        }
    CHECK(ofB > 20, "house B is drawn inside");
    CHECK(rotated, "rotated 90° in place");
    CHECK(loads == 1, "the house plan loads once for both");
    {   // Los textos de dentro de una referencia miden lo mismo EN EL SUELO: 3 mm a 1:50 = 15 cm → a 1:200, 0.75 mm.
        double forge = 0.0, nameB = 0.0;
        for (const Prim& pr : prims)
            if (pr.type == Prim::Type::Text && pr.element == b.id) {
                if (pr.text == "Forge — year 3:RE") forge = pr.sizeMm;
                if (pr.text == "House B") nameB = pr.sizeMm;
            }
        CHECK(near(forge, 3.0 * 50.0 / 200.0, 1e-9), "a text inside a reference keeps its size on the ground");
        CHECK(near(nameB, 2.5, 1e-9), "the reference's own name, at the parent's scale");
        CHECK(readableAngle(180.0) == 0.0 && readableAngle(270.0) == 90.0 && readableAngle(-90.0) == 90.0 && readableAngle(45.0) == 45.0,
              "texts read from below or from the right");
        Plan turned = block;
        for (Element& e : turned.levels[0].elements) if (e.kind == Kind::Ref) e.rotation = 180.0;
        bool upright = true;
        for (const Prim& pr : buildDrawing(turned, 0, o)) if (pr.type == Prim::Type::Text && std::abs(pr.angleDeg) > 90.0 + 1e-9) upright = false;
        CHECK(upright, "a reference turned 180°: its labels and its texts stay upright");
        DrawOptions city = o; city.scale = 10000;   // la manzana en una ciudad: los textos de la casa no inundan
        double biggestChild = 0.0;
        for (const Prim& pr : buildDrawing(block, 0, city))
            if (pr.type == Prim::Type::Text && pr.element == b.id && pr.text != "House B") biggestChild = std::max(biggestChild, pr.sizeMm);
        CHECK(biggestChild < kMinPrintTextMm, "at 1:10000 the house's texts are below print size");
        double houseWall = 0.0, streetLine = 0.0;   // line weights: the house's (1:50 in 1:200 → ×0.25), the street's as drawn
        for (const Prim& pr : prims) {
            if (pr.type != Prim::Type::Stroke) continue;
            if (pr.element == b.id) houseWall = std::max(houseWall, pr.widthMm);
            if (pr.element == 1) streetLine = std::max(streetLine, pr.widthMm);
        }
        CHECK(houseWall > 0.0 && near(houseWall, streetLine * 50.0 / 200.0, 1e-9), "line weights inside a reference: at its own scale");
        double cityLine = 1.0;
        for (const Prim& pr : buildDrawing(block, 0, city))
            if (pr.type == Prim::Type::Stroke && pr.element == b.id) cityLine = std::min(cityLine, pr.widthMm);
        CHECK(near(cityLine, kMinRefStrokeMm, 1e-12), "and never thinner than a hairline");
    }
    {   // Lo que costaba rehacer el dibujo en cada frame (el panel ahora lo guarda y solo lo rehace si cambia algo).
        const auto t0 = std::chrono::steady_clock::now();
        size_t n = 0;
        for (int i = 0; i < 200; ++i) n += buildDrawing(block, 0, o).size();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 200.0;
        std::printf("  block drawing (2 houses inside): %.3f ms, %zu primitives\n", ms, n / 200);
    }
    // Un ciclo (la casa se referencia a sí misma) no cuelga.
    Plan self = house;
    Element sr; sr.id = self.newId(); sr.kind = Kind::Ref; sr.ref = "blacksmith.plan"; sr.pts = { { 20, 0 } };
    self.levels[0].elements.push_back(sr);
    CHECK(saveFile(self, housePath + ".cycle.plan", &err), "save the cycle");
    Element cyc; cyc.id = 99; cyc.kind = Kind::Ref; cyc.ref = fs::path(housePath + ".cycle.plan").filename().string(); cyc.pts = { { 0, 0 } };
    Plan top = defaultPlan();
    top.levels[0].elements.push_back(cyc);
    sr.ref = cyc.ref;   // el de dentro apunta a sí mismo
    Plan selfRef = house; selfRef.levels[0].elements.push_back(sr);
    CHECK(saveFile(selfRef, housePath + ".cycle.plan", &err), "save the self-referencing one");
    DrawOptions oc; oc.scale = 100; oc.resolver = resolver; oc.baseDir = fs::path(housePath).parent_path().string();
    cache.clear();
    const auto cp = buildDrawing(top, 0, oc);
    bool cycleMark = false;
    for (const Prim& pr : cp) if (pr.type == Prim::Type::Text && pr.text.find("(cycle)") != std::string::npos) cycleMark = true;
    CHECK(cycleMark, "a plan containing itself: cut and marked");

    // Vista previa: el PNG ida y vuelta, con su rectángulo.
    Bounds view;
    const Image img = planPreview(house, 0, 256, &view);
    CHECK(img.w == 256 || img.h == 256, "long side = requested");
    const std::string png = encodePng(img, &view);
    Image back; Bounds ext;
    CHECK(decodePng(png, back, &ext, &err), "the PNG reads back");
    CHECK(back.w == img.w && back.h == img.h && back.rgba == img.rgba, "same pixels");
    CHECK(near(ext.lo.x, view.lo.x, 1e-5) && near(ext.hi.y, view.hi.y, 1e-5), "and its rectangle (tEXt)");
    // Un píxel del muro de abajo (y = 0, x = 6,5) es oscuro y opaco; uno de fuera, transparente.
    auto at = [&](const Vec2& w) {
        const int x = (int)((w.x - view.lo.x) / (view.hi.x - view.lo.x) * img.w), y = (int)((view.hi.y - w.y) / (view.hi.y - view.lo.y) * img.h);
        return &img.rgba[((size_t)std::clamp(y, 0, img.h - 1) * img.w + std::clamp(x, 0, img.w - 1)) * 4];
    };
    // La línea del borde es de ~1 px: el más oscuro de los de alrededor.
    int darkest = 255, alpha = 0;
    const double px = (view.hi.x - view.lo.x) / img.w;
    for (int dy = -2; dy <= 2; ++dy) {
        const uint8_t* c = at({ 6.5, -0.15 + dy * px });
        if (c[3] > 100 && c[0] < darkest) { darkest = c[0]; alpha = c[3]; }
    }
    CHECK(alpha > 100 && darkest < 120, "the wall edge: dark and opaque");
    CHECK(at({ view.lo.x + 0.01, view.hi.y - 0.01 })[3] == 0, "outside: transparent");
    if (outDir) {
        Bounds bv;
        const Image bi = planPreview(block, 0, 1024, &bv, o);
        CHECK(writePng(previewPath(housePath), img, &view, &err), "write the house's preview");
        CHECK(writePng(previewPath(blockPath), bi, &bv, &err), "write the block's");
        CHECK(saveFile(block, blockPath, &err), "save the block");
        PdfOptions po; po.paper = "A3"; po.resolver = resolver; po.planPath = blockPath; po.date = "06-12-2026";
        int sc = 0;
        CHECK(exportPdf(block, po, (fs::path(dir) / "block.pdf").string(), &err, &sc), "block PDF");
        std::printf("  block at 1:%d\n", sc);
    }
    std::error_code ec;
    if (!outDir) fs::remove_all(fs::path(housePath).parent_path(), ec);
}

static void testImage(const char* outDir) {
    std::printf("background image\n");
    namespace fs = std::filesystem;
    const std::string dir = outDir ? outDir : fs::temp_directory_path().string();
    // Una imagen de 64×32: mitad roja, mitad azul, con una franja transparente.
    Image img; img.w = 64; img.h = 32; img.rgba.assign(64 * 32 * 4, 255);
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 64; ++x) {
            uint8_t* c = &img.rgba[((size_t)y * 64 + x) * 4];
            c[0] = x < 32 ? 220 : 30; c[1] = 40; c[2] = x < 32 ? 30 : 220; c[3] = y < 4 ? 0 : 255;
        }
    const std::string png = (fs::path(dir) / "background_test.png").string();
    std::string err;
    CHECK(writePng(png, img, nullptr, &err), "write the image");
    Plan p = sampleHouse();
    Element e; e.id = p.newId(); e.kind = Kind::Image; e.ref = "background_test.png"; e.pts = { { -2, -2 }, { 14, 6 } }; e.opacity = 0.5;
    p.levels[0].elements.push_back(e);
    Plan q;
    CHECK(fromJson(toJson(p), q, &err), "with image, round trip");
    const Element* qe = q.find(e.id);
    CHECK(qe && qe->kind == Kind::Image && qe->ref == "background_test.png" && near(qe->opacity, 0.5, 1e-12) && qe->pts.size() == 2, "its fields");
    DrawOptions o; o.baseDir = dir;
    const auto prims = buildDrawing(p, 0, o);
    CHECK(!prims.empty() && prims[0].type == Prim::Type::Image, "the image first (under everything)");
    CHECK(prims[0].text == (fs::path(dir) / "background_test.png").lexically_normal().string(), "with its absolute path");
    CHECK(near(prims[0].pts[0].x, -2, 1e-12) && near(prims[0].pts[0].y, 6, 1e-12), "top-left corner");
    DrawOptions g = o; g.ghost = true;
    bool ghostImg = false;
    for (const Prim& pr : buildDrawing(p, 0, g)) if (pr.type == Prim::Type::Image) ghostImg = true;
    CHECK(!ghostImg, "the grey level below does not include it");
    CHECK(pickElement(p, 0, { 13.0, 5.0 }, 0.05) != e.id, "inside it is not picked (drawn over)");
    CHECK(pickElement(p, 0, { 14.0, 0.0 }, 0.05) == e.id, "on its border it is");
    Element r = *qe; rotateElement(r, { 0, 0 }, 90.0);
    CHECK(near(r.pts[1].x - r.pts[0].x, 16.0, 1e-9) && near(r.pts[1].y - r.pts[0].y, 8.0, 1e-9), "rotating moves it, does not turn it");
    PdfOptions po; po.paper = "A4"; po.planPath = (fs::path(dir) / "with_background.plan").string(); po.date = "06-12-2026";
    const std::string pdf = buildPdf(p, po);
    CHECK(pdf.find("/Subtype /Image") != std::string::npos && pdf.find("/SMask") != std::string::npos, "in the PDF, the image with its transparency");
    CHECK(pdf.find("/ExtGState") != std::string::npos && pdf.find("/ca 0.5") != std::string::npos, "and its opacity");
    CHECK(pdf.find("/Im0 Do") != std::string::npos, "and it is painted");
    if (outDir) {
        CHECK(exportPdf(p, po, (fs::path(dir) / "with_background.pdf").string(), &err), "PDF with background");
    } else fs::remove(png);
}

static void testTexture(const char* outDir) {
    std::printf("material textures\n");
    namespace fs = std::filesystem;
    const std::string dir = outDir ? outDir : fs::temp_directory_path().string();
    // A 16×16 chequer, mean colour (100, 150, 200).
    Image img; img.w = 16; img.h = 16; img.rgba.assign(16 * 16 * 4, 255);
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            uint8_t* c = &img.rgba[((size_t)y * 16 + x) * 4];
            const bool a = ((x / 4) + (y / 4)) % 2 == 0;
            c[0] = a ? 50 : 150; c[1] = a ? 100 : 200; c[2] = a ? 150 : 250;
        }
    CHECK(averageColor(img) == 0x6496C8, "the mean colour of a texture");
    std::string err;
    CHECK(writePng((fs::path(dir) / "texture_test.png").string(), img, nullptr, &err), "write the texture");

    Plan p = sampleHouse();
    Material* earth = nullptr;
    for (Material& m : p.materials) if (m.id == "earth") earth = &m;
    CHECK(earth != nullptr, "the earth material");
    if (!earth) return;
    earth->texture = "texture_test.png"; earth->textureSize = 0.5;
    Plan q;
    CHECK(fromJson(toJson(p), q, &err), "with a texture, round trip");
    const Material* qm = q.material("earth");
    CHECK(qm && qm->texture == "texture_test.png" && near(qm->textureSize, 0.5, 1e-12), "texture and tile size are kept");

    const uint32_t roomId = p.levels[0].elements[0].id;   // the Workshop outline (earth)
    auto count = [&](const DrawOptions& o, size_t& textured, size_t& hatchOfRoom) {
        textured = hatchOfRoom = 0;
        for (const Prim& pr : buildDrawing(p, 0, o)) {
            if (pr.type == Prim::Type::Fill && !pr.texture.empty()) ++textured;
            if (pr.element == roomId && pr.type == Prim::Type::Stroke) ++hatchOfRoom;
        }
        hatchOfRoom = hatchOfRoom > 0 ? hatchOfRoom - 1 : 0;   // minus its outline
    };
    DrawOptions o; o.baseDir = dir; o.scale = 50;
    size_t tex = 0, hatch = 0;
    count(o, tex, hatch);
    CHECK(tex == 0 && hatch > 0, "sober mode: no texture, its hatch");
    o.color = true;
    count(o, tex, hatch);
    CHECK(tex == 1 && hatch == 0, "colour mode: the texture takes the place of the hatch");
    for (const Prim& pr : buildDrawing(p, 0, o))
        if (!pr.texture.empty())
            CHECK(pr.texture == (fs::path(dir) / "texture_test.png").lexically_normal().string() && near(pr.tileM, 0.5, 1e-12), "absolute PNG and tile size");
    o.textures = false;
    count(o, tex, hatch);
    CHECK(tex == 0 && hatch > 0, "textures off: colour and hatch again");
    o.textures = true;
    earth->texture = "stone.graph";   // not a PNG: shown only if someone bakes it
    count(o, tex, hatch);
    CHECK(tex == 0, "a .graph without a baker is not shown");
    std::string asked;
    o.textureFile = [&](const std::string& src) { asked = src; return (fs::path(dir) / "texture_test.png").string(); };
    count(o, tex, hatch);
    CHECK(tex == 1 && asked == (fs::path(dir) / "stone.graph").lexically_normal().string(), "with a baker: it is asked for the source, uses its PNG");
    earth->texture = "texture_test.png";

    // PDF: tiled with a pattern when a tile is big enough on paper; its mean colour when not.
    PdfOptions po; po.paper = "A4"; po.color = true; po.scale = 50; po.planPath = (fs::path(dir) / "textured.plan").string(); po.date = "06-12-2026";
    std::string pdf = buildPdf(p, po);
    CHECK(pdf.find("/PatternType 1") != std::string::npos && pdf.find("/Pattern cs /P0 scn") != std::string::npos, "PDF: the texture as a tiling pattern");
    CHECK(pdf.find("/Matrix [28.346 0 0 28.346 ") != std::string::npos, "one tile = 0.5 m at 1:50 = 10 mm = 28.346 pt");
    po.textures = false;
    pdf = buildPdf(p, po);
    CHECK(pdf.find("/PatternType") == std::string::npos, "PDF with textures off: no pattern");
    po.textures = true; earth->textureSize = 0.05;   // 1 mm on paper: too small
    pdf = buildPdf(p, po);
    CHECK(pdf.find("/PatternType") == std::string::npos && pdf.find("0.392 0.588 0.784 rg") != std::string::npos, "tiny tiles: the mean colour");
    if (outDir) {
        earth->textureSize = 0.5;
        po.planPath.clear(); po.textureFile = [&](const std::string&) { return (fs::path(dir) / "texture_test.png").string(); };
        CHECK(exportPdf(p, po, (fs::path(dir) / "textured.pdf").string(), &err), "PDF with a texture");
    }
}


// La biblioteca de plantillas: escanear categorías, sacar una plantilla de una selección (ids, huecos, rutas, origen),
// contar sus instancias y que, colocada como referencia, se vea donde estaba lo que se sacó.
static void testLibrary(const char* outDir) {
    std::printf("template library\n");
    namespace fs = std::filesystem;
    const fs::path root = fs::path(outDir ? outDir : fs::temp_directory_path().string()) / "library_test";
    fs::remove_all(root);
    fs::create_directories(root / "pillars");
    fs::create_directories(root / "buildings" / "shops");
    fs::create_directories(root / ".hidden");
    fs::create_directories(root / "empty");
    std::string err;
    Plan pillar = defaultPlan(); pillar.name = "Square pillar";
    Element sq; sq.id = pillar.newId(); sq.kind = Kind::Outline; sq.material = "stone"; sq.height = 4.0;
    sq.pts = { { -0.2, -0.2 }, { 0.2, -0.2 }, { 0.2, 0.2 }, { -0.2, 0.2 } };
    pillar.levels[0].elements.push_back(sq);
    CHECK(saveFile(pillar, (root / "pillars" / "square.plan").string(), &err), "save a template");
    CHECK(saveFile(pillar, (root / "pillars" / "round.plan").string(), &err), "save another");
    CHECK(saveFile(pillar, (root / "buildings" / "shops" / "stall.plan").string(), &err), "save one deeper");
    CHECK(saveFile(pillar, (root / ".hidden" / "x.plan").string(), &err), "save a hidden one");
    CHECK(saveFile(pillar, (root / "loose.plan").string(), &err), "save one at the root");
    { FILE* f = std::fopen((root / "pillars" / "notes.txt").string().c_str(), "w"); if (f) std::fclose(f); }

    const auto ts = scanTemplates(root.string());
    CHECK(ts.size() == 4, "four templates (no hidden, no other files)");
    if (ts.size() == 4) {
        CHECK(ts[0].category.empty() && ts[0].name == "loose", "root first");
        CHECK(ts[1].category == "buildings/shops" && ts[1].name == "stall", "nested category with '/'");
        CHECK(ts[2].category == "pillars" && ts[2].name == "round" && ts[3].name == "square", "sorted by name inside");
        CHECK(fs::path(ts[3].path).is_absolute(), "absolute path");
    }
    const auto cats = scanCategories(root.string());
    CHECK(cats == std::vector<std::string>({ "buildings", "buildings/shops", "empty", "pillars" }), "categories, empty ones too, not hidden");
    CHECK(scanTemplates((root / "nope").string()).empty(), "missing root: nothing");

    CHECK(templateFileStem("Doric Pillar (tall)") == "doric_pillar_tall", "file stem");
    CHECK(templateFileStem("  ¿?  ") == "template", "never empty");
    CHECK(fs::path(uniqueTemplatePath((root / "pillars").string(), "Square")).filename() == "square_2.plan", "no overwrite");

    // De la casita: el muro (con su puerta y su ventana), el yunque y la referencia; el tabique se queda.
    Plan house = sampleHouse();
    const fs::path srcDir = root / "src";
    fs::create_directories(srcDir);
    Element ref; ref.id = house.newId(); ref.kind = Kind::Ref; ref.ref = "../pillars/square.plan"; ref.pts = { { 1, 1 } };
    house.levels[0].elements.push_back(ref);
    house.materials[0].texture = "tex/brick.png";
    house.levels[0].height = 3.5;
    const Element* walls = nullptr; const Element* anvil = nullptr;
    for (const Element& e : house.levels[0].elements) { if (e.name == "Walls") walls = &e; if (e.name == "Anvil") anvil = &e; }
    CHECK(walls && anvil, "sample has walls and anvil");
    if (!walls || !anvil) return;
    const Vec2 origin{ 4, 3 };
    const fs::path dstDir = root / "buildings" / "shops";
    const Plan t = extractTemplate(house, 0, { walls->id, anvil->id, ref.id }, origin, srcDir.string(), dstDir.string(), "Forge");
    CHECK(t.name == "Forge" && t.levels.size() == 1 && t.levels[0].elevation == 0.0 && t.levels[0].height == 3.5, "one level, its height, at 0");
    CHECK(t.levels[0].elements.size() == 5, "walls + 2 openings + anvil + ref");
    int openings = 0; bool hostOk = true, idsOk = true;
    uint32_t wallId = 0;
    for (const Element& e : t.levels[0].elements) {
        if (e.name == "Walls") { wallId = e.id; CHECK(near(e.pts[0].x, -4) && near(e.pts[0].y, -3), "moved by the origin"); }
        if (e.kind == Kind::Ref) CHECK(e.ref == "../../pillars/square.plan", "reference path rebased");
        if (e.id == 0 || e.id >= t.nextId) idsOk = false;
    }
    for (const Element& e : t.levels[0].elements) if (e.kind == Kind::Opening) { ++openings; hostOk = hostOk && e.host == wallId; }
    CHECK(openings == 2 && hostOk, "openings follow their (renumbered) line");
    CHECK(idsOk, "ids renumbered below nextId");
    CHECK(t.materials.size() == house.materials.size() && t.materials[0].texture == "../../src/tex/brick.png", "palette kept, texture rebased");
    // Un hueco elegido sin su línea no viaja.
    uint32_t doorId = 0;
    for (const Element& e : house.levels[0].elements) if (e.kind == Kind::Opening) { doorId = e.id; break; }
    CHECK(extractTemplate(house, 0, { doorId }, origin, srcDir.string(), dstDir.string(), "x").levels[0].elements.empty(), "lone opening dropped");

    // Colocada en el origen, la plantilla ocupa lo mismo que lo que se sacó.
    const std::string forgePath = uniqueTemplatePath(dstDir.string(), "Forge");
    CHECK(saveFile(t, forgePath, &err), "save the extracted template");
    Plan back;
    CHECK(loadFile(forgePath, back, &err) && toJson(back) == toJson(t), "template round trip");
    Element inst; inst.kind = Kind::Ref; inst.pts = { origin };
    const Bounds tb = levelBounds(t, 0);
    inst.extentLo = tb.lo; inst.extentHi = tb.hi;
    Bounds before;
    before.add(elementBounds(house, *walls)); before.add(elementBounds(house, *anvil));
    Bounds after;
    for (const Vec2& c : refCorners(inst)) after.add(c);
    CHECK(near(after.lo.x, tb.lo.x + 4) && near(after.hi.y, tb.hi.y + 3), "instance lands where the selection was");
    CHECK(before.valid() && after.lo.x <= before.lo.x + 1e-6 && after.hi.x >= before.hi.x - 1e-6, "covers the original");

    Plan city = defaultPlan();
    for (int i = 0; i < 3; ++i) { Element r; r.id = city.newId(); r.kind = Kind::Ref; r.ref = "buildings/shops/" + fs::path(forgePath).filename().string(); r.pts = { { i * 10.0, 0 } }; city.levels[0].elements.push_back(r); }
    Element other; other.id = city.newId(); other.kind = Kind::Ref; other.ref = "pillars/square.plan"; city.levels[0].elements.push_back(other);
    CHECK(countInstances(city, root.string(), forgePath) == 3, "three instances of the forge");
    CHECK(countInstances(city, root.string(), (root / "pillars" / "./square.plan").string()) == 1, "paths compared normalised");
    if (!outDir) fs::remove_all(root);
}

// El 3D: volúmenes exactos (las caras cierran el sólido y miran hacia fuera), huecos con alféizar y dintel, prismas
// cóncavos, suelos, materiales por cara, y la exportación (un .glb por objeto, una plantilla una vez, la escena).
static bool facesOutward(const Mesh& m) {
    // Cada triángulo: su normal geométrica (por el orden) igual a la normal guardada.
    for (const MeshPart& p : m.parts)
        for (size_t i = 0; i + 2 < p.idx.size(); i += 3) {
            const Vec3 &a = p.pos[p.idx[i]], &b = p.pos[p.idx[i + 1]], &c = p.pos[p.idx[i + 2]];
            const Vec3 u{ b.x - a.x, b.y - a.y, b.z - a.z }, v{ c.x - a.x, c.y - a.y, c.z - a.z };
            Vec3 n{ u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x };
            const double l = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            if (l < 1e-12) return false;
            const Vec3& s = p.nrm[p.idx[i]];
            if (std::abs(n.x / l - s.x) > 1e-6 || std::abs(n.y / l - s.y) > 1e-6 || std::abs(n.z / l - s.z) > 1e-6) return false;
        }
    return true;
}

static void testMesh3D(const char* outDir) {
    std::printf("3D mesh and export\n");
    namespace fs = std::filesystem;
    MeshOptions mo;
    mo.planKey = "p";
    {   // Un muro recto de 4 m, 0,2 de grosor, 3 de alto.
        Plan p = defaultPlan();
        p.levels[0].height = 3.0;
        Element w; w.id = p.newId(); w.kind = Kind::Line; w.thickness = 0.2; w.material = "brick"; w.material2 = "plaster";
        w.pts = { { 0, 0 }, { 4, 0 } };
        p.levels[0].elements.push_back(w);
        Mesh m = elementMesh(p, 0, w, mo);
        CHECK(near(m.volume(), 4 * 0.2 * 3, 1e-9), "straight wall volume");
        CHECK(facesOutward(m), "wall faces outward");
        CHECK(m.triangles() == 12, "a box: 12 triangles");
        CHECK(m.parts.size() == 2 && m.materials.count("brick@p") && m.materials.count("plaster@p"), "two faces, two materials");
        double plasterArea = 0;
        for (const MeshPart& part : m.parts) if (part.key == "plaster@p") { Mesh one; one.parts.push_back(part); plasterArea = one.area(); }
        CHECK(near(plasterArea, 4 * 3, 1e-9), "the other face is one side only");
        // Una puerta de 1 × 2,1 y una ventana de 1,2 × 1,2 con alféizar 0,9.
        Element d; d.id = p.newId(); d.kind = Kind::Opening; d.host = w.id; d.along = 1.0; d.width = 1.0; d.height = 2.1; d.style = "door";
        Element v; v.id = p.newId(); v.kind = Kind::Opening; v.host = w.id; v.along = 3.0; v.width = 1.2; v.height = 1.2; v.base = 0.9; v.style = "window";
        p.levels[0].elements.push_back(d); p.levels[0].elements.push_back(v);
        m = elementMesh(p, 0, p.levels[0].elements[0], mo);
        CHECK(near(m.volume(), 0.2 * (12.0 - 2.1 - 1.44), 1e-9), "wall minus door minus window");
        CHECK(facesOutward(m), "cut wall faces outward");
        Vec3 lo, hi; m.bounds(lo, hi);
        CHECK(near(lo.z, 0) && near(hi.z, 3) && near(lo.y, -0.1) && near(hi.y, 0.1), "wall bounds");
        // Con base y en un nivel alto.
        p.levels[0].elevation = 6.0;
        p.levels[0].elements[0].base = 0.5; p.levels[0].elements[0].height = 1.0;
        p.levels[0].elements.resize(1);
        m = elementMesh(p, 0, p.levels[0].elements[0], mo);
        m.bounds(lo, hi);
        CHECK(near(lo.z, 6.5) && near(hi.z, 7.5) && near(m.volume(), 0.8, 1e-9), "base, own height, level elevation");
    }
    {   // Recinto cerrado 8 × 6 (eje), 0,3 de grosor, 3 m: volumen = (8,3·6,3 − 7,7·5,7)·3.
        Plan p = defaultPlan();
        Element w; w.id = p.newId(); w.kind = Kind::Line; w.closed = true; w.thickness = 0.3; w.material = "brick";
        w.pts = { { 0, 0 }, { 8, 0 }, { 8, 6 }, { 0, 6 } };
        p.levels[0].elements.push_back(w);
        const Mesh m = elementMesh(p, 0, w, mo);
        CHECK(near(m.volume(), (8.3 * 6.3 - 7.7 * 5.7) * 3.0, 1e-9), "closed walls volume (mitred corners)");
        CHECK(facesOutward(m), "closed walls face outward");
        // Al revés (horario): lo mismo.
        Element r = w; std::reverse(r.pts.begin(), r.pts.end());
        CHECK(near(elementMesh(p, 0, r, mo).volume(), m.volume(), 1e-9), "orientation does not matter");
    }
    {   // Contornos: una L cóncava con altura (prisma) y un suelo sin altura.
        Plan p = defaultPlan();
        Element o; o.id = p.newId(); o.kind = Kind::Outline; o.material = "stone"; o.height = 2.0; o.base = 0.5;
        o.pts = { { 0, 0 }, { 4, 0 }, { 4, 1 }, { 1, 1 }, { 1, 3 }, { 0, 3 } };   // área 4 + 2 = 6
        const Mesh m = elementMesh(p, 0, o, mo);
        CHECK(near(m.volume(), 12.0, 1e-9) && facesOutward(m), "concave prism");
        Element f = o; f.height = 0.0; std::reverse(f.pts.begin(), f.pts.end());
        const Mesh fl = elementMesh(p, 0, f, mo);
        CHECK(near(fl.area(), 6.0, 1e-9) && facesOutward(fl), "floor face, up");
        CHECK(fl.parts.size() == 1 && fl.parts[0].nrm[0].z == 1.0, "floor looks up");
        Element c; c.id = p.newId(); c.kind = Kind::Outline; c.height = 3.0;
        for (int i = 0; i < 32; ++i) c.pts.push_back({ 0.2 * std::cos(i * 2 * M_PI / 32), 0.2 * std::sin(i * 2 * M_PI / 32) });
        CHECK(near(elementMesh(p, 0, c, mo).volume(), 3.0 * std::abs(polygonArea(c.pts)), 1e-9), "round pillar section");
        Element t; t.kind = Kind::Text; t.pts = { { 0, 0 } };
        Element thin; thin.kind = Kind::Line; thin.pts = { { 0, 0 }, { 1, 0 } };
        CHECK(!hasGeometry(t) && !hasGeometry(thin) && elementMesh(p, 0, thin, mo).empty(), "texts and thin lines: nothing");
    }
    CHECK(triangulate({ { 0, 0 }, { 1, 0 }, { 2, 0 }, { 2, 1 }, { 0, 1 } }).size() == 9, "collinear vertex dropped");

    // La exportación: una plantilla (pilar de 3 niveles) puesta 3 veces + un muro propio + una referencia rota.
    const fs::path root = fs::path(outDir ? outDir : fs::temp_directory_path().string()) / "export3d_test";
    fs::remove_all(root);
    fs::create_directories(root / "tpl");
    Plan pillar = defaultPlan(); pillar.name = "Pillar";
    pillar.levels.clear();
    for (int i = 0; i < 3; ++i) {
        Level L; L.name = "L" + std::to_string(i); L.elevation = i; L.height = 1.0;
        Element s; s.id = pillar.newId(); s.kind = Kind::Outline; s.material = "stone"; s.height = 1.0;
        const double h = i == 1 ? 0.2 : 0.3;
        s.pts = { { -h, -h }, { h, -h }, { h, h }, { -h, h } };
        L.elements.push_back(s);
        pillar.levels.push_back(L);
    }
    std::string err;
    CHECK(saveFile(pillar, (root / "tpl" / "pillar.plan").string(), &err), "save the pillar");
    const double pillarVol = 0.36 + 0.16 + 0.36;
    Plan hall = defaultPlan(); hall.name = "Hall";
    hall.levels[0].elevation = 2.0;
    for (int i = 0; i < 3; ++i) {
        Element r; r.id = hall.newId(); r.kind = Kind::Ref; r.ref = "tpl/pillar.plan"; r.pts = { { 5.0 * i, 1.0 } }; r.rotation = 30.0 * i; r.name = "Pillar";
        hall.levels[0].elements.push_back(r);
    }
    Element w; w.id = hall.newId(); w.kind = Kind::Line; w.thickness = 0.4; w.material = "brick"; w.name = "North wall"; w.pts = { { 0, 4 }, { 10, 4 } };
    hall.levels[0].elements.push_back(w);
    Element broken; broken.id = hall.newId(); broken.kind = Kind::Ref; broken.ref = "tpl/missing.plan"; broken.pts = { { 0, 0 } };
    hall.levels[0].elements.push_back(broken);
    Element note; note.id = hall.newId(); note.kind = Kind::Text; note.text = "x"; note.pts = { { 0, 0 } };
    hall.levels[0].elements.push_back(note);
    const std::string hallPath = (root / "hall.plan").string();
    CHECK(saveFile(hall, hallPath, &err), "save the hall");

    std::map<std::string, Plan> cache;
    Export3DOptions eo;
    eo.resolver = [&](const std::string& abs) -> const Plan* {
        auto it = cache.find(abs);
        if (it != cache.end()) return &it->second;
        Plan q;
        if (!loadFile(abs, q)) return nullptr;
        return &(cache[abs] = q);
    };
    // Por la plantilla: su malla, girada y movida como en 2D (refToParent), cae donde la pone la escena.
    {
        MeshOptions ho; ho.resolver = eo.resolver; ho.baseDir = root.string(); ho.planKey = hallPath;
        const Mesh one = elementMesh(hall, 0, hall.levels[0].elements[1], ho);
        CHECK(near(one.volume(), pillarVol, 1e-9) && facesOutward(one), "a reference: the template's three levels");
        Vec3 lo, hi; one.bounds(lo, hi);
        CHECK(near(lo.z, 2.0) && near(hi.z, 5.0), "stacked on the parent's level");
        const Vec2 corner = refToParent(hall.levels[0].elements[1], { 0.3, 0.3 });
        bool found = false;
        for (const MeshPart& p : one.parts) for (const Vec3& v : p.pos) if (near(v.x, corner.x, 1e-9) && near(v.y, corner.y, 1e-9)) found = true;
        CHECK(found, "turned like in 2D");
    }
    const Export3DResult r = exportPlan3D(hall, hallPath, (root / "out").string(), eo);
    CHECK(r.ok, r.error.c_str());
    CHECK(r.objects == 4 && r.models == 2 && r.skipped == 1, "3 pillars + 1 wall, 2 models (template once), the broken ref skipped");
    CHECK(fs::exists(root / "out" / "templates" / "pillar.glb") && fs::exists(root / "out" / "scene.glb"), "files");
    std::ifstream sf((root / "out" / "scene.json").string());
    nlohmann::json scene = nlohmann::json::parse(sf, nullptr, false);
    CHECK(!scene.is_discarded() && scene["format"] == "haruka-plan-scene" && scene["objects"].size() == 4, "scene.json");
    if (!scene.is_discarded() && scene["objects"].size() == 4) {
        const auto& o2 = scene["objects"][2];
        CHECK(o2["model"] == "templates/pillar.glb" && o2["template"] == "tpl/pillar.plan", "instance → shared model");
        CHECK(near(o2["position"][0].get<double>(), 10.0, 1e-6) && near(o2["position"][1].get<double>(), 2.0, 1e-6) &&
              near(o2["position"][2].get<double>(), -1.0, 1e-6), "glTF axes: x, up, −north");
        CHECK(near(o2["rotation"][1].get<double>(), std::sin(30.0 * M_PI / 180.0), 1e-6), "turn about +Y");
        const auto& ow = scene["objects"][3];
        CHECK(ow["kind"] == "line" && near(ow["plan"]["x"].get<double>(), 5.0) && near(ow["plan"]["y"].get<double>(), 4.0), "own object at its centre");
    }
    // Cada .glb se lee: cabecera, trozos, accesores dentro del binario, min/max, índices dentro de los vértices.
    for (const std::string& f : r.files) {
        if (fs::path(f).extension() != ".glb") continue;
        std::vector<uint8_t> g;
        { std::ifstream in(f, std::ios::binary); g.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()); }
        std::string js; std::vector<uint8_t> bin;
        const bool ok = readGlb(g, js, bin);
        CHECK(ok, ("valid glb " + f).c_str());
        if (!ok) continue;
        const auto doc = nlohmann::json::parse(js, nullptr, false);
        bool fine = !doc.is_discarded() && doc["asset"]["version"] == "2.0" && doc["buffers"][0]["byteLength"].get<size_t>() == bin.size();
        for (const auto& a : doc["accessors"]) {
            const auto& v = doc["bufferViews"][a["bufferView"].get<size_t>()];
            const size_t comp = a["type"] == "VEC3" ? 3 : a["type"] == "VEC2" ? 2 : 1;
            fine = fine && v["byteOffset"].get<size_t>() % 4 == 0 && v["byteOffset"].get<size_t>() + v["byteLength"].get<size_t>() <= bin.size() &&
                   v["byteLength"].get<size_t>() == a["count"].get<size_t>() * comp * 4;
        }
        for (const auto& mesh : doc["meshes"])
            for (const auto& pr : mesh["primitives"]) {
                const auto& ia = doc["accessors"][pr["indices"].get<size_t>()];
                const auto& iv = doc["bufferViews"][ia["bufferView"].get<size_t>()];
                const size_t nv = doc["accessors"][pr["attributes"]["POSITION"].get<size_t>()]["count"];
                const uint32_t* idx = (const uint32_t*)(bin.data() + iv["byteOffset"].get<size_t>());
                for (size_t k = 0; k < ia["count"].get<size_t>(); ++k) fine = fine && idx[k] < nv;
                fine = fine && doc["accessors"][pr["attributes"]["POSITION"].get<size_t>()].contains("min");
            }
        CHECK(fine, ("consistent glb " + fs::path(f).filename().string()).c_str());
        if (fs::path(f).filename() == "scene.glb")
            CHECK(doc["nodes"].size() == 4 && doc["meshes"].size() == 2 && doc["nodes"][0]["mesh"] == doc["nodes"][2]["mesh"], "scene: 4 nodes, instances share the mesh");
    }
    // Una textura PNG del material: va dentro del .glb, repetida.
    {
        Image img; img.w = img.h = 4; img.rgba.assign(64, 200);
        CHECK(writePng((root / "tex.png").string(), img, nullptr, &err), "write a texture");
        Plan p = defaultPlan();
        p.materials[0].texture = "tex.png"; p.materials[0].textureSize = 0.5;
        Element o; o.id = p.newId(); o.kind = Kind::Outline; o.material = p.materials[0].id; o.pts = { { 0, 0 }, { 1, 0 }, { 1, 1 } };
        p.levels[0].elements.push_back(o);
        MeshOptions to; to.baseDir = root.string(); to.planKey = "t";
        const Mesh m = elementMesh(p, 0, o, to);
        CHECK(!m.materials.begin()->second.texture.empty(), "texture found");
        CHECK(near(m.parts[0].uv[1].x, 2.0), "uv in tiles");
        std::string js; std::vector<uint8_t> bin;
        const std::vector<uint8_t> g = writeGlb({ m }, {});
        const bool ok = readGlb(g, js, bin);
        const auto doc = ok ? nlohmann::json::parse(js, nullptr, false) : nlohmann::json();
        CHECK(ok && doc.contains("images") && doc["images"][0]["mimeType"] == "image/png" && doc["samplers"][0]["wrapS"] == 10497, "embedded, repeating");
    }
    if (!outDir) fs::remove_all(root);
}

// Piezas por vistas: planta + alzado + perfil (mismo nombre), revolución sin planta, medio perfil, escalones, estrías.
static bool normalsOutward(const Mesh& m) {
    for (const MeshPart& p : m.parts)
        for (size_t i = 0; i + 2 < p.idx.size(); i += 3) {
            const Vec3 &a = p.pos[p.idx[i]], &b = p.pos[p.idx[i + 1]], &c = p.pos[p.idx[i + 2]];
            const Vec3 u{ b.x - a.x, b.y - a.y, b.z - a.z }, v{ c.x - a.x, c.y - a.y, c.z - a.z };
            const Vec3 n{ u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x };
            for (int k = 0; k < 3; ++k) {
                const Vec3& s = p.nrm[p.idx[i + (size_t)k]];
                if (n.x * s.x + n.y * s.y + n.z * s.z <= 0) return false;
            }
        }
    return true;
}
static double ngonArea(double r, int n) { return 0.5 * n * r * r * std::sin(2 * M_PI / n); }

static void testViews() {
    std::printf("pieces by views\n");
    auto viewLevel = [](const char* view) { Level l; l.name = view; l.view = view; return l; };
    auto outline = [](Plan& p, const char* name, std::vector<Vec2> pts) {
        Element e; e.id = p.newId(); e.kind = Kind::Outline; e.name = name; e.material = "stone"; e.pts = std::move(pts); return e;
    };
    MeshOptions mo; mo.planKey = "v";
    {   // El nivel lleva su vista en el fichero.
        Plan p = defaultPlan(); p.levels.push_back(viewLevel("front"));
        Plan q; CHECK(fromJson(toJson(p), q) && q.levels[1].view == "front" && q.levels[1].isView() && !q.levels[0].isView(), "view saved");
    }
    {   // Revolución: medio perfil (en x ≥ 0 tocando el eje) y perfil entero dan el mismo cilindro.
        Plan p = defaultPlan(); p.levels.push_back(viewLevel("front"));
        p.levels[1].elements.push_back(outline(p, "Shaft", { { 0, 0 }, { 0.3, 0 }, { 0.3, 2 }, { 0, 2 } }));
        auto ms = viewSolids(p, mo);
        CHECK(ms.size() == 1 && ms[0].name == "Shaft", "one piece, named");
        if (ms.size() == 1) {
            CHECK(near(ms[0].volume(), ngonArea(0.3, kTurnedSegments) * 2.0, 1e-9), "turned cylinder (half profile)");
            CHECK(normalsOutward(ms[0]), "turned: normals outward");
            Vec3 lo, hi; ms[0].bounds(lo, hi);
            CHECK(near(lo.x, -0.3) && near(hi.x, 0.3) && near(hi.y, 0.3, 1e-3) && near(lo.z, 0) && near(hi.z, 2), "turned: around the axis");
        }
        p.levels[1].elements[0].pts = { { -0.3, 0 }, { 0.3, 0 }, { 0.3, 2 }, { -0.3, 2 } };
        ms = viewSolids(p, mo);
        CHECK(ms.size() == 1 && near(ms[0].volume(), ngonArea(0.3, kTurnedSegments) * 2.0, 1e-9), "turned cylinder (whole profile)");
        // Fuera del eje: el sólido va donde está su alzado.
        p.levels[1].elements[0].pts = { { 2, 0 }, { 3, 0 }, { 3, 1 }, { 2, 1 } };
        ms = viewSolids(p, mo);
        Vec3 lo, hi; if (!ms.empty()) ms[0].bounds(lo, hi);
        CHECK(ms.size() == 1 && near(lo.x, 2) && near(hi.x, 3) && near(lo.y + hi.y, 0, 1e-9), "off the axis: where its front view is");
    }
    {   // Basa y fuste en un medio perfil con escalón: dos cilindros y el anillo horizontal entre ellos.
        Plan p = defaultPlan(); p.levels.push_back(viewLevel("front"));
        p.levels[1].elements.push_back(outline(p, "", { { 0, 0 }, { 0.4, 0 }, { 0.4, 0.2 }, { 0.25, 0.2 }, { 0.25, 2 }, { 0, 2 } }));
        auto ms = viewSolids(p, mo);
        CHECK(ms.size() == 1 && near(ms[0].volume(), ngonArea(0.4, kTurnedSegments) * 0.2 + ngonArea(0.25, kTurnedSegments) * 1.8, 1e-9),
              "step: plinth + shaft");
        CHECK(!ms.empty() && normalsOutward(ms[0]), "step: normals outward");
        // Dos vértices que deberían estar a la misma altura y difieren por redondeo (0,1 + 0,2 ≠ 0,3): ni estrangula la
        // pieza (medio perfil: el eje solo daba ancho 0) ni la deja sin ese corte.
        const double z = 0.1 + 0.2;   // 0.30000000000000004
        p.levels[1].elements[0].pts = { { 0, 0 }, { 0.4, 0 }, { 0.4, z }, { 0.4, 0.3 }, { 0.25, 0.3 }, { 0.25, 1 }, { 0, 1 } };
        ms = viewSolids(p, mo);
        CHECK(ms.size() == 1 && near(ms[0].volume(), ngonArea(0.4, kTurnedSegments) * 0.3 + ngonArea(0.25, kTurnedSegments) * 0.7, 1e-9),
              "rounding between level vertices");
        // Un cono que acaba en punta.
        p.levels[1].elements[0].pts = { { 0, 0 }, { 0.5, 0 }, { 0, 3 } };
        ms = viewSolids(p, mo);
        CHECK(ms.size() == 1 && near(ms[0].volume(), ngonArea(0.5, kTurnedSegments) * 3.0 / 3.0, 1e-9) && normalsOutward(ms[0]), "cone to a point");
    }
    {   // Sección cuadrada (planta) en un alzado trapecio: tronco de pirámide. La planta no da su prisma.
        Plan p = defaultPlan(); p.levels.push_back(viewLevel("front"));
        Element sq = outline(p, "Pier", { { -0.5, -0.5 }, { 0.5, -0.5 }, { 0.5, 0.5 }, { -0.5, 0.5 } });
        sq.height = 3.0;
        p.levels[0].elements.push_back(sq);
        p.levels[1].elements.push_back(outline(p, "Pier", { { -0.5, 0 }, { 0.5, 0 }, { 0.25, 2 }, { -0.25, 2 } }));
        CHECK(isViewSection(p, p.levels[0].elements[0]), "the plan outline is the section");
        CHECK(elementMesh(p, 0, p.levels[0].elements[0], mo).empty(), "it gives no prism of its own");
        const Mesh m = planMesh(p, mo);
        CHECK(near(m.volume(), 2.0 / 3.0 * (1.0 + 0.25 + 0.5), 1e-9), "square frustum");
        // Con perfil distinto: ancho 2 de frente, 0,5 de lado, 1 de alto.
        p.levels[1].elements[0].pts = { { -1, 0 }, { 1, 0 }, { 1, 1 }, { -1, 1 } };
        p.levels.push_back(viewLevel("side"));
        p.levels[2].elements.push_back(outline(p, "Pier", { { -0.25, 0 }, { 0.25, 0 }, { 0.25, 1 }, { -0.25, 1 } }));
        Mesh b = planMesh(p, mo);
        Vec3 lo, hi; b.bounds(lo, hi);
        CHECK(near(b.volume(), 1.0, 1e-9) && near(hi.x - lo.x, 2) && near(hi.y - lo.y, 0.5), "front and side differ");
        CHECK(normalsOutward(b), "box: normals outward");
        // Un nivel de vista oculto no cuenta.
        p.levels[1].visible = p.levels[2].visible = false;
        CHECK(viewSolids(p, mo).empty(), "hidden views: no piece");
    }
    {   // Fuste estriado: la sección con estrías, el alzado del mismo ancho → área × alto, aristas vivas.
        Plan p = defaultPlan(); p.levels.push_back(viewLevel("front"));
        std::vector<Vec2> fl;
        const int flutes = 20, per = 8;
        for (int f = 0; f < flutes; ++f)
            for (int k = 0; k < per; ++k) {
                const double t = (double)k / per, a = 2 * M_PI * (f + t) / flutes;
                const double r = 0.3 - 0.02 * std::sin(M_PI * t);
                fl.push_back({ r * std::cos(a), r * std::sin(a) });
            }
        p.levels[0].elements.push_back(outline(p, "Shaft", fl));
        Bounds fb; for (const Vec2& v : fl) fb.add(v);
        p.levels[1].elements.push_back(outline(p, "Shaft", { { fb.lo.x, 0 }, { fb.hi.x, 0 }, { fb.hi.x, 4 }, { fb.lo.x, 4 } }));
        const auto ms = viewSolids(p, mo);
        CHECK(ms.size() == 1 && near(ms[0].volume(), std::abs(polygonArea(fl)) * 4.0, 1e-9 * 4) && normalsOutward(ms[0]), "fluted shaft");
    }
    {   // Exportar: la pieza por vistas es un objeto; los contornos de las vistas no cuentan como omitidos.
        namespace fs = std::filesystem;
        Plan p = defaultPlan(); p.levels.push_back(viewLevel("front"));
        p.levels[1].elements.push_back(outline(p, "Column", { { 0, 0 }, { 0.3, 0 }, { 0.3, 2 }, { 0, 2 } }));
        const fs::path dir = fs::temp_directory_path() / "views_export_test";
        fs::remove_all(dir);
        const Export3DResult r = exportPlan3D(p, (dir / "p.plan").string(), (dir / "out").string(), {});
        CHECK(r.ok && r.objects == 1 && r.skipped == 0 && fs::exists(dir / "out" / "objects" / "V_column.glb"), "export: the piece as an object");
        fs::remove_all(dir);
    }
}

// Opening heads: an arched or pointed top leaves the spandrels in the wall; the volume is the wall minus the opening.
static void testOpeningHeads() {
    std::printf("opening heads\n");
    auto wallWith = [](const std::string& head, double height, double sill) {
        Plan p = defaultPlan();
        p.levels[0].height = 4.0;
        Element w; w.id = p.newId(); w.kind = Kind::Line; w.thickness = 0.4; w.material = "stone"; w.material2 = "plaster"; w.pts = { { 0, 0 }, { 10, 0 } };
        p.levels[0].elements.push_back(w);
        Element o; o.id = p.newId(); o.kind = Kind::Opening; o.host = w.id; o.along = 5.0; o.width = 2.0; o.height = height; o.base = sill; o.head = head;
        p.levels[0].elements.push_back(o);
        return p;
    };
    auto volume = [](const Plan& p) { return elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{}).volume(); };
    const double t = 0.4, full = 10.0 * 4.0;
    // The curve is a polygon of 48 chords: its area, exactly, to compare to.
    const int n = 48;
    const double semi = 0.5 * n * 1.0 * 1.0 * std::sin(M_PI / n);                 // half circle r = 1 inscribed
    {
        const Plan p = wallWith("flat", 3.0, 0.0);
        CHECK(near(volume(p), t * (full - 2.0 * 3.0), 1e-9), "flat head: wall minus a 2 × 3 m hole");
    }
    {
        const Plan p = wallWith("arch", 3.0, 0.0);   // springing at 2 m, rise 1 m
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
        CHECK(near(m.volume(), t * (full - (2.0 * 2.0 + semi)), 1e-9), "round arch: wall minus the rectangle and the half circle");
        CHECK(facesOutward(m), "round arch: closed, faces outward");
        Vec3 lo, hi; m.bounds(lo, hi);
        CHECK(near(hi.z, 4.0) && near(lo.z, 0.0), "inside the wall's height");
        bool apex = false;
        for (const MeshPart& q : m.parts) for (const Vec3& v : q.pos) if (near(v.x, 5.0, 1e-9) && near(v.z, 3.0, 1e-9)) apex = true;
        CHECK(apex, "the apex at the opening's height");
    }
    {
        // Pointed: rise √3 m. Area of the pointed opening above the springing: two 60° sectors of radius 2 minus the
        // equilateral triangle; with 24 chords per arc, each sector is its fan of triangles from its centre.
        const Plan p = wallWith("pointed", 3.5, 0.0);
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
        const double sector = 0.5 * 24 * 4.0 * std::sin(M_PI / 3.0 / 24);
        const double tri = std::sqrt(3.0) / 4.0 * 4.0;
        const double head = 2.0 * sector - tri, rect = 2.0 * (3.5 - std::sqrt(3.0));
        CHECK(near(m.volume(), t * (full - rect - head), 1e-9), "pointed arch: wall minus the rectangle and the pointed head");
        CHECK(facesOutward(m), "pointed arch: closed, faces outward");
    }
    {
        // Lower than its rise: a window 0.6 m tall with a round head of rise 1 m is squashed to 0.6 m.
        const Plan p = wallWith("arch", 0.6, 1.0);
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
        CHECK(near(m.volume(), t * (full - semi * 0.6), 1e-9) && facesOutward(m), "squashed to fit between sill and top");
    }
    {
        Plan p = wallWith("pointed", 3.0, 0.0), back;
        CHECK(fromJson(toJson(p), back) && back.levels[0].elements[1].head == "pointed", "head saved and read");
        CHECK(toJson(wallWith("flat", 3.0, 0.0)).find("\"head\"") == std::string::npos, "flat is not written");
        std::string js = toJson(p);
        js.replace(js.find("\"pointed\""), 9, "\"ogee\"");
        CHECK(fromJson(js, back) && back.levels[0].elements[1].head == "flat", "an unknown head reads as flat");
    }
}

// Moldings: a profile plan swept along a wall's face (or a line), mitred, cut by the wall's openings where they meet.
static void testMoldings(const char* outDir) {
    std::printf("moldings\n");
    namespace fs = std::filesystem;
    // cutPath
    {
        const auto r = cutPath({ { 0, 0 }, { 10, 0 } }, false, { { 4, 6 } });
        CHECK(r.size() == 2 && near(r[0].pos.back().x, 4.0) && near(r[1].pos.front().x, 6.0) && !r[0].closed, "an open path cut in two");
        const std::vector<Vec2> sq{ { -5, -5 }, { 5, -5 }, { 5, 5 }, { -5, 5 } };
        const auto c = cutPath(sq, true, {});
        CHECK(c.size() == 1 && c[0].closed && c[0].pos.size() == 4 && near(length(c[0].off[0]), std::sqrt(2.0), 1e-12), "a closed path uncut: one ring, mitred corners");
        double kept = 0.0;
        for (const PathRun& run : cutPath(sq, true, { { -0.5, 0.5 } }))
            for (size_t i = 0; i + 1 < run.pos.size(); ++i) kept += length(run.pos[i + 1] - run.pos[i]);
        CHECK(near(kept, 39.0, 1e-9), "a cut over the start of a closed path takes 1 m");
    }
    const fs::path root = fs::path(outDir ? outDir : fs::temp_directory_path().string()) / "molding_test";
    fs::remove_all(root);
    fs::create_directories(root / "profiles");
    Plan prof = defaultPlan(); prof.name = "Base course";
    Element pr; pr.id = prof.newId(); pr.kind = Kind::Outline; pr.material = "stone"; pr.pts = { { 0, 0 }, { 0.2, 0 }, { 0.2, 0.3 }, { 0, 0.3 } };
    prof.levels[0].elements.push_back(pr);
    std::string err;
    CHECK(saveFile(prof, (root / "profiles" / "base.plan").string(), &err), "save the profile");
    std::map<std::string, Plan> cache;
    auto resolver = [&](const std::string& abs) -> const Plan* {
        auto it = cache.find(abs); if (it != cache.end()) return &it->second;
        Plan q; if (!loadFile(abs, q)) return nullptr; return &(cache[abs] = q);
    };
    MeshOptions mo; mo.resolver = resolver; mo.baseDir = root.string(); mo.planKey = (root / "house.plan").string();

    // A closed 10 × 10 m wall (counter-clockwise: its right face is the outside), 0.4 thick.
    Plan p = defaultPlan();
    p.levels[0].height = 4.0;
    Element w; w.id = p.newId(); w.kind = Kind::Line; w.thickness = 0.4; w.closed = true; w.material = "brick";
    w.pts = { { -5, -5 }, { 5, -5 }, { 5, 5 }, { -5, 5 } };
    p.levels[0].elements.push_back(w);
    Element base; base.id = p.newId(); base.kind = Kind::Line; base.ref = "profiles/base.plan"; base.host = w.id; base.flip = true; base.name = "Base course";
    p.levels[0].elements.push_back(base);
    Element string = base; string.id = p.newId(); string.base = 2.5; string.name = "String course";
    p.levels[0].elements.push_back(string);
    auto vol = [&](const Plan& q, size_t i) { return elementMesh(q, 0, q.levels[0].elements[i], mo).volume(); };
    const double ring = (10.8 * 10.8 - 10.4 * 10.4) * 0.3;
    {
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[1], mo);
        CHECK(isMolding(p.levels[0].elements[1]) && hasGeometry(p.levels[0].elements[1]), "a line with a profile is a molding");
        CHECK(near(m.volume(), ring, 1e-9) && facesOutward(m), "round the outside of the wall, mitred: the exact ring");
        Vec3 lo, hi; m.bounds(lo, hi);
        CHECK(near(lo.x, -5.4) && near(hi.x, 5.4) && near(lo.z, 0.0) && near(hi.z, 0.3), "on the outer face, from the floor");
        Plan in = p; in.levels[0].elements[1].flip = false;   // the inner face
        CHECK(near(vol(in, 1), (9.6 * 9.6 - 9.2 * 9.2) * 0.3, 1e-9), "the other face: the inside ring");
        CHECK(near(vol(p, 2), ring, 1e-9), "the string course: the same ring, higher");
    }
    // A door (0 → 2.1 m, 1 m wide) cuts the base course but not the string course at 2.5 m; a window (1 → 2.2 m) neither.
    Element door; door.id = p.newId(); door.kind = Kind::Opening; door.host = w.id; door.along = 5.0; door.width = 1.0; door.height = 2.1;
    Element win = door; win.id = p.newId(); win.along = 15.0; win.base = 1.0; win.height = 1.2; win.style = "window";
    p.levels[0].elements.push_back(door);
    p.levels[0].elements.push_back(win);
    {
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[1], mo);
        CHECK(near(m.volume(), ring - 0.2 * 0.3 * 1.0, 1e-9) && facesOutward(m), "the door cuts the base course, its ends capped");
        CHECK(near(vol(p, 2), ring, 1e-9), "the string course runs over the door and the window");
        Plan high = p; high.levels[0].elements[2].base = 1.5;
        CHECK(near(vol(high, 2), ring - 2.0 * 0.2 * 0.3 * 1.0, 1e-9), "at 1.5 m both openings cut it");
    }
    // 2D: the outer edge dashed at 5.4 m, nothing of it inside the door.
    {
        DrawOptions o; o.scale = 100; o.baseDir = root.string(); o.resolver = resolver;
        size_t dashed = 0; bool onEdge = true, inDoor = false;
        for (const Prim& q : buildDrawing(p, 0, o)) {
            if (q.element != base.id || !q.dashed) continue;
            ++dashed;
            for (const Vec2& v : q.pts) {
                if (!near(std::max(std::abs(v.x), std::abs(v.y)), 5.4, 1e-9)) onEdge = false;
                if (near(v.y, -5.4, 1e-9) && v.x > -0.5 + 1e-9 && v.x < 0.5 - 1e-9) inDoor = true;
            }
        }
        CHECK(dashed >= 1 && onEdge && !inDoor, "drawn: its outer edge, dashed, cut at the door");
        CHECK(pickElement(p, 0, { 2.0, -5.2 }, 0.02) == base.id || pickElement(p, 0, { 2.0, -5.2 }, 0.02) == string.id ||
              pickElement(p, 0, { 2.0, -5.2 }, 0.02) == w.id, "picked on its face (or the wall's)");
        const Bounds b = elementBounds(p, p.levels[0].elements[1]);
        CHECK(b.valid() && near(b.hi.x, 5.2, 1e-9), "its bounds: the face line");
    }
    // A molding on its own line: open, both ends capped; scaled ×2 → ×4 the section.
    {
        Plan q = defaultPlan();
        Element l; l.id = q.newId(); l.kind = Kind::Line; l.ref = "profiles/base.plan"; l.pts = { { 0, 0 }, { 6, 0 }, { 6, 4 } };
        q.levels[0].elements.push_back(l);
        const Mesh m = elementMesh(q, 0, q.levels[0].elements[0], mo);
        // Mitred corner on the left (inside of the right turn? the path turns left: the profile is inside the turn).
        const double inner = 0.2 * 0.3 * (6.0 + 4.0) - 0.3 * 0.2 * 0.2;   // the left side of a left turn: two strips overlap a 0.2 × 0.2 square
        CHECK(near(m.volume(), inner, 1e-9) && facesOutward(m), "on its own line: swept and capped");
        q.levels[0].elements[0].scale = 2.0;
        const double inner2 = 0.4 * 0.6 * 10.0 - 0.6 * 0.4 * 0.4;
        CHECK(near(vol(q, 0), inner2, 1e-9), "profile scale ×2");
        Plan back;
        CHECK(fromJson(toJson(p), back), "read back");
        const Element& bb = back.levels[0].elements[1];
        CHECK(bb.ref == "profiles/base.plan" && bb.host == w.id && bb.flip && isMolding(bb), "molding saved and read");
    }
    // A template taken without its wall: the molding keeps the face it ran on.
    {
        const Plan t = extractTemplate(p, 0, { base.id }, { 0, 0 }, root.string(), root.string(), "Just the base");
        const Element& c = t.levels[0].elements[0];
        CHECK(c.host == 0 && c.closed && c.pts.size() == 4 && near(c.pts[0].x, -5.2, 1e-9), "extracted alone: its face line, no host");
    }
}

// A reference's scale: one factor for the child plan, the same in the drawing, the picking, the 3D and the export.
static void testRefScale(const char* outDir) {
    std::printf("reference scale\n");
    namespace fs = std::filesystem;
    const fs::path root = fs::path(outDir ? outDir : fs::temp_directory_path().string()) / "ref_scale_test";
    fs::remove_all(root);
    fs::create_directories(root / "houses");
    std::string err;
    CHECK(saveFile(sampleHouse(), (root / "houses" / "blacksmith.plan").string(), &err), "save the house");
    std::map<std::string, Plan> cache;
    auto resolver = [&](const std::string& abs) -> const Plan* {
        auto it = cache.find(abs);
        if (it != cache.end()) return &it->second;
        Plan q;
        if (!loadFile(abs, q)) return nullptr;
        return &(cache[abs] = std::move(q));
    };

    Plan block = sampleBlock("houses/blacksmith.plan");   // house B: at (25, 0), turned 90°
    const Bounds hb = levelBounds(sampleHouse(), 0);
    for (Element& e : block.levels[0].elements) if (e.kind == Kind::Ref) { e.extentLo = hb.lo; e.extentHi = hb.hi; }
    Plan big = block;
    Element& b2 = big.levels[0].elements[2];
    b2.scale = 2.0;

    // Points: (8, 6) of the house ×2 → (16, 12), turned 90° → (−12, 16), at (25, 0) → (13, 16); and back.
    const Vec2 c = refToParent(b2, { 8, 6 });
    CHECK(near(c.x, 13.0, 1e-9) && near(c.y, 16.0, 1e-9), "scaled, then turned, then moved");
    CHECK(near(length(parentToRef(b2, c) - Vec2{ 8, 6 }), 0.0, 1e-9), "and back again");
    CHECK(pickElement(big, 0, { 14.0, 15.0 }, 0.05) == b2.id, "picked inside its scaled extent");
    CHECK(pickElement(block, 0, { 14.0, 15.0 }, 0.05) != block.levels[0].elements[2].id, "(outside it when not scaled)");
    Element bad = b2; bad.scale = 0.0;
    CHECK(near(refToParent(bad, { 8, 6 }).y, 8.0, 1e-9), "a scale of 0 counts as 1");

    // File: kept when not 1, absent when 1, nonsense read as 1.
    Plan back;
    CHECK(fromJson(toJson(big), back) && near(back.levels[0].elements[2].scale, 2.0, 0.0) && near(back.levels[0].elements[1].scale, 1.0, 0.0), "scale saved and read");
    CHECK(toJson(block).find("\"scale\": 1.0") == std::string::npos && toJson(big).find("\"scale\": 2.0") != std::string::npos, "written only when not 1");
    {
        std::string js = toJson(big);
        js.replace(js.find("\"scale\": 2.0"), 12, "\"scale\": -3.0");
        Plan neg;
        CHECK(fromJson(js, neg) && near(neg.levels[0].elements[2].scale, 1.0, 0.0), "a negative scale is read as 1");
    }

    // Drawing: the child is twice as big on the ground, so its texts and wall weights are too; its hatch keeps its paper spacing.
    DrawOptions o; o.scale = 200; o.baseDir = root.string(); o.resolver = resolver;
    // Hatch strokes: 0.1 mm × the child's weight factor (1:50 in 1:200 → 0.025, floored to the hairline 0.03; ×2 → 0.05).
    auto measure = [&](const Plan& p, double& forge, double& wall, size_t& hatches, bool& corner) {
        forge = wall = 0.0; hatches = 0; corner = false;
        const uint32_t id = p.levels[0].elements[2].id;
        const double hatchMm = refScale(p.levels[0].elements[2]) == 1.0 ? kMinRefStrokeMm : 0.05;
        for (const Prim& pr : buildDrawing(p, 0, o)) {
            if (pr.element != id) continue;
            if (pr.type == Prim::Type::Text && pr.text == "Forge — year 3:RE") forge = pr.sizeMm;
            if (pr.type == Prim::Type::Stroke) wall = std::max(wall, pr.widthMm);
            if (pr.type == Prim::Type::Stroke && near(pr.widthMm, hatchMm, 1e-12)) ++hatches;
            for (const Vec2& q : pr.pts) if (near(q.x, 13.0, 0.35) && near(q.y, 16.0, 0.35)) corner = true;   // the wall band: ±0.15 m ×2
        }
    };
    double f1, w1, f2, w2; size_t h1, h2; bool k1, k2;
    measure(block, f1, w1, h1, k1);
    measure(big, f2, w2, h2, k2);
    CHECK(k2 && !k1, "the scaled house's corner is where refToParent puts it");
    CHECK(f1 > 0.0 && near(f2, 2.0 * f1, 1e-9), "its texts twice the size");
    CHECK(w1 > 0.0 && near(w2, 2.0 * w1, 1e-9), "its wall weights twice");
    CHECK(h1 > 0 && h2 > 1.6 * h1 && h2 < 2.4 * h1, "its hatch at the same paper spacing (about twice the lines)");

    // 3D: a template ×2 is twice as tall and eight times the volume; the export puts the scale on the node.
    Plan pillar = defaultPlan(); pillar.name = "Pillar";
    pillar.levels[0].height = 3.0;
    Element sq; sq.id = pillar.newId(); sq.kind = Kind::Outline; sq.material = "stone"; sq.height = 3.0;
    sq.pts = { { -0.3, -0.3 }, { 0.3, -0.3 }, { 0.3, 0.3 }, { -0.3, 0.3 } };
    pillar.levels[0].elements.push_back(sq);
    CHECK(saveFile(pillar, (root / "pillar.plan").string(), &err), "save the pillar");
    Plan hall = defaultPlan(); hall.name = "Hall";
    hall.levels[0].elevation = 1.0;
    Element r; r.id = hall.newId(); r.kind = Kind::Ref; r.ref = "pillar.plan"; r.pts = { { 4, 2 } }; r.rotation = 45.0; r.scale = 2.0; r.name = "Big pillar";
    hall.levels[0].elements.push_back(r);
    Element r1 = r; r1.id = hall.newId(); r1.scale = 1.0; r1.pts = { { 10, 2 } }; r1.name = "Pillar";
    hall.levels[0].elements.push_back(r1);
    const std::string hallPath = (root / "hall.plan").string();
    CHECK(saveFile(hall, hallPath, &err), "save the hall");
    MeshOptions mo; mo.resolver = resolver; mo.baseDir = root.string(); mo.planKey = hallPath;
    const Mesh m = elementMesh(hall, 0, hall.levels[0].elements[0], mo);
    Vec3 lo, hi; m.bounds(lo, hi);
    CHECK(near(m.volume(), 8.0 * 0.36 * 3.0, 1e-9) && facesOutward(m), "×2: eight times the volume, faces still outward");
    CHECK(near(lo.z, 1.0, 1e-9) && near(hi.z, 7.0, 1e-9), "×2: twice as tall, on the level floor");
    const Vec2 pc = refToParent(hall.levels[0].elements[0], { 0.3, 0.3 });
    bool found = false;
    for (const MeshPart& p : m.parts) for (const Vec3& v : p.pos) if (near(v.x, pc.x, 1e-9) && near(v.y, pc.y, 1e-9)) found = true;
    CHECK(found, "the 3D corner where the 2D one is");
    bool unit = true;
    for (const MeshPart& p : m.parts) for (const Vec3& n : p.nrm) if (!near(std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z), 1.0, 1e-9)) unit = false;
    CHECK(unit, "normals stay unit length");

    Export3DOptions eo; eo.resolver = resolver;
    const Export3DResult er = exportPlan3D(hall, hallPath, (root / "out").string(), eo);
    CHECK(er.ok && er.objects == 2 && er.models == 1, "two instances, one model");
    std::ifstream sf((root / "out" / "scene.json").string());
    const nlohmann::json scene = nlohmann::json::parse(sf, nullptr, false);
    if (!scene.is_discarded() && scene["objects"].size() == 2) {
        CHECK(near(scene["objects"][0].value("scale", 0.0), 2.0, 0.0) && !scene["objects"][1].contains("scale"), "scene.json: the scale, only when not 1");
        CHECK(scene["objects"][0]["model"] == scene["objects"][1]["model"], "the same model for both sizes");
    } else CHECK(false, "scene.json");
    std::vector<uint8_t> g;
    { std::ifstream in((root / "out" / "scene.glb").string(), std::ios::binary); g.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()); }
    std::string js; std::vector<uint8_t> bin;
    bool nodeScale = false;
    if (readGlb(g, js, bin)) {
        const auto doc = nlohmann::json::parse(js, nullptr, false);
        for (const auto& n : doc["nodes"])
            if (n.contains("scale")) nodeScale = n["name"] == "Big pillar" && near(n["scale"][0].get<double>(), 2.0, 0.0) && near(n["scale"][1].get<double>(), 2.0, 0.0);
    }
    CHECK(nodeScale, "scene.glb: the big pillar's node carries scale 2");
}


// A box (outward faces) of one material into `m`.
static void addBox(Mesh& m, const std::string& key, uint32_t color, Vec3 lo, Vec3 hi) {
    m.materials[key] = MeshMaterial{ key, color, "", 1.0 };
    MeshPart* part = nullptr;
    for (MeshPart& p : m.parts) if (p.key == key) part = &p;
    if (!part) { m.parts.push_back(MeshPart{}); part = &m.parts.back(); part->key = key; }
    const Vec3 c{ (lo.x + hi.x) / 2, (lo.y + hi.y) / 2, (lo.z + hi.z) / 2 };
    auto quad = [&](Vec3 a, Vec3 b, Vec3 cc, Vec3 d) {
        const Vec3 u{ b.x - a.x, b.y - a.y, b.z - a.z }, v{ cc.x - a.x, cc.y - a.y, cc.z - a.z };
        const Vec3 n{ u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x };
        const Vec3 f{ (a.x + cc.x) / 2 - c.x, (a.y + cc.y) / 2 - c.y, (a.z + cc.z) / 2 - c.z };
        if (n.x * f.x + n.y * f.y + n.z * f.z < 0) std::swap(b, d);
        const uint32_t o = (uint32_t)part->pos.size();
        for (const Vec3& q : { a, b, cc, d }) { part->pos.push_back(q); part->nrm.push_back({}); part->uv.push_back({}); }
        for (uint32_t k : { 0u, 1u, 2u, 0u, 2u, 3u }) part->idx.push_back(o + k);
    };
    const double X[2] = { lo.x, hi.x }, Y[2] = { lo.y, hi.y }, Z[2] = { lo.z, hi.z };
    for (int i = 0; i < 2; ++i) {
        quad({ X[i], Y[0], Z[0] }, { X[i], Y[1], Z[0] }, { X[i], Y[1], Z[1] }, { X[i], Y[0], Z[1] });
        quad({ X[0], Y[i], Z[0] }, { X[1], Y[i], Z[0] }, { X[1], Y[i], Z[1] }, { X[0], Y[i], Z[1] });
        quad({ X[0], Y[0], Z[i] }, { X[1], Y[0], Z[i] }, { X[1], Y[1], Z[i] }, { X[0], Y[1], Z[i] });
    }
}

static void testElevation() {
    std::printf("elevation\n");
    // A low red box in front (south) and a tall blue one behind it, to the east.
    Mesh m;
    addBox(m, "red", 0xC00000, { 0, 0, 0 }, { 2, 1, 1 });
    addBox(m, "blue", 0x0000C0, { 1, 5, 0 }, { 3, 6, 3 });
    CHECK(near(elevationPoint("front", { 1, 2, 3 }).x, 1) && near(elevationPoint("front", { 1, 2, 3 }).y, 3) &&
          near(elevationPoint("side", { 1, 2, 3 }).x, 2) && near(elevationPoint("side", { 1, 2, 3 }).y, 3), "front: (x, z); side: (y, z)");
    auto colorAt = [](const std::vector<Prim>& prims, Vec2 at) {
        Bounds b; b.add({ -1, -1 }); b.add({ 7, 4 });
        const Image img = rasterize(prims, b, 800, 100);
        const int px = (int)((at.x - b.lo.x) * 100), py = (int)((b.hi.y - at.y) * 100);
        const uint8_t* p = &img.rgba[((size_t)py * img.w + px) * 4];
        return p[3] == 0 ? 0xFFFFFFFFu : ((uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]);
    };
    const auto front = elevationDrawing(m, "front");
    CHECK(colorAt(front, { 0.5, 0.5 }) == 0xC00000, "front: the red box, square on (full colour)");
    CHECK(colorAt(front, { 1.5, 0.5 }) == 0xC00000, "front: the near box covers the far one");
    CHECK(colorAt(front, { 2.5, 0.5 }) == 0x0000C0 && colorAt(front, { 1.5, 2.0 }) == 0x0000C0, "front: the far box where nothing is in front");
    CHECK(colorAt(front, { 4.0, 0.5 }) == 0xFFFFFFFFu, "front: nothing beside them");
    int strokes = 0;
    for (const Prim& p : front) if (p.type == Prim::Type::Stroke) ++strokes;
    CHECK(strokes == 8, "front: each box's outline (4 edges), not the diagonal between its two triangles");
    const auto side = elevationDrawing(m, "side");
    CHECK(colorAt(side, { 0.5, 0.5 }) == 0xC00000 && colorAt(side, { 5.5, 2.0 }) == 0x0000C0 && colorAt(side, { 3.0, 0.5 }) == 0xFFFFFFFFu,
          "side (from the east): across = y, both apart");
    // From a plan: a wall's elevation is its length × the level's height.
    Plan p = defaultPlan();
    Element w; w.id = p.newId(); w.kind = Kind::Line; w.thickness = 0.3; w.material = "stone"; w.pts = { { 0, 0 }, { 5, 0 } };
    p.levels[0].elements.push_back(w);
    MeshOptions mo; mo.planKey = "e";
    Bounds eb;
    for (const Prim& q : elevationDrawing(planMesh(p, mo), "front")) for (const Vec2& v : q.pts) eb.add(v);
    CHECK(eb.valid() && near(eb.lo.x, 0, 0.2) && near(eb.hi.x, 5, 0.2) && near(eb.lo.y, p.levels[0].elevation) &&
          near(eb.hi.y, p.levels[0].elevation + p.levels[0].height), "a wall from the front: its length, the level's height");
}

static void testElevationTextures(const char* outDir) {
    std::printf("elevation textures\n");
    namespace fs = std::filesystem;
    const fs::path dir = outDir ? fs::path(outDir) : fs::temp_directory_path() / "haruka_plan_tests";
    fs::create_directories(dir);
    // A 2×2 texture: top row red, green; bottom row blue, white.
    Image t; t.w = 2; t.h = 2;
    for (uint32_t c : { 0xFF0000u, 0x00FF00u, 0x0000FFu, 0xFFFFFFu }) { t.rgba.push_back((uint8_t)(c >> 16)); t.rgba.push_back((uint8_t)(c >> 8)); t.rgba.push_back((uint8_t)c); t.rgba.push_back(255); }
    const std::string png = (dir / "elev_checker.png").string();
    CHECK(writePng(png, t), "the test texture is written");
    Mesh m;
    addBox(m, "tex", 0x808080, { 0, 0, 0 }, { 2, 1, 1 });
    m.materials["tex"].texture = png;
    m.materials["tex"].tile = 1.0;
    const auto plain = elevationDrawing(m, "front");
    const auto tex = elevationDrawing(m, "front", 15.0, true);
    bool plainNone = true, texAll = true;
    for (const Prim& p : plain) if (!p.texture.empty()) plainNone = false;
    for (const Prim& p : tex) if (p.type == Prim::Type::Fill && (p.texture != png || !near(p.tileM, 1.0) || !near(p.shade, 1.0))) texAll = false;
    CHECK(plainNone && texAll, "textures only when asked; a face square on carries its material's PNG, tile and full light");
    ImageCache cache;
    const TextureLookup look = [&](const std::string& path) { return cache.get(path); };
    Bounds b; b.add({ -1, -1 }); b.add({ 7, 4 });
    auto colorAt = [&](const Image& img, Vec2 at) {
        const int px = (int)((at.x - b.lo.x) * 100), py = (int)((b.hi.y - at.y) * 100);
        const uint8_t* p = &img.rgba[((size_t)py * img.w + px) * 4];
        return p[3] == 0 ? 0xFFFFFFFFu : ((uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]);
    };
    const Image withTex = rasterize(tex, b, 800, 100, look);
    CHECK(colorAt(withTex, { 0.25, 0.75 }) == 0xFF0000 && colorAt(withTex, { 0.75, 0.75 }) == 0x00FF00 &&
          colorAt(withTex, { 0.25, 0.25 }) == 0x0000FF && colorAt(withTex, { 0.75, 0.25 }) == 0xFFFFFF, "the texture's top row at the tile's top");
    CHECK(colorAt(withTex, { 1.25, 0.75 }) == 0xFF0000, "tiled every metre from the origin");
    CHECK(colorAt(rasterize(tex, b, 800, 100), { 0.25, 0.75 }) == 0x808080, "without textures: the colour");
    // A tile too small to see: the texture's mean colour.
    auto tiny = tex;
    for (Prim& p : tiny) p.tileM = 0.001;
    const uint32_t mean = averageColor(t);
    CHECK(colorAt(rasterize(tiny, b, 800, 100, look), { 0.5, 0.5 }) == mean, "tiles under 2 px: the mean colour");
    // Light: a face at an angle darkens its texture like its colour.
    auto dim = tex;
    for (Prim& p : dim) p.shade = 0.5;
    CHECK(colorAt(rasterize(dim, b, 800, 100, look), { 0.25, 0.75 }) == 0x800000, "the face's light multiplies the texture");
    CHECK(cache.get((dir / "missing.png").string()) == nullptr, "a missing PNG: none (the fill keeps its colour)");

    // Only what is seen goes to the PDF: a box hidden behind a bigger one is dropped, with its edges.
    {
        Mesh h;
        addBox(h, "near", 0xC00000, { 0, 0, 0 }, { 4, 1, 4 });
        addBox(h, "far", 0x0000C0, { 1, 5, 1 }, { 2, 6, 2 });
        const auto prims = elevationDrawing(h, "front");
        Bounds vb; vb.add({ -1, -1 }); vb.add({ 5, 5 });
        const auto seen = seenPrims(prims, vb, 100.0);
        int nearFills = 0, farFills = 0, seenFar = 0, seenStrokes = 0, strokes = 0;
        for (size_t i = 0; i < prims.size(); ++i) {
            if (prims[i].type == Prim::Type::Stroke) { ++strokes; seenStrokes += seen[i]; continue; }
            if (prims[i].color == 0xC00000) nearFills += seen[i];
            else { ++farFills; seenFar += seen[i]; }
        }
        CHECK(nearFills == 2 && farFills == 2 && seenFar == 0, "the hidden box's faces are not seen, the near one's are");
        CHECK(seenStrokes == 4 && strokes == 8, "the hidden box's edges go with it");
    }
    // The PDF of a look: one sheet, the elevation, sober (white faces, ink edges) or in colour with the texture.
    Plan p = defaultPlan();
    Material stone; stone.id = "checker"; stone.color = 0x998877; stone.texture = "elev_checker.png"; stone.textureSize = 1.0;
    p.materials.push_back(stone);
    Element w; w.id = p.newId(); w.kind = Kind::Line; w.thickness = 0.3; w.material = "checker"; w.pts = { { 0, 0 }, { 5, 0 } };
    p.levels[0].elements.push_back(w);
    PdfOptions po; po.look = "front"; po.planPath = (dir / "elev.plan").string(); po.date = "07-12-2026";
    const std::string sober = buildPdf(p, po);
    CHECK(sober.find("/Count 1") != std::string::npos && sober.find("(Front elevation)") != std::string::npos, "a look: one sheet titled by its side");
    CHECK(sober.find("1 1 1 rg") != std::string::npos && sober.find("/Pattern") == std::string::npos, "sober: white faces, no texture");
    po.color = true;
    const std::string colour = buildPdf(p, po);
    CHECK(colour.find("/PatternType 1") != std::string::npos, "colour: the material's texture as a pattern");
    po.textures = false;
    CHECK(buildPdf(p, po).find("/Pattern") == std::string::npos, "colour without textures: no pattern");
    // Its scale fits the elevation (5 m × the level's height), not the plan (5 m × 0.3 m).
    po.textures = true; po.paper = "A4";
    int used = 0;
    buildPdf(p, po, &used);
    PdfOptions given = po;
    given.lookPrims = std::make_shared<const std::vector<Prim>>(elevationDrawing(planMesh(p, MeshOptions{}), "front", 15.0, true));
    CHECK(used > 0 && pdfScale(p, given) == used, "the given elevation prints at the same scale");
    if (outDir) {
        std::string err;
        CHECK(exportPdf(p, po, (dir / "elevation_front.pdf").string(), &err), "sample: elevation_front.pdf");
    }
}

// Floors, voids and ROOFS (Plan::roof): a two-storey house around a courtyard, with a double-height hall.
static void testRoofs() {
    std::printf("floors, voids and roofs\n");
    MeshOptions mo;
    auto rect = [](double x0, double y0, double x1, double y1) { return std::vector<Vec2>{ { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y1 } }; };
    auto room = [&](Plan& p, int l, const char* name, const char* mat, std::vector<Vec2> pts) {
        Element e; e.id = p.newId(); e.kind = Kind::Outline; e.name = name; e.material = mat; e.pts = std::move(pts);
        p.levels[(size_t)l].elements.push_back(e);
        return &p.levels[(size_t)l].elements.back();
    };
    auto wall = [&](Plan& p, int l, std::vector<Vec2> pts, double h, const char* mat = "stone") {
        Element w; w.id = p.newId(); w.kind = Kind::Line; w.closed = true; w.thickness = 0.4; w.height = h; w.material = mat; w.pts = std::move(pts);
        p.levels[(size_t)l].elements.push_back(w);
    };
    Plan p = defaultPlan();
    p.levels[0].height = 4.0;
    Level up; up.name = "Upper"; up.elevation = 4.0; up.height = 3.0; p.levels.push_back(up);
    // Ground: a wing (covered by the upper floor), the courtyard (under a void), a double-height hall, a pool in it.
    room(p, 0, "Wing", "wood", rect(0, 0, 10, 4));
    room(p, 0, "Courtyard", "earth", rect(0, 4, 10, 10));
    room(p, 0, "Hall", "stone", rect(12, 0, 20, 8));
    room(p, 0, "Pool", "water", rect(14, 2, 18, 6));
    room(p, 0, "Yard", "earth", rect(22, 0, 26, 4))->data["roof"] = "open";
    wall(p, 0, rect(12, 0, 20, 8), 9.0);                 // the hall's own wall: 9 m
    wall(p, 0, rect(0, 0, 10, 10), 7.0);                 // the house's outer wall
    // Upper: the wing's rooms and the courtyard VOID (no material).
    room(p, 1, "Rooms", "wood", rect(0, 0, 10, 4));
    { Element v; v.id = p.newId(); v.kind = Kind::Outline; v.name = "Courtyard void"; v.pts = rect(0, 4, 10, 10); p.levels[1].elements.push_back(v); }
    wall(p, 1, rect(0, 0, 10, 10), 3.0);

    // The void: nothing at 4 m over the courtyard. The upper room: a slab (its underside the wing's ceiling).
    CHECK(elementMesh(p, 1, p.levels[1].elements[1], mo).empty(), "a void on an upper floor: no floor there");
    const Mesh slab = elementMesh(p, 1, p.levels[1].elements[0], mo);
    Vec3 lo, hi; slab.bounds(lo, hi);
    CHECK(near(slab.volume(), 40.0 * 0.2, 1e-9) && near(hi.z, 4.0) && near(lo.z, 3.8) && facesOutward(slab), "an upper floor is a 20 cm slab under its level");
    CHECK(elementMesh(p, 0, p.levels[0].elements[0], mo).parts[0].nrm[0].z == 1.0 && elementMesh(p, 0, p.levels[0].elements[0], mo).volume() == 0.0,
          "the ground floor stays a face (on the ground)");

    // Flat: only the rooms nothing covers, at the top of the smallest closed wall around them.
    const Mesh none = planMesh(p, mo);
    p.roof = "flat"; p.roofMaterial = "concrete";
    const Mesh flat = planMesh(p, mo);
    {   // the volume the roof added: the plan with a roof minus the plan without
        double v = flat.volume() - none.volume();
        // Expected: the upper rooms (10×4, at 4+3 = 7 m) and the hall (8×8, at its 9 m wall); not the courtyard
        // (under the void), not the pool (inside the hall), not the yard ("open"), not the wing (under a room).
        CHECK(near(v, (40.0 + 64.0) * 0.25, 1e-6), "flat roof: the upper rooms and the hall, nothing else");
    }
    bool hallAt9 = false, roomsAt7 = false, overCourt = false;
    for (const MeshPart& part : flat.parts) {
        if (part.key.rfind("concrete", 0) != 0) continue;
        for (const Vec3& q : part.pos) {
            if (q.x > 12.0 - 1e-9 && near(q.z, 9.0)) hallAt9 = true;
            if (q.x < 10.0 + 1e-9 && near(q.z, 7.0)) roomsAt7 = true;
            if (q.y > 4.0 + 1e-9 && q.x < 10.0 - 1e-9 && q.z > 4.5) overCourt = true;
        }
    }
    CHECK(hallAt9 && roomsAt7, "each roof at the top of the wall around it (hall 9 m, upper rooms 4 + 3 m)");
    CHECK(!overCourt, "the courtyard stays open to the sky");

    // Gable: the ridge along the long side, at half the width × tan(pitch); the ends are triangles of the wall.
    p.roof = "gable"; p.roofPitch = 30.0; p.roofMaterial = "";
    const Mesh g = planMesh(p, mo);
    double ridge = -1e9; bool tiles = false, ends = false;
    for (const MeshPart& part : g.parts) {
        if (part.key.rfind("roof_tile", 0) == 0) { tiles = true; for (const Vec3& q : part.pos) if (q.x < 10.0 + 1e-9) ridge = std::max(ridge, q.z); }
        if (part.key.rfind("stone", 0) == 0) for (const Vec3& q : part.pos) if (q.z > 9.0 + 1e-6) ends = true;
    }
    CHECK(tiles, "gable: roof tiles (from the default palette: the plan does not have to define them)");
    CHECK(near(ridge, 7.0 + 2.0 * std::tan(30.0 * M_PI / 180.0), 1e-9), "the upper rooms' ridge: 7 m + 2 m (half of 4) × tan 30°");
    CHECK(ends, "the hall's gable ends rise above its wall, in the wall's stone");

    // A door leaf: a closed solid facing out; flat-headed its volume is w·h·t; arched, less (the corners cut away).
    {
        const Mesh flatLeaf = doorLeafMesh(p, 1.0, 2.0, "flat", 0.08, "wood", mo), arched = doorLeafMesh(p, 1.0, 2.0, "arch", 0.08, "wood", mo);
        Vec3 l0, h0; arched.bounds(l0, h0);
        CHECK(near(flatLeaf.volume(), 1.0 * 2.0 * 0.08, 1e-9) && facesOutward(flatLeaf), "a flat door leaf: a closed box facing out");
        CHECK(arched.volume() < flatLeaf.volume() && arched.volume() > 0.9 * flatLeaf.volume() && facesOutward(arched) &&
              near(h0.z, 2.0, 1e-9) && near(l0.y, -0.04, 1e-9) && near(h0.x, 1.0, 1e-9), "an arched leaf: the head cut round, the hinge on z");
    }
    // It lives in the file.
    Plan back;
    CHECK(fromJson(toJson(p), back) && back.roof == "gable" && near(back.roofPitch, 30.0) && back.levels[0].elements[4].data.at("roof") == "open",
          "the roof and an open room survive the file");
}

static void testGameExport(const char* outDir) {
    std::printf("game export\n");
    namespace fs = std::filesystem;
    const fs::path root = fs::path(outDir ? outDir : fs::temp_directory_path().string()) / "game_export_test";
    fs::remove_all(root);
    fs::create_directories(root / "isle" / "town");
    constexpr double R = 6371000.0, kD = 3.14159265358979323846 / 180.0;
    auto geoPlan = [&](const char* name) {
        Plan p = defaultPlan(); p.name = name;
        p.data["projection"] = "equirectangular: x = east longitude (as seen) * R, y = latitude * R";
        p.data["radius_m"] = "6371000.0";
        return p;
    };
    auto ref = [](Plan& p, const std::string& path, Vec2 at, double rot = 0.0, double scale = 1.0) {
        Element e; e.id = p.newId(); e.kind = Kind::Ref; e.ref = path; e.pts = { at }; e.rotation = rot; e.scale = scale;
        p.levels[0].elements.push_back(e);
    };
    // A column (turned piece by views is overkill here: a prism), a house with two columns, a town with houses.
    Plan col = defaultPlan(); col.name = "Column";
    { Element o; o.id = col.newId(); o.kind = Kind::Outline; o.height = 3.0; o.pts = { { -0.2, -0.2 }, { 0.2, -0.2 }, { 0.2, 0.2 }, { -0.2, 0.2 } }; col.levels[0].elements.push_back(o); }
    Plan house = defaultPlan(); house.name = "House"; house.levels[0].height = 3.0;
    { Element w; w.id = house.newId(); w.kind = Kind::Line; w.thickness = 0.3; w.closed = true; w.pts = { { -4, -3 }, { 4, -3 }, { 4, 3 }, { -4, 3 } }; house.levels[0].elements.push_back(w);
      Element d; d.id = house.newId(); d.kind = Kind::Opening; d.host = w.id; d.along = 4.0; d.width = 1.2; d.height = 2.4; d.head = "arch"; house.levels[0].elements.push_back(d); }
    ref(house, "column.plan", { 5, 0 });
    ref(house, "column.plan", { -5, 0 });
    Plan town = defaultPlan(); town.name = "Town";
    { Element sq; sq.id = town.newId(); sq.kind = Kind::Outline; sq.pts = { { -50, -50 }, { 50, -50 }, { 50, 50 }, { -50, 50 } }; town.levels[0].elements.push_back(sq); }
    ref(town, "house.plan", { 0, 0 });
    ref(town, "house.plan", { 20, 0 }, 90.0);
    ref(town, "house.plan", { 0, 30 }, 0.0, 2.0);
    Plan isle = geoPlan("Isle");
    ref(isle, "town/town.plan", { 1000.0, 2000.0 }, 30.0);
    Plan world = geoPlan("World");
    ref(world, "isle/isle.plan", { 10.0 * kD * R, -40.0 * kD * R });
    std::string err;
    CHECK(saveFile(col, (root / "isle" / "town" / "column.plan").string(), &err) && saveFile(house, (root / "isle" / "town" / "house.plan").string(), &err) &&
          saveFile(town, (root / "isle" / "town" / "town.plan").string(), &err) && saveFile(isle, (root / "isle" / "isle.plan").string(), &err) &&
          saveFile(world, (root / "world.plan").string(), &err), "save the georeferenced chain");
    std::map<std::string, Plan> cache;
    auto resolver = [&](const std::string& abs) -> const Plan* {
        auto it = cache.find(abs); if (it != cache.end()) return &it->second;
        Plan q; if (!loadFile(abs, q)) return nullptr; return &(cache[abs] = q);
    };
    const std::string worldAbs = (root / "world.plan").string(), townAbs = (root / "isle" / "town" / "town.plan").string();
    double rr = 0.0;
    CHECK(isGeoreferenced(world, &rr) && near(rr, R) && !isGeoreferenced(town), "georeferenced: equirectangular projection + radius");

    // The anchor: the town's 0,0 where the isle's reference puts it (equirectangular metres → degrees), turned 30°.
    const GeoAnchor a = findGeoAnchor(worldAbs, townAbs, resolver);
    CHECK(a.ok && a.chain.size() == 3, "found through world → isle → town");
    CHECK(near(a.lonDeg, 10.0 + 1000.0 / R / kD, 1e-9) && near(a.latDeg, -40.0 + 2000.0 / R / kD, 1e-9) && near(a.headingDeg, 30.0) && near(a.scale, 1.0),
          "the town's 0,0: lon/lat from the equirectangular chain, heading = the reference's turn");
    // Down a local plan: the big house (×2 at (0, 30)) of the town is 30 m from its 0,0 along the town's y, turned 30°.
    const GeoAnchor h = findGeoAnchor(worldAbs, (root / "isle" / "town" / "house.plan").string(), resolver);
    CHECK(h.ok && h.chain.size() == 4, "a plan inside the local one is found too (the first reference that leads to it)");
    // Great-circle steps: 1 km north is 1000/R rad of latitude; east shrinks with cos(lat).
    {
        GeoAnchor o; o.ok = true; o.latDeg = 60.0; o.lonDeg = 0.0; o.radiusM = R;
        double la, lo;
        offsetToLatLon(o, 0.0, 1000.0, la, lo);
        CHECK(near(la, 60.0 + 1000.0 / R / kD, 1e-9) && near(lo, 0.0, 1e-12), "1 km north");
        offsetToLatLon(o, 1000.0, 0.0, la, lo);
        CHECK(near(lo, 1000.0 / (R * 0.5) / kD, 1e-6) && near(la, 60.0, 1e-5), "1 km east at 60°: twice the degrees of the equator (a great circle drops ~1e-6° of latitude)");
    }
    CHECK(findGeoAnchor(townAbs, worldAbs, resolver).ok == false, "a root that is not georeferenced: no anchor");

    // The export.
    GameExportOptions go; go.resolver = resolver; go.geoRoot = worldAbs;
    const fs::path out = root / "out";
    const GameExportResult r = exportForGame(town, townAbs, out.string(), go);
    CHECK(r.ok, "exported");
    CHECK(r.models == 4, "four models: the town's own ground, the house, the column, the house's door leaf (each ONCE)");
    CHECK(r.placements == 1 + 3 + 6 + 3, "placements: the town, 3 houses, 2 columns and a door leaf each");
    CHECK(r.geo.ok && near(r.geo.headingDeg, 30.0), "the geo anchor goes in");
    std::ifstream jf(out / "settlement.json");
    const nlohmann::json doc = nlohmann::json::parse(jf, nullptr, false);
    CHECK(!doc.is_discarded() && doc["format"] == "haruka-settlement" && doc["models"].size() == 4 && doc["placements"].size() == 13, "settlement.json");
    int houseM = -1, colM = -1;
    for (size_t i = 0; i < doc["models"].size(); ++i) {
        if (doc["models"][i]["name"] == "house") houseM = (int)i;
        if (doc["models"][i]["name"] == "column") colM = (int)i;
    }
    CHECK(houseM >= 0 && colM >= 0, "models named after their plans");
    bool filesOk = true;
    for (const auto& m : doc["models"]) for (const auto& l : m["lods"]) filesOk = filesOk && fs::is_regular_file(out / l["file"].get<std::string>());
    CHECK(filesOk && doc["models"][houseM]["lods"].size() == 3, "every LOD written");
    // The house's model has no columns in it (they are placements): its bounds are the walls' (±4.15 m in x).
    CHECK(near(doc["models"][houseM]["bounds"]["max"][0].get<double>(), 4.15, 1e-6), "references are not baked into the model");
    const auto& L = doc["models"][houseM]["lods"];
    CHECK(L[0]["triangles"].get<size_t>() > L[2]["triangles"].get<size_t>(), "the far LOD is coarser (the arch drawn flat)");
    CHECK(doc["models"][houseM]["footprint"].size() == 4, "the footprint: the walls' outer corners");
    // Each column stands on its house, in the town's axes: the turned house (90° at (20, 0)) has its columns at (20, ±5).
    int onTurned = 0, onBig = 0;
    for (const auto& p : doc["placements"]) {
        if (p["model"] != colM) continue;
        const int parent = p["parent"];
        CHECK(parent >= 0 && doc["placements"][parent]["model"] == houseM, "a column's parent is its house");
        const auto& pos = p["position"];
        if (near(pos[0].get<double>(), 20.0, 1e-9) && near(std::abs(pos[1].get<double>()), 5.0, 1e-9) && near(p["rotationDeg"].get<double>(), 90.0)) ++onTurned;
        if (near(std::abs(pos[0].get<double>()), 10.0, 1e-9) && near(pos[1].get<double>(), 30.0, 1e-9) && near(p.value("scale", 1.0), 2.0)) ++onBig;
    }
    CHECK(onTurned == 2 && onBig == 2, "nested placements composed: turned with their house, scaled with it");
    for (const auto& p : doc["placements"]) if (p["model"] == houseM) { CHECK(p["parent"].get<int>() == 0, "a house stands on the town (placement 0)"); break; }
    // The DOOR: a leaf of its own model (1.2 × 2.4, arched like its opening), a child of its house, with a hinge. In the
    // unturned house at (0, 0): the opening is 4 m along the wall from (−4, −3) toward (4, −3), so its jambs are at
    // x = ±0.6, y = −3; it opens toward the wall's left (+y, inside): the hinge on jamb A, the leaf inside that face
    // (0.15 − 0.04 m in from the wall's centre line), turning positively about z up to 100°.
    int leafM = -1;
    for (size_t i = 0; i < doc["models"].size(); ++i) if (doc["models"][i]["name"].get<std::string>().rfind("door_", 0) == 0) leafM = (int)i;
    CHECK(leafM >= 0 && near(doc["models"][leafM]["bounds"]["max"][0].get<double>(), 1.2, 1e-9) &&
          near(doc["models"][leafM]["bounds"]["max"][2].get<double>(), 2.4, 1e-9) && near(doc["models"][leafM]["bounds"]["max"][1].get<double>(), 0.04, 1e-9),
          "the door leaf: 1.2 wide, 2.4 high (the arch's apex), 8 cm thick, hinge on its z axis");
    int leaves = 0, leafOnPlain = 0;
    for (const auto& p : doc["placements"]) {
        if (p["model"] != leafM) continue;
        ++leaves;
        const int parent = p["parent"];
        CHECK(parent >= 0 && doc["placements"][parent]["model"] == houseM, "a door leaf's parent is its house");
        CHECK(p.contains("joint") && p["joint"]["type"] == "hinge" && near(p["joint"]["limitsDeg"][0].get<double>(), 0.0) &&
              near(p["joint"]["limitsDeg"][1].get<double>(), 100.0), "the leaf has its hinge, opening 0 → 100°");
        const auto& pos = p["position"];
        if (near(pos[0].get<double>(), -0.6, 1e-9) && near(pos[1].get<double>(), -2.89, 1e-9) && near(p["rotationDeg"].get<double>(), 0.0)) ++leafOnPlain;
    }
    CHECK(leaves == 3 && leafOnPlain == 1, "one leaf per house; in the plain house at the hinge jamb, inside the face it opens toward");
    bool othersNoJoint = true;
    for (const auto& p : doc["placements"]) if (p["model"] != leafM && p.contains("joint")) othersNoJoint = false;
    CHECK(othersNoJoint, "only doors have joints");
    // The hull.
    const auto hull = convexHull({ { 0, 0 }, { 2, 0 }, { 1, 1 }, { 2, 2 }, { 0, 2 }, { 1, 0 } });
    CHECK(hull.size() == 4 && polygonArea(hull) > 0, "convex hull: the square's corners, counter-clockwise");
}

int main(int argc, char** argv) {
    if (argc > 1) std::filesystem::create_directories(argv[1]);   // the samples go there: it may not exist yet
    testModel();
    testGeometry();
    testDrawing();
    testPdf(argc > 1 ? argv[1] : nullptr);
    testRefsAndPreview(argc > 1 ? argv[1] : nullptr);
    testImage(argc > 1 ? argv[1] : nullptr);
    testTexture(argc > 1 ? argv[1] : nullptr);
    testLibrary(argc > 1 ? argv[1] : nullptr);
    testMesh3D(argc > 1 ? argv[1] : nullptr);
    testRefScale(argc > 1 ? argv[1] : nullptr);
    testOpeningHeads();
    testMoldings(argc > 1 ? argv[1] : nullptr);
    testViews();
    testElevation();
    testElevationTextures(argc > 1 ? argv[1] : nullptr);
    testRoofs();
    testGameExport(argc > 1 ? argv[1] : nullptr);
    std::printf("== %d OK · %d FAILED ==\n", g_ok, g_fail);
    return g_fail ? 1 : 0;
}
