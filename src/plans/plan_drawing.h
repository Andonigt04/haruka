#pragma once
/**
 * @file plan_drawing.h
 * @brief Lo que se DIBUJA de un nivel, como una lista de primitivas en metros del plano. La misma lista la pinta el lienzo
 * del editor y la escribe el PDF: lo que se ve es lo que se imprime.
 */
#include "plans/plan_geometry.h"

#include <functional>
#include <cmath>
#include <string>
#include <vector>

namespace plans {

struct Prim {
    enum class Type : uint8_t { Fill, Stroke, Text, Image };
    Type        type = Type::Stroke;
    std::vector<Vec2> pts;          ///< Fill: el polígono · Stroke: la polilínea · Image: sus 4 esquinas (arriba-izq, arriba-der, abajo-der, abajo-izq)
    bool        closed = false;     ///< Stroke cerrado
    uint32_t    color = 0x000000;   ///< 0xRRGGBB
    double      widthMm = 0.18;     ///< grosor del trazo en papel (mm)
    bool        dashed = false;
    // Texto
    std::string text;               ///< Texto · Image: la ruta ABSOLUTA del fichero
    double      opacity = 1.0;      ///< Image
    Vec2        at;                 ///< el punto de anclaje (centro abajo si `center`, si no abajo a la izquierda)
    double      sizeMm = 2.5;       ///< alto de letra en papel (mm)
    double      angleDeg = 0.0;
    bool        center = false;
    bool        mask = false;       ///< fondo blanco detrás (que el rayado no lo tape)
    uint32_t    element = 0;        ///< de qué elemento sale (0 = ninguno)
    // Fill with a texture: the PNG (absolute path) tiled every `tileM` metres from the world origin; `color` is the
    // fallback when it cannot be shown.
    std::string texture;
    double      tileM = 0.0;
    double      shade = 1.0;        ///< Fill with a texture: its texels times this (an elevation's light on the face)
};

struct DrawOptions {
    bool   color = false;           ///< modo color (relleno del color del material) o sobrio (blanco y negro con rayado)
    bool   hatch = true;
    double scale = 100;             ///< 1:scale — convierte mm de papel a metros (rayados, textos, marcas)
    bool   ghost = false;           ///< todo en gris claro, sin rayado ni textos (el nivel de debajo como referencia)
    bool   labels = true;           ///< nombres y áreas de los contornos, nombres de los puntos
    bool   textures = true;         ///< in colour mode, materials with a texture are filled with it (instead of colour + hatch)
    /// The PNG to show for a material's texture (absolute source path → absolute PNG; empty = not shown). Without it a
    /// `.png` is used as is and anything else is not shown. The editor uses it to bake sources such as `.graph` files.
    std::function<std::string(const std::string& absSource)> textureFile;
    // Referencias (otros planos dentro de éste).
    /// Carga un `.plano` por su ruta absoluta (nullptr si no se puede). Sin él, una referencia se dibuja como su caja.
    std::function<const Plan*(const std::string& absPath)> resolver;
    std::string baseDir;            ///< la carpeta del plano que se dibuja (las referencias son relativas a ella)
    /// ¿Se dibuja ESTA referencia por dentro? false = la dibuja otro (el lienzo, con su vista previa). Vacío = todas.
    std::function<bool(const Element&)> expandRef;
    /// (internal) 1:annotScale for texts and label offsets; 0 = `scale`. Inside a reference it is the referenced
    /// plan's own scale: its texts keep their size on the ground, not on the paper (a 2.5 mm label of a 1:100
    /// house is 25 cm; drawn at the 1:10000 city it is 0.025 mm on paper, not 25 m on the ground).
    /// Inside a reference, `scale` is the paper scale in the CHILD's metres (the parent's divided by the reference's scale).
    double annotScale = 0;
    int    maxDepth = 6;            ///< referencias dentro de referencias, como mucho
    std::vector<std::string> stack; ///< (interno) los planos que se están dibujando: un ciclo se corta
};

/// Las primitivas del nivel `level`, en el orden en que se pintan (rellenos, rayados, trazos, textos).
std::vector<Prim> buildDrawing(const Plan& plan, int level, const DrawOptions& opt);

/// Texts on a plan read from below or from the right: an angle in (−90°, 90°] (a reference turned 180° keeps its labels upright).
inline double readableAngle(double deg) {
    double a = std::fmod(deg, 360.0);
    if (a <= -180.0) a += 360.0;
    if (a > 180.0) a -= 360.0;
    if (a > 90.0) a -= 180.0;
    else if (a <= -90.0) a += 180.0;
    return a;
}

/// Metros del plano por milímetro de papel a la escala 1:scale.
inline double mmToWorld(double mm, double scale) { return mm * scale / 1000.0; }

/// Smallest text worth printing (mm on paper): smaller ones (e.g. a house's labels inside a city) are left out of the PDF.
constexpr double kMinPrintTextMm = 0.7;
/// Thinnest line a referenced plan's walls get when drawn much smaller than their own scale (mm on paper).
constexpr double kMinRefStrokeMm = 0.03;

} // namespace plans
