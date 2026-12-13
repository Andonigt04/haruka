# Haruka Editor

An editor (IDE) for game engines. Its core knows nothing about any particular engine: an engine
plugs in as a **backend**, and features plug in as **panels** and **plugins**. It ships with a
backend for **[Haruka Engine](https://github.com/Andonigt04/haruka-cpp)**, loaded as a shared
library. A second backend drives an engine running in **another process** over a socket; it is
the template for Unreal or O3DE adapters.

> **Status: active development.** What is and is not verified is listed under
> [Status](#status).

---

## Architecture

```mermaid
flowchart TB
    subgraph core["HarukaEditor (core, engine-free)"]
        shell["Window · ImGui · menus · console · project browser<br/>undo · autosave · backups · tasks"]
        registry["Panel registry<br/>(View menu, HARUKA_EDITOR_OPEN)"]
        generic["Generic hierarchy + inspector<br/>over ISceneModel"]
        sdk["EngineSdk<br/>reads haruka-engine.json"]
    end
    plugins["Plugins (.so)<br/>bin/plugins/"]
    hb["haruka_backend.so<br/>Haruka Engine in-process"]
    rb["remote_backend.so<br/>socket protocol"]
    engine["libHarukaEngine.so"]
    remote["Engine in another process<br/>(tools/mock_engine, future Unreal/O3DE adapters)"]

    plugins -->|registerPanel| registry
    core -->|IEngineBackend| hb
    core -->|IEngineBackend| rb
    hb --> engine
    rb -->|Unix socket| remote
    rb --> generic
```

### The pieces

| Piece | Where | What it is |
|---|---|---|
| **Core** | `src/`, `src/panels/`, `src/commands/`, `src/tasks/` | Window, ImGui, menus, console, project browser, undo/redo, autosave, backups, long-running tasks. It **includes no engine header**; the `check_core_engine_free` target verifies this on every build |
| **Backend contract** | `src/backend/engine_backend.h` | `IEngineBackend`, everything the core knows about an engine: open/save documents, viewport, play mode, its panels. A C++ ABI, versioned |
| **Generic scene** | `src/backend/scene_model.h` | `ISceneModel`, an engine's scene as nodes with typed properties, so the core can draw a hierarchy and inspector for an engine it does not know. It may be asynchronous |
| **Haruka backend** | `src/backends/haruka/` → `bin/backends/haruka_backend.so` | Haruka Engine in-process, with its own panels (scene hierarchy, materials, prefabs, export, stats, viewport) |
| **Remote backend** | `src/backends/remote/` → `remote_backend.so` | Talks to an engine in another process over a Unix socket: a length-prefixed JSON frame, then optional raw binary (for example viewport pixels) |
| **Mock engine** | `tools/mock_engine/` | A simulated engine that implements the whole remote protocol, so the editor can be tested without any engine installed |
| **Plugins** | `src/plugins/haruka_editor_plugin.h`, `plugins/example_panel/` | A `.so` exporting C symbols. In `init` it registers panels with `host->registerPanel` |
| **Plans** | `src/plans/` | The "Plans" panel: 2D architect-style plans (`.plan`, JSON) with levels, materials (colour, hatch, texture: a PNG or a `.graph` the engine bakes, tiled at its size on the ground; View → Textures turns them on and off, also in the PDF), walls with openings, outlines, points, texts, dimensions, background images (a map or a scanned plan to trace over; embedded in the PDF) and references to other plans (a house in a city, a city in a map: small on screen → its `.preview.png`, written on save; large or in the PDF → vector; double click enters it); a template library (a folder of plans, `<project>/templates` or one you choose, subfolders = categories: click or drag one to place it as a reference, double click edits it and every placement follows, Edit → Make template from selection turns the selection into a template and a reference to it); exports to scaled vector PDF, and to 3D (File → Export to 3D…: one `.glb` per object — walls raised and cut by their openings with sill and lintel, outlines as prisms or floors, pieces by views — a level can be a front or side view instead of a plan, and outlines with the same name in plan, front and side are one solid whose section fits both views at every height (no plan section = turned/round) —, each template once with all its levels, shared by its placements — plus `scene.json` with where each one goes and `scene.glb` with everything; glTF axes: y up, north = −Z). Core, no engine needed. Tests: `haruka_plan_tests [dir]` |
| **Engine SDK** | `src/engine_sdk.h` | Finds an engine at runtime through its `haruka-engine.json` descriptor, so an installed editor does not depend on paths from the build machine |

### One ImGui for everyone

The editor executable exports its symbols (`ENABLE_EXPORTS`). The engine, the backend and the
plugins all use **the editor's** Dear ImGui, so there is a single ImGui context. The vendored ImGui
must therefore match the engine's exactly (version and `imconfig.h`). The editor compares versions
and struct sizes when it loads a backend, and **refuses** a mismatched one instead of corrupting
memory. See `third_party/VENDORED.md`.

---

## Building

The same on Linux and Windows. The toolchain and libraries are the engine's; see
[Requirements](https://github.com/Andonigt04/haruka-cpp#requirements) (Linux: GCC 16+ and the window/audio system headers; Windows: Visual Studio 2022, run from the "x64 Native
Tools Command Prompt for VS 2022"; the libraries themselves are downloaded and built by the engine's CMake). Without the Haruka backend, the core alone compiles as C++17. ⚠️ The Windows build has
not been run yet.

### Build and run

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --config RelWithDebInfo --parallel
build/bin/HarukaEditor                                    # Windows: build\bin\HarukaEditor.exe
```

The engine comes from `../haruka-cpp` if it exists, otherwise from GitHub.

`build/bin` holds:

- the editor;
- the engine: `libHarukaEngine.so` (Linux), or `HarukaEngine.dll`, `SDL3.dll` and `OpenAL32.dll` next to the exe (Windows);
- `backends/` and `plugins/`.

The remote backend and the mock engine use Unix sockets, so they are OFF on Windows.

On Linux, `./build.sh` does the same with presets: `MODULES=...`, `remote`, `ENGINE=/path`.

### Package

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DRELEASE=ON
cmake --build build --config Release --parallel
cpack --config build/CPackConfig.cmake -C Release
```

| Linux | Windows |
|---|---|
| `.zip` + `.deb`; `.rpm` via `./build.sh rpm` | `haruka-editor-<ver>-AMD64.exe` (NSIS) + `.zip`, with the engine sources in `engine\` so the installed editor can build games |

What each installer puts where, and how the editor finds the engine SDK, is in
[docs/PACKAGING.md](docs/PACKAGING.md). Games are exported from the *Game Export* panel or with their
`export.sh` / `export.bat` (same doc).

### Windows notes

- Plugins carry their own ImGui and bind to the editor's context (`harukaPluginBindImGui`).
- The backend compiles in its own copies of the few core functions it calls (`PanelRegistry`,
  `CommandHistory`, `EngineSdk`), because a Windows DLL cannot resolve them against the exe.

CMake options:

| Option | Default | Effect |
|---|---|---|
| `HARUKA_EDITOR_BACKEND_HARUKA` | `ON` | Build the Haruka backend (brings in the engine). `OFF` builds the editor without any engine |
| `HARUKA_EDITOR_BACKEND_REMOTE` | `ON` (`OFF` on Windows) | Build the remote backend and the mock engine |
| `HARUKA_EDITOR_EXAMPLE_PLUGIN` | `ON` | Build `plugins/example_panel` |
| `RELEASE` | `OFF` | Install rules for the distributable layout (`cpack` packages it) |
| `HARUKA_EDITOR_BUNDLE_ENGINE` | `ON` | Windows: ship the engine sources in `engine\` inside the installer |

### Runtime switches

| Variable | Effect |
|---|---|
| `HARUKA_EDITOR_BACKEND=<path.so>` | Load this backend first |
| `HARUKA_EDITOR_NO_BACKEND=1` | Start without a backend |
| `HARUKA_EDITOR_PLUGINS=<dir:dir>` | Plugin directories searched before the defaults (`bin/plugins/`, `~/.local/share/haruka-editor/plugins/`, the engine's) |
| `HARUKA_EDITOR_PROJECT=<dir>` | Open this project and its default document at startup |
| `HARUKA_EDITOR_OPEN=<panel,...>` | Open these panels at startup (by registry key), on top of the ones `imgui.ini` remembers |
| `HARUKA_EDITOR_QUIT_AFTER=<seconds>` | Quit after N seconds (for automated runs) |
| `HARUKA_EDITOR_FILE=<file>` | Open this file at startup, as a double click would (for example a `.plan`) |
| `HARUKA_EDITOR_SCREENSHOT=<file.ppm>` | With `QUIT_AFTER`: save the last frame before quitting |

Running without a window, for example in automated checks:

```bash
SDL_VIDEODRIVER=offscreen HARUKA_EDITOR_QUIT_AFTER=6 XDG_CONFIG_HOME="$(mktemp -d)" ./build/bin/HarukaEditor
```

The resulting `imgui.ini` shows which windows were drawn. Its `[HarukaPanels][State]` section remembers which panels (the View menu) were open, one `id=0|1` per line.

---

## Writing a plugin

```cpp
#include "haruka_editor_plugin.h"
#include "imgui.h"

HARUKA_EDITOR_PLUGIN_DECLARE_API();   // use the macro: a plain const int would not be exported

HARUKA_EDITOR_PLUGIN_EXPORT int haruka_editor_plugin_init(const HarukaEditorHost* host) {
    // host->registerPanel(...): the panel appears in the View menu
    return 1;   // 0 rejects the load
}
```

`plugins/example_panel/` is a complete example. A plugin built against a different contract
version is refused at load time.

---

## Status

Verified:

- The core links no engine (`ldd` shows no `libHarukaEngine`), and `check_core_engine_free` runs
  on every build.
- Panels opened by engine code appear in the host's `imgui.ini`, so the shared ImGui context works.
- The remote client against the real engine ran clean 10/10 under AddressSanitizer and 3/3 under
  ThreadSanitizer.

Not verified yet:

- Unreal and O3DE adapters do not exist. The remote protocol is the base for them.
- Mouse interaction with the generic inspector (it has only been seen drawing).
- The `rpm` package with the current layout.
- The frame rate is uncapped when running offscreen without vsync.

---

## Documentation

| Document | Content |
|---|---|
| [docs/PACKAGING.md](docs/PACKAGING.md) | Building and installing the `.rpm`; install layout (Spanish) |
| [third_party/VENDORED.md](third_party/VENDORED.md) | Vendored dependencies and the ImGui rule (Spanish) |

## Contributing

Read [CONTRIBUTING.md](CONTRIBUTING.md) (DCO sign-off) and [QUALITY.md](QUALITY.md). Report
security problems privately as described in [SECURITY.md](SECURITY.md). Everyone follows the
[Code of Conduct](CODE_OF_CONDUCT.md).

## License

Licensed under the [Apache License 2.0](LICENSE). Use, modification and redistribution are
allowed, commercially or not, and forks are welcome. Any redistribution must keep the
[NOTICE](NOTICE) file (section 4(d)). The license does not grant use of the name "Haruka"
(section 6), so please give your fork its own name. Third-party components keep their own
licenses.
