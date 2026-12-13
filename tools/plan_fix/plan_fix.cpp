// haruka_plan_fix: puts the plans' WALLS right where they meet (plan_geometry.h):
//   · clipStackedWalls  — a wall that runs up through a floor that has its own wall in the same place stops there;
//   · removeBuriedWalls  — a wall wholly inside another (a partition drawn along an outer wall) goes;
//   · trimWallJunctions — a wall that ends inside another stops at its face (T), two walls meeting at a corner fill it once (L);
//   · splitWallCrossings — of two walls crossing (X) the thinner is split at the other's faces.
// `haruka_plan_fix [--dry] file.plan...`: rewrites each file (with --dry it only says what it would do).
// `haruka_plan_fix --export-game plan.plan outDir [geoRoot.plan]`: the editor's game export (PlanPanel::exportGameDialog,
// `exportForGame`: objects.json, ordinary world objects on the planet of the game project holding outDir) without the
// window, so a plan fixed here reaches the game.
// The same functions the editor runs when a wall is laid; this applies them to plans drawn before.
#include "plans/plan_game.h"
#include "plans/plan_geometry.h"
#include "plans/plan_model.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <iterator>
#include <string>
#include <vector>

using namespace plans;

static bool readPlan(const std::string& path, Plan& p, std::string* err = nullptr) {
    std::ifstream f(path);
    if (!f) return false;
    const std::string txt((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return fromJson(txt, p, err);
}

static int exportGame(const std::string& planPath, const std::string& outDir, const std::string& geoRoot) {
    namespace fs = std::filesystem;
    const std::string abs = fs::absolute(planPath).lexically_normal().string();
    Plan plan; std::string err;
    if (!readPlan(abs, plan, &err)) { std::printf("%s: does not read (%s)\n", abs.c_str(), err.c_str()); return 1; }
    std::map<std::string, std::unique_ptr<Plan>> cache;
    GameExportOptions o;
    o.resolver = [&](const std::string& a) -> const Plan* {
        const std::string k = fs::absolute(a).lexically_normal().string();
        auto it = cache.find(k);
        if (it != cache.end()) return it->second.get();
        auto p = std::make_unique<Plan>();
        if (!readPlan(k, *p)) p.reset();
        return (cache[k] = std::move(p)).get();
    };
    if (!geoRoot.empty()) o.geoRoot = fs::absolute(geoRoot).lexically_normal().string();
    fs::create_directories(outDir);
    if (!setScenePlanet(o, outDir, &err)) { std::printf("game export failed: %s\n", err.c_str()); return 1; }
    const GameExportResult r = exportForGame(plan, abs, outDir, o);
    if (!r.ok) { std::printf("game export failed: %s\n", r.error.c_str()); return 1; }
    std::printf("game: %d models, %d placements -> %d objects (%d doors), %d terrain zones -> %d terrain shapes, %d roads, %d files -> %s/%s\n",
                r.models, r.placements, r.objects, r.hinges, r.terrainZones, r.terrainShapes, r.roads, r.files, outDir.c_str(), kObjectsFile);
    std::printf("plan origin in the world: [%.6f, %.6f, %.6f] (lat %.5f, lon %.5f E as seen)\n", r.originWorld[0], r.originWorld[1], r.originWorld[2],
                r.geo.latDeg, r.geo.lonDeg);
    return 0;
}

int main(int argc, char** argv) {
    if (argc >= 4 && std::strcmp(argv[1], "--export-game") == 0) return exportGame(argv[2], argv[3], argc >= 5 ? argv[4] : "");
    bool dry = false;
    int bad = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--dry") == 0) { dry = true; continue; }
        const std::string path = argv[i];
        std::ifstream f(path);
        const std::string txt((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        Plan p; std::string err;
        if (!fromJson(txt, p, &err)) { std::printf("%s: does not read (%s)\n", path.c_str(), err.c_str()); ++bad; continue; }
        const bool roundTrip = (toJson(p) == txt);
        std::vector<std::string> notes;
        const int cut = clipStackedWalls(p, &notes);
        const int buried = removeBuriedWalls(p, &notes);
        int ends = 0, split = 0;
        // Junctions, crossings, and junctions again: a split part of a CURVED wall ends by its segment's direction,
        // a little inside the other wall; the second pass sets it on the face.
        for (Level& L : p.levels)
            if (!L.isView()) { ends += trimWallJunctions(L); split += splitWallCrossings(p, L, &notes); ends += trimWallJunctions(L); }
        std::sort(notes.begin(), notes.end());
        notes.erase(std::unique(notes.begin(), notes.end()), notes.end());
        std::printf("%s: %d stacked walls cut · %d buried removed · %d wall ends moved · %d crossings split%s\n", path.c_str(), cut, buried, ends, split,
                    roundTrip ? "" : "  (note: the file was not in the writer's exact form; it is rewritten whole)");
        for (const std::string& n : notes) std::printf("    %s\n", n.c_str());
        if (!dry && (cut || buried || ends || split)) {
            std::ofstream o(path, std::ios::binary);
            o << toJson(p);
            if (!o) { std::printf("%s: could not write\n", path.c_str()); ++bad; }
        }
    }
    return bad ? 1 : 0;
}
