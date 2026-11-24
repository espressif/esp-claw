set(edge_agent_main_component_args SRC_DIRS "." INCLUDE_DIRS ".")
if(EDGE_AGENT_BOARD_LUA_COMPONENTS)
    list(APPEND edge_agent_main_component_args PRIV_REQUIRES ${EDGE_AGENT_BOARD_LUA_COMPONENTS})
endif()

idf_component_register(${edge_agent_main_component_args})
target_sources(${COMPONENT_LIB} PRIVATE "${EDGE_AGENT_BOARD_LUA_REGISTRY_SOURCE}")
