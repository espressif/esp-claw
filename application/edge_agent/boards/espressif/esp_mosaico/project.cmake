# Loaded only from the selected board, before IDF component discovery.
set(MOSAICO_UTILS_ROOT "${CMAKE_CURRENT_LIST_DIR}/.deps/esp-mosaico-utils")
if(NOT EXISTS "${MOSAICO_UTILS_ROOT}/mosaico-tools/product_contract.json")
    message(FATAL_ERROR "Run python3 boards/espressif/esp_mosaico/mosaico.py setup before building Mosaico")
endif()
find_package(Git REQUIRED)
file(READ "${CMAKE_CURRENT_LIST_DIR}/utils.lock.json" _mosaico_lock)
string(JSON _mosaico_commit GET "${_mosaico_lock}" commit)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${MOSAICO_UTILS_ROOT}" rev-parse HEAD
    OUTPUT_VARIABLE _mosaico_head OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${MOSAICO_UTILS_ROOT}" diff --quiet HEAD --
    RESULT_VARIABLE _mosaico_dirty)
if(_mosaico_dirty OR NOT _mosaico_head STREQUAL _mosaico_commit)
    message(FATAL_ERROR "Mosaico utils revision does not match utils.lock.json")
endif()
list(APPEND EXTRA_COMPONENT_DIRS
    "${MOSAICO_UTILS_ROOT}/ESP-Iris/components/esp_iris"
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_app_recovery"
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_boot")
# The board-local component is discovered by Board Manager.
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/components/mosaico_integration")
if(NOT SDKCONFIG_DEFAULTS)
    if(NOT "$ENV{SDKCONFIG_DEFAULTS}" STREQUAL "")
        set(SDKCONFIG_DEFAULTS "$ENV{SDKCONFIG_DEFAULTS}")
    else()
        set(SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults")
    endif()
endif()
list(APPEND SDKCONFIG_DEFAULTS "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_app_recovery/sdkconfig.defaults")
list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults.board")
set(EDGE_AGENT_STORAGE_FLASH_ARGS "") # Routine flash/update must preserve DATA.
set(EDGE_AGENT_BOOTLOADER_COMPONENT_DIRS
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/bootloader_components")
