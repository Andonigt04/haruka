#include "plans/plan_panel.h"

#include "plans/plan_elevation.h"
#include "plans/plan_game.h"
#include "plans/plan_gltf.h"
#include "plans/plan_mesh.h"
#include "plans/plan_view3d.h"

#include <imgui.h>
#include <imgui_internal.h>   // RegisterUserTexture: las texturas las crea el renderer del editor
#include "os/file_dialog.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <future>
#include <memory>
#include <map>

using namespace plans;

namespace {
// Del planeta entero (40 000 km en unos píxeles) a un milímetro (5 px).
constexpr double kMinZoom = 1e-7, kMaxZoom = 5000.0;
constexpr ImU32 kAccent = IM_COL32(46, 125, 215, 255);
constexpr ImU32 kHover = IM_COL32(46, 125, 215, 110);
constexpr ImU32 kDraft = IM_COL32(220, 90, 30, 255);

ImU32 col32(uint32_t rgb, int a = 255) { return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, a); }

const char* toolLabel(int t) {
    static const char* names[] = { "Select (V)", "Line (L)", "Outline (P)", "Rectangle (R)", "Opening (H)", "Point (O)", "Text (T)", "Dimension (D)", "Reference (E)", "Measure (M)", "Road (K)", "Roundabout (U)" };
    return names[t];
}
const char* toolShort(int t) {
    static const char* names[] = { "Select", "Line", "Outline", "Rectangle", "Opening", "Point", "Text", "Dimension", "Reference", "Measure", "Road", "Roundabout" };
    return names[t];
}

// Un combo de materiales (con "ninguno"). Devuelve true si cambió.
bool materialCombo(const char* label, std::string& id, const Plan& plan) {
    const Material* cur = plan.material(id);
    bool changed = false;
    if (ImGui::BeginCombo(label, cur ? cur->name.c_str() : "(none)")) {
        if (ImGui::Selectable("(none)", id.empty())) { id.clear(); changed = true; }
        for (const Material& m : plan.materials) {
            ImGui::PushID(m.id.c_str());
            ImGui::ColorButton("##c", ImVec4(((m.color >> 16) & 0xFF) / 255.f, ((m.color >> 8) & 0xFF) / 255.f, (m.color & 0xFF) / 255.f, 1.f),
                               ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight()));
            ImGui::SameLine();
            if (ImGui::Selectable(m.name.c_str(), m.id == id)) { id = m.id; changed = true; }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    return changed;
}

bool inputString(const char* label, std::string& s, ImGuiInputTextFlags flags = 0) {
    char buf[512];
    std::snprintf(buf, sizeof buf, "%s", s.c_str());
    if (ImGui::InputText(label, buf, sizeof buf, flags)) { s = buf; return true; }
    return false;
}

const char* styleLabel(const std::string& s) {
    if (s == "door") return "Door";
    if (s == "window") return "Window";
    return "Passage";
}
} // namespace

PlanPanel::PlanPanel() { newPlan(); }

PlanPanel::~PlanPanel() {
    // Con el contexto vivo se sueltan del registro (el renderer libera las suyas al cerrarse); sin él, solo la memoria.
    auto drop = [](ImTextureData* t) {
        if (ImGui::GetCurrentContext() && t->RefCount > 0) ImGui::UnregisterUserTexture(t);
        IM_DELETE(t);
    };
    for (auto& kv : refCache) for (auto& tv : kv.second.tex) for (ImTextureData* t : tv.second.mips) drop(t);
    for (auto& kv : imageCache) for (ImTextureData* t : kv.second.mips) drop(t);
    for (ImTextureData* t : retiring) drop(t);
    for (ImTextureData* t : elevation.mips) drop(t);
    for (ImTextureData* t : elevation.detail) drop(t);
    if (elevation.job.valid()) elevation.job.wait();
    if (elevation.detailJob.valid()) elevation.detailJob.wait();
}

void PlanPanel::collectRetired() {
    retiring.erase(std::remove_if(retiring.begin(), retiring.end(), [](ImTextureData* t) {
                       if (t->Status != ImTextureStatus_Destroyed) return false;
                       ImGui::UnregisterUserTexture(t);
                       IM_DELETE(t);
                       return true;
                   }),
                   retiring.end());
}

// ── Documento ───────────────────────────────────────────────────────────────────────────────────────────────────────────────────────

void PlanPanel::newPlan() {
    plan = defaultPlan();
    path.clear();
    dirty = false;
    ++revision;
    undoStack.clear(); redoStack.clear();
    selection.clear(); cancelDraft();
    level = 0;
    viewCenter = { 4.0, 3.0 }; zoom = 40.0; fitPending = false;
    setStatus("New plan");
}

bool PlanPanel::isPlanFile(const std::string& p) {
    return std::filesystem::path(p).extension() == ".plan";
}

bool PlanPanel::open(const std::string& p) {
    backStack.clear();
    Plan q;
    std::string err;
    if (!loadFile(p, q, &err)) { setStatus("Could not open: " + err); return false; }
    plan = std::move(q);
    path = p;
    dirty = false;
    ++revision;
    undoStack.clear(); redoStack.clear();
    selection.clear(); cancelDraft();
    level = 0;
    fitPending = true;
    setStatus("Opened " + p);
    return true;
}

bool PlanPanel::save() {
    if (path.empty()) { saveAsDialog(); return !path.empty() && !dirty; }
    return saveAs(path);
}

bool PlanPanel::saveAs(const std::string& p) {
    std::string target = std::filesystem::absolute(p).lexically_normal().string();
    if (!isPlanFile(target)) target += ".plan";
    // Otra carpeta: las rutas de las referencias se rehacen para que sigan apuntando al mismo fichero.
    const std::string oldBase = baseDir(), newBase = std::filesystem::path(target).parent_path().string();
    Plan out = plan;
    if (oldBase != newBase)
        for (Level& l : out.levels)
            for (Element& e : l.elements)
                if (e.kind == Kind::Ref && !e.ref.empty())
                    e.ref = relativeRefPath(newBase, std::filesystem::absolute(resolveRefPath(oldBase, e.ref)).lexically_normal().string());
    std::string err;
    if (!saveFile(out, target, &err)) { setStatus("Could not save: " + err); return false; }
    plan = std::move(out);
    path = target;
    dirty = false;
    ++revision;
    std::string perr;
    if (!writePreview(target, &perr)) setStatus("Saved " + target + " (no preview: " + perr + ")");
    else setStatus("Saved " + target);
    return true;
}

bool PlanPanel::writePreview(const std::string& planPath, std::string* error) {
    // La de la planta de abajo (el nivel 0): es la que ve quien lo referencia sin pedir otro.
    DrawOptions o = drawOptions();
    o.stack = { std::filesystem::path(planPath).lexically_normal().string() };
    Bounds view;
    const Image img = planPreview(plan, 0, 1024, &view, o);
    return writePng(previewPath(planPath), img, &view, error);
}

void PlanPanel::pushUndo() {
    undoStack.push_back(toJson(plan));
    if (undoStack.size() > 200) undoStack.erase(undoStack.begin());
    redoStack.clear();
}

void PlanPanel::undo() {
    if (undoStack.empty()) return;
    redoStack.push_back(toJson(plan));
    Plan q;
    if (fromJson(undoStack.back(), q)) plan = std::move(q);
    undoStack.pop_back();
    level = std::clamp(level, 0, (int)plan.levels.size() - 1);
    selection.erase(std::remove_if(selection.begin(), selection.end(), [&](uint32_t id) { return !plan.find(id); }), selection.end());
    markChanged();
}

void PlanPanel::redo() {
    if (redoStack.empty()) return;
    undoStack.push_back(toJson(plan));
    Plan q;
    if (fromJson(redoStack.back(), q)) plan = std::move(q);
    redoStack.pop_back();
    level = std::clamp(level, 0, (int)plan.levels.size() - 1);
    selection.erase(std::remove_if(selection.begin(), selection.end(), [&](uint32_t id) { return !plan.find(id); }), selection.end());
    markChanged();
}

std::string PlanPanel::defaultDir() const {
    if (!path.empty()) return std::filesystem::path(path).parent_path().string();
    return projectRoot;
}

void PlanPanel::openDialog() {
    std::string out;
    const std::string dir = defaultDir();
    if (editor_os::openFileDialog("plan", dir.empty() ? nullptr : dir.c_str(), out)) {
        open(out);
    }
}

void PlanPanel::saveAsDialog() {
    std::string out;
    const std::string dir = defaultDir();
    if (editor_os::saveFileDialog("plan", dir.empty() ? nullptr : dir.c_str(), out)) {
        saveAs(out);
    }
}

// ── Referencias ────────────────────────────────────────────────────────────────────────────────────────────────────────────────────

std::string PlanPanel::baseDir() const {
    if (!path.empty()) return std::filesystem::path(path).parent_path().string();
    return projectRoot;
}

void PlanPanel::dropTextures(RefEntry& e) {
    // El renderer puede estar usándolas este frame: se piden borrar y se sueltan cuando lo haya hecho.
    for (auto& kv : e.tex) retire(kv.second.mips);
    e.tex.clear();
}

PlanPanel::RefEntry* PlanPanel::refEntry(const std::string& abs) {
    if (abs.empty()) return nullptr;
    RefEntry& e = refCache[abs];
    // Mirar el disco como mucho una vez por segundo por fichero (un stat): si cambió, se recarga.
    const double now = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0;
    if (now - e.checkedAt < 1.0 && (e.ok || !e.error.empty())) return &e;
    e.checkedAt = now;
    std::error_code ec;
    const auto mt = std::filesystem::last_write_time(abs, ec);
    if (ec) { if (e.ok || e.error != "missing") ++refGeneration; e.ok = false; e.error = "missing"; dropTextures(e); return &e; }
    if (e.ok && mt == e.mtime) return &e;
    ++refGeneration;
    Plan q;
    std::string err;
    dropTextures(e);
    if (!loadFile(abs, q, &err)) { e.ok = false; e.error = err.empty() ? "unreadable" : err; return &e; }
    e.plan = std::move(q); e.ok = true; e.error.clear(); e.mtime = mt;
    return &e;
}

const Plan* PlanPanel::resolveRef(const std::string& abs) {
    RefEntry* e = refEntry(abs);
    return e && e->ok ? &e->plan : nullptr;
}

const PlanPanel::RefEntry::Tex* PlanPanel::refPreview(const std::string& abs, int lv) {
    RefEntry* e = refEntry(abs);
    if (!e || !e->ok) return nullptr;
    RefEntry::Tex& t = e->tex[lv];
    if (!t.mips.empty() || t.tried) return t.mips.empty() ? nullptr : &t;
    t.tried = true;
    // La del fichero si es del nivel 0 y no es más vieja que el plano; si no, se hace aquí (y no se escribe: es de otro plano).
    Image img;
    Bounds view;
    std::error_code ec;
    const std::string png = previewPath(abs);
    const auto pt = std::filesystem::last_write_time(png, ec);
    if (!(lv == 0 && !ec && pt >= e->mtime && readPng(png, img, &view) && view.valid())) {
        DrawOptions o;
        o.resolver = [this](const std::string& a) { return resolveRef(a); };
        o.baseDir = std::filesystem::path(abs).parent_path().string();
        o.stack = { abs };
        img = planPreview(e->plan, std::clamp(lv, 0, (int)e->plan.levels.size() - 1), 1024, &view, o);
    }
    if (img.empty()) return nullptr;
    t.mips = uploadMips(std::move(img));
    t.view = view;
    return &t;
}

std::vector<ImTextureData*> PlanPanel::uploadMips(Image img) {
    // Niveles de detalle hasta 32 px: se pinta el que más se acerca a su tamaño en pantalla (sin parpadeo al alejarse).
    // Un lado de más de 8192 se reduce antes (el límite de textura habitual).
    std::vector<ImTextureData*> mips;
    while (std::max(img.w, img.h) > 8192) img = halve(img);
    for (;;) {
        ImTextureData* td = IM_NEW(ImTextureData)();
        td->Create(ImTextureFormat_RGBA32, img.w, img.h);
        std::memcpy(td->GetPixels(), img.rgba.data(), img.rgba.size());
        td->UseColors = true;
        ImGui::RegisterUserTexture(td);
        mips.push_back(td);
        if (std::max(img.w, img.h) <= 32) break;
        img = halve(img);
    }
    return mips;
}

void PlanPanel::retire(std::vector<ImTextureData*>& mips) {
    for (ImTextureData* t : mips) { t->WantDestroyNextFrame = true; retiring.push_back(t); }
    mips.clear();
}

std::string PlanPanel::textureFile(const std::string& src) {
    if (std::filesystem::path(src).extension() == ".png") return src;
    if (!canBakeTexture || !bakeTexture || !canBakeTexture(src)) return {};
    const std::string png = src + ".png";
    bakedFrom[png] = src;
    return rebakeIfStale(src, png) ? png : std::string();
}

bool PlanPanel::rebakeIfStale(const std::string& src, const std::string& png) {
    std::error_code e1, e2;
    const auto ts = std::filesystem::last_write_time(src, e1);
    const auto tp = std::filesystem::last_write_time(png, e2);
    if (e1) { setStatus("Texture source missing: " + src); return false; }
    if (!e2 && tp >= ts) return true;
    std::string err;
    if (!bakeTexture(src, png, &err)) { setStatus("Could not bake " + src + ": " + err); return false; }
    return true;
}

const PlanPanel::ImageTex* PlanPanel::imageTexture(const std::string& abs) {
    if (abs.empty()) return nullptr;
    ImageTex& t = imageCache[abs];
    const double now = ImGui::GetTime();
    if (now - t.checkedAt < 1.0) return t.mips.empty() ? nullptr : &t;
    t.checkedAt = now;
    if (auto it = bakedFrom.find(abs); it != bakedFrom.end()) rebakeIfStale(it->second, abs);   // its source changed: bake again
    std::error_code ec;
    const auto mt = std::filesystem::last_write_time(abs, ec);
    if (ec) { retire(t.mips); t.error = "missing"; return nullptr; }
    if (!t.mips.empty() && mt == t.mtime) return &t;
    if (t.mips.empty() && mt == t.mtime && !t.error.empty()) return nullptr;   // ya falló con este fichero
    retire(t.mips);
    t.mtime = mt;
    Image img;
    if (!readPng(abs, img, nullptr, &t.error) || img.empty()) return nullptr;
    t.error.clear();
    t.w = img.w; t.h = img.h;
    t.average = averageColor(img);
    t.mips = uploadMips(std::move(img));
    return &t;
}

void PlanPanel::insertImageDialog() {
    if (curLevel().locked) { setStatus("The level is locked"); return; }
    std::string out;
    const std::string dir = defaultDir();
    if (!editor_os::openFileDialog("png", dir.empty() ? nullptr : dir.c_str(), out)) return;
    const std::string abs = std::filesystem::absolute(out).lexically_normal().string();
    Image img;
    std::string err;
    if (!readPng(abs, img, nullptr, &err)) { setStatus("Cannot read the image: " + err); return; }
    // En medio de la vista, a 8 décimas de su ancho, con la proporción de la imagen.
    const Vec2 c = toWorld(canvasX + 0.5f * canvasW, canvasY + 0.5f * canvasH);
    const double w = 0.8 * canvasW / zoom, h = w * img.h / std::max(img.w, 1);
    Element e;
    e.kind = Kind::Image;
    e.name = std::filesystem::path(abs).stem().string();
    e.ref = relativeRefPath(baseDir(), abs);
    e.pts = { { c.x - 0.5 * w, c.y - 0.5 * h }, { c.x + 0.5 * w, c.y + 0.5 * h } };
    selection = { addElement(e) };
}

DrawOptions PlanPanel::drawOptions() {
    DrawOptions o;
    o.color = colorMode;
    o.textures = showTextures;
    o.textureFile = [this](const std::string& src) { return textureFile(src); };
    o.scale = plan.scale;
    o.resolver = [this](const std::string& a) { return resolveRef(a); };
    o.baseDir = baseDir();
    if (!path.empty()) o.stack = { std::filesystem::path(path).lexically_normal().string() };
    return o;
}

void PlanPanel::updateRefExtents() {
    for (Element& e : curLevel().elements) {
        if (e.kind != Kind::Ref) continue;
        const Plan* c = resolveRef(refAbs(e));
        if (!c || c->levels.empty()) continue;
        const Bounds b = levelBounds(*c, std::clamp(e.refLevel, 0, (int)c->levels.size() - 1));
        if (!b.valid()) continue;
        if (length(b.lo - e.extentLo) > 1e-6 || length(b.hi - e.extentHi) > 1e-6) {
            e.extentLo = b.lo; e.extentHi = b.hi;   // derivado del otro plano: sin entrada de deshacer
            markChanged();
        }
    }
}

void PlanPanel::enterRef(const Element& e) {
    if (dirty) { setStatus("Save before entering another plan (Ctrl+S)"); return; }
    const std::string abs = refAbs(e);
    const std::string from = path;
    std::vector<std::string> back = backStack;
    if (!open(abs)) return;
    if (!from.empty()) back.push_back(from);
    backStack = std::move(back);
    level = std::clamp(e.refLevel, 0, (int)plan.levels.size() - 1);
}

void PlanPanel::goBack() {
    if (backStack.empty()) return;
    if (dirty) { setStatus("Save before going back (Ctrl+S)"); return; }
    const std::string to = backStack.back();
    std::vector<std::string> back(backStack.begin(), backStack.end() - 1);
    if (open(to)) backStack = std::move(back);
}

// ── Vista ───────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────

Vec2 PlanPanel::toWorld(float sx, float sy) const {
    return { viewCenter.x + (sx - (canvasX + 0.5f * canvasW)) / zoom, viewCenter.y - (sy - (canvasY + 0.5f * canvasH)) / zoom };
}

void PlanPanel::toScreen(const Vec2& w, float& sx, float& sy) const {
    sx = (float)(canvasX + 0.5 * canvasW + (w.x - viewCenter.x) * zoom);
    sy = (float)(canvasY + 0.5 * canvasH - (w.y - viewCenter.y) * zoom);
}

void PlanPanel::fitView() {
    Bounds b = levelBounds(plan, level);
    if (lookOnly()) b = Bounds{};   // a plan level seen from a side: only the elevation counts
    if (lookNow() != "plan" && elevation.show && elevation.view == lookNow() && elevation.extent.valid()) {
        b.add(elevation.extent.lo); b.add(elevation.extent.hi);
    }
    if (!b.valid()) { b.add({ -2, -2 }); b.add({ 10, 8 }); }
    const Vec2 s = b.size();
    viewCenter = b.center();
    zoom = std::clamp(0.85 * std::min(canvasW / std::max(s.x, 0.5), canvasH / std::max(s.y, 0.5)), kMinZoom, kMaxZoom);
}

std::string PlanPanel::lookNow() { return curLevel().isView() ? curLevel().view : look; }
bool PlanPanel::lookOnly() { return !curLevel().isView() && look != "plan"; }

void PlanPanel::setLook(const std::string& v) {
    look = v;
    if (lookNow() == v) return;
    // Plan: back to a plan level (the topmost below the current); a side: its view level if there is one, to edit it.
    finishDraft(false); cancelDraft(); selection.clear();
    if (v == "plan") {
        for (int i = level; i >= 0; --i) if (!plan.levels[(size_t)i].isView()) { level = i; return; }
        for (int i = 0; i < (int)plan.levels.size(); ++i) if (!plan.levels[(size_t)i].isView()) { level = i; return; }
        return;
    }
    for (int i = 0; i < (int)plan.levels.size(); ++i) if (plan.levels[(size_t)i].view == v) { level = i; return; }
    for (int i = level; i >= 0; --i) if (!plan.levels[(size_t)i].isView()) { level = i; return; }   // else: look only, from a plan level
}

