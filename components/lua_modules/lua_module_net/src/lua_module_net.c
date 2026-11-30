/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_net.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_value.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "lwip/inet.h"
#include "lwip/ip_addr.h"
#include "lwip/netdb.h"
#include "lwip/opt.h"
#include "ping/ping_sock.h"

#define NET_HOST_MAX_LEN           253
#define NET_MAC_TEXT_SIZE          18
#define NET_IF_RESERVE             2
#define NET_IF_NAME_LEN            16
#define NET_HOSTNAME_LEN           33
#define NET_DNS_MAX                2
#define NET_RESOLVE_MAX            8
#define NET_PING_COUNT_DEFAULT     4
#define NET_PING_COUNT_MAX         20
#define NET_PING_INTERVAL_DEFAULT  1000
#define NET_PING_INTERVAL_MIN      100
#define NET_PING_INTERVAL_MAX      10000
#define NET_PING_TIMEOUT_DEFAULT   1000
#define NET_PING_TIMEOUT_MIN       100
#define NET_PING_TIMEOUT_MAX       10000
#define NET_PING_SIZE_DEFAULT      56
#define NET_PING_SIZE_MAX          1400
#define NET_PING_POLL_MS           20
#define NET_PING_END_GRACE_MS      1000

typedef struct {
    uint32_t time_ms;
    uint32_t bytes;
    uint8_t ttl;
    bool sent;
    bool replied;
} net_ping_reply_t;

typedef enum {
    NET_PING_RUNNING,
    NET_PING_DONE,      /*!< Session ended; the Lua task owns and frees the context */
    NET_PING_ABANDONED, /*!< Lua task gave up; on_ping_end frees the context */
} net_ping_state_t;

// Written by the esp_ping task; read by the Lua task only after the state becomes NET_PING_DONE.
typedef struct {
    net_ping_reply_t replies[NET_PING_COUNT_MAX];
    uint32_t transmitted;
    uint32_t received;
    uint32_t duration_ms;
    atomic_int state;
} net_ping_ctx_t;

// Copied in the TCP/IP task so the Lua side never touches an interface that may be destroyed.
typedef struct {
    char key[NET_IF_NAME_LEN];
    char desc[NET_IF_NAME_LEN];
    char hostname[NET_HOSTNAME_LEN];
    bool up;
    bool is_default;
    bool has_mac;
    uint8_t mac[6];
    esp_netif_ip_info_t ip4;
    int dns_count;
    esp_ip_addr_t dns[NET_DNS_MAX];
#if CONFIG_LWIP_IPV6
    int ip6_count;
    esp_ip6_addr_t ip6[LWIP_IPV6_NUM_ADDRESSES];
#endif
} net_if_t;

typedef struct {
    net_if_t *items;
    size_t capacity;
    size_t count;
} net_if_list_t;

static const char *net_check_host(lua_State *L, int index)
{
    size_t length = 0;
    const char *host = luaL_checklstring(L, index, &length);
    luaL_argcheck(L, length > 0 && length <= NET_HOST_MAX_LEN && strlen(host) == length, index, "host must be 1..253 bytes");
    return host;
}

static uint32_t net_opt_uint(lua_State *L, int options, const char *name, uint32_t def, uint32_t min, uint32_t max)
{
    if (lua_isnoneornil(L, options)) {
        return def;
    }
    lua_getfield(L, options, name);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return def;
    }
    int valid = 0;
    lua_Integer value = lua_tointegerx(L, -1, &valid);
    if (!valid || value < (lua_Integer)min || value > (lua_Integer)max) {
        luaL_argerror(L, options, lua_pushfstring(L, "%s must be an integer in %d..%d", name, (int)min, (int)max));
    }
    lua_pop(L, 1);
    return (uint32_t)value;
}

static bool net_sockaddr_to_ip(const struct sockaddr *address, ip_addr_t *out)
{
    memset(out, 0, sizeof(*out));
    if (address->sa_family == AF_INET) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)address;
        IP_SET_TYPE_VAL(*out, IPADDR_TYPE_V4);
        inet_addr_to_ip4addr(ip_2_ip4(out), &in->sin_addr);
        return true;
    }
#if LWIP_IPV6
    if (address->sa_family == AF_INET6) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)address;
        IP_SET_TYPE_VAL(*out, IPADDR_TYPE_V6);
        inet6_addr_to_ip6addr(ip_2_ip6(out), &in6->sin6_addr);
        return true;
    }
