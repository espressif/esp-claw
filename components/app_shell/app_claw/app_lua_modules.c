/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_lua_modules.h"
#include "app_time_sync.h"
#include "lua_module_runtime.h"
#include "lua_module_app.h"
#include "lua_module_skill.h"
#include "lua_module_scheduler.h"
#include "lua_module_agent.h"
#include "lua_module_router.h"
#include "app_event_router.h"
#include "lua_module_im.h"
#include "app_im_gateway.h"
#include "app_im_session.h"
#include "app_agent_service.h"
#include "app_scheduler.h"
#include "app_mcp.h"
#if CONFIG_APP_CLAW_LUA_MODULE_CLI
#include "app_cli_tools.h"
#endif
#if CONFIG_APP_CLAW_MCP_SERVER
#include "lua_module_mcp_server.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MCP
#include "lua_module_mcp.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_HTTP
#include "lua_module_http.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_WEB_SEARCH
#include "lua_module_web_search.h"
#endif

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#if CONFIG_APP_CLAW_LUA_MODULE_LLM_INSPECT
#include "lua_module_llm_inspect.h"
static lua_llm_inspect_handle_t s_inspect_module;
#endif
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"

/* --- lua_driver (hardware peripheral drivers) --- */
#if CONFIG_APP_CLAW_LUA_DRIVER_ADC
#include "lua_driver_adc.h"
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_GPIO
#include "lua_driver_gpio.h"
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_I2C
#include "lua_driver_i2c.h"
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_MCPWM
#include "lua_driver_mcpwm.h"
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_PCNT
#include "lua_driver_pcnt.h"
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_RMT
#include "lua_driver_rmt.h"
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_TOUCH
#include "lua_driver_touch.h"
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_UART
#include "lua_driver_uart.h"
#endif

/* --- lua_module (higher-level modules) --- */
#if CONFIG_APP_CLAW_LUA_MODULE_AUDIO && defined(CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT)
#include "lua_module_audio.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_BOARD_MANAGER
#include "lua_module_board_manager.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_BUTTON
#include "lua_module_button.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_BLE
#include "lua_module_ble.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_BLE_HID
#include "lua_module_ble_hid.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_CAMERA && defined(CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT)
#include "lua_module_camera.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_DELAY
#include "lua_module_delay.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_DISPLAY
#include "lua_module_display.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_ENVIRONMENTAL_SENSOR
#include "lua_module_environmental_sensor.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_EVENT_PUBLISHER
#include "lua_module_event_publisher.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_HTTP_SERVER
#include "lua_module_http_server.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_JSON
#include "lua_module_json.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MQTT
#include "lua_module_mqtt.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_IMAGE
#include "lua_image.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_THREAD
#include "lua_module_thread.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_IMU
#include "lua_module_imu.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_IR
#include "lua_module_ir.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_KNOB
#include "lua_module_knob.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_LCD
#include "lua_module_lcd.h"
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_LEDC
#include "lua_driver_ledc.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_LED_STRIP
#include "lua_module_led_strip.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_LVGL
#include "lua_module_lvgl.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MAGNETOMETER
#include "lua_module_magnetometer.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_SCI
#include "lua_module_sci.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_STORAGE
#include "lua_module_storage.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_SYSTEM
#include "lua_module_system.h"
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_VISION && defined(CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT)
#include "lua_module_vision.h"
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_HTTP
static lua_http_module_handle_t s_http_module;
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_WEB_SEARCH
static lua_search_module_handle_t s_search_module;
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MCP
static lua_mcp_module_handle_t s_mcp_module;
#endif
static const char *TAG = "app_lua_modules";

#define APP_LUA_EXTERNAL_MODULE_INITIAL_CAPACITY 4

typedef struct {
    const char *module_id;
    const char *display_name;
    app_lua_module_register_fn reg;
} app_lua_module_entry_t;

static app_lua_module_external_t *s_external_modules;
static size_t s_external_module_count;
static size_t s_external_module_capacity;
static app_lua_module_info_t *s_module_infos;
static size_t s_module_info_capacity;

static bool app_lua_modules_config_empty(const char *value)
{
    size_t i;

    if (!value) {
        return true;
    }

    for (i = 0; value[i]; i++) {
        if (!isspace((unsigned char)value[i])) {
            return false;
        }
    }

    return true;
}

