idf_component_register()

# Generated board content belongs to this build, even when the Lua hardware binding is disabled.
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND EXISTS "${CMAKE_SOURCE_DIR}/components/gen_bmgr_codes/gen_board_metadata.yaml")
    include("${CMAKE_CURRENT_LIST_DIR}/cmake/board_skill.cmake")
endif()
