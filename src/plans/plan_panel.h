#pragma once
/**
 * @file plan_panel.h
 * @brief El panel "Planos" del editor: ver y editar un plano 2D (`.plano`) y exportarlo a PDF.
 *
 * Es del NÚCLEO: no necesita motor (abre, edita y exporta sin backend). Lleva su propio documento (ruta, cambios sin
 * guardar, deshacer/rehacer) porque el del editor es la escena del motor.
 *
 * Herramientas: seleccionar (clic, caja, arrastrar, mover vértices), línea (con o sin grosor), contorno, rectángulo,
 * hueco (en una línea con grosor), punto, texto, cota y medir. Ajustes a rejilla, extremos, puntos medios, sobre línea y
 * ángulo (orto). Niveles (plantas) con cota y altura, el de debajo en gris. Materiales con color, rayado y textura.
 *
 * Planos dentro de planos: una REFERENCIA pone otro `.plano` (su 0,0 en un punto, girado). En pantalla, una referencia
 * que se ve pequeña se pinta con la vista previa del otro plano (`x.preview.png`, la escribe al guardar; si falta o es
 * vieja, se hace en memoria) y una grande, en vectorial; en el PDF, siempre vectorial. Doble clic: se entra en ella
 * (y "Volver" sube). Los planos referenciados se cargan una vez y se recargan si cambian en disco.
 */
#include "plans/plan_drawing.h"
#include "plans/plan_library.h"
#include "plans/plan_model.h"
#include "plans/plan_pdf.h"

#include "plans/plan_raster.h"
#include "plans/plan_view3d.h"
#include "plans/plan_roads.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct ImTextureData;
struct ImDrawList;
struct ImDrawCmd;

/// Who draws the panel's 3D view (the editor that owns the GPU; the panel has no graphics API). `setScene` hands over
/// the plan's mesh (any thread may have built it; it is called from the UI thread); `render` draws it into an image of
/// `width` × `height` pixels with `viewProj` (column-major, plan axes minus the data's origin) and a sun along `sunDir`,
/// and returns the image as an ImTextureID (0 = nothing). Called while the panel is drawn, with the context current.
class PlanView3DHost {
public:
    virtual ~PlanView3DHost() = default;
    virtual void     setScene(std::shared_ptr<const plans::View3DData> data) = 0;
    virtual uint64_t render(int width, int height, const float viewProj[16], const float sunDir[3]) = 0;
};

class PlanPanel {
public:
    PlanPanel();
    ~PlanPanel();
    PlanPanel(const PlanPanel&) = delete;
    PlanPanel& operator=(const PlanPanel&) = delete;
    /// La ventana entera (con su barra de menú). La llama el registro de paneles.
    void draw();

    void newPlan();
    bool open(const std::string& path);
    bool save();
    bool saveAs(const std::string& path);
    static bool isPlanFile(const std::string& path);
    void setProjectRoot(const std::string& root) { projectRoot = root; libraryScannedAt = -1e9; }
    /// Remembers the template library folder in imgui.ini ([HarukaPlans][State]). Call once after ImGui::CreateContext
    /// and before the .ini is loaded.
    void installIniHandler();
    /// The template library: the chosen folder, or `<project>/templates`.
    std::string libraryRoot() const;
    bool isDirty() const { return dirty; }
    const std::string& filePath() const { return path; }

    /// Material textures that are not PNGs (e.g. `.graph`) are baked by whoever can: `canBake(source)` says if it can,
    /// `bake(source, png, error)` writes the PNG. Without them only PNG textures are shown.
    void setTextureBaker(std::function<bool(const std::string&)> canBake,
                         std::function<bool(const std::string&, const std::string&, std::string*)> bake) {
        canBakeTexture = std::move(canBake); bakeTexture = std::move(bake);
    }
    /// Draw callbacks that switch the renderer to a REPEAT sampler and back (the panel has no graphics API; the editor
    /// that owns it does). Without them textured fills are drawn in their texture's mean colour.
    using DrawCallback = void (*)(const ImDrawList*, const ImDrawCmd*);
    void setRepeatSampler(DrawCallback set, DrawCallback reset) { repeatOn = set; repeatOff = reset; }
    /// The 3D view's renderer. Without it the 3D view says so and only the 2D works.
    void setView3DHost(PlanView3DHost* host) { view3DHost = host; view3d.uploaded = 0; }

private:
    enum class Tool { Select, Line, Outline, Rect, Opening, Point, Text, Dimension, Ref, Measure, Road, Roundabout };

    // ── Documento ──
    plans::Plan plan;
    std::string path, projectRoot, status;
    bool dirty = false;
    uint64_t revision = 0;        ///< sube con cada cambio del plano: invalida el dibujo guardado
    std::vector<std::string> undoStack, redoStack;
    void pushUndo();
    void undo();
    void redo();
    void markChanged() { dirty = true; ++revision; }
    void setStatus(const std::string& s) { status = s; }

