cmake_minimum_required(VERSION 3.16)

include("${CMAKE_SOURCE_DIR}/tools/cmake/selected_board.cmake")
include("${CMAKE_SOURCE_DIR}/tools/cmake/board_lua_modules.cmake")
include("${CMAKE_SOURCE_DIR}/tools/cmake/flash_partition_defaults.cmake")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Optional board hooks: project.cmake runs before project(), project_after.cmake at the end.
if(EDGE_AGENT_BOARD_PATH AND EXISTS "${EDGE_AGENT_BOARD_PATH}/project.cmake")
    include("${EDGE_AGENT_BOARD_PATH}/project.cmake")
endif()
include("${CMAKE_SOURCE_DIR}/../../tools/cmake/firmware_version.cmake")
project(edge_agent)

set(EDGE_AGENT_FATFS_IMAGE_ROOT "${CMAKE_SOURCE_DIR}/fatfs_image")
set(EDGE_AGENT_FATFS_SOURCE_ROOT "${EDGE_AGENT_FATFS_IMAGE_ROOT}/storage")
set(EDGE_AGENT_FATFS_BUILD_ROOT "${CMAKE_BINARY_DIR}/fatfs_image")
set(EDGE_AGENT_FATFS_SYSTEM_SOURCE_ROOT "${EDGE_AGENT_FATFS_IMAGE_ROOT}/system")
set(EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT "${CMAKE_BINARY_DIR}/system_fs_image")
set(EDGE_AGENT_FATFS_SYSTEM_COPY_COMMANDS "")
if(CONFIG_APP_SYSTEM_UI_ENABLE AND CONFIG_SYSTEM_UI_SCENE_SUPPORT)
    idf_component_get_property(system_ui_dir system_ui COMPONENT_DIR)
    # Install built-in scenes before board overlays, independently of Lua.
    list(APPEND EDGE_AGENT_FATFS_SYSTEM_COPY_COMMANDS
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${system_ui_dir}/theme/fs_image"
                "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}")
    if(CONFIG_APP_LUA_MODULE_SYSTEM AND CONFIG_APP_LUA_MODULE_IMAGE AND CONFIG_APP_LUA_MODULE_STORAGE AND CONFIG_APP_LUA_MODULE_JSON)
        # Local image creation does not require an AI image backend.
        skill_builder_add_source_root("${system_ui_dir}/theme")
    endif()
endif()
set(EDGE_AGENT_WEB_DIST_HTML_GZ "${CMAKE_SOURCE_DIR}/components/http_server/frontend_source/dist/index.html.gz")
set(EDGE_AGENT_WEB_FAVICON_ICO "${CMAKE_SOURCE_DIR}/components/http_server/frontend_source/public/favicon.ico")
if(EXISTS "${EDGE_AGENT_WEB_DIST_HTML_GZ}" AND EXISTS "${EDGE_AGENT_WEB_FAVICON_ICO}")
    list(APPEND EDGE_AGENT_FATFS_SYSTEM_COPY_COMMANDS
        COMMAND ${CMAKE_COMMAND} -E make_directory "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}/web"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${EDGE_AGENT_WEB_DIST_HTML_GZ}"
                "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}/web/index.html.gz"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${EDGE_AGENT_WEB_FAVICON_ICO}"
                "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}/web/favicon.ico")
endif()
if(EDGE_AGENT_BOARD_PATH)
    set(EDGE_AGENT_BOARD_FATFS_SOURCE_ROOT "${EDGE_AGENT_BOARD_PATH}/fatfs_image")
    if(EXISTS "${EDGE_AGENT_BOARD_FATFS_SOURCE_ROOT}")
        list(APPEND EDGE_AGENT_FATFS_SYSTEM_COPY_COMMANDS
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${EDGE_AGENT_BOARD_FATFS_SOURCE_ROOT}"
                    "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}")
    endif()
endif()

# Always seed DATA recovery assets from /system/.recovery so resets restore defaults on every board.
list(APPEND EDGE_AGENT_FATFS_SYSTEM_COPY_COMMANDS
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${EDGE_AGENT_FATFS_SOURCE_ROOT}"
            "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}/.recovery")
if(NOT CONFIG_APP_FS_REQUIRE_BOARD_STORAGE)
    add_custom_target(edge_agent_prepare_fatfs_image ALL
        COMMAND ${CMAKE_COMMAND} -E rm -rf "${EDGE_AGENT_FATFS_BUILD_ROOT}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${EDGE_AGENT_FATFS_BUILD_ROOT}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${EDGE_AGENT_FATFS_SOURCE_ROOT}"
                "${EDGE_AGENT_FATFS_BUILD_ROOT}"
        VERBATIM
    )
endif()

# Prepare the read-only system partition build tree: mirror the source
# system_fs_image/ into a build-side staging dir that skill/lua syncs
# can also write into before it is packed.
add_custom_target(edge_agent_prepare_system_fs_image ALL
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${EDGE_AGENT_FATFS_SYSTEM_SOURCE_ROOT}"
            "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}"
    ${EDGE_AGENT_FATFS_SYSTEM_COPY_COMMANDS}
    VERBATIM
)

# IDF's raw FAT generator uses one sector per cluster. Keep the 2 KiB
# sector override local to SYSTEM so DATA retains its wear-levelling geometry.
function(edge_agent_create_system_image)
    set(CONFIG_FATFS_SECTOR_512 OFF)
    set(CONFIG_FATFS_SECTOR_1024 OFF)
    set(CONFIG_FATFS_SECTOR_2048 ON)
    set(CONFIG_FATFS_SECTOR_4096 OFF)
    fatfs_create_rawflash_image(system "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}" FLASH_IN_PROJECT)
endfunction()

edge_agent_create_system_image()
if(NOT CONFIG_APP_FS_REQUIRE_BOARD_STORAGE)
    fatfs_create_spiflash_image(storage "${EDGE_AGENT_FATFS_BUILD_ROOT}" FLASH_IN_PROJECT)
    add_dependencies(fatfs_storage_bin edge_agent_prepare_fatfs_image)
endif()

# Skill / Lua resources are now baked into the read-only system partition
# so storage can be reformatted at runtime without losing them.
skill_builder_configure_skill_sync(
    TARGET fatfs_system_bin
    SKILL_OUTPUT_DIR "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}/skills"
)

lua_module_builder_configure_builtin_lua_sync(
    TARGET fatfs_system_bin
    BUILTIN_OUTPUT_DIR "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}/scripts/builtin"
    SYSTEM_OUTPUT_DIR "${EDGE_AGENT_FATFS_SYSTEM_BUILD_ROOT}"
)

add_dependencies(skill_builder_sync_skills edge_agent_prepare_system_fs_image)
add_dependencies(lua_module_builder_sync_builtin_scripts edge_agent_prepare_system_fs_image)
add_dependencies(lua_module_builder_sync_docs edge_agent_prepare_system_fs_image)
add_dependencies(fatfs_system_bin edge_agent_prepare_system_fs_image)

if(EDGE_AGENT_BOARD_PATH AND EXISTS "${EDGE_AGENT_BOARD_PATH}/project_after.cmake")
    include("${EDGE_AGENT_BOARD_PATH}/project_after.cmake")
endif()