void PlanPanel::updateElevation() {
    const std::string want = lookNow();
    // A finished job: its image replaces the one shown.
    if (elevation.job.valid() && elevation.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        Elevation::Result r = elevation.job.get();
        const bool firstOfView = elevation.view != r.view;
        retire(elevation.mips);
        if (elevation.textures != r.textures) retire(elevation.detail);   // made with the other texture setting
        elevation.mips = r.img.empty() ? std::vector<ImTextureData*>{} : uploadMips(std::move(r.img));
        elevation.extent = r.extent;
        elevation.prims = std::move(r.prims);
        elevation.view = r.view; elevation.revision = r.revision; elevation.refGeneration = r.refGeneration; elevation.textures = r.textures;
        // Just switched to this side with nothing drawn on it: frame what it shows.
        if (firstOfView && want == r.view && (lookOnly() || curLevel().elements.empty())) fitView();
    }
    if (want == "plan" || !elevation.show || elevation.job.valid()) return;
    if (elevation.view == want && elevation.revision == revision && elevation.refGeneration == refGeneration && elevation.textures == showTextures) return;
    // A new job: on its own copy of the plan, loading referenced plans itself (the panel's cache is not for threads).
    namespace fs = std::filesystem;
    const std::string self = path.empty() ? std::string() : fs::absolute(path).lexically_normal().string();
    const std::string baseDir = path.empty() ? projectRoot : fs::path(self).parent_path().string();
    TextureLookup tex;
    if (showTextures) tex = [cache = elevationTextures](const std::string& p) { return cache->get(p); };
    elevation.job = std::async(std::launch::async, [copy = plan, self, baseDir, view = want, rev = revision, gen = refGeneration, tex, textures = showTextures]() {
        Elevation::Result r;
        r.view = view; r.revision = rev; r.refGeneration = gen; r.textures = textures;
        std::map<std::string, std::unique_ptr<Plan>> loaded;
        MeshOptions o;
        o.resolver = [&loaded](const std::string& abs) -> const Plan* {
            auto& p = loaded[abs];
            if (!p) { p = std::make_unique<Plan>(); if (!loadFile(abs, *p)) { p.reset(); return nullptr; } }
            return p.get();
        };
        o.baseDir = baseDir;
        o.planKey = self;
        if (!self.empty()) o.stack = { self };
        auto shared = std::make_shared<const std::vector<Prim>>(elevationDrawing(planMesh(copy, o), view, 15.0, true));
        r.prims = shared;
        const std::vector<Prim>& prims = *shared;
        Bounds b;
        for (const Prim& p : prims) for (const Vec2& q : p.pts) b.add(q);
        if (!b.valid()) return r;
        const double pad = 0.01 * std::max(b.size().x, b.size().y) + 0.05;
        b.add({ b.lo.x - pad, b.lo.y - pad }); b.add({ b.hi.x + pad, b.hi.y + pad });
        constexpr int kMaxPx = 4096;
        r.img = rasterize(prims, b, kMaxPx, copy.scale, tex);
        if (r.img.empty()) return r;
        // What the image covers: from the top-left of `b`, whole pixels (rasterize rounds the size up).
        const double ppm = kMaxPx / std::max(std::max(b.size().x, b.size().y), 1e-6);
        r.extent.add({ b.lo.x, b.hi.y - r.img.h / ppm });
        r.extent.add({ b.lo.x + r.img.w / ppm, b.hi.y });
        return r;
    });
    elevation.scale = plan.scale;
}

uint64_t PlanPanel::view3DKey() {
    uint64_t k = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { k = (k ^ v) * 1099511628211ull; };
    mix(revision); mix(refGeneration); mix(showTextures ? 1 : 0); mix(view3d.upToLevel ? (uint64_t)level + 1 : 0);
    for (const Level& L : plan.levels) mix(L.visible ? 1 : 2);   // hiding a level is not an edit of the plan
    return k;
}

void PlanPanel::update3D() {
    View3D& V = view3d;
    if (V.job.valid() && V.job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        View3D::Result r = V.job.get();
        // The data's origin is the centre of what it holds: keep looking at the same place when it moves.
        if (V.data && r.data) {
            const Vec3 d{ V.data->origin.x - r.data->origin.x, V.data->origin.y - r.data->origin.y, V.data->origin.z - r.data->origin.z };
            V.cam.target = { V.cam.target.x + d.x, V.cam.target.y + d.y, V.cam.target.z + d.z };
        }
        V.data = r.data;
        V.built = r.key;
        V.buildSeconds = r.seconds;
        ++V.generation;
        if (V.fitPending && V.data && !V.data->empty()) { V.cam.fit(V.data->lo, V.data->hi, V.lastH > 0 ? (double)V.lastW / V.lastH : 1.0); V.fitPending = false; }
    }
    if (V.data && view3DHost && V.uploaded != V.generation) { view3DHost->setScene(V.data); V.uploaded = V.generation; }
    if (V.job.valid()) return;
    const uint64_t key = view3DKey();
    if (key == V.built) return;
    const double now = ImGui::GetTime();
    if (key != V.wanted) { V.wanted = key; V.wantedAt = now; }
    if (V.data && now - V.wantedAt < 0.3) return;   // still changing: wait for a pause (the first build goes at once)
    namespace fs = std::filesystem;
    const std::string self = path.empty() ? std::string() : fs::absolute(path).lexically_normal().string();
    const std::string base = path.empty() ? projectRoot : fs::path(self).parent_path().string();
    Plan copy = plan;
    if (V.upToLevel && level >= 0 && level < (int)copy.levels.size()) {
        const double top = copy.levels[(size_t)level].elevation;
        for (Level& L : copy.levels) if (!L.isView() && L.elevation > top + 1e-6) L.visible = false;
    }
    TextureLookup tex;
    if (showTextures) tex = [cache = elevationTextures](const std::string& p) { return cache->get(p); };
    V.job = std::async(std::launch::async, [copy = std::move(copy), self, base, key, tex]() {
        const auto t0 = std::chrono::steady_clock::now();
        View3D::Result r;
        r.key = key;
        std::map<std::string, std::unique_ptr<Plan>> loaded;
        MeshOptions o;
        o.resolver = [&loaded](const std::string& abs) -> const Plan* {
            auto& p = loaded[abs];
            if (!p) { p = std::make_unique<Plan>(); if (!loadFile(abs, *p)) { p.reset(); return nullptr; } }
            return p.get();
        };
        o.baseDir = base;
        o.planKey = self;
        o.laid = false;   // a preview: walls as blocks in their textures, not every brick (that is the game's model)
        if (!self.empty()) o.stack = { self };
        r.data = std::make_shared<const View3DData>(view3DData(planMesh(copy, o), tex));
        r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return r;
    });
}

void PlanPanel::draw3D() {
    update3D();
    View3D& V = view3d;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 sz = ImGui::GetContentRegionAvail();
    const float statusH = ImGui::GetFrameHeightWithSpacing() + 2.0f;
    sz.y = std::max(sz.y - statusH, 50.0f);
    sz.x = std::max(sz.x, 50.0f);
    const ImVec2 p1(p0.x + sz.x, p0.y + sz.y);
    ImGui::InvisibleButton("##view3d", sz, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    const ImGuiIO& io = ImGui::GetIO();
    // Mouse: drag to turn, Shift+drag or the middle button to move, the wheel to come closer, double click to see it all.
    if (active) {
        const ImVec2 d = io.MouseDelta;
        const bool panning = ImGui::IsMouseDown(ImGuiMouseButton_Middle) || io.KeyShift;
        if (d.x != 0.0f || d.y != 0.0f) {
            if (panning) V.cam.pan(d.x, d.y, sz.y);
            else V.cam.orbit(-0.35 * d.x, 0.35 * d.y);
        }
    }
    if (hovered && io.MouseWheel != 0.0f) V.cam.zoom(io.MouseWheel);
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && V.data) V.cam.fit(V.data->lo, V.data->hi, (double)sz.x / sz.y);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!view3DHost) {
        dl->AddRectFilled(p0, p1, IM_COL32(204, 214, 227, 255));
        dl->AddText(ImVec2(p0.x + 10, p0.y + 10), IM_COL32(60, 60, 70, 255), "No 3D renderer in this editor.");
    } else {
        // Drawn again only when something it shows changed (the camera, the size, the plan).
        const float sx = io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
        const float sy = io.DisplayFramebufferScale.y > 0.0f ? io.DisplayFramebufferScale.y : 1.0f;
        const int w = (int)(sz.x * sx), h = (int)(sz.y * sy);
        float vp[16];
        V.cam.viewProj((double)sz.x / sz.y, vp);
        if (!V.image || w != V.lastW || h != V.lastH || V.lastGeneration != V.generation || std::memcmp(vp, V.lastVP, sizeof vp) != 0) {
            // The sun from the south-east, high: walls facing south and east lit, the others in shade.
            const float sun[3] = { 0.42f, -0.55f, 0.72f };
            V.image = view3DHost->render(w, h, vp, sun);
            V.lastW = w; V.lastH = h; V.lastGeneration = V.generation;
            std::memcpy(V.lastVP, vp, sizeof vp);
        }
        if (V.image) dl->AddImage(ImTextureRef((ImTextureID)V.image), p0, p1, ImVec2(0, 1), ImVec2(1, 0));   // GL images start at the bottom
    }
    // The axes, bottom left: where east, north and up are (the camera's right and up seen from them).
    {
        const Vec3 e = V.cam.eye(), t = V.cam.target;
        Vec3 f{ t.x - e.x, t.y - e.y, t.z - e.z };
        const double fl = std::max(std::sqrt(f.x * f.x + f.y * f.y + f.z * f.z), 1e-12);
        f = { f.x / fl, f.y / fl, f.z / fl };
        Vec3 r{ f.y, -f.x, 0.0 };                       // forward × up(z)
        const double rl = std::max(std::sqrt(r.x * r.x + r.y * r.y), 1e-12);
        r = { r.x / rl, r.y / rl, 0.0 };
        const Vec3 u{ r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x };
        const ImVec2 c(p0.x + 34.0f, p1.y - 34.0f);
        struct Ax { Vec3 d; ImU32 col; const char* name; } axes[] = {
            { { 1, 0, 0 }, IM_COL32(200, 60, 60, 255), "E" }, { { 0, 1, 0 }, IM_COL32(60, 150, 60, 255), "N" }, { { 0, 0, 1 }, IM_COL32(60, 90, 200, 255), "Z" } };
        for (const Ax& a : axes) {
            const double X = a.d.x * r.x + a.d.y * r.y + a.d.z * r.z, Y = a.d.x * u.x + a.d.y * u.y + a.d.z * u.z;
            const ImVec2 q(c.x + (float)(X * 24.0), c.y - (float)(Y * 24.0));
            dl->AddLine(c, q, a.col, 2.0f);
            dl->AddText(ImVec2(q.x + 2.0f, q.y - 7.0f), a.col, a.name);
        }
    }
    if (V.job.valid()) dl->AddText(ImVec2(p0.x + 8, p0.y + 6), IM_COL32(40, 40, 50, 255), V.data ? "updating..." : "building the 3D...");

    // The bar under it.
    if (ImGui::SmallButton("Fit") && V.data) V.cam.fit(V.data->lo, V.data->hi, (double)sz.x / sz.y);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("See the whole plan (or double click the view)");
    ImGui::SameLine();
    if (ImGui::Checkbox("Up to this level", &V.upToLevel)) {}
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Hide the levels above the current one: look into this floor");
    ImGui::SameLine();
    if (V.data) ImGui::TextDisabled("%zu triangles · %.2f s · drag: turn · Shift/middle drag: move · wheel: zoom", V.data->triangles(), V.buildSeconds);
    else ImGui::TextDisabled("drag: turn · Shift/middle drag: move · wheel: zoom");
}

void PlanPanel::updateElevationDetail(const Bounds& onScreen) {
    Elevation& E = elevation;
    if (E.detailJob.valid() && E.detailJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        Elevation::Detail d = E.detailJob.get();
        retire(E.detail);
        if (!d.img.empty()) E.detail = uploadMips(std::move(d.img));
        E.detailExtent = d.extent; E.detailRevision = d.revision; E.detailView = d.view;
    }
    // The view moved: wait until it settles (a detail per frame of a drag would be wasted).
    const double now = ImGui::GetTime();
    if (zoom != E.lastZoom || viewCenter.x != E.lastCenter.x || viewCenter.y != E.lastCenter.y) {
        E.lastZoom = zoom; E.lastCenter = viewCenter; E.viewChangedAt = now;
    }
    if (E.detailJob.valid() || !E.prims || E.mips.empty() || now - E.viewChangedAt < 0.25) return;
    const double imagePpm = E.mips[0]->Width / std::max(E.extent.size().x, 1e-9);
    if (zoom <= imagePpm * 1.2) return;   // the image is sharp enough
    // A detail already made for this: kept while it covers the screen at (almost) the screen's resolution.
    const bool fresh = E.detailRevision == E.revision && E.detailView == E.view && !E.detail.empty();
    if (fresh) {
        const double detailPpm = E.detail[0]->Width / std::max(E.detailExtent.size().x, 1e-9);
        const bool covers = E.detailExtent.lo.x <= onScreen.lo.x && E.detailExtent.lo.y <= onScreen.lo.y &&
                            E.detailExtent.hi.x >= onScreen.hi.x && E.detailExtent.hi.y >= onScreen.hi.y;
        if (covers && detailPpm >= zoom * 0.8) return;
    }
    // The screen and a margin around it (a little panning stays sharp), at the screen's resolution.
    Bounds want;
    const Vec2 c = onScreen.center(), h = onScreen.size() * 0.75;
    want.add(c - h); want.add(c + h);
    const int maxPx = (int)std::clamp(std::max(want.size().x, want.size().y) * zoom, 64.0, 8192.0);
    TextureLookup tex;
    if (E.textures) tex = [cache = elevationTextures](const std::string& p) { return cache->get(p); };
    E.detailJob = std::async(std::launch::async, [prims = E.prims, want, maxPx, scale = E.scale, rev = E.revision, view = E.view, tex]() {
        Elevation::Detail d;
        d.revision = rev; d.view = view;
        d.img = rasterize(*prims, want, maxPx, scale, tex);
        if (d.img.empty()) return d;
        const double ppm = maxPx / std::max(std::max(want.size().x, want.size().y), 1e-6);
        d.extent.add({ want.lo.x, want.hi.y - d.img.h / ppm });
        d.extent.add({ want.lo.x + d.img.w / ppm, want.hi.y });
        return d;
    });
}

Level& PlanPanel::curLevel() {
    level = std::clamp(level, 0, (int)plan.levels.size() - 1);
    return plan.levels[(size_t)level];
}

uint32_t PlanPanel::addElement(Element e) {
    pushUndo();
    e.id = plan.newId();
    curLevel().elements.push_back(std::move(e));
    markChanged();
    return curLevel().elements.back().id;
}

// ── Selección y edición ─────────────────────────────────────────────────────────────────────────────────────────────────────────────

bool PlanPanel::isSelected(uint32_t id) const { return std::find(selection.begin(), selection.end(), id) != selection.end(); }

void PlanPanel::select(uint32_t id, bool additive) {
    if (!additive) selection.clear();
    if (id == 0) return;
    auto it = std::find(selection.begin(), selection.end(), id);
    if (it != selection.end()) { if (additive) selection.erase(it); }
    else selection.push_back(id);
}

void PlanPanel::selectAll() {
    selection.clear();
    for (const Element& e : curLevel().elements) selection.push_back(e.id);
}

Vec2 PlanPanel::selectionCenter() const {
    Bounds b;
    for (uint32_t id : selection) if (const Element* e = plan.find(id)) b.add(elementBounds(plan, *e));
    return b.valid() ? b.center() : Vec2{};
}

void PlanPanel::deleteSelection() {
    if (selection.empty()) return;
    pushUndo();
    // Con una línea se van sus huecos.
    std::vector<uint32_t> gone = selection;
    for (const Level& l : plan.levels)
        for (const Element& e : l.elements)
            if (e.kind == Kind::Opening && std::find(selection.begin(), selection.end(), e.host) != selection.end()) gone.push_back(e.id);
    for (Level& l : plan.levels)
        l.elements.erase(std::remove_if(l.elements.begin(), l.elements.end(),
                                        [&](const Element& e) { return std::find(gone.begin(), gone.end(), e.id) != gone.end(); }),
                         l.elements.end());
    selection.clear();
    markChanged();
}

void PlanPanel::duplicateSelection() {
    if (selection.empty()) return;
    pushUndo();
    const Vec2 off{ plan.grid > 0 ? plan.grid * 2 : 1.0, -(plan.grid > 0 ? plan.grid * 2 : 1.0) };
    std::map<uint32_t, uint32_t> remap;
    std::vector<Element> copies;
    Level& L = curLevel();
    for (const Element& e : L.elements)
        if (isSelected(e.id) && e.kind != Kind::Opening) {
            Element c = e;
            c.id = plan.newId();
            translateElement(c, off);
            remap[e.id] = c.id;
            copies.push_back(c);
        }
    // Los huecos: con su línea si se copió; uno suelto, en la misma línea un poco más allá.
    for (const Element& e : L.elements)
        if (isSelected(e.id) || (e.kind == Kind::Opening && remap.count(e.host))) {
            if (e.kind != Kind::Opening) continue;
            Element c = e;
            c.id = plan.newId();
            if (remap.count(e.host)) c.host = remap[e.host];
            else c.along += e.width + 0.2;
            copies.push_back(c);
        }
    selection.clear();
    for (Element& c : copies) { selection.push_back(c.id); L.elements.push_back(std::move(c)); }
    markChanged();
}

void PlanPanel::rotateSelection(double deg) {
    if (selection.empty()) return;
    pushUndo();
    const Vec2 c = selectionCenter();
    for (uint32_t id : selection) if (Element* e = plan.find(id)) rotateElement(*e, c, deg);
    markChanged();
}

void PlanPanel::mirrorSelection(bool vertical) {
    if (selection.empty()) return;
    pushUndo();
    const Vec2 c = selectionCenter();
    for (uint32_t id : selection)
        if (Element* e = plan.find(id)) {
            mirrorElement(*e, c, vertical);
            // Una línea en espejo cambia de lado: sus huecos abren hacia el otro.
            if (e->kind == Kind::Line)
                for (Level& l : plan.levels) for (Element& o : l.elements) if (o.kind == Kind::Opening && o.host == e->id) o.flip = !o.flip;
        }
    markChanged();
}

// ── Dibujar con las herramientas ────────────────────────────────────────────────────────────────────────────────────────────────────

void PlanPanel::finishDraft(bool closeIt) {
    if (tool == Tool::Line && draft.size() >= 2) {
        Element e;
        e.kind = Kind::Line; e.pts = draft; e.closed = closeIt && draft.size() >= 3;
        e.thickness = toolThickness; e.height = toolHeight; e.material = toolLineMaterial;
        selection = { addElement(e) };
        // The wall is cut where it meets the others (and theirs where they meet it): "la pared se corta antes de ponerse".
        if (e.thickness > 0.0) trimWallJunctions(curLevel(), selection.front());
    } else if (tool == Tool::Outline && draft.size() >= 3) {
        Element e;
        e.kind = Kind::Outline; e.pts = draft; e.material = toolOutlineMaterial;
        selection = { addElement(e) };
    } else if (tool == Tool::Road && draft.size() >= 2) {
        // A ROAD: a line with `data.road` — drawn, shown in 3D and exported as a road (plan_roads.h), never as a wall.
        static const char* kinds[] = { "principal", "secundaria", "general", "urbana" };
        Element e;
        e.kind = Kind::Line; e.pts = draft; e.closed = closeIt && draft.size() >= 3;
        e.thickness = std::max(1.0, toolRoadWidth); e.material = toolRoadMaterial;
        e.data["road"] = kinds[std::clamp(toolRoadKind, 0, 3)];
        if (!toolRoadEdge.empty()) { e.data["edge"] = toolRoadEdge; e.data["edgeWidth"] = std::to_string(toolRoadEdgeWidth); }
        if (toolRoadRadius > 0.0) e.data["radius"] = std::to_string(toolRoadRadius);
        if (toolRoadJunctionRadius > 0.0) e.data["junctionRadius"] = std::to_string(toolRoadJunctionRadius);
        selection = { addElement(e) };
    }
    draft.clear();
}

