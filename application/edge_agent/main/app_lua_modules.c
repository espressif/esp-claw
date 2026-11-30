/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_lua_modules.h"
#include "app_board_lua_modules.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_module_registry.h"
#include "claw_paths.h"
#include "esp_check.h"
#include "sdkconfig.h"
#include "lua_module_agent.h"
#include "lua_module_app.h"
#include "lua_module_im.h"
#include "lua_module_router.h"
#include "lua_module_runtime.h"
#include "lua_module_scheduler.h"
#include "lua_module_skill.h"
#if CONFIG_APP_LUA_MODULE_CLI
#include "claw_version.h"
#include "esp_heap_caps.h"
#include "lua_module_cli.h"
#endif
#if CONFIG_APP_MCP_SERVER
#include "lua_module_mcp_server.h"
#endif
#if CONFIG_APP_LUA_MODULE_MCP
#include "lua_module_mcp.h"
#endif
#if CONFIG_APP_LUA_MODULE_HTTP
#include "lua_module_http.h"
#endif
#if CONFIG_APP_LUA_MODULE_WEB_SEARCH
#include "lua_module_web_search.h"
#endif
#if CONFIG_APP_LUA_MODULE_LLM_INSPECT
#include "lua_module_llm_inspect.h"
#endif
#if CONFIG_APP_LUA_MODULE_EVENT_PUBLISHER
#include "lua_module_event_publisher.h"
#endif
#if CONFIG_APP_LUA_MODULE_SYSTEM
#include "lua_module_system.h"
#endif
#if CONFIG_APP_LUA_MODULE_TIME
#include "lua_module_time.h"
#endif

#if CONFIG_APP_LUA_DRIVER_ADC
#include "lua_driver_adc.h"
#endif
#if CONFIG_APP_LUA_DRIVER_GPIO
#include "lua_driver_gpio.h"
#endif
#if CONFIG_APP_LUA_DRIVER_I2C
#include "lua_driver_i2c.h"
#endif
#if CONFIG_APP_LUA_DRIVER_MCPWM
#include "lua_driver_mcpwm.h"
#endif
#if CONFIG_APP_LUA_DRIVER_PCNT
#include "lua_driver_pcnt.h"
#endif
#if CONFIG_APP_LUA_DRIVER_RMT
#include "lua_driver_rmt.h"
#endif
#if CONFIG_APP_LUA_DRIVER_TOUCH
#include "lua_driver_touch.h"
#endif
#if CONFIG_APP_LUA_DRIVER_UART
#include "lua_driver_uart.h"
#endif
#if CONFIG_APP_LUA_DRIVER_LEDC
#include "lua_driver_ledc.h"
#endif
#if CONFIG_APP_LUA_MODULE_AUDIO && defined(CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT)
#include "lua_module_audio.h"
#endif
#if CONFIG_APP_LUA_MODULE_BOARD_MANAGER
#include "lua_module_board_manager.h"
#endif
#if CONFIG_APP_LUA_MODULE_BUTTON
#include "lua_module_button.h"
#endif
#if CONFIG_APP_LUA_MODULE_BLE
#include "lua_module_ble.h"
#endif
#if CONFIG_APP_LUA_MODULE_BLE_HID
#include "lua_module_ble_hid.h"
#endif
#if CONFIG_APP_LUA_MODULE_CAMERA && defined(CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT)
#include "lua_module_camera.h"
#endif
#if CONFIG_APP_LUA_MODULE_DISPLAY
#include "lua_module_display.h"
#endif
#if CONFIG_APP_LUA_MODULE_ENVIRONMENTAL_SENSOR
#include "lua_module_environmental_sensor.h"
#endif
#if CONFIG_APP_LUA_MODULE_HTTP_SERVER
#include "lua_module_http_server.h"
#endif
#if CONFIG_APP_LUA_MODULE_JSON
#include "lua_module_json.h"
#endif
#if CONFIG_APP_LUA_MODULE_MQTT
#include "lua_module_mqtt.h"
#endif
#if CONFIG_APP_LUA_MODULE_NET
#include "lua_module_net.h"
#endif
#if CONFIG_APP_LUA_MODULE_IMAGE
#include "lua_image.h"
#endif
#if CONFIG_APP_LUA_MODULE_THREAD
#include "lua_module_thread.h"
#endif
#if CONFIG_APP_LUA_MODULE_IMU
#include "lua_module_imu.h"
#endif
#if CONFIG_APP_LUA_MODULE_IR
#include "lua_module_ir.h"
#endif
#if CONFIG_APP_LUA_MODULE_KNOB
#include "lua_module_knob.h"
#endif
#if CONFIG_APP_LUA_MODULE_LED_STRIP
#include "lua_module_led_strip.h"
#endif
#if CONFIG_APP_LUA_MODULE_LVGL
#include "lua_module_lvgl.h"
#endif
#if CONFIG_APP_LUA_MODULE_MAGNETOMETER
#include "lua_module_magnetometer.h"
#endif
#if CONFIG_APP_LUA_MODULE_SCI
#include "lua_module_sci.h"
#endif
#if CONFIG_APP_LUA_MODULE_STORAGE
#include "app_fs.h"
#include "lua_module_storage.h"
#endif
#if CONFIG_APP_LUA_MODULE_VISION && defined(CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT)
#include "lua_module_vision.h"
#endif

