/* SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0 */

#include "audio_source.h"
#include "audio_url.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "esp_tls_errors.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"

static const char *TAG = "audio_src_http";

#define AUDIO_HTTP_DEFAULT_TIMEOUT_MS   10000U
#define AUDIO_HTTP_POLL_SLICE_MS        200
#define AUDIO_HTTP_RETRY_DELAY_MS       10U
#define AUDIO_HTTP_WAIT_SLICE_MS        100U
#define AUDIO_HTTP_MAX_REDIRECTS        8
#define AUDIO_HTTP_RING_BYTES           (32U * 1024U)
#define AUDIO_HTTP_RESUME_BYTES         4096U
#define AUDIO_HTTP_RX_CHUNK_BYTES       2048U
#define AUDIO_HTTP_RX_TASK_STACK        5120U
#define AUDIO_HTTP_RX_TASK_PRIO         5U
#define AUDIO_HTTP_SKIP_READ_MAX        4096U
#define AUDIO_HTTP_RX_BUF_SIZE          4096
#define AUDIO_HTTP_TX_BUF_SIZE          2048

typedef struct {
    char *name;
    char *value;
} http_hdr_t;

typedef struct {
    audio_source_t base;
    esp_http_client_handle_t client;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t data_sem;
    SemaphoreHandle_t space_sem;
    SemaphoreHandle_t rx_done;
    TaskHandle_t rx_task;
    uint8_t *ring;
    uint8_t *rx_chunk;
    size_t ring_cap;
    size_t head;
    size_t used;
    char *initial_url;
    char *current_url;
    char *redirect_location;
    http_hdr_t *headers;
    size_t header_count;
    uint32_t timeout_ms;
    int64_t content_length;
    int64_t read_pos;
    int last_tls_err;
    int last_tls_flags;
    int last_sock_errno;
    bool accept_ranges;
    bool strip_sensitive_headers;
    bool buffering_active;
    bool eos;
    bool rx_failed;
    _Atomic bool rx_stop;
} http_source_t;

static bool is_sensitive_header(const char *name)
{
    return name && (strcasecmp(name, "Authorization") == 0 || strcasecmp(name, "Cookie") == 0);
}

static bool deadline_expired(int64_t deadline_us)
{
    return esp_timer_get_time() >= deadline_us;
}

static int remaining_ms(int64_t deadline_us)
{
    int64_t rem = (deadline_us - esp_timer_get_time()) / 1000LL;
    if (rem <= 0) {
        return 0;
    }
    return rem > INT32_MAX ? INT32_MAX : (int)rem;
}

static void record_error(http_source_t *s, audio_playback_error_t kind, esp_err_t err, int status)
{
    if (s->base.error_kind != AUDIO_PLAYBACK_ERR_NONE) {
        return;
    }
    s->base.error_kind = kind;
    s->base.error_code = err != ESP_OK ? err : ESP_FAIL;
    s->base.http_status = status;
}

static void classify_tls_failure(http_source_t *s, esp_err_t fallback)
{
    int tls_err = s->last_tls_err;
    if (tls_err == ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME) {
        record_error(s, AUDIO_PLAYBACK_ERR_DNS, tls_err, 0);
        return;
    }
    if (tls_err == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT ||
            tls_err == ESP_ERR_ESP_TLS_SERVER_HANDSHAKE_TIMEOUT ||
            s->last_sock_errno == ETIMEDOUT) {
        record_error(s, AUDIO_PLAYBACK_ERR_TIMEOUT, ESP_ERR_TIMEOUT, 0);
        return;
    }
    if (tls_err == ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST ||
            tls_err == ESP_ERR_ESP_TLS_CANNOT_CREATE_SOCKET ||
            tls_err == ESP_ERR_ESP_TLS_SOCKET_SETOPT_FAILED ||
            s->last_sock_errno == ECONNREFUSED ||
            s->last_sock_errno == EHOSTUNREACH ||
            s->last_sock_errno == ENETUNREACH) {
        record_error(s, AUDIO_PLAYBACK_ERR_CONNECT, tls_err ? (esp_err_t)tls_err : fallback, 0);
        return;
    }
    if ((tls_err >= ESP_ERR_MBEDTLS_CERT_PARTLY_OK && tls_err <= ESP_ERR_MBEDTLS_SSL_READ_FAILED) ||
            s->last_tls_flags != 0) {
        record_error(s, AUDIO_PLAYBACK_ERR_TLS, tls_err ? (esp_err_t)tls_err : fallback, 0);
        return;
    }
    record_error(s, AUDIO_PLAYBACK_ERR_NETWORK, tls_err ? (esp_err_t)tls_err : fallback, 0);
}

