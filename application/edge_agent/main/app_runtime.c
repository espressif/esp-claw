/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_runtime.h"

#include <stddef.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "app_bridges.h"
#include "app_cli.h"
#include "app_lua_modules.h"
#include "app_pkg.h"
#include "app_registry.h"
#include "app_ui.h"
#include "audio_hub.h"
#include "audio_settings.h"
#include "claw_agent.h"
#include "claw_app_service.h"
#include "claw_lifecycle.h"
#include "claw_mcp_service.h"
#include "claw_paths.h"
#include "claw_time_sync_service.h"
#include "display_service.h"
#include "display_settings.h"
#include "esp_board_manager.h"
#include "esp_board_manager_includes.h"
#include "esp_check.h"
#include "esp_log.h"
#include "feishu_settings.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mcp_server_settings.h"
#include "qq_settings.h"
#include "scheduler_settings.h"
#include "sdkconfig.h"
#include "skills_lab_settings.h"
#if CONFIG_APP_LUA_MODULE_AUDIO
#include "lua_module_audio.h"
#endif
#include "telegram_settings.h"
#include "time_sync_settings.h"
#include "wechat_settings.h"
#if CONFIG_APP_SYSTEM_UI_ENABLE
#include "system_ui.h"
#endif

#define APP_PATH_LEN               64
#define APP_FILE_PATH_LEN          96
#define APP_START_CLEANUP_MS       15000
#define APP_REMOVE_STOP_POLL_COUNT 10
#define APP_REMOVE_STOP_POLL_MS    50
#define APP_STARTUP_EVENT_SOURCE   "app"      // Wire value matched by deployed router rules
#define APP_STARTUP_EVENT_TYPE     "startup"
#define APP_STARTUP_EVENT_KEY      "boot_completed"
#define APP_STARTUP_EVENT_PAYLOAD  "{\"phase\":\"boot_completed\"}"
#define APP_LUA_COMMAND_MODULE     "sh"       // lua_module_runtime's shell, backing os.execute and io.popen
// The event deadline also bounds run_script actions, so it must cover the 30 s script limit plus queueing.
#define APP_ROUTER_EVENT_TIMEOUT_MS 35000

static const char *TAG = "app_runtime";

// Storage layout resolved from the logical roots in claw_paths; every service receives its paths explicitly.
typedef struct {
    char agent_root_dir[APP_PATH_LEN];
    char skills_root_dir[APP_PATH_LEN];
    char system_skills_root_dir[APP_PATH_LEN];
    char apps_root_dir[APP_PATH_LEN];
    char system_apps_root_dir[APP_PATH_LEN];
    char im_attachment_root[APP_PATH_LEN];
    char lua_results_dir[APP_PATH_LEN];
    char pkg_data_dir[APP_PATH_LEN];
    char pkg_cache_dir[APP_PATH_LEN];
    char im_catalog_path[APP_FILE_PATH_LEN];
    char router_rules_path[APP_FILE_PATH_LEN];
    char router_recovery_path[APP_FILE_PATH_LEN];
    char scheduler_path[APP_FILE_PATH_LEN];
} app_storage_paths_t;

// Read once during startup; each component owns its live copy afterwards.
typedef struct {
    llm_settings_t llm;
    image_gen_settings_t image_gen;
    telegram_settings_t telegram;
    qq_settings_t qq;
    feishu_settings_t feishu;
    wechat_settings_t wechat;
    web_search_settings_t search;
    http_settings_t http;
    scheduler_settings_t scheduler;
    time_sync_settings_t time_sync;
    mcp_server_settings_t mcp_server;
    skills_lab_settings_t skills_lab;
    audio_settings_t audio;
    display_settings_t display;
} app_startup_settings_t;

struct app_runtime_t {
    claw_lifecycle_handle_t lifecycle;
    app_config_handle_t settings;
    claw_hw_registry_handle_t hardware;
    claw_restart_handle_t restart;
    bool agent_initialized, audio_owned, apps_initialized, wifi_events;
    struct audio_service *audio_service;
    app_storage_paths_t paths;
    app_bridges_t core; // Callback context of the Agent, router, IM and scheduler bridges
    claw_lua_runtime_handle_t lua;
    claw_app_service_handle_t apps; // Shared App lifecycle of the Launcher, Lua app module and MCP
    claw_time_sync_service_handle_t time_sync;
    claw_mcp_service_handle_t mcp;
    mcp_mdns_handle_t mcp_discovery;
    app_pkg_handle_t pkg;
    app_lua_modules_handle_t modules;
#if CONFIG_LLM_TRIAL_ENABLE
    const claw_llm_trial_provider_t *trial;
#endif
    app_cli_handle_t cli;
    http_server_runtime_t http; // Filled before admission opens
};

static esp_err_t drain(void *ctx, int64_t deadline_us);

/* --- Startup helpers --- */

#define APP_PATH(root, subpath, field)                                                                                 \
    {root, subpath, offsetof(app_storage_paths_t, field), sizeof(((app_storage_paths_t *)0)->field)}

