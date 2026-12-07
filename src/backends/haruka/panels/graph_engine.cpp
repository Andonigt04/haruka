// The graph of a `.graph` file / the Node Graph Editor as an engine ProcGraph, and its bake. GL- and ImGui-free:
// the panel, the plans' texture bake and the tests use this one path. (Moved out of node_graph_editor.cpp.)
#include "graph_engine.h"

#include "Haruka/IO/ImageWriter.h"
#include "Haruka/Tools/ProcGraph/ProcMath.h"
#include "Haruka/Tools/ProcGraph/ProcNoise.h"
#include "Haruka/Tools/ProcGraph/ProcOrganic.h"
#include "Haruka/Tools/ProcGraph/ProcPattern.h"
#include "Haruka/Tools/ProcGraph/ProcTexture.h"

#include <algorithm>
#include <cctype>
#include <fstream>

using Haruka::Tools::ProcGraph::DataType;
using Haruka::Tools::ProcGraph::Graph;
using Haruka::Tools::ProcGraph::Node;
using Haruka::Tools::ProcGraph::SocketDesc;
using Haruka::Tools::ProcGraph::Value;

namespace graph_engine {

// ===========================================================================
// Lecturas JSON tolerantes: nlohmann lanza excepciones si se lee con un tipo
// distinto al almacenado (p.ej. `get<int>` sobre un float), así que leemos
// number/boolean y casteamos manualmente.
// ===========================================================================
int jint(const nlohmann::json& j, const std::string& k, int def) {
    if (!j.is_object() || !j.contains(k)) return def;
    const auto& v = j[k];
    if (v.is_boolean()) return v.get<bool>() ? 1 : 0;
    if (v.is_number()) return (int)v.get<double>();
    return def;
}
float jfloat(const nlohmann::json& j, const std::string& k, float def) {
    if (!j.is_object() || !j.contains(k)) return def;
    const auto& v = j[k];
    if (v.is_boolean()) return v.get<bool>() ? 1.0f : 0.0f;
    if (v.is_number()) return (float)v.get<double>();
    return def;
}
bool jbool(const nlohmann::json& j, const std::string& k, bool def) {
    if (!j.is_object() || !j.contains(k)) return def;
    const auto& v = j[k];
    if (v.is_boolean()) return v.get<bool>();
    if (v.is_number()) return v.get<double>() != 0.0;
    return def;
}

// ===========================================================================
// Catálogo de nodos del editor
// ===========================================================================



const std::vector<NodeInfo>& nodeCatalog() {
    static const std::vector<NodeInfo> cat = {
        // --- Noise ---
        { "perlin", "Perlin Noise", "Noise",
          { {"scale", "Scale", P_FLOAT, 2.0f, 0.01f, 20.0f},
            {"seed", "Seed", P_INT, 0, -1000, 1000},
            {"period", "Period (0 = off)", P_FLOAT, 0.0f, 0.0f, 4096.0f} },
          {}, {{"Value", 0}} },
        { "fbm", "FBM", "Noise",
          { {"mode", "Mode", P_COMBO, 0, 0, 0, {"Sum", "Max", "Min", "AbsSum"}},
            {"scale", "Scale", P_FLOAT, 1.0f, 0.01f, 20.0f},
            {"octaves", "Octaves", P_INT, 4, 1, 8},
            {"lacunarity", "Lacunarity", P_FLOAT, 2.0f, 0.1f, 4.0f},
            {"gain", "Gain", P_FLOAT, 0.5f, 0.0f, 1.0f},
            {"seed", "Seed", P_INT, 0, -1000, 1000},
            {"period", "Period (0 = off)", P_FLOAT, 0.0f, 0.0f, 4096.0f} },
          {}, {{"Value", 0}} },
        { "voronoi", "Voronoi", "Noise",
          { {"metric", "Metric", P_COMBO, 0, 0, 0, {"Euclidean", "Manhattan", "Chebyshev"}},
            {"output", "Output", P_COMBO, 0, 0, 0, {"F1", "F2", "F1-F2", "Cell", "Edge"}},
            {"scale", "Scale", P_FLOAT, 2.0f, 0.01f, 20.0f},
            {"seed", "Seed", P_INT, 0, -1000, 1000},
            {"period", "Period (0 = off)", P_FLOAT, 0.0f, 0.0f, 4096.0f} },
          {}, {{"Distance", 0}, {"Cell", 0}} },
        { "voronoi_edge", "Voronoi Edge", "Noise",
          { {"metric", "Metric", P_COMBO, 0, 0, 0, {"Euclidean", "Manhattan", "Chebyshev"}},
            {"scale", "Scale", P_FLOAT, 2.0f, 0.01f, 20.0f},
            {"seed", "Seed", P_INT, 0, -1000, 1000},
            {"period", "Period (0 = off)", P_FLOAT, 0.0f, 0.0f, 4096.0f} },
          {}, {{"Edge", 0}} },
        { "white", "White Noise", "Noise",
          { {"scale", "Scale", P_FLOAT, 2.0f, 0.01f, 20.0f},
            {"seed", "Seed", P_INT, 0, -1000, 1000} },
          {}, {{"Value", 0}} },
        // --- Pattern (laid pieces, marks cut in a surface) ---
        { "bricks", "Bricks", "Pattern",
          { {"width", "Width", P_FLOAT, 64.0f, 1.0f, 4096.0f},
            {"height", "Height", P_FLOAT, 32.0f, 1.0f, 4096.0f},
            {"offset", "Row offset", P_FLOAT, 0.5f, 0.0f, 1.0f},
            {"jitter", "Jitter", P_FLOAT, 0.0f, 0.0f, 1.0f},
            {"mortar", "Joint", P_FLOAT, 2.0f, 0.0f, 64.0f},
            {"bevel", "Bevel", P_FLOAT, 2.0f, 0.0f, 64.0f},
            {"seed", "Seed", P_INT, 0, -1000, 1000},
            {"period", "Period (0 = off)", P_FLOAT, 0.0f, 0.0f, 4096.0f} },
          {}, {{"Mask", 0}, {"Cell", 0}, {"U", 0}, {"V", 0}, {"Edge", 0}} },
        { "glyphs", "Glyphs", "Pattern",
          { {"cell", "Cell", P_FLOAT, 32.0f, 1.0f, 4096.0f},
            {"density", "Density", P_FLOAT, 0.5f, 0.0f, 1.0f},
            {"strokes", "Strokes", P_INT, 4, 1, 8},
            {"width", "Stroke width", P_FLOAT, 0.08f, 0.01f, 0.5f},
            {"seed", "Seed", P_INT, 0, -1000, 1000},
            {"period", "Period (0 = off)", P_FLOAT, 0.0f, 0.0f, 4096.0f} },
          {}, {{"Ink", 0}, {"Cell", 0}} },
        // --- Organic (árboles estilo anime) ---
        { "knot", "Knots", "Organic",
          { {"count", "Count", P_INT, 8, 1, 64},
            {"size", "Size", P_FLOAT, 1.0f, 0.2f, 3.0f},
            {"seed", "Seed", P_INT, 0, -1000, 1000} },
          {}, {{"Mask", 0}} },
        { "branch", "Branches", "Organic",
          { {"width", "Width", P_FLOAT, 0.02f, 0.002f, 0.2f},
            {"depth", "Depth", P_INT, 4, 2, 6},
            {"seed", "Seed", P_INT, 0, -1000, 1000} },
          {}, {{"Mask", 0}} },
        // --- Math ---
        { "math", "Math", "Math",
          { {"op", "Op", P_COMBO, 0, 0, 0,
             {"Add", "Subtract", "Multiply", "Divide", "Min", "Max", "Power", "ATan2", "Step", "SmoothStep"}} },
          {{"A", 0}, {"B", 0}}, {{"Result", 0}} },
        { "unary", "Unary", "Math",
          { {"op", "Op", P_COMBO, 0, 0, 0,
             {"Abs", "Negate", "Sin", "Cos", "Tan", "Sqrt", "Floor", "Ceil", "Round", "Fract", "Log", "Exp", "Normalize"}} },
          {{"Value", 0}}, {{"Result", 0}} },
        { "blend", "Blend", "Math",
          { {"mode", "Mode", P_COMBO, 0, 0, 0,
             {"Mix", "Add", "Subtract", "Multiply", "Screen", "Overlay", "SoftLight", "Burn", "Dodge"}} },
          {{"A", 0}, {"B", 0}, {"Factor", 0}}, {{"Result", 0}} },
        { "clamp", "Clamp", "Math",
          {},
          {{"Value", 0}, {"Min", 0}, {"Max", 0}}, {{"Result", 0}} },
        { "maprange", "Map Range", "Math",
          {},
          {{"Value", 0}, {"In Min", 0}, {"In Max", 0}, {"Out Min", 0}, {"Out Max", 0}}, {{"Result", 0}} },
        { "ramp", "Color Ramp", "Math",
          { {"stops", "Stops", P_RAMP, 0, 0, 0} },
          {{"Factor", 0}}, {{"Result", 0}} },
        // --- Input ---
        { "const", "Constant", "Input",
          { {"value", "Value", P_FLOAT, 0.0f, -10.0f, 10.0f} },
          {}, {{"Value", 0}} },
        // --- Color ---
        { "gradient", "Gradient", "Color",
          { {"type", "Type", P_COMBO, 0, 0, 0, {"Linear X", "Linear Y", "Linear Z", "Radial"}},
            {"scale", "Scale", P_FLOAT, 1.0f, 0.01f, 20.0f},
            {"offset", "Offset", P_FLOAT, 0.0f, -10.0f, 10.0f} },
          {}, {{"Value", 0}} },
        { "checker", "Checker", "Color",
          { {"size", "Size", P_FLOAT, 1.0f, 0.01f, 20.0f} },
          {}, {{"Value", 0}} },
        { "ramp_rgb", "Color Ramp RGB", "Color",
          { {"stops", "Stops", P_RAMP_RGB, 0, 0, 0} },
          {{"Factor", 0}}, {{"Color", 1}} },
        { "combine", "Combine RGB", "Color",
          {},
          {{"R", 0}, {"G", 0}, {"B", 0}}, {{"Color", 1}} },
        { "domain", "Domain", "Color",
          { {"op", "Op", P_COMBO, 0, 0, 0, {"Scale", "Offset", "Tile", "Mirror", "Warp"}},
            {"amount", "Amount", P_FLOAT, 1.0f, 0.0f, 20.0f} },
          {{"Source", 0}}, {{"Result", 0}} },
        // --- Output ---
        { "output", "Material Output", "Output",
          { {"normalFromHeight", "Normal from height", P_BOOL, 1, 0, 1} },
          {{"Albedo", 2}, {"Normal", 2}, {"Metallic", 2}, {"Roughness", 2}, {"AO", 2}},
          {} },
    };
    return cat;
}

const NodeInfo* nodeInfo(const std::string& type) {
    for (const auto& d : nodeCatalog()) {
        if (d.type == type) return &d;
    }
    return nullptr;
}

// Sockets efectivos de un nodo (los de `domain` dependen de su op).
std::pair<std::vector<std::pair<std::string, int>>, std::vector<std::pair<std::string, int>>>
socketsFor(const std::string& type, const nlohmann::json& params) {
    const NodeInfo* info = nodeInfo(type);
    if (!info) return {};
    if (type == "domain") {
        std::vector<std::pair<std::string, int>> ins = {{"Source", 0}};
        int op = jint(params, "op", 0);
        switch (op) {
            case 0: ins.push_back({"Scale", 0}); break;
            case 1: ins.push_back({"Offset", 0}); break;
            case 2: ins.push_back({"Size", 0}); break;
            case 3: ins.push_back({"Size", 0}); break;
            default: ins.push_back({"Amount", 0}); ins.push_back({"Noise", 0}); break;
        }
        return {ins, info->outputs};
    }
    return {info->inputs, info->outputs};
}

int outputKind(const std::string& type, int idx) {
    auto sock = socketsFor(type, {});
    if (idx >= 0 && idx < (int)sock.second.size()) return sock.second[idx].second;
    return 0;
}

nlohmann::json defaultParams(const std::string& type) {
    nlohmann::json j = nlohmann::json::object();
    const NodeInfo* info = nodeInfo(type);
    if (!info) return j;
    for (const auto& p : info->params) {
        if (p.kind == P_RAMP) {
            j[p.key] = nlohmann::json::array({nlohmann::json::array({0.0, 0.0}),
                                              nlohmann::json::array({1.0, 1.0})});
        } else if (p.kind == P_RAMP_RGB) {
            j[p.key] = nlohmann::json::array({nlohmann::json::array({0.0, 0.0, 0.0, 0.0}),
                                              nlohmann::json::array({1.0, 1.0, 1.0, 1.0})});
        } else if (p.kind == P_INT || p.kind == P_COMBO) {
            j[p.key] = (int)p.def;
        } else if (p.kind == P_BOOL) {
            j[p.key] = (bool)(p.def != 0.0f);
        } else {
            j[p.key] = p.def;
        }
    }
    return j;
}

// ===========================================================================
// Nodo del EDITOR que combina 3 floats en un Vec3 (el motor no lo trae).
// ===========================================================================
class CombineRGBNode : public Node {
public:
    std::string name() const override { return "Combine RGB"; }
    std::vector<SocketDesc> inputs() const override {
        return {{"R", DataType::Float}, {"G", DataType::Float}, {"B", DataType::Float}};
    }
    std::vector<SocketDesc> outputs() const override {
        return {{"Color", DataType::Vec3}};
    }
    void evaluate(const Value* inputs, int, Value* outputs, int,
                  float, float, float) override {
        outputs[0] = Value::Vec3(inputs[0].asFloat(), inputs[1].asFloat(), inputs[2].asFloat());
    }
};

// Construye el nodo del motor correspondiente a un tipo del editor.
std::unique_ptr<Node> engineNode(const std::string& type, const nlohmann::json& p) {
    using namespace Haruka::Tools::ProcGraph;
    if (type == "const")         return std::make_unique<Haruka::Tools::ProcGraph::ConstNode>(jfloat(p, "value", 0.0f));
    if (type == "perlin")        return std::make_unique<Haruka::Tools::ProcGraph::PerlinNode>(jint(p, "seed", 0), jfloat(p, "scale", 2.0f), jfloat(p, "period", 0.0f));
    if (type == "white")         return std::make_unique<Haruka::Tools::ProcGraph::WhiteNode>(jint(p, "seed", 0), jfloat(p, "scale", 2.0f));
    if (type == "voronoi")       return std::make_unique<Haruka::Tools::ProcGraph::VoronoiNode>(jint(p, "seed", 0), jfloat(p, "scale", 2.0f),
                                                                      (Haruka::Tools::ProcGraph::VoronoiNode::Metric)jint(p, "metric", 0),
                                                                      (Haruka::Tools::ProcGraph::VoronoiNode::Output)jint(p, "output", 0),
                                                                      jfloat(p, "period", 0.0f));
    if (type == "voronoi_edge")  return std::make_unique<Haruka::Tools::ProcGraph::VoronoiEdgeNode>(jint(p, "seed", 0), jfloat(p, "scale", 2.0f),
                                                                          (Haruka::Tools::ProcGraph::VoronoiNode::Metric)jint(p, "metric", 0),
                                                                          jfloat(p, "period", 0.0f));
    if (type == "fbm") {
        auto n = std::make_unique<Haruka::Tools::ProcGraph::FBMNode>(jint(p, "octaves", 4), jfloat(p, "lacunarity", 2.0f),
                                           jfloat(p, "gain", 0.5f), (Haruka::Tools::ProcGraph::FBMNode::Mode)jint(p, "mode", 0),
                                           jint(p, "seed", 0));
        n->setNoiseFn(Haruka::Tools::ProcGraph::PerlinNode::perlin);
        n->setScale(jfloat(p, "scale", 1.0f));   // its Scale input's value (it was not passed before: always 1)
        if (jfloat(p, "period", 0.0f) > 0.0f) n->setPeriodic(jfloat(p, "period", 0.0f), Haruka::Tools::ProcGraph::PerlinNode::perlinPeriodic);
        return n;
    }
    if (type == "gradient")      return std::make_unique<Haruka::Tools::ProcGraph::GradientNode>((Haruka::Tools::ProcGraph::GradientNode::Type)jint(p, "type", 0),
                                                                       jfloat(p, "scale", 1.0f), jfloat(p, "offset", 0.0f));   // were not passed: always 1, 0
    if (type == "checker")       return std::make_unique<Haruka::Tools::ProcGraph::CheckerNode>(jfloat(p, "size", 1.0f));
    if (type == "math")          return std::make_unique<Haruka::Tools::ProcGraph::MathNode>((Haruka::Tools::ProcGraph::MathOp)jint(p, "op", 0));
    if (type == "unary")         return std::make_unique<Haruka::Tools::ProcGraph::UnaryNode>((Haruka::Tools::ProcGraph::UnaryOp)jint(p, "op", 0));
    if (type == "blend")         return std::make_unique<Haruka::Tools::ProcGraph::BlendNode>((Haruka::Tools::ProcGraph::BlendMode)jint(p, "mode", 0));
    if (type == "ramp") {
        auto n = std::make_unique<Haruka::Tools::ProcGraph::ColorRampNode>();
        if (p.contains("stops") && p["stops"].is_array()) {
            std::vector<Haruka::Tools::ProcGraph::ColorStop> stops;
            for (const auto& s : p["stops"]) {
                if (s.is_array() && s.size() >= 2) stops.push_back({(float)s[0], (float)s[1]});
            }
            if (!stops.empty()) n->setStops(stops);
        }
        return n;
    }
    if (type == "clamp")         return std::make_unique<Haruka::Tools::ProcGraph::ClampNode>(jfloat(p, "min", 0.0f), jfloat(p, "max", 1.0f));
    if (type == "maprange")      return std::make_unique<Haruka::Tools::ProcGraph::MapRangeNode>(jfloat(p, "inMin", 0.0f), jfloat(p, "inMax", 1.0f),
                                                                       jfloat(p, "outMin", 0.0f), jfloat(p, "outMax", 1.0f));
    if (type == "domain")        return std::make_unique<Haruka::Tools::ProcGraph::DomainNode>((Haruka::Tools::ProcGraph::DomainNode::Op)jint(p, "op", 0), jfloat(p, "amount", 1.0f));
    if (type == "combine")       return std::make_unique<CombineRGBNode>();
    if (type == "bricks")        return std::make_unique<Haruka::Tools::ProcGraph::BricksNode>(jfloat(p, "width", 64.0f), jfloat(p, "height", 32.0f),
                                                                     jfloat(p, "offset", 0.5f), jfloat(p, "jitter", 0.0f), jfloat(p, "mortar", 2.0f),
                                                                     jfloat(p, "bevel", 2.0f), jint(p, "seed", 0), jfloat(p, "period", 0.0f));
    if (type == "glyphs")        return std::make_unique<Haruka::Tools::ProcGraph::GlyphsNode>(jfloat(p, "cell", 32.0f), jfloat(p, "density", 0.5f),
                                                                     jint(p, "strokes", 4), jfloat(p, "width", 0.08f), jint(p, "seed", 0), jfloat(p, "period", 0.0f));
    if (type == "ramp_rgb") {
        std::vector<Haruka::Tools::ProcGraph::ColorStopRGB> stops;
        if (p.contains("stops") && p["stops"].is_array())
            for (const auto& s : p["stops"])
                if (s.is_array() && s.size() >= 4 && s[0].is_number() && s[1].is_number() && s[2].is_number() && s[3].is_number())
                    stops.push_back({ s[0].get<float>(), s[1].get<float>(), s[2].get<float>(), s[3].get<float>() });
        return stops.empty() ? std::make_unique<Haruka::Tools::ProcGraph::ColorRampRGBNode>()
                             : std::make_unique<Haruka::Tools::ProcGraph::ColorRampRGBNode>(std::move(stops));
    }
    if (type == "knot")          return std::make_unique<Haruka::Tools::ProcGraph::KnotNode>(jint(p, "seed", 0), jint(p, "count", 8), jfloat(p, "size", 1.0f));
    if (type == "branch")        return std::make_unique<Haruka::Tools::ProcGraph::BranchNode>(jint(p, "seed", 0), jfloat(p, "width", 0.02f), jint(p, "depth", 4));
    return nullptr;
}

// Slots del Material Output
const char* slotByIndex(int i) {
    static const char* s[5] = {"albedo", "normal", "metallic", "roughness", "ao"};
    return (i >= 0 && i < 5) ? s[i] : "albedo";
}
int slotIndex(const std::string& slot) {
    if (slot == "normal") return 1;
    if (slot == "metallic") return 2;
    if (slot == "roughness") return 3;
    if (slot == "ao") return 4;
    return 0;
}

std::string sanitizeName(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (char c : in) {
        if (std::isalnum((unsigned char)c) || c == '_' || c == '-') out += c;
        else out += '_';
    }
    if (out.empty()) out = "obj";
    return out;
}


// The engine graph of a serialized graph (the panel's and a .graph file's: one path for both). The links into the
// Material Output are returned apart: they are what gets previewed or baked, per slot.
bool buildEngineGraphFromJson(const nlohmann::json& j, Graph& g, std::map<int, int>& nodeToEngine, std::vector<EngineLink>& links) {
    nodeToEngine.clear();
    links.clear();
    std::map<int, std::string> typeOf;
    if (j.contains("nodes") && j["nodes"].is_array())
        for (const auto& nj : j["nodes"]) {
            if (!nj.is_object()) continue;
            const int id = jint(nj, "id", -1);
            const std::string type = nj.value("type", std::string());
            typeOf[id] = type;
            if (type == "output") continue;
            const nlohmann::json params = (nj.contains("params") && nj["params"].is_object()) ? nj["params"] : defaultParams(type);
            std::unique_ptr<Node> en = engineNode(type, params);
            if (!en) continue;
            nodeToEngine[id] = g.addNode(std::move(en));
        }
    if (j.contains("connections") && j["connections"].is_array())
        for (const auto& cj : j["connections"]) {
            if (!cj.is_object()) continue;
            const int from = jint(cj, "from", -1), fromOut = jint(cj, "fromOut", 0), to = jint(cj, "to", -1), toIn = jint(cj, "toIn", 0);
            auto itFrom = nodeToEngine.find(from);
            if (itFrom == nodeToEngine.end()) continue;
            if (auto itTo = nodeToEngine.find(to); itTo != nodeToEngine.end()) { g.connect(itFrom->second, fromOut, itTo->second, toIn); continue; }
            if (typeOf.count(to) && typeOf[to] == "output" && toIn >= 0 && toIn < 5)
                links.push_back({ itFrom->second, fromOut, toIn, outputKind(typeOf[from], fromOut) });
        }
    return g.compile();
}

} // namespace graph_engine