static void notify_buffering(http_source_t *s, bool buffering)
{
    if (atomic_load(&s->base.aborted) || !s->base.on_buffering) {
        return;
    }
    s->base.on_buffering(s->base.buffering_ctx, buffering);
}

static esp_err_t http_event_cb(esp_http_client_event_t *evt)
{
    http_source_t *s = evt ? evt->user_data : NULL;
    if (!s) {
        return ESP_OK;
    }
    switch (evt->event_id) {
    case HTTP_EVENT_ON_HEADER:
        if (evt->header_key && evt->header_value) {
            if (strcasecmp(evt->header_key, "Location") == 0) {
                free(s->redirect_location);
                s->redirect_location = strdup(evt->header_value);
            } else if (strcasecmp(evt->header_key, "Accept-Ranges") == 0 &&
                       strcasecmp(evt->header_value, "bytes") == 0) {
                s->accept_ranges = true;
            }
        }
        break;
    case HTTP_EVENT_ERROR:
        if (evt->data) {
            const esp_tls_error_handle_t err = (const esp_tls_error_handle_t)evt->data;
            if (err->last_error != 0) {
                s->last_tls_err = err->last_error;
            }
            if (err->esp_tls_flags != 0) {
                s->last_tls_flags = err->esp_tls_flags;
            }
        }
        if (s->client) {
            int sock_err = esp_http_client_get_errno(s->client);
            if (sock_err != 0) {
                s->last_sock_errno = sock_err;
            }
        }
        break;
    default:
        break;
    }
    return ESP_OK;
}

static void close_client(http_source_t *s)
{
    if (s->client) {
        esp_http_client_close(s->client);
        esp_http_client_cleanup(s->client);
        s->client = NULL;
    }
}

