/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wifi_manager.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

static const char *TAG = "wifi_manager";

#define WIFI_CONNECTED_BIT            BIT0
#define WIFI_APPLY_TEST_MS            20000
#define WIFI_LISTENER_MAX             4
#define WIFI_AP_SSID_SUFFIX_LEN       7 /* "-XXXXXX" from the last three MAC bytes */
#define WIFI_AP_CHANNEL_MAX           13
#define WIFI_IP_UNSET                 "0.0.0.0"
#define WIFI_AP_IP_DEFAULT            "192.168.4.1"
#define WIFI_AP_BEHAVIOR_KEEP         "keep"
#define WIFI_AP_BEHAVIOR_CLOSE_ON_STA "close_on_sta"
#define WIFI_RETRY_MS 10000

typedef enum {
    WM_STATE_OFF = 0,
    WM_STATE_APSTA,        /* STA stays idle until credentials are configured. */
    WM_STATE_STA_ONLY,     /* STA connected + close_on_sta closed the AP. */
} wifi_mode_state_t;

typedef struct {
    wifi_manager_event_cb_t cb;
    void *ctx;
} wifi_listener_t;

typedef enum {
    WM_EVT_STATION_TIMER = 1,
} wm_internal_event_id_t;

ESP_EVENT_DEFINE_BASE(WIFI_MANAGER_INTERNAL_EVENT);

struct wifi_manager_t {
    wifi_manager_config_t config;
    char ap_ssid_prefix[WIFI_MANAGER_SSID_SIZE];
    SemaphoreHandle_t op_lock;       // Serializes start, apply, mode changes, timer recovery and scan
    SemaphoreHandle_t state_lock;    // Guards the runtime state below; never held across esp_wifi calls or listeners
    SemaphoreHandle_t listener_lock; // Held while listeners run
    EventGroupHandle_t events;
    esp_timer_handle_t reconnect_timer;
    esp_netif_t *sta_netif;
    esp_netif_t *ap_netif;
    esp_event_handler_instance_t wifi_handler;
    esp_event_handler_instance_t got_ip_handler;
    esp_event_handler_instance_t lost_ip_handler;
    esp_event_handler_instance_t internal_handler;
    bool wifi_initialized;
    bool started; // Accessed under op_lock only
    wifi_listener_t listeners[WIFI_LISTENER_MAX];
    // Runtime state guarded by state_lock; op_lock holders are the only writers of settings.
    wifi_settings_t settings;
    wifi_settings_t pending_install; // Retained only while the saved credentials cannot be installed.
    bool retry_install;
    bool waiting_for_ip; // Timer expiry means address timeout rather than a new connection attempt.
    bool ip_timeout_disconnect; // Set when the IP watchdog initiated disconnect; consumed on disconnect event.
    bool reconfigure_disconnect; // Set when configure() initiated disconnect; ignore its stale ASSOC_LEAVE.
    bool ap_sync_pending;       // Deferred SoftAP mode sync drained when op_lock is released.
    wifi_mode_state_t mode;
    bool connected;
    bool ap_active;
    bool sta_configured;
    bool testing;
    uint16_t test_reason;
    uint16_t last_disconnect_reason;
    esp_err_t sta_error;
    char sta_ip[WIFI_MANAGER_IP_STR_SIZE];
    char connected_ssid[WIFI_MANAGER_SSID_SIZE];
    char ap_ip[WIFI_MANAGER_IP_STR_SIZE];
    char ap_ssid[WIFI_MANAGER_SSID_SIZE];
};

// The Wi-Fi driver and its default netifs are process-wide hardware resources.
static atomic_bool s_instance_claimed;

static const char *wifi_mode_name(wifi_mode_state_t mode)
{
    switch (mode) {
    case WM_STATE_APSTA:        return "apsta";
    case WM_STATE_STA_ONLY:     return "sta_only";
    default:                    return "off";
    }
}

static void state_lock(wifi_manager_handle_t handle)
{
    xSemaphoreTake(handle->state_lock, portMAX_DELAY);
}

static void state_unlock(wifi_manager_handle_t handle)
{
    xSemaphoreGive(handle->state_lock);
}

static void dispatch(wifi_manager_handle_t handle, wifi_manager_event_id_t id, uint16_t reason)
{
    const wifi_manager_event_t event = {.id = id, .reason = reason};
    xSemaphoreTake(handle->listener_lock, portMAX_DELAY);
    for (size_t i = 0; i < WIFI_LISTENER_MAX; ++i) {
        if (handle->listeners[i].cb) {
            handle->listeners[i].cb(&event, handle->listeners[i].ctx);
        }
    }
    xSemaphoreGive(handle->listener_lock);
}

static bool close_on_sta(const wifi_settings_t *settings)
{
    return strcmp(settings->ap_behavior, WIFI_AP_BEHAVIOR_CLOSE_ON_STA) == 0;
}

// Composes the SoftAP SSID from the settings held by the caller and stores it in the state.
static void compose_ap_ssid(wifi_manager_handle_t handle, const wifi_settings_t *settings)
{
    char ssid[WIFI_MANAGER_SSID_SIZE];
    if (settings->ap_ssid[0] != '\0') {
        strlcpy(ssid, settings->ap_ssid, sizeof(ssid));
        ESP_LOGI(TAG, "Custom AP SSID: %s", ssid);
    } else {
        uint8_t mac[6] = {0};
        // esp_wifi_get_mac maps to the basic GetMACAddress RPC on hosted targets, which every co-processor firmware answers.
        esp_err_t ret = esp_wifi_get_mac(WIFI_IF_AP, mac);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Failed to get AP MAC address: %s", esp_err_to_name(ret));
        }
        snprintf(ssid, sizeof(ssid), "%s-%02X%02X%02X", handle->config.ap_ssid_prefix, mac[3], mac[4], mac[5]);
        ESP_LOGI(TAG, "Provisioning AP SSID: %s", ssid);
    }
    state_lock(handle);
    strlcpy(handle->ap_ssid, ssid, sizeof(handle->ap_ssid));
    state_unlock(handle);
}

