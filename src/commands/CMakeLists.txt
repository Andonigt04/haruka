# Undo/redo: the command history.
file(GLOB_RECURSE _src CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
target_sources(HarukaEditor PRIVATE ${_src})
