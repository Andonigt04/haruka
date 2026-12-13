# The plans' tests, without window: the model, the geometry, the preview (PNG), the PDF and the game export of the plans
# (src/plans) need no ImGui. `haruka_plan_tests [folder]` leaves a sample plan and its PDF in the folder.
add_executable(haruka_plan_tests plan_tests.cpp ${HARUKA_PLANS_CORE_SOURCES})
target_include_directories(haruka_plan_tests PRIVATE ${HARUKA_EDITOR_SRC_DIR})
target_link_libraries(haruka_plan_tests PRIVATE nlohmann_json::nlohmann_json ZLIB::ZLIB)
set_target_properties(haruka_plan_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/tests")
