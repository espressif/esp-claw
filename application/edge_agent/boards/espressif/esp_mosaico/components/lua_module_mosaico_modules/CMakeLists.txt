idf_component_register(
    SRC_DIRS "src"
    INCLUDE_DIRS "src"
    REQUIRES
        claw_lua_runtime
        mosaico_module_mgr
    PRIV_REQUIRES
        esp-mosaico-bsp
        esp_timer
)