static const char *TAG = "app_lua_modules";

#define APP_LUA_PATH_SIZE        128
#define APP_CLI_MAX_COMMANDS     8
#define APP_CLI_OUTPUT_BYTES     4096
#define APP_SEARCH_DEFAULT       "brave"

struct app_lua_modules_t {
#if CONFIG_APP_LUA_MODULE_HTTP
    lua_http_module_handle_t http;
#endif
#if CONFIG_APP_LUA_MODULE_WEB_SEARCH
    lua_search_module_handle_t search;
#endif
#if CONFIG_APP_LUA_MODULE_MCP
    lua_mcp_module_handle_t mcp;
#endif
#if CONFIG_APP_LUA_MODULE_LLM_INSPECT
    lua_llm_inspect_handle_t inspect;
#endif
    int unused; // Keeps the struct non-empty when no configurable module is compiled in
};

// Install context of the settings-bound modules below.
typedef struct {
    const app_lua_modules_config_t *config;
    struct app_lua_modules_t *modules;
#if CONFIG_APP_LUA_MODULE_SYSTEM
    lua_module_system_config_t system;
#endif
#if CONFIG_APP_LUA_MODULE_TIME
    lua_module_time_config_t time;
#endif
#if CONFIG_APP_LUA_MODULE_STORAGE
    lua_module_storage_config_t storage;
#endif
} install_ctx_t;