#endif
    return false;
}

// Blocks in lwIP DNS for at most its configured retry window; it cannot be cancelled.
static int net_lookup(const char *host, struct addrinfo **result)
{
    const struct addrinfo hints = {.ai_family = AF_UNSPEC};
    return getaddrinfo(host, NULL, &hints, result);
}

static int net_lookup_error(lua_State *L, const char *host, int code)
{
    char message[NET_HOST_MAX_LEN + 48];
    snprintf(message, sizeof(message), "cannot resolve %s (error %d)", host, code);
    return claw_lua_module_error(L, "resolve_failed", message);
}

static int lua_module_net_resolve(lua_State *L)
{
    const char *host = net_check_host(L, 1);
    if (claw_lua_runtime_stop_requested(L)) {
        return luaL_error(L, "stop requested");
    }
    struct addrinfo *result = NULL;
    int code = net_lookup(host, &result);
    if (code != 0 || !result) {
        return net_lookup_error(L, host, code);
    }
    // Copy addresses before any Lua allocation so a memory error cannot leak the lwIP list.
    char addresses[NET_RESOLVE_MAX][IPADDR_STRLEN_MAX];
    size_t count = 0;
    for (struct addrinfo *entry = result; entry && count < NET_RESOLVE_MAX; entry = entry->ai_next) {
        ip_addr_t address;
        if (net_sockaddr_to_ip(entry->ai_addr, &address) && ipaddr_ntoa_r(&address, addresses[count], IPADDR_STRLEN_MAX)) {
            ++count;
        }
    }
    freeaddrinfo(result);
    claw_lua_json_new_array(L);
    for (size_t i = 0; i < count; ++i) {
        lua_pushstring(L, addresses[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

static void net_ping_on_reply(esp_ping_handle_t handle, void *args, bool replied)
{
    net_ping_ctx_t *ctx = args;
    uint16_t seq = 0;
    if (esp_ping_get_profile(handle, ESP_PING_PROF_SEQNO, &seq, sizeof(seq)) != ESP_OK || seq == 0 || seq > NET_PING_COUNT_MAX) {
        return;
    }
    net_ping_reply_t *reply = &ctx->replies[seq - 1];
    reply->sent = true;
    reply->replied = replied;
    if (replied) {
        esp_ping_get_profile(handle, ESP_PING_PROF_TTL, &reply->ttl, sizeof(reply->ttl));
        esp_ping_get_profile(handle, ESP_PING_PROF_SIZE, &reply->bytes, sizeof(reply->bytes));
        esp_ping_get_profile(handle, ESP_PING_PROF_TIMEGAP, &reply->time_ms, sizeof(reply->time_ms));
    }
}

static void net_ping_on_success(esp_ping_handle_t handle, void *args)
{
    net_ping_on_reply(handle, args, true);
}

static void net_ping_on_timeout(esp_ping_handle_t handle, void *args)
{
    net_ping_on_reply(handle, args, false);
}

static void net_ping_on_end(esp_ping_handle_t handle, void *args)
{
    net_ping_ctx_t *ctx = args;
    esp_ping_get_profile(handle, ESP_PING_PROF_REQUEST, &ctx->transmitted, sizeof(ctx->transmitted));
    esp_ping_get_profile(handle, ESP_PING_PROF_REPLY, &ctx->received, sizeof(ctx->received));
    esp_ping_get_profile(handle, ESP_PING_PROF_DURATION, &ctx->duration_ms, sizeof(ctx->duration_ms));
    int expected = NET_PING_RUNNING;
    if (!atomic_compare_exchange_strong(&ctx->state, &expected, NET_PING_DONE)) {
        free(ctx);
    }
}

static void net_ping_push_result(lua_State *L, const char *host, const char *address, const net_ping_ctx_t *ctx, uint32_t count)
{
    uint32_t min = UINT32_MAX, max = 0;
    uint64_t sum = 0;
    lua_createtable(L, 0, 10);
    lua_pushstring(L, host);
    lua_setfield(L, -2, "host");
    lua_pushstring(L, address);
    lua_setfield(L, -2, "address");
    claw_lua_json_new_array(L);
    lua_Integer length = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const net_ping_reply_t *reply = &ctx->replies[i];
        if (!reply->sent) {
            continue;
        }
        lua_createtable(L, 0, 5);
        lua_pushinteger(L, (lua_Integer)i + 1);
        lua_setfield(L, -2, "seq");
        lua_pushboolean(L, reply->replied);
        lua_setfield(L, -2, "replied");
        if (reply->replied) {
            lua_pushinteger(L, reply->time_ms);
            lua_setfield(L, -2, "time_ms");
            // esp_ping reports TTL only for IPv4 replies; a received IPv4 reply never carries 0.
            if (reply->ttl) {
                lua_pushinteger(L, reply->ttl);
                lua_setfield(L, -2, "ttl");
            }
            lua_pushinteger(L, (lua_Integer)reply->bytes);
            lua_setfield(L, -2, "bytes");
            min = reply->time_ms < min ? reply->time_ms : min;
            max = reply->time_ms > max ? reply->time_ms : max;
            sum += reply->time_ms;
        }
        lua_rawseti(L, -2, ++length);
    }
    lua_setfield(L, -2, "replies");
    lua_pushinteger(L, (lua_Integer)ctx->transmitted);
    lua_setfield(L, -2, "transmitted");
    lua_pushinteger(L, (lua_Integer)ctx->received);
    lua_setfield(L, -2, "received");
    lua_pushnumber(L, ctx->transmitted ? 100.0 * (double)(ctx->transmitted - ctx->received) / (double)ctx->transmitted : 0.0);
    lua_setfield(L, -2, "loss_percent");
    lua_pushinteger(L, (lua_Integer)ctx->duration_ms);
    lua_setfield(L, -2, "time_ms");
    if (ctx->received) {
        lua_pushinteger(L, min);
        lua_setfield(L, -2, "min_ms");
        lua_pushnumber(L, (double)sum / (double)ctx->received);
        lua_setfield(L, -2, "avg_ms");
        lua_pushinteger(L, max);
        lua_setfield(L, -2, "max_ms");
    }
}

static int lua_module_net_ping(lua_State *L)
{
    const char *host = net_check_host(L, 1);
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
    }
    esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
    config.count = net_opt_uint(L, 2, "count", NET_PING_COUNT_DEFAULT, 1, NET_PING_COUNT_MAX);
    config.interval_ms = net_opt_uint(L, 2, "interval_ms", NET_PING_INTERVAL_DEFAULT, NET_PING_INTERVAL_MIN, NET_PING_INTERVAL_MAX);
    config.timeout_ms = net_opt_uint(L, 2, "timeout_ms", NET_PING_TIMEOUT_DEFAULT, NET_PING_TIMEOUT_MIN, NET_PING_TIMEOUT_MAX);
    config.data_size = net_opt_uint(L, 2, "size", NET_PING_SIZE_DEFAULT, 0, NET_PING_SIZE_MAX);
    if (claw_lua_runtime_stop_requested(L)) {
        return luaL_error(L, "stop requested");
    }

    struct addrinfo *result = NULL;
    int code = net_lookup(host, &result);
    if (code != 0 || !result) {
        return net_lookup_error(L, host, code);
    }
    bool converted = net_sockaddr_to_ip(result->ai_addr, &config.target_addr);
    freeaddrinfo(result);
    char address[IPADDR_STRLEN_MAX];
    if (!converted || !ipaddr_ntoa_r(&config.target_addr, address, sizeof(address))) {
        return claw_lua_module_error(L, "resolve_failed", "unsupported address family");
    }

    net_ping_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        return claw_lua_module_error(L, "no_memory", "no memory for ping session");
    }
    atomic_init(&ctx->state, NET_PING_RUNNING);
    const esp_ping_callbacks_t callbacks = {
        .cb_args = ctx,
        .on_ping_success = net_ping_on_success,
        .on_ping_timeout = net_ping_on_timeout,
        .on_ping_end = net_ping_on_end,
    };
    esp_ping_handle_t session = NULL;
    esp_err_t err = esp_ping_new_session(&config, &callbacks, &session);
    if (err == ESP_OK) {
        err = esp_ping_start(session);
        if (err != ESP_OK) {
            esp_ping_delete_session(session);
        }
    }
    if (err != ESP_OK) {
        free(ctx);
        return claw_lua_module_error(L, "ping_failed", esp_err_to_name(err));
    }

    // Wait for on_ping_end: the session task owns ctx until then, also after a stop request.
    uint64_t budget_ms = (uint64_t)config.count * (config.interval_ms + config.timeout_ms) + NET_PING_END_GRACE_MS;
    uint64_t waited_ms = 0;
    bool interrupted = false;
    while (atomic_load(&ctx->state) != NET_PING_DONE) {
        if (!interrupted && (claw_lua_runtime_remaining_ms(L, 1) == 0 || waited_ms > budget_ms)) {
            esp_ping_stop(session);
            interrupted = true;
            budget_ms = waited_ms + config.interval_ms + config.timeout_ms + NET_PING_END_GRACE_MS;
        } else if (interrupted && waited_ms > budget_ms) {
            int expected = NET_PING_RUNNING;
            if (atomic_compare_exchange_strong(&ctx->state, &expected, NET_PING_ABANDONED)) {
                // on_ping_end of the still-running session frees ctx.
                esp_ping_delete_session(session);
                return luaL_error(L, "ping session did not stop");
            }
        }
        vTaskDelay(pdMS_TO_TICKS(NET_PING_POLL_MS));
        waited_ms += NET_PING_POLL_MS;
    }
    esp_ping_delete_session(session);
    if (interrupted) {
        free(ctx);
        return luaL_error(L, "ping interrupted: job stopped or deadline reached");
    }
    // Copy so a Lua memory error while building the result cannot leak ctx.
    net_ping_ctx_t copy = *ctx;
    free(ctx);
    net_ping_push_result(L, host, address, &copy, config.count);
    return 1;
}

static void net_copy_text(char *dst, size_t size, const char *src)
{
    snprintf(dst, size, "%s", src ? src : "");
}

// Runs in the TCP/IP task, where the interface list cannot change underneath the walk.
static esp_err_t net_collect_ifs(void *ctx)
{
    net_if_list_t *list = ctx;
    esp_netif_t *default_netif = esp_netif_get_default_netif();
    for (esp_netif_t *netif = esp_netif_next_unsafe(NULL); netif && list->count < list->capacity;
            netif = esp_netif_next_unsafe(netif)) {
        net_if_t *item = &list->items[list->count++];
        net_copy_text(item->key, sizeof(item->key), esp_netif_get_ifkey(netif));
        net_copy_text(item->desc, sizeof(item->desc), esp_netif_get_desc(netif));
        const char *hostname = NULL;
        if (esp_netif_get_hostname(netif, &hostname) == ESP_OK) {
            net_copy_text(item->hostname, sizeof(item->hostname), hostname);
        }
        item->up = esp_netif_is_netif_up(netif);
        item->is_default = netif == default_netif;
        item->has_mac = esp_netif_get_mac(netif, item->mac) == ESP_OK;
        if (esp_netif_get_ip_info(netif, &item->ip4) != ESP_OK) {
            memset(&item->ip4, 0, sizeof(item->ip4));
        }
        const esp_netif_dns_type_t dns_types[NET_DNS_MAX] = {ESP_NETIF_DNS_MAIN, ESP_NETIF_DNS_BACKUP};
        for (size_t i = 0; i < NET_DNS_MAX; ++i) {
            esp_netif_dns_info_t dns = {0};
            if (esp_netif_get_dns_info(netif, dns_types[i], &dns) == ESP_OK) {
                item->dns[item->dns_count++] = dns.ip;
            }
        }
#if CONFIG_LWIP_IPV6
        item->ip6_count = esp_netif_get_all_ip6(netif, item->ip6);
#endif
    }
    return ESP_OK;
}

static void net_push_ip_field(lua_State *L, const char *name, const esp_ip4_addr_t *address)
{
    char text[IPADDR_STRLEN_MAX];
    snprintf(text, sizeof(text), IPSTR, IP2STR(address));
    lua_pushstring(L, text);
    lua_setfield(L, -2, name);
}

static bool net_format_esp_ip(const esp_ip_addr_t *address, char *text, size_t size)
{
    if (address->type == ESP_IPADDR_TYPE_V4 && address->u_addr.ip4.addr) {
        snprintf(text, size, IPSTR, IP2STR(&address->u_addr.ip4));
        return true;
    }
#if CONFIG_LWIP_IPV6
    if (address->type == ESP_IPADDR_TYPE_V6) {
        snprintf(text, size, IPV6STR, IPV62STR(address->u_addr.ip6));
        return true;
    }
#endif
    return false;
}

static void net_push_text_field(lua_State *L, const char *name, const char *text)
{
    if (text[0]) {
        lua_pushstring(L, text);
        lua_setfield(L, -2, name);
    }
}

static void net_format_mac(const uint8_t mac[6], char text[NET_MAC_TEXT_SIZE])
{
    snprintf(text, NET_MAC_TEXT_SIZE, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static void net_push_interface(lua_State *L, const net_if_t *item)
{
    char text[IPADDR_STRLEN_MAX];
    lua_createtable(L, 0, 12);
    lua_pushstring(L, item->key);
    lua_setfield(L, -2, "key");
    net_push_text_field(L, "desc", item->desc);
    lua_pushboolean(L, item->up);
    lua_setfield(L, -2, "up");
    lua_pushboolean(L, item->is_default);
    lua_setfield(L, -2, "default");
    if (item->has_mac) {
        char mac[NET_MAC_TEXT_SIZE];
        net_format_mac(item->mac, mac);
        net_push_text_field(L, "mac", mac);
    }
    net_push_text_field(L, "hostname", item->hostname);
    if (item->ip4.ip.addr) {
        net_push_ip_field(L, "ip", &item->ip4.ip);
        net_push_ip_field(L, "netmask", &item->ip4.netmask);
        net_push_ip_field(L, "gateway", &item->ip4.gw);
    }
    claw_lua_json_new_array(L);
    lua_Integer dns_count = 0;
    for (int i = 0; i < item->dns_count; ++i) {
        if (net_format_esp_ip(&item->dns[i], text, sizeof(text))) {
            lua_pushstring(L, text);
            lua_rawseti(L, -2, ++dns_count);
        }
    }
    lua_setfield(L, -2, "dns");
#if CONFIG_LWIP_IPV6
    claw_lua_json_new_array(L);
    for (int i = 0; i < item->ip6_count; ++i) {
        snprintf(text, sizeof(text), IPV6STR, IPV62STR(item->ip6[i]));
        lua_pushstring(L, text);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "ipv6");
#endif
}

static int lua_module_net_ifinfo(lua_State *L)
{
    size_t present = esp_netif_get_nr_of_ifs();
    net_if_list_t list = {.capacity = present + NET_IF_RESERVE};
    // Userdata keeps the copy owned by the Lua GC if building the result raises.
    list.items = lua_newuserdatauv(L, list.capacity * sizeof(*list.items), 0);
    memset(list.items, 0, list.capacity * sizeof(*list.items));
    // Without any interface the TCP/IP task may not exist yet.
    if (!present || esp_netif_tcpip_exec(net_collect_ifs, &list) != ESP_OK) {
        list.count = 0;
    }
    claw_lua_json_new_array(L);
    for (size_t i = 0; i < list.count; ++i) {
        net_push_interface(L, &list.items[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_remove(L, -2);
    return 1;
}

static const char *net_auth_name(wifi_auth_mode_t mode)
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

static int lua_module_net_wifi(lua_State *L)
{
    wifi_ap_record_t *ap = lua_newuserdatauv(L, sizeof(*ap), 0);
    memset(ap, 0, sizeof(*ap));
    bool connected = esp_wifi_sta_get_ap_info(ap) == ESP_OK;
    lua_createtable(L, 0, 6);
    lua_pushboolean(L, connected);
    lua_setfield(L, -2, "connected");
    if (connected) {
        char bssid[NET_MAC_TEXT_SIZE];
        net_format_mac(ap->bssid, bssid);
        lua_pushlstring(L, (const char *)ap->ssid, strnlen((const char *)ap->ssid, sizeof(ap->ssid)));
        lua_setfield(L, -2, "ssid");
        lua_pushstring(L, bssid);
        lua_setfield(L, -2, "bssid");
        lua_pushinteger(L, ap->rssi);
        lua_setfield(L, -2, "rssi");
        lua_pushinteger(L, ap->primary);
        lua_setfield(L, -2, "channel");
        lua_pushstring(L, net_auth_name(ap->authmode));
        lua_setfield(L, -2, "auth_mode");
    }
    lua_remove(L, -2);
    return 1;
}

int luaopen_net(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"resolve", lua_module_net_resolve},
        {"ping", lua_module_net_ping},
        {"ifinfo", lua_module_net_ifinfo},
        {"wifi", lua_module_net_wifi},
        {NULL, NULL},
    };
    luaL_newlib(L, funcs);
    return 1;
}

esp_err_t lua_module_net_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "net", luaopen_net, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_net_desc, "net", lua_module_net_register);