void PlanPanel::clickTool(const Vec2& p, bool doubleClick) {
    Level& L = curLevel();
    if (L.locked && tool != Tool::Measure) { setStatus("The level is locked"); return; }
    switch (tool) {
    case Tool::Line:
    case Tool::Road:
    case Tool::Outline: {
        if (doubleClick) { finishDraft(false); return; }
        // Clic en el primer punto: se cierra.
        if (draft.size() >= 3 && length(p - draft.front()) < 6.0 / zoom) { finishDraft(true); return; }
        if (draft.empty() || length(p - draft.back()) > 1e-9) draft.push_back(p);
        break;
    }
    case Tool::Rect: {
        if (draft.empty()) { draft.push_back(p); break; }
        const Vec2 a = draft[0];
        if (std::abs(p.x - a.x) < 1e-6 || std::abs(p.y - a.y) < 1e-6) break;
        Element e;
        e.pts = { a, { p.x, a.y }, p, { a.x, p.y } };
        if (rectAs == 0) { e.kind = Kind::Outline; e.material = toolOutlineMaterial; }
        else { e.kind = Kind::Line; e.closed = true; e.thickness = toolThickness; e.height = toolHeight; e.material = toolLineMaterial; }
        selection = { addElement(e) };
        if (e.kind == Kind::Line && e.thickness > 0.0) trimWallJunctions(curLevel(), selection.front());
        draft.clear();
        break;
    }
    case Tool::Opening: {
        // En la línea con grosor más cercana del nivel.
        const Element* host = nullptr;
        double best = 1e300;
        for (const Element& e : L.elements) {
            if (e.kind != Kind::Line || e.thickness <= 0.0) continue;
            const double d = distToPolyline(p, e.pts, e.closed && e.pts.size() >= 3);
            if (d <= std::max(0.5 * e.thickness, 6.0 / zoom) && d < best) { best = d; host = &e; }
        }
        if (!host) { setStatus("An opening goes on a line with thickness"); break; }
        const double along = openingAlongAt(*host, p, toolOpeningWidth);
        if (along < 0.0) { setStatus("The opening does not fit on that line"); break; }
        Element e;
        e.kind = Kind::Opening; e.host = host->id; e.along = along; e.width = toolOpeningWidth; e.style = toolOpeningStyle;
        e.height = toolOpeningHeight; e.base = toolOpeningBase;
        // Abre hacia el lado del cursor.
        const OpeningFrame f = openingFrame(e, *host);
        if (f.valid && dot(p - f.center, f.normal) < 0.0) e.flip = true;
        selection = { addElement(e) };
        break;
    }
    case Tool::Point: {
        Element e;
        e.kind = Kind::Point; e.pts = { p }; e.width = toolPointWidth;
        selection = { addElement(e) };
        break;
    }
    case Tool::Text: {
        Element e;
        e.kind = Kind::Text; e.pts = { p }; e.text = toolText[0] ? toolText : "Text"; e.textSize = toolTextSize;
        selection = { addElement(e) };
        break;
    }
    case Tool::Dimension: {
        if (draft.size() < 2) { if (draft.empty() || length(p - draft.back()) > 1e-9) draft.push_back(p); break; }
        // El tercer clic: a qué distancia (y de qué lado) va la línea de cota.
        Element e;
        e.kind = Kind::Dimension; e.pts = { draft[0], draft[1] };
        const Vec2 d = normalize(draft[1] - draft[0]);
        e.offset = dot(p - draft[0], perp(d));
        if (std::abs(e.offset) < 1e-6) e.offset = 0.8;
        selection = { addElement(e) };
        draft.clear();
        break;
    }
    case Tool::Ref: {
        if (toolRefPath.empty()) { setStatus("Pick the plan first (...)"); break; }
        const Plan* c = resolveRef(toolRefPath);
        if (!c) { setStatus("Cannot open " + toolRefPath); break; }
        if (!path.empty() && std::filesystem::path(toolRefPath).lexically_normal() == std::filesystem::path(path).lexically_normal()) {
            setStatus("A plan cannot contain itself"); break;
        }
        Element e;
        e.kind = Kind::Ref; e.pts = { p };
        e.ref = relativeRefPath(baseDir(), toolRefPath);
        e.refLevel = std::clamp(toolRefLevel, 0, (int)c->levels.size() - 1);
        e.name = c->name;
        const Bounds b = levelBounds(*c, e.refLevel);
        if (b.valid()) { e.extentLo = b.lo; e.extentHi = b.hi; }
        selection = { addElement(e) };
        break;
    }
    case Tool::Roundabout: {
        // First click: the centre; the second: the ring's radius (to its axis).
        if (draft.empty()) { draft.push_back(p); break; }
        const double R = length(p - draft[0]);
        if (R < 0.5 * toolRoadWidth + 1.0) { setStatus("The ring is narrower than its own road: click farther from the centre"); break; }
        static const char* kinds[] = { "principal", "secundaria", "general", "urbana" };
        Element e;
        e.kind = Kind::Line; e.closed = true; e.name = "Roundabout";
        e.pts = roundaboutPoints(draft[0], R);
        e.thickness = std::max(1.0, toolRoadWidth); e.material = toolRoadMaterial;
        e.data["road"] = kinds[std::clamp(toolRoadKind, 0, 3)];
        e.data["roundabout"] = "1";
        if (!toolRoadEdge.empty()) { e.data["edge"] = toolRoadEdge; e.data["edgeWidth"] = std::to_string(toolRoadEdgeWidth); }
        draft.clear();
        selection = { addElement(e) };
        break;
    }
    case Tool::Measure: {
        if (draft.size() >= 2) draft.clear();
        draft.push_back(p);
        if (draft.size() == 2) {
            measured = length(draft[1] - draft[0]);
            setStatus("Distance " + formatLength(measured) + " m");
        }
        break;
    }
    case Tool::Select: break;
    }
}

// ── Atajos ──────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────

void PlanPanel::handleShortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || io.WantTextInput) return;
    const bool ctrl = io.KeyCtrl;
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) { if (io.KeyShift) redo(); else undo(); }
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) redo();
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) save();
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) duplicateSelection();
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) selectAll();
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_N, false)) newPlan();
    if (ctrl) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) { if (!draft.empty()) cancelDraft(); else selection.clear(); }
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) finishDraft(false);
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) {
        if (!draft.empty() && ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) draft.pop_back();   // quita el último punto
        else deleteSelection();
    }
    struct K { ImGuiKey k; Tool t; };
    const K keys[] = { { ImGuiKey_V, Tool::Select }, { ImGuiKey_L, Tool::Line }, { ImGuiKey_P, Tool::Outline }, { ImGuiKey_R, Tool::Rect },
                       { ImGuiKey_H, Tool::Opening }, { ImGuiKey_O, Tool::Point }, { ImGuiKey_T, Tool::Text }, { ImGuiKey_D, Tool::Dimension },
                       { ImGuiKey_E, Tool::Ref }, { ImGuiKey_M, Tool::Measure }, { ImGuiKey_K, Tool::Road }, { ImGuiKey_U, Tool::Roundabout } };
    for (const K& k : keys)
        if (ImGui::IsKeyPressed(k.k, false)) { if (tool != k.t) { finishDraft(false); cancelDraft(); } tool = k.t; }
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) fitView();
    if (ImGui::IsKeyPressed(ImGuiKey_G, false)) snapGrid = !snapGrid;
}

// ── La ventana ──────────────────────────────────────────────────────────────────────────────────────────────────────────────────────

void PlanPanel::draw() {
    std::string title = "Plans - " + (path.empty() ? std::string("unsaved") : std::filesystem::path(path).filename().string());
    if (dirty) title += " *";
    title += "###plans";
    ImGui::SetNextWindowSize(ImVec2(1200, 760), ImGuiCond_FirstUseEver);
    collectRetired();
    if (!ImGui::Begin(title.c_str(), nullptr, ImGuiWindowFlags_MenuBar)) { ImGui::End(); return; }
    handleShortcuts();
    drawMenuBar();
    drawToolbar();
    drawToolOptions();

    const float leftW = 230.0f, rightW = 270.0f;
    ImGui::BeginChild("##left", ImVec2(leftW, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
    drawLevelsAndMaterials();
    ImGui::EndChild();
    ImGui::SameLine();
    const float avail = ImGui::GetContentRegionAvail().x;
    ImGui::BeginChild("##canvasArea", ImVec2(std::max(avail - rightW - ImGui::GetStyle().ItemSpacing.x, 100.0f), 0), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (show == Show::Plan2D) drawCanvas();
    else if (show == Show::View3D) draw3D();
    else {
        // Side by side, the split movable (the 2D child resizes).
        const ImGuiWindowFlags still = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
        const float half = 0.5f * (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x);
        ImGui::SetNextWindowSizeConstraints(ImVec2(120.0f, -1.0f), ImVec2(ImGui::GetContentRegionAvail().x - 120.0f, -1.0f));
        ImGui::BeginChild("##view2d", ImVec2(std::max(half, 100.0f), 0), ImGuiChildFlags_ResizeX, still);
        drawCanvas();
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("##view3d", ImVec2(0, 0), ImGuiChildFlags_None, still);
        draw3D();
        ImGui::EndChild();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##right", ImVec2(0, 0), ImGuiChildFlags_Borders);
    drawProperties();
    ImGui::EndChild();

    drawPdfPopup();
    drawNewTemplatePopup();
    ImGui::End();
}

void PlanPanel::drawMenuBar() {
    if (!ImGui::BeginMenuBar()) return;
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New", "Ctrl+N")) newPlan();
        if (ImGui::MenuItem("Open...")) openDialog();
        if (ImGui::MenuItem("Save", "Ctrl+S")) save();
        if (ImGui::MenuItem("Save as...")) saveAsDialog();
        if (ImGui::MenuItem("Insert background image...")) insertImageDialog();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("A map or scanned plan (PNG) to trace over");
        ImGui::Separator();
        if (ImGui::MenuItem("Export to PDF...")) {
            pdfPopup = true;
            pdfOpts.look = lookNow();   // what is on the canvas
            pdfLevels.assign(plan.levels.size(), 0);
            for (size_t i = 0; i < plan.levels.size(); ++i) pdfLevels[i] = plan.levels[i].visible ? 1 : 0;
            if (!pdfPath[0]) {
                std::string base = path.empty() ? (projectRoot.empty() ? std::string("plan") : projectRoot + "/plan")
                                                : (std::filesystem::path(path).parent_path() / std::filesystem::path(path).stem()).string();
                std::snprintf(pdfPath, sizeof pdfPath, "%s.pdf", base.c_str());
            }
        }
        if (ImGui::MenuItem("Export to 3D...")) export3DDialog();
        if (ImGui::MenuItem("Export to game...", nullptr, false, !path.empty())) exportGameDialog();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Each plan used becomes ONE model (3 levels of detail, a collision mesh) placed where it is used,\n"
                              "as ordinary world objects (objects.json) on the game's planet, through the georeferenced plan that contains this one.\n"
                              "Save the plan first.");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("One .glb per object (each template once, shared by its placements) + scene.json + scene.glb");
        ImGui::EndMenu();
    }
    if (!backStack.empty()) {
        const std::string up = std::filesystem::path(backStack.back()).stem().string();
        if (ImGui::MenuItem(("<- Back to " + up).c_str())) goBack();
    }
    if (ImGui::BeginMenu("Edit")) {
        if (ImGui::MenuItem("Undo", "Ctrl+Z", false, !undoStack.empty())) undo();
        if (ImGui::MenuItem("Redo", "Ctrl+Y", false, !redoStack.empty())) redo();
        ImGui::Separator();
        const bool any = !selection.empty();
        if (ImGui::MenuItem("Select all", "Ctrl+A")) selectAll();
        if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, any)) duplicateSelection();
        if (ImGui::MenuItem("Delete", "Del", false, any)) deleteSelection();
        if (ImGui::MenuItem("Rotate 90°", nullptr, false, any)) rotateSelection(90.0);
        if (ImGui::MenuItem("Rotate -90°", nullptr, false, any)) rotateSelection(-90.0);
        if (ImGui::MenuItem("Mirror left-right", nullptr, false, any)) mirrorSelection(true);
        if (ImGui::MenuItem("Mirror top-bottom", nullptr, false, any)) mirrorSelection(false);
        ImGui::Separator();
        if (ImGui::MenuItem("Make template from selection...", nullptr, false, any)) {
            newTemplatePopup = true; newTemplateFromSelection = true; newTemplateName[0] = 0;
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        if (ImGui::MenuItem("Frame all", "F")) fitView();
        ImGui::MenuItem("Colour mode", nullptr, &colorMode);
        ImGui::MenuItem("Textures", nullptr, &showTextures, colorMode || lookNow() != "plan");   // the elevation is always in colour
        ImGui::MenuItem("Level below in grey", nullptr, &ghostBelow);
        ImGui::MenuItem("Elevation under views", nullptr, &elevation.show);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("On a front or side view level: the whole plan in 3D (what the export writes) seen from that side");
        ImGui::MenuItem("Grid", nullptr, &showGrid);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Plan")) {
        ImGui::SetNextItemWidth(220);
        if (inputString("Name", plan.name)) markChanged();
        if (ImGui::IsItemActivated()) pushUndo();
        ImGui::SetNextItemWidth(220);
        if (inputString("Author", plan.author)) markChanged();
        if (ImGui::IsItemActivated()) pushUndo();
        ImGui::SetNextItemWidth(220);
        if (ImGui::BeginCombo("Working scale", ("1:" + std::to_string(plan.scale)).c_str())) {
            for (int s : standardScales())
                if (ImGui::Selectable(("1:" + std::to_string(s)).c_str(), s == plan.scale)) { pushUndo(); plan.scale = s; markChanged(); }
            ImGui::EndCombo();
        }
        ImGui::SetNextItemWidth(220);
        double g = plan.grid;
        if (ImGui::InputDouble("Grid (m)", &g, 0.0, 0.0, "%.3f") && g > 0.0) { plan.grid = g; markChanged(); }
        if (ImGui::IsItemActivated()) pushUndo();
        ImGui::EndMenu();
    }
    ImGui::EndMenuBar();
}

void PlanPanel::drawToolbar() {
    for (int t = 0; t <= (int)Tool::Roundabout; ++t) {
        if (t) ImGui::SameLine();
        const bool on = (int)tool == t;
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (ImGui::Button(toolShort(t))) { if ((int)tool != t) { finishDraft(false); cancelDraft(); } tool = (Tool)t; }
        if (on) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", toolLabel(t));
    }
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine(); ImGui::Checkbox("Grid", &snapGrid);
    ImGui::SameLine(); ImGui::Checkbox("Endpoints", &snapEnds);
    ImGui::SameLine(); ImGui::Checkbox("Midpoints", &snapMid);
    ImGui::SameLine(); ImGui::Checkbox("On line", &snapOnLine);
    ImGui::SameLine(); ImGui::Checkbox("Ortho", &ortho);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("45° angles. Hold Shift to invert.");
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    static const char* looks[] = { "plan", "front", "side" };
    static const char* lookNames[] = { "Plan (from above)", "Front (from the south)", "Side (from the east)" };
    const std::string now = lookNow();
    int li = now == "front" ? 1 : now == "side" ? 2 : 0;
    ImGui::SetNextItemWidth(190);
    if (ImGui::Combo("Look", &li, lookNames, 3)) setLook(looks[li]);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Where the whole plan is seen from. Front and side show its elevation: the same 3D the export writes.\n"
                          "To draw on a side (pieces by views), add a level and set it to that view.");
    ImGui::SameLine();
    static const char* showNames[] = { "2D", "3D", "2D + 3D" };
    int si = (int)show;
    ImGui::SetNextItemWidth(90);
    if (ImGui::Combo("Show", &si, showNames, 3)) { show = (Show)si; ImGui::MarkIniSettingsDirty(); }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("2D: the plan, to draw on. 3D: the whole plan built (what the export writes), turned with the mouse.\n"
                          "2D + 3D: both side by side; the 3D follows every change.");
}

