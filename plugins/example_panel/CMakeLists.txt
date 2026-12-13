# The example plugin: the template of a plugin (src/plugins/haruka_editor_plugin.h). It links neither the engine nor
# ImGui: it only needs `imgui.h` (the SAME as the editor's) and resolves ImGui when loaded inside the editor. It goes to
# bin/plugins, one of the folders the editor searches at start-up.
add_library(example_panel MODULE example_panel.cpp)
target_include_directories(example_panel PRIVATE
    "${HARUKA_EDITOR_SRC_DIR}/plugins"
    "${EDITOR_THIRD_PARTY}/imgui")
set_target_properties(example_panel PROPERTIES
    PREFIX ""                                   # example_panel.so: el nombre es el del plugin
    CXX_VISIBILITY_PRESET hidden                # solo salen los símbolos del contrato
    LIBRARY_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/bin/plugins>")
if(WIN32)
    # Windows resolves nothing at load time from the executable: the plugin carries its OWN ImGui
    # (the same sources and version as the editor) and harukaPluginBindImGui() points it at the
    # editor's context and allocator, so there is still one ImGui state.
    target_sources(example_panel PRIVATE
        ${EDITOR_THIRD_PARTY}/imgui/imgui.cpp ${EDITOR_THIRD_PARTY}/imgui/imgui_draw.cpp
        ${EDITOR_THIRD_PARTY}/imgui/imgui_tables.cpp ${EDITOR_THIRD_PARTY}/imgui/imgui_widgets.cpp)
endif()
add_dependencies(HarukaEditor example_panel)
