if(IDF_TARGET STREQUAL "linux")
    set(platform_dirs "linux")
else()
    set(platform_dirs "")
endif()

idf_component_register(
    SRC_DIRS
        "src"
        ${platform_dirs}
    INCLUDE_DIRS
        "src"
        ${platform_dirs}
    REQUIRES
        claw_lua_runtime
        esp_timer
        freertos
        heap
        lua_module_image
)
