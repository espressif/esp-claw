// SPDX-License-Identifier: Apache-2.0
#include "sdkconfig.h"
#include "app_config_priv.h"
#include "wifi_settings.h"
#include "app_llm_settings.h"
#include "telegram_settings.h"
#include "qq_settings.h"
#include "feishu_settings.h"
#include "wechat_settings.h"
#include "web_search_settings.h"
#include "http_settings.h"
#include "scheduler_settings.h"
#include "time_sync_settings.h"
#include "mcp_server_settings.h"
#include "app_lua_settings.h"
#include "time_settings.h"
#if CONFIG_APP_CLAW_IM_TG
#define AVAILABLE_im_telegram true
#else
#define AVAILABLE_im_telegram false
#endif
#if CONFIG_APP_CLAW_IM_QQ
#define AVAILABLE_im_qq true
#else
#define AVAILABLE_im_qq false
#endif
#if CONFIG_APP_CLAW_IM_FEISHU
#define AVAILABLE_im_feishu true
#else
#define AVAILABLE_im_feishu false
#endif
#if CONFIG_APP_CLAW_IM_WECHAT
#define AVAILABLE_im_wechat true
#else
#define AVAILABLE_im_wechat false
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_WEB_SEARCH
#define AVAILABLE_web_search true
#else
#define AVAILABLE_web_search false
#endif
#if CONFIG_APP_CLAW_LUA_MODULE_HTTP || CONFIG_APP_CLAW_LUA_MODULE_MCP
#define AVAILABLE_http_policy true
#else
#define AVAILABLE_http_policy false
#endif
#if CONFIG_APP_CLAW_SCHEDULER
#define AVAILABLE_scheduler true
#else
#define AVAILABLE_scheduler false
#endif
#if CONFIG_APP_CLAW_TIME_SYNC
#define AVAILABLE_time_sync true
#else
#define AVAILABLE_time_sync false
#endif
#if CONFIG_APP_CLAW_MCP_SERVER
#define AVAILABLE_mcp_server true
#else
#define AVAILABLE_mcp_server false
#endif
const app_config_provider_t app_config_providers[] = {
    {&wifi_settings_schema, "wifi", true, false, false},
    {&app_llm_settings_schema, "llm", true, true, false},
    {&telegram_settings_schema, "im", AVAILABLE_im_telegram, true, false},
    {&qq_settings_schema, "im", AVAILABLE_im_qq, true, false},
    {&feishu_settings_schema, "im", AVAILABLE_im_feishu, true, false},
    {&wechat_settings_schema, "im", AVAILABLE_im_wechat, true, false},
    {&web_search_settings_schema, "search", AVAILABLE_web_search, true, false},
    {&http_settings_schema, "search", AVAILABLE_http_policy, true, false},
    {&scheduler_settings_schema, "services", AVAILABLE_scheduler, true, false},
    {&time_sync_settings_schema, "services", AVAILABLE_time_sync, true, false},
    {&mcp_server_settings_schema, "services", AVAILABLE_mcp_server, true, false},
    {&app_lua_settings_schema, "skills", true, false, true},
    {&time_settings_schema, "time", true, false, false},
};
const size_t app_config_provider_count = sizeof(app_config_providers) / sizeof(app_config_providers[0]);
