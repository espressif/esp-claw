/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_internal.h"
#include <string.h>
#include <stdio.h>
#include "claw_version.h"
#include "claw_lua_value.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lauxlib.h"

static void info_uint(lua_State *L, const char *name, uint64_t value)
{
    lua_system_push_uint(L, value);
    lua_setfield(L, -2, name);
}

static void info_text(lua_State *L, const char *name, const char *value)
{
    lua_pushstring(L, value);
    lua_setfield(L, -2, name);
}

static int info_chip(lua_State *L)
{
    esp_chip_info_t chip = {0}; esp_chip_info(&chip); lua_createtable(L, 0, 3);
    info_text(L, "chip_model", CONFIG_IDF_TARGET); info_uint(L, "chip_revision", chip.revision); info_uint(L, "core_count", chip.cores); return 1;
}

static int info_version(lua_State *L)
{
    lua_createtable(L, 0, 4); info_text(L, "esp_claw", claw_get_version()); info_text(L, "esp_claw_git", claw_get_git_version());
    info_text(L, "edge_agent", esp_app_get_description()->version); info_text(L, "esp_idf", esp_get_idf_version()); return 1;
}

static int info_memory(lua_State *L)
{
    lua_createtable(L, 0, 12);
    info_uint(L, "internal_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL)); info_uint(L, "internal_total", heap_caps_get_total_size(MALLOC_CAP_INTERNAL));
    info_uint(L, "internal_min_free", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)); info_uint(L, "internal_largest_free_block", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    info_uint(L, "heap_free", esp_get_free_heap_size()); info_uint(L, "heap_min_free", esp_get_minimum_free_heap_size());
    size_t total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM); lua_pushboolean(L, total > 0); lua_setfield(L, -2, "psram_available");
    if (total) {
        info_uint(L, "psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        info_uint(L, "psram_total", total);
        info_uint(L, "psram_largest_free_block", heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    }
    return 1;
}

static const char *info_auth(wifi_auth_mode_t mode)
{
    switch (mode) {
    case WIFI_AUTH_OPEN: return "open"; case WIFI_AUTH_WEP: return "wep"; case WIFI_AUTH_WPA_PSK: return "wpa_psk";
    case WIFI_AUTH_WPA2_PSK: return "wpa2_psk"; case WIFI_AUTH_WPA_WPA2_PSK: return "wpa_wpa2_psk";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "wpa2_enterprise"; case WIFI_AUTH_WPA3_PSK: return "wpa3_psk";
case WIFI_AUTH_WPA2_WPA3_PSK: return "wpa2_wpa3_psk"; case WIFI_AUTH_WAPI_PSK: return "wapi_psk"; default: return "unknown";
    }
}

static int info_wifi(lua_State *L)
{
    wifi_ap_record_t *ap = lua_newuserdatauv(L, sizeof(*ap), 0); memset(ap, 0, sizeof(*ap));
    bool connected = esp_wifi_sta_get_ap_info(ap) == ESP_OK;
    lua_createtable(L, 0, 10); lua_pushboolean(L, connected); lua_setfield(L, -2, "connected"); info_text(L, "status", connected ? "connected" : "disconnected");
    if (connected) {
        char bssid[18]; snprintf(bssid, sizeof(bssid), "%02x:%02x:%02x:%02x:%02x:%02x", ap->bssid[0], ap->bssid[1], ap->bssid[2], ap->bssid[3], ap->bssid[4], ap->bssid[5]);
        lua_pushlstring(L, (const char *)ap->ssid, strnlen((const char *)ap->ssid, sizeof(ap->ssid))); lua_setfield(L, -2, "ssid");
        info_text(L, "bssid", bssid); lua_pushinteger(L, ap->rssi); lua_setfield(L, -2, "rssi"); info_uint(L, "channel", ap->primary); info_text(L, "auth_mode", info_auth(ap->authmode));
        uint8_t primary = 0; wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE;
        if (esp_wifi_get_channel(&primary, &second) == ESP_OK) {
            info_uint(L, "primary_channel", primary);
            info_uint(L, "second_channel", second);
        }
    }
    lua_remove(L, -2); return 1;
}

static int info_ip(lua_State *L)
{
    esp_netif_ip_info_t ip = {0}; esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    bool connected = netif && esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr;
    lua_createtable(L, 0, 4); lua_pushboolean(L, connected); lua_setfield(L, -2, "connected");
    const esp_ip4_addr_t *addresses[] = {&ip.ip, &ip.netmask, &ip.gw};
    const char *names[] = {"ip", "netmask", "gateway"};
    for (size_t i = 0; i < 3; ++i) {
        if (connected) {
            char text[16];
            snprintf(text, sizeof(text), IPSTR, IP2STR(addresses[i]));
            lua_pushstring(L, text);
        } else {
            claw_lua_json_decode(L, "null", 4);
        }
        lua_setfield(L, -2, names[i]);
    }
    return 1;
}

static int info_cpu(lua_State *L)
{
    lua_createtable(L, 0, 7); int output = lua_gettop(L);
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_USE_TRACE_FACILITY
    UBaseType_t count = uxTaskGetNumberOfTasks(), capacity = count + SYSTEM_TASK_SNAPSHOT_RESERVE;
    luaL_argcheck(L, capacity > count && capacity <= SYSTEM_TASK_SNAPSHOT_MAX, 1, "task snapshot exceeds budget");
    TaskStatus_t *tasks = lua_newuserdatauv(L, (size_t)capacity * sizeof(*tasks), 0);
    configRUN_TIME_COUNTER_TYPE total = 0; count = uxTaskGetSystemState(tasks, capacity, &total); uint64_t idle = 0;
    for (UBaseType_t i = 0; i < count; ++i) {
        if (!strncmp(tasks[i].pcTaskName, "IDLE", 4)) {
            idle += tasks[i].ulRunTimeCounter;
        }
    }
    lua_pop(L, 1); lua_pushboolean(L, true); lua_setfield(L, output, "supported");
    lua_pushnumber(L, total && idle <= total ? 100.0 - 100.0 * (double)idle / (double)total : 0.0); lua_setfield(L, output, "usage_percent");
    info_uint(L, "task_count", count); info_uint(L, "runtime_total_ticks", total); info_uint(L, "runtime_idle_ticks", idle);
#else
    lua_pushboolean(L, false); lua_setfield(L, output, "supported"); info_text(L, "message", "FreeRTOS run time stats are disabled");
#endif
    info_uint(L, "core_count", portNUM_PROCESSORS); info_uint(L, "uptime_ms", esp_timer_get_time() / 1000); return 1;
}

static int info_uptime(lua_State *L)
{
    lua_system_push_uint(L, esp_timer_get_time() / 1000);
    return 1;
}

void lua_system_add_details(lua_State *L, int table, int sections)
{
    static const struct {
        const char *name;
        const char *field;
        lua_CFunction read;
    } queries[] = {
        {"chip", "chip", info_chip}, {"version", "version", info_version}, {"memory", "memory", info_memory},
        {"wifi", "wifi", info_wifi}, {"ip", "ip", info_ip}, {"cpu", "cpu", info_cpu}, {"uptime", "uptime_ms", info_uptime},
    };
    const size_t count = sizeof(queries) / sizeof(queries[0]);
    table = lua_absindex(L, table);
    bool selected[sizeof(queries) / sizeof(queries[0])] = {0};
    if (sections) {
        sections = lua_absindex(L, sections);
        size_t length = lua_rawlen(L, sections), entries = 0;
        luaL_argcheck(L, length > 0 && length <= count, 1, "sections must be a nonempty array of system sections");
        lua_pushnil(L);
        while (lua_next(L, sections)) {
            luaL_argcheck(L, lua_isinteger(L, -2) && lua_tointeger(L, -2) > 0 && (uint64_t)lua_tointeger(L, -2) <= length, 1, "sections must be an array");
            luaL_checktype(L, -1, LUA_TSTRING); size_t bytes; const char *name = lua_tolstring(L, -1, &bytes); bool found = false;
            for (size_t i = 0; i < count; ++i) {
                if (strlen(queries[i].name) == bytes && !memcmp(name, queries[i].name, bytes)) {
                    selected[i] = true;
                    found = true;
                    break;
                }
            }
            luaL_argcheck(L, found, 1, "unknown system section"); ++entries; lua_pop(L, 1);
        }
        luaL_argcheck(L, entries == length, 1, "sections must be dense");
    }
    for (size_t i = 0; i < count; ++i) {
        if (!sections || selected[i]) {
            queries[i].read(L);
            lua_setfield(L, table, queries[i].field);
        }
    }
    lua_pushboolean(L, claw_time_sync_is_valid()); lua_setfield(L, table, "time_valid");
}
