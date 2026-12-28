if(NOT CONFIG_MOSAICO_NAND_STORAGE_ENABLE OR CONFIG_LITTLEFS_CACHE_SIZE LESS 2048)
    message(FATAL_ERROR "ESP-Mosaico requires NAND storage and at least a 2048-byte LittleFS cache")
endif()

if(NOT CONFIG_APP_FS_REQUIRE_BOARD_STORAGE OR NOT CONFIG_PARTITION_TABLE_OFFSET EQUAL 0x8000
        OR NOT CONFIG_PARTITION_TABLE_FILENAME STREQUAL "boards/espressif/esp_mosaico/partitions.csv")
    message(FATAL_ERROR "ESP-Mosaico requires the retained Vibe Mode layout. Regenerate the esp_mosaico board configuration.")
endif()

if(NOT MOSAICO_IRIS)
    # Never replace the product bootloader with the generic IDF bootloader.
    foreach(property IN ITEMS IMAGES FLASH_FILE FLASH_ENTRY)
        get_target_property(images flash ${property})
        get_target_property(bootloader_images bootloader-flash ${property})
        list(REMOVE_ITEM images ${bootloader_images})
        set_property(TARGET flash PROPERTY ${property} "${images}")
    endforeach()

    # Web releases install the reviewed base without linking Iris into Claw.
    if("$ENV{MOSAICO_INCLUDE_VIBE}" STREQUAL "1")
        idf_build_get_property(python PYTHON)
        partition_table_get_partition_info(vibe_offset "--partition-name vibe_mode" "offset")
        partition_table_get_partition_info(vibe_size "--partition-name vibe_mode" "size")
        set(recovery_dir "${CMAKE_BINARY_DIR}/mosaico_recovery")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_LIST_DIR}/utils.lock.json" "${CMAKE_CURRENT_LIST_DIR}/mosaico.py")
        execute_process(
            COMMAND "${python}" "${CMAKE_CURRENT_LIST_DIR}/mosaico.py" prepare-recovery
                --output "${recovery_dir}" --bootloader-offset "${CONFIG_BOOTLOADER_OFFSET_IN_FLASH}"
                --table-offset "${CONFIG_PARTITION_TABLE_OFFSET}" --vibe-offset "${vibe_offset}" --vibe-size "${vibe_size}"
            COMMAND_ERROR_IS_FATAL ANY)
        esptool_py_flash_target_image(flash bootloader "${CONFIG_BOOTLOADER_OFFSET_IN_FLASH}" "${recovery_dir}/bootloader.bin")
        esptool_py_flash_target_image(flash vibe_mode "${vibe_offset}" "${recovery_dir}/vibe-mode.bin")
    endif()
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