/* Stateless modules selected by this application's Kconfig */
static const claw_lua_module_desc_t *const s_modules[] = {
    &lua_module_skill_desc,
#if CONFIG_APP_LUA_DRIVER_ADC
    &lua_driver_adc_desc,
#endif
#if CONFIG_APP_LUA_DRIVER_GPIO
    &lua_driver_gpio_desc,
#endif
#if CONFIG_APP_LUA_DRIVER_I2C
    &lua_driver_i2c_desc,
#endif
#if CONFIG_APP_LUA_DRIVER_MCPWM
    &lua_driver_mcpwm_desc,
#endif
#if CONFIG_APP_LUA_DRIVER_PCNT
    &lua_driver_pcnt_desc,
#endif
#if CONFIG_APP_LUA_DRIVER_RMT
    &lua_driver_rmt_desc,
#endif
#if CONFIG_APP_LUA_DRIVER_TOUCH
    &lua_driver_touch_desc,
#endif
#if CONFIG_APP_LUA_DRIVER_UART
    &lua_driver_uart_desc,
#endif
#if CONFIG_APP_LUA_MODULE_AUDIO && defined(CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT)
    &lua_module_audio_desc,
#endif
#if CONFIG_APP_LUA_MODULE_BOARD_MANAGER
    &lua_module_board_manager_desc,
#endif
#if CONFIG_APP_LUA_MODULE_BUTTON
    &lua_module_button_desc,
#endif
#if CONFIG_APP_LUA_MODULE_BLE
    &lua_module_ble_desc,
#endif
#if CONFIG_APP_LUA_MODULE_BLE_HID
    &lua_module_ble_hid_desc,
#endif
#if CONFIG_APP_LUA_MODULE_CAMERA && defined(CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT)
    &lua_module_camera_desc,
#endif
#if CONFIG_APP_LUA_MODULE_DISPLAY
    &lua_module_display_desc,
#endif
#if CONFIG_APP_LUA_MODULE_ENVIRONMENTAL_SENSOR
    &lua_module_environmental_sensor_desc,
#endif
#if CONFIG_APP_LUA_MODULE_HTTP_SERVER
    &lua_module_http_server_desc,
#endif
#if CONFIG_APP_LUA_MODULE_JSON
    &lua_module_json_desc,
#endif
#if CONFIG_APP_LUA_MODULE_MQTT
    &lua_module_mqtt_desc,
#endif
#if CONFIG_APP_LUA_MODULE_NET
    &lua_module_net_desc,
#endif
#if CONFIG_APP_LUA_MODULE_IMAGE
    &lua_module_image_desc,
#endif
#if CONFIG_APP_LUA_MODULE_THREAD
    &lua_module_thread_desc,
#endif
#if CONFIG_APP_LUA_MODULE_IMU
    &lua_module_imu_desc,
#endif
#if CONFIG_APP_LUA_MODULE_IR
    &lua_module_ir_desc,
#endif
#if CONFIG_APP_LUA_MODULE_KNOB
    &lua_module_knob_desc,
#endif
#if CONFIG_APP_LUA_DRIVER_LEDC
    &lua_driver_ledc_desc,
#endif
#if CONFIG_APP_LUA_MODULE_LED_STRIP
    &lua_module_led_strip_desc,
#endif
#if CONFIG_APP_LUA_MODULE_LVGL
    &lua_module_lvgl_desc,
#endif
#if CONFIG_APP_LUA_MODULE_MAGNETOMETER
    &lua_module_magnetometer_desc,
#endif
#if CONFIG_APP_LUA_MODULE_SCI
    &lua_module_sci_desc,
#endif
#if CONFIG_APP_LUA_MODULE_VISION && defined(CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT)
    &lua_module_vision_desc,
#endif
};

/* Modules bound to application services or settings */

#if CONFIG_APP_LUA_MODULE_CLI
// Bounded, side-effect-free diagnostics with explicit per-call output streams.
static int cli_version(lua_cli_call_handle_t call, int argc, const char *const *argv, void *ctx)
{
    (void)argv;
    (void)ctx;
    if (argc != 1) {
        return 2;
    }
    return fprintf(lua_cli_call_output(call), "ESP-Claw %s (%s)\n", claw_get_version(), claw_get_git_version()) < 0;
}

static int cli_memory(lua_cli_call_handle_t call, int argc, const char *const *argv, void *ctx)
{
    (void)argv;
    (void)ctx;
    if (argc != 1) {
        return 2;
    }
    return fprintf(lua_cli_call_output(call), "internal_free=%zu psram_free=%zu bytes\n",
                   heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                   heap_caps_get_free_size(MALLOC_CAP_SPIRAM)) < 0;
}

static esp_err_t install_cli(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    static const lua_cli_command_t commands[] = {
        {.name = "version", .description = "Firmware version", .usage = "version", .execute = cli_version},
        {.name = "memory", .description = "Free internal and PSRAM memory", .usage = "memory", .execute = cli_memory},
    };
    const lua_cli_config_t config = {.max_commands = APP_CLI_MAX_COMMANDS, .max_output_bytes = APP_CLI_OUTPUT_BYTES};
    lua_cli_handle_t module;
    esp_err_t err = lua_module_cli_register(runtime, &config, &module);
    for (size_t i = 0; err == ESP_OK && i < sizeof(commands) / sizeof(commands[0]); ++i) {
        err = lua_cli_register_command(module, &commands[i]);
    }
    return err;
}

