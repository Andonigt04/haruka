# The REMOTE backend: how the editor connects to an engine in ANOTHER process (Unreal, O3DE), through a socket
# (remote_protocol.h). It needs no haruka-cpp. The mock engine (tools/mock_engine) speaks the protocol to test the editor
# without any engine installed. To use it: HARUKA_EDITOR_BACKEND=bin/backends/remote_backend.so (the loader picks in
# alphabetical order and haruka_backend.so comes first).
find_package(Threads REQUIRED)
add_library(remote_backend MODULE
    remote_backend.cpp
    remote_client.cpp)
target_include_directories(remote_backend PRIVATE
    ${HARUKA_EDITOR_SRC_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${EDITOR_THIRD_PARTY}/imgui
    ${EDITOR_THIRD_PARTY}/glad/include)
# Ni motor, ni ImGui, ni glad: ImGui, las funciones GL y PanelRegistry los pone el editor.
target_link_libraries(remote_backend PRIVATE nlohmann_json::nlohmann_json Threads::Threads)
set_target_properties(remote_backend PROPERTIES
    PREFIX ""
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/backends")
add_dependencies(HarukaEditor remote_backend)