void PlanPanel::drawToolOptions() {
    ImGui::PushItemWidth(90);
    auto lineOpts = [&]() {
        ImGui::InputDouble("Thickness (m)", &toolThickness, 0.0, 0.0, "%.2f");
        if (toolThickness < 0.0) toolThickness = 0.0;
        ImGui::SameLine(); ImGui::InputDouble("Height (m)", &toolHeight, 0.0, 0.0, "%.2f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 = the level's height");
        ImGui::SameLine(); ImGui::SetNextItemWidth(150); materialCombo("Material##line", toolLineMaterial, plan);
    };
    switch (tool) {
    case Tool::Line:
        lineOpts();
        ImGui::SameLine(); ImGui::InputDouble("Length", &typedLength, 0.0, 0.0, "%.2f");
        ImGui::SameLine();
        if (ImGui::Button("Place") && !draft.empty() && typedLength > 0.0) {
            Vec2 dir = normalize(cursor - draft.back());
            draft.push_back(draft.back() + dir * typedLength);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The next point at that distance, towards the cursor");
        ImGui::SameLine(); ImGui::TextDisabled("click: point · double-click/Enter: finish · click the first: close · Backspace: remove");
        break;
    case Tool::Road:
    case Tool::Roundabout: {
        static const char* kinds[] = { "principal", "secundaria", "general", "urbana" };
        ImGui::SetNextItemWidth(110); ImGui::Combo("Kind##road", &toolRoadKind, kinds, 4);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("As the game names its roads (its road system levels the ground along it).");
        ImGui::SameLine(); ImGui::InputDouble("Width (m)", &toolRoadWidth, 0.0, 0.0, "%.1f");
        ImGui::SameLine(); ImGui::SetNextItemWidth(150); materialCombo("Paving##road", toolRoadMaterial, plan);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("A material laid in pieces (with a unit) is laid stone by stone: rows along the road,\n"
                                                      "bonded, on its mortar. Without a unit the road is a plain band of its colour.");
        ImGui::SameLine(); ImGui::SetNextItemWidth(150); materialCombo("Kerb##road", toolRoadEdge, plan);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Another laid material for a band along both sides (smaller setts). (none) = no band.");
        ImGui::SameLine(); ImGui::InputDouble("Kerb width", &toolRoadEdgeWidth, 0.0, 0.0, "%.2f");
        if (tool == Tool::Road) {
            ImGui::SameLine(); ImGui::InputDouble("Corner radius", &toolRoadRadius, 0.0, 0.0, "%.0f");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 = every corner turned as round as its segments allow (a polygon of points becomes its circle).\n"
                                                          "Each corner can be changed afterwards: select the road and drag the dot on its arc.");
        }
        ImGui::SameLine(); ImGui::InputDouble("Junction radius", &toolRoadJunctionRadius, 0.0, 0.0, "%.1f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("How round the corners are where this road meets one laid before it (a wider one, a roundabout).\n"
                                                      "0 = half its width.");
        ImGui::SameLine();
        if (tool == Tool::Road) ImGui::TextDisabled("click: point · double-click/Enter: finish · click the first: close (a ring road)");
        else ImGui::TextDisabled("click: centre · click again: the ring's radius (to its axis). Roads that reach it meet it in rounded corners.");
        break;
    }
    case Tool::Outline:
        ImGui::SetNextItemWidth(150); materialCombo("Material##outline", toolOutlineMaterial, plan);
        ImGui::SameLine(); ImGui::InputDouble("Length", &typedLength, 0.0, 0.0, "%.2f");
        ImGui::SameLine();
        if (ImGui::Button("Place") && !draft.empty() && typedLength > 0.0) {
            Vec2 dir = normalize(cursor - draft.back());
            draft.push_back(draft.back() + dir * typedLength);
        }
        ImGui::SameLine(); ImGui::TextDisabled("click: point · double-click/Enter: finish");
        break;
    case Tool::Rect:
        ImGui::SetNextItemWidth(150); ImGui::Combo("Create", &rectAs, "Outline\0Closed line\0");
        ImGui::SameLine();
        if (rectAs == 1) lineOpts();
        else { ImGui::SetNextItemWidth(150); materialCombo("Material##rect", toolOutlineMaterial, plan); }
        break;
    case Tool::Opening: {
        ImGui::SetNextItemWidth(110);
        if (ImGui::BeginCombo("Type", styleLabel(toolOpeningStyle))) {
            for (const char* s : { "door", "window", "gap" }) if (ImGui::Selectable(styleLabel(s), toolOpeningStyle == s)) {
                toolOpeningStyle = s;
                if (toolOpeningStyle == "window") { toolOpeningBase = 0.9; toolOpeningHeight = 1.2; toolOpeningWidth = 1.2; }
                else if (toolOpeningStyle == "door") { toolOpeningBase = 0.0; toolOpeningHeight = 2.1; toolOpeningWidth = 0.9; }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine(); ImGui::InputDouble("Width", &toolOpeningWidth, 0.0, 0.0, "%.2f");
        ImGui::SameLine(); ImGui::InputDouble("Height", &toolOpeningHeight, 0.0, 0.0, "%.2f");
        ImGui::SameLine(); ImGui::InputDouble("Sill", &toolOpeningBase, 0.0, 0.0, "%.2f");
        ImGui::SameLine(); ImGui::TextDisabled("click on a line with thickness; opens towards the cursor side");
        break;
    }
    case Tool::Point:
        ImGui::InputDouble("Size (m)", &toolPointWidth, 0.0, 0.0, "%.2f");
        break;
    case Tool::Text:
        ImGui::SetNextItemWidth(260); ImGui::InputText("Text", toolText, sizeof toolText);
        ImGui::SameLine(); ImGui::InputDouble("Size (mm)", &toolTextSize, 0.0, 0.0, "%.1f");
        break;
    case Tool::Dimension:
        ImGui::TextDisabled("click: first point · click: second · click: where the dimension line goes");
        break;
    case Tool::Ref: {
        ImGui::SetNextItemWidth(320);
        std::string shown = toolRefPath.empty() ? std::string("(no plan)") : relativeRefPath(baseDir(), toolRefPath);
        ImGui::BeginDisabled(); inputString("##refpath", shown); ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Choose plan...")) {
            std::string out;
            const std::string dir = defaultDir();
            if (editor_os::openFileDialog("plan", dir.empty() ? nullptr : dir.c_str(), out)) {
                toolRefPath = std::filesystem::absolute(out).lexically_normal().string();
                toolRefLevel = 0;
            }
        }
        if (const Plan* c = toolRefPath.empty() ? nullptr : resolveRef(toolRefPath)) {
            ImGui::SameLine(); ImGui::SetNextItemWidth(150);
            toolRefLevel = std::clamp(toolRefLevel, 0, (int)c->levels.size() - 1);
            if (ImGui::BeginCombo("Level##ref", c->levels[(size_t)toolRefLevel].name.c_str())) {
                for (int i = 0; i < (int)c->levels.size(); ++i) if (ImGui::Selectable(c->levels[(size_t)i].name.c_str(), i == toolRefLevel)) toolRefLevel = i;
                ImGui::EndCombo();
            }
        }
        ImGui::SameLine(); ImGui::TextDisabled("click: its 0,0 there · Rotate 90° from Edit · double-click: enter");
        break;
    }
    case Tool::Measure:
        if (measured >= 0.0) ImGui::Text("Distance: %s m", formatLength(measured).c_str());
        else ImGui::TextDisabled("click two points");
        break;
    case Tool::Select:
        ImGui::TextDisabled("click: select · Shift: add · drag: move · on empty: box · squares: move a point · wheel: zoom · middle button: pan");
        break;
    }
    ImGui::PopItemWidth();
}

// ── Izquierda: niveles y materiales ─────────────────────────────────────────────────────────────────────────────────────────────────

void PlanPanel::drawLevelsAndMaterials() {
    if (ImGui::CollapsingHeader("Templates", ImGuiTreeNodeFlags_DefaultOpen)) drawLibrary();
    if (ImGui::CollapsingHeader("Levels", ImGuiTreeNodeFlags_DefaultOpen)) {
        // De arriba abajo, como en un edificio.
        int moveFrom = -1, moveTo = -1;
        for (int i = (int)plan.levels.size() - 1; i >= 0; --i) {
            Level& L = plan.levels[(size_t)i];
            ImGui::PushID(i);
            if (ImGui::Checkbox("##v", &L.visible)) markChanged();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Visible");
            ImGui::SameLine();
            if (ImGui::Checkbox("##b", &L.locked)) markChanged();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Locked");
            ImGui::SameLine();
            char lbl[160];
            if (L.isView()) std::snprintf(lbl, sizeof lbl, "%s  (%s view)", L.name.c_str(), L.view.c_str());
            else std::snprintf(lbl, sizeof lbl, "%s  (%s m)", L.name.c_str(), formatLength(L.elevation).c_str());
            if (ImGui::Selectable(lbl, i == level)) { if (level != i) { cancelDraft(); selection.clear(); } level = i; look = L.isView() ? L.view : "plan"; }
            if (ImGui::BeginDragDropSource()) { ImGui::SetDragDropPayload("PLAN_LEVEL", &i, sizeof i); ImGui::Text("%s", L.name.c_str()); ImGui::EndDragDropSource(); }
            if (ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("PLAN_LEVEL")) { moveFrom = *(const int*)pl->Data; moveTo = i; }
                ImGui::EndDragDropTarget();
            }
            ImGui::PopID();
        }
        if (moveFrom >= 0 && moveTo >= 0 && moveFrom != moveTo) {
            pushUndo();
            Level l = plan.levels[(size_t)moveFrom];
            plan.levels.erase(plan.levels.begin() + moveFrom);
            plan.levels.insert(plan.levels.begin() + moveTo, std::move(l));
            level = moveTo;
            markChanged();
        }
        if (ImGui::Button("+ Above")) {
            pushUndo();
            const Level& cur = curLevel();
            Level n;
            n.name = "Floor " + std::to_string(plan.levels.size());
            n.elevation = cur.elevation + cur.height;
            n.height = cur.height;
            plan.levels.insert(plan.levels.begin() + level + 1, n);
            ++level; selection.clear(); cancelDraft();
            markChanged();
        }
        ImGui::SameLine();
        if (ImGui::Button("+ Below")) {
            pushUndo();
            const Level& cur = curLevel();
            Level n;
            n.name = "Basement";
            n.height = cur.height;
            n.elevation = cur.elevation - n.height;
            plan.levels.insert(plan.levels.begin() + level, n);
            selection.clear(); cancelDraft();
            markChanged();
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(plan.levels.size() <= 1);
        if (ImGui::Button("Remove")) {
            pushUndo();
            plan.levels.erase(plan.levels.begin() + level);
            level = std::max(0, level - 1); selection.clear(); cancelDraft();
            markChanged();
        }
        ImGui::EndDisabled();
        Level& L = curLevel();
        ImGui::PushItemWidth(-90);
        
        ImGui::BeginDisabled(L.isView());
        if (ImGui::InputDouble("Elevation (m)", &L.elevation, 0.0, 0.0, "%.2f")) markChanged();
        if (ImGui::IsItemActivated()) pushUndo();
        ImGui::EndDisabled();
        if (L.isView() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("In a view, y is the height: the elevation does not count");
        if (ImGui::InputDouble("Height (m)", &L.height, 0.0, 0.0, "%.2f")) markChanged();
        if (ImGui::IsItemActivated()) pushUndo();
        ImGui::PopItemWidth();
        ImGui::TextDisabled("%zu elements · drag to reorder", L.elements.size());
    }
    if (ImGui::CollapsingHeader("Materials", ImGuiTreeNodeFlags_DefaultOpen)) {
        for (int i = 0; i < (int)plan.materials.size(); ++i) {
            const Material& m = plan.materials[(size_t)i];
            ImGui::PushID(i);
            ImGui::ColorButton("##c", ImVec4(((m.color >> 16) & 0xFF) / 255.f, ((m.color >> 8) & 0xFF) / 255.f, (m.color & 0xFF) / 255.f, 1.f),
                               ImGuiColorEditFlags_NoTooltip, ImVec2(ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight()));
            ImGui::SameLine();
            if (ImGui::Selectable(m.name.c_str(), materialSel == i)) materialSel = i;
            ImGui::PopID();
        }
        if (ImGui::Button("+ Material")) {
            pushUndo();
            Material m;
            int n = (int)plan.materials.size() + 1;
            do { m.id = "material_" + std::to_string(n++); } while (plan.material(m.id));
            m.name = "New material";
            plan.materials.push_back(m);
            materialSel = (int)plan.materials.size() - 1;
            markChanged();
        }
        if (materialSel >= 0 && materialSel < (int)plan.materials.size()) {
            Material& m = plan.materials[(size_t)materialSel];
            ImGui::SameLine();
            bool used = false;
            for (const Level& l : plan.levels) for (const Element& e : l.elements) if (e.material == m.id || e.material2 == m.id) used = true;
            ImGui::BeginDisabled(used);
            if (ImGui::Button("Remove##mat")) {
                pushUndo();
                plan.materials.erase(plan.materials.begin() + materialSel);
                materialSel = -1;
                markChanged();
            }
            ImGui::EndDisabled();
            if (used && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Used by some element");
            if (materialSel >= 0) {
                ImGui::PushItemWidth(-90);
                ImGui::TextDisabled("id: %s", m.id.c_str());
                if (inputString("Name##mat", m.name)) markChanged();
                if (ImGui::IsItemActivated()) pushUndo();
                float c[3] = { ((m.color >> 16) & 0xFF) / 255.f, ((m.color >> 8) & 0xFF) / 255.f, (m.color & 0xFF) / 255.f };
                if (ImGui::ColorEdit3("Color", c, ImGuiColorEditFlags_NoInputs)) {
                    m.color = ((uint32_t)std::lround(c[0] * 255) << 16) | ((uint32_t)std::lround(c[1] * 255) << 8) | (uint32_t)std::lround(c[2] * 255);
                    markChanged();
                }
                if (ImGui::IsItemActivated()) pushUndo();
                static const char* hatches[] = { "none", "solid", "lines", "cross", "grid", "dots" };
                static const char* hatchNames[] = { "No hatch", "Solid", "Lines", "Cross", "Grid", "Dots" };
                int hi = 0;
                for (int k = 0; k < 6; ++k) if (m.hatch == hatches[k]) hi = k;
                if (ImGui::Combo("Hatch", &hi, hatchNames, 6)) { pushUndo(); m.hatch = hatches[hi]; markChanged(); }
                if (ImGui::InputDouble("Angle", &m.hatchAngle, 0.0, 0.0, "%.0f")) markChanged();
                if (ImGui::IsItemActivated()) pushUndo();
                if (ImGui::InputDouble("Spacing (mm)", &m.hatchSpacing, 0.0, 0.0, "%.1f")) { m.hatchSpacing = std::max(m.hatchSpacing, 0.2); markChanged(); }
                if (ImGui::IsItemActivated()) pushUndo();
                if (inputString("Texture", m.texture)) markChanged();
                if (ImGui::IsItemActivated()) pushUndo();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("A PNG, or a texture graph (.graph) the engine bakes; relative to the plan's folder");
                ImGui::SameLine(0, 2);
                if (ImGui::SmallButton("...")) {
                    std::string out;
                    const std::string dir = defaultDir();
                    const char* filter = canBakeTexture ? "png,graph" : "png";
                    if (editor_os::openFileDialog(filter, dir.empty() ? nullptr : dir.c_str(), out)) {
                        pushUndo();
                        const std::string abs = std::filesystem::absolute(out).lexically_normal().string();
                        m.texture = path.empty() ? abs : relativeRefPath(baseDir(), abs);   // like references: travels with the plan
                        markChanged();
                    }
                }
                if (!m.texture.empty()) {
                    if (ImGui::InputDouble("Tile (m)", &m.textureSize, 0.0, 0.0, "%.2f")) { m.textureSize = std::max(m.textureSize, 1e-3); markChanged(); }
                    if (ImGui::IsItemActivated()) pushUndo();
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Size of one tile of the texture on the ground");
                }
                ImGui::PopItemWidth();
            }
        }
    }
}

// ── 3D export ───────────────────────────────────────────────────────────────────────────────────────────────────────────────────────

void PlanPanel::export3DDialog() {
    namespace fs = std::filesystem;
    // Next to the plan, in `<plan>_3d/`; the folder dialog starts there (created if it does not exist yet).
    const std::string planPath = path.empty() ? (projectRoot.empty() ? std::string() : projectRoot + "/unsaved.plan") : path;
    const fs::path def = planPath.empty() ? fs::current_path() / "plan_3d"
                                          : fs::path(planPath).parent_path() / (fs::path(planPath).stem().string() + "_3d");
    std::error_code ec;
    fs::create_directories(def, ec);
    std::string out;
    if (!editor_os::pickFolderDialog(def.string().c_str(), out)) return;
    const std::string dir = out;
    Export3DOptions o;
    o.resolver = [this](const std::string& a) { return resolveRef(a); };
    const Export3DResult r = exportPlan3D(plan, planPath, dir, o);
    if (!r.ok) { setStatus("3D export failed: " + r.error); return; }
    std::string msg = "3D: " + std::to_string(r.objects) + " objects, " + std::to_string(r.models) + " models -> " + dir;
    if (r.skipped) msg += " (" + std::to_string(r.skipped) + " gave no geometry: a reference that does not open?)";
    setStatus(msg);
}

std::string PlanPanel::findGeoRoot(const std::string& planAbs) {
    namespace fs = std::filesystem;
    const fs::path start = projectRoot.empty() ? fs::path(planAbs).parent_path() : fs::path(projectRoot);
    std::error_code ec;
    auto resolver = [this](const std::string& a) { return resolveRef(a); };
    for (fs::recursive_directory_iterator it(start, fs::directory_options::skip_permission_denied, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        const std::string name = it->path().filename().string();
        if (it->is_directory() && (name == "build" || name == ".git" || name == "third_party" || (!name.empty() && name[0] == '.'))) {
            it.disable_recursion_pending();
            continue;
        }
        if (it->path().extension() != ".plan") continue;
        const std::string abs = fs::absolute(it->path()).lexically_normal().string();
        const Plan* p = resolveRef(abs);
        if (!p || !isGeoreferenced(*p) || abs == planAbs) continue;
        if (findGeoAnchor(abs, planAbs, resolver).ok) return abs;
    }
    return {};
}

void PlanPanel::exportGameDialog() {
    namespace fs = std::filesystem;
    if (path.empty()) { setStatus("Save the plan first: the game export names its models after the plans"); return; }
    const std::string planAbs = fs::absolute(path).lexically_normal().string();
    const std::string stem = fs::path(planAbs).stem().string();
    const fs::path def = projectRoot.empty() ? fs::path(planAbs).parent_path() / (stem + "_game") : fs::path(projectRoot) / "assets" / "settlements" / stem;
    std::error_code ec;
    fs::create_directories(def, ec);
    std::string out;
    if (!editor_os::pickFolderDialog(def.string().c_str(), out)) return;
    const std::string dir = out;
    GameExportOptions o;
    o.resolver = [this](const std::string& a) { return resolveRef(a); };
    o.geoRoot = findGeoRoot(planAbs);
    std::string err;
    if (!setScenePlanet(o, dir, &err)) { setStatus("Game export failed: " + err); return; }
    const GameExportResult r = exportForGame(plan, planAbs, dir, o);
    if (!r.ok) { setStatus("Game export failed: " + r.error); return; }
    char buf[320];
    std::snprintf(buf, sizeof buf, "Game: %d objects (%d doors), %d terrain shapes -> %s/%s  (at %.4f, %.4f E, through %s)", r.objects, r.hinges,
                  r.terrainShapes, dir.c_str(), kObjectsFile, r.geo.latDeg, r.geo.lonDeg, fs::path(o.geoRoot).filename().string().c_str());
    setStatus(buf);
}

// ── Template library ────────────────────────────────────────────────────────────────────────────────────────────────────────────────

namespace {
std::string lower(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }
std::string parentCategory(const std::string& c) { const size_t k = c.rfind('/'); return k == std::string::npos ? std::string() : c.substr(0, k); }
std::string lastPart(const std::string& c) { const size_t k = c.rfind('/'); return k == std::string::npos ? c : c.substr(k + 1); }
} // namespace

void PlanPanel::installIniHandler() {
    ImGuiSettingsHandler h;
    h.TypeName = "HarukaPlans";
    h.TypeHash = ImHashStr("HarukaPlans");
    h.UserData = this;
    h.ReadOpenFn = [](ImGuiContext*, ImGuiSettingsHandler* hd, const char* name) -> void* {
        return std::string(name) == "State" ? hd->UserData : nullptr;
    };
    h.ReadLineFn = [](ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line) {
        auto* self = static_cast<PlanPanel*>(entry);
        const std::string l(line);
        if (l.rfind("library=", 0) == 0) { self->libraryDir = l.substr(8); self->libraryScannedAt = -1e9; }
        if (l.rfind("show=", 0) == 0) self->show = (Show)std::clamp(std::atoi(l.c_str() + 5), 0, 2);
    };
    h.WriteAllFn = [](ImGuiContext*, ImGuiSettingsHandler* hd, ImGuiTextBuffer* out) {
        auto* self = static_cast<PlanPanel*>(hd->UserData);
        out->appendf("[%s][State]\n", hd->TypeName);
        out->appendf("library=%s\n", self->libraryDir.c_str());
        out->appendf("show=%d\n", (int)self->show);
        out->append("\n");
    };
    ImGui::AddSettingsHandler(&h);
}

std::string PlanPanel::libraryRoot() const {
    if (!libraryDir.empty()) return libraryDir;
    if (projectRoot.empty()) return {};
    return (std::filesystem::path(projectRoot) / "templates").lexically_normal().string();
}

void PlanPanel::rescanLibrary(bool force) {
    // A directory walk at most every 2 s: templates saved from elsewhere (or by hand) show up on their own.
    const double now = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0;
    if (!force && now - libraryScannedAt < 2.0) return;
    libraryScannedAt = now;
    const std::string root = libraryRoot();
    templates = scanTemplates(root);
    categories = scanCategories(root);
}

std::string PlanPanel::libraryLabel(const std::string& abs) const {
    const std::string root = libraryRoot();
    if (!root.empty()) {
        const std::filesystem::path rel = std::filesystem::path(abs).lexically_relative(std::filesystem::path(root));
        const std::string r = rel.generic_string();
        if (!r.empty() && r.rfind("..", 0) != 0) return (rel.parent_path() / rel.stem()).generic_string();
    }
    return std::filesystem::path(abs).filename().string();
}

void PlanPanel::pickTemplate(const std::string& abs) {
    if (tool != Tool::Ref) { finishDraft(false); cancelDraft(); }
    tool = Tool::Ref;
    toolRefPath = abs;
    toolRefLevel = 0;
    setStatus("Click to place " + libraryLabel(abs));
}

void PlanPanel::editTemplate(const std::string& abs) {
    if (dirty) { setStatus("Save before opening the template (Ctrl+S)"); return; }
    if (!path.empty() && std::filesystem::path(abs).lexically_normal() == std::filesystem::path(path).lexically_normal()) return;
    const std::string from = path;
    std::vector<std::string> back = backStack;
    if (!open(abs)) return;
    if (!from.empty()) back.push_back(from);
    backStack = std::move(back);
}

void PlanPanel::replaceSelectionWith(const std::string& abs) {
    if (!path.empty() && std::filesystem::path(abs).lexically_normal() == std::filesystem::path(path).lexically_normal()) {
        setStatus("A plan cannot contain itself"); return;
    }
    const Plan* c = resolveRef(abs);
    if (!c) { setStatus("Cannot open " + abs); return; }
    bool any = false;
    for (uint32_t id : selection) if (const Element* e = plan.find(id); e && e->kind == Kind::Ref) any = true;
    if (!any) { setStatus("Select the references to replace first"); return; }
    pushUndo();
    int n = 0;
    for (uint32_t id : selection) {
        Element* e = plan.find(id);
        if (!e || e->kind != Kind::Ref) continue;
        e->ref = relativeRefPath(baseDir(), abs);
        e->refLevel = std::clamp(e->refLevel, 0, (int)c->levels.size() - 1);
        e->name = c->name;
        const Bounds b = levelBounds(*c, e->refLevel);
        if (b.valid()) { e->extentLo = b.lo; e->extentHi = b.hi; }
        ++n;
    }
    markChanged();
    setStatus(std::to_string(n) + " reference(s) now " + libraryLabel(abs));
}

void PlanPanel::selectInstances(const std::string& abs) {
    const std::string target = std::filesystem::path(abs).lexically_normal().string();
    selection.clear();
    for (const Element& e : curLevel().elements)
        if (e.kind == Kind::Ref && !e.ref.empty() && std::filesystem::path(refAbs(e)).lexically_normal().string() == target) selection.push_back(e.id);
    setStatus(std::to_string(selection.size()) + " on this level");
}

bool PlanPanel::createTemplate(const std::string& name, const std::string& category, bool fromSelection) {
    namespace fs = std::filesystem;
    const std::string root = libraryRoot();
    if (root.empty()) { setStatus("Choose a library folder first"); return false; }
    std::string cat = category;
    while (!cat.empty() && (cat.front() == '/' || cat.front() == ' ')) cat.erase(cat.begin());
    while (!cat.empty() && (cat.back() == '/' || cat.back() == ' ')) cat.pop_back();
    if (cat.find("..") != std::string::npos) { setStatus("A category cannot go out of the library"); return false; }
    const fs::path dir = cat.empty() ? fs::path(root) : fs::path(root) / cat;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) { setStatus("Cannot create " + dir.string() + ": " + ec.message()); return false; }
    const std::string tpath = uniqueTemplatePath(dir.string(), name);
    std::string err;

    if (!fromSelection) {
        Plan t = defaultPlan();
        t.name = name;
        t.author = plan.author;
        t.scale = 20;
        t.grid = 0.05;
        if (!saveFile(t, tpath, &err)) { setStatus("Could not save: " + err); return false; }
        rescanLibrary(true);
        if (dirty) { setStatus("Created " + libraryLabel(tpath) + " (save this plan to open it)"); return true; }
        editTemplate(tpath);
        return true;
    }

    std::vector<uint32_t> ids;
    for (uint32_t id : selection) if (plan.levelOf(id) == level) ids.push_back(id);
    if (ids.empty()) { setStatus("Nothing selected on this level"); return false; }
    Vec2 origin = selectionCenter();
    if (snapGrid && plan.grid > 0.0) origin = { std::round(origin.x / plan.grid) * plan.grid, std::round(origin.y / plan.grid) * plan.grid };
    const Plan t = extractTemplate(plan, level, ids, origin, baseDir(), dir.string(), name);
    if (t.levels.empty() || t.levels[0].elements.empty()) { setStatus("Nothing to make a template of"); return false; }
    if (!saveFile(t, tpath, &err)) { setStatus("Could not save: " + err); return false; }
    {   // its preview, like saving it from here would
        DrawOptions o = drawOptions();
        o.baseDir = dir.string();
        o.stack = { tpath };
        Bounds view;
        const Image img = planPreview(t, 0, 1024, &view, o);
        writePng(previewPath(tpath), img, &view, nullptr);
    }
    // The selection becomes one reference to it, where it was (one undo step).
    selection = ids;
    deleteSelection();
    Element r;
    r.kind = Kind::Ref;
    r.id = plan.newId();
    r.pts = { origin };
    r.ref = relativeRefPath(baseDir(), tpath);
    r.name = name;
    const Bounds b = levelBounds(t, 0);
    if (b.valid()) { r.extentLo = b.lo; r.extentHi = b.hi; }
    curLevel().elements.push_back(r);
    selection = { r.id };
    markChanged();
    rescanLibrary(true);
    setStatus("Template " + libraryLabel(tpath) + " made; the selection is now a reference to it");
    return true;
}

void PlanPanel::drawTemplateItem(const TemplateInfo& t) {
    ImGui::PushID(t.path.c_str());
    const float box = 2.2f * ImGui::GetTextLineHeightWithSpacing();
    // Thumbnail: the template's preview at the smallest level of detail that still fills the box.
    const RefEntry::Tex* tex = refPreview(t.path, 0);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const bool armed = tool == Tool::Ref && std::filesystem::path(toolRefPath).lexically_normal() == std::filesystem::path(t.path).lexically_normal();
    const RefEntry* re = refEntry(t.path);
    const std::string shown = re && re->ok && !re->plan.name.empty() ? re->plan.name : t.name;
    if (ImGui::Selectable(("##tpl" + t.name).c_str(), armed, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0, box))) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) editTemplate(t.path);
        else pickTemplate(t.path);
    }
    if (ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload("PLAN_TEMPLATE", t.path.c_str(), t.path.size() + 1);
        ImGui::Text("%s", shown.c_str());
        ImGui::EndDragDropSource();
    }
    if (ImGui::IsItemHovered() && !ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        ImGui::BeginTooltip();
        ImGui::Text("%s", shown.c_str());
        ImGui::TextDisabled("%s", libraryLabel(t.path).c_str());
        const int n = countInstances(plan, baseDir(), t.path);
        if (n) ImGui::TextDisabled("%d in this plan", n);
        ImGui::TextDisabled("click: place · double-click: edit · right-click: more");
        ImGui::EndTooltip();
    }
    if (ImGui::BeginPopupContextItem()) {
        if (ImGui::MenuItem("Place")) pickTemplate(t.path);
        if (ImGui::MenuItem("Edit")) editTemplate(t.path);
        bool refSel = false;
        for (uint32_t id : selection) if (const Element* e = plan.find(id); e && e->kind == Kind::Ref) refSel = true;
        if (ImGui::MenuItem("Replace selected references with this", nullptr, false, refSel)) replaceSelectionWith(t.path);
        const int n = countInstances(plan, baseDir(), t.path);
        if (ImGui::MenuItem(("Select its instances here (" + std::to_string(n) + ")").c_str(), nullptr, false, n > 0)) selectInstances(t.path);
        ImGui::EndPopup();
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pad = 2.0f;
    const ImVec2 lo(at.x + pad, at.y + pad), hi(at.x + box - pad, at.y + box - pad);
    dl->AddRectFilled(lo, hi, IM_COL32(245, 245, 240, 255));
    if (tex && !tex->mips.empty() && tex->view.valid()) {
        const float want = (box - 2 * pad) * 2.0f;
        size_t m = 0;
        while (m + 1 < tex->mips.size() && tex->mips[m + 1]->Width >= want && tex->mips[m + 1]->Height >= want) ++m;
        const Vec2 sz = tex->view.size();
        const float aspect = (float)(sz.x / std::max(sz.y, 1e-9));
        float w = box - 2 * pad, h = w;
        if (aspect > 1.0f) h = w / aspect; else w = h * aspect;
        const ImVec2 c((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f);
        dl->AddImage(tex->mips[m]->GetTexRef(), ImVec2(c.x - w * 0.5f, c.y - h * 0.5f), ImVec2(c.x + w * 0.5f, c.y + h * 0.5f));
    }
    dl->AddRect(lo, hi, armed ? kAccent : IM_COL32(120, 120, 120, 255));
    const float ty = at.y + (box - ImGui::GetTextLineHeight()) * 0.5f;
    dl->AddText(ImVec2(at.x + box + 6.0f, ty), ImGui::GetColorU32(re && !re->ok ? ImGuiCol_TextDisabled : ImGuiCol_Text), shown.c_str());
    ImGui::PopID();
}

void PlanPanel::drawLibrary() {
    rescanLibrary(false);
    const std::string root = libraryRoot();
    {
        std::string shown = root.empty() ? std::string("(no folder)") : (projectRoot.empty() ? root : relativeRefPath(projectRoot, root));
        ImGui::SetNextItemWidth(-ImGui::CalcTextSize("...").x - 3 * ImGui::GetStyle().FramePadding.x - ImGui::GetStyle().ItemSpacing.x);
        ImGui::BeginDisabled(); inputString("##libdir", shown); ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Library folder: %s\nEach subfolder is a category", root.c_str());
        ImGui::SameLine(0, 2);
        if (ImGui::SmallButton("...##libdir")) {
            std::string out;
            const std::string start = root.empty() ? defaultDir() : root;
            if (editor_os::pickFolderDialog(start.empty() ? nullptr : start.c_str(), out)) {
                libraryDir = std::filesystem::absolute(out).lexically_normal().string();
                ImGui::MarkIniSettingsDirty();
                rescanLibrary(true);
            }
        }
    }
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##libsearch", "Search templates", librarySearch, sizeof librarySearch);
    if (ImGui::Button("+ Template")) {
        newTemplatePopup = true;
        newTemplateFromSelection = !selection.empty();
        newTemplateName[0] = 0;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("A new template: empty, or from the selection (which becomes a reference to it)");
    ImGui::SameLine();
    if (ImGui::Button("+ Category")) { newCategoryPopup = true; newCategoryName[0] = 0; }
    ImGui::SameLine();
    if (ImGui::Button("Rescan")) rescanLibrary(true);

    if (root.empty()) { ImGui::TextDisabled("Open a project or choose a folder"); return; }
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) { ImGui::TextDisabled("The folder does not exist yet:\n+ Template or + Category creates it"); return; }
    if (templates.empty() && categories.empty()) { ImGui::TextDisabled("Empty: + Template, or save plans here"); return; }

    const std::string q = lower(librarySearch);
    if (!q.empty()) {
        int shown = 0;
        for (const TemplateInfo& t : templates) {
            const RefEntry* re = refEntry(t.path);
            const std::string nm = re && re->ok ? re->plan.name : t.name;
            if (lower(t.name).find(q) == std::string::npos && lower(nm).find(q) == std::string::npos && lower(t.category).find(q) == std::string::npos) continue;
            drawTemplateItem(t);
            ++shown;
        }
        if (!shown) ImGui::TextDisabled("No template matches");
        return;
    }
    // Categories as a tree (subfolders), templates under their own.
    std::function<void(const std::string&)> drawCategory = [&](const std::string& prefix) {
        for (const std::string& c : categories) {
            if (parentCategory(c) != prefix) continue;
            int count = 0;
            for (const TemplateInfo& t : templates) if (t.category == c || t.category.rfind(c + "/", 0) == 0) ++count;
            const std::string label = lastPart(c) + "  (" + std::to_string(count) + ")###cat" + c;
            if (ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_SpanAvailWidth)) {
                drawCategory(c);
                ImGui::TreePop();
            }
        }
        for (const TemplateInfo& t : templates) if (t.category == prefix) drawTemplateItem(t);
    };
    drawCategory(std::string());
}

void PlanPanel::drawNewTemplatePopup() {
    if (newTemplatePopup) { ImGui::OpenPopup("New template"); newTemplatePopup = false; }
    if (newCategoryPopup) { ImGui::OpenPopup("New category"); newCategoryPopup = false; }
    if (ImGui::BeginPopupModal("New template", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(260);
        const bool enter = ImGui::InputText("Name", newTemplateName, sizeof newTemplateName, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SetNextItemWidth(260);
        ImGui::InputText("Category", newTemplateCategory, sizeof newTemplateCategory);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("A subfolder of the library, e.g. pillars or buildings/shops; empty = the library itself");
        ImGui::SameLine();
        if (ImGui::BeginCombo("##cats", nullptr, ImGuiComboFlags_NoPreview)) {
            if (ImGui::Selectable("(library root)")) newTemplateCategory[0] = 0;
            for (const std::string& c : categories)
                if (ImGui::Selectable(c.c_str(), c == newTemplateCategory)) std::snprintf(newTemplateCategory, sizeof newTemplateCategory, "%s", c.c_str());
            ImGui::EndCombo();
        }
        ImGui::BeginDisabled(selection.empty());
        ImGui::Checkbox("From the selection", &newTemplateFromSelection);
        ImGui::EndDisabled();
        if (selection.empty()) newTemplateFromSelection = false;
        if (newTemplateFromSelection) ImGui::TextDisabled("%zu element(s) -> the template; here they become one reference to it", selection.size());
        else ImGui::TextDisabled("An empty plan, opened to draw it (Back returns here)");
        const std::string root = libraryRoot();
        if (newTemplateName[0] && !root.empty()) {
            const std::filesystem::path dir = newTemplateCategory[0] ? std::filesystem::path(root) / newTemplateCategory : std::filesystem::path(root);
            ImGui::TextDisabled("-> %s", libraryLabel(uniqueTemplatePath(dir.string(), newTemplateName)).c_str());
        }
        ImGui::BeginDisabled(!newTemplateName[0] || root.empty());
        if (ImGui::Button("Create") || (enter && newTemplateName[0] && !root.empty())) {
            if (createTemplate(newTemplateName, newTemplateCategory, newTemplateFromSelection)) ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopupModal("New category", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(260);
        const bool enter = ImGui::InputText("Name", newCategoryName, sizeof newCategoryName, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::TextDisabled("A folder in the library; '/' nests (buildings/shops)");
        const std::string root = libraryRoot();
        const std::string nm = newCategoryName;
        const bool ok = !nm.empty() && !root.empty() && nm.find("..") == std::string::npos;
        ImGui::BeginDisabled(!ok);
        if (ImGui::Button("Create") || (enter && ok)) {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(root) / nm, ec);
            if (ec) setStatus("Cannot create the category: " + ec.message());
            else { std::snprintf(newTemplateCategory, sizeof newTemplateCategory, "%s", nm.c_str()); rescanLibrary(true); }
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// ── Derecha: propiedades ────────────────────────────────────────────────────────────────────────────────────────────────────────────

void PlanPanel::drawProperties() {
    ImGui::TextUnformatted("Properties");
    ImGui::Separator();
    if (selection.empty()) { ImGui::TextDisabled("Nothing selected"); return; }
    if (selection.size() > 1) {
        ImGui::Text("%zu elements", selection.size());
        if (ImGui::Button("Duplicate")) duplicateSelection();
        ImGui::SameLine();
        if (ImGui::Button("Delete")) deleteSelection();
        if (ImGui::Button("Rotate 90°")) rotateSelection(90.0);
        ImGui::SameLine();
        if (ImGui::Button("Mirror")) mirrorSelection(true);
        return;
    }
    Element* e = plan.find(selection[0]);
    if (!e) { selection.clear(); return; }
    ImGui::Text("%s  #%u", kindLabel(e->kind), e->id);
    ImGui::PushItemWidth(-100);
    // Cada cambio: una entrada de deshacer al empezar a editar el campo.
    auto track = [&](bool changed) { if (ImGui::IsItemActivated()) pushUndo(); if (changed) markChanged(); };
    track(inputString("Name", e->name));
    switch (e->kind) {
    case Kind::Line: {
        if (isRoad(*e)) {
            // A ROAD (plan_roads.h): everything that shapes it, here; its width and its corners also by the canvas handles.
            auto getNum = [&](const char* k, double def) {
                const auto it = e->data.find(k);
                if (it == e->data.end() || it->second.empty()) return def;
                char* end = nullptr;
                const double v = std::strtod(it->second.c_str(), &end);
                return end != it->second.c_str() && std::isfinite(v) ? v : def;
            };
            auto setNum = [&](const char* k, double v, bool erase) {
                if (erase) e->data.erase(k);
                else { char b[32]; std::snprintf(b, sizeof b, "%.4g", v); e->data[k] = b; }
                markChanged();
            };
            static const char* kinds[] = { "principal", "secundaria", "general", "urbana" };
            int kind = 3;
            for (int k = 0; k < 4; ++k) if (e->data["road"] == kinds[k]) kind = k;
            if (ImGui::Combo("Kind", &kind, kinds, 4)) { pushUndo(); e->data["road"] = kinds[kind]; markChanged(); }
            track(ImGui::InputDouble("Width (m)", &e->thickness, 0.0, 0.0, "%.2f"));
            e->thickness = std::max(1.0, e->thickness);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Also: drag the dots on its sides (selected, at mid-length)");
            { std::string m = e->material; if (materialCombo("Paving", m, plan)) { pushUndo(); e->material = m; markChanged(); } }
            {
                std::string m = e->data.count("edge") ? e->data["edge"] : std::string();
                if (materialCombo("Kerb", m, plan)) { pushUndo(); if (m.empty()) e->data.erase("edge"); else e->data["edge"] = m; markChanged(); }
            }
            if (e->data.count("edge")) {
                double ew = getNum("edgeWidth", 1.2);
                if (ImGui::InputDouble("Kerb width (m)", &ew, 0.0, 0.0, "%.2f")) setNum("edgeWidth", std::max(0.05, ew), false);
                if (ImGui::IsItemActivated()) pushUndo();
            }
            const bool ring = e->data.count("roundabout") && e->closed && e->pts.size() >= 6;
            if (ring) {
                // Its ring: the circle through the middle of its road (the points are a regular polygon whose turned corners are it).
                Vec2 c{ 0, 0 };
                for (const Vec2& v : e->pts) c += v;
                c = c * (1.0 / (double)e->pts.size());
                double rc = 0.0;
                for (const Vec2& v : e->pts) rc += length(v - c);
                rc /= (double)e->pts.size();
                double R = rc * std::cos(3.14159265358979323846 / (double)e->pts.size());
                if (ImGui::InputDouble("Ring radius (m)", &R, 0.0, 0.0, "%.2f") && R > 0.5 * e->thickness + 0.5) {
                    e->pts = roundaboutPoints(c, R, (int)e->pts.size());
                    markChanged();
                }
                if (ImGui::IsItemActivated()) pushUndo();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("To its axis. The roads that reach it meet it in rounded corners.");
            } else {
                double r = getNum("radius", 0.0);
                if (ImGui::InputDouble("Corner radius (m)", &r, 0.0, 0.0, "%.1f")) setNum("radius", std::max(0.0, r), r <= 0.0);
                if (ImGui::IsItemActivated()) pushUndo();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("The default for every corner (0 = as round as its segments allow).\n"
                                                              "One corner: drag the dot on its arc; double-click it to go back to this.");
                if (e->data.count("radii") && ImGui::SmallButton("Corners back to the default")) { pushUndo(); e->data.erase("radii"); markChanged(); }
            }
            {
                const bool own = e->data.count("junctionRadius") > 0;
                double jr = getNum("junctionRadius", std::max(3.0, 0.5 * e->thickness));
                if (ImGui::InputDouble("Junction radius (m)", &jr, 0.0, 0.0, "%.1f")) setNum("junctionRadius", std::max(0.0, jr), false);
                if (ImGui::IsItemActivated()) pushUndo();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Where this road meets one laid before it (wider, or a roundabout): how round those corners are.\n"
                                                              "0 = square corners. Also: drag the dot on a junction's arc.%s", own ? "" : "\n(Now the default: half its width.)");
                if (own) { ImGui::SameLine(); if (ImGui::SmallButton("Default##jr")) { pushUndo(); setNum("junctionRadius", 0.0, true); } }
            }
            ImGui::TextDisabled("%zu points · length %s m", e->pts.size(), formatLength(polylineLength(e->pts, e->closed && e->pts.size() >= 3)).c_str());
            if (!ring) track(ImGui::Checkbox("Closed (a ring road)", &e->closed));
            if (ImGui::Button("Reverse direction")) {
                pushUndo();
                std::vector<double> radii = roadCornerRadii(*e);
                std::reverse(e->pts.begin(), e->pts.end());
                std::reverse(radii.begin(), radii.end());
                for (size_t i = 0; i < radii.size(); ++i) setRoadCornerRadius(*e, i, radii[i]);
                markChanged();
            }
            break;
        }
        track(ImGui::InputDouble("Thickness (m)", &e->thickness, 0.0, 0.0, "%.3f"));
        e->thickness = std::max(0.0, e->thickness);
        track(ImGui::InputDouble("Height (m)", &e->height, 0.0, 0.0, "%.2f"));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 = the level's (%s m)", formatLength(curLevel().height).c_str());
        track(ImGui::InputDouble("Base (m)", &e->base, 0.0, 0.0, "%.2f"));
        track(ImGui::Checkbox("Closed", &e->closed));
        { std::string m = e->material; if (materialCombo("Material", m, plan)) { pushUndo(); e->material = m; markChanged(); } }
        { std::string m = e->material2; if (materialCombo("Other face", m, plan)) { pushUndo(); e->material2 = m; markChanged(); } }
        ImGui::TextDisabled("%zu points · length %s m", e->pts.size(), formatLength(polylineLength(e->pts, e->closed && e->pts.size() >= 3)).c_str());
        if (ImGui::Button("Reverse direction")) {
            pushUndo();
            const double L = polylineLength(e->pts, e->closed && e->pts.size() >= 3);
            std::reverse(e->pts.begin(), e->pts.end());
            for (Level& l : plan.levels) for (Element& o : l.elements) {
                if (o.kind == Kind::Opening && o.host == e->id) { o.along = L - o.along; o.flip = !o.flip; o.mirror = !o.mirror; }
                if (isMolding(o) && o.host == e->id) o.flip = !o.flip;   // its moldings stay on the same face
            }
            markChanged();
        }
        if (e->thickness <= 0.0 && ImGui::CollapsingHeader("Molding", isMolding(*e) ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
            track(inputString("Profile", e->ref));
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("A plan whose outlines are the profile: x out from the face, y up from Base");
            ImGui::SameLine(0, 2);
            if (ImGui::SmallButton("...##profile")) {
                std::string out;
                const std::string dir = defaultDir();
                if (editor_os::openFileDialog("plan", dir.empty() ? nullptr : dir.c_str(), out)) {
                    pushUndo();
                    e->ref = relativeRefPath(baseDir(), std::filesystem::absolute(out).lexically_normal().string());
                    markChanged();
                }
            }
            if (isMolding(*e)) {
                const Element* host = e->host ? plan.find(e->host) : nullptr;
                const std::string cur = host ? (host->name.empty() ? "Wall #" + std::to_string(host->id) : host->name) : "None (its own points)";
                if (ImGui::BeginCombo("On wall", cur.c_str())) {
                    if (ImGui::Selectable("None (its own points)", !host)) { pushUndo(); e->host = 0; markChanged(); }
                    for (const Element& w : curLevel().elements)
                        if (w.kind == Kind::Line && w.thickness > 0.0) {
                            const std::string label = (w.name.empty() ? "Wall" : w.name) + " #" + std::to_string(w.id);
                            if (ImGui::Selectable(label.c_str(), host && host->id == w.id)) { pushUndo(); e->host = w.id; markChanged(); }
                        }
                    ImGui::EndCombo();
                }
                track(ImGui::Checkbox("On the other face", &e->flip));
                double s = e->scale;
                const bool changed = ImGui::InputDouble("Profile scale", &s, 0.0, 0.0, "%.4g");
                if (ImGui::IsItemActivated()) pushUndo();
                if (changed && s > 0.0 && std::isfinite(s)) { e->scale = s; markChanged(); }
                ImGui::TextDisabled("Base = its height above the floor; the wall's openings cut it where they meet.");
            }
        }
        break;
    }
    case Kind::Opening: {
        if (ImGui::BeginCombo("Type", styleLabel(e->style))) {
            for (const char* s : { "door", "window", "gap" }) if (ImGui::Selectable(styleLabel(s), e->style == s)) { pushUndo(); e->style = s; markChanged(); }
            ImGui::EndCombo();
        }
        {
            static const std::pair<const char*, const char*> kHeads[] = { { "flat", "Flat" }, { "arch", "Round arch" }, { "pointed", "Pointed arch" } };
            const char* cur = kHeads[0].second;
            for (const auto& h : kHeads) if (e->head == h.first) cur = h.second;
            if (ImGui::BeginCombo("Head", cur)) {
                for (const auto& h : kHeads) if (ImGui::Selectable(h.second, e->head == h.first)) { pushUndo(); e->head = h.first; markChanged(); }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("The shape of its top in 3D: the height is to the top of the curve");
        }
        track(ImGui::InputDouble("Width (m)", &e->width, 0.0, 0.0, "%.2f"));
        e->width = std::max(0.05, e->width);
        track(ImGui::InputDouble("Height (m)", &e->height, 0.0, 0.0, "%.2f"));
        track(ImGui::InputDouble("Sill (m)", &e->base, 0.0, 0.0, "%.2f"));
        track(ImGui::InputDouble("Position (m)", &e->along, 0.0, 0.0, "%.2f"));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("From the start of its line to the opening's centre");
        track(ImGui::Checkbox("Opens the other way", &e->flip));
        track(ImGui::Checkbox("Hinge at the other end", &e->mirror));
        { std::string m = e->material; if (materialCombo("Material", m, plan)) { pushUndo(); e->material = m; markChanged(); } }
        track(inputString("Piece", e->ref));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Which piece goes in the opening (for 3D)");
        break;
    }
    case Kind::Outline: {
        { std::string m = e->material; if (materialCombo("Material", m, plan)) { pushUndo(); e->material = m; markChanged(); } }
        { std::string m = e->material2; if (materialCombo("Other face", m, plan)) { pushUndo(); e->material2 = m; markChanged(); } }
        track(ImGui::InputDouble("Height (m)", &e->height, 0.0, 0.0, "%.2f"));
        track(ImGui::InputDouble("Base (m)", &e->base, 0.0, 0.0, "%.2f"));
        ImGui::TextDisabled("Area %s · perimeter %s m", formatArea(std::abs(polygonArea(e->pts))).c_str(), formatLength(polylineLength(e->pts, true)).c_str());
        break;
    }
    case Kind::Point: {
        if (!e->pts.empty()) {
            track(ImGui::InputDouble("X (m)", &e->pts[0].x, 0.0, 0.0, "%.2f"));
            track(ImGui::InputDouble("Y (m)", &e->pts[0].y, 0.0, 0.0, "%.2f"));
        }
        track(ImGui::InputDouble("Size (m)", &e->width, 0.0, 0.0, "%.2f"));
        track(ImGui::InputDouble("Rotation (°)", &e->rotation, 0.0, 0.0, "%.1f"));
        { std::string m = e->material; if (materialCombo("Material", m, plan)) { pushUndo(); e->material = m; markChanged(); } }
        track(inputString("Piece", e->ref));
        break;
    }
    case Kind::Text: {
        track(inputString("Text", e->text));
        track(ImGui::InputDouble("Size (mm)", &e->textSize, 0.0, 0.0, "%.1f"));
        track(ImGui::InputDouble("Rotation (°)", &e->rotation, 0.0, 0.0, "%.1f"));
        break;
    }
    case Kind::Ref: {
        track(inputString("Plan", e->ref));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Relative to this plan's folder");
        ImGui::SameLine(0, 2);
        if (ImGui::SmallButton("...##ref")) {
            std::string out;
            const std::string dir = defaultDir();
            if (editor_os::openFileDialog("plan", dir.empty() ? nullptr : dir.c_str(), out)) {
                pushUndo();
                e->ref = relativeRefPath(baseDir(), std::filesystem::absolute(out).lexically_normal().string());
                markChanged();
            }
        }
        const RefEntry* re = refEntry(refAbs(*e));
        if (re && re->ok) {
            const Plan& c = re->plan;
            const int lv = std::clamp(e->refLevel, 0, (int)c.levels.size() - 1);
            if (ImGui::BeginCombo("Level", c.levels[(size_t)lv].name.c_str())) {
                for (int i = 0; i < (int)c.levels.size(); ++i)
                    if (ImGui::Selectable(c.levels[(size_t)i].name.c_str(), i == lv)) { pushUndo(); e->refLevel = i; markChanged(); }
                ImGui::EndCombo();
            }
            ImGui::TextDisabled("%s · 1:%d", c.name.c_str(), c.scale);
        } else ImGui::TextColored(ImVec4(0.85f, 0.3f, 0.2f, 1), "Cannot open: %s", re ? re->error.c_str() : "no path");
        {
            const std::string abs = refAbs(*e);
            ImGui::TextDisabled("Template: %s", libraryLabel(abs).c_str());
            int here = 0;
            const std::string target = std::filesystem::path(abs).lexically_normal().string();
            for (const Element& o : curLevel().elements)
                if (o.kind == Kind::Ref && std::filesystem::path(refAbs(o)).lexically_normal().string() == target) ++here;
            ImGui::TextDisabled("%d on this level · %d in the plan", here, countInstances(plan, baseDir(), abs));
            ImGui::SameLine();
            if (ImGui::SmallButton("Select all")) { selectInstances(abs); ImGui::PopItemWidth(); return; }
        }
        if (!e->pts.empty()) {
            track(ImGui::InputDouble("X (m)", &e->pts[0].x, 0.0, 0.0, "%.2f"));
            track(ImGui::InputDouble("Y (m)", &e->pts[0].y, 0.0, 0.0, "%.2f"));
        }
        track(ImGui::InputDouble("Rotation (°)", &e->rotation, 0.0, 0.0, "%.1f"));
        {
            double s = e->scale;
            const bool changed = ImGui::InputDouble("Scale", &s, 0.0, 0.0, "%.4g");
            if (ImGui::IsItemActivated()) pushUndo();
            if (changed && s > 0.0 && std::isfinite(s)) { e->scale = s; markChanged(); }   // 0 or less: ignored
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Size of the referenced plan, in 2D and 3D (height too); 1 = as drawn");
        }
        if (re && re->ok && ImGui::Button("Enter the plan")) { enterRef(*e); ImGui::PopItemWidth(); return; }
        break;
    }
    case Kind::Image: {
        track(inputString("File", e->ref));
        ImGui::SameLine(0, 2);
        if (ImGui::SmallButton("...##img")) {
            std::string out;
            const std::string dir = defaultDir();
            if (editor_os::openFileDialog("png", dir.empty() ? nullptr : dir.c_str(), out)) {
                pushUndo();
                e->ref = relativeRefPath(baseDir(), std::filesystem::absolute(out).lexically_normal().string());
                markChanged();
            }
        }
        float op = (float)e->opacity;
        if (ImGui::SliderFloat("Opacity", &op, 0.0f, 1.0f, "%.2f")) { e->opacity = op; markChanged(); }
        if (ImGui::IsItemActivated()) pushUndo();
        if (e->pts.size() >= 2) {
            track(ImGui::InputDouble("Left (m)", &e->pts[0].x, 0.0, 0.0, "%.2f"));
            track(ImGui::InputDouble("Bottom (m)", &e->pts[0].y, 0.0, 0.0, "%.2f"));
            track(ImGui::InputDouble("Right (m)", &e->pts[1].x, 0.0, 0.0, "%.2f"));
            track(ImGui::InputDouble("Top (m)", &e->pts[1].y, 0.0, 0.0, "%.2f"));
            const ImageTex* t = imageTexture(resolveRefPath(baseDir(), e->ref));
            if (t) {
                ImGui::TextDisabled("%d × %d px · %s × %s m", t->w, t->h, formatLength(std::abs(e->pts[1].x - e->pts[0].x)).c_str(),
                                    formatLength(std::abs(e->pts[1].y - e->pts[0].y)).c_str());
                if (ImGui::Button("Image aspect ratio")) {   // conserva el ancho, ajusta el alto
                    pushUndo();
                    const double w = std::abs(e->pts[1].x - e->pts[0].x);
                    e->pts[1].y = e->pts[0].y + w * t->h / std::max(t->w, 1);
                    markChanged();
                }
            } else {
                const auto it = imageCache.find(resolveRefPath(baseDir(), e->ref));
                ImGui::TextColored(ImVec4(0.85f, 0.3f, 0.2f, 1), "Cannot read: %s", it != imageCache.end() ? it->second.error.c_str() : "?");
            }
        }
        break;
    }
    case Kind::Dimension: {
        if (e->pts.size() >= 2) ImGui::TextDisabled("Measures %s m", formatLength(length(e->pts[1] - e->pts[0])).c_str());
        track(ImGui::InputDouble("Offset (m)", &e->offset, 0.0, 0.0, "%.2f"));
        track(inputString("Custom text", e->text));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Empty = the measurement");
        break;
    }
    }
    ImGui::PopItemWidth();

    // Datos libres: lore, notas, de quién es.
    ImGui::Separator();
    ImGui::TextUnformatted("Data");
    std::string removeKey;
    for (auto& kv : e->data) {
        ImGui::PushID(kv.first.c_str());
        ImGui::TextUnformatted(kv.first.c_str());
        ImGui::SameLine(90);
        ImGui::SetNextItemWidth(-30);
        track(inputString("##val", kv.second));
        ImGui::SameLine();
        if (ImGui::SmallButton("x")) removeKey = kv.first;
        ImGui::PopID();
    }
    if (!removeKey.empty()) { pushUndo(); e->data.erase(removeKey); markChanged(); }
    static char newKey[64] = "";
    ImGui::SetNextItemWidth(-60);
    ImGui::InputTextWithHint("##key", "key (lore, empire...)", newKey, sizeof newKey);
    ImGui::SameLine();
    if (ImGui::Button("Add") && newKey[0] && !e->data.count(newKey)) { pushUndo(); e->data[newKey] = ""; newKey[0] = 0; markChanged(); }
}

// ── El lienzo ───────────────────────────────────────────────────────────────────────────────────────────────────────────────────────

void PlanPanel::canvasInput(bool hovered, bool active) {
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mp = io.MousePos;
    const Vec2 raw = toWorld(mp.x, mp.y);
    cursorInCanvas = hovered;

    // Zoom con la rueda, alrededor del cursor.
    if (hovered && io.MouseWheel != 0.0f) {
        const double f = std::pow(1.18, io.MouseWheel);
        const double nz = std::clamp(zoom * f, kMinZoom, kMaxZoom);
        viewCenter = raw - (raw - viewCenter) * (zoom / nz);
        zoom = nz;
    }
    // Desplazar: botón central, o espacio + izquierdo.
    const bool spacePan = ImGui::IsKeyDown(ImGuiKey_Space) && !io.WantTextInput;
    if (hovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Middle) || (spacePan && ImGui::IsMouseClicked(ImGuiMouseButton_Left)))) {
        drag = Drag::Pan; panStartX = mp.x; panStartY = mp.y; panStartCenter = viewCenter;
    }
    if (drag == Drag::Pan) {
        viewCenter = panStartCenter + Vec2{ -(mp.x - panStartX) / zoom, (mp.y - panStartY) / zoom };
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Middle) && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) drag = Drag::None;
        return;
    }

    if (lookOnly()) { if (drag != Drag::Pan) drag = Drag::None; return; }   // nothing to edit from this side

    // El cursor, ajustado.
    SnapOptions so;
    so.grid = snapGrid; so.endpoints = snapEnds; so.midpoints = snapMid; so.onLine = snapOnLine;
    so.gridStep = plan.grid; so.radius = 8.0 / zoom;
    so.ortho = ortho != io.KeyShift;
    if (!draft.empty() && tool != Tool::Select) so.from = &draft.back();
    if (drag == Drag::Vertex) so.ignore = vertexOwner;
    const SnapResult sr = snapPoint(plan, level, raw, so);
    cursor = sr.p; cursorSnap = sr.kind;

    const double tol = 5.0 / zoom;
    if (tool == Tool::Select) {
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !spacePan) {
            if (const Element* e = plan.find(pickElement(plan, level, raw, tol)); e && e->kind == Kind::Ref) { drag = Drag::None; enterRef(*e); return; }
        }
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !spacePan) {
            dragStart = raw;
            dragUndoPushed = false;
            // A handle of the selected road (its width, a corner's radius, a junction's)? Double-click: back to the default.
            if (selection.size() == 1 && !curLevel().locked)
                if (Element* e = plan.find(selection[0]); e && isRoad(*e)) {
                    for (const RoadHandle& h : roadHandles(*e)) {
                        float sx, sy;
                        toScreen(h.at, sx, sy);
                        if (std::abs(sx - mp.x) > 6 || std::abs(sy - mp.y) > 6) continue;
                        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && h.kind != RoadHandle::Width) {
                            pushUndo();
                            if (h.kind == RoadHandle::Corner) setRoadCornerRadius(*e, h.index, -1.0);
                            else e->data.erase("junctionRadius");
                            markChanged();
                            drag = Drag::None;
                            return;
                        }
                        roadDrag = h;
                        drag = Drag::RoadHandle;
                        return;
                    }
                }
            // ¿Un vértice del elegido?
            vertexOwner = 0; vertexIndex = -1;
            if (selection.size() == 1)
                if (const Element* e = plan.find(selection[0]))
                    for (size_t i = 0; i < e->pts.size(); ++i) {
                        float sx, sy;
                        toScreen(e->pts[i], sx, sy);
                        if (std::abs(sx - mp.x) <= 5 && std::abs(sy - mp.y) <= 5) { vertexOwner = e->id; vertexIndex = (int)i; }
                    }
            if (vertexIndex >= 0 && !curLevel().locked) drag = Drag::Vertex;
            else {
                const uint32_t hit = pickElement(plan, level, raw, tol);
                if (hit && !curLevel().locked) {
                    if (!isSelected(hit) || io.KeyShift) select(hit, io.KeyShift);
                    drag = Drag::Move;
                    dragOriginals.clear();
                    for (uint32_t id : selection) if (const Element* e = plan.find(id)) dragOriginals.push_back(*e);
                } else if (hit) {
                    select(hit, io.KeyShift);
                } else {
                    if (!io.KeyShift) selection.clear();
                    drag = Drag::Box;
                }
            }
        }
        if (drag == Drag::Move && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            Vec2 d = raw - dragStart;
            if (snapGrid && plan.grid > 0.0) d = { std::round(d.x / plan.grid) * plan.grid, std::round(d.y / plan.grid) * plan.grid };
            if (length(d) > 0.0 && !dragUndoPushed) { pushUndo(); dragUndoPushed = true; }
            if (dragUndoPushed) {
                for (const Element& o : dragOriginals) {
                    Element* e = plan.find(o.id);
                    if (!e) continue;
                    if (o.kind == Kind::Opening) {
                        // Un hueco se mueve por su línea (salvo que la línea también se mueva).
                        if (std::find(selection.begin(), selection.end(), o.host) != selection.end()) continue;
                        if (const Element* host = plan.find(o.host)) {
                            const double a = openingAlongAt(*host, raw, o.width);
                            if (a >= 0.0) e->along = a;
                        }
                    } else {
                        *e = o;
                        translateElement(*e, d);
                    }
                }
                markChanged();
            }
        }
        if (drag == Drag::RoadHandle && ImGui::IsMouseDown(ImGuiMouseButton_Left) && selection.size() == 1) {
            if (Element* e = plan.find(selection[0]); e && isRoad(*e)) {
                const double d = dot(raw - roadDrag.origin, roadDrag.dir);
                auto fmt = [](double v) { char b[32]; std::snprintf(b, sizeof b, "%.4g", v); return std::string(b); };
                if (length(raw - dragStart) > 0.0 && !dragUndoPushed) { pushUndo(); dragUndoPushed = true; }
                if (dragUndoPushed) {
                    if (roadDrag.kind == RoadHandle::Width) {
                        double w = std::max(1.0, 2.0 * std::abs(d));
                        if (snapGrid && plan.grid > 0.0) w = std::max(1.0, std::round(w / plan.grid) * plan.grid);
                        e->thickness = w;
                        setStatus("Width " + formatLength(w) + " m");
                    } else if (roadDrag.kind == RoadHandle::Corner) {
                        const double R = std::clamp(d / std::max(roadDrag.perR, 1e-9), 0.0, roadDrag.maxR);
                        setRoadCornerRadius(*e, roadDrag.index, R < 0.05 ? 0.0 : R);
                        setStatus("Corner radius " + formatLength(R) + " m (max " + formatLength(roadDrag.maxR) + ")");
                    } else {
                        const double R = std::max(0.0, d / std::max(roadDrag.perR, 1e-9));
                        e->data["junctionRadius"] = fmt(R);
                        setStatus("Junction radius " + formatLength(R) + " m");
                    }
                    markChanged();
                }
            }
        }
        if (drag == Drag::Vertex && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (Element* e = plan.find(vertexOwner)) {
                if (vertexIndex < (int)e->pts.size() && length(cursor - e->pts[(size_t)vertexIndex]) > 0.0) {
                    if (!dragUndoPushed) { pushUndo(); dragUndoPushed = true; }
                    e->pts[(size_t)vertexIndex] = cursor;
                    markChanged();
                }
            }
        }
        if (drag == Drag::Box && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            Bounds b; b.add(dragStart); b.add(raw);
            for (uint32_t id : elementsInBox(plan, level, b)) if (!isSelected(id)) selection.push_back(id);
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && drag != Drag::Pan) drag = Drag::None;
        // Doble clic en un texto: a editarlo en propiedades (ya queda elegido).
        return;
    }

    // Las demás herramientas.
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !spacePan) clickTool(cursor, ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left));
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (draft.size() >= 2 && (tool == Tool::Line || tool == Tool::Outline || tool == Tool::Road)) finishDraft(false);
        else cancelDraft();
    }
    (void)active;
}