static esp_err_t apply_ap_config(wifi_manager_handle_t handle, const wifi_settings_t *settings)
{
    wifi_config_t *ap_cfg = calloc(1, sizeof(*ap_cfg));
    if (!ap_cfg) {
        return ESP_ERR_NO_MEM;
    }
    state_lock(handle);
    ap_cfg->ap.ssid_len = strlen(handle->ap_ssid);
    memcpy(ap_cfg->ap.ssid, handle->ap_ssid, ap_cfg->ap.ssid_len);
    if (settings->ap_password[0] != '\0') {
        ap_cfg->ap.authmode = WIFI_AUTH_WPA2_PSK;
        strlcpy((char *)ap_cfg->ap.password, settings->ap_password, sizeof(ap_cfg->ap.password));
    } else {
        ap_cfg->ap.authmode = WIFI_AUTH_OPEN;
    }
    state_unlock(handle);
    ap_cfg->ap.channel = handle->config.ap_channel;
    ap_cfg->ap.max_connection = handle->config.ap_max_conn;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_AP, ap_cfg);
    free(ap_cfg);
    return err;
}

static void refresh_ap_ip(wifi_manager_handle_t handle)
{
    esp_netif_ip_info_t ip_info = {0};
    if (esp_netif_get_ip_info(handle->ap_netif, &ip_info) != ESP_OK || ip_info.ip.addr == 0) {
        return;
    }
    state_lock(handle);
    snprintf(handle->ap_ip, sizeof(handle->ap_ip), IPSTR, IP2STR(&ip_info.ip));
    state_unlock(handle);
}

// Serialize timer changes with disconnect and GOT_IP events. Start the watchdog before
// calling the driver so even a synchronous failure or a missing DHCP event has a deadline.
static void schedule_station_state_locked(wifi_manager_handle_t handle, bool waiting_for_ip)
{
    esp_timer_stop(handle->reconnect_timer);
    handle->waiting_for_ip = waiting_for_ip;
    uint32_t delay_ms = waiting_for_ip ? WIFI_APPLY_TEST_MS : WIFI_RETRY_MS;
    esp_err_t err = esp_timer_start_once(handle->reconnect_timer, (uint64_t)delay_ms * 1000ULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to arm station timer: %s", esp_err_to_name(err));
    }
}

static esp_err_t connect_station(wifi_manager_handle_t handle)
{
    state_lock(handle);
    if (!handle->sta_configured || handle->connected) {
        state_unlock(handle);
        return ESP_OK;
    }
    schedule_station_state_locked(handle, true);
    state_unlock(handle);
    esp_err_t err = esp_wifi_connect();
    if (err == ESP_OK || err == ESP_ERR_WIFI_CONN) {
        return ESP_OK;
    }
    state_lock(handle);
    if (handle->sta_configured && !handle->connected) {
        schedule_station_state_locked(handle, false);
    }
    state_unlock(handle);
    return err;
}

static void sync_ap_mode_op_locked(wifi_manager_handle_t handle)
{
    state_lock(handle);
    bool should_close = handle->connected && !handle->testing && close_on_sta(&handle->settings) &&
                        handle->mode == WM_STATE_APSTA && handle->ap_active;
    bool should_reopen = handle->sta_configured && !handle->connected && handle->mode == WM_STATE_STA_ONLY;
    state_unlock(handle);
    if (should_close) {
        ESP_LOGI(TAG, "STA connected, closing AP per ap_behavior=close_on_sta");
        esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err == ESP_OK) {
            state_lock(handle);
            handle->ap_active = false;
            handle->mode = WM_STATE_STA_ONLY;
            state_unlock(handle);
        } else {
            ESP_LOGW(TAG, "Failed to switch to STA-only mode: %s", esp_err_to_name(err));
        }
    } else if (should_reopen) {
        ESP_LOGI(TAG, "Reopening AP after STA disconnect (was closed via close_on_sta)");
        esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
        if (err == ESP_OK) {
            state_lock(handle);
            handle->mode = WM_STATE_APSTA;
            state_unlock(handle);
        } else {
            ESP_LOGW(TAG, "Failed to reopen AP: %s", esp_err_to_name(err));
        }
    }
}

// Drain deferred SoftAP mode syncs before releasing op_lock so event handlers never spin-repost.
static void op_unlock(wifi_manager_handle_t handle)
{
    for (;;) {
        state_lock(handle);
        bool pending = handle->ap_sync_pending;
        handle->ap_sync_pending = false;
        if (!pending) {
            xSemaphoreGive(handle->op_lock);
            state_unlock(handle);
            return;
        }
        state_unlock(handle);
        sync_ap_mode_op_locked(handle);
    }
}

static void request_ap_sync(wifi_manager_handle_t handle)
{
    state_lock(handle);
    handle->ap_sync_pending = true;
    state_unlock(handle);
    if (xSemaphoreTake(handle->op_lock, 0) == pdTRUE) {
        op_unlock(handle);
    }
}

static void post_internal_event(wifi_manager_handle_t handle, wm_internal_event_id_t id)
{
    esp_err_t err = esp_event_post(WIFI_MANAGER_INTERNAL_EVENT, id, &handle, sizeof(handle), 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to post internal Wi-Fi event %d: %s", (int)id, esp_err_to_name(err));
    }
}