static esp_err_t build_storage_paths(app_storage_paths_t *paths)
{
    static const struct {
        claw_path_root_t root;
        const char *subpath;
        size_t offset;
        size_t size;
    } layout[] = {
        APP_PATH(CLAW_PATH_DATA, "agent", agent_root_dir),
        APP_PATH(CLAW_PATH_DATA, "skills", skills_root_dir),
        APP_PATH(CLAW_PATH_DATA, "apps", apps_root_dir),
        APP_PATH(CLAW_PATH_SYSTEM, "skills", system_skills_root_dir),
        APP_PATH(CLAW_PATH_SYSTEM, "apps", system_apps_root_dir),
        APP_PATH(CLAW_PATH_DATA, "inbox", im_attachment_root),
        APP_PATH(CLAW_PATH_DATA, "lua_results", lua_results_dir),
        APP_PATH(CLAW_PATH_DATA, "pkg", pkg_data_dir),
        APP_PATH(CLAW_PATH_DATA, "cache/pkg", pkg_cache_dir),
        APP_PATH(CLAW_PATH_DATA, "agent/ui_sessions.json", im_catalog_path),
        APP_PATH(CLAW_PATH_DATA, "router_rules/router_rules.json", router_rules_path),
        APP_PATH(CLAW_PATH_SYSTEM, ".recovery/router_rules/router_rules.json", router_recovery_path),
        APP_PATH(CLAW_PATH_DATA, "scheduler/schedules.json", scheduler_path),
    };
    for (size_t i = 0; i < sizeof(layout) / sizeof(layout[0]); i++) {
        ESP_RETURN_ON_ERROR(claw_paths_join(layout[i].root, layout[i].subpath, (char *)paths + layout[i].offset,
                                            layout[i].size), TAG, "storage path too long: %s", layout[i].subpath);
    }
    return ESP_OK;
}

static esp_err_t ensure_directory(const char *path)
{
    struct stat st = {0};
    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? ESP_OK : ESP_FAIL;
    }
    return mkdir(path, 0755) == 0 ? ESP_OK : ESP_FAIL;
}

#define APP_SETTING(component, schema, field) {component, &schema, offsetof(app_startup_settings_t, field)}

static esp_err_t read_startup_settings(app_config_handle_t settings, app_startup_settings_t *out)
{
    static const struct {
        const char *component;
        const settings_schema_t *schema;
        size_t offset;
    } items[] = {
        APP_SETTING("llm", llm_settings_schema, llm),
        APP_SETTING("image_gen", image_gen_settings_schema, image_gen),
        APP_SETTING("im.telegram", telegram_settings_schema, telegram),
        APP_SETTING("im.qq", qq_settings_schema, qq),
        APP_SETTING("im.feishu", feishu_settings_schema, feishu),
        APP_SETTING("im.wechat", wechat_settings_schema, wechat),
        APP_SETTING("web_search", web_search_settings_schema, search),
        APP_SETTING("http_policy", http_settings_schema, http),
        APP_SETTING("scheduler", scheduler_settings_schema, scheduler),
        APP_SETTING("time_sync", time_sync_settings_schema, time_sync),
        APP_SETTING("mcp_server", mcp_server_settings_schema, mcp_server),
        APP_SETTING("skills_lab", skills_lab_settings_schema, skills_lab),
        APP_SETTING("audio", audio_settings_schema, audio),
        APP_SETTING("display", display_settings_schema, display),
    };
    for (size_t i = 0; i < sizeof(items) / sizeof(items[0]); ++i) {
        void *value = (char *)out + items[i].offset;
        esp_err_t err = app_config_read(settings, items[i].component, value, items[i].schema->size);
        if (err == ESP_OK) {
            err = settings_schema_validate(items[i].schema, value, NULL);
        }
        ESP_RETURN_ON_ERROR(err, TAG, "Invalid %s settings", items[i].component);
    }
    return ESP_OK;
}

static esp_err_t create_lua_runtime(app_runtime_handle_t rt)
{
    claw_lua_runtime_config_t config = CLAW_LUA_RUNTIME_DEFAULT_CONFIG();
#if CONFIG_APP_LUA_MODULE_AUDIO
    if (config.task_stack_bytes < LUA_AUDIO_TASK_STACK_BYTES) {
        config.task_stack_bytes = LUA_AUDIO_TASK_STACK_BYTES;
    }
#endif
    config.system_root = claw_paths_get(CLAW_PATH_SYSTEM);
    config.data_root = claw_paths_get(CLAW_PATH_DATA);
    config.temp_root = claw_paths_get(CLAW_PATH_TEMP);
    config.results_dir = rt->paths.lua_results_dir;
    config.command_module = APP_LUA_COMMAND_MODULE;
    config.hw_registry = rt->hardware;
    ESP_RETURN_ON_ERROR(claw_lua_runtime_create(&config, &rt->lua), TAG, "Create Lua runtime");
    const claw_app_service_config_t apps = {.runtime = rt->lua};
    return claw_app_service_create(&apps, &rt->apps);
}

static esp_err_t create_services(app_runtime_handle_t rt, const app_startup_settings_t *settings)
{
#if CONFIG_APP_LUA_MODULE_AUDIO
    const audio_service_config_t audio = AUDIO_SERVICE_DEFAULT_CONFIG();
    ESP_RETURN_ON_ERROR(audio_service_create(&audio, &rt->audio_service), TAG, "Create audio admission owner");
#endif
#if CONFIG_APP_LUA_MODULE_MCP || CONFIG_APP_MCP_SERVER
    const mcp_mdns_config_t discovery = MCP_MDNS_DEFAULT_CONFIG();
    ESP_RETURN_ON_ERROR(mcp_mdns_create(&discovery, &rt->mcp_discovery), TAG, "Create MCP discovery");
#endif
#if CONFIG_APP_MCP_SERVER
    const claw_mcp_service_config_t mcp = {
        .runtime = rt->lua,
        .apps = rt->apps,
        .discovery = rt->mcp_discovery,
#ifdef CONFIG_APP_MCP_DEVELOPMENT
        .development_enabled = true,
#endif
#ifdef CONFIG_APP_MCP_STACK_PSRAM
        .http_stack_in_psram = true,
#endif
    };
    ESP_RETURN_ON_ERROR(claw_mcp_service_create(&mcp, &rt->mcp), TAG, "Create MCP service");
    ESP_RETURN_ON_ERROR(claw_mcp_service_apply_settings(rt->mcp, &settings->mcp_server), TAG, "Configure MCP service");
#endif
#if CONFIG_APP_SCHEDULER
    claw_scheduler_service_config_t scheduler = CLAW_SCHEDULER_DEFAULT_CONFIG();
    scheduler.schedules_path = rt->paths.scheduler_path;
    scheduler.publish_event = app_bridges_publish_schedule;
    scheduler.publish_ctx = &rt->core;
    scheduler.persist_after_fire = true;
    scheduler.await_completion = true;
    ESP_RETURN_ON_ERROR(claw_scheduler_service_create(&scheduler, &rt->core.scheduler), TAG, "Create scheduler");
#endif
#if CONFIG_APP_TIME_SYNC
    claw_time_sync_config_t time_sync = CLAW_TIME_SYNC_DEFAULT_CONFIG();
    time_sync.network_ready = app_bridges_network_ready;
    time_sync.network_ready_ctx = &rt->core;
    time_sync.on_sync_success = app_bridges_time_synced;
    time_sync.on_sync_success_ctx = &rt->core;
    ESP_RETURN_ON_ERROR(claw_time_sync_service_create(&time_sync, &rt->time_sync), TAG, "Create time sync service");
#endif
#if CONFIG_APP_PKG
    const app_pkg_config_t pkg = {
        .server_url = CONFIG_APP_PKG_SERVER_URL,
        .data_dir = rt->paths.pkg_data_dir,
        .cache_dir = rt->paths.pkg_cache_dir,
        .apps = rt->apps,
        .apps_root = rt->paths.apps_root_dir,
        .system_apps_root = rt->paths.system_apps_root_dir,
        .skills_root = rt->paths.skills_root_dir,
        .system_skills_root = rt->paths.system_skills_root_dir,
        .settings = rt->settings,
        .credential = &settings->skills_lab,
    };
    ESP_RETURN_ON_ERROR(app_pkg_create(&pkg, &rt->pkg), TAG, "Create package manager");
#endif
    (void)settings;
    return ESP_OK;
}

