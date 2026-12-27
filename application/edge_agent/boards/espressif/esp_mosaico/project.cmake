# Included after IDF project.cmake and before project(); only for esp_mosaico.
option(MOSAICO_IRIS "Enable Mosaico retained Vibe Mode / Iris recovery and bundle targets" OFF)

list(APPEND EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/components/mosaico_camera_service"
    "${CMAKE_CURRENT_LIST_DIR}/components/mosaico_integration"
    "${CMAKE_CURRENT_LIST_DIR}/components/mosaico_trial")

if(MOSAICO_IRIS)
    set(MOSAICO_UTILS_ROOT "${CMAKE_CURRENT_LIST_DIR}/.deps/esp-mosaico-utils")
    if(NOT EXISTS "${MOSAICO_UTILS_ROOT}/mosaico-tools/product_contract.json")
        message(FATAL_ERROR "Run python3 boards/espressif/esp_mosaico/mosaico.py setup before building with MOSAICO_IRIS=ON")
    endif()
    # Apply recovery contract defaults, then let sdkconfig.defaults.iris override partition/bootloader settings.
    include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/mosaico_application.cmake")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults.iris")
    list(APPEND EXTRA_COMPONENT_DIRS
        "${CMAKE_CURRENT_LIST_DIR}/components/mosaico_iris"
        "${MOSAICO_UTILS_ROOT}/ESP-Iris/components/esp_iris"
        "${MOSAICO_UTILS_ROOT}/mosaico-tools/components/esp_mosaico_app_recovery")
    idf_build_set_property(BOOTLOADER_EXTRA_COMPONENT_DIRS
        "${MOSAICO_UTILS_ROOT}/mosaico-tools/bootloader_components" APPEND)
endif()