static void on_sta_disconnected(wifi_manager_handle_t handle, const wifi_event_sta_disconnected_t *disc)
{
    uint16_t reason = disc ? disc->reason : 0;
    state_lock(handle);
    if (handle->reconfigure_disconnect) {
        handle->reconfigure_disconnect = false;
        if (reason == WIFI_REASON_ASSOC_LEAVE || reason == WIFI_REASON_STA_LEAVING) {
            state_unlock(handle);
            return;
        }
    }
    strlcpy(handle->sta_ip, WIFI_IP_UNSET, sizeof(handle->sta_ip));
    handle->connected_ssid[0] = '\0';
    handle->last_disconnect_reason = reason;
    // Preserve explicit ESP_ERR_TIMEOUT set by the IP-wait watchdog on our own disconnect.
    bool ip_timeout = handle->ip_timeout_disconnect;
    handle->ip_timeout_disconnect = false;
    if (!ip_timeout || reason != WIFI_REASON_ASSOC_LEAVE) {
        handle->sta_error = wifi_manager_reason_to_error(reason);
    }
    if (handle->testing) {
        handle->test_reason = reason;
    }
    bool was_connected = handle->connected;
    handle->connected = false;
    bool configured = handle->sta_configured;
    bool reopen = handle->mode == WM_STATE_STA_ONLY;
    if (configured) {
        schedule_station_state_locked(handle, false);
    }
    state_unlock(handle);
    xEventGroupClearBits(handle->events, WIFI_CONNECTED_BIT);
    if (was_connected) {
        dispatch(handle, WIFI_MANAGER_EVENT_STA_DISCONNECTED, reason);
    }
    if (!configured) {
        ESP_LOGW(TAG, "STA disconnected but not configured, reason=%u", (unsigned)reason);
        return;
    }
    if (reopen) {
        request_ap_sync(handle);
    }
    ESP_LOGI(TAG, "STA disconnected: reason=%u next_retry_ms=%d", (unsigned)reason, WIFI_RETRY_MS);
}

static void on_sta_got_ip(wifi_manager_handle_t handle, const ip_event_got_ip_t *event)
{
    state_lock(handle);
    if (!handle->sta_configured || strcmp(handle->connected_ssid, handle->settings.wifi_ssid)) {
        state_unlock(handle);
        return;
    }
    snprintf(handle->sta_ip, sizeof(handle->sta_ip), IPSTR, IP2STR(&event->ip_info.ip));
    bool was_connected = handle->connected;
    handle->connected = true;
    handle->test_reason = 0;
    handle->last_disconnect_reason = 0;
    handle->sta_error = ESP_OK;
    bool close_ap = !handle->testing && close_on_sta(&handle->settings) && handle->ap_active;
    esp_timer_stop(handle->reconnect_timer);
    state_unlock(handle);
    if (close_ap) {
        request_ap_sync(handle);
    }
    xEventGroupSetBits(handle->events, WIFI_CONNECTED_BIT);
    // DHCP renewals raise GOT_IP again while connected.
    if (!was_connected) {
        dispatch(handle, WIFI_MANAGER_EVENT_STA_CONNECTED, 0);
    }
}

static void on_sta_lost_ip(wifi_manager_handle_t handle)
{
    state_lock(handle);
    bool was_connected = handle->connected;
    handle->connected = false;
    if (was_connected && handle->sta_configured) {
        schedule_station_state_locked(handle, true);
    }
    strlcpy(handle->sta_ip, WIFI_IP_UNSET, sizeof(handle->sta_ip));
    state_unlock(handle);
    xEventGroupClearBits(handle->events, WIFI_CONNECTED_BIT);
    if (was_connected) {
        dispatch(handle, WIFI_MANAGER_EVENT_STA_DISCONNECTED, 0);
    }
}

static void on_ap_state(wifi_manager_handle_t handle, bool active)
{
    if (active) {
        refresh_ap_ip(handle);
    }
    state_lock(handle);
    handle->ap_active = active;
    char ssid[WIFI_MANAGER_SSID_SIZE], ip[WIFI_MANAGER_IP_STR_SIZE];
    strlcpy(ssid, handle->ap_ssid, sizeof(ssid));
    strlcpy(ip, handle->ap_ip, sizeof(ip));
    state_unlock(handle);
    if (active) {
        ESP_LOGW(TAG, "*** Provisioning AP active: %s @ %s ***", ssid, ip);
    }
    dispatch(handle, active ? WIFI_MANAGER_EVENT_AP_STARTED : WIFI_MANAGER_EVENT_AP_STOPPED, 0);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    wifi_manager_handle_t handle = arg;
    if (event_base == IP_EVENT) {
        if (event_id == IP_EVENT_STA_GOT_IP) {
            on_sta_got_ip(handle, event_data);
        } else if (event_id == IP_EVENT_STA_LOST_IP) {
            on_sta_lost_ip(handle);
        }
        return;
    }
    switch (event_id) {
    case WIFI_EVENT_STA_CONNECTED: {
        const wifi_event_sta_connected_t *connection = event_data;
        size_t length = connection->ssid_len < WIFI_MANAGER_SSID_SIZE ? connection->ssid_len : WIFI_MANAGER_SSID_SIZE - 1;
        state_lock(handle);
        handle->reconfigure_disconnect = false;
        memcpy(handle->connected_ssid, connection->ssid, length);
        handle->connected_ssid[length] = '\0';
        state_unlock(handle);
        break;
    }
    case WIFI_EVENT_STA_DISCONNECTED:
        on_sta_disconnected(handle, event_data);
        break;
    case WIFI_EVENT_AP_START:
        on_ap_state(handle, true);
        break;
    case WIFI_EVENT_AP_STOP:
        on_ap_state(handle, false);
        break;
    default:
        break;
    }
}

