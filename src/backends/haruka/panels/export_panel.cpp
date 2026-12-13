#include "export_panel.h"
#include "Haruka/Core/Project.h"
#include "Haruka/Core/Jobs/JobSystem.h"
#include "engine_sdk.h"   // runtime del motor activo, para copiarlo al export

#include <imgui.h>
#include "os/file_dialog.h"
#include <filesystem>
#include <iostream>
#include <cstring>
#include <system_error>
#include <fstream>
#include <algorithm>
#include <atomic>
#include <thread>
#include "os/os.h"                   // RAM / cores for the build parallelism
#include "Haruka/Core/Platform.h"   // last: <windows.h> on Windows

namespace fs = std::filesystem;

namespace {
// One step of the export: a shell command and where it leaves the progress bar.
struct ExportStep {
    std::string label;
    std::string command;
    float progressAfter = 0.0f;
};

std::string quoted(const fs::path& p) { return "\"" + p.string() + "\""; }

// Build parallelism bounded by RAM, as the editor's Compile and build.sh: ~0.6 GB per compiler job.
int ramBoundedJobs() {
    const long availMb = editor_os::availableMemoryMb();
    const long cores = std::max(1L, editor_os::cpuCount());
    if (availMb <= 0) return (int)cores;
    const long jobs = std::max(1L, (std::max(availMb - 1536, 600L)) / 600);
    return (int)std::min(jobs, cores);
}
}

struct ExportPanel::ExportBatchState {
    fs::path projectPath;
    fs::path exportFolder;
    fs::path installerFolder;
    fs::path logPath;
    std::vector<ExportStep> steps;
    std::atomic<int> stepIndex{ 0 };       // the step running (== steps.size() when all passed)
    std::atomic<int> failedStep{ -1 };
    std::atomic<int> exitCode{ 0 };
    std::atomic<bool> done{ false };
    std::atomic<bool> cancelled{ false };  // the running command cannot be killed: the rest is skipped
};

ExportPanel::ExportTask::ExportTask(ExportPanel* panel)
    : EditorTaskBase("Export Game"), owner(panel) {}

bool ExportPanel::ExportTask::onStart(std::string& error) {
    if (!owner) {
        error = "Export panel unavailable.";
        return false;
    }
    if (!owner->prepareExport(owner->pendingProject, error)) {
        return false;
    }
    return true;
}

void ExportPanel::ExportTask::onUpdate() {
    if (!owner) {
        fail("Export panel unavailable.");
        return;
    }
    owner->updateExportTask();
}

void ExportPanel::ExportTask::onCancel() {
    if (owner) {
        if (owner->batchState) owner->batchState->cancelled = true;   // the running command finishes, nothing after it
        owner->setExportError("Export cancelled (the command already running finishes in the background).");
        owner->finishExportTask();
    }
}

ExportPanel::ExportPanel() {
    strcpy(version, "1.0.0");
}

ExportPanel::~ExportPanel() = default;

void ExportPanel::update() {
    if (activeTask && activeTask->isRunning()) {
        activeTask->update();
    }
    if (activeTask && activeTask->isDone()) {
        activeTask.reset();
    }
}

