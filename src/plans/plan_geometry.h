#pragma once
/**
 * @file plan_geometry.h
 * @brief La geometría del plano: bandas con grosor y sus huecos, rayados, medidas, qué hay bajo el cursor y los ajustes.
 * Sin interfaz: la usan el lienzo, el PDF y los tests con el mismo código.
 */
#include "plans/plan_model.h"

#include <algorithm>
#include <string>
#include <vector>

namespace plans {

using Polygon = std::vector<Vec2>;

double polylineLength(const std::vector<Vec2>& pts, bool closed = false);
double polygonArea(const Polygon& poly);          ///< con signo (positiva = antihoraria)
Vec2   polygonCentroid(const Polygon& poly);
bool   pointInPolygon(const Vec2& p, const Polygon& poly);
double distToSegment(const Vec2& p, const Vec2& a, const Vec2& b, double* t = nullptr);
/// Distancia a una polilínea; `along` = la distancia por la polilínea del punto más cercano.
double distToPolyline(const Vec2& p, const std::vector<Vec2>& pts, bool closed, double* along = nullptr);

/** @brief Un punto de una polilínea a la distancia `s` del primero, con la dirección del tramo. */
struct PathPoint { Vec2 pos, dir; int segment = -1; };
PathPoint pointAlong(const std::vector<Vec2>& pts, bool closed, double s);

/** @brief Una línea con grosor, ya cortada por sus huecos. */
struct Band {
    std::vector<Polygon> pieces;                        ///< lo macizo (para rellenar y rayar)
    std::vector<std::vector<Vec2>> edges;               ///< los bordes que se dibujan (las caras, los extremos, las jambas)
};
/** @brief Banda de una línea con grosor (`e.thickness` > 0) cortada por los huecos `openings` (sus `along` y `width`).
 *  Las esquinas van a inglete (con tope: un ángulo muy agudo se corta en chaflán). */
Band lineBand(const Element& line, const std::vector<const Element*>& openings);

/** @brief A stretch of a path, offset-ready: points, and per point the vector that moves it ONE unit to the left (the
 *  mitre at a corner — like lineBand's — or the plain normal at an end or a cut). `dir`: each segment's direction. */
struct PathRun {
    std::vector<Vec2> pos, off, dir;
    bool closed = false;   ///< a whole closed path, uncut (no ends)
};
/** @brief A path (`pts`, `closed`) cut by `cuts` (intervals of distance along it): the solid stretches. A cut is
 *  perpendicular to the path. On a closed path a cut may run past its start (negative or beyond the length). */
std::vector<PathRun> cutPath(const std::vector<Vec2>& pts, bool closed, const std::vector<std::pair<double, double>>& cuts);

/** @brief A molding: a Line without thickness whose `ref` is a PROFILE plan (its outlines, on level `refLevel`, in
 *  x = out from the face, y = up from `base`; scaled by `scale`). With `host` (a Line with thickness) it runs along that
 *  wall's left face (`flip`: its right face) and the wall's openings cut it where their heights meet; without, along its
 *  own points, on their left (`flip`: right). */
inline bool isMolding(const Element& e) { return e.kind == Kind::Line && e.thickness <= 0.0 && !e.ref.empty(); }
struct MoldingPath {
    std::vector<Vec2> pts;                 ///< the path the offsets are taken from (the wall's axis, or the line itself)
    bool   closed = false;
    double side = 1.0;                     ///< +1 left, −1 right
    double face = 0.0;                     ///< the face's offset from `pts` (half the wall's thickness, or 0)
    const Element* host = nullptr;
    std::vector<const Element*> openings;  ///< the host's openings (on `level`)
    bool   valid = false;
};
MoldingPath moldingPath(const Plan& plan, int level, const Element& molding);
/// The molding's line on the face (for drawing and picking): `pts` offset to the face, not cut.
std::vector<Vec2> moldingFaceLine(const MoldingPath& mp);

/** @brief Dónde cae un hueco en su línea: su centro, la dirección de la línea y las dos jambas (en el eje de la línea). */
struct OpeningFrame { Vec2 center, dir, normal, jambA, jambB; double halfThick = 0.0; bool valid = false; };
OpeningFrame openingFrame(const Element& opening, const Element& host);
/// El símbolo del hueco en planta: hoja y arco de una puerta, vidrio de una ventana (polilíneas).
std::vector<std::vector<Vec2>> openingSymbol(const Element& opening, const Element& host);

/** @brief Las líneas de un rayado dentro de unos polígonos (par-impar: un agujero queda sin rayar). `spacing` y el
 *  ángulo en las unidades del plano; las líneas pasan por el origen (el rayado de dos piezas vecinas casa). */
std::vector<std::pair<Vec2, Vec2>> hatchLines(const std::vector<Polygon>& polys, double angleDeg, double spacing);

/** @brief Una cota: líneas de referencia, línea de cota, marcas y dónde va el texto. */
struct DimensionGeom {
    std::vector<std::pair<Vec2, Vec2>> lines;
    std::vector<std::pair<Vec2, Vec2>> ticks;
    Vec2   textAt;
    double angleDeg = 0.0;
    double value = 0.0;
};
DimensionGeom dimensionGeom(const Element& dim, double tickSize);
/// "3,45" (metros, coma decimal, dos decimales salvo que sobren).
std::string formatLength(double m);
std::string formatArea(double m2);

/** @brief La caja de un elemento (con su grosor). */
struct Bounds {
    Vec2 lo{ 1e300, 1e300 }, hi{ -1e300, -1e300 };
    bool valid() const { return lo.x <= hi.x && lo.y <= hi.y; }
    void add(const Vec2& p) { lo.x = std::min(lo.x, p.x); lo.y = std::min(lo.y, p.y); hi.x = std::max(hi.x, p.x); hi.y = std::max(hi.y, p.y); }
    void add(const Bounds& b) { if (b.valid()) { add(b.lo); add(b.hi); } }
    Vec2 center() const { return (lo + hi) * 0.5; }
    Vec2 size() const { return hi - lo; }
};
Bounds elementBounds(const Plan& plan, const Element& e);
Bounds levelBounds(const Plan& plan, int level);

/** @brief El elemento bajo `p` en el nivel (el de arriba en el orden de dibujo; los huecos antes que su línea).
 *  `tol` en metros. 0 si no hay. */
uint32_t pickElement(const Plan& plan, int level, const Vec2& p, double tol);
/// Los elementos ENTEROS dentro de la caja.
std::vector<uint32_t> elementsInBox(const Plan& plan, int level, const Bounds& box);

/** @brief Los puntos a los que se ajusta el cursor. */
enum class SnapKind : uint8_t { None, Grid, Endpoint, Midpoint, OnLine, Ortho };
const char* snapLabel(SnapKind k);
struct SnapOptions {
    bool   grid = true, endpoints = true, midpoints = true, onLine = true;
    double gridStep = 0.5;
    double radius = 0.3;          ///< m: hasta dónde atrae un punto
    bool   ortho = false;         ///< con un punto anterior: 0/45/90° (`angleStep`)
    double angleStep = 45.0;
    const Vec2* from = nullptr;   ///< el punto anterior (para el orto)
    uint32_t    ignore = 0;       ///< un elemento que no atrae (el que se está moviendo)
};
struct SnapResult { Vec2 p; SnapKind kind = SnapKind::None; };
SnapResult snapPoint(const Plan& plan, int level, const Vec2& raw, const SnapOptions& opt);

/** @brief El `along` de un hueco puesto en `p` sobre `host`, recortado para que quepa con `width` (−1 si no cabe). */
double openingAlongAt(const Element& host, const Vec2& p, double width);

/// A reference's size factor: its `scale`, or 1 if that is not a usable number.
inline double refScale(const Element& ref) { return ref.scale > 0.0 && ref.scale < 1e12 ? ref.scale : 1.0; }
/// Una referencia: un punto del plano hijo (sus coordenadas) llevado al padre (escalado, girado y movido al punto de la referencia).
Vec2 refToParent(const Element& ref, const Vec2& childPoint);
Vec2 parentToRef(const Element& ref, const Vec2& parentPoint);
/// Las 4 esquinas de lo que ocupa una referencia, en el padre.
std::vector<Vec2> refCorners(const Element& ref);
/// La ruta de un `.plano` referenciado: relativa a la carpeta del que lo referencia (o absoluta).
std::string resolveRefPath(const std::string& baseDir, const std::string& ref);
/// Y al revés: cómo se guarda `absPath` desde un plano en `baseDir` (relativa si se puede).
std::string relativeRefPath(const std::string& baseDir, const std::string& absPath);

/// Mueve un elemento (los huecos van con su línea: no tienen puntos propios).
void translateElement(Element& e, const Vec2& d);
/// Gira `deg` alrededor de `c`; los puntos y textos también giran su `rotation`.
void rotateElement(Element& e, const Vec2& c, double deg);
/// Simetría respecto al eje vertical (x = c.x) si `vertical`, si no respecto al horizontal.
void mirrorElement(Element& e, const Vec2& c, bool vertical);

} // namespace plans