// Requires op_lock. Reuse the running SoftAP when changing only station credentials.
static esp_err_t configure_ap(wifi_manager_handle_t handle, const wifi_settings_t *settings)
{
    state_lock(handle);
    bool enable = handle->mode != WM_STATE_APSTA;
    bool changed = !handle->started || strcmp(handle->settings.ap_ssid, settings->ap_ssid) ||
                   strcmp(handle->settings.ap_password, settings->ap_password);
    state_unlock(handle);
    if (enable) {
        ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_APSTA), TAG, "Enable APSTA");
        state_lock(handle);
        handle->mode = WM_STATE_APSTA;
        state_unlock(handle);
    }
    if (changed) {
        compose_ap_ssid(handle, settings);
        esp_err_t err = apply_ap_config(handle, settings);
        if (err != ESP_OK) {
            compose_ap_ssid(handle, &handle->settings);
            return err;
        }
    }
    state_lock(handle);
    handle->settings = *settings;
    state_unlock(handle);
    return ESP_OK;
}

// Requires op_lock. Hold off retries until the new station configuration is installed.
static esp_err_t configure(wifi_manager_handle_t handle, const wifi_settings_t *settings)
{
    bool configured = settings->wifi_ssid[0] != '\0';
    bool password = settings->wifi_password[0] != '\0';
    ESP_LOGI(TAG, "Configuring station: sta_configured=%d ap_behavior=%s", configured, settings->ap_behavior);
    state_lock(handle);
    bool disconnect = handle->sta_configured;
    if (handle->retry_install) {
        memset(&handle->pending_install, 0, sizeof(handle->pending_install));
    }
    handle->retry_install = false;
    handle->sta_configured = false;
    handle->connected = false;
    handle->last_disconnect_reason = 0;
    handle->sta_error = ESP_OK;
    handle->ip_timeout_disconnect = false;
    handle->reconfigure_disconnect = disconnect;
    handle->connected_ssid[0] = '\0';
    strlcpy(handle->sta_ip, WIFI_IP_UNSET, sizeof(handle->sta_ip));
    state_unlock(handle);
    xEventGroupClearBits(handle->events, WIFI_CONNECTED_BIT);
    ESP_RETURN_ON_ERROR(esp_timer_stop_blocking(handle->reconnect_timer, portMAX_DELAY), TAG, "Drain station retry");
    if (disconnect) {
        esp_err_t err = esp_wifi_disconnect();
        if (err != ESP_OK) {
            state_lock(handle);
            handle->reconfigure_disconnect = false;
            state_unlock(handle);
            if (err != ESP_ERR_WIFI_NOT_CONNECT) {
                return err;
            }
        }
    }
    ESP_RETURN_ON_ERROR(configure_ap(handle, settings), TAG, "Prepare APSTA");
    if (!configured) {
        return ESP_OK;
    }
    wifi_config_t *sta_cfg = calloc(1, sizeof(*sta_cfg));
    if (!sta_cfg) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(sta_cfg->sta.ssid, settings->wifi_ssid, strlen(settings->wifi_ssid));
    strlcpy((char *)sta_cfg->sta.password, settings->wifi_password, sizeof(sta_cfg->sta.password));
    sta_cfg->sta.threshold.authmode = password ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    sta_cfg->sta.pmf_cfg.capable = true;
    sta_cfg->sta.pmf_cfg.required = false;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, sta_cfg);
    free(sta_cfg);
    if (err == ESP_OK) {
        state_lock(handle);
        handle->sta_configured = true;
        state_unlock(handle);
    }
    return err;
}

// Requires op_lock. Applies station settings, starting the driver when needed, and restarts the connection.
static esp_err_t apply_station(wifi_manager_handle_t handle, const wifi_settings_t *settings)
{
    state_lock(handle);
    bool was_connected = handle->connected;
    state_unlock(handle);
    esp_err_t err = configure(handle, settings);
    if (was_connected) {
        dispatch(handle, WIFI_MANAGER_EVENT_STA_DISCONNECTED, WIFI_REASON_ASSOC_LEAVE);
    }
    if (err != ESP_OK) {
        return err;
    }
    if (!handle->started) {
        ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Start Wi-Fi driver");
        handle->started = true;
    }
    if (settings->wifi_ssid[0] == '\0') {
        return ESP_OK;
    }
    return connect_station(handle);
}

// Requires op_lock. A driver/configuration failure can occur before any disconnect event.
static void retry_install_if_needed(wifi_manager_handle_t handle, const wifi_settings_t *settings, esp_err_t err)
{
    state_lock(handle);
    handle->sta_error = err;
    if (!handle->sta_configured || !handle->started) {
        handle->pending_install = *settings;
        handle->retry_install = true;
        schedule_station_state_locked(handle, false);
    }
    state_unlock(handle);
}

// Keep the esp_timer callback non-blocking; all driver RPCs and listeners run on esp_event.
static void station_timer(void *arg)
{
    wifi_manager_handle_t handle = arg;
    post_internal_event(handle, WM_EVT_STATION_TIMER);
}

