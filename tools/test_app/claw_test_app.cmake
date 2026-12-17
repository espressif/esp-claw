# Shared setup for component test apps that build for both chip targets and the linux target.
# Include before project.cmake and call claw_test_app_finalize() after project().
set(CLAW_TEST_APP_DIR "${CMAKE_CURRENT_LIST_DIR}")
get_filename_component(CLAW_TEST_APP_REPO "${CLAW_TEST_APP_DIR}/../.." ABSOLUTE)
# Keep sdkconfig per build directory so build_linux and build_<chip> do not fight over one file.
set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
# The shared partition table carries the "storage" partition that claw_test_runner mounts.
set(CLAW_TEST_APP_PARTITION_DEFAULTS "${CMAKE_BINARY_DIR}/claw_test_app_partition.defaults")
file(WRITE "${CLAW_TEST_APP_PARTITION_DEFAULTS}" "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME=\"${CLAW_TEST_APP_DIR}/partitions.csv\"\n")
set(SDKCONFIG_DEFAULTS "${CLAW_TEST_APP_DIR}/sdkconfig.defaults" "${CLAW_TEST_APP_PARTITION_DEFAULTS}")
if(EXISTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults")
endif()
if(DEFINED CLAW_TEST_EXTRA_SDKCONFIG_DEFAULTS)
    list(APPEND SDKCONFIG_DEFAULTS ${CLAW_TEST_EXTRA_SDKCONFIG_DEFAULTS})
endif()
list(APPEND EXTRA_COMPONENT_DIRS "${CLAW_TEST_APP_DIR}/components")

# project.cmake fixes the target later; only an explicitly selected linux target is known here.
if(IDF_TARGET STREQUAL "linux" OR (NOT IDF_TARGET AND "$ENV{IDF_TARGET}" STREQUAL "linux"))
    list(APPEND EXTRA_COMPONENT_DIRS "${CLAW_TEST_APP_DIR}/linux_components")
    # Host g++ 11 rejects nvs_flash under the C++20 rewritten operator== rules; make IDF fall back to gnu++17.
    foreach(cxx_std gnu++26 gnu++2b gnu++20 gnu++2a)
        set(ver_${cxx_std}_supported FALSE CACHE INTERNAL "")
    endforeach()
endif()

function(claw_test_app_finalize)
    if(NOT IDF_TARGET STREQUAL "linux")
        return()
    endif()
    set(sanitizers "-fsanitize=address,undefined" "-fno-omit-frame-pointer")
    idf_build_get_property(executable EXECUTABLE)
    target_link_options(${executable} PRIVATE ${sanitizers})
    # Instrument only this repository's own components; the IDF linux port and registry packages are not sanitizer clean.
    idf_build_get_property(components BUILD_COMPONENTS)
    foreach(component ${components})
        idf_component_get_property(dir ${component} COMPONENT_DIR)
        idf_component_get_property(lib ${component} COMPONENT_LIB)
        get_target_property(type ${lib} TYPE)
        string(FIND "${dir}" "${CLAW_TEST_APP_REPO}/" offset)
        string(FIND "${dir}" "/managed_components/" managed)
        if(offset EQUAL 0 AND managed EQUAL -1 AND NOT type STREQUAL "INTERFACE_LIBRARY")
            target_compile_options(${lib} PRIVATE ${sanitizers})
        endif()
    endforeach()
    # espressif/lua does not link libm for lmathlib on the linux target.
    if(TARGET idf::espressif__lua)
        idf_component_get_property(lua_lib espressif__lua COMPONENT_LIB)
        target_link_libraries(${lua_lib} INTERFACE m)
    endif()
    # espressif/esp_websocket_client stores portMAX_DELAY in an int; the 64-bit linux TickType_t overflows it to -1,
    # which converts back to portMAX_DELAY at the call sites.
    if(TARGET idf::espressif__esp_websocket_client)
        idf_component_get_property(websocket_lib espressif__esp_websocket_client COMPONENT_LIB)
        target_compile_options(${websocket_lib} PRIVATE -Wno-error=overflow)
    endif()
    # espressif/mcp-c-sdk stores heap pointers inside uint32_t handles; widen them to uintptr_t on 64-bit linux.
    if(TARGET idf::espressif__mcp-c-sdk)
        idf_component_get_property(mcp_sdk_dir espressif__mcp-c-sdk COMPONENT_DIR)
        idf_component_get_property(mcp_sdk_lib espressif__mcp-c-sdk COMPONENT_LIB)
        file(READ "${mcp_sdk_dir}/include/esp_mcp_mgr.h" _mcp_mgr_h)
        string(REPLACE "typedef uint32_t esp_mcp_mgr_handle_t;"
               "typedef uintptr_t esp_mcp_mgr_handle_t;" _mcp_mgr_h "${_mcp_mgr_h}")
        string(REPLACE "typedef uint32_t esp_mcp_transport_handle_t;"
               "typedef uintptr_t esp_mcp_transport_handle_t;" _mcp_mgr_h "${_mcp_mgr_h}")
        set(_mcp_patch_dir "${CMAKE_BINARY_DIR}/mcp_sdk_patch")
        file(MAKE_DIRECTORY "${_mcp_patch_dir}")
        file(WRITE "${_mcp_patch_dir}/esp_mcp_mgr.h" "#include <stdint.h>\n${_mcp_mgr_h}")
        target_include_directories(${mcp_sdk_lib} BEFORE PUBLIC "${_mcp_patch_dir}")
    endif()
endfunction()
