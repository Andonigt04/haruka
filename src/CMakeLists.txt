# The editor's CORE, the executable: window, ImGui, menus, generic panels, plugins (src/ minus src/backends/). It compiles
# ITS ImGui/glad (third_party/, see VENDORED.md) and links no engine: `check_core_engine_free` checks on every build
# that it names nothing of the engine. Each subfolder adds its own sources (commands, panels, plans, plugins, backend).
#
# ⚠️ ENABLE_EXPORTS: the executable exports its symbols, so the backend, the engine and the plugins use THIS ImGui (and
# glad) and not libHarukaEngine.so's copies: the dynamic linker resolves against the executable first. One ImGui
# context and one GL function table for all. Needs the same ImGui version: the backend checks it when it loads.
file(GLOB _core_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
# main.cpp first, by name (the glob would bring it too).
list(REMOVE_ITEM _core_sources "${CMAKE_CURRENT_SOURCE_DIR}/main.cpp")
add_executable(HarukaEditor main.cpp ${_core_sources})
add_dependencies(HarukaEditor check_core_engine_free)
target_include_directories(HarukaEditor PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(HarukaEditor PRIVATE
    HarukaEditorThirdParty SDL3::SDL3 nlohmann_json::nlohmann_json ZLIB::ZLIB ${CMAKE_DL_LIBS})

target_compile_definitions(HarukaEditor PRIVATE
    HARUKA_EDITOR
    # Where the INSTALLED editor looks for an engine SDK (another package, a link or the user puts it there). Absolute
    # and fixed at configure time, not derived from the executable: counting "../.." from the binary breaks as soon as
    # the libdir changes (lib vs lib64).
    HARUKA_EDITOR_ENGINE_DIR="${CMAKE_INSTALL_FULL_DATADIR}/haruka-editor/engine"
)
if(HARUKA_EDITOR_BACKEND_HARUKA)
    # The engine it was built with: LAST resort of EngineSdk's search (src/engine_sdk.h), so the development build still
    # finds ../haruka-cpp without configuring anything. In an installed editor this path does not exist and is skipped.
    target_compile_definitions(HarukaEditor PRIVATE HARUKA_ENGINE_ROOT="${haruka_engine_SOURCE_DIR}")
endif()

set_target_properties(HarukaEditor PROPERTIES
    ENABLE_EXPORTS           ON                 # see above: ImGui/glad for everyone
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/bin>"   # $<1:>: no Release/ subdir (Visual Studio)
    INSTALL_RPATH            "$ORIGIN/lib"      # SDL3 is the engine module's, installed in lib/ (not the system's)
)
haruka_game_runtime(HarukaEditor)               # Windows: SDL3.dll next to the exe

foreach(_folder backend commands os panels plans plugins tasks)
    add_subdirectory(${_folder})
endforeach()

# The backends: each its own module the core LOADS at start-up (bin/backends).
if(HARUKA_EDITOR_BACKEND_HARUKA)
    add_subdirectory(backends/haruka)
endif()
if(HARUKA_EDITOR_BACKEND_REMOTE)
    add_subdirectory(backends/remote)
endif()