static void handle_station_timer_event(wifi_manager_handle_t handle)
{
    if (xSemaphoreTake(handle->op_lock, 0) != pdTRUE) {
        // An active apply or scan owns the radio; reschedule instead of blocking or racing it.
        state_lock(handle);
        if (!handle->connected && (handle->retry_install || handle->sta_configured)) {
            schedule_station_state_locked(handle, false);
        }
        state_unlock(handle);
        return;
    }

    state_lock(handle);
    uint64_t expiry;
    if (handle->connected || (esp_timer_get_expiry_time(handle->reconnect_timer, &expiry) == ESP_OK &&
                              expiry > (uint64_t)esp_timer_get_time())) {
        state_unlock(handle);
        op_unlock(handle);
        return;
    }
    if (handle->retry_install) {
        // Copy out before apply_station so retry_install_if_needed never self-assigns.
        wifi_settings_t target = handle->pending_install;
        state_unlock(handle);
        esp_err_t err = apply_station(handle, &target);
        if (err != ESP_OK) {
            retry_install_if_needed(handle, &target, err);
        } else {
            state_lock(handle);
            memset(&handle->pending_install, 0, sizeof(handle->pending_install));
            state_unlock(handle);
        }
        op_unlock(handle);
        if (err == ESP_OK) {
            dispatch(handle, WIFI_MANAGER_EVENT_CONFIG_APPLIED, 0);
        }
        return;
    }
    if (!handle->sta_configured) {
        state_unlock(handle);
        op_unlock(handle);
        return;
    }
    bool expired = handle->waiting_for_ip;
    if (expired) {
        handle->sta_error = ESP_ERR_TIMEOUT;
        handle->ip_timeout_disconnect = true;
        schedule_station_state_locked(handle, false);
    }
    state_unlock(handle);
    // An associated station without a lease must leave the AP before reconnecting.
    esp_err_t err = expired ? esp_wifi_disconnect() : connect_station(handle);
    if (expired && err != ESP_OK) {
        state_lock(handle);
        handle->ip_timeout_disconnect = false;
        state_unlock(handle);
    }
    op_unlock(handle);
    if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_CONNECT) {
        ESP_LOGW(TAG, "Station recovery: %s", esp_err_to_name(err));
    }
}

static void internal_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)base;
    wifi_manager_handle_t handle = arg;
    wifi_manager_handle_t target = event_data ? *(wifi_manager_handle_t *)event_data : NULL;
    if (!handle || target != handle) {
        return;
    }
    if (event_id == WM_EVT_STATION_TIMER) {
        handle_station_timer_event(handle);
    }
}

esp_err_t wifi_manager_reason_to_error(uint16_t reason)
{
    switch (reason) {
    case 0:
        return ESP_OK;
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_802_1X_AUTH_FAILED:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        return ESP_ERR_WIFI_PASSWORD;
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        return ESP_ERR_WIFI_SSID;
    default:
        return ESP_FAIL;
    }
}

const char *wifi_manager_auth_mode_name(wifi_auth_mode_t mode)
{
    switch (mode) {
    case WIFI_AUTH_OPEN:            return "open";
    case WIFI_AUTH_WEP:             return "wep";
    case WIFI_AUTH_WPA_PSK:         return "wpa_psk";
    case WIFI_AUTH_WPA2_PSK:        return "wpa2_psk";
    case WIFI_AUTH_WPA_WPA2_PSK:    return "wpa_wpa2_psk";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "wpa2_enterprise";
    case WIFI_AUTH_WPA3_PSK:        return "wpa3_psk";
    case WIFI_AUTH_WPA2_WPA3_PSK:   return "wpa2_wpa3_psk";
    case WIFI_AUTH_WAPI_PSK:        return "wapi_psk";
    default:                        return "unknown";
    }
}

// Without a classified reason the station simply did not get an address within the test window.
static esp_err_t test_failure(uint16_t reason)
{
    esp_err_t err = wifi_manager_reason_to_error(reason);
    return err == ESP_ERR_WIFI_PASSWORD || err == ESP_ERR_WIFI_SSID ? err : ESP_ERR_TIMEOUT;
}

// Requires op_lock. Switches to new station credentials and waits for an address within the test window.
static esp_err_t test_station(wifi_manager_handle_t handle, const wifi_settings_t *stage)
{
    state_lock(handle);
    handle->testing = true;
    handle->test_reason = 0;
    state_unlock(handle);
    esp_err_t err = apply_station(handle, stage);
    if (err == ESP_OK && stage->wifi_ssid[0] != '\0') {
        err = wifi_manager_wait_connected(handle, WIFI_APPLY_TEST_MS);
    }
    state_lock(handle);
    handle->testing = false;
    uint16_t reason = handle->test_reason;
    state_unlock(handle);
    if (err == ESP_ERR_TIMEOUT) {
        err = test_failure(reason);
        ESP_LOGW(TAG, "New station credentials failed: reason=%u err=%s", (unsigned)reason, esp_err_to_name(err));
    }
    return err;
}

// Requires op_lock. Applies SoftAP settings without resetting an established station connection.
static esp_err_t apply_ap(wifi_manager_handle_t handle, const wifi_settings_t *settings)
{
    state_lock(handle);
    bool stay_closed = handle->mode == WM_STATE_STA_ONLY && handle->connected && close_on_sta(settings) &&
                       !strcmp(handle->settings.ap_ssid, settings->ap_ssid) &&
                       !strcmp(handle->settings.ap_password, settings->ap_password);
    state_unlock(handle);
    if (stay_closed) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(configure_ap(handle, settings), TAG, "Update SoftAP");
    state_lock(handle);
    bool close_ap = handle->connected && close_on_sta(settings) && handle->mode == WM_STATE_APSTA;
    state_unlock(handle);
    esp_err_t err = ESP_OK;
    if (close_ap) {
        err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err == ESP_OK) {
            state_lock(handle);
            handle->mode = WM_STATE_STA_ONLY;
            handle->ap_active = false;
            state_unlock(handle);
        }
    }
    return err;
}