// ── The roads' stones (plan_roads.h), zoomed in: what the game lays, cut at the crossings ──────────────────────────────
void PlanPanel::ensureRoadCache() {
    if (level < 0 || level >= (int)plan.levels.size()) { roadCache.clear(); roadJunctionCache.clear(); return; }
    if (roadCacheRev != revision || roadCacheLevel != level) {
        roadCache = layoutRoadAxes(plan, plan.levels[(size_t)level]);
        roadJunctionCache = roadJunctions(roadCache);
        roadCacheRev = revision;
        roadCacheLevel = level;
    }
}

std::vector<PlanPanel::RoadHandle> PlanPanel::roadHandles(const Element& e) {
    std::vector<RoadHandle> out;
    if (!isRoad(e)) return out;
    const RoadLayout r = roadAxis(plan, e);
    if (r.axis.size() < 2) return out;
    // Width: both sides at mid-length.
    {
        Vec2 P, T, N;
        r.frame(0.5 * r.length(), P, T, N);
        for (double sd : { 1.0, -1.0 }) {
            RoadHandle h; h.kind = RoadHandle::Width; h.origin = P; h.dir = N * sd; h.at = P + N * (sd * 0.5 * r.width);
            out.push_back(h);
        }
    }
    // Each corner's radius, on its arc (a sharp one: a little off its point, along its bisector). A ring has none: its
    // radius is the ring's.
    if (!e.data.count("roundabout")) {
        const std::vector<RoadCorner> cs = roadCorners(e);
        for (size_t i = 0; i < cs.size(); ++i) {
            const RoadCorner& c = cs[i];
            if (c.midDistPerRadius <= 0.0) continue;
            RoadHandle h; h.kind = RoadHandle::Corner; h.index = i; h.origin = e.pts[i]; h.dir = c.bisector;
            h.perR = c.midDistPerRadius; h.maxR = c.maxRadius;
            h.at = c.arc ? c.mid : e.pts[i] + c.bisector * (10.0 / zoom);
            out.push_back(h);
        }
    }
    // The junction corners where it is the later road: their arc's middle.
    ensureRoadCache();
    for (const RoadJunctionCorner& j : roadJunctionCache) {
        if (j.minor >= roadCache.size() || roadCache[j.minor].id != e.id) continue;
        const Vec2 toC = j.C - j.Q;
        const double dQC = length(toC);
        if (dQC <= j.radius) continue;
        RoadHandle h; h.kind = RoadHandle::Junction; h.origin = j.Q; h.dir = toC * (1.0 / dQC);
        h.perR = (dQC - j.radius) / j.radius;   // |Q − arc middle| per unit radius (= 1/sin(φ/2) − 1)
        h.maxR = 1e4;
        h.at = j.Q + h.dir * (dQC - j.radius);
        out.push_back(h);
    }
    return out;
}

