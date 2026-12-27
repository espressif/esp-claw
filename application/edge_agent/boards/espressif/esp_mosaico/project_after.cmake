if(NOT CONFIG_MOSAICO_NAND_STORAGE_ENABLE OR CONFIG_LITTLEFS_CACHE_SIZE LESS 2048)
    message(FATAL_ERROR "ESP-Mosaico requires NAND storage and at least a 2048-byte LittleFS cache")
endif()

# Board Manager 0.7.6 emits `i < 0` loops for revisions that remove no resources.
idf_component_get_property(gen_bmgr_lib gen_bmgr_codes COMPONENT_LIB)
set_source_files_properties("${CMAKE_SOURCE_DIR}/components/gen_bmgr_codes/gen_board_revision_v1_0.c"
    TARGET_DIRECTORY ${gen_bmgr_lib} PROPERTIES COMPILE_OPTIONS "-Wno-type-limits")

if(MOSAICO_IRIS)
    set(MOSAICO_IRIS_PYTHON "${CMAKE_CURRENT_LIST_DIR}/.deps/host-env/bin/python")

    # Build an Iris bundle with the app and its read-only SYSTEM image.
    function(mosaico_add_bundle target output)
        add_custom_target(${target}
            COMMAND "${CMAKE_COMMAND}" -E rm -rf "${CMAKE_BINARY_DIR}/${target}"
            COMMAND "${MOSAICO_IRIS_PYTHON}" "${MOSAICO_UTILS_ROOT}/mosaico-tools/tools/prepare_system_update.py"
                --partition-csv "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/partitions.csv"
                --partition-table "${CMAKE_BINARY_DIR}/partition_table/partition-table.bin"
                --application "${CMAKE_BINARY_DIR}/${PROJECT_NAME}.bin"
                --data "system=${CMAKE_BINARY_DIR}/system.bin"
                --stage-dir "${CMAKE_BINARY_DIR}/${target}" --release "${PROJECT_VER}"
            COMMAND "${MOSAICO_IRIS_PYTHON}" "${MOSAICO_UTILS_ROOT}/ESP-Iris/components/esp_iris/tools/esp_iris.py"
                bundle build "${CMAKE_BINARY_DIR}/${target}/manifest.json"
                --component-root "${CMAKE_BINARY_DIR}/${target}" --output "${CMAKE_BINARY_DIR}/${output}"
            DEPENDS app partition_table_bin fatfs_system_bin
            BYPRODUCTS "${CMAKE_BINARY_DIR}/${output}" VERBATIM)
    endfunction()

    # The firmware provisions its DATA directory and seeds missing files at boot.
    mosaico_add_bundle(system-update-bundle "${PROJECT_NAME}-system-update.irisfw")
    mosaico_add_bundle(mosaico-install-bundle "${PROJECT_NAME}-install.irisfw")
endif()
