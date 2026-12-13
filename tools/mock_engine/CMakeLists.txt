# The mock engine: speaks the remote backend's protocol (src/backends/remote/remote_protocol.h), to test the editor
# without any engine installed.
add_executable(haruka_mock_engine mock_engine.cpp)
target_include_directories(haruka_mock_engine PRIVATE ${HARUKA_EDITOR_SRC_DIR}/backends/remote)
target_link_libraries(haruka_mock_engine PRIVATE nlohmann_json::nlohmann_json)
set_target_properties(haruka_mock_engine PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/tools")
add_dependencies(HarukaEditor haruka_mock_engine)