void ExportPanel::render(Haruka::Core::Project* proj) {
    if (!visible) return;
    if (!proj) return;

    static std::string lastProjectPath;
    std::string currentProjectPath;
    if (proj) {
        currentProjectPath = proj->getPath();
    }
    // Si el proyecto cambió, recarga los datos
    if (currentProjectPath != lastProjectPath) {
        loadProjectSettings(proj);
        lastProjectPath = currentProjectPath;
    }

    ImGui::SetNextWindowSize(ImVec2(700, 800), ImGuiCond_FirstUseEver);
    
    if (ImGui::Begin("Game Export", &visible, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Export Configuration");
        ImGui::Separator();
        
        // ===== METADATOS =====
        if (ImGui::CollapsingHeader("Game Information", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::InputText("Game Name##export", gameName, sizeof(gameName));
            ImGui::InputText("Version##export", version, sizeof(version));
            ImGui::InputText("Author##export", author, sizeof(author));
            ImGui::InputTextMultiline("Description##export", description, sizeof(description),
                                     ImVec2(-1, 80));
        }
        
        // ===== BUILD =====
        if (ImGui::CollapsingHeader("Build Settings", ImGuiTreeNodeFlags_DefaultOpen)) {
            const char* buildTypes[] = { "Release", "RelWithDebInfo" };
            ImGui::Combo("Build Type##export", &buildTypeSelected, buildTypes, IM_ARRAYSIZE(buildTypes));
            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Release: optimized\nRelWithDebInfo: optimized, with debug symbols (.pdb)");
#if defined(_WIN32)
            ImGui::Text("Platform: Windows 64-bit (this machine; no cross-compiling)");
            ImGui::Checkbox("Also make the installer (NSIS setup .exe, needs NSIS)##export", &makeInstaller);
#else
            ImGui::Text("Platform: Linux 64-bit (this machine; no cross-compiling)");
            ImGui::Checkbox("Also make the package (.tar.gz)##export", &makeInstaller);
#endif
            ImGui::TextDisabled("Builds in <project>/build-export (RELEASE=ON), then installs with the game's own rules.");
        }
        
        ImGui::Separator();
        
        // Sincronizar exportPath con config.outputPath antes de mostrar
        if (proj) {
            auto& config = proj->getConfig();
            if (strcmp(exportPath, config.outputPath.c_str()) != 0) {
                strncpy(exportPath, config.outputPath.c_str(), sizeof(exportPath));
                exportPath[sizeof(exportPath)-1] = '\0';
            }
        }
        if (ImGui::InputText("Export Folder##export", exportPath, sizeof(exportPath))) {
            // Al editar, guardar en config.outputPath
            if (proj) {
                auto& config = proj->getConfig();
                config.outputPath = exportPath;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("...")) {
            std::string outPath;
            const bool picked = editor_os::pickFolderDialog(nullptr, outPath);
            if (picked) {
                strncpy(exportPath, outPath.c_str(), sizeof(exportPath));
                exportPath[sizeof(exportPath)-1] = '\0';
                if (proj) {
                    auto& config = proj->getConfig();
                    config.outputPath = exportPath;
                }
            }
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(Export destination folder)");
        
        ImGui::Separator();
        
        // ===== VALIDACIÓN =====
        bool isValid = validateSettings();
        if (!isValid) {
            ImGui::TextColored(ImVec4(1, 1, 0, 1), "(!) Game Name, Version, and Author are required");
        }
        
        ImGui::Separator();
        
        // ===== BOTONES =====
        if (ImGui::Button("Export Game", ImVec2(150, 0))) {
            if (isValid) {
                saveProjectSettings(proj);
                startExportTask(proj);
            } else {
                exportStatus = "Fill all required fields";
                exportStatusError = true;
            }
        }
        
        ImGui::SameLine();
        if (ImGui::Button("Load Project Settings", ImVec2(180, 0))) {
            loadProjectSettings(proj);
            exportStatus = "Settings loaded from project";
            exportStatusError = false;
        }
        
        ImGui::SameLine();
        if (ImGui::Button("Close", ImVec2(100, 0))) {
            visible = false;
        }
        
        // ===== STATUS =====
        ImGui::Separator();
        if (activeTask && activeTask->isRunning()) {
            ImGui::Text("Export running...");
            ImGui::ProgressBar(activeTask->getProgress(), ImVec2(-1.0f, 0.0f));
            ImGui::TextWrapped("%s", activeTask->getStatus().c_str());
            if (ImGui::Button("Cancel Export")) {
                activeTask->requestCancel();
            }
            ImGui::Separator();
        }
        if (!exportStatus.empty()) {
            if (exportStatusError) {
                ImGui::TextColored(ImVec4(1, 0, 0, 1), "%s", exportStatus.c_str());
            } else {
                ImGui::TextColored(ImVec4(0, 1, 0, 1), "%s", exportStatus.c_str());
            }
        }
        
        ImGui::End();
    }
}

void ExportPanel::loadProjectSettings(Haruka::Core::Project* proj) {
    if (!proj) return;
    Haruka::Core::Project* project = proj;
    if (!project) return;
    const auto& config = project->getConfig();
    // Copiar los datos del proyecto a los buffers del panel
    strncpy(gameName, config.name.c_str(), sizeof(gameName));
    gameName[sizeof(gameName)-1] = '\0';
    strncpy(version, config.version.c_str(), sizeof(version));
    version[sizeof(version)-1] = '\0';
    strncpy(author, config.exportSettings.author.c_str(), sizeof(author));
    author[sizeof(author)-1] = '\0';
    strncpy(description, config.exportSettings.description.c_str(), sizeof(description));
    description[sizeof(description)-1] = '\0';
    // Sincronizar exportPath con config.outputPath
    if (!config.outputPath.empty()) {
        strncpy(exportPath, config.outputPath.c_str(), sizeof(exportPath));
        exportPath[sizeof(exportPath)-1] = '\0';
    }
    exportStatus = "Settings loaded successfully";
    exportStatusError = false;
}

bool ExportPanel::prepareExport(Haruka::Core::Project* proj, std::string& error) {
    if (!proj) {
        error = "Editor application unavailable.";
        return false;
    }
    Haruka::Core::Project* project = proj;
    if (!project) {
        error = "No project loaded.";
        return false;
    }

    auto& config = project->getConfig();
    config.name = std::string(gameName);
    config.version = std::string(version);
    config.exportSettings.author = std::string(author);
    config.exportSettings.description = std::string(description);

    project->save();

    const EngineSdk& engine = EngineSdk::current();
    const char* cfg = buildTypeSelected == 1 ? "RelWithDebInfo" : "Release";
    auto st = std::make_shared<ExportBatchState>();
    st->projectPath = fs::absolute(project->getPath());
    st->exportFolder = fs::absolute(config.outputPath.empty() ? st->projectPath / "export" : fs::path(config.outputPath));
    st->installerFolder = st->exportFolder.parent_path() / (st->exportFolder.filename().string() + "-installer");
    st->logPath = st->exportFolder / "export.log";
    if (!fs::exists(st->projectPath / "CMakeLists.txt")) {
        error = "The project has no CMakeLists.txt: nothing to build.";
        return false;
    }
    const fs::path buildDir = st->projectPath / "build-export";

    // Configure: a tree of its own with the install rules on (RELEASE=ON; a template project installs
    // always). Same arguments as the editor's Compile: the project's name and the ACTIVE engine.
    std::string configure = "cmake -S " + quoted(st->projectPath) + " -B " + quoted(buildDir) +
                            " -DRELEASE=ON -DCMAKE_BUILD_TYPE=" + cfg;
    if (!config.name.empty()) configure += " -DPROJECT_NAME=\"" + config.name + "\"";
    if (engine.valid()) configure += " -D" + engine.cmakeEngineVar + "=\"" + engine.root + "\"";
    // The packages (SDL3, assimp...) are downloaded and built by the engine's CMake, the same on every OS.
    st->steps.push_back({ "Configuring (cmake)...", configure, 0.10f });
    st->steps.push_back({ "Building (first time: the engine too, this takes a while)...",
                          "cmake --build " + quoted(buildDir) + " --config " + cfg + " --parallel " + std::to_string(ramBoundedJobs()), 0.80f });
    st->steps.push_back({ "Installing into the export folder...",
                          "cmake --install " + quoted(buildDir) + " --config " + cfg + " --prefix " + quoted(st->exportFolder), makeInstaller ? 0.88f : 1.0f });
    if (makeInstaller)
        st->steps.push_back({ "Packing the installer (cpack)...",
                              "cpack --config " + quoted(buildDir / "CPackConfig.cmake") + " -C " + cfg + " -B " + quoted(st->installerFolder), 1.0f });

    try {
        fs::create_directories(st->exportFolder);
        std::ofstream(st->logPath, std::ios::trunc) << "Export of " << config.name << " (" << cfg << ")\n";
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }

    // The worker: one command after the other, the output appended to the log. It owns only `st`. A long-lived
    // loop (minutes of build), not a job: registered with the engine's pool (`spawnDedicated`) so it counts.
    Haruka::Core::Jobs::jobs().spawnDedicated("export", [st](std::stop_token) {
        for (size_t i = 0; i < st->steps.size(); ++i) {
            if (st->cancelled) break;
            st->stepIndex = (int)i;
            { std::ofstream log(st->logPath, std::ios::app); log << "\n> " << st->steps[i].command << "\n"; }
#if defined(_WIN32)
            // cmd strips the outer quotes of a line that starts with one: wrap the whole line once more.
            const std::string line = "\"" + st->steps[i].command + " >> " + quoted(st->logPath) + " 2>&1\"";
#else
            const std::string line = st->steps[i].command + " >> " + quoted(st->logPath) + " 2>&1";
#endif
            const int rc = std::system(line.c_str());
            if (rc != 0) { st->exitCode = rc; st->failedStep = (int)i; break; }
        }
        if (st->failedStep < 0 && !st->cancelled) st->stepIndex = (int)st->steps.size();
        st->done = true;
    }).detach();

    batchState = st;
    exportStatus = "Export started.";
    exportStatusError = false;
    error.clear();
    return true;
}

void ExportPanel::setExportError(const std::string& message) {
    exportStatus = message;
    exportStatusError = true;
}

void ExportPanel::startExportTask(Haruka::Core::Project* proj) {
    if (activeTask && activeTask->isRunning()) {
        exportStatus = "Export already running.";
        exportStatusError = true;
        return;
    }

    if (lastJobRunning()) {
        exportStatus = "The previous (cancelled) export is still finishing its command.";
        exportStatusError = true;
        return;
    }
    pendingProject = proj;
    activeTask = std::make_unique<ExportTask>(this);
    if (!activeTask->start()) {
        exportStatus = activeTask->getStatus();
        exportStatusError = true;
        pendingProject = nullptr;
    }
}

void ExportPanel::updateExportTask() {
    if (!batchState) return;
    const ExportBatchState& st = *batchState;
    const int i = std::min<int>(st.stepIndex, (int)st.steps.size() - 1);
    if (!st.done) {
        const float before = i > 0 ? st.steps[(size_t)i - 1].progressAfter : 0.0f;
        exportStatus = st.steps[(size_t)i].label;
        exportStatusError = false;
        if (activeTask) activeTask->reportProgress(before, exportStatus);
        return;
    }
    if (st.failedStep >= 0) {
        setExportError("Export failed at: " + st.steps[(size_t)st.failedStep].label + " (code " + std::to_string(st.exitCode.load()) +
                       "). See " + st.logPath.string());
        if (activeTask) activeTask->reportFail(exportStatus);
    } else {
        exportStatus = "OK Game exported to " + st.exportFolder.string();
        if (makeInstaller) exportStatus += " · installer in " + st.installerFolder.string();
        exportStatusError = false;
        if (activeTask) activeTask->reportComplete(exportStatus);
    }
    finishExportTask();
}

void ExportPanel::finishExportTask() {
    pendingProject = nullptr;
    lastJob = batchState;   // a cancelled job may still be running its command
    batchState.reset();
}

bool ExportPanel::lastJobRunning() const {
    const auto job = lastJob.lock();
    return job && !job->done;
}

void ExportPanel::saveProjectSettings(Haruka::Core::Project* proj) {
    if (!proj) return;
    Haruka::Core::Project* project = proj;
    if (!project) return;
    auto& config = project->getConfig();
    // Copiar los datos del panel a la config del proyecto
    config.name = gameName;
    config.version = version;
    config.exportSettings.author = author;
    config.exportSettings.description = description;
    // Guardar exportPath en config.outputPath
    config.outputPath = exportPath;
    project->save();
}

bool ExportPanel::validateSettings() const {
    return strlen(gameName) > 0 && strlen(version) > 0 && strlen(author) > 0;
}

void ExportPanel::performExport(Haruka::Core::Project* proj) {
    startExportTask(proj);
}