static const claw_lua_module_desc_t s_cli_desc = {.id = "cli", .install = install_cli};
#endif

#if CONFIG_APP_LUA_MODULE_MCP
static esp_err_t install_mcp(claw_lua_runtime_handle_t runtime, void *ctx)
{
    install_ctx_t *install = ctx;
    return lua_module_mcp_register(runtime, install->config->http->search_http_allowlist,
                                   install->config->mcp_discovery, &install->modules->mcp);
}

static const claw_lua_module_desc_t s_mcp_desc = {.id = "mcp", .install = install_mcp};
#endif

#if CONFIG_APP_LUA_MODULE_HTTP
static esp_err_t install_http(claw_lua_runtime_handle_t runtime, void *ctx)
{
    install_ctx_t *install = ctx;
    return lua_module_http_register(runtime, install->config->http->search_http_allowlist, &install->modules->http);
}

static const claw_lua_module_desc_t s_http_desc = {.id = "http", .install = install_http};
#endif

#if CONFIG_APP_LUA_MODULE_WEB_SEARCH
static lua_module_web_search_config_t search_config(const web_search_settings_t *settings)
{
    const char *provider = settings->search_provider[0] ? settings->search_provider : APP_SEARCH_DEFAULT;
    const char *key = !strcmp(provider, "bocha") ? settings->search_bocha_key :
                      !strcmp(provider, "tavily") ? settings->search_tavily_key : settings->search_brave_key;
    return (lua_module_web_search_config_t) {
        .provider = provider, .api_key = key
    };
}

static esp_err_t install_web_search(claw_lua_runtime_handle_t runtime, void *ctx)
{
    install_ctx_t *install = ctx;
    const lua_module_web_search_config_t search = search_config(install->config->search);
    return lua_module_web_search_register(runtime, &search, &install->modules->search);
}

static const claw_lua_module_desc_t s_web_search_desc = {.id = "web_search", .install = install_web_search};
#endif

static esp_err_t install_im(claw_lua_runtime_handle_t runtime, void *ctx)
{
    claw_im_host_handle_t im = ctx;
    return lua_module_im_register(runtime, claw_im_host_get_gateway(im), claw_im_host_get_session(im));
}

static const claw_lua_module_desc_t s_im_desc = {.id = "im", .install = install_im};

#if CONFIG_APP_LUA_MODULE_LLM_INSPECT
static esp_err_t parse_positive(const char *value, size_t max_value, size_t *out)
{
    *out = 0;
    if (!value || !value[0]) {
        return ESP_OK;
    }
    char *end = NULL;
    errno = 0;
    unsigned long parsed = strtoul(value, &end, 10);
    if (errno == ERANGE || !end || *end || parsed == 0 || parsed > max_value) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (size_t)parsed;
    return ESP_OK;
}

static esp_err_t inspect_config(const llm_settings_t *settings, llm_inspect_config_t *out)
{
    *out = (llm_inspect_config_t) {
        .api_key = settings->llm_api_key,
        .backend_type = settings->llm_backend_type,
        .model = settings->llm_model,
        .base_url = settings->llm_base_url,
        .auth_type = settings->llm_auth_type,
        .max_tokens_field = settings->llm_max_tokens_field,
        .supports_vision = !strcmp(settings->llm_supports_vision, "true"),
        .image_remote_url_only = !strcmp(settings->llm_image_remote_url_only, "true"),
    };
    size_t value;
    ESP_RETURN_ON_ERROR(parse_positive(settings->llm_timeout_ms, UINT32_MAX, &value), TAG, "Invalid LLM timeout");
    out->timeout_ms = (uint32_t)value;
    ESP_RETURN_ON_ERROR(parse_positive(settings->llm_max_tokens, UINT32_MAX, &value), TAG, "Invalid LLM max tokens");
    out->max_tokens = (uint32_t)value;
    return parse_positive(settings->llm_default_image_max_bytes, SIZE_MAX, &out->image_max_bytes);
}

