// Tests de los PLANOS (sin ventana): el modelo y su fichero, la geometría (bandas, huecos, rayado, cotas, selección,
// ajustes) y el PDF (estructura válida, a escala, una hoja por nivel). `haruka_plan_tests [carpeta]`: con una carpeta
// deja allí el plano y el PDF de ejemplo para mirarlos.
#include "plans/plan_roads.h"
#include "plans/plan_drawing.h"
#include "plans/plan_elevation.h"
#include "plans/plan_geometry.h"
#include "plans/plan_library.h"
#include "plans/plan_gltf.h"
#include "plans/plan_game.h"
#include "plans/plan_mesh.h"
#include "plans/plan_view3d.h"

#include <fstream>
#include <nlohmann/json.hpp>
#include "plans/plan_model.h"
#include "plans/plan_pdf.h"
#include "plans/plan_raster.h"

#include <algorithm>
#include <memory>
#include <map>
#include <array>
#include <set>
#include <tuple>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <map>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>

using namespace plans;

static int g_fail = 0, g_ok = 0;
#define CHECK(cond, what)                                                                         \
    do {                                                                                          \
        if (cond) { ++g_ok; }                                                                     \
        else { ++g_fail; std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, what); }          \
    } while (0)
static bool near(double a, double b, double eps = 1e-6) { return std::abs(a - b) <= eps; }
// The default palette with nothing laid in pieces: walls as one block (what the solid-wall tests measure).
static plans::Plan solidPlan() {
    plans::Plan p = plans::defaultPlan();
    for (plans::Material& m : p.materials) m.unit = {};
    return p;
}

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
        Plan p = solidPlan();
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
        Plan p = solidPlan();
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
        Plan p = solidPlan();
        Element o; o.id = p.newId(); o.kind = Kind::Outline; o.material = "stone"; o.height = 2.0; o.base = 0.5;
        o.pts = { { 0, 0 }, { 4, 0 }, { 4, 1 }, { 1, 1 }, { 1, 3 }, { 0, 3 } };   // área 4 + 2 = 6
        const Mesh m = elementMesh(p, 0, o, mo);
        CHECK(near(m.volume(), 12.0, 1e-9) && facesOutward(m), "concave prism");
        Element f = o; f.height = 0.0; std::reverse(f.pts.begin(), f.pts.end());
        const Mesh fl = elementMesh(p, 0, f, mo);
        CHECK(near(fl.area(), 6.0 + 14.0 * 0.3, 1e-9) && facesOutward(fl), "floor face, up, and its slab's edges (perimeter 14 × 30 cm)");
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
        to.laid = false;   // one face (a brick floor is otherwise laid in its bricks, see testFloors)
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
        Plan p = solidPlan();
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
    MeshOptions solid = mo;
    solid.laid = false;   // the wood is otherwise laid in its boards (see testFloors)
    const Mesh slab = elementMesh(p, 1, p.levels[1].elements[0], solid);
    Vec3 lo, hi; slab.bounds(lo, hi);
    CHECK(near(slab.volume(), 40.0 * 0.2, 1e-9) && near(hi.z, 4.0) && near(lo.z, 3.8) && facesOutward(slab), "an upper floor is a 20 cm slab under its level");
    {   // the ground floor: the slab's top at the floor and its edges 30 cm down, no underside (it sits in the ground)
        const Mesh g = elementMesh(p, 0, p.levels[0].elements[0], solid);
        Vec3 glo, ghi; g.bounds(glo, ghi);
        int up = 0, down = 0, side = 0;
        for (const MeshPart& part : g.parts)
            for (size_t t = 0; t + 2 < part.idx.size(); t += 3) {
                const double nz = part.nrm[part.idx[t]].z;
                (nz > 0.5 ? up : nz < -0.5 ? down : side)++;
            }
        CHECK(up == 2 && down == 0 && side == 8 && near(ghi.z, 0.0) && near(glo.z, -0.3),
              "the ground floor: a slab's top and edges (30 cm down), no underside");
    }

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
    {   // A void marked CLOSED is a double-height interior: the courtyard roofed over the void, at the upper level's top.
        Plan pc = p;
        for (Element& e : pc.levels[1].elements) if (e.name == "Courtyard void") e.data["roof"] = "closed";
        const Mesh fc = planMesh(pc, mo);
        bool courtAt7 = false;
        for (const MeshPart& part : fc.parts)
            if (part.key.rfind("concrete", 0) == 0)
                for (const Vec3& q : part.pos) if (q.y > 4.0 + 1e-9 && q.x < 10.0 - 1e-9 && near(q.z, 7.0)) courtAt7 = true;
        CHECK(courtAt7 && near(fc.volume() - none.volume(), (40.0 + 64.0 + 60.0) * 0.25, 1e-6),
              "a void marked closed (double-height interior): the room under it is roofed at the upper level's top (4 + 3 m)");
    }
    {   // A pavilion inside an open yard: roofed itself (the yard does not cover it, it is open).
        Plan pv = p; pv.roof = "flat"; pv.roofMaterial = "concrete";
        const Mesh before = planMesh(pv, mo);
        room(pv, 0, "Pavilion", "wood", rect(23, 1, 25, 3));
        const Mesh after = planMesh(pv, mo);
        bool pavRoof = false;
        for (const MeshPart& part : after.parts)
            if (part.key.rfind("concrete", 0) == 0)
                for (const Vec3& q : part.pos) if (q.x > 23.0 - 1e-9 && q.x < 25.0 + 1e-9 && q.z > 0.5) pavRoof = true;
        CHECK(pavRoof && after.volume() - before.volume() > 4.0 * 0.25 - 1e-6, "a pavilion inside an open yard gets its own roof");
    }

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

// Triangle area of a mesh by facing: up (nz > 0.5), down, side — optionally only the up faces at height z.
struct FaceAreas { double up = 0, down = 0, side = 0; };
static FaceAreas faceAreas(const Mesh& m, const std::string& onlyKey = "") {
    FaceAreas f;
    for (const MeshPart& p : m.parts) {
        if (!onlyKey.empty() && p.key.rfind(onlyKey, 0) != 0) continue;
        for (size_t i = 0; i + 2 < p.idx.size(); i += 3) {
            const Vec3 &a = p.pos[p.idx[i]], &b = p.pos[p.idx[i + 1]], &c = p.pos[p.idx[i + 2]];
            const Vec3 u{ b.x - a.x, b.y - a.y, b.z - a.z }, v{ c.x - a.x, c.y - a.y, c.z - a.z };
            const Vec3 n{ u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x };
            const double A = 0.5 * std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            const double nz = p.nrm[p.idx[i]].z;
            (nz > 0.5 ? f.up : nz < -0.5 ? f.down : f.side) += A;
        }
    }
    return f;
}
static double capArea(const std::vector<Vec3>& cap) {
    double a = 0;
    for (size_t i = 0; i < cap.size(); ++i) { const Vec3 &p = cap[i], &q = cap[(i + 1) % cap.size()]; a += p.x * q.y - q.x * p.y; }
    return 0.5 * std::abs(a);
}

// FLOORS: outlines of a level that overlap lay ONE floor (the later wins, as the 2D draws it on top), voids are holes with
// a rim, and a floor of a laid material is laid in its pieces on a mortar bed (12-12: "las tablas y suelo se sobreponen
// y son un solo bloque").
static void testFloors() {
    std::printf("floors: overlaps and laid pieces\n");
    auto rect = [](double x0, double y0, double x1, double y1) { return std::vector<Vec2>{ { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y1 } }; };
    auto room = [](Plan& p, int l, const char* mat, std::vector<Vec2> pts) {
        Element e; e.id = p.newId(); e.kind = Kind::Outline; e.material = mat; e.pts = std::move(pts);
        p.levels[(size_t)l].elements.push_back(e);
    };
    MeshOptions solid; solid.laid = false;
    {   // a pool drawn over a hall: the hall is cut around it, nothing lies twice
        Plan p = defaultPlan();
        room(p, 0, "stone", rect(0, 0, 8, 8));
        room(p, 0, "water", rect(2, 2, 6, 6));
        const Mesh hall = elementMesh(p, 0, p.levels[0].elements[0], solid), pool = elementMesh(p, 0, p.levels[0].elements[1], solid);
        const FaceAreas h = faceAreas(hall), w = faceAreas(pool);
        CHECK(near(h.up, 48.0, 1e-9) && near(w.up, 16.0, 1e-9) && near(h.down, 0.0), "a floor drawn over another: the earlier is cut around it");
        CHECK(near(h.side, 32.0 * 0.3, 1e-9) && facesOutward(hall), "the cut floor's edges: only its own (the pool's floor fills the hole)");
        bool inPool = false;
        for (const MeshPart& part : hall.parts)
            for (size_t t = 0; t + 2 < part.idx.size(); t += 3) {
                const Vec3 &a = part.pos[part.idx[t]], &b = part.pos[part.idx[t + 1]], &c = part.pos[part.idx[t + 2]];
                const double cx = (a.x + b.x + c.x) / 3, cy = (a.y + b.y + c.y) / 3;
                if (cx > 2 + 1e-9 && cx < 6 - 1e-9 && cy > 2 + 1e-9 && cy < 6 - 1e-9) inPool = true;
            }
        CHECK(!inPool, "no face of the hall under the pool");
        // The other way round (the hall drawn last) the hall covers the pool.
        std::swap(p.levels[0].elements[0], p.levels[0].elements[1]);
        CHECK(near(faceAreas(elementMesh(p, 0, p.levels[0].elements[1], solid)).up, 64.0, 1e-9) &&
              near(faceAreas(elementMesh(p, 0, p.levels[0].elements[0], solid)).up, 0.0), "the later floor wins");
    }
    {   // an upper floor with a light well (a VOID drawn over it): a hole with its rim, the slab closed
        Plan p = defaultPlan();
        Level up; up.name = "Upper"; up.elevation = 4.0; up.height = 3.0; p.levels.push_back(up);
        room(p, 1, "concrete", rect(0, 0, 8, 8));
        { Element v; v.id = p.newId(); v.kind = Kind::Outline; v.pts = rect(2, 2, 6, 6); p.levels[1].elements.push_back(v); }
        const Mesh f = elementMesh(p, 1, p.levels[1].elements[0], solid);
        const FaceAreas a = faceAreas(f);
        CHECK(near(a.up, 48.0, 1e-9) && near(a.down, 48.0, 1e-9) && near(a.side, (32.0 + 16.0) * 0.2, 1e-9), "a void in an upper floor: a hole");
        CHECK(near(f.volume(), 48.0 * 0.2, 1e-9) && facesOutward(f), "the floor round the void is a closed slab, faces out (into the well)");
    }
    {   // a laid floor: boards (wood 4 m × 20 cm, 4 mm joints) in rows along the room, every other row shifted half a board
        Plan p = defaultPlan();
        room(p, 0, "wood", rect(0, 0, 10, 4));
        MeshOptions pc; pc.pieces = true; pc.planKey = "t";
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[0], pc);
        double boards = 0, bed = 0, longest = 0;
        int nBoards = 0;
        bool flat = true, inside = true;
        std::vector<std::pair<Vec2, Vec2>> boxes;
        for (const MeshPiece& q : m.pieces) {
            double zt = -1e9, zb = 1e9;
            Vec2 lo{ 1e9, 1e9 }, hi{ -1e9, -1e9 };
            for (size_t i = 0; i < q.a.size(); ++i) {
                zb = std::min(zb, std::min(q.a[i].z, q.b[i].z)); zt = std::max(zt, std::max(q.a[i].z, q.b[i].z));
                for (const Vec3& v : { q.a[i], q.b[i] }) { lo.x = std::min(lo.x, v.x); lo.y = std::min(lo.y, v.y); hi.x = std::max(hi.x, v.x); hi.y = std::max(hi.y, v.y); }
            }
            if (lo.x < -1e-9 || lo.y < -1e-9 || hi.x > 10 + 1e-9 || hi.y > 4 + 1e-9) inside = false;
            if (q.key.rfind("wood", 0) == 0) {
                ++nBoards; boards += capArea(q.b);
                longest = std::max(longest, std::max(hi.x - lo.x, hi.y - lo.y));
                flat = flat && near(zt, 0.0) && near(zb, -0.04);
                boxes.push_back({ lo, hi });
            } else if (q.key.rfind("mortar", 0) == 0) { bed += capArea(q.b); flat = flat && near(zt, -0.04) && near(zb, -0.3); }
        }
        bool overlap = false;
        for (size_t i = 0; i < boxes.size() && !overlap; ++i)
            for (size_t j = i + 1; j < boxes.size(); ++j)
                if (std::min(boxes[i].second.x, boxes[j].second.x) - std::max(boxes[i].first.x, boxes[j].first.x) > 1e-9 &&
                    std::min(boxes[i].second.y, boxes[j].second.y) - std::max(boxes[i].first.y, boxes[j].first.y) > 1e-9) { overlap = true; break; }
        // 20 rows of 0.196 m; each row 9.99 m of board (3 boards, 4 mm joints, the bond's half board at one end).
        CHECK(nBoards == 60 && near(boards, 20 * 0.196 * 9.99, 1e-6) && near(longest, 3.996, 1e-9), "a laid floor: its boards, 4 mm joints, running bond");
        CHECK(near(bed, 40.0, 1e-9) && flat && inside && !overlap && m.parts.empty(), "boards 4 cm on a mortar bed, inside the room, none on another");
        // Under a pool drawn over it: no board there, the bed cut too.
        room(p, 0, "water", rect(4, 1, 6, 3));
        const Mesh c = elementMesh(p, 0, p.levels[0].elements[0], pc);
        double cb = 0, cbed = 0;
        bool under = false;
        for (const MeshPiece& q : c.pieces) {
            Vec2 s{};
            for (const Vec3& v : q.b) { s.x += v.x; s.y += v.y; }
            s = s / (double)q.b.size();
            if (s.x > 4 && s.x < 6 && s.y > 1 && s.y < 3) under = true;
            (q.key.rfind("wood", 0) == 0 ? cb : cbed) += capArea(q.b);
        }
        CHECK(!under && near(cbed, 36.0, 1e-9) && cb < boards - 3.5 && cb > boards - 4.2, "a laid floor cut around what is drawn over it");
        // The editor's preview (not laid): one floor, as before.
        CHECK(elementMesh(p, 0, p.levels[0].elements[0], solid).pieces.empty(), "the preview lays no pieces");
    }
}