static void destroy(wifi_manager_handle_t handle, esp_err_t *deinit_err)
{
    if (handle->wifi_handler) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, handle->wifi_handler);
    }
    if (handle->got_ip_handler) {
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, handle->got_ip_handler);
    }
    if (handle->lost_ip_handler) {
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_LOST_IP, handle->lost_ip_handler);
    }
    if (handle->internal_handler) {
        esp_event_handler_instance_unregister(WIFI_MANAGER_INTERNAL_EVENT, ESP_EVENT_ANY_ID, handle->internal_handler);
    }
    if (handle->reconnect_timer) {
        esp_timer_stop_blocking(handle->reconnect_timer, portMAX_DELAY);
    }
    if (handle->started) {
        esp_wifi_stop();
    }
    if (handle->reconnect_timer) {
        esp_timer_delete(handle->reconnect_timer);
    }
    if (handle->wifi_initialized) {
        esp_err_t err = esp_wifi_deinit();
        if (deinit_err) {
            *deinit_err = err;
        }
    }
    if (handle->sta_netif) {
        esp_netif_destroy_default_wifi(handle->sta_netif);
    }
    if (handle->ap_netif) {
        esp_netif_destroy_default_wifi(handle->ap_netif);
    }
    if (handle->events) {
        vEventGroupDelete(handle->events);
    }
    if (handle->listener_lock) {
        vSemaphoreDelete(handle->listener_lock);
    }
    if (handle->state_lock) {
        vSemaphoreDelete(handle->state_lock);
    }
    if (handle->op_lock) {
        vSemaphoreDelete(handle->op_lock);
    }
    free(handle);
    atomic_store(&s_instance_claimed, false);
}

static esp_err_t init_driver(wifi_manager_handle_t handle)
{
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "Init esp_netif");
    esp_err_t err = esp_event_loop_create_default();
    ESP_RETURN_ON_FALSE(err == ESP_OK || err == ESP_ERR_INVALID_STATE, err, TAG, "Create default event loop");
    handle->sta_netif = esp_netif_create_default_wifi_sta();
    handle->ap_netif = esp_netif_create_default_wifi_ap();
    ESP_RETURN_ON_FALSE(handle->sta_netif && handle->ap_netif, ESP_ERR_NO_MEM, TAG, "Create Wi-Fi netifs");
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "Init Wi-Fi driver");
    handle->wifi_initialized = true;
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, handle,
                                                            &handle->wifi_handler), TAG, "Register Wi-Fi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, handle,
                                                            &handle->got_ip_handler), TAG, "Register got-IP event");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_LOST_IP, wifi_event_handler, handle,
                                                            &handle->lost_ip_handler), TAG, "Register lost-IP event");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(WIFI_MANAGER_INTERNAL_EVENT, ESP_EVENT_ANY_ID,
                                                            internal_event_handler, handle,
                                                            &handle->internal_handler), TAG, "Register internal Wi-Fi event");
    const esp_timer_create_args_t timer_args = {.callback = station_timer, .arg = handle, .name = "wifi_reconnect"};
    return esp_timer_create(&timer_args, &handle->reconnect_timer);
}

esp_err_t wifi_manager_create(const wifi_manager_config_t *config, wifi_manager_handle_t *ret_handle)
{
    ESP_RETURN_ON_FALSE(config && ret_handle && config->ap_ssid_prefix &&
                        strlen(config->ap_ssid_prefix) < WIFI_MANAGER_SSID_SIZE - WIFI_AP_SSID_SUFFIX_LEN &&
                        config->ap_channel >= 1 && config->ap_channel <= WIFI_AP_CHANNEL_MAX && config->ap_max_conn >= 1,
                        ESP_ERR_INVALID_ARG, TAG, "Invalid Wi-Fi manager config");
    ESP_RETURN_ON_FALSE(!atomic_exchange(&s_instance_claimed, true), ESP_ERR_INVALID_STATE, TAG,
                        "Wi-Fi manager already exists");
    wifi_manager_handle_t handle = calloc(1, sizeof(*handle));
    if (!handle) {
        atomic_store(&s_instance_claimed, false);
        return ESP_ERR_NO_MEM;
    }
    handle->config = *config;
    strlcpy(handle->ap_ssid_prefix, config->ap_ssid_prefix, sizeof(handle->ap_ssid_prefix));
    handle->config.ap_ssid_prefix = handle->ap_ssid_prefix;
    strlcpy(handle->settings.ap_behavior, WIFI_AP_BEHAVIOR_KEEP, sizeof(handle->settings.ap_behavior));
    strlcpy(handle->sta_ip, WIFI_IP_UNSET, sizeof(handle->sta_ip));
    strlcpy(handle->ap_ip, WIFI_AP_IP_DEFAULT, sizeof(handle->ap_ip));
    handle->op_lock = xSemaphoreCreateMutex();
    handle->state_lock = xSemaphoreCreateMutex();
    handle->listener_lock = xSemaphoreCreateMutex();
    handle->events = xEventGroupCreate();
    esp_err_t err = handle->op_lock && handle->state_lock && handle->listener_lock && handle->events ? ESP_OK :
                    ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = init_driver(handle);
    }
    if (err != ESP_OK) {
        destroy(handle, NULL);
        return err;
    }
    compose_ap_ssid(handle, &handle->settings);
    *ret_handle = handle;
    return ESP_OK;
}

