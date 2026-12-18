cmake_minimum_required(VERSION 3.16)

include("${CMAKE_SOURCE_DIR}/tools/cmake/flash_partition_defaults.cmake")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
include("${CMAKE_SOURCE_DIR}/../../tools/cmake/firmware_version.cmake")
project(mcp_server_point)

set(MCP_POINT_SYSTEM_DIR "${CMAKE_BINARY_DIR}/system_fs_image")
add_custom_target(mcp_point_prepare_system ALL
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${MCP_POINT_SYSTEM_DIR}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/fatfs_image/system" "${MCP_POINT_SYSTEM_DIR}"
    VERBATIM)
fatfs_create_rawflash_image(system "${MCP_POINT_SYSTEM_DIR}" FLASH_IN_PROJECT)
fatfs_create_spiflash_image(storage "${CMAKE_SOURCE_DIR}/fatfs_image/storage" FLASH_IN_PROJECT)
skill_builder_configure_skill_sync(TARGET fatfs_system_bin SKILL_OUTPUT_DIR "${MCP_POINT_SYSTEM_DIR}/skills")
lua_module_builder_configure_builtin_lua_sync(
    TARGET fatfs_system_bin
    BUILTIN_OUTPUT_DIR "${MCP_POINT_SYSTEM_DIR}/scripts/builtin"
    SYSTEM_OUTPUT_DIR "${MCP_POINT_SYSTEM_DIR}"
)
add_dependencies(skill_builder_sync_skills mcp_point_prepare_system)
add_dependencies(lua_module_builder_sync_builtin_scripts mcp_point_prepare_system)
add_dependencies(lua_module_builder_sync_docs mcp_point_prepare_system)
add_dependencies(fatfs_system_bin mcp_point_prepare_system)