void PlanPanel::drawRoadStones(ImDrawList* dl) {
    if (level < 0 || level >= (int)plan.levels.size()) return;
    ensureRoadCache();
    if (roadCache.empty() || zoom < 6.0) return;   // a stone of 40 cm under ~3 px: the band says it all
    const Vec2 a = toWorld(canvasX, canvasY), b = toWorld(canvasX + canvasW, canvasY + canvasH);
    const Vec2 lo{ std::min(a.x, b.x), std::min(a.y, b.y) }, hi{ std::max(a.x, b.x), std::max(a.y, b.y) };
    std::vector<ImVec2> sp;
    for (size_t ri = 0; ri < roadCache.size(); ++ri) {
        RoadLayout& r = roadCache[ri];
        if (r.mats.empty()) continue;
        // The stretches of its axis in view (with its width): the s ranges to draw.
        const double reach = 0.5 * r.width + 1.0;
        std::vector<std::pair<double, double>> spans;
        for (size_t i = 0; i + 1 < r.axis.size(); ++i) {
            const Vec2 p = r.axis[i], q = r.axis[i + 1];
            if (std::max(p.x, q.x) + reach < lo.x || std::min(p.x, q.x) - reach > hi.x ||
                std::max(p.y, q.y) + reach < lo.y || std::min(p.y, q.y) - reach > hi.y) continue;
            if (!spans.empty() && spans.back().second >= r.S[i] - 1e-9) spans.back().second = r.S[i + 1];
            else spans.push_back({ r.S[i], r.S[i + 1] });
        }
        if (spans.empty()) continue;
        if (!r.laid) layRoadPieces(roadCache, ri, plan, roadJunctionCache);   // every road's axis is all it needs
        for (int pass = 0; pass < 2; ++pass)   // the bed first, the stones over it
        for (const auto& [s0, s1] : spans) {
            auto it = std::lower_bound(r.pieces.begin(), r.pieces.end(), s0 - 4.0, [](const RoadPiece& p, double s) { return p.centerS() < s; });
            for (; it != r.pieces.end() && it->centerS() <= s1 + 4.0; ++it) {
                if ((it->mat == 0) != (pass == 0)) continue;
                const RoadMaterial& m = r.mats[it->mat];
                sp.clear();
                for (const Vec2& v : r.outline(*it)) { float x, y; toScreen(v, x, y); sp.push_back(ImVec2(x, y)); }
                if (sp.size() < 3) continue;
                dl->AddConvexPolyFilled(sp.data(), (int)sp.size(), col32(m.color));
                if (it->mat != 0 && zoom >= 25.0) dl->AddPolyline(sp.data(), (int)sp.size(), IM_COL32(60, 55, 50, 90), ImDrawFlags_Closed, 1.0f);
            }
        }
    }
}

