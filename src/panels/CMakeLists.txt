# The generic panels (scene tree, properties, console…) and their registry.
file(GLOB_RECURSE _src CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
target_sources(HarukaEditor PRIVATE ${_src})