static char *app_lua_trim_token(char *token)
{
    char *end;

    if (!token) {
        return NULL;
    }

    while (*token && isspace((unsigned char)*token)) {
        token++;
    }

    end = token + strlen(token);
    while (end > token && isspace((unsigned char)end[-1])) {
        end--;
    }
    *end = '\0';
    return token;
}

static int app_lua_find_entry(const app_lua_module_entry_t *entries,
                              size_t count,
                              const char *module_id)
{
    size_t i;

    if (!entries || !module_id || !module_id[0]) {
        return -1;
    }

    for (i = 0; i < count; i++) {
        if (entries[i].module_id && strcmp(entries[i].module_id, module_id) == 0) {
            return (int)i;
        }
    }

    return -1;
}

static int app_lua_find_external_module(const char *module_id)
{
    size_t i;

    if (!module_id || !module_id[0]) {
        return -1;
    }

    for (i = 0; i < s_external_module_count; i++) {
        if (s_external_modules[i].module_id &&
                strcmp(s_external_modules[i].module_id, module_id) == 0) {
            return (int)i;
        }
    }

    return -1;
}

static esp_err_t app_lua_reserve_external_modules(size_t required_count)
{
    app_lua_module_external_t *new_modules = NULL;
    size_t new_capacity = s_external_module_capacity;

    if (required_count <= s_external_module_capacity) {
        return ESP_OK;
    }

    if (new_capacity == 0) {
        new_capacity = APP_LUA_EXTERNAL_MODULE_INITIAL_CAPACITY;
    }
    while (new_capacity < required_count) {
        new_capacity *= 2;
    }

    new_modules = realloc(s_external_modules, new_capacity * sizeof(new_modules[0]));
    if (!new_modules) {
        return ESP_ERR_NO_MEM;
    }

    s_external_modules = new_modules;
    s_external_module_capacity = new_capacity;
    return ESP_OK;
}

static esp_err_t app_lua_reserve_module_infos(size_t required_count)
{
    app_lua_module_info_t *new_infos = NULL;

    if (required_count <= s_module_info_capacity) {
        return ESP_OK;
    }

    new_infos = realloc(s_module_infos, required_count * sizeof(new_infos[0]));
    if (!new_infos) {
        return ESP_ERR_NO_MEM;
    }

    s_module_infos = new_infos;
    s_module_info_capacity = required_count;
    return ESP_OK;
}

static esp_err_t app_lua_build_module_map(const char *configured_modules,
                                          const app_lua_module_entry_t *entries,
                                          size_t entry_count,
                                          bool *selected_map)
{
    char *modules_copy = NULL;
    char *saveptr = NULL;
    char *token = NULL;
    size_t i;

    if (!entries || !selected_map) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(selected_map, 0, entry_count * sizeof(selected_map[0]));

    if (app_lua_modules_config_empty(configured_modules)) {
        for (i = 0; i < entry_count; i++) {
            selected_map[i] = true;
        }
        return ESP_OK;
    }

    modules_copy = malloc(strlen(configured_modules) + 1);
    if (!modules_copy) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(modules_copy, configured_modules, strlen(configured_modules) + 1);

    for (token = strtok_r(modules_copy, ",", &saveptr);
            token;
            token = strtok_r(NULL, ",", &saveptr)) {
        char *trimmed = app_lua_trim_token(token);
        int index;

        if (!trimmed || !trimmed[0]) {
            continue;
        }

        if (strcmp(trimmed, "__none__") == 0 || strcmp(trimmed, "none") == 0) {
            continue;
        }

        index = app_lua_find_entry(entries, entry_count, trimmed);
        if (index < 0) {
            ESP_LOGW(TAG, "Ignoring unknown or unavailable Lua module: %s", trimmed);
            continue;
        }

        selected_map[index] = true;
    }

    free(modules_copy);
    return ESP_OK;
}