void PlanPanel::drawCanvas() {
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 sz = ImGui::GetContentRegionAvail();
    const float statusH = ImGui::GetTextLineHeightWithSpacing() + 2.0f;
    sz.y = std::max(sz.y - statusH, 50.0f);
    sz.x = std::max(sz.x, 50.0f);
    canvasX = p0.x; canvasY = p0.y; canvasW = sz.x; canvasH = sz.y;
    if (fitPending) { fitView(); fitPending = false; }

    ImGui::InvisibleButton("##canvas", sz, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    if (hovered || active || drag != Drag::None) canvasInput(hovered, active);
    // A template dragged from the library: placed where it is dropped (on the grid if snapping); the tool stays armed.
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* pl = lookOnly() ? nullptr : ImGui::AcceptDragDropPayload("PLAN_TEMPLATE")) {
            const ImVec2 m = ImGui::GetMousePos();
            Vec2 w = toWorld(m.x, m.y);
            if (snapGrid && plan.grid > 0.0) w = { std::round(w.x / plan.grid) * plan.grid, std::round(w.y / plan.grid) * plan.grid };
            pickTemplate(std::string((const char*)pl->Data));
            clickTool(w, false);
        }
        ImGui::EndDragDropTarget();
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + sz.x, p0.y + sz.y);
    dl->PushClipRect(p0, p1, true);
    dl->AddRectFilled(p0, p1, colorMode ? IM_COL32(246, 244, 238, 255) : IM_COL32(255, 255, 255, 255));

    // Rejilla: la del plano, espaciada si queda demasiado apretada; una gruesa cada 5.
    if (showGrid && plan.grid > 0.0) {
        double step = plan.grid;
        while (step * zoom < 10.0) step *= 5.0;
        const Vec2 wlo = toWorld(p0.x, p1.y), whi = toWorld(p1.x, p0.y);
        const long i0 = (long)std::floor(wlo.x / step), i1 = (long)std::ceil(whi.x / step);
        const long j0 = (long)std::floor(wlo.y / step), j1 = (long)std::ceil(whi.y / step);
        if (i1 - i0 < 2000 && j1 - j0 < 2000) {
            for (long i = i0; i <= i1; ++i) {
                float sx, sy; toScreen({ i * step, 0.0 }, sx, sy);
                dl->AddLine(ImVec2(sx, p0.y), ImVec2(sx, p1.y), i == 0 ? IM_COL32(200, 200, 215, 255) : (i % 5 == 0 ? IM_COL32(222, 222, 228, 255) : IM_COL32(238, 238, 242, 255)));
            }
            for (long j = j0; j <= j1; ++j) {
                float sx, sy; toScreen({ 0.0, j * step }, sx, sy);
                dl->AddLine(ImVec2(p0.x, sy), ImVec2(p1.x, sy), j == 0 ? IM_COL32(200, 200, 215, 255) : (j % 5 == 0 ? IM_COL32(222, 222, 228, 255) : IM_COL32(238, 238, 242, 255)));
            }
        }
    }

    // A view (front, side): its axis (x = 0, what a turned piece turns about) and the ground (height 0), named.
    if (lookNow() != "plan") {
        float ax, ay;
        toScreen({ 0.0, 0.0 }, ax, ay);
        const ImU32 axis = IM_COL32(46, 125, 215, 200), ground = IM_COL32(150, 110, 60, 220);
        if (ax >= p0.x && ax <= p1.x) {
            for (float y = p0.y; y < p1.y; y += 12.0f) dl->AddLine(ImVec2(ax, y), ImVec2(ax, std::min(y + 7.0f, p1.y)), axis, 1.5f);
            dl->AddText(ImVec2(ax + 4.0f, p0.y + 4.0f), axis, "axis");
        }
        if (ay >= p0.y && ay <= p1.y) {
            dl->AddLine(ImVec2(p0.x, ay), ImVec2(p1.x, ay), ground, 2.0f);
            dl->AddText(ImVec2(p0.x + 4.0f, ay + 2.0f), ground, lookNow() == "front" ? "ground · front view (from the south)" : "ground · side view (from the east)");
        }
    }

    // El dibujo: el nivel de debajo en gris y el actual (la misma lista que el PDF).
    const double ppm = pxPerMm();
    ImFont* font = ImGui::GetFont();
    std::vector<ImVec2> pts;
    // Lo que se ve, en metros (con un margen para los trazos gruesos): lo de fuera no se manda a ImGui.
    Bounds viewB;
    viewB.add(toWorld(p0.x - 8, p0.y - 8)); viewB.add(toWorld(p1.x + 8, p1.y + 8));
    auto visible = [&](const Bounds& b) { return !b.valid() || !(b.hi.x < viewB.lo.x || b.lo.x > viewB.hi.x || b.hi.y < viewB.lo.y || b.lo.y > viewB.hi.y); };
    auto paint = [&](const std::vector<Prim>& prims, const std::vector<Bounds>& bounds) {
        for (size_t i = 0; i < prims.size(); ++i) {
            const Prim& p = prims[i];
            if (!visible(bounds[i])) continue;
            pts.clear();
            for (const Vec2& w : p.pts) { float sx, sy; toScreen(w, sx, sy); pts.push_back(ImVec2(sx, sy)); }
            switch (p.type) {
            case Prim::Type::Fill: {
                if (pts.size() < 3) break;
                const ImageTex* t = p.texture.empty() ? nullptr : imageTexture(p.texture);
                const double tilePx = p.tileM * zoom;
                if (!t || !repeatOn || tilePx < 6.0) {   // no texture (or tiles too small to see): its colour
                    dl->AddConcavePolyFilled(pts.data(), (int)pts.size(), col32(t ? t->average : p.color));
                    break;
                }
                // The mip closest to a tile's size on screen, tiled by a REPEAT sampler: uv = world / tile, counted
                // from a whole tile near the view (so the floats stay small far from the origin).
                size_t m = 0;
                const int w0 = std::max(t->mips[0]->Width, t->mips[0]->Height);
                while (m + 1 < t->mips.size() && (w0 >> (m + 1)) >= tilePx) ++m;
                const Vec2 anchor{ std::floor(viewB.lo.x / p.tileM) * p.tileM, std::floor(viewB.lo.y / p.tileM) * p.tileM };
                dl->AddCallback(repeatOn, nullptr);
                dl->PushTexture(t->mips[m]->GetTexRef());
                const int v0 = dl->VtxBuffer.Size;
                dl->AddConcavePolyFilled(pts.data(), (int)pts.size(), IM_COL32_WHITE);
                for (int v = v0; v < dl->VtxBuffer.Size; ++v) {
                    ImDrawVert& vx = dl->VtxBuffer[v];
                    const Vec2 w = toWorld(vx.pos.x, vx.pos.y);
                    vx.uv = ImVec2((float)((w.x - anchor.x) / p.tileM), (float)(-(w.y - anchor.y) / p.tileM));   // image row 0 = top
                }
                dl->PopTexture();
                dl->AddCallback(repeatOff ? repeatOff : ImDrawCallback_ResetRenderState, nullptr);
                break;
            }
            case Prim::Type::Stroke: {
                const float w = (float)std::clamp(p.widthMm * ppm, 1.0, 8.0);
                if (pts.size() >= 2) dl->AddPolyline(pts.data(), (int)pts.size(), col32(p.color), w, p.closed ? ImDrawFlags_Closed : 0);
                break;
            }
            case Prim::Type::Image: {
                const ImageTex* t = pts.size() == 4 ? imageTexture(p.text) : nullptr;
                if (!t) {   // sin la imagen: su marco a la vista
                    if (pts.size() == 4) dl->AddPolyline(pts.data(), 4, IM_COL32(200, 80, 60, 255), 1.0f, ImDrawFlags_Closed);
                    break;
                }
                const double px = std::max(std::hypot(pts[1].x - pts[0].x, pts[1].y - pts[0].y), std::hypot(pts[3].x - pts[0].x, pts[3].y - pts[0].y));
                size_t m = 0;
                const int w0 = std::max(t->mips[0]->Width, t->mips[0]->Height);
                while (m + 1 < t->mips.size() && (w0 >> (m + 1)) >= px) ++m;
                dl->AddImageQuad(t->mips[m]->GetTexRef(), pts[0], pts[1], pts[2], pts[3], ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1),
                                 IM_COL32(255, 255, 255, (int)std::lround(255.0 * std::clamp(p.opacity, 0.0, 1.0))));
                break;
            }
            case Prim::Type::Text: {
                const float fs = (float)(p.sizeMm / 0.72 * ppm);
                if (fs < 5.0f || fs > 400.0f) break;
                float sx, sy; toScreen(p.at, sx, sy);
                const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, p.text.c_str());
                ImVec2 at(p.center ? sx - 0.5f * ts.x : sx, sy - ts.y * 0.85f);
                if (p.mask) dl->AddRectFilled(ImVec2(at.x - 2, at.y), ImVec2(at.x + ts.x + 2, at.y + ts.y), IM_COL32(255, 255, 255, 230));
                dl->AddText(font, fs, at, col32(p.color), p.text.c_str());
                break;
            }
            }
        }
    };
    auto boundsOf = [](const std::vector<Prim>& prims) {
        std::vector<Bounds> out(prims.size());
        for (size_t i = 0; i < prims.size(); ++i) {
            if (prims[i].type == Prim::Type::Text) continue;   // sin caja: siempre (son pocos)
            for (const Vec2& v : prims[i].pts) out[i].add(v);
        }
        return out;
    };
    updateRefExtents();

    // Referencias: pequeña en pantalla → su vista previa (una textura, cueste lo que cueste el plano de dentro);
    // grande → en vectorial (nítida). Fuera de la vista o de menos de 3 px, nada.
    constexpr double kVectorPx = 480.0;
    std::vector<uint32_t> expanded;    // las que van en vectorial (ordenadas: parte de la llave del dibujo guardado)
    struct Quad { ImTextureData* tex; ImVec2 q[4]; };
    std::vector<Quad> quads;
    if (curLevel().visible && !lookOnly())
        for (const Element& e : curLevel().elements) {
            if (e.kind != Kind::Ref || e.pts.empty()) continue;
            const Bounds eb = elementBounds(plan, e);
            const double px = eb.valid() ? std::max(eb.size().x, eb.size().y) * zoom : 1e9;
            if (!visible(eb) || px < 3.0) continue;
            const RefEntry::Tex* t = px < kVectorPx ? refPreview(refAbs(e), e.refLevel) : nullptr;
            if (!t) { expanded.push_back(e.id); continue; }
            // El nivel de detalle: el más pequeño que aún tiene al menos un texel por píxel.
            size_t m = 0;
            const int w0 = std::max(t->mips[0]->Width, t->mips[0]->Height);
            while (m + 1 < t->mips.size() && (w0 >> (m + 1)) >= px) ++m;
            Quad qd{ t->mips[m], {} };
            const Vec2 c[4] = { { t->view.lo.x, t->view.hi.y }, t->view.hi, { t->view.hi.x, t->view.lo.y }, t->view.lo };   // arriba-izq, arriba-der, abajo-der, abajo-izq
            for (int k = 0; k < 4; ++k) toScreen(refToParent(e, c[k]), qd.q[k].x, qd.q[k].y);
            quads.push_back(qd);
        }
    std::sort(expanded.begin(), expanded.end());

    // A view level: the plan's elevation from its side under everything (one image, made on a worker).
    updateElevation();
    const std::string seen = lookNow();
    const bool onlyLook = lookOnly();
    if (seen != "plan" && elevation.show && elevation.view == seen && !elevation.mips.empty() && visible(elevation.extent)) {
        const Bounds& eb = elevation.extent;
        float x0, y0, x1, y1;
        toScreen({ eb.lo.x, eb.hi.y }, x0, y0);
        toScreen({ eb.hi.x, eb.lo.y }, x1, y1);
        const double px = std::max(x1 - x0, y1 - y0);
        size_t m = 0;
        const int w0 = std::max(elevation.mips[0]->Width, elevation.mips[0]->Height);
        while (m + 1 < elevation.mips.size() && (w0 >> (m + 1)) >= px) ++m;
        dl->AddImage(elevation.mips[m]->GetTexRef(), ImVec2(x0, y0), ImVec2(x1, y1));
        updateElevationDetail(viewB);
        if (!elevation.detail.empty() && elevation.detailRevision == elevation.revision && elevation.detailView == elevation.view &&
            visible(elevation.detailExtent)) {
            // Over the image, what it has more sharply (the same drawing: it lines up).
            const Bounds& db = elevation.detailExtent;
            toScreen({ db.lo.x, db.hi.y }, x0, y0);
            toScreen({ db.hi.x, db.lo.y }, x1, y1);
            const double dpx = std::max(x1 - x0, y1 - y0);
            size_t k = 0;
            const int d0 = std::max(elevation.detail[0]->Width, elevation.detail[0]->Height);
            while (k + 1 < elevation.detail.size() && (d0 >> (k + 1)) >= dpx) ++k;
            dl->AddImage(elevation.detail[k]->GetTexRef(), ImVec2(x0, y0), ImVec2(x1, y1));
        }
    }
    if (seen != "plan" && elevation.show && elevation.job.valid())
        dl->AddText(ImVec2(p0.x + 8.0f, p1.y - 22.0f), IM_COL32(120, 120, 130, 255), "making the elevation...");
    if (onlyLook)
        dl->AddText(ImVec2(p0.x + 8.0f, p0.y + 22.0f), IM_COL32(120, 120, 130, 255),
                    "Looking only: to draw on this side, add a level with View = this side (Levels panel).");

    // El dibujo se rehace solo si algo de lo que lo decide cambió; si no, el de antes (moverse y hacer zoom no lo rehacen).
    // The level below in grey only if it is drawn the same way (a front view under a plan would not line up).
    const bool wantGhost = !onlyLook && ghostBelow && level > 0 && plan.levels[(size_t)level - 1].visible &&
                           plan.levels[(size_t)level - 1].view == plan.levels[(size_t)level].view;
    DrawCache& dc = drawCache;
    if (dc.revision != revision || dc.refGeneration != refGeneration || dc.level != level || dc.color != colorMode || dc.ghost != wantGhost || dc.textures != showTextures ||
        dc.scale != plan.scale || dc.expanded != expanded || dc.lookOnly != onlyLook) {
        dc.lookOnly = onlyLook;
        dc.revision = revision; dc.refGeneration = refGeneration; dc.level = level; dc.color = colorMode; dc.ghost = wantGhost; dc.textures = showTextures;
        dc.scale = plan.scale; dc.expanded = expanded;
        DrawOptions dopt = drawOptions();
        dc.ghostPrims.clear(); dc.fills.clear(); dc.rest.clear();
        if (wantGhost) {
            DrawOptions g = dopt; g.ghost = true; g.labels = false;
            g.expandRef = [](const Element&) { return false; };   // el de debajo, sin lo que tenga dentro
            dc.ghostPrims = buildDrawing(plan, level - 1, g);
        }
        if (curLevel().visible && !onlyLook) {
            dopt.expandRef = [&expanded](const Element& e) { return std::binary_search(expanded.begin(), expanded.end(), e.id); };
            std::vector<Prim> prims = buildDrawing(plan, level, dopt);
            // Los rellenos de aquí debajo, encima lo de dentro (las vistas previas) y luego el resto, como en el vectorial.
            const auto firstNonFill = std::find_if(prims.begin(), prims.end(), [](const Prim& p) { return p.type != Prim::Type::Fill && p.type != Prim::Type::Image; });
            dc.fills.assign(std::make_move_iterator(prims.begin()), std::make_move_iterator(firstNonFill));
            dc.rest.assign(std::make_move_iterator(firstNonFill), std::make_move_iterator(prims.end()));
        }
        dc.ghostB = boundsOf(dc.ghostPrims); dc.fillsB = boundsOf(dc.fills); dc.restB = boundsOf(dc.rest);
    }
    paint(dc.ghostPrims, dc.ghostB);
    paint(dc.fills, dc.fillsB);
    for (const Quad& qd : quads) dl->AddImageQuad(qd.tex->GetTexRef(), qd.q[0], qd.q[1], qd.q[2], qd.q[3]);
    paint(dc.rest, dc.restB);

    // Lo elegido y lo que hay bajo el cursor.
    auto outline = [&](const Element& e, ImU32 c, float w) {
        auto poly = [&](const std::vector<Vec2>& v, bool closed) {
            pts.clear();
            for (const Vec2& q : v) { float sx, sy; toScreen(q, sx, sy); pts.push_back(ImVec2(sx, sy)); }
            if (pts.size() >= 2) dl->AddPolyline(pts.data(), (int)pts.size(), c, w, closed ? ImDrawFlags_Closed : 0);
        };
        switch (e.kind) {
        case Kind::Line:
            if (isMolding(e) && e.host) {
                const MoldingPath mp = moldingPath(plan, level, e);
                if (mp.host) { poly(moldingFaceLine(mp), mp.closed); break; }
            }
            poly(e.pts, e.closed && e.pts.size() >= 3);
            break;
        case Kind::Outline: poly(e.pts, true); break;
        case Kind::Ref: { const auto c = refCorners(e); if (c.size() == 4) poly(c, true); break; }
        case Kind::Opening:
            if (const Element* h = plan.find(e.host)) { const OpeningFrame f = openingFrame(e, *h); if (f.valid) poly({ f.jambA, f.jambB }, false); }
            break;
        default: {
            const Bounds b = elementBounds(plan, e);
            if (b.valid()) poly({ b.lo, { b.hi.x, b.lo.y }, b.hi, { b.lo.x, b.hi.y } }, true);
        }
        }
    };
    if (tool == Tool::Select && hovered && drag == Drag::None && !onlyLook) {
        const uint32_t h = pickElement(plan, level, toWorld(ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y), 5.0 / zoom);
        if (h && !isSelected(h)) if (const Element* e = plan.find(h)) outline(*e, kHover, 3.0f);
    }
    drawRoadStones(dl);
    for (uint32_t id : selection)
        if (const Element* e = plan.find(id)) {
            outline(*e, kAccent, 2.0f);
            if (selection.size() == 1)
                for (const Vec2& q : e->pts) {
                    float sx, sy; toScreen(q, sx, sy);
                    dl->AddRectFilled(ImVec2(sx - 3.5f, sy - 3.5f), ImVec2(sx + 3.5f, sy + 3.5f), IM_COL32(255, 255, 255, 255));
                    dl->AddRect(ImVec2(sx - 3.5f, sy - 3.5f), ImVec2(sx + 3.5f, sy + 3.5f), kAccent, 0.0f, 0, 1.5f);
                }
            // A road's handles: width (diamonds on its sides), corner radii (dots on the arcs), junction radii (dots, orange).
            if (selection.size() == 1 && isRoad(*e) && !onlyLook)
                for (const RoadHandle& h : roadHandles(*e)) {
                    float sx, sy; toScreen(h.at, sx, sy);
                    const ImU32 c = h.kind == RoadHandle::Junction ? kDraft : kAccent;
                    if (h.kind == RoadHandle::Width) {
                        const ImVec2 d[4] = { ImVec2(sx, sy - 5), ImVec2(sx + 5, sy), ImVec2(sx, sy + 5), ImVec2(sx - 5, sy) };
                        dl->AddConvexPolyFilled(d, 4, IM_COL32(255, 255, 255, 255));
                        dl->AddPolyline(d, 4, c, ImDrawFlags_Closed, 1.5f);
                    } else {
                        dl->AddCircleFilled(ImVec2(sx, sy), 4.5f, IM_COL32(255, 255, 255, 255));
                        dl->AddCircle(ImVec2(sx, sy), 4.5f, c, 0, 1.5f);
                    }
                }
        }
    if (drag == Drag::Box) {
        float ax, ay; toScreen(dragStart, ax, ay);
        const ImVec2 mp = ImGui::GetIO().MousePos;
        dl->AddRectFilled(ImVec2(std::min(ax, mp.x), std::min(ay, mp.y)), ImVec2(std::max(ax, mp.x), std::max(ay, mp.y)), IM_COL32(46, 125, 215, 30));
        dl->AddRect(ImVec2(std::min(ax, mp.x), std::min(ay, mp.y)), ImVec2(std::max(ax, mp.x), std::max(ay, mp.y)), kAccent);
    }

    // Lo que se está dibujando.
    if (tool != Tool::Select && cursorInCanvas) {
        std::vector<Vec2> prev = draft;
        if (tool == Tool::Rect && !draft.empty()) prev = { draft[0], { cursor.x, draft[0].y }, cursor, { draft[0].x, cursor.y }, draft[0] };
        else if (tool != Tool::Point && tool != Tool::Text && tool != Tool::Opening) prev.push_back(cursor);
        if (tool == Tool::Road && prev.size() >= 2) {   // the road as it will lie: its turned axis and its sides
            Element tmp; tmp.kind = Kind::Line; tmp.pts = prev; tmp.thickness = std::max(1.0, toolRoadWidth); tmp.data["road"] = "draft";
            if (toolRoadRadius > 0.0) tmp.data["radius"] = std::to_string(toolRoadRadius);
            const RoadLayout r = roadAxis(plan, tmp);
            for (const double o : { -0.5 * tmp.thickness, 0.5 * tmp.thickness }) {
                pts.clear();
                for (size_t k = 0; k < r.axis.size(); ++k) { float sx, sy; toScreen(r.axis[k] + r.normal[k] * o, sx, sy); pts.push_back(ImVec2(sx, sy)); }
                if (pts.size() >= 2) dl->AddPolyline(pts.data(), (int)pts.size(), kDraft, 1.5f, 0);
            }
        }
        if (tool == Tool::Roundabout && draft.size() == 1) {   // the ring as it will lie: its two sides
            float cx, cy; toScreen(draft[0], cx, cy);
            const double R = length(cursor - draft[0]);
            for (const double o : { -0.5 * toolRoadWidth, 0.5 * toolRoadWidth })
                if (R + o > 0.0) dl->AddCircle(ImVec2(cx, cy), (float)((R + o) * zoom), kDraft, 96, 1.5f);
            char b[64];
            std::snprintf(b, sizeof b, "R %s m", formatLength(R).c_str());
            float sx, sy; toScreen(cursor, sx, sy);
            dl->AddText(ImVec2(sx + 12, sy - 18), kDraft, b);
        }
        if (tool == Tool::Line && toolThickness > 0.0 && prev.size() >= 2) {
            Element tmp; tmp.kind = Kind::Line; tmp.pts = prev; tmp.thickness = toolThickness;
            for (const auto& ed : lineBand(tmp, {}).edges) {
                pts.clear();
                for (const Vec2& q : ed) { float sx, sy; toScreen(q, sx, sy); pts.push_back(ImVec2(sx, sy)); }
                dl->AddPolyline(pts.data(), (int)pts.size(), kDraft, 1.5f, 0);
            }
        }
        pts.clear();
        for (const Vec2& q : prev) { float sx, sy; toScreen(q, sx, sy); pts.push_back(ImVec2(sx, sy)); }
        if (pts.size() >= 2) dl->AddPolyline(pts.data(), (int)pts.size(), kDraft, 1.0f, 0);
        if (tool == Tool::Dimension && draft.size() == 2) {
            Element tmp; tmp.kind = Kind::Dimension; tmp.pts = draft;
            tmp.offset = dot(cursor - draft[0], perp(normalize(draft[1] - draft[0])));
            for (const auto& l : dimensionGeom(tmp, mmToWorld(2.0, plan.scale)).lines) {
                float ax, ay, bx, by; toScreen(l.first, ax, ay); toScreen(l.second, bx, by);
                dl->AddLine(ImVec2(ax, ay), ImVec2(bx, by), kDraft);
            }
        }
        // El largo y el ángulo del tramo en curso.
        if (!draft.empty() && tool != Tool::Rect) {
            const Vec2 d = cursor - draft.back();
            char b[96];
            std::snprintf(b, sizeof b, "%s m  %.0f°", formatLength(length(d)).c_str(), std::atan2(d.y, d.x) * 180.0 / 3.14159265358979);
            float sx, sy; toScreen(cursor, sx, sy);
            dl->AddText(ImVec2(sx + 12, sy + 10), kDraft, b);
        } else if (tool == Tool::Rect && !draft.empty()) {
            char b[96];
            std::snprintf(b, sizeof b, "%s × %s m", formatLength(std::abs(cursor.x - draft[0].x)).c_str(), formatLength(std::abs(cursor.y - draft[0].y)).c_str());
            float sx, sy; toScreen(cursor, sx, sy);
            dl->AddText(ImVec2(sx + 12, sy + 10), kDraft, b);
        }
    }
    // La marca del ajuste.
    if (cursorInCanvas && cursorSnap != SnapKind::None && cursorSnap != SnapKind::Grid) {
        float sx, sy; toScreen(cursor, sx, sy);
        dl->AddRect(ImVec2(sx - 5, sy - 5), ImVec2(sx + 5, sy + 5), IM_COL32(20, 160, 60, 255), 0.0f, 0, 1.5f);
        dl->AddText(ImVec2(sx + 8, sy - 18), IM_COL32(20, 140, 50, 255), snapLabel(cursorSnap));
    } else if (cursorInCanvas && tool != Tool::Select) {
        float sx, sy; toScreen(cursor, sx, sy);
        dl->AddCircle(ImVec2(sx, sy), 3.0f, kDraft);
    }
    dl->PopClipRect();

    // Barra de estado.
    char buf[256];
    std::snprintf(buf, sizeof buf, "x %s  y %s   ·   level: %s   ·   1:%d   ·   %zu selected   ·   ", formatLength(cursor.x).c_str(), formatLength(cursor.y).c_str(),
                  curLevel().name.c_str(), plan.scale, selection.size());
    ImGui::TextUnformatted(buf);
    ImGui::SameLine(0, 0);
    ImGui::TextDisabled("%s", status.c_str());
}