// The real plans: no point of any floor lies under another floor at the same height (sampled every 10 cm), in the
// preview and in the game's laid pieces.
static void testRealFloors() {
    std::string dir;
    if (const char* d = std::getenv("HARUKA_PLANS_DIR")) dir = d;
    if (dir.empty() || !std::filesystem::exists(dir)) return;
    std::printf("-- real plans: floors\n");
    std::vector<std::string> files;
    for (const auto& de : std::filesystem::directory_iterator(dir))
        if (de.path().extension() == ".plan") files.push_back(de.path().string());
    std::sort(files.begin(), files.end());
    double twiceSolid = 0, twicePieces = 0, coverSolid = 0;
    size_t pieces = 0;
    const double cell = 0.1;
    for (const std::string& path : files) {
        Plan p;
        { std::ifstream f(path); std::string txt((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); if (!fromJson(txt, p)) continue; }
        if (p.roof.empty()) continue;   // maps (the island, the capital)
        double tS = 0, tP = 0;
        for (int li = 0; li < (int)p.levels.size(); ++li) {
            if (p.levels[(size_t)li].isView()) continue;
            // (x, y, z) → how many floors lie there.
            std::map<std::tuple<long, long, long>, int> hitS, hitP;
            auto stamp = [&](const std::vector<Vec3>& tri) {
                Vec2 lo{ 1e300, 1e300 }, hi{ -1e300, -1e300 };
                for (const Vec3& v : tri) { lo.x = std::min(lo.x, v.x); lo.y = std::min(lo.y, v.y); hi.x = std::max(hi.x, v.x); hi.y = std::max(hi.y, v.y); }
                const long z = std::lround(tri[0].z * 1000.0);
                std::vector<std::tuple<long, long, long>> mine;
                for (long ix = (long)std::ceil(lo.x / cell - 0.5); (ix + 0.5) * cell < hi.x; ++ix)
                    for (long iy = (long)std::ceil(lo.y / cell - 0.5); (iy + 0.5) * cell < hi.y; ++iy) {
                        const Vec2 s{ (ix + 0.5) * cell, (iy + 0.5) * cell };
                        std::vector<Vec2> t2;
                        for (const Vec3& v : tri) t2.push_back({ v.x, v.y });
                        if (pointInPolygon(s, t2)) mine.push_back({ ix, iy, z });
                    }
                return mine;
            };
            for (const Element& e : p.levels[(size_t)li].elements) {
                if (e.kind != Kind::Outline || e.height > 0.0) continue;
                MeshOptions so; so.laid = false;
                const Mesh ms = elementMesh(p, li, e, so);
                std::set<std::tuple<long, long, long>> once;
                for (const MeshPart& part : ms.parts)
                    for (size_t t = 0; t + 2 < part.idx.size(); t += 3) {
                        if (part.nrm[part.idx[t]].z < 0.5) continue;
                        for (const auto& k : stamp({ part.pos[part.idx[t]], part.pos[part.idx[t + 1]], part.pos[part.idx[t + 2]] })) once.insert(k);
                    }
                for (const auto& k : once) ++hitS[k];
                MeshOptions po; po.pieces = true;
                const Mesh mp = elementMesh(p, li, e, po);
                pieces += mp.pieces.size();
                std::set<std::tuple<long, long, long>> onceP;
                for (const MeshPiece& q : mp.pieces) {
                    const std::vector<Vec3>& top = q.a[0].z > q.b[0].z ? q.a : q.b;
                    for (size_t i = 1; i + 1 < top.size(); ++i)
                        for (const auto& k : stamp({ top[0], top[i], top[i + 1] })) onceP.insert(k);
                }
                for (const auto& k : onceP) ++hitP[k];
            }
            for (const auto& [k, n] : hitS) { coverSolid += cell * cell; if (n > 1) tS += cell * cell; }
            for (const auto& [k, n] : hitP) if (n > 1) tP += cell * cell;
        }
        if (tS > 0 || tP > 0) std::printf("  %s: %.1f m² of floor on floor (preview), %.1f m² (laid)\n", std::filesystem::path(path).stem().c_str(), tS, tP);
        twiceSolid += tS; twicePieces += tP;
    }
    std::printf("  floors %.0f m², %zu laid pieces\n", coverSolid, pieces);
    CHECK(twiceSolid == 0.0, "real plans: no floor lies on another floor (preview)");
    CHECK(twicePieces == 0.0, "real plans: no laid piece lies on another floor's");
}

// Small 3D helpers for the game export test (the world objects are on a sphere).
struct W3t { double x = 0, y = 0, z = 0; };
static W3t subT(const W3t& a, const W3t& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
static double lenT(const W3t& a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
static W3t normT(const W3t& a) { const double l = lenT(a); return { a.x / l, a.y / l, a.z / l }; }
static W3t dirLatLon(double latDeg, double lonDeg) {
    const double la = latDeg * M_PI / 180.0, lo = lonDeg * M_PI / 180.0;
    return { std::cos(la) * std::cos(lo), std::sin(la), std::cos(la) * std::sin(lo) };
}
static W3t rotT(const std::array<double, 4>& q, const W3t& v) {   // q = (w, x, y, z)
    const double w = q[0], x = q[1], y = q[2], z = q[3];
    const double tx = 2 * (y * v.z - z * v.y), ty = 2 * (z * v.x - x * v.z), tz = 2 * (x * v.y - y * v.x);
    return { v.x + w * tx + (y * tz - z * ty), v.y + w * ty + (z * tx - x * tz), v.z + w * tz + (x * ty - y * tx) };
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
    // Two ZONES OF THE TERRAIN: the town at 20 m (an L: concave), a harbour at 2 m over its corner (later: it wins).
    { Element z; z.id = town.newId(); z.kind = Kind::Outline; z.name = "Upper town"; z.data["ground"] = "20";
      z.pts = { { -60, -60 }, { 60, -60 }, { 60, 0 }, { 0, 0 }, { 0, 60 }, { -60, 60 } }; town.levels[0].elements.push_back(z);
      Element h; h.id = town.newId(); h.kind = Kind::Outline; h.name = "Harbour"; h.data["ground"] = "2"; h.data["margin"] = "6";
      h.pts = { { 30, -60 }, { 60, -60 }, { 60, -30 }, { 30, -30 } }; town.levels[0].elements.push_back(h); }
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

    // The export: ordinary WORLD OBJECTS on the planet of the game project that holds the output (its scene's planet).
    GameExportOptions go; go.resolver = resolver; go.geoRoot = worldAbs;
    const fs::path out = root / "out";
    {
        GameExportOptions none = go;
        CHECK(!exportForGame(town, townAbs, out.string(), none).ok, "without a planet to put it on: refused");
        CHECK(!setScenePlanet(none, out.string(), &err), "no game project (no scenes folder) holds it: no planet");
    }
    const double PC[3] = { 1.0e8, -2.0e5, 3.0e4 };
    fs::create_directories(root / "scenes");
    {
        std::ofstream sf(root / "scenes" / "main.scene");
        sf << nlohmann::json{ { "sceneName", "main" }, { "objects", { { { "name", "Moon" }, { "type", "Planet" }, { "position", { 5.0, 5.0, 5.0 } }, { "scale", { 1737000.0, 1737000.0, 1737000.0 } }, { "surface", nlohmann::json::object() } },
                                                                   { { "name", "Earth" }, { "type", "Planet" }, { "position", { PC[0], PC[1], PC[2] } }, { "scale", { R, R, R } }, { "surface", nlohmann::json::object() } } } } }.dump();
    }
    CHECK(setScenePlanet(go, out.string(), &err) && go.havePlanet && go.planetCenter[0] == PC[0] && go.planetCenter[2] == PC[2] && go.planetRadiusM == R,
          "the planet: the scene's object with a surface of the georeferenced radius (not the moon)");
    const GameExportResult r = exportForGame(town, townAbs, out.string(), go);
    CHECK(r.ok, "exported");
    if (!r.ok) std::printf("    %s\n", r.error.c_str());
    CHECK(r.models == 3, "three models: the house, the column, the house's door leaf (each ONCE); the town itself is never one (never placed)");
    CHECK(r.placements == 1 + 3 + 6 + 3 && r.objects == 12 && r.hinges == 3, "placements: the town, 3 houses, 2 columns and a door leaf each; the site is not an object");
    CHECK(r.geo.ok && near(r.geo.headingDeg, 30.0), "the geo anchor");
    std::ifstream jf(out / kObjectsFile);
    const nlohmann::json doc = nlohmann::json::parse(jf, nullptr, false);
    CHECK(!doc.is_discarded() && doc["objects"].is_array() && doc["templates"].contains("m/house") && doc["templates"].contains("terrain") &&
          doc["templates"]["m/house"]["type"] == "Model" && doc["templates"]["terrain"]["type"] == "TerrainPad" && doc["templates"]["m/house"].contains("flags") &&
          doc["templates"]["m/house"].contains("lod") && doc["templates"]["m/house"]["components"].contains("collider"),
          "objects.json: a scene's objects; what a model's uses share (type, flags, files, levels, collision) in ITS template, once");
    // Each object as the game's loader sees it: its template merged under it (the object's own fields win).
    auto merged = [&](nlohmann::json o) {
        if (o.contains("template")) {
            const nlohmann::json& t = doc["templates"][o["template"].get<std::string>()];
            for (auto it = t.begin(); it != t.end(); ++it) {
                if (!o.contains(it.key())) o[it.key()] = it.value();
                else if (o[it.key()].is_object() && it.value().is_object()) for (auto jt = it.value().begin(); jt != it.value().end(); ++jt) if (!o[it.key()].contains(jt.key())) o[it.key()][jt.key()] = jt.value();
            }
        }
        if (!o.contains("scale")) o["scale"] = { 1.0, 1.0, 1.0 };   // the loader's default
        return o;
    };
    const W3t P{ PC[0], PC[1], PC[2] };
    std::vector<nlohmann::json> houses, cols, leaves, zonesT, grounds;
    for (const auto& raw : doc["objects"]) {
        const nlohmann::json o = merged(raw);
        const std::string n = o["name"];
        if (n.rfind("town/house#", 0) == 0) houses.push_back(o);
        else if (n.rfind("town/column#", 0) == 0) cols.push_back(o);
        else if (n.rfind("town/door_", 0) == 0) leaves.push_back(o);
        else if (n.rfind("town/terrain/", 0) == 0) zonesT.push_back(o);
        else if (n.rfind("town/ground/", 0) == 0) grounds.push_back(o);
    }
    CHECK(houses.size() == 3 && cols.size() == 6 && leaves.size() == 3 && grounds.size() == 3 && zonesT.size() == 3 && r.terrainShapes == 6,
          "3 houses, 6 columns, 3 door leaves; 3 zone pieces (the L in two + the harbour) and a levelled ground per house");
    // The zones come FIRST, in plan order (a house's own ground comes after them and wins under it).
    {
        size_t lastZone = 0, firstGround = 1u << 30, i = 0;
        for (const auto& o : doc["objects"]) {
            const std::string n = o["name"];
            if (n.rfind("town/terrain/", 0) == 0) lastZone = i;
            if (n.rfind("town/ground/", 0) == 0) firstGround = std::min(firstGround, i);
            ++i;
        }
        CHECK(lastZone < firstGround && zonesT[0]["name"].get<std::string>().find("Upper town") != std::string::npos &&
              zonesT[2]["name"].get<std::string>().find("Harbour") != std::string::npos, "terrain shapes: the zones in plan order, then the houses' grounds");
    }
    // Zone shapes: their ground, the slope (the harbour's given; the town's 1.5 × 20 m of drop from the flat around).
    double areaUpper = 0.0;
    bool polysOk = true;
    for (const auto& z : zonesT) {
        std::vector<Vec2> q;
        for (const auto& v : z["properties"]["polygon"]) q.push_back({ v[0].get<double>(), v[1].get<double>() });
        polysOk = polysOk && q.size() >= 3 && q.size() <= 8;
        if (z["name"].get<std::string>().find("Upper town") != std::string::npos) areaUpper += std::abs(polygonArea(q));
    }
    CHECK(polysOk && near(zonesT[0]["properties"]["heightM"].get<double>(), 20.0) && near(zonesT[0]["properties"]["marginM"].get<double>(), 30.0) &&
          near(zonesT[2]["properties"]["heightM"].get<double>(), 2.0) && near(zonesT[2]["properties"]["marginM"].get<double>(), 6.0),
          "zone shapes: ≤ 8 corners, their ground and slope");
    CHECK(near(areaUpper, 120.0 * 120.0 - 60.0 * 60.0, 0.05), "the L's two pieces cover it (on the sphere, to centimetres)");
    // Every model: its file and levels exist, its collision mesh (a door: its hinge instead).
    bool filesOk = true;
    for (const auto* list : { &houses, &cols, &leaves })
        for (const auto& o : *list) {
            filesOk = filesOk && fs::is_regular_file(out / o["modelPath"].get<std::string>()) && o["lod"]["assets"].size() == 3 && o["lod"]["radius"].get<double>() > 0.0;
            for (const auto& a : o["lod"]["assets"]) filesOk = filesOk && fs::is_regular_file(out / a.get<std::string>());
        }
    CHECK(filesOk, "every model and level written, paths relative to objects.json");
    bool colliders = true;
    for (const auto* list : { &houses, &cols }) for (const auto& o : *list) colliders = colliders && fs::is_regular_file(out / o["components"]["collider"]["mesh"].get<std::string>());
    for (const auto& o : leaves) colliders = colliders && !o["components"].contains("collider") && o["components"].contains("hinge");
    CHECK(colliders, "houses and columns collide with their mesh; door leaves turn on a hinge instead");
    // Where they are: the town's 0,0 is the anchor; the house there stands on its ground, its own vertical up.
    auto posOf = [](const nlohmann::json& o) { return W3t{ o["position"][0].get<double>(), o["position"][1].get<double>(), o["position"][2].get<double>() }; };
    auto quatOf = [](const nlohmann::json& o) { return std::array<double, 4>{ o["orientation"][0].get<double>(), o["orientation"][1].get<double>(), o["orientation"][2].get<double>(), o["orientation"][3].get<double>() }; };
    const W3t anchor = dirLatLon(a.latDeg, -a.lonDeg);
    const nlohmann::json* atZero = nullptr;
    for (const auto& o : houses) if (near(o["scale"][0].get<double>(), 1.0) && lenT(subT(normT(subT(posOf(o), P)), anchor)) < 1e-10 * 1e3) atZero = &o;
    CHECK(atZero != nullptr, "the house at the town's 0,0 is on the anchor's vertical");
    bool heights = true;
    for (const auto& o : houses) {
        const double hM = lenT(subT(posOf(o), P)) - R;
        heights = heights && hM > 18.0 && hM < 20.5;
        const W3t up = rotT(quatOf(o), { 0.0, 1.0, 0.0 });
        heights = heights && lenT(subT(up, normT(subT(posOf(o), P)))) < 1e-9;   // its +Y = its own vertical
    }
    CHECK(heights, "every house on the town's ground (the 20 m zone, its slope where it overhangs) and upright on its own vertical");
    bool groundsOk = true;
    for (const auto& g : grounds) {
        const double padH = g["properties"]["heightM"].get<double>(), at = lenT(subT(posOf(g), P)) - R;
        groundsOk = groundsOk && near(padH, at - kFloorAboveGroundM, 1e-3) && g["properties"]["polygon"].size() == 4 && g["properties"]["marginM"].get<double>() >= kMinMarginM;
    }
    CHECK(groundsOk, "each house levels its footprint 10 cm below its floor");
    // Nested pieces rigid with their house: columns 5 m off (10 on the ×2 house), the door leaf at its jamb.
    int colsOk = 0;
    for (const auto& c : cols) {
        double best = 1e30; const nlohmann::json* hb = nullptr;
        for (const auto& hh : houses) { const double d = lenT(subT(posOf(c), posOf(hh))); if (d < best) { best = d; hb = &hh; } }
        const double want = 5.0 * hb->at("scale")[0].get<double>();
        colsOk += near(best, want, 1e-3);   // positions are written to 0.1 mm
    }
    CHECK(colsOk == 6, "columns stand on their house: 5 m off its origin, 10 m on the house drawn ×2");
    {
        const nlohmann::json* leafPlain = nullptr;
        for (const auto& l : leaves) if (lenT(subT(posOf(l), posOf(*atZero))) < 3.5) leafPlain = &l;
        CHECK(leafPlain && near(lenT(subT(posOf(*leafPlain), posOf(*atZero))), std::sqrt(0.6 * 0.6 + 2.89 * 2.89), 1e-3), "the door leaf at its hinge jamb (0.6, 2.89 m from the house's 0)");
        if (leafPlain) {
            const auto& hg = (*leafPlain)["components"]["hinge"];
            CHECK(near(hg["axis"][1].get<double>(), 1.0) && near(hg["limitsDeg"][1].get<double>(), 100.0) && near(hg["boxMax"][0].get<double>(), 1.2, 1e-9) &&
                  near(hg["boxMax"][1].get<double>(), 2.4, 1e-9) && near(hg["boxMin"][2].get<double>(), -0.04, 1e-9), "its hinge: the model's up axis, 0 → 100°, its box (1.2 × 2.4 × 0.08)");
        }
    }
    // The turned house (90° in the town) is turned 90° from the plain one about the vertical.
    {
        const nlohmann::json* turned = nullptr;
        for (const auto& o : houses) if (&o != atZero && near(o["scale"][0].get<double>(), 1.0)) turned = &o;
        const W3t x0 = rotT(quatOf(*atZero), { 1.0, 0.0, 0.0 }), x1 = rotT(quatOf(*turned), { 1.0, 0.0, 0.0 });
        CHECK(std::abs(x0.x * x1.x + x0.y * x1.y + x0.z * x1.z) < 1e-5, "the turned house's x is square to the plain one's");
    }
    // A zone lays no floor: the town's own ground model is the square only.
    const Mesh zm = elementMesh(town, 0, town.levels[0].elements[1], MeshOptions{});
    CHECK(zm.empty() && isTerrainZone(town.levels[0].elements[1]) && !isTerrainZone(town.levels[0].elements[0]), "a terrain zone gives no geometry");
    {   // Convex pieces of a 48-gon (a round terrace) and of a comb: convex, ≤ 8 corners, the same area, no overlap.
        std::vector<Vec2> circle, comb;
        for (int i = 0; i < 48; ++i) circle.push_back({ 470.0 * std::cos(2 * M_PI * i / 48), 470.0 * std::sin(2 * M_PI * i / 48) });
        comb = { { 0, 0 }, { 10, 0 }, { 10, 5 }, { 8, 5 }, { 8, 2 }, { 6, 2 }, { 6, 5 }, { 4, 5 }, { 4, 2 }, { 2, 2 }, { 2, 5 }, { 0, 5 } };
        for (const auto& poly : { circle, comb }) {
            const auto pcs = convexPieces(poly, 8);
            double a = 0.0;
            bool ok = !pcs.empty();
            for (const auto& q : pcs) {
                a += polygonArea(q);
                ok = ok && q.size() >= 3 && q.size() <= 8;
                for (size_t i = 0; ok && i < q.size(); ++i) {
                    const Vec2 u = q[(i + 1) % q.size()] - q[i], w = q[(i + 2) % q.size()] - q[(i + 1) % q.size()];
                    ok = u.x * w.y - u.y * w.x > -1e-9;
                }
            }
            CHECK(ok && near(a, std::abs(polygonArea(poly)), 1e-6), "convex pieces: convex, at most 8 corners, covering the polygon exactly");
        }
        CHECK(convexPieces(circle, 8).size() <= 8, "a 48-gon in few pieces (merged, not 46 triangles)");
    }
    // The hull.
    const auto hull = convexHull({ { 0, 0 }, { 2, 0 }, { 1, 1 }, { 2, 2 }, { 0, 2 }, { 1, 0 } });
    CHECK(hull.size() == 4 && polygonArea(hull) > 0, "convex hull: the square's corners, counter-clockwise");
}


// Walls laid in pieces (Material::Unit): courses with bond, cut at openings, voussoirs, lintels, mortar, render.
static void testLaidWalls() {
    std::printf("laid walls\n");
    auto planWith = [](double joint, const std::string& m2) {
        Plan p = defaultPlan();
        p.levels[0].height = 4.0;
        for (Material& m : p.materials) if (m.id == "stone") { m.unit.len = 1.0; m.unit.height = 0.5; m.unit.joint = joint; m.unit.bond = true; }
        Element w; w.id = p.newId(); w.kind = Kind::Line; w.thickness = 0.3; w.material = "stone"; w.material2 = m2; w.pts = { { 0, 0 }, { 10, 0 } };
        p.levels[0].elements.push_back(w);
        return p;
    };
    auto addOpening = [](Plan& p, const std::string& head, double height, double sill) {
        Element o; o.id = p.newId(); o.kind = Kind::Opening; o.host = p.levels[0].elements[0].id; o.along = 5.0; o.width = 2.0;
        o.height = height; o.base = sill; o.head = head;
        p.levels[0].elements.push_back(o);
    };
    auto partVolume = [](const Mesh& m, const std::string& id) {
        Mesh only;
        for (const MeshPart& q : m.parts) if (q.key.rfind(id + "@", 0) == 0) only.parts.push_back(q);
        return only.volume();
    };
    const double t = 0.3, full = 10.0 * 4.0;
    {
        // Dry laid, no openings: 8 courses, 10 MeshOptions{} pieces in the even ones, 9 + two halves in the odd (bond): 84 boxes
        // that fill the wall exactly.
        const Plan p = planWith(0.0, "");
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
        CHECK(near(m.volume(), t * full, 1e-9), "dry laid wall: the pieces fill it exactly");
        CHECK(m.triangles() == 84 * 12, "dry laid wall: 84 pieces (10 + 11 per pair of courses)");
        MeshOptions far; far.detail = 1;
        const Mesh solid = elementMesh(p, 0, p.levels[0].elements[0], far);
        CHECK(near(solid.volume(), t * full, 1e-9) && solid.triangles() == 12, "far away (detail 1): one block");
    }
    {
        // A flat-headed door 2 × 3: a lintel 2.6 × 0.5 over it, the courses cut around both; still exactly the wall less the hole.
        Plan p = planWith(0.0, "");
        addOpening(p, "flat", 3.0, 0.0);
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
        CHECK(near(m.volume(), t * (full - 6.0), 1e-9), "door under a lintel: wall minus the hole");
        bool lintel = false, inHole = false;
        for (const MeshPart& q : m.parts) for (const Vec3& v : q.pos) {
            if (near(v.x, 3.7, 1e-9) && near(v.z, 3.5, 1e-9)) lintel = true;
            if (v.x > 4.0 + 1e-9 && v.x < 6.0 - 1e-9 && v.z < 3.0 - 1e-9) inHole = true;
        }
        CHECK(lintel, "the lintel bears 0.3 m on each side, one course high");
        CHECK(!inHole, "no piece in the opening");
    }
    {
        // A round arch (springing 2 m, rise 1 m): voussoirs about one course long (3 per half → the intrados is 6 chords)
        // under the courses; together exactly the wall less the opening.
        Plan p = planWith(0.0, "");
        addOpening(p, "arch", 3.0, 0.0);
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
        const double semi = 0.5 * 6 * std::sin(M_PI / 6);
        CHECK(near(m.volume(), t * (full - 4.0 - semi), 1e-9), "arch in voussoirs: wall minus the rectangle and the 6-chord half circle");
        Vec3 lo, hi; m.bounds(lo, hi);
        CHECK(near(hi.z, 4.0) && near(lo.z, 0.0) && near(lo.x, 0.0) && near(hi.x, 10.0), "inside the wall");
    }
    {
        // Pointed head, window with a sill: still exact.
        Plan p = planWith(0.0, "");
        addOpening(p, "pointed", 2.6, 1.0);
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
        CHECK(m.volume() < t * (full - 2.0 * (2.6 - std::sqrt(3.0))) && m.volume() > t * (full - 2.0 * 2.6), "pointed window: less than the rectangle part, more than the box");
    }
    {
        // With joints: the pieces are smaller by the joint, the mortar core set back behind them fills between.
        Plan p = planWith(0.01, "");
        addOpening(p, "arch", 3.0, 0.0);
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
        const double stone = partVolume(m, "stone"), mortar = partVolume(m, "mortar");
        CHECK(stone > 0.9 * t * (full - 6.0) && stone < t * (full - 4.0), "jointed: the pieces less than the wall");
        CHECK(mortar > 0.0 && mortar < t * full, "jointed: a mortar core");
        Vec3 lo, hi;
        Mesh core; for (const MeshPart& q : m.parts) if (q.key.rfind("mortar@", 0) == 0) core.parts.push_back(q);
        core.bounds(lo, hi);
        CHECK(lo.y > -0.15 + 0.01 && hi.y < 0.15 - 0.01, "the mortar is set back from both faces");
    }
    {
        // Stone out, plaster in: the plaster is a continuous 2 cm render, the stone pieces the rest of the thickness.
        Plan p = planWith(0.0, "plaster");
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
        CHECK(near(partVolume(m, "plaster"), 0.02 * full, 1e-9), "render: 2 cm of plaster over the MeshOptions{} face");
        CHECK(near(partVolume(m, "stone"), (t - 0.02) * full, 1e-9), "the stone, the rest");
    }
    {
        // A closed 10 × 10 room: the pieces turn the corners on the mitres; dry laid they fill the band exactly.
        Plan p = planWith(0.0, "");
        Element& w = p.levels[0].elements[0];
        w.pts = { { 0, 0 }, { 10, 0 }, { 10, 10 }, { 0, 10 } };
        w.closed = true;
        const Mesh m = elementMesh(p, 0, w, MeshOptions{});
        CHECK(near(m.volume(), (10.3 * 10.3 - 9.7 * 9.7) * 4.0, 1e-9), "closed room laid: the band's volume exactly");
    }
    {
        // JOINTED room: a joint that falls ON a corner (every course here: 1 m pieces, 10 m sides; and always at the
        // seam of a closed wall) must still meet on the mitre. It left both pieces cut square half a joint off the vertex:
        // a triangle of the outer face (half the thickness a side) empty — the black notches every other course in game.
        Plan p = planWith(0.01, "");
        Element& w = p.levels[0].elements[0];
        w.pts = { { 0, 0 }, { 10, 0 }, { 10, 10 }, { 0, 10 } };
        w.closed = true;
        MeshOptions asPieces; asPieces.pieces = true;
        const Mesh m = elementMesh(p, 0, w, asPieces);
        auto inPiece = [](const MeshPiece& q, const Vec3& x) {
            auto sub = [](const Vec3& a, const Vec3& b) { return Vec3{ a.x - b.x, a.y - b.y, a.z - b.z }; };
            auto crs = [](const Vec3& a, const Vec3& b) { return Vec3{ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; };
            auto dt = [](const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
            const size_t k = q.a.size();
            Vec3 c{ 0, 0, 0 };
            for (size_t i = 0; i < k; ++i) { c.x += q.a[i].x + q.b[i].x; c.y += q.a[i].y + q.b[i].y; c.z += q.a[i].z + q.b[i].z; }
            c.x /= 2.0 * k; c.y /= 2.0 * k; c.z /= 2.0 * k;
            auto side = [&](const Vec3& p0, const Vec3& p1, const Vec3& p2) {   // x on c's side of the plane (or on it)
                const Vec3 nn = crs(sub(p1, p0), sub(p2, p0));
                if (dt(nn, nn) < 1e-18) return true;
                return dt(nn, sub(x, p0)) * dt(nn, sub(c, p0)) >= -1e-12;
            };
            if (!side(q.a[0], q.a[1], q.a[2]) || !side(q.b[0], q.b[1], q.b[2])) return false;
            for (size_t i = 0; i < k; ++i) if (!side(q.a[i], q.a[(i + 1) % k], q.b[i])) return false;
            return true;
        };
        int holes = 0, probes = 0;
        const Vec2 corners[4] = { { -0.15, -0.15 }, { 10.15, -0.15 }, { 10.15, 10.15 }, { -0.15, 10.15 } };
        for (int r = 0; r < 8; ++r) {
            const double z = 0.25 + 0.5 * r;
            for (const Vec2& cr : corners) {
                const double sx = cr.x < 5 ? 1.0 : -1.0, sy = cr.y < 5 ? 1.0 : -1.0;   // towards the inside
                for (const Vec2& d : { Vec2{ 0.10, 0.01 }, Vec2{ 0.01, 0.10 } }) {
                    const Vec3 x{ cr.x + sx * d.x, cr.y + sy * d.y, z };
                    bool in = false;
                    for (const MeshPiece& q : m.pieces) if (q.key.rfind("stone@", 0) == 0 && inPiece(q, x)) { in = true; break; }
                    ++probes; holes += in ? 0 : 1;
                }
            }
        }
        std::printf("  jointed room: %d of %d probes at the outer corners fall in no stone\n", holes, probes);
        CHECK(holes == 0, "jointed closed room: the outer corners are stone in every course (joints on a corner meet on the mitre)");
    }
    {
        // Plaster on both faces: a finish; behind it, its core (brick in the default palette) laid in courses.
        Plan p = planWith(0.0, "");
        p.levels[0].elements[0].material = "plaster";
        for (Material& mt : p.materials) if (mt.id == "brick") mt.unit.joint = 0.0;   // dry: the core fills exactly
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
        CHECK(near(partVolume(m, "plaster"), 2 * 0.02 * full, 1e-9), "plaster wall: 2 cm finish on each face");
        CHECK(near(partVolume(m, "brick"), (t - 0.04) * full, 1e-6), "plaster wall: brick core behind");
        size_t brickTris = 0;
        for (const MeshPart& q : m.parts) if (q.key.rfind("brick@", 0) == 0) brickTris += q.idx.size() / 3;
        CHECK(brickTris > 12 * 1000, "the core is laid brick by brick (53 courses of 7.5 cm)");
        MeshOptions far; far.detail = 1;
        CHECK(elementMesh(p, 0, p.levels[0].elements[0], far).triangles() == 12, "far away: one block");
        for (Material& mt : p.materials) if (mt.id == "plaster") mt.core.clear();
        CHECK(elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{}).triangles() == 12, "no core: one block");
    }
    {
        // Stone and brick faces: two wythes, half the thickness each.
        Plan p = planWith(0.0, "brick");
        for (Material& mt : p.materials) if (mt.id == "brick") mt.unit.joint = 0.0;
        const Mesh m = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
        CHECK(near(partVolume(m, "stone"), 0.5 * t * full, 1e-9) && near(partVolume(m, "brick"), 0.5 * t * full, 1e-6), "two wythes, half each");
    }
    {
        // The preview (the editor's 3D view): walls as blocks, the same outside as the laid wall.
        Plan p = planWith(0.0, "");
        addOpening(p, "arch", 3.0, 0.0);
        MeshOptions prev; prev.laid = false;
        const Mesh a = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{}), b = elementMesh(p, 0, p.levels[0].elements[0], prev);
        Vec3 lo, hi, lo2, hi2; a.bounds(lo, hi); b.bounds(lo2, hi2);
        CHECK(b.triangles() * 4 < a.triangles() && near(lo.x, lo2.x) && near(hi.x, hi2.x) && near(hi.z, hi2.z) && near(lo.y, lo2.y),
              "preview: a block wall, same bounds, a fraction of the triangles");
    }
    {
        // AS PIECES (MeshOptions::pieces, for the game): the same solids, kept as data — no faces for the laid wall,
        // and every piece's volume adds up to what the faces enclose (bricks, mortar, plaster alike).
        auto pieceVolume = [](const Mesh& m, const std::string& id) {
            double v = 0.0;
            for (const MeshPiece& q : m.pieces) {
                if (!id.empty() && q.key.rfind(id + "@", 0) != 0) continue;
                const size_t k = q.a.size();
                auto tri = [&](const Vec3& a, const Vec3& b, const Vec3& c) {
                    v += a.x * (b.y * c.z - b.z * c.y) - a.y * (b.x * c.z - b.z * c.x) + a.z * (b.x * c.y - b.y * c.x);
                };
                for (size_t i = 1; i + 1 < k; ++i) { tri(q.a[0], q.a[i + 1], q.a[i]); tri(q.b[0], q.b[i], q.b[i + 1]); }
                for (size_t i = 0; i < k; ++i) { const size_t j = (i + 1) % k; tri(q.a[i], q.a[j], q.b[j]); tri(q.a[i], q.b[j], q.b[i]); }
            }
            return std::abs(v / 6.0);
        };
        auto pieceVolumeAbs = [&](const Mesh& m, const std::string& id) {
            // each piece on its own (orientations differ between pieces)
            double tot = 0.0;
            for (const MeshPiece& q : m.pieces) {
                if (!id.empty() && q.key.rfind(id + "@", 0) != 0) continue;
                Mesh one; one.pieces = { q };
                tot += pieceVolume(one, "");
            }
            return tot;
        };
        MeshOptions asPieces; asPieces.pieces = true;
        {
            Plan p = planWith(0.0, "");
            addOpening(p, "flat", 3.0, 0.0);
            const Mesh f = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
            const Mesh q = elementMesh(p, 0, p.levels[0].elements[0], asPieces);
            CHECK(q.parts.empty() && !q.pieces.empty() && !q.empty(), "as pieces: no faces, the pieces");
            CHECK(near(pieceVolumeAbs(q, "stone"), f.volume(), 1e-9), "as pieces: the same stone as the faces enclose");
            Vec3 lo, hi, lo2, hi2; f.bounds(lo, hi); q.bounds(lo2, hi2);
            CHECK(near(lo.x, lo2.x) && near(hi.x, hi2.x) && near(hi.z, hi2.z) && near(lo.y, lo2.y) && near(hi.y, hi2.y), "as pieces: same bounds");
        }
        {
            // Plaster on brick with mortar joints and a door: the plaster and the mortar as pieces too, same volumes.
            Plan p = planWith(0.0, "");
            p.levels[0].elements[0].material = "plaster";
            addOpening(p, "flat", 2.5, 0.0);
            addOpening(p, "arch", 1.0, 1.0);
            p.levels[0].elements.back().along = 2.0; p.levels[0].elements.back().width = 1.0;
            const Mesh f = elementMesh(p, 0, p.levels[0].elements[0], MeshOptions{});
            const Mesh q = elementMesh(p, 0, p.levels[0].elements[0], asPieces);
            CHECK(q.parts.empty(), "plaster on brick as pieces: no faces");
            for (const char* id : { "plaster", "brick" })
                CHECK(near(pieceVolumeAbs(q, id), partVolume(f, id), 1e-6), (std::string("as pieces: same ") + id).c_str());
            CHECK(pieceVolumeAbs(q, "mortar") > 0.0, "as pieces: the mortar core is there");
            // The file next to the .glb: written with the pieces' materials in the .glb, removed when there are none.
            const std::filesystem::path dir = std::filesystem::temp_directory_path() / "haruka_plan_pieces";
            std::filesystem::create_directories(dir);
            const std::string glb = (dir / "wall.lod0.glb").string();
            std::string err;
            CHECK(writeGlbFile(glb, { q }, {}, &err) && std::filesystem::exists(glb + ".pieces"), "the .glb gets its .pieces");
            std::ifstream in(glb + ".pieces", std::ios::binary);
            std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            uint32_t nm = 0, np = 0;
            if (b.size() > 12) std::memcpy(&nm, b.data() + 8, 4);
            if (b.size() > 16 + nm * 8) std::memcpy(&np, b.data() + 12 + nm * 8, 4);
            std::vector<uint8_t> g; std::ifstream gin(glb, std::ios::binary);
            g.assign(std::istreambuf_iterator<char>(gin), std::istreambuf_iterator<char>());
            std::string js; std::vector<uint8_t> bin;
            const bool ok = readGlb(g, js, bin);
            const size_t glbMats = ok ? nlohmann::json::parse(js).value("materials", nlohmann::json::array()).size() : 0;
            bool idxOk = nm == 3;
            for (uint32_t i = 0; idxOk && i < nm; ++i) { int32_t gi; std::memcpy(&gi, b.data() + 12 + i * 8, 4); idxOk = gi >= 0 && (size_t)gi < glbMats; }
            CHECK(std::memcmp(b.data(), "HKPIECE1", 8) == 0 && np == q.pieces.size() && idxOk,
                  "the .pieces: every piece, its 3 materials in the .glb");
            CHECK(writeGlbFile(glb, { f }, {}, &err) && !std::filesystem::exists(glb + ".pieces"), "a .glb without pieces removes an old .pieces");
            std::filesystem::remove_all(dir);
        }
    }
    {
        // The unit is kept in the file.
        Plan p = planWith(0.012, "");
        Plan q;
        CHECK(fromJson(toJson(p), q), "laid: reload");
        const Material* s = q.material("stone");
        CHECK(s && near(s->unit.len, 1.0) && near(s->unit.height, 0.5) && near(s->unit.joint, 0.012) && s->unit.bond, "unit round trip");
        const Material* pl = q.material("plaster");
        CHECK(pl && !pl->unit.laid() && pl->core == "brick", "plaster: not laid, brick behind (core kept)");
    }
}

// The 3D view's data and camera (no GPU here: the buffer, the batches, where the camera puts things).
static void testView3D() {
    std::printf("3D view data\n");
    Plan p = solidPlan();
    p.levels[0].height = 3.0;
    Element w; w.id = p.newId(); w.kind = Kind::Line; w.thickness = 0.2; w.material = "brick"; w.material2 = "plaster";
    w.pts = { { 1000, 2000 }, { 1004, 2000 } };   // far from 0,0: the origin keeps floats precise
    p.levels[0].elements.push_back(w);
    MeshOptions mo; mo.planKey = "p";
    const Mesh m = planMesh(p, mo);
    const View3DData d = view3DData(m);
    CHECK(d.triangles() == m.triangles() && d.batches.size() == 2, "one buffer, a batch per material");
    CHECK(near(d.origin.x, 1002.0) && near(d.origin.y, 2000.0) && near(d.origin.z, 1.5), "origin at the centre of the bounds");
    CHECK(near(d.hi.x, 2.0) && near(d.lo.z, -1.5), "bounds relative to the origin");
    bool brick = false;
    for (const auto& b : d.batches) if (b.color == 0xA0523C) brick = true;
    CHECK(brick, "the batch keeps the material's colour");
    uint32_t total = 0;
    for (const auto& b : d.batches) total += b.count;
    CHECK(total == d.indices.size(), "batches cover the indices");
    CHECK(view3DData(Mesh{}).empty(), "nothing to show");

    // Camera: the target lands in the middle of the image; fit puts the whole box in view.
    OrbitCamera cam;
    cam.fit(d.lo, d.hi);
    float vp[16];
    cam.viewProj(16.0 / 9.0, vp);
    auto project = [&](const Vec3& q, double& x, double& y, double& z) {
        const double c[4] = { q.x, q.y, q.z, 1.0 };
        double o[4] = {};
        for (int r = 0; r < 4; ++r) for (int k = 0; k < 4; ++k) o[r] += vp[k * 4 + r] * c[k];
        x = o[0] / o[3]; y = o[1] / o[3]; z = o[2] / o[3];
        return o[3] > 0.0;
    };
    double x, y, z;
    CHECK(project(cam.target, x, y, z) && near(x, 0.0, 1e-5) && near(y, 0.0, 1e-5) && z > -1.0 && z < 1.0, "target at the centre, inside the depth range");
    bool inside = true;
    for (double cx : { d.lo.x, d.hi.x }) for (double cy : { d.lo.y, d.hi.y }) for (double cz : { d.lo.z, d.hi.z })
        if (!project({ cx, cy, cz }, x, y, z) || std::abs(x) > 1.0 || std::abs(y) > 1.0) inside = false;
    CHECK(inside, "fit: every corner of the box in view");
    {   // A tall image (narrow): still every corner inside.
        OrbitCamera tall;
        tall.fit(d.lo, d.hi, 0.5);
        tall.viewProj(0.5, vp);
        bool in = true;
        for (double cx : { d.lo.x, d.hi.x }) for (double cy : { d.lo.y, d.hi.y }) for (double cz : { d.lo.z, d.hi.z })
            if (!project({ cx, cy, cz }, x, y, z) || std::abs(x) > 1.0 || std::abs(y) > 1.0) in = false;
        CHECK(in, "fit in a tall view: every corner in view");
        cam.viewProj(16.0 / 9.0, vp);
    }
    // z up: a point above the target is higher in the image.
    double y2;
    project({ cam.target.x, cam.target.y, cam.target.z + 1.0 }, x, y2, z);
    CHECK(y2 > 0.0, "up is up");
    const double before = cam.distance;
    cam.zoom(1.0);
    CHECK(cam.distance < before, "zoom in: closer");
    cam.orbit(0.0, 500.0);
    CHECK(cam.pitch <= 89.0, "pitch kept below the pole");
    const Vec3 t0 = cam.target;
    cam.pan(100.0, 0.0, 800.0);
    CHECK(std::abs(cam.target.x - t0.x) + std::abs(cam.target.y - t0.y) > 0.0 && near(cam.target.z, t0.z, 1e-9), "pan sideways keeps the height (looking from the pole)");
}


// ── Wall junctions and stacked walls (plan_geometry: trimWallJunctions, clipStackedWalls) ─────────────────────────────
static void testJunctions() {
    std::printf("-- wall junctions\n");
    auto overlap = [](const Element& a, const Element& b) {
        const Band A = lineBand(a, {}), B = lineBand(b, {});
        size_t n = 0; const double c = 0.01;
        for (double y = -1.0; y < 9.0; y += c)
            for (double x = -1.0; x < 11.0; x += c) {
                const Vec2 q{ x + 0.5 * c, y + 0.5 * c };
                bool ia = false, ib = false;
                for (const Polygon& p : A.pieces) ia = ia || pointInPolygon(q, p);
                if (!ia) continue;
                for (const Polygon& p : B.pieces) ib = ib || pointInPolygon(q, p);
                if (ib) ++n;
            }
        return (double)n * c * c;
    };
    {   // T: a partition from the outer wall's axis to the opposite axis, with a door on it.
        Level L;
        Element outer; outer.id = 1; outer.kind = Kind::Line; outer.closed = true; outer.thickness = 0.6;
        outer.pts = { { 0, 0 }, { 10, 0 }, { 10, 8 }, { 0, 8 } };
        Element part; part.id = 2; part.kind = Kind::Line; part.thickness = 0.2; part.pts = { { 5, 0 }, { 5, 8 } };
        Element door; door.id = 3; door.kind = Kind::Opening; door.host = 2; door.along = 4.0; door.width = 1.0;
        L.elements = { outer, part, door };
        const double before = overlap(L.elements[0], L.elements[1]);
        const int n = trimWallJunctions(L);
        const Element& p2 = L.elements[1];
        const double after = overlap(L.elements[0], p2);
        std::printf("  T: overlap %.3f -> %.3f m2 · ends moved %d · partition (%.2f,%.2f)-(%.2f,%.2f) · door along %.2f\n",
                    before, after, n, p2.pts[0].x, p2.pts[0].y, p2.pts[1].x, p2.pts[1].y, L.elements[2].along);
        CHECK(before > 0.1 && after < 0.002, "T: the partition no longer overlaps the outer wall");
        CHECK(near(p2.pts[0].y, 0.3, 1e-6) && near(p2.pts[1].y, 7.7, 1e-6), "T: it ends at the outer wall's inner faces");
        CHECK(near(L.elements[2].along, 3.7, 1e-6), "T: the door stays where it was (its along follows the first point)");
        CHECK(trimWallJunctions(L) == 0, "T: done twice, nothing more moves");
    }
    {   // L: two separate walls meeting at their ends.
        Level L;
        Element a; a.id = 1; a.kind = Kind::Line; a.thickness = 0.4; a.pts = { { 0, 0 }, { 5, 0 } };
        Element b; b.id = 2; b.kind = Kind::Line; b.thickness = 0.2; b.pts = { { 0, 0 }, { 0, 4 } };
        L.elements = { a, b };
        const double before = overlap(L.elements[0], L.elements[1]);
        trimWallJunctions(L);
        const double after = overlap(L.elements[0], L.elements[1]);
        // The outer corner is filled: a point there lies in the walls.
        const Band A = lineBand(L.elements[0], {});
        bool corner = false;
        for (const Polygon& p : A.pieces) corner = corner || pointInPolygon({ -0.08, -0.15 }, p);
        std::printf("  L: overlap %.3f -> %.3f m2 · thick wall from (%.2f,%.2f) · thin wall from (%.2f,%.2f)\n", before, after,
                    L.elements[0].pts[0].x, L.elements[0].pts[0].y, L.elements[1].pts[0].x, L.elements[1].pts[0].y);
        CHECK(before > 0.01 && after < 0.002, "L: the two walls no longer overlap");
        CHECK(corner, "L: the outer corner is filled (the thick wall goes on to the thin one's outer face)");
    }
    {   // X: two partitions crossing; the thinner splits, the door past the crossing goes with its second part.
        Plan p = defaultPlan();
        Level& L = p.levels[0];
        Element a; a.id = p.newId(); a.kind = Kind::Line; a.thickness = 0.4; a.pts = { { 0, 4 }, { 10, 4 } };
        Element b; b.id = p.newId(); b.kind = Kind::Line; b.thickness = 0.2; b.pts = { { 5, 0 }, { 5, 8 } };
        Element door; door.id = p.newId(); door.kind = Kind::Opening; door.host = b.id; door.along = 6.0; door.width = 1.0;
        L.elements = { a, b, door };
        const double before = overlap(L.elements[0], L.elements[1]);
        const int n = splitWallCrossings(p, L);
        double after = 0.0; const Element* second = nullptr;
        for (const Element& e : L.elements) if (e.kind == Kind::Line && e.id != a.id) { after += overlap(L.elements[0], e); if (e.id != b.id) second = &e; }
        const Element* d = p.find(door.id);
        std::printf("  X: overlap %.3f -> %.3f m2 · %d split · first (%.2f..%.2f) · second (%.2f..%.2f) · door on #%u at %.2f\n", before, after, n,
                    p.find(b.id)->pts.front().y, p.find(b.id)->pts.back().y, second ? second->pts.front().y : -1.0, second ? second->pts.back().y : -1.0,
                    d ? d->host : 0u, d ? d->along : -1.0);
        CHECK(n == 1 && before > 0.05 && after < 0.002, "X: the thinner wall is split and nothing overlaps");
        CHECK(second && near(p.find(b.id)->pts.back().y, 3.8, 1e-6) && near(second->pts.front().y, 4.2, 1e-6), "X: each part ends at the other wall's face");
        CHECK(d && second && d->host == second->id && near(d->along, 6.0 - 4.2, 1e-6), "X: the door past the crossing keeps its place on the second part");
        CHECK(splitWallCrossings(p, L) == 0, "X: done twice, nothing more splits");
    }
    {   // Buried: a partition drawn along the outer wall's axis, and a railing inside a double-height wall.
        Plan p = defaultPlan(); p.levels[0].height = 4.0;
        Element outer; outer.id = p.newId(); outer.kind = Kind::Line; outer.closed = true; outer.thickness = 1.0; outer.height = 9.0;
        outer.pts = { { 0, 0 }, { 30, 0 }, { 30, 30 }, { 0, 30 } };
        Element along; along.id = p.newId(); along.kind = Kind::Line; along.thickness = 0.25; along.height = 4.0; along.pts = { { 30, 0 }, { 30, 12 } };
        Element inner; inner.id = p.newId(); inner.kind = Kind::Line; inner.thickness = 0.25; inner.height = 4.0; inner.pts = { { 10, 0.5 }, { 10, 12 } };
        p.levels[0].elements = { outer, along, inner };
        Level up; up.elevation = 4.0; up.height = 4.0;
        Element rail; rail.id = p.newId(); rail.kind = Kind::Line; rail.thickness = 0.2; rail.height = 1.0; rail.pts = { { 0.1, 5 }, { 0.1, 20 } };
        up.elements = { rail };
        p.levels.push_back(up);
        const int n = removeBuriedWalls(p);
        CHECK(n == 2 && !p.find(along.id) && !p.find(rail.id), "buried: the partition along the outer wall and the railing inside it go");
        CHECK(p.find(inner.id) && p.find(outer.id), "buried: a partition that only touches the wall stays");
    }
    {   // Stacked: the ground floor's 8 m outer wall and the upper floor's own outer wall.
        Plan p = defaultPlan();
        p.levels[0].height = 4.0;
        Element w; w.id = p.newId(); w.kind = Kind::Line; w.closed = true; w.thickness = 0.6; w.height = 8.0;
        w.pts = { { 0, 0 }, { 10, 0 }, { 10, 8 }, { 0, 8 } };
        p.levels[0].elements.push_back(w);
        Element door; door.id = p.newId(); door.kind = Kind::Opening; door.host = w.id; door.along = 5; door.width = 1.2; door.height = 2.4;
        Element win; win.id = p.newId(); win.kind = Kind::Opening; win.host = w.id; win.along = 15; win.width = 1.0; win.base = 5.0; win.height = 1.2;
        p.levels[0].elements.push_back(door); p.levels[0].elements.push_back(win);
        Level up; up.name = "Upper floor"; up.elevation = 4.0; up.height = 3.5;
        Element w2 = w; w2.id = p.newId(); w2.height = 3.5;
        up.elements.push_back(w2);
        Element rail; rail.id = p.newId(); rail.kind = Kind::Line; rail.thickness = 0.15; rail.height = 1.0; rail.pts = { { 3, 3 }, { 6, 3 } };
        up.elements.push_back(rail);
        p.levels.push_back(up);
        std::vector<std::string> notes;
        const int n = clipStackedWalls(p, &notes);
        const Element* g = p.find(w.id); const Element* wm = p.find(win.id);
        std::printf("  stacked: %d cut · ground wall %.1f m · window on #%u at %.1f m (level %d)\n", n, g ? g->height : -1.0,
                    wm ? wm->host : 0u, wm ? wm->base : -1.0, p.levelOf(win.id));
        CHECK(n == 1 && g && near(g->height, 4.0), "stacked: the ground wall stops at the upper floor");
        CHECK(wm && wm->host == w2.id && near(wm->base, 1.0) && p.levelOf(win.id) == 1, "stacked: the upper window moves to the upper wall, same place");
        CHECK(p.find(door.id) && p.find(door.id)->host == w.id, "stacked: the door stays below");
        CHECK(clipStackedWalls(p) == 0, "stacked: done twice, nothing more is cut");
        // A double-height hall: only a railing above: not a second wall, nothing is cut.
        Plan q = defaultPlan(); q.levels[0].height = 4.0;
        Element hw = w; hw.id = q.newId(); q.levels[0].elements.push_back(hw);
        Level u2; u2.elevation = 4.0; u2.height = 3.5;
        Element r2 = rail; r2.id = q.newId(); r2.pts = { { 0, 2 }, { 0, 6 } }; u2.elements.push_back(r2);
        q.levels.push_back(u2);
        CHECK(clipStackedWalls(q) == 0, "stacked: a railing on a double-height wall does not cut it");
    }
}

// ── THE REAL PLANS (Survival's Vaeloth): what Andoni sees in the editor and in the game (12-12) ─────────────────────
// "objetos de las casas como paredes, techos, etc. que se sobreponen, y eso lo he visto también en los planos; la
// pared no se corta antes de ponerse; hay paredes que faltan; mesas, sillas, bancos, el escenario". Measured on the
// plans themselves, in 2D (the bands the editor draws) and in 3D (the same bands with their heights and levels, which
// is what the game builds). `HARUKA_PLANS_DIR` = the folder (default: ../Survival/docs/mundo/vaeloth from the repo).
namespace realplans {
struct Wall { const Element* e; int level; double z0, z1; Band band; Vec2 lo, hi; };
static void bbox(const std::vector<Polygon>& ps, Vec2& lo, Vec2& hi) {
    lo = { 1e30, 1e30 }; hi = { -1e30, -1e30 };
    for (const Polygon& p : ps) for (const Vec2& v : p) {
        lo.x = std::min(lo.x, v.x); lo.y = std::min(lo.y, v.y); hi.x = std::max(hi.x, v.x); hi.y = std::max(hi.y, v.y);
    }
}
static bool inBand(const Band& b, const Vec2& p) {
    for (const Polygon& poly : b.pieces) if (pointInPolygon(p, poly)) return true;
    return false;
}
/// Overlap area of two bands (m²), sampled on a `cell` grid over their common box.
static double overlapArea(const Wall& a, const Wall& b, double cell) {
    const double x0 = std::max(a.lo.x, b.lo.x), y0 = std::max(a.lo.y, b.lo.y), x1 = std::min(a.hi.x, b.hi.x), y1 = std::min(a.hi.y, b.hi.y);
    if (x1 <= x0 || y1 <= y0) return 0.0;
    size_t n = 0;
    for (double y = y0 + 0.5 * cell; y < y1; y += cell)
        for (double x = x0 + 0.5 * cell; x < x1; x += cell)
            if (inBand(a.band, { x, y }) && inBand(b.band, { x, y })) ++n;
    return (double)n * cell * cell;
}
static std::string label(const Element& e) { return e.name.empty() ? "#" + std::to_string(e.id) : e.name + " #" + std::to_string(e.id); }
} // namespace realplans

static void testRealPlans() {
    using namespace realplans;
    std::string dir;
    if (const char* d = std::getenv("HARUKA_PLANS_DIR")) dir = d;
    else for (const char* c : { "../Survival/docs/mundo/vaeloth", "../../Survival/docs/mundo/vaeloth", "../../../Survival/docs/mundo/vaeloth" })
        if (std::filesystem::exists(c)) { dir = c; break; }
    if (dir.empty() || !std::filesystem::exists(dir)) { std::printf("  (real plans: no folder; HARUKA_PLANS_DIR)\n"); return; }
    std::printf("-- the real plans (%s)\n", dir.c_str());
    auto load = [](const std::string& path, Plan& p) {
        std::ifstream f(path); std::string txt((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        return fromJson(txt, p);
    };
    int wallPairs2D = 0, wallPairs3D = 0, notCut = 0, roomsNoFurniture = 0, roomsNoCeiling = 0, roomsBackCeiling = 0; double uncoveredM = 0.0;
    std::vector<std::string> files;
    for (const auto& de : std::filesystem::directory_iterator(dir))
        if (de.path().extension() == ".plan") files.push_back(de.path().string());
    std::sort(files.begin(), files.end());
    for (const std::string& path : files) {
        Plan p;
        if (!load(path, p)) { std::printf("  %s: does not read\n", path.c_str()); continue; }
        const std::string name = std::filesystem::path(path).stem().string();
        if (p.roof.empty()) continue;   // the island, the capital: maps, not buildings (the capital is measured below)
        // The walls of every plan level, with their absolute heights (what the 3D builds).
        std::vector<Wall> walls;
        for (int li = 0; li < (int)p.levels.size(); ++li) {
            const Level& L = p.levels[li];
            if (L.isView()) continue;
            for (const Element& e : L.elements) {
                if (e.kind != Kind::Line || e.thickness <= 0.0 || e.pts.size() < 2) continue;
                std::vector<const Element*> ops;
                for (const Element& o : L.elements) if (o.kind == Kind::Opening && o.host == e.id) ops.push_back(&o);
                Wall w{ &e, li, L.elevation + e.base, L.elevation + e.base + (e.height > 0.0 ? e.height : L.height), lineBand(e, ops), {}, {} };
                bbox(w.band.pieces, w.lo, w.hi);
                walls.push_back(std::move(w));
            }
        }
        // (1) WALLS ON TOP OF WALLS. 2D: two walls of the same level whose bands overlap (more than a mitre's rounding).
        // 3D: any two walls (any levels) whose bands overlap AND whose heights overlap: two solids in the same place.
        int p2 = 0, p3 = 0, nc = 0; double worst = 0.0; std::string worstTxt;
        for (size_t i = 0; i < walls.size(); ++i)
            for (size_t j = i + 1; j < walls.size(); ++j) {
                const Wall &a = walls[i], &b = walls[j];
                const double zOv = std::min(a.z1, b.z1) - std::max(a.z0, b.z0);
                if (a.level != b.level && zOv <= 0.01) continue;
                // 0.05 m2: below it is the WEDGE of an oblique junction (a wall's end is square to its own axis and
                // cannot sit flush on a face at an angle: a 1.4 m row meeting a diagonal aisle leaves ~0.02 m2), not
                // two walls in one place.
                const double A = overlapArea(a, b, 0.025);
                if (A < 0.05) continue;
                if (a.level == b.level) ++p2;
                if (zOv > 0.01) ++p3;
                // NOT CUT: one wall ends INSIDE the other's band (a T or an L met at the axis instead of at the face).
                auto endsIn = [](const Wall& w, const Wall& host) {
                    const Element& e = *w.e;
                    return !e.closed && (inBand(host.band, e.pts.front()) || inBand(host.band, e.pts.back()));
                };
                if (a.level == b.level && (endsIn(a, b) || endsIn(b, a))) ++nc;
                if (std::getenv("HARUKA_PLANS_VERBOSE"))
                    std::printf("      %s: %s L%d [%.1f-%.1f] th %.2f %s / %s L%d [%.1f-%.1f] th %.2f %s: %.2f m2%s\n", name.c_str(),
                                label(*a.e).c_str(), a.level, a.z0, a.z1, a.e->thickness, a.e->closed ? "closed" : "open",
                                label(*b.e).c_str(), b.level, b.z0, b.z1, b.e->thickness, b.e->closed ? "closed" : "open", A,
                                (a.level == b.level && (endsIn(a, b) || endsIn(b, a))) ? " (end inside)" : "");
                const double vol = A * std::max(zOv, 0.0);
                if (vol > worst) {
                    worst = vol;
                    char buf[256];
                    std::snprintf(buf, sizeof buf, "%s (level %d) / %s (level %d): %.2f m2 x %.1f m", label(*a.e).c_str(), a.level,
                                  label(*b.e).c_str(), b.level, A, zOv);
                    worstTxt = buf;
                }
            }
        // (2) ROOMS WITHOUT WALLS: the edges of each room (an outline with a material) that no wall of its level covers
        // (the wall's band before its openings: a door is a wall with a hole). A courtyard (data roof = open) too:
        // something closes it.
        double unc = 0.0; int rooms = 0, empty = 0; std::string emptyTxt;
        for (int li = 0; li < (int)p.levels.size(); ++li) {
            const Level& L = p.levels[li];
            if (L.isView()) continue;
            std::vector<Band> solid;
            for (const Element& e : L.elements) if (e.kind == Kind::Line && e.thickness > 0.0 && e.pts.size() >= 2) solid.push_back(lineBand(e, {}));
            for (const Element& r : L.elements) {
                if (r.kind != Kind::Outline || r.material.empty() || r.pts.size() < 3) continue;
                ++rooms;
                for (size_t k = 0; k < r.pts.size(); ++k) {
                    const Vec2 a = r.pts[k], b = r.pts[(k + 1) % r.pts.size()];
                    const double len = std::hypot(b.x - a.x, b.y - a.y);
                    const int n = std::max(1, (int)(len / 0.25));
                    for (int s = 0; s < n; ++s) {
                        const double t = (s + 0.5) / n;
                        const Vec2 q{ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t };
                        // A room drawn to the wall's FACE puts its edge exactly on the band's border: 5 cm either way.
                        const Vec2 nrm{ -(b.y - a.y) / std::max(len, 1e-9), (b.x - a.x) / std::max(len, 1e-9) };
                        bool cov = false;
                        for (const Band& bd : solid)
                            if (inBand(bd, q) || inBand(bd, { q.x + 0.05 * nrm.x, q.y + 0.05 * nrm.y }) || inBand(bd, { q.x - 0.05 * nrm.x, q.y - 0.05 * nrm.y })) { cov = true; break; }
                        if (!cov) unc += len / n;
                    }
                }
                // (3) FURNITURE: a room of more than 6 m² with nothing placed in it (a point or a reference inside).
                if (std::abs(polygonArea(r.pts)) > 6.0) {
                    bool any = false;
                    for (const Element& o : L.elements)
                        if ((o.kind == Kind::Point || o.kind == Kind::Ref) && !o.pts.empty() && pointInPolygon(o.pts[0], r.pts)) { any = true; break; }
                    if (!any) { ++empty; if (emptyTxt.size() < 120) emptyTxt += (emptyTxt.empty() ? "" : ", ") + label(r); }
                }
            }
        }
        // (5) THE CEILING SEEN FROM INSIDE. Andoni (12-12): "techos que falta". From 3x3 points of every room, 1.7 m over its
        // floor, a vertical ray against the mesh the export builds: nothing above (not a courtyard, data roof = open) =
        // NO CEILING; the first face above not facing DOWN = a ceiling the game does not draw from inside (models are
        // drawn with back faces culled, ScenePass).
        int noCeil = 0, backCeil = 0; std::string ceilTxt;
        {
            MeshOptions mo; mo.laid = false;
            std::map<std::string, std::unique_ptr<Plan>> refCache;   // the referenced plans (domes, stairs...): as the export
            mo.baseDir = std::filesystem::path(path).parent_path().string();
            mo.planKey = path;
            mo.resolver = [&](const std::string& a) -> const Plan* {
                auto it = refCache.find(a);
                if (it != refCache.end()) return it->second.get();
                auto q = std::make_unique<Plan>();
                if (!load(a, *q)) q.reset();
                return (refCache[a] = std::move(q)).get();
            };
            const Mesh mesh = planMesh(p, mo);
            for (int li = 0; li < (int)p.levels.size(); ++li) {
                const Level& L = p.levels[li];
                if (L.isView()) continue;
                for (const Element& r : L.elements) {
                    if (r.kind != Kind::Outline || r.material.empty() || r.pts.size() < 3 || r.height > 0.0) continue;
                    if (auto it = r.data.find("roof"); it != r.data.end() && it->second == "open") continue;
                    Vec2 lo{ 1e30, 1e30 }, hi{ -1e30, -1e30 };
                    for (const Vec2& v : r.pts) { lo.x = std::min(lo.x, v.x); lo.y = std::min(lo.y, v.y); hi.x = std::max(hi.x, v.x); hi.y = std::max(hi.y, v.y); }
                    const double z0 = L.elevation + r.base + 1.7;
                    {   // under a COURTYARD (a void on a higher level not marked closed): open on purpose, not counted
                        Vec2 at{};   // the point the roof rule tests (plan_mesh roomPoint): centre, else a fan triangle's
                        for (const Vec2& v : r.pts) at += v;
                        at = at / (double)r.pts.size();
                        for (size_t i = 1; !pointInPolygon(at, r.pts) && i + 1 < r.pts.size(); ++i) {
                            const Vec2 t = (r.pts[0] + r.pts[i] + r.pts[i + 1]) / 3.0;
                            if (pointInPolygon(t, r.pts)) at = t;
                        }
                        bool court = false;
                        for (const Level& U : p.levels) {
                            if (U.isView() || U.elevation <= L.elevation) continue;
                            for (const Element& o : U.elements) {
                                if (o.kind != Kind::Outline || !o.material.empty() || o.height > 0.0 || o.pts.size() < 3 || !pointInPolygon(at, o.pts)) continue;
                                auto it = o.data.find("roof");
                                if (it == o.data.end() || it->second != "closed") court = true;
                            }
                        }
                        if (court) continue;
                    }
                    // A sample inside (or touching) a wall would see the wall's own top: skip within half its thickness + 5 cm.
                    auto inAWall = [&](const Vec2& q) {
                        for (const Element& w : L.elements) {
                            if (w.kind != Kind::Line || w.thickness <= 0.0 || w.pts.size() < 2) continue;
                            const size_t ns = w.closed ? w.pts.size() : w.pts.size() - 1;
                            for (size_t k = 0; k < ns; ++k) {
                                const Vec2 a = w.pts[k], b = w.pts[(k + 1) % w.pts.size()];
                                const double dx = b.x - a.x, dy = b.y - a.y, l2 = dx * dx + dy * dy;
                                const double t = l2 > 0.0 ? std::clamp(((q.x - a.x) * dx + (q.y - a.y) * dy) / l2, 0.0, 1.0) : 0.0;
                                if (std::hypot(q.x - a.x - t * dx, q.y - a.y - t * dy) <= 0.5 * w.thickness + 0.05) return true;
                            }
                        }
                        return false;
                    };
                    bool sky = false, back = false;
                    for (int gy = 0; gy < 3; ++gy) for (int gx = 0; gx < 3; ++gx) {
                        const Vec2 q{ lo.x + (hi.x - lo.x) * (0.2 + 0.3 * gx), lo.y + (hi.y - lo.y) * (0.2 + 0.3 * gy) };
                        if (!pointInPolygon(q, r.pts)) continue;
                        if (inAWall(q)) continue;
                        double best = 1e30, bestNz = 0.0; std::string bestKey;
                        for (const MeshPart& part : mesh.parts)
                            for (size_t t = 0; t + 2 < part.idx.size(); t += 3) {
                                const Vec3 &A = part.pos[part.idx[t]], &B = part.pos[part.idx[t + 1]], &C = part.pos[part.idx[t + 2]];
                                const double d = (B.x - A.x) * (C.y - A.y) - (B.y - A.y) * (C.x - A.x);   // 2D area: 0 = vertical face
                                if (std::abs(d) < 1e-9) continue;
                                const double u = ((B.x - q.x) * (C.y - q.y) - (B.y - q.y) * (C.x - q.x)) / d;
                                const double v = ((C.x - q.x) * (A.y - q.y) - (C.y - q.y) * (A.x - q.x)) / d;
                                const double w = 1.0 - u - v;
                                if (u < -1e-9 || v < -1e-9 || w < -1e-9) continue;   // a point ON a diagonal counts (both halves)
                                const double z = u * A.z + v * B.z + w * C.z;
                                if (z <= z0 || z >= best) continue;
                                best = z; bestNz = d; bestKey = part.key;   // winding seen from above: > 0 = the front faces UP
                            }
                        if (best >= 1e30) sky = true; else if (bestNz > 0.0) back = true;
                        if (std::getenv("HARUKA_PLANS_VERBOSE") && (best >= 1e30 || bestNz > 0.0))
                            std::printf("      %s %s at (%.1f, %.1f) z %.1f: %s %s z %.2f\n", name.c_str(), label(r).c_str(), q.x, q.y, z0,
                                        best >= 1e30 ? "SKY" : "BACK", bestKey.c_str(), best >= 1e30 ? 0.0 : best);
                    }
                    if (sky) ++noCeil; else if (back) ++backCeil;
                    if ((sky || back) && ceilTxt.size() < 160) ceilTxt += (ceilTxt.empty() ? "" : ", ") + label(r) + (sky ? " (sky)" : " (back)");
                }
            }
        }
        std::printf("  %-16s walls %3zu · overlapping pairs 2D %2d · 3D %2d (not cut at a junction %d) · worst %s · room edges without wall %.0f m · rooms %d, empty %d (%s)\n",
                    name.c_str(), walls.size(), p2, p3, nc, worstTxt.empty() ? "-" : worstTxt.c_str(), unc, rooms, empty, emptyTxt.c_str());
        std::printf("  %-16s ceilings: %d rooms see the sky, %d a face that does not face down (%s)\n", "", noCeil, backCeil, ceilTxt.c_str());
        wallPairs2D += p2; wallPairs3D += p3; notCut += nc; uncoveredM += unc; roomsNoFurniture += empty;
        roomsNoCeiling += noCeil; roomsBackCeiling += backCeil;
    }
    // (4) THE CAPITAL: buildings placed on top of each other (their footprints: the saved extent, turned and scaled).
    int capOverlaps = 0, capRefs = 0; double capWorst = 0.0;
    {
        Plan cap;
        if (load(dir + "/capital.plan", cap)) {
            struct Fp { Vec2 c, ax, ay; double hx, hy; Vec2 lo, hi; };
            std::vector<Fp> fps;
            for (const Level& L : cap.levels)
                for (const Element& e : L.elements) {
                    if (e.kind != Kind::Ref || e.pts.empty()) continue;
                    const double s = e.scale > 0.0 ? e.scale : 1.0, r = e.rotation * 3.14159265358979 / 180.0;
                    Fp f;
                    const Vec2 mid{ 0.5 * (e.extentLo.x + e.extentHi.x) * s, 0.5 * (e.extentLo.y + e.extentHi.y) * s };
                    f.ax = { std::cos(r), std::sin(r) }; f.ay = { -std::sin(r), std::cos(r) };
                    f.c = { e.pts[0].x + f.ax.x * mid.x + f.ay.x * mid.y, e.pts[0].y + f.ax.y * mid.x + f.ay.y * mid.y };
                    f.hx = 0.5 * (e.extentHi.x - e.extentLo.x) * s; f.hy = 0.5 * (e.extentHi.y - e.extentLo.y) * s;
                    const double ex = std::abs(f.ax.x) * f.hx + std::abs(f.ay.x) * f.hy, ey = std::abs(f.ax.y) * f.hx + std::abs(f.ay.y) * f.hy;
                    f.lo = { f.c.x - ex, f.c.y - ey }; f.hi = { f.c.x + ex, f.c.y + ey };
                    if (f.hx > 0.0 && f.hy > 0.0) fps.push_back(f);
                }
            capRefs = (int)fps.size();
            auto inside = [](const Fp& f, const Vec2& q) {
                const double dx = q.x - f.c.x, dy = q.y - f.c.y;
                return std::abs(dx * f.ax.x + dy * f.ax.y) < f.hx && std::abs(dx * f.ay.x + dy * f.ay.y) < f.hy;
            };
            // Sweep by x (thousands of houses).
            std::vector<size_t> ord(fps.size());
            for (size_t i = 0; i < ord.size(); ++i) ord[i] = i;
            std::sort(ord.begin(), ord.end(), [&](size_t a, size_t b) { return fps[a].lo.x < fps[b].lo.x; });
            for (size_t ii = 0; ii < ord.size(); ++ii) {
                const Fp& a = fps[ord[ii]];
                for (size_t jj = ii + 1; jj < ord.size() && fps[ord[jj]].lo.x < a.hi.x; ++jj) {
                    const Fp& b = fps[ord[jj]];
                    if (b.lo.y >= a.hi.y || b.hi.y <= a.lo.y) continue;
                    const double x0 = std::max(a.lo.x, b.lo.x), x1 = std::min(a.hi.x, b.hi.x), y0 = std::max(a.lo.y, b.lo.y), y1 = std::min(a.hi.y, b.hi.y);
                    const double cell = 0.5; size_t n = 0;
                    for (double y = y0 + 0.5 * cell; y < y1; y += cell)
                        for (double x = x0 + 0.5 * cell; x < x1; x += cell)
                            if (inside(a, { x, y }) && inside(b, { x, y })) ++n;
                    const double A = (double)n * cell * cell;
                    if (A > 1.0) { ++capOverlaps; capWorst = std::max(capWorst, A); }
                }
            }
        }
    }
    std::printf("  CAPITAL: %d buildings placed · %d pairs on top of each other (> 1 m2, worst %.0f m2)\n", capRefs, capOverlaps, capWorst);
    std::printf("  TOTAL: wall pairs overlapping 2D %d · 3D %d · not cut at a junction %d · room edges without wall %.0f m · rooms without furniture %d\n",
                wallPairs2D, wallPairs3D, notCut, uncoveredM, roomsNoFurniture);
    CHECK(wallPairs2D == 0, "real plans: no two walls of a level overlap in 2D");
    CHECK(wallPairs3D == 0, "real plans: no two walls overlap in 3D (levels and heights included)");
    CHECK(notCut == 0, "real plans: a wall that meets another ends at its face, not inside it");
    CHECK(uncoveredM < 1.0, "real plans: every room is closed by walls (doors are holes in walls)");
    CHECK(roomsNoFurniture == 0, "real plans: every room has its furniture");
    CHECK(capOverlaps == 0, "the capital: no building placed on top of another");
    std::printf("  CEILINGS: %d rooms see the sky · %d rooms see a ceiling face that does not face down\n", roomsNoCeiling, roomsBackCeiling);
    CHECK(roomsNoCeiling == 0, "real plans: every room that is not a courtyard has something over it");
    CHECK(roomsBackCeiling == 0, "real plans: the ceiling of every room faces DOWN (drawn from inside with back faces culled)");
}


// ── ROADS (13-12): the layout the plan draws and the game lays ──────────────────────────────────────────────────────
static Plan roadPlan() {
    Plan p;
    p.materials = defaultMaterials();
    Material flag; flag.id = "flagstone"; flag.name = "Flagstones"; flag.color = 0xB8AC94;
    flag.unit.len = 3.0; flag.unit.height = 1.0; flag.unit.joint = 0.01;
    Material sett; sett.id = "setts"; sett.name = "Setts"; sett.color = 0xA09888;
    sett.unit.len = 0.6; sett.unit.height = 0.4; sett.unit.joint = 0.01;
    p.materials.push_back(flag); p.materials.push_back(sett);
    p.levels.resize(1);
    return p;
}

static void testRoads() {
    // 1) A ring road drawn as a 32-gon is a CIRCLE: every point at the inscribed radius, turns of at most 2°.
    {
        std::vector<Vec2> ring;
        const double R = 490.0, kPi = 3.14159265358979323846;
        for (int i = 0; i < 32; ++i) ring.push_back({ R * std::cos(2 * kPi * i / 32), R * std::sin(2 * kPi * i / 32) });
        const std::vector<Vec2> ax = filletAxis(ring, true, 0.0, 2.0, 2.0);
        const double Ri = R * std::cos(kPi / 32);
        double worst = 0.0, worstTurn = 0.0, worstStep = 0.0;
        for (size_t i = 0; i < ax.size(); ++i) {
            worst = std::max(worst, std::abs(length(ax[i]) - Ri));
            if (i + 2 < ax.size()) {
                const Vec2 a = normalize(ax[i + 1] - ax[i]), b = normalize(ax[i + 2] - ax[i + 1]);
                worstTurn = std::max(worstTurn, std::abs(std::atan2(cross(a, b), dot(a, b))) * 180.0 / kPi);
            }
            if (i + 1 < ax.size()) worstStep = std::max(worstStep, length(ax[i + 1] - ax[i]));
        }
        std::printf("  road ring: %zu points · off the circle %.3f m · turn %.2f° · step %.2f m\n", ax.size(), worst, worstTurn, worstStep);
        CHECK(worst < 0.01, "a ring of straight runs becomes its circle (corners turned)");
        CHECK(worstTurn <= 2.01 && worstStep <= 2.001, "the axis turns at most 2° and steps at most 2 m");
        CHECK(length(ax.front() - ax.back()) < 1e-9, "a closed road ends where it starts");
    }
    // 2) A CROSSING: an avenue (18 m) and a street (12 m) across it, plus a street with a bend. The street's pieces are
    //    cut by the avenue's band; no point of the ground lies under two stones; the bend opens no gap.
    Plan p = roadPlan();
    Element av; av.id = 1; av.kind = Kind::Line; av.pts = { { -60, 0 }, { 60, 0 } }; av.thickness = 18; av.material = "flagstone";
    av.data["road"] = "principal"; av.data["edge"] = "setts";
    Element st; st.id = 2; st.kind = Kind::Line; st.pts = { { 0, -50 }, { 0, 50 } }; st.thickness = 12; st.material = "flagstone";
    st.data["road"] = "urbana"; st.data["edge"] = "setts";
    Element bend; bend.id = 3; bend.kind = Kind::Line; bend.pts = { { 30, 20 }, { 30, 60 }, { 70, 60 } }; bend.thickness = 12;
    bend.material = "flagstone"; bend.data["road"] = "urbana"; bend.data["radius"] = "20";
    p.levels[0].elements = { st, av, bend };
    const std::vector<RoadLayout> roads = layoutRoads(p, p.levels[0]);
    CHECK(roads.size() == 3 && roads[0].id == 1, "roads laid widest first");
    if (roads.size() != 3) return;
    // The outlines of every STONE (not the bed) in plan coordinates.
    struct Poly { std::vector<Vec2> pts; size_t road; Vec2 lo, hi; };
    std::vector<Poly> stones;
    size_t cut = 0, bed = 0;
    for (size_t ri = 0; ri < roads.size(); ++ri)
        for (const RoadPiece& pc : roads[ri].pieces) {
            if (!pc.rect) ++cut;
            if (pc.mat == 0) { ++bed; continue; }
            Poly q; q.pts = roads[ri].outline(pc); q.road = ri;
            q.lo = q.hi = q.pts[0];
            for (const Vec2& v : q.pts) { q.lo.x = std::min(q.lo.x, v.x); q.lo.y = std::min(q.lo.y, v.y); q.hi.x = std::max(q.hi.x, v.x); q.hi.y = std::max(q.hi.y, v.y); }
            stones.push_back(std::move(q));
        }
    std::printf("  roads: %zu stones · %zu bed pieces · %zu cut\n", stones.size(), bed, cut);
    CHECK(cut > 0, "the street's pieces are cut at the avenue");
    // The street's stones never enter the avenue's FIELD (beyond a centimetre). Its own field does run on over the
    // avenue's kerb (1.2 m) where it enters: the kerb opens there (13-12, testRoadJunctions).
    bool inside = false;
    for (const Poly& q : stones)
        if (roads[q.road].id == 2)
            for (const Vec2& v : q.pts) if (std::abs(v.y) < 9.0 - 1.2 - 0.01 && std::abs(v.x) < 60.0) inside = true;
    CHECK(!inside, "no stone of the street lies in the avenue's field");
    // Sample the ground: under at most one stone anywhere; the bend's band is covered (stones + joints) with no gap.
    auto contains = [](const std::vector<Vec2>& poly, const Vec2& v) {
        bool in = false;
        for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++)
            if (((poly[i].y > v.y) != (poly[j].y > v.y)) && (v.x < (poly[j].x - poly[i].x) * (v.y - poly[i].y) / (poly[j].y - poly[i].y) + poly[i].x)) in = !in;
        return in;
    };
    int twice = 0, samples = 0, bendCovered = 0, bendSamples = 0;
    for (double x = -59.73; x < 75; x += 0.37)
        for (double y = -49.71; y < 65; y += 0.41) {
            const Vec2 v{ x, y };
            int n = 0;
            for (const Poly& q : stones)
                if (v.x >= q.lo.x && v.x <= q.hi.x && v.y >= q.lo.y && v.y <= q.hi.y && contains(q.pts, v)) ++n;
            ++samples;
            if (n > 1) ++twice;
            // Inside the bend's band (well inside: 1 m from its sides, away from its ends)?
            const RoadLayout& b = roads[2];
            double best = 1e9, sBest = 0;
            for (size_t i = 0; i + 1 < b.axis.size(); ++i) {
                double t = 0; const double d = distToSegment(v, b.axis[i], b.axis[i + 1], &t);
                if (d < best) { best = d; sBest = b.S[i] + t * (b.S[i + 1] - b.S[i]); }
            }
            if (best < 0.5 * b.width - 1.0 && sBest > 1.0 && sBest < b.length() - 1.0) { ++bendSamples; if (n == 1) ++bendCovered; }
        }
    const double cover = bendSamples ? (double)bendCovered / bendSamples : 0.0;
    std::printf("  roads: %d of %d samples under two stones · bend covered %.1f %% (%d samples)\n", twice, samples, 100.0 * cover, bendSamples);
    CHECK(twice == 0, "no two stones overlap (curves, crossings)");
    CHECK(bendSamples > 500 && cover > 0.97, "the bend is paved without gaps (only the joints show)");
    // 3) The file the game reads.
    const std::string f = (std::filesystem::temp_directory_path() / "haruka_road_test.hpp").string();
    CHECK(writeRoadPieces(roads[1], 1.0, f), "the road's pieces are written");
    const auto sz = std::filesystem::file_size(f);
    size_t want = 20 + 4 * roads[1].S.size() + 24 * roads[1].mats.size();
    for (const RoadPiece& pc : roads[1].pieces) want += 4 + (pc.rect ? 16 : 8 * pc.poly.size());
    if (!roads[1].ground.empty()) { want += 4; for (const auto& g : roads[1].ground) want += 4 + 8 * g.size(); }   // version 2
    CHECK(sz == want, "path-pieces file: header, path, materials, pieces (and its junction ground)");
    std::filesystem::remove(f);
}

// ROAD JUNCTIONS, CORNER RADII, ROUNDABOUTS (13-12, Andoni: "quiero poder modificar fácilmente el ancho y la curvatura además
// de rotondas e intersecciones"). Measured on the stones the game lays (`outline` of every piece, plan coordinates):
//   · a T (a street ending on an avenue) gives 2 curb returns, an X (crossing it) 4, where the field edges meet, of the
//     street's `junctionRadius`; the corner's field is paved up to the arc, the arc's kerb is there, inside it nothing;
//   · the avenue's kerb OPENS where the street enters (the street's field runs on) and stays on the far side;
//   · no two stones overlap anywhere; each corner is ground for the game (HPP version 2);
//   · a point's own radius turns that corner with it (default: as round as its segments allow);
//   · a roundabout's ring is its circle, laid before wider roads, and the roads that reach it meet it in corners.
static bool inPoly(const std::vector<Vec2>& poly, const Vec2& v) {
    bool in = false;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++)
        if (((poly[i].y > v.y) != (poly[j].y > v.y)) && (v.x < (poly[j].x - poly[i].x) * (v.y - poly[i].y) / (poly[j].y - poly[i].y) + poly[i].x)) in = !in;
    return in;
}
struct StoneSet {
    struct Poly { std::vector<Vec2> pts; size_t road; uint8_t mat; Vec2 lo, hi; };
    std::vector<Poly> stones;
    explicit StoneSet(const std::vector<RoadLayout>& roads) {
        for (size_t ri = 0; ri < roads.size(); ++ri)
            for (const RoadPiece& pc : roads[ri].pieces) {
                if (pc.mat == 0) continue;
                Poly q; q.pts = roads[ri].outline(pc); q.road = ri; q.mat = pc.mat;
                q.lo = q.hi = q.pts[0];
                for (const Vec2& v : q.pts) { q.lo.x = std::min(q.lo.x, v.x); q.lo.y = std::min(q.lo.y, v.y); q.hi.x = std::max(q.hi.x, v.x); q.hi.y = std::max(q.hi.y, v.y); }
                stones.push_back(std::move(q));
            }
    }
    // The stones over v (road, mat).
    std::vector<std::pair<size_t, uint8_t>> at(const Vec2& v) const {
        std::vector<std::pair<size_t, uint8_t>> out;
        for (const Poly& q : stones)
            if (v.x >= q.lo.x && v.x <= q.hi.x && v.y >= q.lo.y && v.y <= q.hi.y && inPoly(q.pts, v)) out.push_back({ q.road, q.mat });
        return out;
    }
};

static void testRoadJunctions() {
    Plan p = roadPlan();
    // Avenue 18 m (kerb 1.2: field edge at 7.8), a street 12 m ending ON it (T, kerb: field edge 4.8, return radius 6) and
    // a lane 10 m crossing it without kerb (X, radius 5).
    Element av; av.id = 1; av.kind = Kind::Line; av.pts = { { -80, 0 }, { 80, 0 } }; av.thickness = 18; av.material = "flagstone";
    av.data["road"] = "principal"; av.data["edge"] = "setts";
    Element st; st.id = 2; st.kind = Kind::Line; st.pts = { { 0, -60 }, { 0, 0 } }; st.thickness = 12; st.material = "flagstone";
    st.data["road"] = "urbana"; st.data["edge"] = "setts";
    Element ln; ln.id = 3; ln.kind = Kind::Line; ln.pts = { { 45, -50 }, { 45, 50 } }; ln.thickness = 10; ln.material = "flagstone";
    ln.data["road"] = "general"; ln.data["junctionRadius"] = "5";
    p.levels[0].elements = { st, av, ln };
    const std::vector<RoadLayout> roads = layoutRoads(p, p.levels[0]);
    CHECK(roads.size() == 3 && roads[0].id == 1, "junctions: the avenue is laid first");
    if (roads.size() != 3) return;
    const std::vector<RoadJunctionCorner> js = roadJunctions(roads);
    int tCorners = 0, xCorners = 0;
    double worstQ = 0.0;
    for (const RoadJunctionCorner& j : js) {
        if (roads[j.minor].id == 2) {
            ++tCorners;
            worstQ = std::max(worstQ, length(j.Q - Vec2{ j.Q.x > 0 ? 4.8 : -4.8, -7.8 }));
            worstQ = std::max(worstQ, std::abs(j.radius - 6.0));
        }
        if (roads[j.minor].id == 3) ++xCorners;
    }
    std::printf("  junctions: T %d corners · X %d corners · |Q - expected|, |R - 6| max %.4f m\n", tCorners, xCorners, worstQ);
    CHECK(tCorners == 2, "a street ending on an avenue: two curb returns");
    CHECK(xCorners == 4, "a lane crossing it: four");
    CHECK(worstQ < 1e-3, "the returns start where the field edges cross, of the street's radius");

    const StoneSet S(roads);
    // No two stones overlap; the T's corners: paved field up to the arc, its kerb on the arc, nothing inside.
    int twice = 0, samples = 0;
    for (double x = -59.7; x < 60; x += 0.29)
        for (double y = -40.3; y < 20; y += 0.31) { ++samples; if (S.at({ x, y }).size() > 1) ++twice; }
    int fieldIn = 0, fieldCov = 0, kerbIn = 0, kerbCov = 0, holeIn = 0, holeHit = 0;
    for (const RoadJunctionCorner& j : js) {
        if (roads[j.minor].id != 2) continue;
        const std::vector<Vec2> fieldPoly = junctionField(j);
        for (double x = j.Q.x - 12; x < j.Q.x + 12; x += 0.13)
            for (double y = j.Q.y - 12; y < j.Q.y + 12; y += 0.17) {
                const Vec2 v{ x, y };
                const double dc = length(v - j.C);
                const bool inQuad = inPoly({ j.Q, j.T1, j.C, j.T2 }, v);
                if (!inQuad) continue;
                const auto at = S.at(v);
                if (dc > j.radius + 0.05 && inPoly(fieldPoly, v)) { ++fieldIn; if (at.size() == 1) ++fieldCov; }
                else if (dc < j.radius - 0.1 && dc > j.radius - j.kerb + 0.1) { ++kerbIn; if (at.size() == 1 && at[0].second >= 2) ++kerbCov; }
                else if (dc < j.radius - j.kerb - 0.1) { ++holeIn; if (!at.empty()) ++holeHit; }
            }
    }
    // The avenue's kerb at the street's mouth (|x| < 4.5, between its field edge and its side) is gone: the street's
    // field is there. On the far side (y > 7.8) it stays.
    int mouth = 0, mouthAvKerb = 0, mouthStreetField = 0, far = 0, farKerb = 0;
    for (double x = -4.4; x < 4.4; x += 0.11)
        for (double y = -8.95; y < -7.85; y += 0.07) {
            ++mouth;
            for (const auto& [ri, m] : S.at({ x, y })) {
                if (roads[ri].id == 1 && m == 2) ++mouthAvKerb;
                if (roads[ri].id == 2 && m == 1) ++mouthStreetField;
            }
        }
    for (double x = -4.4; x < 4.4; x += 0.11)
        for (double y = 7.85; y < 8.95; y += 0.07) { ++far; for (const auto& [ri, m] : S.at({ x, y })) if (roads[ri].id == 1 && m == 2) ++farKerb; }
    std::printf("  junctions: %d/%d samples under two stones · corner field %.1f %% of %d · arc kerb %.1f %% · inside the arc %d of %d hit\n",
                twice, samples, fieldIn ? 100.0 * fieldCov / fieldIn : 0.0, fieldIn, kerbIn ? 100.0 * kerbCov / kerbIn : 0.0, holeHit, holeIn);
    std::printf("  junctions: mouth: avenue kerb %d · street field %d of %d · far side kerb %d of %d\n", mouthAvKerb, mouthStreetField, mouth, farKerb, far);
    CHECK(twice == 0, "no two stones overlap at the junctions");
    CHECK(fieldIn > 500 && fieldCov > 0.95 * fieldIn, "each corner is paved up to its arc (only joints show)");
    CHECK(kerbIn > 100 && kerbCov > 0.9 * kerbIn, "the kerb follows the arc");
    CHECK(holeIn > 100 && holeHit == 0, "inside the arc nothing is laid (the corner of the block)");
    CHECK(mouthAvKerb == 0 && mouthStreetField > 0.9 * mouth, "the avenue's kerb opens where the street enters; the street's field runs on");
    CHECK(farKerb > 0.9 * far, "the avenue's kerb stays on the far side");
    // Ground to level: one quadrilateral per corner, in the minor's file (version 2).
    size_t gT = 0, gX = 0;
    for (const RoadLayout& r : roads) { if (r.id == 2) gT = r.ground.size(); if (r.id == 3) gX = r.ground.size(); }
    CHECK(gT == 2 && gX == 4, "each corner is ground for the game to level");
    {
        const RoadLayout& r = roads[1].id == 2 ? roads[1] : roads[2];
        const std::string f = (std::filesystem::temp_directory_path() / "haruka_road_junction.hpp").string();
        CHECK(writeRoadPieces(r, 1.0, f), "a road with junction ground is written");
        size_t want = 20 + 4 * r.S.size() + 24 * r.mats.size() + 4;
        for (const RoadPiece& pc : r.pieces) want += 4 + (pc.rect ? 16 : 8 * pc.poly.size());
        for (const auto& g : r.ground) want += 4 + 8 * g.size();
        CHECK(std::filesystem::file_size(f) == want, "path-pieces version 2: pieces, then the ground");
        std::filesystem::remove(f);
    }

    // CORNER RADII: one corner of a bend set to 5 m, the other left as round as it goes; then back.
    {
        Element b; b.kind = Kind::Line; b.thickness = 8; b.data["road"] = "urbana";
        b.pts = { { 0, 0 }, { 40, 0 }, { 40, 40 }, { 80, 40 } };
        setRoadCornerRadius(b, 1, 5.0);
        const std::vector<RoadCorner> c = roadCorners(b);
        const RoadLayout r = roadAxis(p, b);
        double d1 = 1e9, d2 = 1e9;
        for (const Vec2& v : r.axis) { d1 = std::min(d1, length(v - Vec2{ 40, 0 })); d2 = std::min(d2, length(v - Vec2{ 40, 40 })); }
        const double want1 = 5.0 * (std::sqrt(2.0) - 1.0), want2 = 20.0 * (std::sqrt(2.0) - 1.0);   // 90° corners; max = half of 40
        std::printf("  corner radii: data '%s' · corner 1 %.2f m (want 5) at %.3f of the point (%.3f) · corner 2 %.2f (max %.2f) at %.3f (%.3f)\n",
                    b.data["radii"].c_str(), c[1].radius, d1, want1, c[2].radius, c[2].maxRadius, d2, want2);
        CHECK(std::abs(c[1].radius - 5.0) < 1e-9 && std::abs(d1 - want1) < 0.02, "a point's own radius turns its corner");
        CHECK(std::abs(c[2].radius - 20.0) < 1e-9 && std::abs(d2 - want2) < 0.02, "the others stay as round as their segments allow");
        CHECK(length(c[1].mid - Vec2{ 40, 0 }) - c[1].radius * c[1].midDistPerRadius < 1e-9, "its handle sits on the arc's middle");
        setRoadCornerRadius(b, 1, -1.0);
        CHECK(!b.data.count("radii") && std::abs(roadCorners(b)[1].radius - 20.0) < 1e-9, "back to the default: the key goes");
        setRoadCornerRadius(b, 2, 0.0);
        CHECK(!roadCorners(b)[2].arc, "radius 0: a sharp corner, as drawn");
    }

    // ROUNDABOUT: a ring of radius 20 (8 m wide) and two roads 10 m reaching it.
    {
        Plan q = roadPlan();
        Element ring; ring.id = 10; ring.kind = Kind::Line; ring.closed = true; ring.thickness = 8; ring.material = "flagstone";
        ring.pts = roundaboutPoints({ 0, 0 }, 20.0); ring.data["road"] = "urbana"; ring.data["roundabout"] = "1"; ring.data["edge"] = "setts";
        Element in1; in1.id = 11; in1.kind = Kind::Line; in1.pts = { { 0, -80 }, { 0, -20 } }; in1.thickness = 10; in1.material = "flagstone";
        in1.data["road"] = "secundaria"; in1.data["edge"] = "setts";
        Element in2 = in1; in2.id = 12; in2.pts = { { 80, 0 }, { 20, 0 } };
        q.levels[0].elements = { in1, ring, in2 };
        const std::vector<RoadLayout> rr = layoutRoads(q, q.levels[0]);
        double off = 0.0;
        for (const Vec2& v : rr[0].axis) off = std::max(off, std::abs(length(v) - 20.0));
        const std::vector<RoadJunctionCorner> rj = roadJunctions(rr);
        const StoneSet RS(rr);
        int tw = 0;
        for (double x = -30.3; x < 40; x += 0.23)
            for (double y = -40.3; y < 30; y += 0.27) if (RS.at({ x, y }).size() > 1) ++tw;
        std::printf("  roundabout: ring first %s · off its circle %.4f m · %zu corners · %d samples under two stones\n",
                    rr[0].id == 10 ? "yes" : "NO", off, rj.size(), tw);
        CHECK(rr.size() == 3 && rr[0].id == 10, "the ring is laid before the wider roads");
        CHECK(off < 0.01, "the ring is its circle");
        CHECK(rj.size() == 4, "each road reaching it meets it in two curb returns");
        CHECK(tw == 0, "no two stones overlap at the roundabout");
    }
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
    testFloors();
    testLaidWalls();
    testView3D();
    testGameExport(argc > 1 ? argv[1] : nullptr);
    testJunctions();
    testRealPlans();
    testRealFloors();
    testRoads();
    testRoadJunctions();
    std::printf("== %d OK · %d FAILED ==\n", g_ok, g_fail);
    return g_fail ? 1 : 0;
}