esp_err_t wifi_manager_delete(wifi_manager_handle_t handle)
{
    if (!handle) {
        return ESP_OK;
    }
    // Wait for a running start, apply or scan before tearing the driver down.
    xSemaphoreTake(handle->op_lock, portMAX_DELAY);
    xSemaphoreGive(handle->op_lock);
    esp_err_t err = ESP_OK;
    destroy(handle, &err);
    return err;
}

esp_err_t wifi_manager_start(wifi_manager_handle_t handle, const wifi_settings_t *settings)
{
    ESP_RETURN_ON_FALSE(handle && settings, ESP_ERR_INVALID_ARG, TAG, "Invalid start arguments");
    ESP_RETURN_ON_ERROR(settings_schema_validate(&wifi_settings_schema, settings, NULL), TAG, "Invalid Wi-Fi settings");
    xSemaphoreTake(handle->op_lock, portMAX_DELAY);
    esp_err_t err = handle->started ? ESP_ERR_INVALID_STATE : configure(handle, settings);
    if (err == ESP_OK) {
        err = esp_wifi_start();
        handle->started = err == ESP_OK;
        if (handle->started) {
            esp_err_t attempt = connect_station(handle);
            if (attempt != ESP_OK) {
                state_lock(handle);
                if (!handle->connected) {
                    handle->sta_error = attempt;
                }
                state_unlock(handle);
                ESP_LOGW(TAG, "Initial connection failed, retry scheduled: %s", esp_err_to_name(attempt));
            }
        }
    }
    op_unlock(handle);
    return err;
}

esp_err_t wifi_manager_apply_settings(wifi_manager_handle_t handle, const wifi_settings_t *settings,
                                      wifi_manager_apply_mode_t mode)
{
    ESP_RETURN_ON_FALSE(handle && settings &&
                        (mode == WIFI_MANAGER_APPLY_DIRECT || mode == WIFI_MANAGER_APPLY_TEST_AND_RESTORE),
                        ESP_ERR_INVALID_ARG, TAG, "Invalid apply arguments");
    esp_err_t err = settings_schema_validate(&wifi_settings_schema, settings, NULL);
    if (err != ESP_OK) {
        return err;
    }
    xSemaphoreTake(handle->op_lock, portMAX_DELAY);
    const wifi_settings_t *active = handle->retry_install ? &handle->pending_install : &handle->settings;
    wifi_settings_t saved = *active;
    bool station_changed = !handle->started || handle->retry_install ||
                           handle->sta_configured != (settings->wifi_ssid[0] != '\0') ||
                           strcmp(saved.wifi_ssid, settings->wifi_ssid) ||
                           strcmp(saved.wifi_password, settings->wifi_password);
    if (station_changed) {
        if (mode == WIFI_MANAGER_APPLY_DIRECT) {
            err = apply_station(handle, settings);
            if (err != ESP_OK && settings->wifi_ssid[0] != '\0') {
                retry_install_if_needed(handle, settings, err);
            }
        } else {
            // Test the new station with the previous SoftAP kept open, so a failure leaves the portal reachable.
            wifi_settings_t *stage = malloc(sizeof(*stage));
            if (!stage) {
                op_unlock(handle);
                return ESP_ERR_NO_MEM;
            }
            *stage = saved;
            strlcpy(stage->wifi_ssid, settings->wifi_ssid, sizeof(stage->wifi_ssid));
            strlcpy(stage->wifi_password, settings->wifi_password, sizeof(stage->wifi_password));
            strlcpy(stage->ap_behavior, WIFI_AP_BEHAVIOR_KEEP, sizeof(stage->ap_behavior));
            err = test_station(handle, stage);
            free(stage);
            if (err != ESP_OK) {
                esp_err_t restore_err = apply_station(handle, &saved);
                if (restore_err != ESP_OK && saved.wifi_ssid[0] != '\0') {
                    retry_install_if_needed(handle, &saved, restore_err);
                }
            }
        }
    }
    if (err == ESP_OK) {
        err = apply_ap(handle, settings);
    }
    op_unlock(handle);
    if (err == ESP_OK) {
        dispatch(handle, WIFI_MANAGER_EVENT_CONFIG_APPLIED, 0);
    }
    return err;
}