/* Probe plain TCP reachability in 200 ms select slices because esp_tls plain-TCP async connect returns early. */
static esp_err_t probe_tcp_connect(http_source_t *s, int64_t deadline_us)
{
    char scheme[16], host[128], port_str[12];
    int port = 0;
    if (!audio_url_parse_origin(s->current_url, scheme, sizeof(scheme), host, sizeof(host), &port, NULL) || port <= 0) {
        record_error(s, AUDIO_PLAYBACK_ERR_CONNECT, ESP_ERR_INVALID_ARG, 0);
        return ESP_ERR_INVALID_ARG;
    }
    if (host[0] == '[') {
        size_t len = strlen(host);
        if (len > 2 && host[len - 1] == ']') {
            memmove(host, host + 1, len - 2);
            host[len - 2] = '\0';
        }
    }
    snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo hints = {.ai_socktype = SOCK_STREAM, .ai_family = AF_UNSPEC};
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
        record_error(s, AUDIO_PLAYBACK_ERR_DNS, ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME, 0);
        return ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME;
    }

    int last_err = ECONNREFUSED;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        if (atomic_load(&s->base.aborted)) {
            freeaddrinfo(res);
            record_error(s, AUDIO_PLAYBACK_ERR_CANCELLED, ESP_ERR_INVALID_STATE, 0);
            return ESP_ERR_INVALID_STATE;
        }
        if (deadline_expired(deadline_us)) {
            freeaddrinfo(res);
            record_error(s, AUDIO_PLAYBACK_ERR_TIMEOUT, ESP_ERR_TIMEOUT, 0);
            return ESP_ERR_TIMEOUT;
        }

        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            last_err = errno;
            continue;
        }
        int flags = fcntl(fd, F_GETFL, 0);
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
            close(fd);
            freeaddrinfo(res);
            return ESP_OK;
        }
        if (errno != EINPROGRESS && errno != EALREADY) {
            last_err = errno;
            close(fd);
            continue;
        }

        while (!atomic_load(&s->base.aborted)) {
            int rem_ms = remaining_ms(deadline_us);
            if (rem_ms <= 0) {
                close(fd);
                freeaddrinfo(res);
                record_error(s, AUDIO_PLAYBACK_ERR_TIMEOUT, ESP_ERR_TIMEOUT, 0);
                return ESP_ERR_TIMEOUT;
            }
            int slice_ms = rem_ms > AUDIO_HTTP_POLL_SLICE_MS ? AUDIO_HTTP_POLL_SLICE_MS : rem_ms;
            struct timeval tv = {.tv_sec = slice_ms / 1000, .tv_usec = (slice_ms % 1000) * 1000};
            fd_set wset, eset;
            FD_ZERO(&wset);
            FD_ZERO(&eset);
            FD_SET(fd, &wset);
            FD_SET(fd, &eset);
            int sel = select(fd + 1, NULL, &wset, &eset, &tv);
            if (sel < 0) {
                last_err = errno;
                break;
            }
            if (sel > 0) {
                int so_err = 0;
                socklen_t slen = sizeof(so_err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                    close(fd);
                    freeaddrinfo(res);
                    return ESP_OK;
                }
                last_err = so_err ? so_err : ECONNREFUSED;
                break;
            }
        }
        close(fd);
        if (atomic_load(&s->base.aborted)) {
            freeaddrinfo(res);
            record_error(s, AUDIO_PLAYBACK_ERR_CANCELLED, ESP_ERR_INVALID_STATE, 0);
            return ESP_ERR_INVALID_STATE;
        }
    }

    freeaddrinfo(res);
    s->last_sock_errno = last_err;
    record_error(s, AUDIO_PLAYBACK_ERR_CONNECT, ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST, 0);
    return ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST;
}

