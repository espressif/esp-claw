/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// SPDX-License-Identifier: Apache-2.0
#include "sdkconfig.h"
#include "app_config_priv.h"
#include "wifi_settings.h"
#include "llm_settings.h"
#include "image_gen_settings.h"
#include "telegram_settings.h"
#include "qq_settings.h"
#include "feishu_settings.h"
#include "wechat_settings.h"
#include "web_search_settings.h"
#include "http_settings.h"
#include "scheduler_settings.h"
#include "time_sync_settings.h"
#include "mcp_server_settings.h"
#include "skills_lab_settings.h"
#include "time_settings.h"
#include "display_settings.h"
#include "audio_settings.h"
#if CONFIG_APP_SYSTEM_UI_ENABLE
#include "system_ui_settings.h"
#endif
#if CONFIG_CLAW_IM_TG
#define AVAILABLE_im_telegram true
#else
#define AVAILABLE_im_telegram false
#endif
#if CONFIG_CLAW_IM_QQ
#define AVAILABLE_im_qq true
#else
#define AVAILABLE_im_qq false
#endif
#if CONFIG_CLAW_IM_FEISHU
#define AVAILABLE_im_feishu true
#else
#define AVAILABLE_im_feishu false
#endif
#if CONFIG_CLAW_IM_WECHAT
#define AVAILABLE_im_wechat true
#else
#define AVAILABLE_im_wechat false
#endif
#if CONFIG_APP_LUA_MODULE_WEB_SEARCH
#define AVAILABLE_web_search true
#else
#define AVAILABLE_web_search false
#endif
#if CONFIG_APP_LUA_MODULE_IMAGE_GEN
#define AVAILABLE_image_gen true
#else
#define AVAILABLE_image_gen false
#endif
#if CONFIG_APP_LUA_MODULE_HTTP || CONFIG_APP_LUA_MODULE_MCP
#define AVAILABLE_http_policy true
#else
#define AVAILABLE_http_policy false
#endif
#if CONFIG_APP_SCHEDULER
#define AVAILABLE_scheduler true
#else
#define AVAILABLE_scheduler false
#endif
#if CONFIG_APP_TIME_SYNC
#define AVAILABLE_time_sync true
#else
#define AVAILABLE_time_sync false
#endif
#if CONFIG_APP_MCP_SERVER
#define AVAILABLE_mcp_server true
#else
#define AVAILABLE_mcp_server false
#endif
#if CONFIG_APP_PKG
#define AVAILABLE_skills_lab true
#else
#define AVAILABLE_skills_lab false
#endif
#if CONFIG_ESP_BOARD_DEV_DISPLAY_LCD_SUPPORT
#define AVAILABLE_display true
#else
#define AVAILABLE_display false
#endif
#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
#define AVAILABLE_audio true
#else
#define AVAILABLE_audio false
#endif
const app_config_provider_t app_config_providers[] = {
    {&wifi_settings_schema, "wifi", true, false, false},
    {&llm_settings_schema, "llm", true, true, false},
    {&image_gen_settings_schema, "llm", AVAILABLE_image_gen, true, false},
    {&telegram_settings_schema, "im", AVAILABLE_im_telegram, true, false},
    {&qq_settings_schema, "im", AVAILABLE_im_qq, true, false},
    {&feishu_settings_schema, "im", AVAILABLE_im_feishu, true, false},
    {&wechat_settings_schema, "im", AVAILABLE_im_wechat, true, false},
    {&web_search_settings_schema, "search", AVAILABLE_web_search, true, false},
    {&http_settings_schema, "search", AVAILABLE_http_policy, true, false},
    {&scheduler_settings_schema, "services", AVAILABLE_scheduler, true, false},
    {&time_sync_settings_schema, "services", AVAILABLE_time_sync, true, false},
    {&mcp_server_settings_schema, "services", AVAILABLE_mcp_server, true, false},
    {&skills_lab_settings_schema, "services", AVAILABLE_skills_lab, true, false},
    {&time_settings_schema, "time", true, false, false},
    {&display_settings_schema, "display", AVAILABLE_display, true, false},
    {&audio_settings_schema, "audio", AVAILABLE_audio, true, false},
#if CONFIG_APP_SYSTEM_UI_ENABLE
    {&system_ui_settings_schema, "system_ui", true, true, false},
#endif
};
const size_t app_config_provider_count = sizeof(app_config_providers) / sizeof(app_config_providers[0]);
