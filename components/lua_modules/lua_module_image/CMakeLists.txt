if(IDF_TARGET STREQUAL "linux")
    # espressif/esp_new_jpeg ships chip libraries only; on linux every codec call fails, so JPEG cases stay chip-only.
    set(platform_dirs "linux")
    set(jpeg_requires "")
else()
    set(platform_dirs "")
    set(jpeg_requires esp_new_jpeg)
endif()

idf_component_register(
    SRC_DIRS
        "src"
        ${platform_dirs}
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "src"
        ${platform_dirs}
    REQUIRES
        claw_lua_runtime
    PRIV_REQUIRES
        claw_utils
        ${jpeg_requires}
        heap
        esp_driver_ppa
)