static esp_err_t create_agent_host(app_runtime_handle_t rt)
{
    agent_host_config_t config = AGENT_HOST_DEFAULT_CONFIG();
    config.on_event = app_bridges_agent_event;
    config.user_ctx = &rt->core;
    config.emit_output_deltas = true;
    ESP_RETURN_ON_ERROR(agent_host_create(&config, &rt->core.agent), TAG, "Create Agent session service");
#if CONFIG_APP_ENABLE_CLI
    ESP_RETURN_ON_ERROR(app_cli_create(&rt->cli), TAG, "Create CLI");
#endif
    return ESP_OK;
}

static esp_err_t create_router_and_im(app_runtime_handle_t rt)
{
#if CONFIG_APP_EVENT_ROUTER
    claw_event_router_config_t router = CLAW_EVENT_ROUTER_DEFAULT_CONFIG();
    router.runtime = rt->lua;
    router.event_timeout_ms = APP_ROUTER_EVENT_TIMEOUT_MS;
    router.rules_path = rt->paths.router_rules_path;
    router.recovery_rules_path = rt->paths.router_recovery_path;
    router.im_send = app_bridges_send_message;
    router.agent_input = app_bridges_agent_input;
    rt->core.apps = rt->apps;
    router.app_command = app_bridges_app_command;
    router.action_ctx = &rt->core;
    router.on_result = app_bridges_on_result;
    router.user_ctx = &rt->core;
    ESP_RETURN_ON_ERROR(claw_event_router_create(&router, &rt->core.router), TAG, "Create event router");
#endif
    claw_im_host_config_t im = CLAW_IM_HOST_DEFAULT_CONFIG();
    im.agent = rt->core.agent;
    im.publish = rt->core.router ? app_bridges_publish_im : NULL;
    im.publish_ctx = &rt->core;
    im.catalog_path = rt->paths.im_catalog_path;
    im.attachment_root = rt->paths.im_attachment_root;
    im.gateway.network_ready = app_bridges_network_ready;
    im.gateway.network_ready_ctx = &rt->core;
    return claw_im_host_create(&im, &rt->core.im);
}

static esp_err_t install_lua_modules(app_runtime_handle_t rt, const app_startup_settings_t *settings)
{
    const app_lua_modules_config_t config = {
        .runtime = rt->lua,
        .audio = rt->audio_service,
        .settings = rt->settings,
        .wifi = rt->core.wifi,
        .apps = rt->apps,
        .restart = rt->restart,
        .agent = rt->core.agent,
        .router = rt->core.router,
        .im = rt->core.im,
        .scheduler = rt->core.scheduler ? claw_scheduler_service_get_ref(rt->core.scheduler) : NULL,
                             .time_sync = rt->time_sync ? claw_time_sync_service_get_ref(rt->time_sync) : NULL,
                             .mcp_server = rt->mcp ? claw_mcp_service_get_ref(rt->mcp) : NULL,
                             .mcp_discovery = rt->mcp_discovery,
#if CONFIG_APP_PKG
                             .pkg = app_pkg_get_ref(rt->pkg),
#endif
                             .llm = &settings->llm,
                             .image_gen = &settings->image_gen,
                             .search = &settings->search,
                             .http = &settings->http,
    };
    return app_lua_modules_install(&config, &rt->modules);
}

static void registry_changed(void *ctx)
{
    (void)ctx;
    app_ui_reload_home();
}

static esp_err_t init_apps(app_runtime_handle_t rt)
{
    ESP_RETURN_ON_ERROR(app_registry_init(), TAG, "Failed to init App registry");
    rt->apps_initialized = true;
    ESP_RETURN_ON_ERROR(app_registry_add_directory(rt->paths.apps_root_dir), TAG, "Add writable App directory");
    ESP_RETURN_ON_ERROR(app_registry_add_directory(rt->paths.system_apps_root_dir), TAG, "Add system App directory");
    ESP_RETURN_ON_ERROR(app_registry_register_changed_cb(registry_changed, NULL), TAG, "Register App listener");
    return app_registry_reload();
}

static esp_err_t resolve_tool_route(void *ctx, uint32_t session_id, uint32_t turn_id,
                                    claw_agent_tool_route_cb_t callback, void *callback_ctx)
{
    return agent_host_resolve_route(ctx, session_id, turn_id, callback, callback_ctx);
}

