set(EDGE_AGENT_PROJECT_LOG_PREFIX "[edge_agent]")
set(EDGE_AGENT_FLASH_SIZE "")
set(EDGE_AGENT_BOARD_PARTITION_FILE "")
set(EDGE_AGENT_BOARD_PARTITION_OFFSET "")
set(EDGE_AGENT_BOARD_MANAGER_DEFAULTS "${CMAKE_SOURCE_DIR}/components/gen_bmgr_codes/board_manager.defaults")
if(EXISTS "${EDGE_AGENT_BOARD_MANAGER_DEFAULTS}")
    file(STRINGS "${EDGE_AGENT_BOARD_MANAGER_DEFAULTS}" _partition_line
        REGEX "^CONFIG_PARTITION_TABLE_CUSTOM_FILENAME=\"[^\"]+\"$")
    if(_partition_line)
        list(GET _partition_line 0 _partition_line)
        string(REGEX REPLACE "^CONFIG_PARTITION_TABLE_CUSTOM_FILENAME=\"([^\"]+)\"$" "\\1"
            EDGE_AGENT_BOARD_PARTITION_FILE "${_partition_line}")
    endif()
    file(STRINGS "${EDGE_AGENT_BOARD_MANAGER_DEFAULTS}" _offset_line
        REGEX "^CONFIG_PARTITION_TABLE_OFFSET=0x[0-9a-fA-F]+$")
    if(_offset_line)
        list(GET _offset_line 0 _offset_line)
        string(REPLACE "CONFIG_PARTITION_TABLE_OFFSET=" "" EDGE_AGENT_BOARD_PARTITION_OFFSET "${_offset_line}")
    endif()
    file(STRINGS "${EDGE_AGENT_BOARD_MANAGER_DEFAULTS}" _flash_line REGEX "^CONFIG_ESPTOOLPY_FLASHSIZE_(4|8|16|32)MB=y$")
    if(_flash_line)
        list(GET _flash_line 0 _flash_line)
        string(REGEX REPLACE "^CONFIG_ESPTOOLPY_FLASHSIZE_((4|8|16|32)MB)=y$" "\\1" EDGE_AGENT_FLASH_SIZE "${_flash_line}")
    endif()
endif()

if(EDGE_AGENT_FLASH_SIZE)
    if(EDGE_AGENT_BOARD_PARTITION_FILE)
        set(EDGE_AGENT_PARTITION_FILE "${EDGE_AGENT_BOARD_PARTITION_FILE}")
    else()
        set(EDGE_AGENT_PARTITION_FILE "partitions_${EDGE_AGENT_FLASH_SIZE}.csv")
    endif()
    if(NOT EXISTS "${CMAKE_SOURCE_DIR}/${EDGE_AGENT_PARTITION_FILE}")
        message(FATAL_ERROR "Board partition table does not exist: ${EDGE_AGENT_PARTITION_FILE}")
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/sdkconfig")
        file(READ "${CMAKE_SOURCE_DIR}/sdkconfig" EDGE_AGENT_SDKCONFIG_CONTENT)
        string(REGEX REPLACE "(^|\n)CONFIG_PARTITION_TABLE_CUSTOM_FILENAME=\"[^\n]*\"" "\\1" EDGE_AGENT_SDKCONFIG_CONTENT "${EDGE_AGENT_SDKCONFIG_CONTENT}")
        string(REGEX REPLACE "(^|\n)CONFIG_PARTITION_TABLE_FILENAME=\"[^\n]*\"" "\\1" EDGE_AGENT_SDKCONFIG_CONTENT "${EDGE_AGENT_SDKCONFIG_CONTENT}")
        if(EDGE_AGENT_BOARD_PARTITION_OFFSET)
            string(REGEX REPLACE "(^|\n)CONFIG_PARTITION_TABLE_OFFSET=[^\n]*" "\\1"
                EDGE_AGENT_SDKCONFIG_CONTENT "${EDGE_AGENT_SDKCONFIG_CONTENT}")
        endif()
        file(WRITE "${CMAKE_SOURCE_DIR}/sdkconfig" "${EDGE_AGENT_SDKCONFIG_CONTENT}")
    endif()

    set(EDGE_AGENT_PARTITION_DEFAULTS "${CMAKE_BINARY_DIR}/edge_agent_partition_auto.defaults")
    file(WRITE "${EDGE_AGENT_PARTITION_DEFAULTS}"
        "# Auto-generated from flash size selection. Do not edit.\n"
        "CONFIG_PARTITION_TABLE_CUSTOM=y\n"
        "CONFIG_PARTITION_TABLE_CUSTOM_FILENAME=\"${EDGE_AGENT_PARTITION_FILE}\"\n")

    if(EDGE_AGENT_BOARD_PARTITION_OFFSET)
        file(APPEND "${EDGE_AGENT_PARTITION_DEFAULTS}"
            "CONFIG_PARTITION_TABLE_OFFSET=${EDGE_AGENT_BOARD_PARTITION_OFFSET}\n")
    endif()

    if(SDKCONFIG_DEFAULTS)
        set(SDKCONFIG_DEFAULTS "${SDKCONFIG_DEFAULTS};${EDGE_AGENT_PARTITION_DEFAULTS}")
    elseif(NOT "$ENV{SDKCONFIG_DEFAULTS}" STREQUAL "")
        set(SDKCONFIG_DEFAULTS "$ENV{SDKCONFIG_DEFAULTS};${EDGE_AGENT_PARTITION_DEFAULTS}")
    else()
        set(SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults;${EDGE_AGENT_PARTITION_DEFAULTS}")
    endif()

    message(STATUS "${EDGE_AGENT_PROJECT_LOG_PREFIX} Partition table selected: ${EDGE_AGENT_PARTITION_FILE}")
endif()