// ── PDF ─────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────────

void PlanPanel::drawPdfPopup() {
    if (pdfPopup) { ImGui::OpenPopup("Export to PDF"); pdfPopup = false; }
    if (!ImGui::BeginPopupModal("Export to PDF", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    static const char* papers[] = { "A4", "A3", "A2", "A1", "A0" };
    int pi = 1;
    for (int i = 0; i < 5; ++i) if (pdfOpts.paper == papers[i]) pi = i;
    ImGui::SetNextItemWidth(120);
    if (ImGui::Combo("Paper", &pi, papers, 5)) pdfOpts.paper = papers[pi];
    ImGui::SameLine(); ImGui::Checkbox("Landscape", &pdfOpts.landscape);
    ImGui::SetNextItemWidth(120);
    const std::string cur = pdfOpts.scale > 0 ? "1:" + std::to_string(pdfOpts.scale) : "Fit";
    if (ImGui::BeginCombo("Scale", cur.c_str())) {
        if (ImGui::Selectable("Fit", pdfOpts.scale == 0)) pdfOpts.scale = 0;
        for (int s : standardScales()) if (ImGui::Selectable(("1:" + std::to_string(s)).c_str(), s == pdfOpts.scale)) pdfOpts.scale = s;
        ImGui::EndCombo();
    }
    // What is printed: the levels (one sheet each) or the elevation from a side (one sheet).
    static const char* lookLabels[] = { "Plan levels", "Front elevation", "Side elevation" };
    static const char* lookIds[] = { "plan", "front", "side" };
    int lk = 0;
    for (int i = 0; i < 3; ++i) if (pdfOpts.look == lookIds[i]) lk = i;
    ImGui::SetNextItemWidth(160);
    if (ImGui::Combo("Print", &lk, lookLabels, 3)) pdfOpts.look = lookIds[lk];
    const bool printLook = pdfOpts.look != "plan";
    PdfOptions probe = pdfOpts;
    // The elevation the canvas already made for that side, if it is current: the PDF prints the same (and its scale
    // is known now); else it is made on export (seconds for a big plan).
    const bool lookReady = printLook && elevation.view == pdfOpts.look && elevation.prims && elevation.revision == revision &&
                           elevation.refGeneration == refGeneration;
    if (lookReady) { probe.lookPrims = elevation.prims; probe.lookExtent = elevation.extent; }
    probe.resolver = [this](const std::string& a) { return resolveRef(a); };
    probe.textureFile = [this](const std::string& src) { return textureFile(src); };
    probe.planPath = path;
    if (path.empty() && !projectRoot.empty()) probe.planPath = projectRoot + "/unsaved.plan";   // la carpeta de sus referencias
    probe.levels.clear();
    for (size_t i = 0; i < pdfLevels.size(); ++i) if (pdfLevels[i]) probe.levels.push_back((int)i);
    if (!printLook || lookReady) ImGui::TextDisabled("-> will print at 1:%d", pdfScale(plan, probe));
    else ImGui::TextDisabled("-> scale found on export (look at this side first to see it here)");
    if (pdfLevels.size() != plan.levels.size()) pdfLevels.assign(plan.levels.size(), 1);
    if (!printLook) {
        ImGui::TextUnformatted("Levels (one sheet each):");
        for (size_t i = 0; i < plan.levels.size(); ++i) {
            bool on = pdfLevels[i] != 0;
            ImGui::PushID((int)i);
            if (ImGui::Checkbox(plan.levels[i].name.c_str(), &on)) pdfLevels[i] = on ? 1 : 0;
            ImGui::PopID();
        }
    } else ImGui::TextDisabled("Every visible level, references included, seen from the %s.", pdfOpts.look == "front" ? "south" : "east");
    ImGui::Checkbox("Color", &pdfOpts.color);
    ImGui::SameLine(); ImGui::BeginDisabled(!pdfOpts.color); ImGui::Checkbox("Textures", &pdfOpts.textures); ImGui::EndDisabled();
    ImGui::SameLine(); ImGui::Checkbox("Hatch", &pdfOpts.hatch);
    ImGui::SameLine(); ImGui::Checkbox("Title block", &pdfOpts.titleBlock);
    if (!printLook) { ImGui::SameLine(); ImGui::Checkbox("Level below in grey", &pdfOpts.ghostBelow); }
    ImGui::SetNextItemWidth(420);
    ImGui::InputText("File", pdfPath, sizeof pdfPath);
    ImGui::SameLine();
    if (ImGui::Button("...")) {
        std::string out;
        const std::string dir = defaultDir();
        if (editor_os::saveFileDialog("pdf", dir.empty() ? nullptr : dir.c_str(), out)) {
            std::string s = out;
            if (std::filesystem::path(s).extension() != ".pdf") s += ".pdf";
            std::snprintf(pdfPath, sizeof pdfPath, "%s", s.c_str());
        }
    }
    if (ImGui::Button("Export", ImVec2(120, 0))) {
        std::string err;
        int used = 0;
        if (probe.levels.empty() && !printLook) setStatus("No level selected");
        else if (exportPdf(plan, probe, pdfPath, &err, &used)) {
            setStatus(std::string("PDF at 1:") + std::to_string(used) + " -> " + pdfPath);
            ImGui::CloseCurrentPopup();
        } else setStatus("Could not export: " + err);
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120, 0))) ImGui::CloseCurrentPopup();
    if (!status.empty()) ImGui::TextDisabled("%s", status.c_str());
    ImGui::EndPopup();
}