static esp_err_t publish_llm(void *ctx, const llm_settings_t *settings, const claw_agent_api_config_t *api)
{
    app_runtime_handle_t rt = ctx;
    ESP_RETURN_ON_ERROR(app_lua_modules_configure_llm(rt->modules, settings, api), TAG, "Configure image inspection");
    return claw_agent_link_api(api, CLAW_AGENT_API_PURPOSE_ROOT_AGENT, true);
}

#if CONFIG_LLM_TRIAL_ENABLE
static bool trial_online(void *ctx)
{
    app_runtime_handle_t rt = ctx;
    return wifi_manager_wait_connected(rt->core.wifi, 0) == ESP_OK;
}

static const claw_llm_trial_provider_t *find_trial_provider(void)
{
    if (!esp_board_manager_check_name(CLAW_LLM_TRIAL_DEVICE_NAME)) {
        return NULL;
    }
    claw_llm_trial_provider_t *provider = NULL;
    esp_err_t err = esp_board_device_get_handle(CLAW_LLM_TRIAL_DEVICE_NAME, (void **)&provider);
    if (err != ESP_OK || !provider || !provider->enable) {
        ESP_LOGW(TAG, "Trial LLM provider unavailable (%s)", esp_err_to_name(err));
        return NULL;
    }
    return provider;
}

static esp_err_t enable_trial(app_runtime_handle_t rt, const llm_settings_t *llm, bool at_boot)
{
    if (!rt->trial) {
        rt->trial = find_trial_provider();
        if (!rt->trial) {
            return ESP_ERR_NOT_SUPPORTED;
        }
    }
    const claw_llm_trial_callbacks_t callbacks = {
        .ctx = rt, .online = trial_online, .publish = publish_llm
    };
    return rt->trial->enable(rt->trial->ctx, &callbacks, llm, at_boot);
}
#endif

static esp_err_t start_agent(app_runtime_handle_t rt, const llm_settings_t *llm)
{
    const claw_agent_config_t config = {
        .persistence_dir = rt->paths.agent_root_dir,
        .skills_root_dir = rt->paths.skills_root_dir,
        .system_skills_root_dir = rt->paths.system_skills_root_dir,
        .data_root_dir = claw_paths_get(CLAW_PATH_DATA),
        .lua_runtime = rt->lua,
        .resolve_tool_route = resolve_tool_route,
        .tool_route_ctx = rt->core.agent,
        .lua_exec_yield_ms = CONFIG_APP_LUA_EXEC_YIELD_MS,
    };
    ESP_LOGI(TAG, "Initializing AgentSystem backend=%s base_url=%s model=%s token=%s",
             llm->llm_backend_type[0] ? llm->llm_backend_type : "(unbound)",
             llm->llm_base_url[0] ? llm->llm_base_url : "(empty)", llm->llm_model[0] ? llm->llm_model : "(empty)",
             llm_settings_is_trial(llm) ? "device-managed" : llm->llm_api_key[0] ? "configured" : "missing");
    ESP_RETURN_ON_ERROR(claw_agent_init(&config), TAG, "Failed to initialize AgentSystem");
    rt->agent_initialized = true;
#if CONFIG_LLM_TRIAL_ENABLE
    if (llm_settings_is_trial(llm)) {
        ESP_RETURN_ON_ERROR(claw_agent_start(), TAG, "Start unbound agent");
        return enable_trial(rt, llm, true);
    }
#endif
    if (llm_settings_is_configured(llm)) {
        claw_agent_api_config_t api;
        llm_settings_to_api_config(llm, &api);
        ESP_RETURN_ON_ERROR(claw_agent_link_api(&api, CLAW_AGENT_API_PURPOSE_ROOT_AGENT, true), TAG,
                            "Failed to link root API");
    }
    return claw_agent_start();
}

static esp_err_t apply_startup_settings(app_runtime_handle_t rt, const app_startup_settings_t *settings)
{
    if (rt->core.scheduler) {
        // Schedules are optional; the service stays disabled and the rest of the runtime keeps running.
        esp_err_t err = claw_scheduler_service_apply_settings(rt->core.scheduler, &settings->scheduler);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Scheduler unavailable: %s", esp_err_to_name(err));
        }
    }
    if (rt->time_sync) {
        ESP_RETURN_ON_ERROR(claw_time_sync_service_apply_settings(rt->time_sync, &settings->time_sync), TAG,
                            "Configure time sync");
    }
#if CONFIG_CLAW_IM_TG
    ESP_RETURN_ON_ERROR(claw_im_host_apply_telegram(rt->core.im, &settings->telegram), TAG, "Configure Telegram");
#endif
#if CONFIG_CLAW_IM_QQ
    ESP_RETURN_ON_ERROR(claw_im_host_apply_qq(rt->core.im, &settings->qq), TAG, "Configure QQ");
#endif
#if CONFIG_CLAW_IM_FEISHU
    ESP_RETURN_ON_ERROR(claw_im_host_apply_feishu(rt->core.im, &settings->feishu), TAG, "Configure Feishu");
#endif
#if CONFIG_CLAW_IM_WECHAT
    ESP_RETURN_ON_ERROR(claw_im_host_apply_wechat(rt->core.im, &settings->wechat), TAG, "Configure WeChat");
#endif
    return ESP_OK;
}

