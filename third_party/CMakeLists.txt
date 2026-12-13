# The editor's OWN copies of ImGui and glad (see VENDORED.md); ImGuizmo is the backend's
# (src/backends/haruka). The engine's copies are not used by the editor.
# OBJECT y no STATIC: de una estática solo se enlazan los objetos que el núcleo usa, y lo que
# use SOLO el motor (p. ej. imgui_tables) se resolvería contra la copia del motor, con OTRO
# contexto. Así entra entero y el ejecutable exporta ImGui completo.
add_library(HarukaEditorThirdParty OBJECT
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imgui.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imgui_draw.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imgui_tables.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imgui_widgets.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/imgui_demo.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/backends/imgui_impl_sdl3.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/backends/imgui_impl_opengl3.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/glad/src/glad.c
)
target_include_directories(HarukaEditorThirdParty PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui
    ${CMAKE_CURRENT_SOURCE_DIR}/imgui/backends
    ${CMAKE_CURRENT_SOURCE_DIR}/glad/include
)
target_link_libraries(HarukaEditorThirdParty PUBLIC SDL3::SDL3)
