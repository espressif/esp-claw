set(pkg_srcs
    "src/service/claw_pkg.c"
    "src/service/pkg_api.c"
    "src/service/pkg_auth.c"
    "src/service/pkg_catalog.c"
    "src/service/pkg_install.c"
    "src/service/pkg_net.c"
    "src/service/pkg_publish.c"
    "src/service/pkg_store.c"
    "src/settings/skills_lab_settings.c"
    "src/lua/lua_module_pkg.c"
)
set(pkg_priv_requires esp_rom esp_timer)
# The Linux target has no usable TLS client; tests inject their own transport.
if(NOT IDF_TARGET STREQUAL "linux")
    list(APPEND pkg_srcs "src/service/claw_pkg_http.c")
    list(APPEND pkg_priv_requires esp_http_client mbedtls)
endif()

idf_component_register(
    SRCS ${pkg_srcs}
    INCLUDE_DIRS
        "src/service"
        "src/settings"
        "src/lua"
    REQUIRES
        claw_bundle
        claw_lua_runtime
        claw_utils
        freertos
        settings
    PRIV_REQUIRES
        cjson
        ${pkg_priv_requires}
)
