#pragma once
// The file dialogs of the editor (core and backends): SDL3's own (SDL_dialog.h), the same on Linux (xdg portal, no GTK)
// and Windows (the system dialog). They replace nativefiledialog.
//
// SDL answers through a callback (on Windows from another thread, on Linux while events are pumped); these wrappers wait
// for it, pumping events, so a call site reads like a plain blocking dialog: true + the path if the user picked one,
// false if they cancelled or it failed. The editor's frame stands still meanwhile, as it did with the old modal dialog.
//
// `filter` keeps the old spelling: extensions without dots, ',' between those of one filter and ';' between filters
// ("png,jpg;pdf"). nullptr or "" = any file.

#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_timer.h>

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace editor_os {

namespace dialog_detail {

struct Wait {
    std::mutex        m;
    std::string       path;
    bool              picked = false;
    std::atomic<bool> done{ false };
};

inline void SDLCALL answer(void* userdata, const char* const* files, int /*filter*/) {
    auto* w = static_cast<Wait*>(userdata);
    {
        std::lock_guard<std::mutex> lock(w->m);
        if (files && files[0]) { w->path = files[0]; w->picked = true; }   // nullptr = error, empty list = cancelled
    }
    w->done.store(true, std::memory_order_release);
}

/// The old "png,jpg;pdf" as SDL filters (name = pattern = "png;jpg"). The strings live in `store`.
inline std::vector<SDL_DialogFileFilter> filters(const char* filter, std::vector<std::string>& store) {
    std::vector<SDL_DialogFileFilter> out;
    if (!filter || !*filter) return out;
    std::string all(filter);
    size_t a = 0;
    while (a <= all.size()) {
        size_t b = all.find(';', a);
        if (b == std::string::npos) b = all.size();
        std::string one = all.substr(a, b - a);
        for (char& c : one) if (c == ',') c = ';';
        if (!one.empty()) store.push_back(one);
        a = b + 1;
    }
    for (const std::string& s : store) out.push_back({ s.c_str(), s.c_str() });
    return out;
}

inline bool finish(Wait& w, std::string& out) {
    while (!w.done.load(std::memory_order_acquire)) { SDL_PumpEvents(); SDL_Delay(10); }
    std::lock_guard<std::mutex> lock(w.m);
    if (w.picked) out = w.path;
    return w.picked;
}

inline const char* orNull(const char* dir) { return dir && *dir ? dir : nullptr; }

}  // namespace dialog_detail

/// Pick a file to open. `dir` = where it starts (nullptr: the system's choice).
inline bool openFileDialog(const char* filter, const char* dir, std::string& out) {
    dialog_detail::Wait w;
    std::vector<std::string> store;
    const auto f = dialog_detail::filters(filter, store);
    SDL_ShowOpenFileDialog(dialog_detail::answer, &w, nullptr, f.empty() ? nullptr : f.data(), (int)f.size(),
                           dialog_detail::orNull(dir), false);
    return dialog_detail::finish(w, out);
}

/// Pick where to save. `dir` = where it starts (a folder, or a folder and a file name).
inline bool saveFileDialog(const char* filter, const char* dir, std::string& out) {
    dialog_detail::Wait w;
    std::vector<std::string> store;
    const auto f = dialog_detail::filters(filter, store);
    SDL_ShowSaveFileDialog(dialog_detail::answer, &w, nullptr, f.empty() ? nullptr : f.data(), (int)f.size(),
                           dialog_detail::orNull(dir));
    return dialog_detail::finish(w, out);
}

/// Pick a folder.
inline bool pickFolderDialog(const char* dir, std::string& out) {
    dialog_detail::Wait w;
    SDL_ShowOpenFolderDialog(dialog_detail::answer, &w, nullptr, dialog_detail::orNull(dir), false);
    return dialog_detail::finish(w, out);
}

}  // namespace editor_os