static esp_err_t open_http_conn(http_source_t *s, int64_t offset)
{
    close_client(s);
    int64_t deadline_us = esp_timer_get_time() + (int64_t)s->timeout_ms * 1000LL;

    for (int hop = 0; hop <= AUDIO_HTTP_MAX_REDIRECTS; hop++) {
        if (atomic_load(&s->base.aborted)) {
            record_error(s, AUDIO_PLAYBACK_ERR_CANCELLED, ESP_ERR_INVALID_STATE, 0);
            return ESP_ERR_INVALID_STATE;
        }
        free(s->redirect_location);
        s->redirect_location = NULL;
        s->accept_ranges = false;
        s->last_tls_err = 0;
        s->last_tls_flags = 0;
        s->last_sock_errno = 0;

        bool is_https = audio_url_is_https(s->current_url);
        if (!is_https) {
            esp_err_t probe_err = probe_tcp_connect(s, deadline_us);
            if (probe_err != ESP_OK) {
                return probe_err;
            }
        }

        int rem_ms = remaining_ms(deadline_us);
        int open_timeout = is_https ? AUDIO_HTTP_POLL_SLICE_MS
                           : (rem_ms > 2000 ? 2000 : (rem_ms > AUDIO_HTTP_POLL_SLICE_MS ? rem_ms : AUDIO_HTTP_POLL_SLICE_MS));

        esp_http_client_config_t cfg = {
            .url = s->current_url,
            .timeout_ms = open_timeout,
            .is_async = is_https,
            .disable_auto_redirect = true,
            .buffer_size = AUDIO_HTTP_RX_BUF_SIZE,
            .buffer_size_tx = AUDIO_HTTP_TX_BUF_SIZE,
            .event_handler = http_event_cb,
            .user_data = s,
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
            .crt_bundle_attach = esp_crt_bundle_attach,
#endif
        };
        s->client = esp_http_client_init(&cfg);
        if (!s->client) {
            record_error(s, AUDIO_PLAYBACK_ERR_IO, ESP_ERR_NO_MEM, 0);
            return ESP_ERR_NO_MEM;
        }

        for (size_t i = 0; i < s->header_count; i++) {
            if (!s->headers[i].name || !s->headers[i].value) {
                continue;
            }
            if (s->strip_sensitive_headers && is_sensitive_header(s->headers[i].name)) {
                continue;
            }
            if (strcasecmp(s->headers[i].name, "Range") == 0) {
                continue;
            }
            esp_http_client_set_header(s->client, s->headers[i].name, s->headers[i].value);
        }
        if (offset > 0) {
            char range[48];
            snprintf(range, sizeof(range), "bytes=%" PRId64 "-", offset);
            esp_http_client_set_header(s->client, "Range", range);
        }

        esp_err_t err = ESP_OK;
        do {
            if (atomic_load(&s->base.aborted)) {
                close_client(s);
                record_error(s, AUDIO_PLAYBACK_ERR_CANCELLED, ESP_ERR_INVALID_STATE, 0);
                return ESP_ERR_INVALID_STATE;
            }
            if (deadline_expired(deadline_us)) {
                close_client(s);
                record_error(s, AUDIO_PLAYBACK_ERR_TIMEOUT, ESP_ERR_TIMEOUT, 0);
                return ESP_ERR_TIMEOUT;
            }
            err = esp_http_client_open(s->client, 0);
            if (err == ESP_ERR_HTTP_EAGAIN) {
                vTaskDelay(pdMS_TO_TICKS(AUDIO_HTTP_RETRY_DELAY_MS));
            }
        } while (err == ESP_ERR_HTTP_EAGAIN);

        if (err != ESP_OK) {
            if (s->last_sock_errno == 0) {
                s->last_sock_errno = esp_http_client_get_errno(s->client);
            }
            close_client(s);
            classify_tls_failure(s, err);
            return err;
        }
        (void)esp_http_client_set_timeout_ms(s->client, AUDIO_HTTP_POLL_SLICE_MS);

        int64_t hdr_len = 0;
        do {
            if (atomic_load(&s->base.aborted)) {
                close_client(s);
                record_error(s, AUDIO_PLAYBACK_ERR_CANCELLED, ESP_ERR_INVALID_STATE, 0);
                return ESP_ERR_INVALID_STATE;
            }
            if (deadline_expired(deadline_us)) {
                close_client(s);
                record_error(s, AUDIO_PLAYBACK_ERR_TIMEOUT, ESP_ERR_TIMEOUT, 0);
                return ESP_ERR_TIMEOUT;
            }
            hdr_len = esp_http_client_fetch_headers(s->client);
            if (hdr_len == -ESP_ERR_HTTP_EAGAIN) {
                vTaskDelay(pdMS_TO_TICKS(AUDIO_HTTP_RETRY_DELAY_MS));
            }
        } while (hdr_len == -ESP_ERR_HTTP_EAGAIN);

        if (hdr_len < 0) {
            if (s->last_sock_errno == 0) {
                s->last_sock_errno = esp_http_client_get_errno(s->client);
            }
            close_client(s);
            classify_tls_failure(s, ESP_FAIL);
            return ESP_FAIL;
        }

        int status = esp_http_client_get_status_code(s->client);
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            if (hop == AUDIO_HTTP_MAX_REDIRECTS || !s->redirect_location) {
                close_client(s);
                record_error(s, AUDIO_PLAYBACK_ERR_HTTP_STATUS, ESP_FAIL, status);
                return ESP_FAIL;
            }
            char *next_url = audio_url_resolve_location(s->current_url, s->redirect_location);
            close_client(s);
            if (!next_url) {
                record_error(s, AUDIO_PLAYBACK_ERR_HTTP_STATUS, ESP_ERR_NO_MEM, status);
                return ESP_ERR_NO_MEM;
            }
            if (!audio_url_same_origin(s->current_url, next_url)) {
                s->strip_sensitive_headers = true;
            }
            free(s->current_url);
            s->current_url = next_url;
            continue;
        }

        if (status < 200 || status >= 300) {
            close_client(s);
            record_error(s, AUDIO_PLAYBACK_ERR_HTTP_STATUS, ESP_FAIL, status);
            return ESP_FAIL;
        }
        if (offset > 0 && status != 206) {
            close_client(s);
            return ESP_ERR_NOT_SUPPORTED;
        }

        if (offset == 0) {
            s->content_length = (esp_http_client_is_chunked_response(s->client) || hdr_len <= 0) ? -1 : hdr_len;
        } else if (hdr_len > 0) {
            s->content_length = offset + hdr_len;
        }
        s->read_pos = offset;
        return ESP_OK;
    }

    record_error(s, AUDIO_PLAYBACK_ERR_HTTP_STATUS, ESP_FAIL, 0);
    return ESP_FAIL;
}