static esp_err_t install_llm_inspect(claw_lua_runtime_handle_t runtime, void *ctx)
{
    install_ctx_t *install = ctx;
    llm_inspect_config_t config;
    ESP_RETURN_ON_ERROR(inspect_config(install->config->llm, &config), TAG, "Invalid image inspection settings");
    return lua_module_llm_inspect_register(runtime, &config, &install->modules->inspect);
}

static const claw_lua_module_desc_t s_llm_inspect_desc = {.id = "llm_inspect", .install = install_llm_inspect};
#endif

static esp_err_t add_package_paths(claw_lua_runtime_handle_t runtime)
{
    static const char *const builtin[] = {"scripts/builtin", "scripts/builtin/lib"};
    char *path = malloc(APP_LUA_PATH_SIZE);
    ESP_RETURN_ON_FALSE(path, ESP_ERR_NO_MEM, TAG, "no memory for package path");
    esp_err_t err = ESP_OK;
    for (size_t i = 0; err == ESP_OK && i < sizeof(builtin) / sizeof(builtin[0]); ++i) {
        err = claw_paths_join(CLAW_PATH_SYSTEM, builtin[i], path, APP_LUA_PATH_SIZE);
        if (err == ESP_OK) {
            err = claw_lua_runtime_add_package_path(runtime, path);
        }
    }
    free(path);
    return err;
}

static esp_err_t add_modules(claw_lua_module_registry_handle_t registry, const app_lua_modules_config_t *config,
                             install_ctx_t *install)
{
    for (size_t i = 0; i < sizeof(s_modules) / sizeof(s_modules[0]); i++) {
        ESP_RETURN_ON_ERROR(claw_lua_module_registry_add(registry, s_modules[i], NULL), TAG, "Add Lua module %s",
                            s_modules[i]->id);
    }
    size_t board_module_count = 0;
    const claw_lua_module_desc_t *const *board_modules = app_board_lua_modules_get(&board_module_count);
    for (size_t i = 0; i < board_module_count; ++i) {
        ESP_RETURN_ON_ERROR(claw_lua_module_registry_add(registry, board_modules[i], NULL), TAG,
                            "Add board Lua module %s", board_modules[i]->id);
    }
    const struct {
        const claw_lua_module_desc_t *desc;
        void *ctx;
    } bound[] = {
#if CONFIG_APP_LUA_MODULE_CLI
        {&s_cli_desc, NULL},
#endif
#if CONFIG_APP_MCP_SERVER
        {&lua_module_mcp_server_desc, config->mcp_server},
#endif
#if CONFIG_APP_LUA_MODULE_MCP
        {&s_mcp_desc, install},
#endif
#if CONFIG_APP_LUA_MODULE_LLM_INSPECT
        {&s_llm_inspect_desc, install},
#endif
        {&lua_module_app_desc, config->apps},
        {&lua_module_scheduler_desc, config->scheduler},
        {&lua_module_agent_desc, config->agent},
        {&lua_module_router_desc, config->router},
        {&s_im_desc, config->im},
#if CONFIG_APP_LUA_MODULE_HTTP
        {&s_http_desc, install},
#endif
#if CONFIG_APP_LUA_MODULE_WEB_SEARCH
        {&s_web_search_desc, install},
#endif
#if CONFIG_APP_LUA_MODULE_EVENT_PUBLISHER
        {&lua_module_event_publisher_desc, config->router},
#endif
#if CONFIG_APP_LUA_MODULE_SYSTEM
        {&lua_module_system_desc, &install->system},
#endif
#if CONFIG_APP_LUA_MODULE_TIME
        {&lua_module_time_desc, &install->time},
#endif
#if CONFIG_APP_LUA_MODULE_STORAGE
        {&lua_module_storage_desc, &install->storage},
#endif
    };
    (void)install;
    for (size_t i = 0; i < sizeof(bound) / sizeof(bound[0]); ++i) {
        ESP_RETURN_ON_ERROR(claw_lua_module_registry_add(registry, bound[i].desc, bound[i].ctx), TAG,
                            "Add Lua module %s", bound[i].desc->id);
    }
    return ESP_OK;
}

