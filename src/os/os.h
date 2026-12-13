#pragma once
/**
 * @file os.h
 * @brief What the editor core needs from the OS (Linux / Windows), in one place.
 *
 * The core links no engine (check_core_engine_free), so it cannot use the engine's Platform.h; this is
 * its own small copy of the same ideas. Header-only, no state. Include it from .cpp files, AFTER the
 * other includes: on Windows it pulls in <windows.h>.
 */

#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  undef near
#  undef far
#  undef ERROR
#  undef TRANSPARENT
#  undef OPAQUE
#  undef DELETE
#  undef CreateWindow
#  undef LoadImage
#  undef DrawText
#  undef GetObject
#  undef interface
#else
#  include <dlfcn.h>
#  include <cstdio>
#endif

namespace editor_os {

/// Directory of the running executable (empty if unknown). Not the cwd: the editor is started from a
/// menu, a script or any terminal.
inline std::filesystem::path exeDir() {
#if defined(_WIN32)
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
    if (n == 0 || n >= buf.size()) return {};
    buf.resize(n);
    return std::filesystem::path(buf).parent_path();
#else
    std::error_code ec;
    const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path{} : exe.parent_path();
#endif
}

/// Per-user settings directory: $XDG_CONFIG_HOME or ~/.config on Linux, %APPDATA% on Windows.
inline std::filesystem::path userConfigDir() {
#if defined(_WIN32)
    if (const char* a = std::getenv("APPDATA"); a && *a) return a;
    return {};
#else
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x) return x;
    if (const char* h = std::getenv("HOME"); h && *h) return std::filesystem::path(h) / ".config";
    return {};
#endif
}
/// Per-user data directory: $XDG_DATA_HOME or ~/.local/share on Linux, %LOCALAPPDATA% on Windows.
inline std::filesystem::path userDataDir() {
#if defined(_WIN32)
    if (const char* a = std::getenv("LOCALAPPDATA"); a && *a) return a;
    return {};
#else
    if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x) return x;
    if (const char* h = std::getenv("HOME"); h && *h) return std::filesystem::path(h) / ".local" / "share";
    return {};
#endif
}

/// Memory the system can still give, in MB (0 if unknown).
inline long availableMemoryMb() {
#if defined(_WIN32)
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof ms;
    return GlobalMemoryStatusEx(&ms) ? (long)(ms.ullAvailPhys / (1024ull * 1024ull)) : 0;
#else
    long mb = 0;
    if (FILE* f = std::fopen("/proc/meminfo", "r")) {
        char line[256];
        while (std::fgets(line, (int)sizeof line, f)) {
            long v = 0;
            if (std::sscanf(line, "MemAvailable: %ld kB", &v) == 1) { mb = v / 1024; break; }
        }
        std::fclose(f);
    }
    return mb;
#endif
}
inline long cpuCount() {
    const unsigned n = std::thread::hardware_concurrency();
    return n ? (long)n : 1;
}

/// Extension of shared libraries / plugins / backends here, with the dot.
inline const char* sharedLibraryExtension() {
#if defined(_WIN32)
    return ".dll";
#else
    return ".so";
#endif
}
/// File name of a library built from target `base`: libbase.so / base.dll.
inline std::string sharedLibraryFileName(const std::string& base) {
#if defined(_WIN32)
    return base + ".dll";
#else
    return "lib" + base + ".so";
#endif
}

inline void* openLibrary(const std::string& path, bool lazy = false) {
#if defined(_WIN32)
    (void)lazy;
    // Its dependencies are looked for next to IT (a backend in backends/), next to the executable (the
    // engine DLL, SDL3...) and in System32. An absolute path is required by DLL_LOAD_DIR.
    const std::filesystem::path abs = std::filesystem::absolute(std::filesystem::path(path));
    return (void*)LoadLibraryExW(abs.wstring().c_str(), nullptr,
                                 LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
#else
    return dlopen(path.c_str(), (lazy ? RTLD_LAZY : RTLD_NOW) | RTLD_LOCAL);
#endif
}
inline void* librarySymbol(void* lib, const char* name) {
    if (!lib) return nullptr;
#if defined(_WIN32)
    return (void*)GetProcAddress((HMODULE)lib, name);
#else
    return dlsym(lib, name);
#endif
}
inline void closeLibrary(void* lib) {
    if (!lib) return;
#if defined(_WIN32)
    FreeLibrary((HMODULE)lib);
#else
    dlclose(lib);
#endif
}
inline std::string lastLibraryError() {
#if defined(_WIN32)
    const DWORD code = GetLastError();
    char* msg = nullptr;
    FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, code, 0, (LPSTR)&msg, 0, nullptr);
    std::string s = msg ? msg : ("error " + std::to_string(code));
    if (msg) LocalFree(msg);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
#else
    const char* e = dlerror();
    return e ? e : "unknown error";
#endif
}

} // namespace editor_os