static void stop_rx_task(http_source_t *s)
{
    atomic_store(&s->rx_stop, true);
    if (s->data_sem) {
        xSemaphoreGive(s->data_sem);
    }
    if (s->space_sem) {
        xSemaphoreGive(s->space_sem);
    }
    if (s->rx_task && s->rx_done) {
        xSemaphoreTake(s->rx_done, portMAX_DELAY);
        s->rx_task = NULL;
    }
    atomic_store(&s->rx_stop, false);
}

static void ring_push_chunk(http_source_t *s, const uint8_t *data, size_t bytes, bool *need_unbuffer)
{
    size_t tail = (s->head + s->used) % s->ring_cap;
    size_t first = bytes < s->ring_cap - tail ? bytes : s->ring_cap - tail;
    memcpy(s->ring + tail, data, first);
    if (bytes > first) {
        memcpy(s->ring, data + first, bytes - first);
    }
    s->used += bytes;
    if (s->buffering_active && s->used >= AUDIO_HTTP_RESUME_BYTES) {
        s->buffering_active = false;
        *need_unbuffer = true;
    }
}

static void http_rx_task(void *arg)
{
    http_source_t *s = arg;
    int64_t last_data_us = esp_timer_get_time();

    while (!atomic_load(&s->rx_stop) && !atomic_load(&s->base.aborted)) {
        xSemaphoreTake(s->lock, portMAX_DELAY);
        size_t free_space = s->ring_cap - s->used;
        xSemaphoreGive(s->lock);

        if (free_space == 0) {
            xSemaphoreTake(s->space_sem, pdMS_TO_TICKS(AUDIO_HTTP_WAIT_SLICE_MS));
            last_data_us = esp_timer_get_time();
            continue;
        }

        size_t to_read = free_space < AUDIO_HTTP_RX_CHUNK_BYTES ? free_space : AUDIO_HTTP_RX_CHUNK_BYTES;
        int r = esp_http_client_read(s->client, (char *)s->rx_chunk, (int)to_read);
        if (r > 0) {
            bool unbuf = false;
            xSemaphoreTake(s->lock, portMAX_DELAY);
            ring_push_chunk(s, s->rx_chunk, (size_t)r, &unbuf);
            xSemaphoreGive(s->lock);
            xSemaphoreGive(s->data_sem);
            if (unbuf) {
                notify_buffering(s, false);
            }
            last_data_us = esp_timer_get_time();
            continue;
        }

        if (r == -ESP_ERR_HTTP_EAGAIN) {
            int64_t stall_ms = (esp_timer_get_time() - last_data_us) / 1000LL;
            if (stall_ms >= (int64_t)s->timeout_ms) {
                record_error(s, AUDIO_PLAYBACK_ERR_TIMEOUT, ESP_ERR_TIMEOUT, 0);
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(AUDIO_HTTP_RETRY_DELAY_MS));
            continue;
        }

        if (r == 0) {
            int sock_err = esp_http_client_get_errno(s->client);
            if (sock_err != 0 && s->last_sock_errno == 0) {
                s->last_sock_errno = sock_err;
            }
            bool complete_eof = esp_http_client_is_complete_data_received(s->client) ||
                                (s->content_length < 0 && !esp_http_client_is_chunked_response(s->client));
            if (s->last_tls_err == 0 && s->last_sock_errno == 0 && complete_eof) {
                bool unbuf = false;
                xSemaphoreTake(s->lock, portMAX_DELAY);
                s->eos = true;
                if (s->buffering_active) {
                    s->buffering_active = false;
                    unbuf = true;
                }
                xSemaphoreGive(s->lock);
                xSemaphoreGive(s->data_sem);
                if (unbuf) {
                    notify_buffering(s, false);
                }
                xSemaphoreGive(s->rx_done);
                vTaskDelete(NULL);
                return;
            }
            if ((esp_timer_get_time() - last_data_us) / 1000LL >= (int64_t)s->timeout_ms) {
                record_error(s, AUDIO_PLAYBACK_ERR_TIMEOUT, ESP_ERR_TIMEOUT, 0);
            } else {
                classify_tls_failure(s, ESP_FAIL);
            }
            break;
        }

        if (s->last_sock_errno == 0) {
            s->last_sock_errno = esp_http_client_get_errno(s->client);
        }
        classify_tls_failure(s, ESP_FAIL);
        break;
    }

    bool unbuf = false;
    xSemaphoreTake(s->lock, portMAX_DELAY);
    s->rx_failed = true;
    if (s->buffering_active) {
        s->buffering_active = false;
        unbuf = true;
    }
    xSemaphoreGive(s->lock);
    if (atomic_load(&s->base.aborted)) {
        record_error(s, AUDIO_PLAYBACK_ERR_CANCELLED, ESP_ERR_INVALID_STATE, 0);
    } else if (s->base.error_kind != AUDIO_PLAYBACK_ERR_NONE) {
        ESP_LOGW(TAG, "HTTP read failed: kind=%s err=%s status=%d",
                 audio_playback_error_name(s->base.error_kind),
                 esp_err_to_name(s->base.error_code), s->base.http_status);
    }
    if (unbuf) {
        notify_buffering(s, false);
    }
    xSemaphoreGive(s->data_sem);
    xSemaphoreGive(s->rx_done);
    vTaskDelete(NULL);
}

