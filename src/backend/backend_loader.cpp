#include "backend/backend_loader.h"
#include "plugins/plugin_manager.h"   // hostImGuiAbi


#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include "os/os.h"   // last: <windows.h> on Windows

namespace fs = std::filesystem;

std::vector<std::string> BackendLoader::candidates(const std::string& engineBackend) {
    std::vector<std::string> out;
    if (const char* env = std::getenv("HARUKA_EDITOR_BACKEND"); env && *env) out.emplace_back(env);
    if (!engineBackend.empty()) out.push_back(engineBackend);

    std::error_code ec;
    if (const fs::path exeDir = editor_os::exeDir(); !exeDir.empty()) {
        const fs::path dir = exeDir / "backends";
        std::vector<std::string> here;
        if (fs::is_directory(dir, ec))
            for (const auto& f : fs::directory_iterator(dir, ec))
                if (f.is_regular_file(ec) && f.path().extension() == editor_os::sharedLibraryExtension()) here.push_back(f.path().string());
        std::sort(here.begin(), here.end());
        out.insert(out.end(), here.begin(), here.end());
    }
    return out;
}

std::unique_ptr<IEngineBackend> BackendLoader::loadFile(const std::string& path, std::string& error) {
    // RTLD_NOW: un símbolo que falta (otra versión del editor, del motor o de ImGui) falla AQUÍ con
    // su nombre, no a mitad de un frame. RTLD_LOCAL: el backend no ensucia el espacio global.
    void* h = editor_os::openLibrary(path);
    if (!h) {
        error = editor_os::lastLibraryError();
        return nullptr;
    }
    const auto* api = static_cast<const int*>(editor_os::librarySymbol(h, HARUKA_EDITOR_BACKEND_API_SYMBOL));
    auto create = reinterpret_cast<HarukaEditorBackendCreateFn>(editor_os::librarySymbol(h, HARUKA_EDITOR_BACKEND_CREATE_SYMBOL));
    if (!api || !create) {
        error = std::string("not an editor backend (missing ") +
                (!api ? HARUKA_EDITOR_BACKEND_API_SYMBOL : HARUKA_EDITOR_BACKEND_CREATE_SYMBOL) + ")";
        editor_os::closeLibrary(h);
        return nullptr;
    }
    if (*api != HARUKA_EDITOR_BACKEND_API_VERSION) {
        // Antes de llamar a NADA: con otra versión, las posiciones de la vtable no son las nuestras.
        error = "backend contract v" + std::to_string(*api) + ", the editor is v" +
                std::to_string(HARUKA_EDITOR_BACKEND_API_VERSION);
        editor_os::closeLibrary(h);
        return nullptr;
    }

    const HarukaImGuiAbi abi = PluginManager::hostImGuiAbi();
    char msg[512] = {0};
    IEngineBackend* b = nullptr;
    try {
        b = create(&abi, msg, sizeof msg);
    } catch (const std::exception& e) {
        error = std::string("create threw: ") + e.what();
    }
    if (!b) {
        if (error.empty()) error = msg[0] ? msg : "create returned nullptr";
        editor_os::closeLibrary(h);
        return nullptr;
    }
    // `h` se queda abierto a propósito (ver la cabecera): el backend vive en ese código.
    return std::unique_ptr<IEngineBackend>(b);
}

std::unique_ptr<IEngineBackend> BackendLoader::load(const std::string& engineBackend) {
    tried.clear();
    if (const char* nb = std::getenv("HARUKA_EDITOR_NO_BACKEND"); nb && nb[0] == '1') {
        std::cout << "[Backend] HARUKA_EDITOR_NO_BACKEND=1: editor without an engine" << std::endl;
        return nullptr;
    }
    for (const auto& path : candidates(engineBackend)) {
        std::string error;
        auto b = loadFile(path, error);
        tried.push_back({path, error});
        if (b) {
            std::cout << "[Backend] " << b->name() << " desde " << path << std::endl;
            return b;
        }
        std::cerr << "[Backend] " << path << ": " << error << std::endl;
    }
    std::cerr << "[Backend] none loaded: editor without an engine (generic panels only)" << std::endl;
    return nullptr;
}
