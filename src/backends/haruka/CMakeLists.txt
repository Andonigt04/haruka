# The BACKEND of haruka-cpp: a module in bin/backends the core LOADS at start-up. It is the only thing that links
# libHarukaEngine.so.
file(GLOB_RECURSE HARUKA_BACKEND_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
add_library(haruka_backend MODULE
    ${HARUKA_BACKEND_SOURCES}
    ${IMGUIZMO_DIR}/ImGuizmo.cpp
)
target_include_directories(haruka_backend PRIVATE
    ${HARUKA_EDITOR_SRC_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${IMGUIZMO_DIR}
)
# Enlaza el motor y NADA del núcleo: lo que use del editor (PanelRegistry,
# CommandHistory, ImGui) lo resuelve al cargarse contra el ejecutable.
target_link_libraries(haruka_backend PRIVATE HarukaEngine)
target_compile_definitions(haruka_backend PRIVATE HARUKA_EDITOR)
if(WIN32)
    # ⚠️ WINDOWS: a DLL resolves nothing against the executable at load time. What the backend
    # takes from the core (measured with nm on the Linux .so: PanelRegistry::add/openFlag/
    # sceneChanged, CommandHistory::execute/undo, EngineSdk::current) is compiled into it as well:
    # plain code on objects the core hands over, no shared statics. ImGui and GL come from the
    # engine DLL (IMGUI_API/GLAD dllimport, see haruka-cpp CMakeLists.txt), bound to the
    # editor's ImGui context by harukaBindImGui() and with glad loaded on the adopted context.
    target_sources(haruka_backend PRIVATE
        ${HARUKA_EDITOR_SRC_DIR}/panels/panel_registry.cpp
        ${HARUKA_EDITOR_SRC_DIR}/commands/command_history.cpp
        ${HARUKA_EDITOR_SRC_DIR}/engine_sdk.cpp)
    target_link_libraries(haruka_backend PRIVATE nlohmann_json::nlohmann_json)
    # The engine DLL and its packages next to HarukaEditor.exe (the backend finds them there:
    # LOAD_LIBRARY_SEARCH_DEFAULT_DIRS, src/os/os.h).
    add_custom_command(TARGET haruka_backend POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/bin"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_RUNTIME_DLLS:haruka_backend> "${CMAKE_BINARY_DIR}/bin"
        COMMAND_EXPAND_LISTS
        COMMENT "Engine DLLs -> bin/")
endif()
set_target_properties(haruka_backend PROPERTIES
    PREFIX ""                                          # haruka_backend.so
    LIBRARY_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/bin/backends>"
    # libHarukaEngine.so: en la raíz del build al compilar, en ../lib instalado.
    BUILD_RPATH   "${CMAKE_BINARY_DIR}"
    INSTALL_RPATH "$ORIGIN/../lib")
add_dependencies(HarukaEditor haruka_backend)
