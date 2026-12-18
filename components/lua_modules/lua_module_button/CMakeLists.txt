set(btn_srcs
    "src/button_core.c"
    "src/lua_module_button.c"
    "src/backends/backend_board.c"
)

set(btn_priv_incs
    "src"
    "src/backends"
)

set(btn_requires
    claw_lua_runtime
)

set(btn_priv_requires
    esp_timer
)

if(IDF_TARGET STREQUAL "linux")
    list(APPEND btn_srcs
        "src/linux/button_linux_shim.c"
    )
    list(APPEND btn_priv_incs
        "src/linux"
    )
else()
    list(APPEND btn_srcs
        "src/backends/backend_gpio.c"
    )
    list(APPEND btn_requires
        espressif__button
    )
    list(APPEND btn_priv_requires
        esp_driver_gpio
    )
    if(CONFIG_LUA_MODULE_BUTTON_BACKEND_ADC)
        list(APPEND btn_srcs
            "src/backends/backend_adc.c"
        )
        list(APPEND btn_priv_requires
            esp_adc
        )
    endif()
    if(CONFIG_LUA_MODULE_BUTTON_BACKEND_MATRIX)
        list(APPEND btn_srcs
            "src/backends/backend_matrix.c"
        )
    endif()
endif()

if(CONFIG_LUA_MODULE_BUTTON_ENABLE_MOCK)
    list(APPEND btn_srcs
        "src/backends/backend_mock.c"
    )
endif()

idf_component_register(
    SRCS
        ${btn_srcs}
    INCLUDE_DIRS
        "src"
    PRIV_INCLUDE_DIRS
        ${btn_priv_incs}
    REQUIRES
        ${btn_requires}
    PRIV_REQUIRES
        ${btn_priv_requires}
)

if(NOT IDF_TARGET STREQUAL "linux")
    idf_component_optional_requires(PRIVATE espressif__esp_board_manager)
endif()
