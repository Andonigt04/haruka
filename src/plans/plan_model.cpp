#include "plans/plan_model.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

namespace plans {

using json = nlohmann::json;

namespace {
struct KindInfo { Kind k; const char* name; const char* label; };
const KindInfo kKinds[] = {
    { Kind::Line, "line", "Line" },       { Kind::Opening, "opening", "Opening" }, { Kind::Outline, "outline", "Outline" },
    { Kind::Point, "point", "Point" },     { Kind::Text, "text", "Text" },       { Kind::Dimension, "dimension", "Dimension" },
    { Kind::Ref, "ref", "Reference" },    { Kind::Image, "image", "Image" },
};

std::string hexColor(uint32_t c) {
    char b[8];
    std::snprintf(b, sizeof b, "#%06X", (unsigned)(c & 0xFFFFFF));
    return b;
}
uint32_t parseColor(const json& j, uint32_t fallback) {
    if (j.is_string()) {
        std::string s = j.get<std::string>();
        if (!s.empty() && s[0] == '#') s.erase(0, 1);
        if (s.size() == 6) return (uint32_t)std::strtoul(s.c_str(), nullptr, 16);
    }
    if (j.is_number_unsigned() || j.is_number_integer()) return (uint32_t)j.get<int64_t>() & 0xFFFFFF;
    return fallback;
}
json pts(const std::vector<Vec2>& v) {
    json a = json::array();
    for (const Vec2& p : v) a.push_back({ p.x, p.y });
    return a;
}
std::vector<Vec2> pts(const json& j) {
    std::vector<Vec2> v;
    if (!j.is_array()) return v;
    for (const json& p : j)
        if (p.is_array() && p.size() >= 2) v.push_back({ p[0].get<double>(), p[1].get<double>() });
    return v;
}
template <class T> T get(const json& j, const char* key, T fallback) {
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) return fallback;
    try { return it->get<T>(); } catch (...) { return fallback; }
}
} // namespace

const char* kindName(Kind k) { for (const auto& i : kKinds) if (i.k == k) return i.name; return "line"; }
const char* kindLabel(Kind k) { for (const auto& i : kKinds) if (i.k == k) return i.label; return "?"; }
bool parseKind(const std::string& s, Kind& out) {
    for (const auto& i : kKinds) if (s == i.name) { out = i.k; return true; }
    return false;
}

Element* Plan::find(uint32_t id) {
    for (Level& l : levels) for (Element& e : l.elements) if (e.id == id) return &e;
    return nullptr;
}
const Element* Plan::find(uint32_t id) const { return const_cast<Plan*>(this)->find(id); }
int Plan::levelOf(uint32_t id) const {
    for (size_t i = 0; i < levels.size(); ++i) for (const Element& e : levels[i].elements) if (e.id == id) return (int)i;
    return -1;
}
const Material* Plan::material(const std::string& id) const {
    if (id.empty()) return nullptr;
    for (const Material& m : materials) if (m.id == id) return &m;
    return nullptr;
}

std::vector<Material> defaultMaterials() {
    // Rayados de arquitecto: el de cada material es el convencional (ladrillo a 45°, hormigón cruzado, tierra y agua
    // apenas marcados…). El color es para el modo color y para el 3D.
    // Laid materials carry their real unit: brick 24 × 6.5 cm + 1 cm joint, ashlar 90 × 45, boards 4 m × 20 cm.
    auto laid = [](Material m, double len, double height, double joint, bool bond) {
        m.unit.len = len; m.unit.height = height; m.unit.joint = joint; m.unit.bond = bond;
        return m;
    };
    auto cored = [](Material m, const char* core) { m.core = core; return m; };
    return {
        laid({ "brick",  "Brick",   0xA0523C, "lines", 45.0, 1.2, "" }, 0.25, 0.075, 0.01, true),
        laid({ "stone",    "Stone",     0x9A968C, "cross", 45.0, 2.0, "" }, 0.90, 0.45, 0.012, true),
        laid({ "wood",    "Wood",     0x9C7448, "lines", 0.0,  1.0, "" }, 4.00, 0.20, 0.004, true),
        { "concrete",  "Concrete",   0xA8A8A4, "cross", 45.0, 1.2, "" },
        cored({ "plaster",      "Plaster",       0xE8E4DA, "none",  0.0,  1.5, "" }, "brick"),
        { "roof_tile",      "Roof tile",       0xB4552E, "lines", 135.0, 1.6, "" },
        { "earth",    "Earth",     0x8A7556, "dots",  0.0,  2.5, "" },
        { "paving",   "Paving",    0x7C7A76, "grid",  0.0,  2.0, "" },
        { "water",      "Water",       0x5B86A8, "lines", 0.0,  3.0, "" },
        { "vegetation","Vegetation", 0x6B8A4E, "dots",  0.0,  2.0, "" },
        { "mortar",   "Mortar",    0xC9C3B5, "dots",  0.0,  1.0, "" },
    };
}

