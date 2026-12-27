file(GLOB_RECURSE FONT_SRCS font/*.c)

set(painter_reqs)
# Cache maintenance is only needed for the PPA path.
if(CONFIG_SOC_PPA_SUPPORTED)
    list(APPEND painter_reqs esp_driver_ppa esp_mm)
endif()

idf_component_register(
    SRCS
        ${FONT_SRCS}
        "esp_painter.c"
    INCLUDE_DIRS
        "include"
    REQUIRES
        ${painter_reqs}
)
