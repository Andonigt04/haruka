#pragma once
/**
 * @file plan_pdf.h
 * @brief El plano a PDF: vectorial y A ESCALA (1:N medible con una regla), una hoja por nivel, con marco, cajetín
 * (título, nivel, escala, fecha, autor, hoja), escala gráfica y norte. Sin dependencias: el PDF se escribe a mano
 * (Helvetica de las 14 estándar, WinAnsi: acentos y ñ).
 */
#include "plans/plan_drawing.h"

#include <memory>
#include <string>
#include <vector>

namespace plans {

struct PdfOptions {
    std::string paper = "A3";        ///< A4 · A3 · A2 · A1 · A0
    bool        landscape = true;
    int         scale = 0;           ///< 1:scale; 0 = la escala normalizada más grande con la que cabe
    std::vector<int> levels;         ///< qué niveles (una hoja cada uno); vacío = los visibles
    bool        color = false;       ///< modo color o sobrio
    bool        hatch = true;
    bool        titleBlock = true;
    bool        ghostBelow = false;  ///< el nivel de debajo en gris
    bool        textures = true;     ///< in colour mode, textured materials are filled with their texture
    std::function<std::string(const std::string& absSource)> textureFile;   ///< as DrawOptions::textureFile
    std::string date;                ///< el del cajetín; vacío = hoy
    // Referencias: se imprimen siempre en vectorial (a escala), cargando los planos con `resolver`.
    std::function<const Plan*(const std::string& absPath)> resolver;
    std::string planPath;            ///< la ruta del plano (sus referencias son relativas a su carpeta)
    /// What is printed: "plan" = one sheet per level (above); "front" / "side" = ONE sheet with the plan's elevation
    /// from that side (plan_elevation.h: every visible level, references included; `levels` and `ghostBelow` do not
    /// count). Sober: faces white, their outlines and creases in ink; colour: shaded faces (and textures).
    std::string look = "plan";
    /// That elevation already made (elevationDrawing with textures) — the editor passes the one it shows; null = made here.
    std::shared_ptr<const std::vector<Prim>> lookPrims;
    /// What the elevation covers (metres), if known: spares going through every face to find the scale.
    Bounds      lookExtent;
};

/// Tamaño del papel en mm (ancho, alto) con la orientación; (0, 0) si no se conoce.
Vec2 paperSize(const std::string& paper, bool landscape);
/// Las escalas normalizadas (1:1 … 1:1 000 000).
const std::vector<int>& standardScales();
/// La escala con la que se imprimirá (la pedida, o la que cabe).
int  pdfScale(const Plan& plan, const PdfOptions& opt);

/// El PDF entero, en memoria.
std::string buildPdf(const Plan& plan, const PdfOptions& opt, int* usedScale = nullptr);
bool        exportPdf(const Plan& plan, const PdfOptions& opt, const std::string& path, std::string* error = nullptr, int* usedScale = nullptr);

/// UTF-8 → WinAnsi (lo que no esté, '?').
std::string toWinAnsi(const std::string& utf8);
/// Ancho de un texto en Helvetica, en unidades de su tamaño (×size = ancho).
double      helveticaWidth(const std::string& winAnsi, bool bold = false);

} // namespace plans