Plan defaultPlan() {
    Plan p;
    p.materials = defaultMaterials();
    p.levels.push_back(Level{});
    return p;
}

std::string toJson(const Plan& plan) {
    json j;
    j["format"] = "haruka-plan";
    j["version"] = plan.version;
    j["name"] = plan.name;
    if (!plan.author.empty()) j["author"] = plan.author;
    j["scale"] = plan.scale;
    j["grid"] = plan.grid;
    j["nextId"] = plan.nextId;
    if (!plan.data.empty()) j["data"] = plan.data;
    json mats = json::array();
    for (const Material& m : plan.materials) {
        json o{ { "id", m.id }, { "name", m.name }, { "color", hexColor(m.color) }, { "hatch", m.hatch },
                { "hatchAngle", m.hatchAngle }, { "hatchSpacing", m.hatchSpacing } };
        if (!m.texture.empty()) { o["texture"] = m.texture; o["textureSize"] = m.textureSize; }
        if (m.unit.laid()) {
            json u{ { "len", m.unit.len }, { "height", m.unit.height }, { "joint", m.unit.joint }, { "bond", m.unit.bond } };
            if (m.unit.mortar != "mortar") u["mortar"] = m.unit.mortar;
            o["unit"] = u;
        }
        if (!m.core.empty()) o["core"] = m.core;
        mats.push_back(o);
    }
    j["materials"] = mats;
    if (!plan.roof.empty()) {
        j["roof"] = plan.roof;
        j["roofPitch"] = plan.roofPitch;
        if (!plan.roofMaterial.empty()) j["roofMaterial"] = plan.roofMaterial;
    }
    json levels = json::array();
    for (const Level& l : plan.levels) {
        json lo{ { "name", l.name }, { "elevation", l.elevation }, { "height", l.height } };
        if (!l.visible) lo["visible"] = false;
        if (l.locked) lo["locked"] = true;
        if (l.isView()) lo["view"] = l.view;
        json els = json::array();
        for (const Element& e : l.elements) {
            json o{ { "id", e.id }, { "kind", kindName(e.kind) } };
            if (!e.name.empty()) o["name"] = e.name;
            if (!e.data.empty()) o["data"] = e.data;
            switch (e.kind) {
            case Kind::Line:
                o["points"] = pts(e.pts);
                if (e.closed) o["closed"] = true;
                o["thickness"] = e.thickness;
                if (e.height > 0.0) o["height"] = e.height;
                if (e.base != 0.0) o["base"] = e.base;
                if (!e.material.empty()) o["material"] = e.material;
                if (!e.material2.empty()) o["material2"] = e.material2;
                if (!e.ref.empty()) {   // a molding: its profile, and the wall it runs on
                    o["ref"] = e.ref;
                    if (e.refLevel != 0) o["refLevel"] = e.refLevel;
                    if (e.scale != 1.0) o["scale"] = e.scale;
                    if (e.host) o["host"] = e.host;
                    if (e.flip) o["flip"] = true;
                }
                break;
            case Kind::Opening:
                o["host"] = e.host; o["along"] = e.along; o["width"] = e.width; o["style"] = e.style;
                if (e.height > 0.0) o["height"] = e.height;
                o["base"] = e.base;
                if (e.flip) o["flip"] = true;
                if (e.mirror) o["mirror"] = true;
                if (e.head != "flat") o["head"] = e.head;
                if (!e.material.empty()) o["material"] = e.material;
                if (!e.ref.empty()) o["ref"] = e.ref;
                break;
            case Kind::Outline:
                o["points"] = pts(e.pts);
                if (!e.material.empty()) o["material"] = e.material;
                if (!e.material2.empty()) o["material2"] = e.material2;
                if (e.height > 0.0) o["height"] = e.height;
                if (e.base != 0.0) o["base"] = e.base;
                break;
            case Kind::Point:
                o["points"] = pts(e.pts); o["rotation"] = e.rotation; o["width"] = e.width;
                if (!e.ref.empty()) o["ref"] = e.ref;
                if (!e.material.empty()) o["material"] = e.material;
                break;
            case Kind::Text:
                o["points"] = pts(e.pts); o["text"] = e.text; o["textSize"] = e.textSize;
                if (e.rotation != 0.0) o["rotation"] = e.rotation;
                break;
            case Kind::Dimension:
                o["points"] = pts(e.pts); o["offset"] = e.offset;
                if (!e.text.empty()) o["text"] = e.text;
                break;
            case Kind::Image:
                o["points"] = pts(e.pts); o["ref"] = e.ref; o["opacity"] = e.opacity;
                break;
            case Kind::Ref:
                o["points"] = pts(e.pts); o["ref"] = e.ref; o["rotation"] = e.rotation;
                if (e.refLevel != 0) o["refLevel"] = e.refLevel;
                if (e.scale != 1.0) o["scale"] = e.scale;
                if (e.base != 0.0) o["base"] = e.base;   // raised over its level's floor (on pillars)
                o["extent"] = { e.extentLo.x, e.extentLo.y, e.extentHi.x, e.extentHi.y };
                break;
            }
            els.push_back(o);
        }
        lo["elements"] = els;
        levels.push_back(lo);
    }
    j["levels"] = levels;
    return j.dump(2);
}