static esp_err_t start_inner(app_runtime_handle_t rt, const app_startup_settings_t *settings)
{
    ESP_RETURN_ON_ERROR(build_storage_paths(&rt->paths), TAG, "Failed to resolve storage paths");
    ESP_RETURN_ON_ERROR(ensure_directory(rt->paths.agent_root_dir), TAG, "Failed to create agent root");
    ESP_RETURN_ON_ERROR(ensure_directory(rt->paths.skills_root_dir), TAG, "Failed to create skills root");
    ESP_RETURN_ON_ERROR(create_lua_runtime(rt), TAG, "Create Lua runtime");
    ESP_RETURN_ON_ERROR(create_services(rt, settings), TAG, "Create native services");
    ESP_RETURN_ON_ERROR(create_agent_host(rt), TAG, "Create Agent host");
    long startup_brightness = strtol(settings->display.display_brightness, NULL, 10);
    if (startup_brightness >= 1 && startup_brightness <= 100) {
        esp_err_t bl_err = display_service_set_brightness((uint8_t)startup_brightness);
        if (bl_err != ESP_OK && bl_err != ESP_ERR_NOT_SUPPORTED) {
            ESP_LOGW(TAG, "apply startup brightness skipped: %s", esp_err_to_name(bl_err));
        }
    }
    rt->audio_owned = !audio_hub_is_started();
    if (rt->audio_owned) {
        audio_hub_config_t audio = AUDIO_HUB_DEFAULT_CONFIG();
        long startup_vol = strtol(settings->audio.audio_output_volume, NULL, 10);
        if (startup_vol >= 0 && startup_vol <= 100) {
            audio.mixer.output_volume = (int)startup_vol;
        }
        esp_err_t err = audio_hub_start(&audio);
        if (err != ESP_OK) {
            rt->audio_owned = false;
            ESP_LOGW(TAG, "audio_hub_start skipped: %s", esp_err_to_name(err));
        } else {
            esp_err_t aud_err = audio_hub_apply_settings(&settings->audio);
            if (aud_err != ESP_OK && aud_err != ESP_ERR_NOT_SUPPORTED) {
                ESP_LOGW(TAG, "apply startup audio settings failed: %s", esp_err_to_name(aud_err));
            }
        }
    }
    ESP_RETURN_ON_ERROR(create_router_and_im(rt), TAG, "Create router and IM host");
    ESP_RETURN_ON_ERROR(install_lua_modules(rt, settings), TAG, "Install Lua modules");
    ESP_RETURN_ON_ERROR(claw_lua_runtime_start(rt->lua), TAG, "Start Lua runtime");
    if (rt->mcp) {
        ESP_RETURN_ON_ERROR(claw_mcp_service_start(rt->mcp), TAG, "Start MCP development listener");
    }
    ESP_RETURN_ON_ERROR(init_apps(rt), TAG, "Init Apps");
    ESP_RETURN_ON_ERROR(start_agent(rt, &settings->llm), TAG, "Start AgentSystem");
    if (rt->core.router) {
        ESP_RETURN_ON_ERROR(claw_event_router_start(rt->core.router), TAG, "Start event router");
        ESP_RETURN_ON_ERROR(wifi_manager_add_listener(rt->core.wifi, app_bridges_wifi_event, &rt->core), TAG,
                            "Publish Wi-Fi events");
        rt->wifi_events = true;
        // The station usually joins before the router starts.
        wifi_manager_status_t wifi_status;
        const wifi_manager_event_t joined = {.id = WIFI_MANAGER_EVENT_STA_CONNECTED};
        if (wifi_manager_get_status(rt->core.wifi, &wifi_status) == ESP_OK && wifi_status.sta_connected) {
            app_bridges_wifi_event(&joined, &rt->core);
        }
    }
    ESP_RETURN_ON_ERROR(apply_startup_settings(rt, settings), TAG, "Configure services");
    if (rt->cli) {
        const app_cli_services_t cli = {
            .hardware = rt->hardware,
            .lua = rt->lua,
        };
        ESP_RETURN_ON_ERROR(app_cli_start(rt->cli, &cli), TAG, "Start CLI");
    }
    if (rt->core.router) {
        ESP_LOGI(TAG, "Publishing startup trigger event: %s/%s", APP_STARTUP_EVENT_TYPE, APP_STARTUP_EVENT_KEY);
        ESP_RETURN_ON_ERROR(claw_event_router_publish_trigger(rt->core.router, APP_STARTUP_EVENT_SOURCE,
                                                              APP_STARTUP_EVENT_TYPE, APP_STARTUP_EVENT_KEY,
                                                              APP_STARTUP_EVENT_PAYLOAD), TAG, "Publish startup event");
    }
    rt->http = (http_server_runtime_t) {
        .agent = rt->core.agent,
        .gateway = claw_im_host_get_gateway(rt->core.im),
        .local = claw_im_host_get_local(rt->core.im),
        .catalog = claw_im_host_get_catalog(rt->core.im),
#if CONFIG_CLAW_IM_WECHAT
        .wechat_qr = claw_im_host_get_wechat_qr(rt->core.im),
#endif
        .router = rt->core.router,
        .scheduler = rt->core.scheduler ? claw_scheduler_service_get_ref(rt->core.scheduler) : NULL,
#if CONFIG_APP_PKG
        .pkg = rt->pkg ? app_pkg_get_ref(rt->pkg) : NULL,
#endif
    };
    return ESP_OK;
}

/* --- Shutdown --- */