    // ── Vista ──
    int    level = 0;
    plans::Vec2 viewCenter{ 4.0, 3.0 };
    double zoom = 40.0;               ///< píxeles por metro
    bool   fitPending = true;
    bool   colorMode = false, ghostBelow = true, showGrid = true, showTextures = true;
    float  canvasX = 0, canvasY = 0, canvasW = 1, canvasH = 1;
    plans::Vec2 toWorld(float sx, float sy) const;
    void   toScreen(const plans::Vec2& w, float& sx, float& sy) const;
    double pxPerMm() const { return zoom * plan.scale / 1000.0; }
    void   fitView();

    // ── Herramientas ──
    Tool   tool = Tool::Select;
    double toolThickness = 0.3, toolHeight = 0.0;
    std::string toolLineMaterial = "brick", toolOutlineMaterial;
    std::string toolOpeningStyle = "door";
    double toolOpeningWidth = 0.9, toolOpeningHeight = 2.1, toolOpeningBase = 0.0;
    double toolPointWidth = 0.6, toolTextSize = 3.0;
    char   toolText[256] = "Text";
    int    rectAs = 0;                 ///< 0 contorno · 1 línea cerrada (muros)
    double typedLength = 0.0;
    bool   snapGrid = true, snapEnds = true, snapMid = true, snapOnLine = true, ortho = false;
    std::vector<plans::Vec2> draft;    ///< los puntos ya puestos de lo que se dibuja
    plans::Vec2 cursor;                ///< el cursor, ya ajustado
    plans::SnapKind cursorSnap = plans::SnapKind::None;
    bool   cursorInCanvas = false;
    double measured = -1.0;
    // Road (plan_roads.h): a line that is a road — its kind, width, paving, kerb band, how round its corners turn.
    int    toolRoadKind = 3;           ///< 0 principal · 1 secundaria · 2 general · 3 urbana
    double toolRoadWidth = 12.0, toolRoadEdgeWidth = 1.2, toolRoadRadius = 0.0, toolRoadJunctionRadius = 0.0;   ///< 0 = default
    std::string toolRoadMaterial = "paving", toolRoadEdge;
    // The roads of the level as the game lays them, for drawing their stones zoomed in (axes per revision, pieces lazily).
    std::vector<plans::RoadLayout> roadCache;
    std::vector<plans::RoadJunctionCorner> roadJunctionCache;   ///< of `roadCache`
    uint64_t roadCacheRev = ~0ull;
    int      roadCacheLevel = -1;
    void ensureRoadCache();
    void drawRoadStones(ImDrawList* dl);
    // The selected road's handles (canvas): its width (both sides at mid-length), each corner's radius (on its arc), each
    // junction corner it makes as the later road (on that arc: its `junctionRadius`).
    struct RoadHandle { enum Kind { Width, Corner, Junction } kind = Width; plans::Vec2 at; size_t index = 0; plans::Vec2 origin, dir; double perR = 0.0, maxR = 0.0; };
    std::vector<RoadHandle> roadHandles(const plans::Element& e);
    RoadHandle roadDrag;
    std::string toolRefPath;           ///< Referencia: el `.plano` a poner (ruta absoluta)
    int    toolRefLevel = 0;

    // ── Selección ──
    std::vector<uint32_t> selection;
    bool   isSelected(uint32_t id) const;
    void   select(uint32_t id, bool additive);
    enum class Drag { None, Move, Vertex, Box, Pan, RoadHandle };
    Drag   drag = Drag::None;
    plans::Vec2 dragStart;
    std::vector<plans::Element> dragOriginals;
    uint32_t vertexOwner = 0;
    int    vertexIndex = -1;
    bool   dragUndoPushed = false;
    float  panStartX = 0, panStartY = 0;
    plans::Vec2 panStartCenter;

    // ── Materiales (panel izquierdo) ──
    int    materialSel = -1;

    // ── PDF ──
    bool   pdfPopup = false;
    plans::PdfOptions pdfOpts;
    std::vector<char> pdfLevels;
    char   pdfPath[1024] = "";