bool fromJson(const std::string& text, Plan& out, std::string* error) {
    json j;
    try { j = json::parse(text); } catch (const std::exception& ex) {
        if (error) *error = std::string("invalid JSON: ") + ex.what();
        return false;
    }
    if (!j.is_object() || get<std::string>(j, "format", "") != "haruka-plan") {
        if (error) *error = "not a plan (missing \"format\": \"haruka-plan\")";
        return false;
    }
    Plan p;
    p.version = get<int>(j, "version", 1);
    p.name = get<std::string>(j, "name", p.name);
    p.author = get<std::string>(j, "author", "");
    p.scale = std::max(1, get<int>(j, "scale", 100));
    p.grid = get<double>(j, "grid", 0.5);
    p.data = get<std::map<std::string, std::string>>(j, "data", {});
    if (auto it = j.find("materials"); it != j.end() && it->is_array())
        for (const json& m : *it) {
            Material mt;
            mt.id = get<std::string>(m, "id", "");
            mt.name = get<std::string>(m, "name", mt.id);
            mt.color = m.contains("color") ? parseColor(m["color"], mt.color) : mt.color;
            mt.hatch = get<std::string>(m, "hatch", mt.hatch);
            mt.hatchAngle = get<double>(m, "hatchAngle", mt.hatchAngle);
            mt.hatchSpacing = get<double>(m, "hatchSpacing", mt.hatchSpacing);
            mt.texture = get<std::string>(m, "texture", "");
            mt.textureSize = std::max(get<double>(m, "textureSize", mt.textureSize), 1e-3);
            if (auto u = m.find("unit"); u != m.end() && u->is_object()) {
                mt.unit.len = std::max(get<double>(*u, "len", 0.0), 0.0);
                mt.unit.height = std::max(get<double>(*u, "height", 0.0), 0.0);
                mt.unit.joint = std::clamp(get<double>(*u, "joint", mt.unit.joint), 0.0, 0.5 * std::min(mt.unit.len, mt.unit.height));
                mt.unit.bond = get<bool>(*u, "bond", true);
                mt.unit.mortar = get<std::string>(*u, "mortar", mt.unit.mortar);
            }
            mt.core = get<std::string>(m, "core", std::string());
            if (!mt.id.empty()) p.materials.push_back(mt);
        }
    else p.materials = defaultMaterials();   // un plano escrito por otra herramienta sin paleta: la de partida
    p.roof = get<std::string>(j, "roof", std::string());
    if (p.roof != "flat" && p.roof != "gable") p.roof.clear();
    p.roofPitch = get<double>(j, "roofPitch", 30.0);
    p.roofMaterial = get<std::string>(j, "roofMaterial", std::string());
    uint32_t maxId = 0;
    if (auto it = j.find("levels"); it != j.end() && it->is_array())
        for (const json& lj : *it) {
            Level l;
            l.name = get<std::string>(lj, "name", l.name);
            l.elevation = get<double>(lj, "elevation", 0.0);
            l.height = get<double>(lj, "height", 3.0);
            l.visible = get<bool>(lj, "visible", true);
            l.locked = get<bool>(lj, "locked", false);
            l.view = get<std::string>(lj, "view", std::string("plan"));
            if (!l.isView()) l.view = "plan";
            if (auto et = lj.find("elements"); et != lj.end() && et->is_array())
                for (const json& o : *et) {
                    Element e;
                    if (!parseKind(get<std::string>(o, "kind", ""), e.kind)) continue;   // una clase que no se conoce: fuera
                    e.id = get<uint32_t>(o, "id", 0);
                    e.name = get<std::string>(o, "name", "");
                    e.data = get<std::map<std::string, std::string>>(o, "data", {});
                    e.pts = pts(o.value("points", json::array()));
                    e.closed = get<bool>(o, "closed", false);
                    e.thickness = get<double>(o, "thickness", 0.0);
                    e.height = get<double>(o, "height", 0.0);
                    e.base = get<double>(o, "base", 0.0);
                    e.material = get<std::string>(o, "material", "");
                    e.material2 = get<std::string>(o, "material2", "");
                    e.host = get<uint32_t>(o, "host", 0);
                    e.along = get<double>(o, "along", 0.0);
                    e.width = get<double>(o, "width", e.width);
                    e.style = get<std::string>(o, "style", e.style);
                    e.flip = get<bool>(o, "flip", false);
                    e.mirror = get<bool>(o, "mirror", false);
                    e.head = get<std::string>(o, "head", "flat");
                    if (e.head != "arch" && e.head != "pointed") e.head = "flat";
                    e.text = get<std::string>(o, "text", "");
                    e.textSize = get<double>(o, "textSize", e.textSize);
                    e.rotation = get<double>(o, "rotation", 0.0);
                    e.ref = get<std::string>(o, "ref", "");
                    e.offset = get<double>(o, "offset", e.offset);
                    e.refLevel = get<int>(o, "refLevel", 0);
                    e.scale = get<double>(o, "scale", 1.0);
                    if (!(e.scale > 0.0) || !std::isfinite(e.scale)) e.scale = 1.0;
                    e.opacity = std::clamp(get<double>(o, "opacity", 1.0), 0.0, 1.0);
                    if (auto ex = o.find("extent"); ex != o.end() && ex->is_array() && ex->size() == 4) {
                        e.extentLo = { (*ex)[0].get<double>(), (*ex)[1].get<double>() };
                        e.extentHi = { (*ex)[2].get<double>(), (*ex)[3].get<double>() };
                    }
                    maxId = std::max(maxId, e.id);
                    l.elements.push_back(std::move(e));
                }
            p.levels.push_back(std::move(l));
        }
    if (p.levels.empty()) p.levels.push_back(Level{});
    // Ids: los que falten o se repitan reciben uno nuevo (un fichero editado a mano no rompe las referencias de los demás).
    p.nextId = std::max<uint32_t>(get<uint32_t>(j, "nextId", 1), maxId + 1);
    std::map<uint32_t, int> seen;
    for (Level& l : p.levels)
        for (Element& e : l.elements)
            if (e.id == 0 || seen[e.id]++ > 0) e.id = p.nextId++;
    out = std::move(p);
    return true;
}

bool saveFile(const Plan& plan, const std::string& path, std::string* error) {
    // Primero a un temporal y luego se renombra: un fallo a medias no deja el plano bueno cortado.
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) { if (error) *error = "cannot write " + tmp; return false; }
        f << toJson(plan) << "\n";
        if (!f) { if (error) *error = "error writing " + tmp; return false; }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        if (error) *error = "cannot replace " + path;
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

bool loadFile(const std::string& path, Plan& out, std::string* error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (error) *error = "cannot open " + path; return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    return fromJson(ss.str(), out, error);
}

} // namespace plans