#if CONFIG_APP_CLAW_LUA_MODULE_CLI
static esp_err_t app_lua_register_cli(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *root)
{
    (void)config; (void)root;
    return app_cli_tools_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_MCP_SERVER
static esp_err_t app_lua_register_mcp_server(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *root)
{
    (void)config; (void)root;
    return lua_module_mcp_server_register(runtime, app_mcp_server_ref_get());
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_MCP
static esp_err_t app_lua_register_mcp(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *root)
{
    (void)root;
    return lua_module_mcp_register(runtime, config->http.search_http_allowlist, app_mcp_discovery_get(), &s_mcp_module);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_HTTP
static esp_err_t app_lua_register_http(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *root)
{
    (void)root;
    return lua_module_http_register(runtime, config->http.search_http_allowlist, &s_http_module);
}
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_WEB_SEARCH
static esp_err_t app_lua_register_web_search(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *root)
{
    (void)root;
    const char *provider = config->search.search_provider[0] ? config->search.search_provider : "brave";
    const char *key = !strcmp(provider, "bocha") ? config->search.search_bocha_key :
                      !strcmp(provider, "tavily") ? config->search.search_tavily_key : config->search.search_brave_key;
    const lua_module_web_search_config_t search = {.provider = provider, .api_key = key ? key : ""};
    return lua_module_web_search_register(runtime, &search, &s_search_module);
}
#endif

static esp_err_t app_lua_register_app(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *root)
{
    (void)config; (void)root;
    return lua_module_app_register(runtime, app_claw_app_service_get());
}

static esp_err_t app_lua_register_router(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *root)
{
    (void)config; (void)root;
    return lua_module_router_register(runtime, app_event_router_get());
}

static esp_err_t app_lua_register_agent(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *root)
{
    (void)config; (void)root;
    return lua_module_agent_register(runtime, app_agent_service_get());
}

static esp_err_t app_lua_register_im(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *root)
{
    (void)config; (void)root;
    return lua_module_im_register(runtime, app_im_gateway_get(), app_im_session_get());
}

static esp_err_t app_lua_register_scheduler(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *root)
{
    (void)config; (void)root;
    return lua_module_scheduler_register(runtime, app_scheduler_ref_get());
}

static esp_err_t app_lua_register_skill(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *root)
{
    (void)config; (void)root;
    return lua_module_skill_register(runtime);
}

#if CONFIG_APP_CLAW_LUA_MODULE_LLM_INSPECT
static esp_err_t app_lua_parse_positive_number(const char *value,
                                               size_t max_value,
                                               size_t *out_value)
{
    char *end = NULL;
    unsigned long parsed;

    if (!out_value) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_value = 0;
    if (!value || !value[0]) {
        return ESP_OK;
    }

    errno = 0;
    parsed = strtoul(value, &end, 10);
    if (errno == ERANGE || !end || *end != '\0' ||
            parsed == 0 || parsed > max_value) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_value = (size_t)parsed;
    return ESP_OK;
}

static esp_err_t app_lua_prepare_llm_inspect(const app_llm_settings_t *config,
                                             bool initial, claw_lua_runtime_handle_t runtime)
{
    llm_inspect_config_t inspect_config = {
        .api_key = config->llm_api_key,
        .backend_type = config->llm_backend_type,
        .model = config->llm_model,
        .base_url = config->llm_base_url,
        .auth_type = config->llm_auth_type,
        .max_tokens_field = config->llm_max_tokens_field,
        .supports_vision = strcmp(config->llm_supports_vision, "true") == 0,
        .image_remote_url_only = strcmp(config->llm_image_remote_url_only, "true") == 0,
    };
    size_t parsed_value = 0;

    ESP_RETURN_ON_ERROR(app_lua_parse_positive_number(config->llm_timeout_ms,
                                                      UINT32_MAX,
                                                      &parsed_value),
                        TAG, "Invalid LLM timeout for image inspection");
    inspect_config.timeout_ms = (uint32_t)parsed_value;
    ESP_RETURN_ON_ERROR(app_lua_parse_positive_number(config->llm_max_tokens,
                                                      UINT32_MAX,
                                                      &parsed_value),
                        TAG, "Invalid LLM max tokens for image inspection");
    inspect_config.max_tokens = (uint32_t)parsed_value;
    ESP_RETURN_ON_ERROR(app_lua_parse_positive_number(config->llm_default_image_max_bytes,
                                                      SIZE_MAX,
                                                      &inspect_config.image_max_bytes),
                        TAG, "Invalid image size limit for image inspection");

    return initial ? lua_module_llm_inspect_register(runtime, &inspect_config, &s_inspect_module) :
                     lua_module_llm_inspect_configure(s_inspect_module, &inspect_config);
}

static esp_err_t app_lua_register_llm_inspect(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *root)
{
    (void)root;
    return app_lua_prepare_llm_inspect(&config->llm, true, runtime);
}
#endif


esp_err_t app_lua_modules_configure_llm(const app_llm_settings_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
#if CONFIG_APP_CLAW_LUA_MODULE_LLM_INSPECT
    if (s_inspect_module) return app_lua_prepare_llm_inspect(config, false, NULL);
#endif
    return ESP_OK;
}
esp_err_t app_lua_modules_configure_search(const web_search_settings_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
#if CONFIG_APP_CLAW_LUA_MODULE_WEB_SEARCH
    if (!s_search_module) return ESP_ERR_NOT_SUPPORTED;
    const char *key = !strcmp(config->search_provider, "bocha") ? config->search_bocha_key :
        !strcmp(config->search_provider, "tavily") ? config->search_tavily_key : config->search_brave_key;
    const lua_module_web_search_config_t value = {.provider = config->search_provider, .api_key = key};
    return lua_module_web_search_configure(s_search_module, &value);
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}
esp_err_t app_lua_modules_configure_http(const http_settings_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
#if CONFIG_APP_CLAW_LUA_MODULE_HTTP
    if (s_http_module) err = lua_module_http_configure(s_http_module, config->search_http_allowlist);
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MCP
    if (s_mcp_module) err = lua_module_mcp_configure(s_mcp_module, config->search_http_allowlist);
#endif
    return err;
}

/* --- lua_driver register wrappers --- */

#if CONFIG_APP_CLAW_LUA_DRIVER_ADC
static esp_err_t app_lua_register_adc(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_driver_adc_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_DRIVER_GPIO
static esp_err_t app_lua_register_gpio(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_driver_gpio_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_DRIVER_I2C
static esp_err_t app_lua_register_i2c(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_driver_i2c_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_DRIVER_MCPWM
static esp_err_t app_lua_register_mcpwm(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_driver_mcpwm_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_DRIVER_PCNT
static esp_err_t app_lua_register_pcnt(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_driver_pcnt_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_DRIVER_RMT
static esp_err_t app_lua_register_rmt(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_driver_rmt_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_DRIVER_TOUCH
static esp_err_t app_lua_register_touch(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_driver_touch_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_DRIVER_UART
static esp_err_t app_lua_register_uart(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_driver_uart_register(runtime);
}
#endif

/* --- lua_module register wrappers --- */

#if CONFIG_APP_CLAW_LUA_MODULE_AUDIO && defined(CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT)
static esp_err_t app_lua_register_audio(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_audio_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_BOARD_MANAGER
static esp_err_t app_lua_register_board_manager(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_board_manager_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_BUTTON
static esp_err_t app_lua_register_button(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_button_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_BLE
static esp_err_t app_lua_register_ble(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_ble_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_BLE_HID
static esp_err_t app_lua_register_ble_hid(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_ble_hid_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_CAMERA && defined(CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT)
static esp_err_t app_lua_register_camera(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_camera_register(runtime);
}
#endif


#if CONFIG_APP_CLAW_LUA_MODULE_DELAY
static esp_err_t app_lua_register_delay(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_delay_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_DISPLAY
static esp_err_t app_lua_register_display(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_display_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_ENVIRONMENTAL_SENSOR
static esp_err_t app_lua_register_environmental_sensor(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_environmental_sensor_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_EVENT_PUBLISHER
static esp_err_t app_lua_register_event_publisher(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_event_publisher_register(runtime, app_event_router_get());
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_HTTP_SERVER
static esp_err_t app_lua_register_http_server(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_http_server_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_JSON
static esp_err_t app_lua_register_json(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_json_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_MQTT
static esp_err_t app_lua_register_mqtt(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_mqtt_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_IMAGE
static esp_err_t app_lua_register_image(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_image_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_THREAD
static esp_err_t app_lua_register_thread(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_thread_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_IMU
static esp_err_t app_lua_register_imu(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_imu_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_IR
static esp_err_t app_lua_register_ir(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_ir_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_KNOB
static esp_err_t app_lua_register_knob(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_knob_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_LCD
static esp_err_t app_lua_register_lcd(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_lcd_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_DRIVER_LEDC
static esp_err_t app_lua_register_ledc(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_driver_ledc_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_LED_STRIP
static esp_err_t app_lua_register_led_strip(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_led_strip_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_LVGL
static esp_err_t app_lua_register_lvgl(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    return lua_module_lvgl_register_with_data_root(runtime, fatfs_base_path);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_MAGNETOMETER
static esp_err_t app_lua_register_magnetometer(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_magnetometer_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_SCI
static esp_err_t app_lua_register_sci(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_sci_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_STORAGE
static esp_err_t app_lua_register_storage(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_storage_register(runtime);
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_SYSTEM
static esp_err_t app_lua_register_system(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_system_register_with_time_sync(runtime, app_time_sync_ref_get());
}
#endif

#if CONFIG_APP_CLAW_LUA_MODULE_VISION && defined(CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT)
static esp_err_t app_lua_register_vision(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    (void)config;
    (void)fatfs_base_path;
    return lua_module_vision_register(runtime);
}
#endif

static const app_lua_module_entry_t s_lua_module_entries[] = {
#if CONFIG_APP_CLAW_LUA_MODULE_CLI
    { "cli", "CLI", app_lua_register_cli },
#endif
#if CONFIG_APP_CLAW_MCP_SERVER
    { "mcp_server", "MCP Server", app_lua_register_mcp_server },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MCP
    { "mcp", "MCP Client", app_lua_register_mcp },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_LLM_INSPECT
    { "llm_inspect", "Image Inspection", app_lua_register_llm_inspect },
#endif
    { "scheduler", "Scheduler", app_lua_register_scheduler },
    { "agent", "Agent sessions", app_lua_register_agent },
    { "router", "Event rules", app_lua_register_router },
    { "im", "IM messages and sessions", app_lua_register_im },
    { "skill", "Skill Management", app_lua_register_skill },
    { "app", "App Management", app_lua_register_app },
#if CONFIG_APP_CLAW_LUA_MODULE_HTTP
    { "http", "HTTP", app_lua_register_http },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_WEB_SEARCH
    { "web_search", "Web Search", app_lua_register_web_search },
#endif
    /* --- lua_driver (hardware peripheral drivers) --- */
#if CONFIG_APP_CLAW_LUA_DRIVER_ADC
    { "adc", "ADC", app_lua_register_adc },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_GPIO
    { "gpio", "GPIO", app_lua_register_gpio },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_I2C
    { "i2c", "I2C", app_lua_register_i2c },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_MCPWM
    { "mcpwm", "MCPWM", app_lua_register_mcpwm },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_PCNT
    { "pcnt", "PCNT", app_lua_register_pcnt },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_RMT
    { "rmt", "RMT", app_lua_register_rmt },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_TOUCH
    { "touch", "Touch", app_lua_register_touch },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_UART
    { "uart", "UART", app_lua_register_uart },
#endif
    /* --- lua_module (higher-level modules) --- */
#if CONFIG_APP_CLAW_LUA_MODULE_AUDIO && defined(CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT)
    { "audio", "Audio", app_lua_register_audio },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_BOARD_MANAGER
    { "board_manager", "Board Manager", app_lua_register_board_manager },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_BUTTON
    { "button", "Button", app_lua_register_button },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_BLE
    { "ble", "BLE", app_lua_register_ble },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_BLE_HID
    { "ble_hid", "BLE HID", app_lua_register_ble_hid },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_CAMERA && defined(CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT)
    { "camera", "Camera", app_lua_register_camera },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_DELAY
    { "delay", "Delay", app_lua_register_delay },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_DISPLAY
    { "display", "Display", app_lua_register_display },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_ENVIRONMENTAL_SENSOR
    { "environmental_sensor", "Environmental Sensor", app_lua_register_environmental_sensor },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_EVENT_PUBLISHER
    { "event_publisher", "Event Publisher", app_lua_register_event_publisher },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_HTTP_SERVER
    { "http_server", "HTTP Server", app_lua_register_http_server },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_JSON
    { "json", "JSON", app_lua_register_json },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MQTT
    { "mqtt", "MQTT", app_lua_register_mqtt },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_IMAGE
    { "image", "Image", app_lua_register_image },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_THREAD
    { "thread", "Thread", app_lua_register_thread },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_IMU
    { "imu", "IMU", app_lua_register_imu },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_IR
    { "ir", "IR", app_lua_register_ir },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_KNOB
    { "knob", "Knob", app_lua_register_knob },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_LCD
    { "lcd", "LCD", app_lua_register_lcd },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_LEDC
    { "ledc", "LEDC", app_lua_register_ledc },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_LED_STRIP
    { "led_strip", "LED Strip", app_lua_register_led_strip },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_LVGL
    { "lvgl", "LVGL", app_lua_register_lvgl },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MAGNETOMETER
    { "magnetometer", "Magnetometer", app_lua_register_magnetometer },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_SCI
    { "sci", "DFRobot SCI", app_lua_register_sci },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_STORAGE
    { "storage", "Storage", app_lua_register_storage },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_SYSTEM
    { "system", "System", app_lua_register_system },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_VISION && defined(CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT)
    { "vision", "Vision", app_lua_register_vision },
#endif
};

static const app_lua_module_info_t s_lua_module_infos[] = {
#if CONFIG_APP_CLAW_LUA_MODULE_CLI
    { "cli", "CLI" },
#endif
#if CONFIG_APP_CLAW_MCP_SERVER
    { "mcp_server", "MCP Server" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MCP
    { "mcp", "MCP Client" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_LLM_INSPECT
    { "llm_inspect", "Image Inspection" },
#endif
    { "scheduler", "Scheduler" },
    { "agent", "Agent sessions" },
    { "router", "Event rules" },
    { "im", "IM messages and sessions" },
    { "skill", "Skill Management" },
    { "app", "App Management" },
#if CONFIG_APP_CLAW_LUA_MODULE_HTTP
    { "http", "HTTP" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_WEB_SEARCH
    { "web_search", "Web Search" },
#endif
    /* --- lua_driver (hardware peripheral drivers) --- */
#if CONFIG_APP_CLAW_LUA_DRIVER_ADC
    { "adc", "ADC" },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_GPIO
    { "gpio", "GPIO" },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_I2C
    { "i2c", "I2C" },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_MCPWM
    { "mcpwm", "MCPWM" },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_PCNT
    { "pcnt", "PCNT" },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_RMT
    { "rmt", "RMT" },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_TOUCH
    { "touch", "Touch" },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_UART
    { "uart", "UART" },
#endif
    /* --- lua_module (higher-level modules) --- */
#if CONFIG_APP_CLAW_LUA_MODULE_AUDIO && defined(CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT)
    { "audio", "Audio" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_BOARD_MANAGER
    { "board_manager", "Board Manager" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_BUTTON
    { "button", "Button" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_BLE
    { "ble", "BLE" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_BLE_HID
    { "ble_hid", "BLE HID" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_CAMERA && defined(CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT)
    { "camera", "Camera" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_DELAY
    { "delay", "Delay" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_DISPLAY
    { "display", "Display" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_ENVIRONMENTAL_SENSOR
    { "environmental_sensor", "Environmental Sensor" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_EVENT_PUBLISHER
    { "event_publisher", "Event Publisher" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_HTTP_SERVER
    { "http_server", "HTTP Server" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_JSON
    { "json", "JSON" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MQTT
    { "mqtt", "MQTT" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_IMAGE
    { "image", "Image" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_THREAD
    { "thread", "Thread" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_IMU
    { "imu", "IMU" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_IR
    { "ir", "IR" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_KNOB
    { "knob", "Knob" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_LCD
    { "lcd", "LCD" },
#endif
#if CONFIG_APP_CLAW_LUA_DRIVER_LEDC
    { "ledc", "LEDC" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_LED_STRIP
    { "led_strip", "LED Strip" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_LVGL
    { "lvgl", "LVGL" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MAGNETOMETER
    { "magnetometer", "Magnetometer" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_SCI
    { "sci", "DFRobot SCI" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_STORAGE
    { "storage", "Storage" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_SYSTEM
    { "system", "System" },
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_VISION && defined(CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT)
    { "vision", "Vision" },
#endif
};

esp_err_t app_lua_modules_register_external(const app_lua_module_external_t *module)
{
    app_lua_module_external_t *slot = NULL;

    if (!module || !module->module_id || !module->module_id[0] || !module->reg) {
        return ESP_ERR_INVALID_ARG;
    }
    if (app_lua_find_entry(s_lua_module_entries,
                           sizeof(s_lua_module_entries) / sizeof(s_lua_module_entries[0]),
                           module->module_id) >= 0 ||
            app_lua_find_external_module(module->module_id) >= 0) {
        ESP_LOGW(TAG, "Lua module already registered: %s", module->module_id);
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_ERROR(app_lua_reserve_external_modules(s_external_module_count + 1),
                        TAG, "Failed to grow external Lua module registry");

    slot = &s_external_modules[s_external_module_count++];
    *slot = *module;
    if (!slot->display_name) {
        slot->display_name = slot->module_id;
    }
    return ESP_OK;
}

esp_err_t app_lua_modules_register(claw_lua_runtime_handle_t runtime, const app_claw_config_t *config, const char *fatfs_base_path)
{
    const size_t builtin_entry_count = sizeof(s_lua_module_entries) / sizeof(s_lua_module_entries[0]);
    const size_t entry_count = builtin_entry_count + s_external_module_count;
    app_lua_module_entry_t *entries = NULL;
    bool *selected_map = NULL;
    esp_err_t err = ESP_OK;
    size_t i;

    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(lua_module_runtime_register(runtime), TAG, "Register runtime module");

    entries = calloc(entry_count > 0 ? entry_count : 1, sizeof(entries[0]));
    selected_map = calloc(entry_count > 0 ? entry_count : 1, sizeof(selected_map[0]));
    if (!entries || !selected_map) {
        free(entries);
        free(selected_map);
        return ESP_ERR_NO_MEM;
    }

    memcpy(entries, s_lua_module_entries, builtin_entry_count * sizeof(entries[0]));
    for (i = 0; i < s_external_module_count; i++) {
        entries[builtin_entry_count + i] = (app_lua_module_entry_t) {
            .module_id = s_external_modules[i].module_id,
            .display_name = s_external_modules[i].display_name,
            .reg = s_external_modules[i].reg,
        };
    }

    err = app_lua_build_module_map(config->lua.enabled_lua_modules,
                                   entries,
                                   entry_count,
                                   selected_map);
    if (err != ESP_OK) {
        free(entries);
        free(selected_map);
        return err;
    }

    for (i = 0; i < entry_count; i++) {
        if (!selected_map[i]) {
            ESP_LOGI(TAG, "Skipping Lua module at init: %s", entries[i].module_id);
            continue;
        }

        err = entries[i].reg(runtime, config, fatfs_base_path);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to register Lua module %s: %s",
                     entries[i].module_id,
                     esp_err_to_name(err));
            free(entries);
            free(selected_map);
            return err;
        }
    }

    free(entries);
    free(selected_map);
    return ESP_OK;
}

esp_err_t app_lua_modules_get_compiled_modules(const app_lua_module_info_t **modules,
                                               size_t *count)
{
    const size_t builtin_count = sizeof(s_lua_module_infos) / sizeof(s_lua_module_infos[0]);
    const size_t total_count = builtin_count + s_external_module_count;
    size_t i;

    if (!modules || !count) {
        return ESP_ERR_INVALID_ARG;
    }

    if (s_external_module_count == 0) {
        *modules = s_lua_module_infos;
        *count = builtin_count;
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(app_lua_reserve_module_infos(total_count > 0 ? total_count : 1),
                        TAG, "Failed to grow Lua module info cache");

    memcpy(s_module_infos, s_lua_module_infos, builtin_count * sizeof(s_module_infos[0]));
    for (i = 0; i < s_external_module_count; i++) {
        s_module_infos[builtin_count + i] = (app_lua_module_info_t) {
            .module_id = s_external_modules[i].module_id,
            .display_name = s_external_modules[i].display_name,
        };
    }

    *modules = s_module_infos;
    *count = total_count;
    return ESP_OK;
}

bool app_lua_modules_config_available(const char *component)
{
    if (!component) return false;
    if (!strcmp(component, "web_search")) {
#if CONFIG_APP_CLAW_LUA_MODULE_WEB_SEARCH
        return s_search_module != NULL;
#else
        return false;
#endif
    }
    if (!strcmp(component, "http_policy")) {
#if CONFIG_APP_CLAW_LUA_MODULE_HTTP
        if (s_http_module) return true;
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_MCP
        if (s_mcp_module) return true;
#endif
        return false;
    }
    return true;
}
