/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_internal.h"
#include <stdio.h>
#include <string.h>
#include "claw_lua_value.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "lauxlib.h"
#include "sdkconfig.h"

#define SYSTEM_NETIF_RESERVE 2
#define SYSTEM_NETIF_NAME_LEN 16
#define SYSTEM_IP4_TEXT_LEN 16
#if CONFIG_LWIP_IPV6
#define SYSTEM_IP6_MAX CONFIG_LWIP_IPV6_NUM_ADDRESSES
#define SYSTEM_IP6_TEXT_LEN 40
#endif

typedef struct {
    char key[SYSTEM_NETIF_NAME_LEN];
    char desc[SYSTEM_NETIF_NAME_LEN];
    bool up;
    bool has_mac;
    uint8_t mac[6];
    esp_netif_ip_info_t ip4;
#if CONFIG_LWIP_IPV6
    int ip6_count;
    esp_ip6_addr_t ip6[SYSTEM_IP6_MAX];
#endif
} system_netif_t;

typedef struct {
    system_netif_t *items;
    size_t capacity;
    size_t count;
} system_netif_list_t;

static void system_copy_name(char *dst, const char *src)
{
    snprintf(dst, SYSTEM_NETIF_NAME_LEN, "%s", src ? src : "");
}

// Runs in the TCP/IP task, where the interface list cannot change underneath the walk.
static esp_err_t system_collect_netifs(void *ctx)
{
    system_netif_list_t *list = ctx;
    for (esp_netif_t *netif = esp_netif_next_unsafe(NULL); netif && list->count < list->capacity;
            netif = esp_netif_next_unsafe(netif)) {
        system_netif_t *item = &list->items[list->count++];
        system_copy_name(item->key, esp_netif_get_ifkey(netif));
        system_copy_name(item->desc, esp_netif_get_desc(netif));
        item->up = esp_netif_is_netif_up(netif);
        item->has_mac = esp_netif_get_mac(netif, item->mac) == ESP_OK;
        if (esp_netif_get_ip_info(netif, &item->ip4) != ESP_OK) {
            memset(&item->ip4, 0, sizeof(item->ip4));
        }
#if CONFIG_LWIP_IPV6
        item->ip6_count = esp_netif_get_all_ip6(netif, item->ip6);
#endif
    }
    return ESP_OK;
}

static void system_set_ip4(lua_State *L, const char *field, const esp_ip4_addr_t *address)
{
    char text[SYSTEM_IP4_TEXT_LEN];
    snprintf(text, sizeof(text), IPSTR, IP2STR(address));
    system_set_text(L, field, text);
}

static void system_push_netif(lua_State *L, const system_netif_t *item)
{
    lua_createtable(L, 0, 6);
    system_set_text(L, "key", item->key);
    system_set_text(L, "desc", item->desc);
    system_set_bool(L, "up", item->up);
    if (item->has_mac) {
        char mac[SYSTEM_MAC_TEXT_LEN];
        system_format_mac(item->mac, mac);
        system_set_text(L, "mac", mac);
    }
    if (item->ip4.ip.addr) {
        lua_createtable(L, 0, 3);
        system_set_ip4(L, "address", &item->ip4.ip);
        system_set_ip4(L, "netmask", &item->ip4.netmask);
        system_set_ip4(L, "gateway", &item->ip4.gw);
        lua_setfield(L, -2, "ipv4");
    }
#if CONFIG_LWIP_IPV6
    if (item->ip6_count > 0) {
        claw_lua_json_new_array(L);
        for (int i = 0; i < item->ip6_count; ++i) {
            char text[SYSTEM_IP6_TEXT_LEN];
            snprintf(text, sizeof(text), IPV6STR, IPV62STR(item->ip6[i]));
            lua_pushstring(L, text);
            lua_rawseti(L, -2, i + 1);
        }
        lua_setfield(L, -2, "ipv6");
    }
#endif
}

static int system_push_netifs(lua_State *L)
{
    size_t present = esp_netif_get_nr_of_ifs();
    system_netif_list_t list = {.capacity = present + SYSTEM_NETIF_RESERVE};
    list.items = lua_newuserdatauv(L, list.capacity * sizeof(*list.items), 0);
    memset(list.items, 0, list.capacity * sizeof(*list.items));
    // Without any interface the TCP/IP task may not exist yet.
    if (!present || esp_netif_tcpip_exec(system_collect_netifs, &list) != ESP_OK) {
        list.count = 0;
    }
    claw_lua_json_new_array(L);
    for (size_t i = 0; i < list.count; ++i) {
        system_push_netif(L, &list.items[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_remove(L, -2);
    return 1;
}

static const char *system_auth_name(wifi_auth_mode_t mode)
{
    switch (mode) {
    case WIFI_AUTH_OPEN:
        return "open";
    case WIFI_AUTH_WEP:
        return "wep";
    case WIFI_AUTH_WPA_PSK:
        return "wpa_psk";
    case WIFI_AUTH_WPA2_PSK:
        return "wpa2_psk";
    case WIFI_AUTH_WPA_WPA2_PSK:
        return "wpa_wpa2_psk";
    case WIFI_AUTH_WPA2_ENTERPRISE:
        return "wpa2_enterprise";
    case WIFI_AUTH_WPA3_PSK:
        return "wpa3_psk";
    case WIFI_AUTH_WPA2_WPA3_PSK:
        return "wpa2_wpa3_psk";
    case WIFI_AUTH_WAPI_PSK:
        return "wapi_psk";
    default:
        return "unknown";
    }
}

static int system_push_wifi(lua_State *L)
{
    wifi_ap_record_t *ap = lua_newuserdatauv(L, sizeof(*ap), 0);
    memset(ap, 0, sizeof(*ap));
    bool connected = esp_wifi_sta_get_ap_info(ap) == ESP_OK;
    lua_createtable(L, 0, 6);
    system_set_bool(L, "connected", connected);
    if (connected) {
        char bssid[SYSTEM_MAC_TEXT_LEN];
        system_format_mac(ap->bssid, bssid);
        lua_pushlstring(L, (const char *)ap->ssid, strnlen((const char *)ap->ssid, sizeof(ap->ssid)));
        lua_setfield(L, -2, "ssid");
        system_set_text(L, "bssid", bssid);
        lua_pushinteger(L, ap->rssi);
        lua_setfield(L, -2, "rssi");
        system_set_count(L, "channel", ap->primary);
        system_set_text(L, "auth_mode", system_auth_name(ap->authmode));
    }
    lua_remove(L, -2);
    return 1;
}

void system_add_net(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"netifs", system_push_netifs},
        {"wifi", system_push_wifi},
        {NULL, NULL},
    };
    luaL_setfuncs(L, funcs, 0);
}
