#pragma once
/**
 * @file plan_model.h
 * @brief EL PLANO: un dibujo 2D de arquitecto, a mano, que dice qué va dónde, con qué forma y con qué materiales.
 *
 * Genérico a propósito: no sabe si dibuja una casa, una ciudad o el mapa de un imperio. Hay pocas clases de elemento
 * (línea con o sin grosor, hueco en una línea, contorno, punto, texto, cota) y lo que significa cada uno lo pone quien
 * dibuja con su nombre, sus materiales y sus datos. Sí hay NIVELES (plantas, sótano, terreno… cada uno con su cota y
 * su altura).
 *
 * Unidades: metros en el plano (x a la derecha, y hacia arriba en la hoja). Lo que se mide en la HOJA (grosor de
 * trazo, tamaño de texto, separación del rayado) va en milímetros de papel: a cualquier escala se lee igual.
 *
 * Núcleo del editor: no depende de ningún motor (ver cmake/check_core_engine_free.cmake). Fichero `.plano` (JSON).
 */
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace plans {

struct Vec2 {
    double x = 0.0, y = 0.0;
    Vec2() = default;
    Vec2(double x_, double y_) : x(x_), y(y_) {}
    Vec2 operator+(const Vec2& o) const { return { x + o.x, y + o.y }; }
    Vec2 operator-(const Vec2& o) const { return { x - o.x, y - o.y }; }
    Vec2 operator*(double s) const { return { x * s, y * s }; }
    Vec2 operator/(double s) const { return { x / s, y / s }; }
    Vec2& operator+=(const Vec2& o) { x += o.x; y += o.y; return *this; }
    Vec2& operator-=(const Vec2& o) { x -= o.x; y -= o.y; return *this; }
    bool operator==(const Vec2& o) const { return x == o.x && y == o.y; }
    bool operator!=(const Vec2& o) const { return !(*this == o); }
};
inline double dot(const Vec2& a, const Vec2& b) { return a.x * b.x + a.y * b.y; }
inline double cross(const Vec2& a, const Vec2& b) { return a.x * b.y - a.y * b.x; }
inline double length(const Vec2& a) { return std::sqrt(dot(a, a)); }
inline Vec2   normalize(const Vec2& a) { const double l = length(a); return l > 1e-12 ? a / l : Vec2{ 1.0, 0.0 }; }
inline Vec2   perp(const Vec2& a) { return { -a.y, a.x }; }   ///< 90° a la izquierda

/** @brief Un material: lo que se ve en el plano (color y rayado) y, si hay, su textura. */
struct Material {
    std::string id, name;
    uint32_t    color = 0xB4B4B4;      ///< 0xRRGGBB
    std::string hatch = "lines";       ///< none · solid · lines · cross · grid · dots
    double      hatchAngle = 45.0;     ///< grados
    double      hatchSpacing = 1.5;    ///< mm de papel entre líneas
    std::string texture;               ///< ruta de la imagen (para el modo color y el 3D); vacía = sin textura
                                       ///< relative to the plan's folder; a PNG, or a source the editor's backend bakes (e.g. a .graph)
    double      textureSize = 1.0;     ///< metres on the ground of one tile of the texture
    /// The unit a wall of this material is LAID with (bricks, ashlar, planks): the wall is built piece by piece in courses,
    /// not as one block (plan_mesh.h). `len` × `height` is the module (piece + joint); 0 = not laid in pieces (cast,
    /// rendered, earth…). Like the game's construction materials (Survival assets/data/buildings/materials.json).
    struct Unit {
        double len = 0.0, height = 0.0;    ///< module along the wall and course height (m), joint included
        double joint = 0.01;               ///< mortar joint (m); 0 = dry laid, the pieces touch
        bool   bond = true;                ///< every other course shifted half a piece (running bond)
        std::string mortar = "mortar";     ///< the joint's material (a material id of the plan, or the default palette's)
        bool laid() const { return len > 1e-3 && height > 1e-3; }
    } unit;
    /// A FINISH over a laid wall (plaster, render): the material the wall is built with behind it (a material id with a
    /// unit). A wall in this material is that masonry with 2 cm of this on the face. Empty = a solid block.
    std::string core;
};

enum class Kind : uint8_t {
    Line,        ///< polilínea; con grosor es una banda (un muro, una calle, una muralla)
    Opening,     ///< un hueco en una línea con grosor (puerta, ventana, paso)
    Outline,     ///< contorno cerrado (una habitación, una parcela, una plaza, un territorio)
    Point,       ///< un punto con giro y tamaño (una pieza, un árbol, un sitio)
    Text,        ///< un texto
    Dimension,   ///< una cota entre dos puntos
    Ref,         ///< otro plano colocado aquí (su 0,0 en el punto, girado y escalado): una casa en su parcela, una ciudad en el mapa
    Image        ///< una imagen de fondo entre dos esquinas (un mapa, un plano escaneado) para calcar encima
};
const char* kindName(Kind k);        ///< "line", "opening"… (el del fichero)
const char* kindLabel(Kind k);       ///< "Línea", "Hueco"… (el de la interfaz)
bool        parseKind(const std::string& s, Kind& out);

/** @brief Un elemento del plano. Los campos que no usa su clase se ignoran (y no se guardan). */
struct Element {
    uint32_t          id = 0;
    Kind              kind = Kind::Line;
    std::string       name;
    std::vector<Vec2> pts;                 ///< Line: la polilínea · Outline: el contorno (sin repetir el primero) · Point/Text: [0] · Dimension: [0], [1]
    bool              closed = false;      ///< Line: cerrada (un recinto de muros)
    double            thickness = 0.0;     ///< Line: grosor real (m); 0 = trazo fino
    double            height = 0.0;        ///< altura (m): de una línea con grosor, de un hueco; 0 = la del nivel
    double            base = 0.0;          ///< sobre el suelo del nivel (m): el alféizar de un hueco, lo que se levanta algo
    std::string       material;            ///< el relleno (Line con grosor, Outline) o el de la pieza (Opening, Point)
    std::string       material2;           ///< la otra cara (el interior de un muro, el techo de una habitación)
    // Hueco
    uint32_t          host = 0;            ///< la línea que corta
    double            along = 0.0;         ///< distancia de su centro al primer punto de la línea, por la línea (m)
    double            width = 0.9;         ///< ancho (m); también el tamaño de un punto
    std::string       style = "door";      ///< door (hoja que abre) · window (vidrio) · gap (paso sin nada)
    std::string       head = "flat";       ///< Opening: the shape of its top: flat · arch (half circle) · pointed (equilateral)
    bool              flip = false;        ///< Hueco: abre hacia el otro lado
    bool              mirror = false;      ///< Hueco: la bisagra en el otro extremo
    // Texto, punto
    std::string       text;
    double            textSize = 2.5;      ///< mm de papel
    double            rotation = 0.0;      ///< grados
    std::string       ref;                 ///< Punto/Hueco: qué pieza va ahí (para el 3D) · Referencia: el `.plano` (relativo al de este plano)
    int               refLevel = 0;        ///< Referencia: qué nivel del otro plano se ve
    double            scale = 1.0;         ///< Reference: uniform size factor (> 0) of the other plan, in 2D AND 3D (height too)
    Vec2              extentLo, extentHi;  ///< Referencia: lo que ocupa ese nivel, en SUS coordenadas (se guarda: sirve sin abrirlo)
    double            opacity = 1.0;       ///< Imagen: [0, 1]  (Imagen: `ref` = el fichero, pts = abajo-izquierda y arriba-derecha)
    // Cota
    double            offset = 0.8;        ///< distancia de la línea de cota a los puntos (m, a la izquierda de 0→1)
    /// Datos libres (lore, notas, de quién es): clave → valor.
    std::map<std::string, std::string> data;
};

/** @brief Un nivel: una planta, el sótano, el terreno… */
struct Level {
    std::string name = "Ground floor";
    double      elevation = 0.0;   ///< la cota de su suelo (m)
    double      height = 3.0;      ///< de suelo a suelo (m): la altura de una línea con grosor que no da la suya
    bool        visible = true;
    bool        locked = false;
    /// What the level draws: "plan" (from above, the usual) or a VIEW of the same object, for the 3D (plan_mesh.h):
    /// "front" (from the south: x across, height up) or "side" (from the east: the plan's y across, height up).
    /// In a view, y is the height above the plan's 0 and the level's own elevation does not count.
    std::string view = "plan";
    bool        isView() const { return view == "front" || view == "side"; }
    std::vector<Element> elements;
};

/** @brief El documento. */
struct Plan {
    int         version = 1;
    std::string name = "Untitled plan";
    std::string author;
    int         scale = 100;       ///< la escala de trabajo (1:scale): el rayado y los textos en pantalla
    double      grid = 0.5;        ///< paso de la rejilla (m)
    std::vector<Material> materials;
    std::vector<Level>    levels;
    uint32_t    nextId = 1;
    std::map<std::string, std::string> data;
    /// The ROOF, for the 3D: "" none · "flat" (a slab) · "gable" (two slopes, the ridge along each room's long side,
    /// the ends closed by triangles in the wall's material). It covers every ROOM (outline with a material) that
    /// nothing covers from a higher level (an outline there, a void included) and that is not inside another room
    /// of its level, at the top of the smallest closed wall around it (else at its level's top). A room whose data
    /// has "roof": "open" stays open (a courtyard, a terrace).
    std::string roof;
    double      roofPitch = 30.0;      ///< gable: slope (degrees)
    std::string roofMaterial;          ///< empty: roof_tile (gable) · concrete (flat); from the plan or the default palette

    Element*        find(uint32_t id);
    const Element*  find(uint32_t id) const;
    int             levelOf(uint32_t id) const;   ///< −1 si no está
    const Material* material(const std::string& id) const;
    uint32_t        newId() { return nextId++; }
};

/// Un plano nuevo: un nivel ("Ground floor") y una paleta de materiales de partida.
Plan        defaultPlan();
/// La paleta de partida (ladrillo, piedra, madera, hormigón, yeso, teja, tierra, adoquín, agua, vegetación).
std::vector<Material> defaultMaterials();

std::string toJson(const Plan& plan);
bool        fromJson(const std::string& text, Plan& out, std::string* error = nullptr);
bool        saveFile(const Plan& plan, const std::string& path, std::string* error = nullptr);
bool        loadFile(const std::string& path, Plan& out, std::string* error = nullptr);

} // namespace plans