    // ── Referencias ──
    struct RefEntry {
        plans::Plan plan;
        bool ok = false;
        std::string error;
        std::filesystem::file_time_type mtime{};
        double checkedAt = -1e9;
        // Vista previa por nivel: sus niveles de detalle (mips[0] el mayor, cada uno la mitad) como texturas que crea y
        // borra el renderer del editor (ImGui: sin API gráfica aquí), y lo que cubre (en coordenadas del referenciado).
        struct Tex { std::vector<ImTextureData*> mips; plans::Bounds view; bool tried = false; };
        std::map<int, Tex> tex;
    };
    // Imágenes de fondo (Kind::Image): por ruta absoluta, con sus niveles de detalle; se recargan si cambian en disco.
    struct ImageTex {
        std::vector<ImTextureData*> mips;
        std::filesystem::file_time_type mtime{};
        double checkedAt = -1e9;
        int w = 0, h = 0;
        uint32_t average = 0xB4B4B4;   ///< mean colour (for tiles too small to see)
        std::string error;
    };
    std::map<std::string, ImageTex> imageCache;
    // Textures: baking of non-PNG sources (the PNG goes next to it, `<source>.png`, and is redone when the source changes).
    std::function<bool(const std::string&)> canBakeTexture;
    std::function<bool(const std::string&, const std::string&, std::string*)> bakeTexture;
    std::map<std::string, std::string> bakedFrom;   ///< baked PNG → its source
    DrawCallback repeatOn = nullptr, repeatOff = nullptr;
    std::string textureFile(const std::string& absSource);   ///< DrawOptions::textureFile
    bool        rebakeIfStale(const std::string& source, const std::string& png);
    const ImageTex* imageTexture(const std::string& absPath);
    std::vector<ImTextureData*> uploadMips(plans::Image img);   ///< del tamaño dado a 32 px, cada uno la mitad
    void        retire(std::vector<ImTextureData*>& mips);
    void        insertImageDialog();
    std::vector<ImTextureData*> retiring;       ///< texturas pedidas borrar: se sueltan cuando el renderer las ha borrado
    uint64_t refGeneration = 0;                 ///< sube cuando se recarga un plano referenciado
    void        collectRetired();

    // ── El dibujo, guardado: se rehace solo si cambia el plano, un referenciado, el nivel, el modo o qué se ve por dentro ──
    struct DrawCache {
        uint64_t revision = ~0ull, refGeneration = ~0ull;
        int level = -1, scale = 0;
        bool color = false, ghost = false, textures = true, lookOnly = false;
        std::vector<uint32_t> expanded;
        std::vector<plans::Prim> ghostPrims, fills, rest;
        std::vector<plans::Bounds> ghostB, fillsB, restB;
    } drawCache;
    // What the canvas looks from (toolbar "Look"): "plan" (from above), "front" (from the south), "side" (from the east).
    // From the front or side the canvas shows the elevation; the current level is edited on it only if it is a view of
    // that side (a plan level is not drawn there: its x/y are not the view's — "look only").
    std::string look = "plan";
    std::string lookNow();      ///< what the canvas shows: the current level's view if it is one, else `look`
    bool        lookOnly();     ///< looking from a side the current level is not drawn in: nothing to edit
    void        setLook(const std::string& v);
    // The elevation (front, side): the plan's 3D (the same the export writes) seen from that side,
    // made on a worker (a big plan takes seconds: the panel never waits) and shown as ONE image with its mips.
    struct Elevation {
        struct Result {
            plans::Image img; plans::Bounds extent; std::string view; uint64_t revision = 0, refGeneration = 0; bool textures = true;
            std::shared_ptr<const std::vector<plans::Prim>> prims;   ///< kept: the detail is rasterized from them
        };
        struct Detail { plans::Image img; plans::Bounds extent; uint64_t revision = 0; std::string view; };
        std::string view;                         ///< what `mips` shows ("" = nothing yet)
        uint64_t revision = ~0ull, refGeneration = ~0ull;
        std::vector<ImTextureData*> mips;
        plans::Bounds extent;                     ///< what the image covers, in the view's 2D (metres)
        std::future<Result> job;
        std::shared_ptr<const std::vector<plans::Prim>> prims;
        int scale = 100;
        // Zoomed in past the image's resolution: what is on screen, at the screen's (made on a worker once the view settles).
        std::vector<ImTextureData*> detail;
        plans::Bounds detailExtent;
        uint64_t detailRevision = ~0ull;
        std::string detailView;
        std::future<Detail> detailJob;
        double viewChangedAt = 0.0, lastZoom = 0.0;
        plans::Vec2 lastCenter{};
        bool show = true;                         ///< View menu: "Elevation under views"
        bool textures = true;                     ///< what `mips` was made with (View → Textures)
    } elevation;
    std::shared_ptr<plans::ImageCache> elevationTextures = std::make_shared<plans::ImageCache>();   ///< PNGs for the elevation's workers
    void        updateElevation();
    void        updateElevationDetail(const plans::Bounds& onScreen);
    std::map<std::string, RefEntry> refCache;   ///< por ruta absoluta
    std::vector<std::string> backStack;         ///< los planos de los que se entró (Volver)
    RefEntry*           refEntry(const std::string& absPath);
    const plans::Plan*  resolveRef(const std::string& absPath);
    const RefEntry::Tex* refPreview(const std::string& absPath, int level);
    void        dropTextures(RefEntry& e);
    std::string baseDir() const;                ///< la carpeta del plano (de ahí cuelgan las rutas de sus referencias)
    std::string refAbs(const plans::Element& e) const { return plans::resolveRefPath(baseDir(), e.ref); }
    void        updateRefExtents();             ///< lo que ocupa cada referencia, del plano que referencia
    void        enterRef(const plans::Element& e);
    void        goBack();
    bool        writePreview(const std::string& planPath, std::string* error = nullptr);
    plans::DrawOptions drawOptions();     ///< con el resolver y la carpeta