esp_err_t wifi_manager_wait_connected(wifi_manager_handle_t handle, uint32_t timeout_ms)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "Invalid handle");
    state_lock(handle);
    bool configured = handle->sta_configured;
    state_unlock(handle);
    if (!configured) {
        return ESP_ERR_INVALID_STATE;
    }
    TickType_t ticks = timeout_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    EventBits_t bits = xEventGroupWaitBits(handle->events, WIFI_CONNECTED_BIT, pdFALSE, pdFALSE, ticks);
    return (bits & WIFI_CONNECTED_BIT) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t wifi_manager_add_listener(wifi_manager_handle_t handle, wifi_manager_event_cb_t cb, void *user_ctx)
{
    ESP_RETURN_ON_FALSE(handle && cb, ESP_ERR_INVALID_ARG, TAG, "Invalid listener");
    esp_err_t err = ESP_ERR_NO_MEM;
    xSemaphoreTake(handle->listener_lock, portMAX_DELAY);
    wifi_listener_t *slot = NULL;
    for (size_t i = 0; i < WIFI_LISTENER_MAX; ++i) {
        wifi_listener_t *item = &handle->listeners[i];
        if (item->cb == cb && item->ctx == user_ctx) {
            slot = NULL;
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        if (!item->cb && !slot) {
            slot = item;
        }
    }
    if (slot) {
        *slot = (wifi_listener_t) {
            .cb = cb, .ctx = user_ctx
        };
        err = ESP_OK;
    }
    xSemaphoreGive(handle->listener_lock);
    return err;
}

esp_err_t wifi_manager_remove_listener(wifi_manager_handle_t handle, wifi_manager_event_cb_t cb, void *user_ctx)
{
    ESP_RETURN_ON_FALSE(handle && cb, ESP_ERR_INVALID_ARG, TAG, "Invalid listener");
    esp_err_t err = ESP_ERR_NOT_FOUND;
    xSemaphoreTake(handle->listener_lock, portMAX_DELAY);
    for (size_t i = 0; i < WIFI_LISTENER_MAX; ++i) {
        if (handle->listeners[i].cb == cb && handle->listeners[i].ctx == user_ctx) {
            handle->listeners[i] = (wifi_listener_t) {
                0
            };
            err = ESP_OK;
            break;
        }
    }
    xSemaphoreGive(handle->listener_lock);
    return err;
}

esp_err_t wifi_manager_get_status(wifi_manager_handle_t handle, wifi_manager_status_t *status)
{
    ESP_RETURN_ON_FALSE(handle && status, ESP_ERR_INVALID_ARG, TAG, "Invalid status arguments");
    state_lock(handle);
    bool retry = handle->retry_install;
    const char *ssid = handle->connected_ssid[0] ? handle->connected_ssid :
                       (retry ? handle->pending_install.wifi_ssid : handle->settings.wifi_ssid);
    *status = (wifi_manager_status_t) {
        .sta_connected = handle->connected,
        .sta_configured = handle->sta_configured || retry,
        .ap_active = handle->ap_active,
        .mode = wifi_mode_name(handle->mode),
        .last_disconnect_reason = handle->last_disconnect_reason,
        .sta_error = handle->connected ? ESP_OK : handle->sta_error,
    };
    strlcpy(status->sta_ip, handle->sta_ip, sizeof(status->sta_ip));
    strlcpy(status->sta_ssid, ssid, sizeof(status->sta_ssid));
    strlcpy(status->ap_ip, handle->ap_ip, sizeof(status->ap_ip));
    strlcpy(status->ap_ssid, handle->ap_ssid, sizeof(status->ap_ssid));
    state_unlock(handle);
    wifi_ap_record_t ap = {0};
    if (status->sta_connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        status->sta_rssi = ap.rssi;
    }
    return ESP_OK;
}

esp_err_t wifi_manager_get_ap_credentials(wifi_manager_handle_t handle, wifi_manager_ap_credentials_t *credentials)
{
    ESP_RETURN_ON_FALSE(handle && credentials, ESP_ERR_INVALID_ARG, TAG, "Invalid credentials arguments");
    state_lock(handle);
    bool active = handle->ap_active;
    state_unlock(handle);
    if (!active) {
        return ESP_ERR_INVALID_STATE;
    }
    wifi_config_t *config = calloc(1, sizeof(*config));
    if (!config) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = esp_wifi_get_config(WIFI_IF_AP, config);
    if (err == ESP_OK) {
        memcpy(credentials->ssid, config->ap.ssid, sizeof(credentials->ssid) - 1);
        credentials->ssid[sizeof(credentials->ssid) - 1] = '\0';
        credentials->password[0] = '\0';
        if (config->ap.authmode != WIFI_AUTH_OPEN) {
            memcpy(credentials->password, config->ap.password, sizeof(credentials->password) - 1);
            credentials->password[sizeof(credentials->password) - 1] = '\0';
        }
    }
    free(config);
    return err;
}

esp_netif_t *wifi_manager_get_ap_netif(wifi_manager_handle_t handle)
{
    return handle ? handle->ap_netif : NULL;
}

static esp_err_t scan_locked(wifi_manager_scan_record_t *records, uint16_t max_records, uint16_t *out_count)
{
    wifi_scan_config_t scan_cfg = {.show_hidden = true};
    wifi_ap_record_t *ap_records = NULL;
    uint16_t ap_count = 0;

    esp_err_t err = esp_wifi_scan_start(&scan_cfg, true);
    if (err == ESP_OK) {
        err = esp_wifi_scan_get_ap_num(&ap_count);
    }
    if (err == ESP_OK && ap_count > 0) {
        ap_count = ap_count > max_records ? max_records : ap_count;
        ap_records = calloc(ap_count, sizeof(*ap_records));
        err = ap_records ? esp_wifi_scan_get_ap_records(&ap_count, ap_records) : ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK && ap_records) {
        for (uint16_t i = 0; i < ap_count; ++i) {
            strlcpy(records[i].ssid, (const char *)ap_records[i].ssid, sizeof(records[i].ssid));
            records[i].rssi = ap_records[i].rssi;
            records[i].primary = ap_records[i].primary;
            records[i].authmode = ap_records[i].authmode;
        }
        *out_count = ap_count;
    }
    free(ap_records);
    return err;
}

esp_err_t wifi_manager_scan_aps(wifi_manager_handle_t handle, wifi_manager_scan_record_t *records,
                                uint16_t max_records, uint16_t *out_count)
{
    ESP_RETURN_ON_FALSE(handle && records && max_records > 0 && out_count, ESP_ERR_INVALID_ARG, TAG,
                        "Invalid scan arguments");
    *out_count = 0;
    // A running settings apply may hold op_lock for its whole test window; report busy instead of waiting.
    if (xSemaphoreTake(handle->op_lock, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = handle->started ? scan_locked(records, max_records, out_count) : ESP_ERR_INVALID_STATE;
    op_unlock(handle);
    return err;
}