// No caller may acquire a new lease here. All deletion happens after ingress, native streams and VM
// finalizers have drained; failures retain the remaining owners for a retry.
static esp_err_t drain(void *ctx, int64_t deadline)
{
    app_runtime_handle_t rt = ctx;
    // Only this worker may touch the CLI after startup and all borrowers have left.
    app_cli_request_stop(rt->cli);
    ESP_RETURN_ON_ERROR(app_config_set_runtime_ready(rt->settings, false), TAG, "Close live settings");
#define REMAINING() claw_lifecycle_remaining_ms(deadline)
#if CONFIG_LLM_TRIAL_ENABLE
    if (rt->trial && rt->trial->stop) {
        ESP_RETURN_ON_ERROR(rt->trial->stop(rt->trial->ctx, REMAINING()), TAG, "Drain Trial provider");
        rt->trial = NULL;
    }
#endif
#if CONFIG_APP_SYSTEM_UI_ENABLE
    ESP_RETURN_ON_ERROR(system_ui_quiesce(REMAINING()), TAG, "Drain System UI");
#endif
    if (rt->time_sync) {
        ESP_RETURN_ON_ERROR(claw_time_sync_service_stop(rt->time_sync, REMAINING()), TAG, "Drain time sync");
    }
    if (rt->core.scheduler) {
        ESP_RETURN_ON_ERROR(claw_scheduler_service_stop(rt->core.scheduler, REMAINING()), TAG, "Drain scheduler");
    }
    if (rt->core.im) {
        ESP_RETURN_ON_ERROR(claw_im_host_stop(rt->core.im, REMAINING()), TAG, "Drain IM ingress and sends");
    }
    if (rt->mcp) {
        ESP_RETURN_ON_ERROR(claw_mcp_service_stop(rt->mcp, REMAINING()), TAG, "Drain MCP requests");
    }
    if (rt->wifi_events) {
        ESP_RETURN_ON_ERROR(wifi_manager_remove_listener(rt->core.wifi, app_bridges_wifi_event, &rt->core), TAG,
                            "Stop Wi-Fi events");
        rt->wifi_events = false;
    }
    if (rt->core.router) {
        ESP_RETURN_ON_ERROR(claw_event_router_stop(rt->core.router, REMAINING()), TAG, "Drain router");
    }
    static const claw_execution_context_t shutdown = {.source = CLAW_EXECUTION_SERVICE,
                                                      .principal = "application-shutdown"
                                                     };
    if (rt->lua) {
        ESP_RETURN_ON_ERROR(claw_lua_runtime_cancel_all(rt->lua, NULL, &shutdown), TAG, "Cancel Lua work");
    }
#if CONFIG_APP_PKG
    // Installs publish through the Agent and App service, so the worker stops before them.
    if (rt->pkg) {
        ESP_RETURN_ON_ERROR(app_pkg_stop(rt->pkg, REMAINING()), TAG, "Drain package jobs");
    }
#endif
    if (rt->core.agent) {
        ESP_RETURN_ON_ERROR(agent_host_stop(rt->core.agent, REMAINING()), TAG, "Drain Agent streams");
    }
    if (rt->agent_initialized) {
        ESP_RETURN_ON_ERROR(claw_agent_stop(), TAG, "Stop Agent tools");
        esp_err_t err = claw_agent_deinit();
        rt->agent_initialized = false; // C ABI releases state even when deactivation reports failure.
        ESP_RETURN_ON_ERROR(err, TAG, "Deinitialize Agent");
    }
    if (rt->lua) {
        ESP_RETURN_ON_ERROR(claw_lua_runtime_stop(rt->lua, REMAINING()), TAG, "Drain Lua jobs");
    }
    if (rt->cli) {
        ESP_RETURN_ON_ERROR(app_cli_join(rt->cli, REMAINING()), TAG, "Join console");
        ESP_RETURN_ON_ERROR(app_cli_delete(rt->cli), TAG, "Delete console");
        rt->cli = NULL;
    }
    if (rt->lua) {
        ESP_RETURN_ON_ERROR(claw_lua_runtime_delete(rt->lua), TAG, "Delete Lua runtime");
        rt->lua = NULL;
        app_lua_modules_delete(rt->modules);
        rt->modules = NULL;
    }
#if CONFIG_APP_LUA_MODULE_AUDIO
    if (rt->audio_service) {
        ESP_RETURN_ON_ERROR(audio_service_delete(rt->audio_service), TAG, "Delete audio admission owner");
        rt->audio_service = NULL;
    }
#endif
#if CONFIG_APP_PKG
    if (rt->pkg) {
        ESP_RETURN_ON_ERROR(app_pkg_delete(rt->pkg), TAG, "Delete package manager");
        rt->pkg = NULL;
    }
#endif
    if (rt->core.router) {
        ESP_RETURN_ON_ERROR(claw_event_router_delete(rt->core.router), TAG, "Delete router");
        rt->core.router = NULL;
    }
    if (rt->mcp) {
        ESP_RETURN_ON_ERROR(claw_mcp_service_delete(rt->mcp), TAG, "Delete MCP service");
        rt->mcp = NULL;
    }
    if (rt->apps) {
        ESP_RETURN_ON_ERROR(claw_app_service_delete(rt->apps), TAG, "Delete App lifecycle");
        rt->apps = NULL;
    }
    if (rt->mcp_discovery) {
        ESP_RETURN_ON_ERROR(mcp_mdns_delete(rt->mcp_discovery), TAG, "Delete MCP discovery");
        rt->mcp_discovery = NULL;
    }
    if (rt->core.im) {
        ESP_RETURN_ON_ERROR(claw_im_host_delete(rt->core.im), TAG, "Delete IM host");
        rt->core.im = NULL;
    }
    if (rt->core.agent) {
        ESP_RETURN_ON_ERROR(agent_host_delete(rt->core.agent), TAG, "Delete Agent service");
        rt->core.agent = NULL;
    }
    if (rt->core.scheduler) {
        ESP_RETURN_ON_ERROR(claw_scheduler_service_delete(rt->core.scheduler), TAG, "Delete scheduler");
        rt->core.scheduler = NULL;
    }
    if (rt->time_sync) {
        ESP_RETURN_ON_ERROR(claw_time_sync_service_delete(rt->time_sync), TAG, "Delete time sync service");
        rt->time_sync = NULL;
    }
    if (rt->apps_initialized) {
        app_registry_deinit();
        rt->apps_initialized = false;
    }
    if (rt->audio_owned) {
        ESP_RETURN_ON_ERROR(audio_hub_stop(), TAG, "Stop application audio hub");
        rt->audio_owned = false;
    }
#undef REMAINING
    return ESP_OK;
}

/* --- Live configuration --- */

static esp_err_t configure_llm(app_runtime_handle_t rt, const llm_settings_t *llm)
{
#if CONFIG_LLM_TRIAL_ENABLE
    if (llm_settings_is_trial(llm)) {
        return enable_trial(rt, llm, false);
    }
    if (rt->trial && rt->trial->pause) {
        rt->trial->pause(rt->trial->ctx);
    }
#endif
    claw_agent_api_config_t api;
    llm_settings_to_api_config(llm, &api);
    return publish_llm(rt, llm, &api);
}