    void   export3DDialog();             ///< File → Export to 3D…: picks a folder, writes the models and the scene
    void   exportGameDialog();           ///< File → Export to game…: models with LODs + objects.json (ordinary world objects on the game's planet)
    std::string findGeoRoot(const std::string& planAbs);   ///< a georeferenced plan of the project that contains this one

    // ── Template library (left panel): plans placed many times, as references; see plan_library.h ──
    std::string libraryDir;                       ///< chosen by the user; empty = `<project>/templates`
    std::vector<plans::TemplateInfo> templates;
    std::vector<std::string> categories;
    double libraryScannedAt = -1e9;
    char   librarySearch[128] = "";
    bool   newTemplatePopup = false;
    char   newTemplateName[128] = "";
    char   newTemplateCategory[256] = "";
    bool   newTemplateFromSelection = true;
    bool   newCategoryPopup = false;
    char   newCategoryName[256] = "";
    void   rescanLibrary(bool force);
    void   drawLibrary();
    void   drawTemplateItem(const plans::TemplateInfo& t);
    void   drawNewTemplatePopup();
    void   pickTemplate(const std::string& absPath);          ///< arms the Reference tool with it
    void   editTemplate(const std::string& absPath);          ///< opens it here (Back returns)
    void   replaceSelectionWith(const std::string& absPath);  ///< selected references now point at it
    void   selectInstances(const std::string& absPath);       ///< every reference to it on this level
    bool   createTemplate(const std::string& name, const std::string& category, bool fromSelection);
    std::string libraryLabel(const std::string& absPath) const;   ///< "category/name" if in the library, else the file

    // ── 3D view (toolbar "Show": the 2D plan, the 3D, or both side by side) ──
    // The whole plan in 3D as a PREVIEW — walls as blocks in their textures (MeshOptions::laid = false; the pieces are the
    // game model) — turned with the mouse. Built on a worker when the plan changes (after a short pause, so typing a value
    // does not rebuild on every key).
    enum class Show { Plan2D = 0, View3D = 1, Both = 2 };
    Show show = Show::Plan2D;
    struct View3D {
        struct Result { std::shared_ptr<const plans::View3DData> data; uint64_t key = 0; double seconds = 0.0; };
        std::future<Result> job;
        std::shared_ptr<const plans::View3DData> data;
        uint64_t built = ~0ull;              ///< key of `data`
        uint64_t wanted = ~0ull;             ///< key last seen
        double   wantedAt = 0.0;             ///< when it was first seen (the rebuild waits a moment)
        uint64_t uploaded = 0;               ///< scene generation handed to the host (0 = none)
        uint64_t generation = 0;             ///< bumps with each new `data`
        plans::OrbitCamera cam;
        bool     fitPending = true;
        bool     upToLevel = false;          ///< hide the levels above the current one (look into a floor)
        double   buildSeconds = 0.0;
        // What the last image was made with: it is redrawn only when one of these changes.
        float    lastVP[16] = {};
        int      lastW = 0, lastH = 0;
        uint64_t lastGeneration = ~0ull;
        uint64_t image = 0;
    } view3d;
    PlanView3DHost* view3DHost = nullptr;
    uint64_t view3DKey();                    ///< what the 3D depends on: plan, references, textures, level cut
    void     update3D();
    void     draw3D();

    // ── Partes ──
    void drawMenuBar();
    void drawToolbar();
    void drawToolOptions();
    void drawLevelsAndMaterials();
    void drawCanvas();
    void drawProperties();
    void drawPdfPopup();
    void handleShortcuts();
    void canvasInput(bool hovered, bool active);
    void clickTool(const plans::Vec2& p, bool doubleClick);
    void finishDraft(bool closeIt);
    void cancelDraft() { draft.clear(); measured = -1.0; }

    // Edición
    void deleteSelection();
    void duplicateSelection();
    void rotateSelection(double deg);
    void mirrorSelection(bool vertical);
    void selectAll();
    plans::Vec2 selectionCenter() const;
    plans::Level& curLevel();
    uint32_t addElement(plans::Element e);

    // Diálogos de fichero
    void openDialog();
    void saveAsDialog();
    std::string defaultDir() const;
};
