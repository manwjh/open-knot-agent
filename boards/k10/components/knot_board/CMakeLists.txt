# The K10's answers to `knot/board_config.h`, as an interface component: one
# include directory, no sources. The core requires it by name, so a fact left
# out fails at the line that needs it.
idf_component_register(INCLUDE_DIRS "include")
