# The plans tool: model, geometry, drawing, PDF, preview, 3D, game export (also built into haruka_plan_tests and haruka_plan_fix, without window).
file(GLOB_RECURSE _src CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
target_sources(HarukaEditor PRIVATE ${_src})
