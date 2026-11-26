# Generate ownership from the same board selected by board manager.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    set(board_resources "${CMAKE_CURRENT_BINARY_DIR}/generated_board_resources.c")
    set(board_generator "${CMAKE_CURRENT_LIST_DIR}/tools/generate_board_resources.py")
    set(board_selection "${PROJECT_DIR}/components/gen_bmgr_codes/CMakeLists.txt")
    set(board_args --empty)
    set(board_inputs "${board_generator}")
    if(EXISTS "${board_selection}")
        file(STRINGS "${board_selection}" board_path_line REGEX "^message\\(STATUS \"Board Path: .+\"\\)$")
        if(NOT board_path_line)
            message(FATAL_ERROR "Board manager did not record its selected board path")
        endif()
        list(GET board_path_line 0 board_path_line)
        string(REGEX REPLACE "^message\\(STATUS \"Board Path: (.*)\"\\)$" "\\1" board_dir "${board_path_line}")
        set(board_args --board-dir "${board_dir}")
        list(APPEND board_inputs "${board_selection}" "${board_dir}/board_peripherals.yaml" "${board_dir}/board_devices.yaml")
    elseif(CONFIG_ESP_BOARD_NAME)
        message(FATAL_ERROR "Generate board manager configuration before building board resources")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${board_inputs})
    execute_process(COMMAND "${PYTHON}" "${board_generator}" ${board_args} --output "${board_resources}"
        RESULT_VARIABLE board_result ERROR_VARIABLE board_error)
    if(NOT board_result EQUAL 0)
        message(FATAL_ERROR "Board resource generation failed: ${board_error}")
    endif()
    if(board_error)
        string(STRIP "${board_error}" board_error)
        message(STATUS "${board_error}")
    endif()
endif()

idf_component_register(
    SRCS "src/claw_hw_board.c" ${board_resources}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES claw_hw_registry
    PRIV_REQUIRES esp_driver_gpio esp_driver_ledc espressif__esp_board_manager
)
