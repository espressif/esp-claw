# Included after IDF project.cmake and before project(); only for esp_mosaico.
set(MOSAICO_UTILS_ROOT "${CMAKE_CURRENT_LIST_DIR}/.deps/esp-mosaico-utils")
if(NOT EXISTS "${MOSAICO_UTILS_ROOT}/mosaico-tools/product_contract.json")
    message(FATAL_ERROR "Run python3 boards/espressif/esp_mosaico/mosaico.py setup before building Mosaico")
endif()
# Adds the Mosaico application sdkconfig contract and esp_mosaico_boot.
include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/mosaico_application.cmake")
# Board values (e.g. the smaller bootloader log level) must win over the contract defaults.
list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults.board")
list(APPEND EXTRA_COMPONENT_DIRS
    "${MOSAICO_UTILS_ROOT}/ESP-Iris/components/esp_iris"
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_app_recovery"
    "${CMAKE_CURRENT_LIST_DIR}/components/mosaico_camera_service"
    "${CMAKE_CURRENT_LIST_DIR}/components/mosaico_integration")
idf_build_set_property(BOOTLOADER_EXTRA_COMPONENT_DIRS
    "${MOSAICO_UTILS_ROOT}/mosaico-tools/bootloader_components" APPEND)