esp_err_t app_lua_modules_install(const app_lua_modules_config_t *config, app_lua_modules_handle_t *ret_handle)
{
    ESP_RETURN_ON_FALSE(config && config->runtime && config->llm && config->search && config->http && ret_handle,
                        ESP_ERR_INVALID_ARG, TAG, "invalid install arguments");
    struct app_lua_modules_t *modules = calloc(1, sizeof(*modules));
    ESP_RETURN_ON_FALSE(modules, ESP_ERR_NO_MEM, TAG, "no memory for Lua modules");
    install_ctx_t install = {
        .config = config,
        .modules = modules,
#if CONFIG_APP_LUA_MODULE_SYSTEM
        .system = {
            .restart = config->restart,
        },
#endif
#if CONFIG_APP_LUA_MODULE_TIME
        .time = {
            .time_sync = config->time_sync,
        },
#endif
#if CONFIG_APP_LUA_MODULE_STORAGE
        .storage = {
            .restart = config->restart,
            .commit_format = app_fs_request_storage_format,
        },
#endif
    };
    claw_lua_module_registry_handle_t registry = NULL;
    esp_err_t err = add_package_paths(config->runtime);
    if (err == ESP_OK) {
        err = claw_lua_module_registry_create(&registry);
    }
    if (err == ESP_OK) {
        err = add_modules(registry, config, &install);
    }
    if (err == ESP_OK) {
        err = lua_module_runtime_register(config->runtime);
    }
    if (err == ESP_OK) {
        err = claw_lua_module_registry_install(registry, config->runtime);
    }
    // Installation is synchronous; the runtime keeps no reference to the registry.
    claw_lua_module_registry_delete(registry);
    // Handles of partially installed modules belong to the runtime; keep them for its deletion.
    *ret_handle = modules;
    return err;
}

esp_err_t app_lua_modules_configure_llm(app_lua_modules_handle_t handle, const llm_settings_t *settings)
{
    ESP_RETURN_ON_FALSE(handle && settings, ESP_ERR_INVALID_ARG, TAG, "invalid LLM settings");
#if CONFIG_APP_LUA_MODULE_LLM_INSPECT
    if (handle->inspect) {
        llm_inspect_config_t config;
        ESP_RETURN_ON_ERROR(inspect_config(settings, &config), TAG, "Invalid image inspection settings");
        return lua_module_llm_inspect_configure(handle->inspect, &config);
    }
#endif
    return ESP_OK;
}

esp_err_t app_lua_modules_configure_search(app_lua_modules_handle_t handle, const web_search_settings_t *settings)
{
    ESP_RETURN_ON_FALSE(handle && settings, ESP_ERR_INVALID_ARG, TAG, "invalid search settings");
#if CONFIG_APP_LUA_MODULE_WEB_SEARCH
    if (handle->search) {
        const lua_module_web_search_config_t config = search_config(settings);
        return lua_module_web_search_configure(handle->search, &config);
    }
#endif
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t app_lua_modules_configure_http(app_lua_modules_handle_t handle, const http_settings_t *settings)
{
    ESP_RETURN_ON_FALSE(handle && settings, ESP_ERR_INVALID_ARG, TAG, "invalid HTTP settings");
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
#if CONFIG_APP_LUA_MODULE_HTTP
    if (handle->http) {
        err = lua_module_http_configure(handle->http, settings->search_http_allowlist);
    }
#endif
#if CONFIG_APP_LUA_MODULE_MCP
    if (handle->mcp && (err == ESP_OK || err == ESP_ERR_NOT_SUPPORTED)) {
        err = lua_module_mcp_configure(handle->mcp, settings->search_http_allowlist);
    }
#endif
    return err;
}

void app_lua_modules_delete(app_lua_modules_handle_t handle)
{
    free(handle);
}
