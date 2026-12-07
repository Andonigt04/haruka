#pragma once
/**
 * @file graph_engine.h
 * @brief A material graph as the Node Graph Editor saves it (JSON: nodes with type + params, connections into a
 * Material Output) turned into an engine ProcGraph, and baked. GL- and ImGui-free: the editor panel, the plans'
 * texture bake (`bakeTextureGraphFile`) and the tests share it.
 */
#include "Haruka/Tools/ProcGraph/ProcGraph.h"

#include <nlohmann/json.hpp>

#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace graph_engine {

// Tolerant JSON reads (a number or a bool, cast by hand: nlohmann throws on a type mismatch).
int   jint(const nlohmann::json& j, const std::string& k, int def);
float jfloat(const nlohmann::json& j, const std::string& k, float def);
bool  jbool(const nlohmann::json& j, const std::string& k, bool def);

// The editor's node catalogue.
enum ParamKind { P_FLOAT, P_INT, P_COMBO, P_RAMP, P_BOOL, P_RAMP_RGB };

struct ParamInfo {
    std::string key, label;
    int kind = P_FLOAT;
    float def = 0, min = 0, max = 1;
    std::vector<std::string> options;
};

struct NodeInfo {
    std::string type, label, category;
    std::vector<ParamInfo> params;
    std::vector<std::pair<std::string, int>> inputs;   // (name, kind)
    std::vector<std::pair<std::string, int>> outputs;  // (name, kind: 0 float, 1 colour, 2 any)
};

const std::vector<NodeInfo>& nodeCatalog();
const NodeInfo* nodeInfo(const std::string& type);
/// A node's sockets (a `domain` node's depend on its op).
std::pair<std::vector<std::pair<std::string, int>>, std::vector<std::pair<std::string, int>>>
socketsFor(const std::string& type, const nlohmann::json& params);
int outputKind(const std::string& type, int idx);
nlohmann::json defaultParams(const std::string& type);
/// The engine node for an editor node type and its params (nullptr for an unknown type or the output).
std::unique_ptr<Haruka::Tools::ProcGraph::Node> engineNode(const std::string& type, const nlohmann::json& params);

// Material Output slots.
const char* slotByIndex(int i);
int slotIndex(const std::string& slot);
std::string sanitizeName(const std::string& in);

/// A link into the Material Output: from which engine node/output, into which slot, of which kind.
struct EngineLink { int fromEngine = -1, fromOut = 0, toIn = 0, kind = 0; };
/// The engine graph of a serialized graph; the links into the Material Output come apart. False: cycles or no nodes.
bool buildEngineGraphFromJson(const nlohmann::json& j, Haruka::Tools::ProcGraph::Graph& g, std::map<int, int>& nodeToEngine,
                              std::vector<EngineLink>& links);

} // namespace graph_engine

/// Bakes the albedo of a graph file (`.graph`, as "Save graph…" writes it) into a PNG of its bake size (opaque).
bool bakeTextureGraphFile(const std::string& graphPath, const std::string& outPng, std::string* error);
