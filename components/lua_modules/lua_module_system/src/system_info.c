/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_internal.h"
#include <stdio.h>
#include "claw_lua_value.h"
#include "claw_version.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "lauxlib.h"
#include "sdkconfig.h"

static const struct {
    uint32_t bit;
    const char *name;
} s_chip_features[] = {
    {CHIP_FEATURE_WIFI_BGN, "wifi"},
    {CHIP_FEATURE_BT, "bt"},
    {CHIP_FEATURE_BLE, "ble"},
    {CHIP_FEATURE_IEEE802154, "ieee802154"},
    {CHIP_FEATURE_EMB_FLASH, "embedded_flash"},
    {CHIP_FEATURE_EMB_PSRAM, "embedded_psram"},
};

static const struct {
    esp_reset_reason_t reason;
    const char *name;
} s_reset_reasons[] = {
    {ESP_RST_POWERON, "power_on"},
    {ESP_RST_EXT, "external"},
    {ESP_RST_SW, "software"},
    {ESP_RST_PANIC, "panic"},
    {ESP_RST_INT_WDT, "interrupt_watchdog"},
    {ESP_RST_TASK_WDT, "task_watchdog"},
    {ESP_RST_WDT, "watchdog"},
    {ESP_RST_DEEPSLEEP, "deep_sleep"},
    {ESP_RST_BROWNOUT, "brownout"},
    {ESP_RST_SDIO, "sdio"},
    {ESP_RST_USB, "usb"},
    {ESP_RST_JTAG, "jtag"},
    {ESP_RST_EFUSE, "efuse"},
    {ESP_RST_PWR_GLITCH, "power_glitch"},
    {ESP_RST_CPU_LOCKUP, "cpu_lockup"},
};

static const struct {
    const char *name;
    uint32_t caps;
} s_pools[] = {
    {"internal", MALLOC_CAP_INTERNAL},
    {"psram", MALLOC_CAP_SPIRAM},
    {"dma", MALLOC_CAP_DMA},
};

#define SYSTEM_ARRAY_LEN(array) (sizeof(array) / sizeof((array)[0]))

void system_format_mac(const uint8_t mac[6], char text[SYSTEM_MAC_TEXT_LEN])
{
    snprintf(text, SYSTEM_MAC_TEXT_LEN, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static void system_push_chip(lua_State *L)
{
    esp_chip_info_t chip = {0};
    esp_chip_info(&chip);
    lua_createtable(L, 0, 6);
    system_set_text(L, "model", CONFIG_IDF_TARGET);
    system_set_count(L, "revision", chip.revision);
    system_set_count(L, "cores", chip.cores);
    claw_lua_json_new_array(L);
    lua_Integer count = 0;
    for (size_t i = 0; i < SYSTEM_ARRAY_LEN(s_chip_features); ++i) {
        if (chip.features & s_chip_features[i].bit) {
            lua_pushstring(L, s_chip_features[i].name);
            lua_rawseti(L, -2, ++count);
        }
    }
    lua_setfield(L, -2, "features");
    uint8_t mac[6] = {0};
    if (esp_efuse_mac_get_default(mac) == ESP_OK) {
        char text[SYSTEM_MAC_TEXT_LEN];
        system_format_mac(mac, text);
        system_set_text(L, "mac", text);
    }
    uint32_t flash_size = 0;
    if (esp_flash_get_size(NULL, &flash_size) == ESP_OK) {
        system_set_count(L, "flash_size", flash_size);
    }
}

static void system_push_firmware(lua_State *L)
{
    const esp_app_desc_t *app = esp_app_get_description();
    lua_createtable(L, 0, 5);
    system_set_text(L, "version", claw_get_version());
    system_set_text(L, "git", claw_get_git_version());
    system_set_text(L, "idf", esp_get_idf_version());
    system_set_text(L, "app_name", app->project_name);
    system_set_text(L, "app_version", app->version);
}

static const char *system_reset_reason_name(void)
{
    esp_reset_reason_t reason = esp_reset_reason();
    for (size_t i = 0; i < SYSTEM_ARRAY_LEN(s_reset_reasons); ++i) {
        if (s_reset_reasons[i].reason == reason) {
            return s_reset_reasons[i].name;
        }
    }
    return "unknown";
}

static int system_info(lua_State *L)
{
    lua_createtable(L, 0, 4);
    system_push_chip(L);
    lua_setfield(L, -2, "chip");
    system_push_firmware(L);
    lua_setfield(L, -2, "firmware");
    system_set_text(L, "reset_reason", system_reset_reason_name());
    system_set_count(L, "uptime_s", (uint64_t)(esp_timer_get_time() / 1000000));
    return 1;
}

static int system_memory(lua_State *L)
{
    lua_createtable(L, 0, SYSTEM_ARRAY_LEN(s_pools));
    for (size_t i = 0; i < SYSTEM_ARRAY_LEN(s_pools); ++i) {
        uint32_t caps = s_pools[i].caps;
        size_t total = heap_caps_get_total_size(caps);
        if (total == 0) {
            continue;
        }
        multi_heap_info_t info = {0};
        heap_caps_get_info(&info, caps);
        lua_createtable(L, 0, 4);
        system_set_count(L, "total", total);
        system_set_count(L, "free", info.total_free_bytes);
        system_set_count(L, "min_free", info.minimum_free_bytes);
        system_set_count(L, "largest_block", info.largest_free_block);
        lua_setfield(L, -2, s_pools[i].name);
    }
    return 1;
}

void system_add_info(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"info", system_info},
        {"memory", system_memory},
        {NULL, NULL},
    };
    luaL_setfuncs(L, funcs, 0);
}