static esp_err_t start_conn_and_rx(http_source_t *s, int64_t offset)
{
    stop_rx_task(s);
    close_client(s);

    xSemaphoreTake(s->lock, portMAX_DELAY);
    s->head = 0;
    s->used = 0;
    s->eos = false;
    s->rx_failed = false;
    s->buffering_active = false;
    xSemaphoreGive(s->lock);

    esp_err_t err = open_http_conn(s, offset);
    if (err != ESP_OK) {
        if (s->base.error_kind != AUDIO_PLAYBACK_ERR_NONE &&
                s->base.error_kind != AUDIO_PLAYBACK_ERR_CANCELLED) {
            ESP_LOGW(TAG, "HTTP open failed: kind=%s err=%s status=%d",
                     audio_playback_error_name(s->base.error_kind),
                     esp_err_to_name(s->base.error_code), s->base.http_status);
        }
        return err;
    }

    (void)xSemaphoreTake(s->rx_done, 0);
    (void)xSemaphoreTake(s->data_sem, 0);
    (void)xSemaphoreTake(s->space_sem, 0);
    atomic_store(&s->rx_stop, false);

    if (xTaskCreate(http_rx_task, "audio_http_rx", AUDIO_HTTP_RX_TASK_STACK,
                    s, AUDIO_HTTP_RX_TASK_PRIO, &s->rx_task) != pdPASS) {
        s->rx_task = NULL;
        close_client(s);
        record_error(s, AUDIO_PLAYBACK_ERR_IO, ESP_ERR_NO_MEM, 0);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static esp_err_t http_open(audio_source_t *base, int64_t offset)
{
    http_source_t *s = (http_source_t *)base;
    atomic_store(&s->base.aborted, false);
    s->base.error_kind = AUDIO_PLAYBACK_ERR_NONE;
    s->base.error_code = ESP_OK;
    s->base.http_status = 0;
    s->strip_sensitive_headers = false;
    if (offset == 0 && s->initial_url) {
        char *reset_url = strdup(s->initial_url);
        if (!reset_url) {
            return ESP_ERR_NO_MEM;
        }
        free(s->current_url);
        s->current_url = reset_url;
    }
    return start_conn_and_rx(s, offset);
}

static int http_read(audio_source_t *base, void *buf, size_t size)
{
    http_source_t *s = (http_source_t *)base;
    if (!buf || size == 0) {
        return -1;
    }

    size_t total = 0;
    uint8_t *dst = buf;
    while (total < size && !atomic_load(&s->base.aborted)) {
        bool notify_buf = false;
        xSemaphoreTake(s->lock, portMAX_DELAY);
        if (s->used > 0) {
            size_t rem = size - total;
            size_t n = rem < s->used ? rem : s->used;
            size_t first = n < s->ring_cap - s->head ? n : s->ring_cap - s->head;
            memcpy(dst + total, s->ring + s->head, first);
            if (n > first) {
                memcpy(dst + total + first, s->ring, n - first);
            }
            s->head = (s->head + n) % s->ring_cap;
            s->used -= n;
            s->read_pos += (int64_t)n;
            total += n;
            xSemaphoreGive(s->lock);
            xSemaphoreGive(s->space_sem);
            continue;
        }
        if (s->rx_failed) {
            xSemaphoreGive(s->lock);
            return -1;
        }
        if (s->eos) {
            xSemaphoreGive(s->lock);
            return (int)total;
        }
        if (!s->buffering_active) {
            s->buffering_active = true;
            notify_buf = true;
        }
        xSemaphoreGive(s->lock);

        if (notify_buf) {
            notify_buffering(s, true);
        }
        xSemaphoreTake(s->data_sem, pdMS_TO_TICKS(AUDIO_HTTP_WAIT_SLICE_MS));
    }

    if (atomic_load(&s->base.aborted)) {
        record_error(s, AUDIO_PLAYBACK_ERR_CANCELLED, ESP_ERR_INVALID_STATE, 0);
        return -1;
    }
    return (int)total;
}

static int http_seek(audio_source_t *base, int64_t position)
{
    http_source_t *s = (http_source_t *)base;
    if (position < 0 || atomic_load(&s->base.aborted)) {
        return -1;
    }
    if (position == s->read_pos) {
        return 0;
    }

    /* Consume small forward seeks straight out of the buffered ring before touching TCP. */
    if (position > s->read_pos) {
        uint64_t skip = (uint64_t)(position - s->read_pos);
        xSemaphoreTake(s->lock, portMAX_DELAY);
        if (skip <= s->used) {
            s->head = (s->head + (size_t)skip) % s->ring_cap;
            s->used -= (size_t)skip;
            s->read_pos = position;
            xSemaphoreGive(s->lock);
            xSemaphoreGive(s->space_sem);
            return 0;
        }
        xSemaphoreGive(s->lock);

        if (skip <= AUDIO_HTTP_SKIP_READ_MAX) {
            uint8_t scratch[256];
            while (s->read_pos < position) {
                size_t chunk = (size_t)(position - s->read_pos);
                if (chunk > sizeof(scratch)) {
                    chunk = sizeof(scratch);
                }
                int r = http_read(base, scratch, chunk);
                if (r <= 0) {
                    return -1;
                }
            }
            return 0;
        }
    }

    if (!s->accept_ranges && s->content_length <= 0) {
        return -1;
    }
    return start_conn_and_rx(s, position) == ESP_OK ? 0 : -1;
}

static uint64_t http_size(audio_source_t *base)
{
    http_source_t *s = (http_source_t *)base;
    return s->content_length > 0 ? (uint64_t)s->content_length : 0;
}

static void http_abort(audio_source_t *base)
{
    http_source_t *s = (http_source_t *)base;
    atomic_store(&s->base.aborted, true);
    atomic_store(&s->rx_stop, true);
    if (s->data_sem) {
        xSemaphoreGive(s->data_sem);
    }
    if (s->space_sem) {
        xSemaphoreGive(s->space_sem);
    }
}

static void http_close(audio_source_t *base)
{
    http_source_t *s = (http_source_t *)base;
    stop_rx_task(s);
    close_client(s);
}

static void http_destroy(audio_source_t *base)
{
    http_source_t *s = (http_source_t *)base;
    http_abort(base);
    http_close(base);
    if (s->headers) {
        for (size_t i = 0; i < s->header_count; i++) {
            free(s->headers[i].name);
            free(s->headers[i].value);
        }
        free(s->headers);
        s->headers = NULL;
    }
    free(s->redirect_location);
    s->redirect_location = NULL;
    free(s->current_url);
    s->current_url = NULL;
    free(s->initial_url);
    s->initial_url = NULL;
    free(s->rx_chunk);
    s->rx_chunk = NULL;
    free(s->ring);
    s->ring = NULL;
    if (s->rx_done) {
        vSemaphoreDelete(s->rx_done);
        s->rx_done = NULL;
    }
    if (s->space_sem) {
        vSemaphoreDelete(s->space_sem);
        s->space_sem = NULL;
    }
    if (s->data_sem) {
        vSemaphoreDelete(s->data_sem);
        s->data_sem = NULL;
    }
    if (s->lock) {
        vSemaphoreDelete(s->lock);
        s->lock = NULL;
    }
    free(s);
}

static const audio_source_ops_t s_http_ops = {
    .open = http_open,
    .read = http_read,
    .seek = http_seek,
    .size = http_size,
    .abort = http_abort,
    .close = http_close,
    .destroy = http_destroy,
};

esp_err_t audio_source_http_create(const audio_playback_source_t *desc, audio_source_t **out)
{
    if (!desc || !desc->uri || !audio_url_is_http(desc->uri) || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;

    http_source_t *s = calloc(1, sizeof(*s));
    if (!s) {
        return ESP_ERR_NO_MEM;
    }
    s->base.ops = &s_http_ops;
    s->timeout_ms = desc->timeout_ms > 0 ? desc->timeout_ms : AUDIO_HTTP_DEFAULT_TIMEOUT_MS;
    s->ring_cap = AUDIO_HTTP_RING_BYTES;
    s->ring = heap_caps_malloc(s->ring_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s->ring) {
        s->ring = malloc(s->ring_cap);
    }
    s->rx_chunk = malloc(AUDIO_HTTP_RX_CHUNK_BYTES);
    s->initial_url = strdup(desc->uri);
    s->current_url = strdup(desc->uri);
    s->lock = xSemaphoreCreateMutex();
    s->data_sem = xSemaphoreCreateBinary();
    s->space_sem = xSemaphoreCreateBinary();
    s->rx_done = xSemaphoreCreateBinary();
    if (!s->ring || !s->rx_chunk || !s->initial_url || !s->current_url ||
            !s->lock || !s->data_sem || !s->space_sem || !s->rx_done) {
        http_destroy(&s->base);
        return ESP_ERR_NO_MEM;
    }

    if (desc->header_count > 0) {
        if (!desc->headers) {
            http_destroy(&s->base);
            return ESP_ERR_INVALID_ARG;
        }
        s->headers = calloc(desc->header_count, sizeof(*s->headers));
        if (!s->headers) {
            http_destroy(&s->base);
            return ESP_ERR_NO_MEM;
        }
        s->header_count = desc->header_count;
        for (size_t i = 0; i < desc->header_count; i++) {
            if (!desc->headers[i].name || !desc->headers[i].name[0] || !desc->headers[i].value) {
                http_destroy(&s->base);
                return ESP_ERR_INVALID_ARG;
            }
            s->headers[i].name = strdup(desc->headers[i].name);
            s->headers[i].value = strdup(desc->headers[i].value);
            if (!s->headers[i].name || !s->headers[i].value) {
                http_destroy(&s->base);
                return ESP_ERR_NO_MEM;
            }
        }
    }

    *out = &s->base;
    return ESP_OK;
}