static esp_err_t configure_skills_lab(app_runtime_handle_t rt, const skills_lab_settings_t *settings)
{
#if CONFIG_APP_PKG
    return rt->pkg ? app_pkg_apply_credential(rt->pkg, settings) : ESP_ERR_NOT_SUPPORTED;
#else
    (void)rt;
    (void)settings;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

// Each binding applies only under a lease; without one the change is saved for the next boot.
#define LIVE_APPLY(name, call)                                                                                         \
    static esp_err_t apply_##name(const void *next, const void *previous, void *ctx)                                   \
    {                                                                                                                  \
        (void)previous;                                                                                                \
        app_runtime_handle_t rt = ctx;                                                                                 \
        if (!claw_lifecycle_acquire(rt->lifecycle))                                                                    \
            return ESP_ERR_NOT_SUPPORTED;                                                                              \
        esp_err_t err = call;                                                                                          \
        claw_lifecycle_release(rt->lifecycle);                                                                         \
        return err;                                                                                                    \
    }
LIVE_APPLY(llm, configure_llm(rt, next))
LIVE_APPLY(image_gen, app_lua_modules_configure_image_gen(rt->modules, next))
LIVE_APPLY(telegram, claw_im_host_apply_telegram(rt->core.im, next))
LIVE_APPLY(qq, claw_im_host_apply_qq(rt->core.im, next))
LIVE_APPLY(feishu, claw_im_host_apply_feishu(rt->core.im, next))
LIVE_APPLY(wechat, claw_im_host_apply_wechat(rt->core.im, next))
LIVE_APPLY(search, app_lua_modules_configure_search(rt->modules, next))
LIVE_APPLY(http, app_lua_modules_configure_http(rt->modules, next))
LIVE_APPLY(scheduler, rt->core.scheduler ? claw_scheduler_service_apply_settings(rt->core.scheduler, next)
           : ESP_ERR_NOT_SUPPORTED)
LIVE_APPLY(time_sync, rt->time_sync ? claw_time_sync_service_apply_settings(rt->time_sync, next) : ESP_ERR_NOT_SUPPORTED)
static esp_err_t configure_display(const display_settings_t *settings)
{
    long brightness = strtol(settings->display_brightness, NULL, 10);
    if (brightness < 1 || brightness > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    return display_service_set_brightness((uint8_t)brightness);
}

static esp_err_t configure_audio(const audio_settings_t *settings)
{
    return audio_hub_apply_settings(settings);
}

LIVE_APPLY(mcp_server, rt->mcp ? claw_mcp_service_apply_settings(rt->mcp, next) : ESP_ERR_NOT_SUPPORTED)
LIVE_APPLY(skills_lab, configure_skills_lab(rt, next))
LIVE_APPLY(display, configure_display(next))
LIVE_APPLY(audio, configure_audio(next))
#undef LIVE_APPLY

// Components that are not compiled in are reported unavailable by the catalogue.
static const struct {
    const char *component;
    app_config_apply_fn apply;
} s_bindings[] = {
    {"llm", apply_llm},          {"image_gen", apply_image_gen}, {"im.telegram", apply_telegram}, {"im.qq", apply_qq},
    {"im.feishu", apply_feishu}, {"im.wechat", apply_wechat},     {"web_search", apply_search},
    {"http_policy", apply_http}, {"scheduler", apply_scheduler},  {"time_sync", apply_time_sync},
    {"mcp_server", apply_mcp_server}, {"skills_lab", apply_skills_lab},
    {"display", apply_display},  {"audio", apply_audio},
};

static esp_err_t bind_settings(app_config_handle_t settings, app_runtime_handle_t rt)
{
    for (size_t i = 0; i < sizeof(s_bindings) / sizeof(s_bindings[0]); ++i) {
        const app_config_ops_t ops = {.apply = s_bindings[i].apply};
        esp_err_t err = app_config_bind(settings, s_bindings[i].component, rt ? &ops : NULL, rt);
        ESP_RETURN_ON_ERROR(err, TAG, "Bind %s", s_bindings[i].component);
    }
    return ESP_OK;
}

/* --- Public API --- */

esp_err_t app_runtime_create(const app_runtime_config_t *config, app_runtime_handle_t *ret_handle)
{
    ESP_RETURN_ON_FALSE(config && config->settings && config->hardware && config->wifi && ret_handle,
                        ESP_ERR_INVALID_ARG, TAG, "invalid runtime config");
    app_runtime_handle_t rt = calloc(1, sizeof(*rt));
    ESP_RETURN_ON_FALSE(rt, ESP_ERR_NO_MEM, TAG, "no memory for runtime");
    rt->settings = config->settings;
    rt->hardware = config->hardware;
    rt->restart = config->restart;
    rt->core.wifi = config->wifi;
    esp_err_t err = claw_lifecycle_create(&(claw_lifecycle_config_t) {
        .drain = drain, .ctx = rt
    }, &rt->lifecycle);
    if (err == ESP_OK) {
        err = bind_settings(rt->settings, rt);
    }
    if (err != ESP_OK) {
        (void)bind_settings(rt->settings, NULL);
        if (rt->lifecycle) {
            (void)claw_lifecycle_delete(rt->lifecycle);
        }
        free(rt);
        return err;
    }
    *ret_handle = rt;
    return ESP_OK;
}

esp_err_t app_runtime_start(app_runtime_handle_t rt)
{
    ESP_RETURN_ON_FALSE(rt, ESP_ERR_INVALID_ARG, TAG, "runtime is NULL");
    ESP_RETURN_ON_ERROR(claw_lifecycle_start_acquire(rt->lifecycle), TAG, "Claim runtime startup");
    app_startup_settings_t *settings = calloc(1, sizeof(*settings));
    esp_err_t err = settings ? read_startup_settings(rt->settings, settings) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = start_inner(rt, settings);
    }
    free(settings);
    if (err == ESP_OK) {
        err = app_config_set_runtime_ready(rt->settings, true);
    }
    if (err == ESP_OK) {
        err = claw_lifecycle_open(rt->lifecycle);
    }
    claw_lifecycle_release(rt->lifecycle);
    if (err != ESP_OK) {
        (void)app_config_set_runtime_ready(rt->settings, false);
        esp_err_t cleanup = app_runtime_stop(rt, APP_START_CLEANUP_MS);
        if (cleanup != ESP_OK) {
            ESP_LOGE(TAG, "Startup cleanup retained live objects: %s; retry app_runtime_stop", esp_err_to_name(cleanup));
        }
        return err;
    }
    ESP_LOGI(TAG, "Runtime started; caller stack minimum free: %u bytes", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    return ESP_OK;
}

esp_err_t app_runtime_stop(app_runtime_handle_t rt, uint32_t timeout_ms)
{
    ESP_RETURN_ON_FALSE(rt, ESP_ERR_INVALID_ARG, TAG, "runtime is NULL");
    return claw_lifecycle_stop(rt->lifecycle, timeout_ms);
}

static const http_server_runtime_t *http_acquire(void *ctx)
{
    app_runtime_handle_t rt = ctx;
    return claw_lifecycle_acquire(rt->lifecycle) ? &rt->http : NULL;
}

static void http_release(void *ctx)
{
    app_runtime_release(ctx);
}

http_server_runtime_lease_t app_runtime_http_lease(app_runtime_handle_t rt)
{
    return (http_server_runtime_lease_t) {
        .acquire = http_acquire, .release = http_release, .ctx = rt
    };
}

claw_lua_runtime_handle_t app_runtime_acquire_lua(app_runtime_handle_t rt)
{
    return rt && claw_lifecycle_acquire(rt->lifecycle) ? rt->lua : NULL;
}

claw_app_service_handle_t app_runtime_acquire_apps(app_runtime_handle_t rt)
{
    return rt && claw_lifecycle_acquire(rt->lifecycle) ? rt->apps : NULL;
}

agent_host_handle_t app_runtime_acquire_agent(app_runtime_handle_t rt)
{
    return rt && claw_lifecycle_acquire(rt->lifecycle) ? rt->core.agent : NULL;
}

void app_runtime_release(app_runtime_handle_t rt)
{
    claw_lifecycle_release(rt->lifecycle);
}

esp_err_t app_runtime_time_changed(app_runtime_handle_t rt)
{
    if (!rt || !claw_lifecycle_acquire(rt->lifecycle)) {
        return ESP_OK;
    }
    esp_err_t err = rt->core.scheduler ? claw_scheduler_service_handle_time_sync(rt->core.scheduler) : ESP_OK;
    claw_lifecycle_release(rt->lifecycle);
    return err;
}

esp_err_t app_runtime_reload_skills(app_runtime_handle_t rt)
{
    if (!rt || !claw_lifecycle_acquire(rt->lifecycle)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = claw_agent_skills_reload();
    claw_lifecycle_release(rt->lifecycle);
    return err;
}

typedef struct {
    const char *app_id;
    bool found;
    bool removable;
} app_remove_lookup_t;

static esp_err_t app_remove_lookup_cb(const app_registry_entry_t *entry, void *user_ctx)
{
    app_remove_lookup_t *lookup = user_ctx;
    if (!entry || !lookup || !entry->app_id || !lookup->app_id) {
        return ESP_OK;
    }
    if (strcmp(entry->app_id, lookup->app_id) == 0) {
        lookup->found = true;
        lookup->removable = (entry->manage_mode == APP_REGISTRY_MANAGE_MODE_RUNTIME);
        return ESP_ERR_NOT_FINISHED;
    }
    return ESP_OK;
}

esp_err_t app_runtime_remove_app(app_runtime_handle_t rt, const char *app_id)
{
    if (!rt || !app_id || !app_id[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!claw_lifecycle_acquire(rt->lifecycle)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ESP_OK;
    app_remove_lookup_t lookup = {.app_id = app_id};
    esp_err_t lookup_err = app_registry_foreach(app_remove_lookup_cb, &lookup);
    if (lookup_err != ESP_OK && lookup_err != ESP_ERR_NOT_FINISHED) {
        claw_lifecycle_release(rt->lifecycle);
        return lookup_err;
    }
    if (!lookup.found) {
        claw_lifecycle_release(rt->lifecycle);
        return ESP_ERR_NOT_FOUND;
    }
    if (!lookup.removable) {
        claw_lifecycle_release(rt->lifecycle);
        return ESP_ERR_INVALID_STATE;
    }
    if (rt->apps) {
        esp_err_t stop_err = claw_app_service_stop(rt->apps, app_id, claw_app_service_desktop_context(), NULL, 0);
        if (stop_err != ESP_OK && stop_err != ESP_ERR_NOT_FOUND) {
            claw_lifecycle_release(rt->lifecycle);
            return stop_err;
        }
        if (stop_err == ESP_OK) {
            for (int i = 0; i < APP_REMOVE_STOP_POLL_COUNT; ++i) {
                vTaskDelay(pdMS_TO_TICKS(APP_REMOVE_STOP_POLL_MS));
                if (claw_app_service_stop(rt->apps, app_id, claw_app_service_desktop_context(), NULL, 0) == ESP_ERR_NOT_FOUND) {
                    break;
                }
            }
        }
    }
#if CONFIG_APP_PKG
    if (rt->pkg) {
        err = app_pkg_remove_app(rt->pkg, app_id);
    } else
#endif
    {
        err = rt->apps ? claw_app_service_remove(rt->apps, app_id, NULL) : ESP_ERR_INVALID_STATE;
    }
    claw_lifecycle_release(rt->lifecycle);
    return err;
}
