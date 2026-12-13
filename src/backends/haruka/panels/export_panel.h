#pragma once

#include "tasks/editor_task.h"
#include <string>
#include <memory>
#include <vector>

#include "Haruka/Core/Project.h"

/**
 * @brief Game export: builds the project in Release and installs it with ITS OWN install rules.
 *
 * A game is its own executable (not a shared engine runtime): the panel runs, in a worker thread,
 *   cmake -S <project> -B <project>/build-export -DRELEASE=ON ...   (a separate tree: the dev build stays)
 *   cmake --build build-export --config <cfg>
 *   cmake --install build-export --config <cfg> --prefix <export folder>
 *   [cpack --config build-export/CPackConfig.cmake -C <cfg> -B <export folder>-installer]
 * so the folder gets what the installer ships (exe, game DLL, HarukaEngine.dll and its library DLLs, the
 * MSVC runtime, assets with the shaders, scenes) on Windows and Linux. Output in <export folder>/export.log.
 */
class ExportPanel {
public:
    /** @brief Constructs hidden export panel state. */
    ExportPanel();
    /** @brief Releases export panel resources. */
    ~ExportPanel();
    
    /** @brief Advances long-running export tasks once per frame. */
    void update();
    /** @brief Renders the export UI. */
    void render(Haruka::Core::Project* proj);
    /** @brief Shows the panel. */
    void show() { visible = true; }
    /** @brief Hides the panel. */
    void hide() { visible = false; }
    /** @brief Returns visibility state. */
    bool isVisible() const { return visible; }

private:
    struct ExportBatchState;

    bool visible = false;
    
    // UI state
    char gameName[256] = {0};
    char version[32] = {0};
    char author[256] = {0};
    char description[512] = {0};

    char exportPath[512] = {0};

    int buildTypeSelected = 0;   // 0 Release, 1 RelWithDebInfo (the engine refuses Debug)
    bool makeInstaller = false;  // also run cpack: NSIS setup .exe on Windows, .tar.gz on Linux

    std::string exportStatus;
    bool exportStatusError = false;

    /** @brief Long-running export task wrapper. */
    class ExportTask final : public EditorTaskBase {
    public:
        explicit ExportTask(ExportPanel* panel);

        void reportProgress(float value, const std::string& message) { setProgress(value, message); }
        void reportComplete(const std::string& message) { complete(message); }
        void reportFail(const std::string& message) { fail(message); }

    protected:
        bool onStart(std::string& error) override;
        void onUpdate() override;
        void onCancel() override;

    private:
        ExportPanel* owner = nullptr;
    };

    std::unique_ptr<ExportTask> activeTask;
    Haruka::Core::Project* pendingProject = nullptr;
    std::shared_ptr<ExportBatchState> batchState;   // shared with the worker thread
    std::weak_ptr<ExportBatchState> lastJob;        // the previous job (a cancelled one may still run)
    bool lastJobRunning() const;
    void startExportTask(Haruka::Core::Project* proj);
    void updateExportTask();
    void finishExportTask();
    
    /** @brief Loads project export settings into the UI. */
    void loadProjectSettings(Haruka::Core::Project* proj);
    /** @brief Saves UI settings back into the project. */
    void saveProjectSettings(Haruka::Core::Project* proj);
    /** @brief Validates the current export configuration. */
    bool validateSettings() const;
    /** @brief Performs the actual export workflow. */
    void performExport(Haruka::Core::Project* proj);

    bool prepareExport(Haruka::Core::Project* proj, std::string& error);
    void setExportError(const std::string& message);
};
