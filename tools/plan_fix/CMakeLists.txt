# haruka_plan_fix: the walls' junctions and stacked walls (plan_geometry.h) applied to plans drawn before, and
# `--export-game` = the editor's game export without the window.
add_executable(haruka_plan_fix plan_fix.cpp ${HARUKA_PLANS_CORE_SOURCES})
target_include_directories(haruka_plan_fix PRIVATE ${HARUKA_EDITOR_SRC_DIR})
target_link_libraries(haruka_plan_fix PRIVATE nlohmann_json::nlohmann_json ZLIB::ZLIB)
set_target_properties(haruka_plan_fix PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/tests")
