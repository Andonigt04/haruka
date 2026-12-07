#pragma once
/**
 * @file plan_raster.h
 * @brief La VISTA PREVIA de un plano: su dibujo rasterizado en software (sin GL: también sin ventana y en los tests) y
 * guardado como PNG junto al `.plano` (`casa.plano` → `casa.preview.png`). La usa el plano que lo referencia para pintarlo
 * barato cuando se ve pequeño, y sirve de miniatura donde haga falta (codex, wiki).
 *
 * El PNG lleva en un trozo `tEXt` ("haruka-extent") el rectángulo del plano que cubre, en metros: quien lo pinta sabe
 * dónde va sin abrir el plano. Fondo transparente; los textos no salen (a ese tamaño no se leen).
 */
#include "plans/plan_drawing.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace plans {

struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;   ///< fila 0 = arriba
    bool empty() const { return w <= 0 || h <= 0; }
};

/// A texture for rasterize: the PNG of a Prim's `texture` path (nullptr = not shown, the fill takes its colour).
using TextureLookup = std::function<std::shared_ptr<const Image>(const std::string& absPath)>;

/** @brief Pinta las primitivas en una imagen de como mucho `maxPx` de lado que cubre `view` (metros). Suavizado 2×2.
 *  `scale` = la escala del plano (los grosores en mm de papel se pasan a píxeles con ella).
 *  `texture`: fills with a `texture` are tiled with it every `tileM` metres from the origin (times their `shade`);
 *  tiles under 2 px take the texture's mean colour. Without it every fill takes its colour. */
Image rasterize(const std::vector<Prim>& prims, const Bounds& view, int maxPx, int scale, const TextureLookup& texture = {});

/** @brief Which prims of a painter's list (farthest first) are SEEN, painted at `ppm` pixels per metre over `view`:
 *  a Fill that stays on top of at least one pixel; a Stroke goes with the Fill before it (an elevation's edges follow
 *  their face); texts and images are always kept. What a vector output (the PDF) needs to write: the rest is covered. */
std::vector<char> seenPrims(const std::vector<Prim>& prims, const Bounds& view, double ppm);

/// PNGs by path, loaded once and again when the file changes. Thread-safe: workers share one (its get() is a TextureLookup).
class ImageCache {
public:
    std::shared_ptr<const Image> get(const std::string& absPath);
private:
    struct Entry { std::shared_ptr<const Image> img; std::filesystem::file_time_type time; };
    std::mutex mutex;
    std::map<std::string, Entry> entries;
};

/** @brief La vista previa de un nivel: su dibujo (con sus referencias, si hay `resolver`) en sobrio, encuadrado con un
 *  margen. `outView` = el rectángulo que cubre la imagen. */
Image planPreview(const Plan& plan, int level, int maxPx, Bounds* outView, const DrawOptions& base = {});

/// The image's mean colour (weighted by alpha), 0xRRGGBB: what a texture looks like when its tiles are too small to see.
uint32_t averageColor(const Image& img, uint32_t fallback = 0xB4B4B4);

/// La mitad de lado (2×2 → 1, media pesada por la opacidad): los niveles de detalle de una vista previa.
Image halve(const Image& img);

bool writePng(const std::string& path, const Image& img, const Bounds* extent = nullptr, std::string* error = nullptr);
bool readPng(const std::string& path, Image& out, Bounds* extent = nullptr, std::string* error = nullptr);
/// En memoria (los tests y quien no quiera fichero).
std::string encodePng(const Image& img, const Bounds* extent = nullptr);
bool        decodePng(const std::string& data, Image& out, Bounds* extent = nullptr, std::string* error = nullptr);

/// `…/casa.plano` → `…/casa.preview.png`.
std::string previewPath(const std::string& planPath);

} // namespace plans
