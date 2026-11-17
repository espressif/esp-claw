if(NOT CONFIG_PARTITION_TABLE_OFFSET EQUAL 32768)
    message(FATAL_ERROR "Mosaico requires partition table offset 0x8000")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/idf_compat.cmake")
# Application + SYSTEM only. Never publish writable user DATA in routine updates.
idf_build_get_property(_mosaico_python PYTHON)
if(NOT ESP_IRIS_PYTHON)
    set(ESP_IRIS_PYTHON "${CMAKE_CURRENT_LIST_DIR}/.deps/host-env/bin/python")
endif()
function(mosaico_add_bundle target output)
add_custom_target(${target}
    COMMAND "${CMAKE_COMMAND}" -E rm -rf "${CMAKE_BINARY_DIR}/${target}"
    COMMAND "${_mosaico_python}"
        "${MOSAICO_UTILS_ROOT}/mosaico-tools/tools/prepare_system_update.py"
        --partition-csv "${CMAKE_CURRENT_LIST_DIR}/partitions.csv"
        --partition-table "${CMAKE_BINARY_DIR}/partition_table/partition-table.bin"
        --application "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.bin"
        --data "system=${CMAKE_BINARY_DIR}/system.bin" ${ARGN}
        --stage-dir "${CMAKE_BINARY_DIR}/${target}" --release "${PROJECT_VERSION}"
    COMMAND "${ESP_IRIS_PYTHON}"
        "${MOSAICO_UTILS_ROOT}/ESP-Iris/components/esp_iris/tools/esp_iris.py"
        bundle build "${CMAKE_BINARY_DIR}/${target}/manifest.json"
        --component-root "${CMAKE_BINARY_DIR}/${target}" --output "${CMAKE_BINARY_DIR}/${output}"
    DEPENDS app partition_table_bin fatfs_system_bin fatfs_storage_bin
    BYPRODUCTS "${CMAKE_BINARY_DIR}/${output}" VERBATIM)
endfunction()
mosaico_add_bundle(system-update-bundle "${PROJECT_NAME}-system-update.irisfw")
# Explicit initial installation includes the FATFS/WL seed; it overwrites DATA.
mosaico_add_bundle(mosaico-install-bundle "${PROJECT_NAME}-install.irisfw"
    --data "storage=${CMAKE_BINARY_DIR}/storage.bin")