using namespace graph_engine;

bool bakeTextureGraphFile(const std::string& graphPath, const std::string& outPng, std::string* error) {
    auto fail = [&](const std::string& why) { if (error) *error = why; return false; };
    std::ifstream f(graphPath);
    if (!f) return fail("cannot open " + graphPath);
    nlohmann::json j = nlohmann::json::parse(f, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return fail("not a graph (bad JSON)");
    Graph g;
    std::map<int, int> nodeToEngine;
    std::vector<EngineLink> links;
    if (!buildEngineGraphFromJson(j, g, nodeToEngine, links)) return fail("the graph has cycles or no nodes");
    const EngineLink* albedo = nullptr;
    for (const auto& l : links) if (l.toIn == 0) albedo = &l;
    if (!albedo) return fail("nothing is connected to the albedo of its Material Output");
    const int size = std::clamp(jint(j, "bakeSize", 512), 16, 4096);
    int cmap[4] = { 0, 0, 0, 0 };
    if (albedo->kind == 1) { cmap[1] = 1; cmap[2] = 2; }
    cmap[3] = -1;   // opaque: a colour has no alpha (reading data[3] of a Vec3 gave 0 = transparent), a grey neither
    const auto img = Haruka::Tools::ProcGraph::evaluateToRGBA(g, albedo->fromEngine, albedo->fromOut, size, size, 0, 0, 1, cmap);
    if (!Haruka::IO::writePNG(outPng, size, size, 4, img.data())) return fail("cannot write " + outPng);
    return true;
}
