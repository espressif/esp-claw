/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include "esp_http_client.h"
#include "esp_log.h"

#define CLAW_HTTP_POLL_US 10000
/* IDF's header writer closes the connection when a write poll times out, and with Wi-Fi power save
 * the send buffer can stay full for a few listen intervals; bound it so cancellation stays prompt. */
#define CLAW_HTTP_WRITE_POLL_US 1000000
#define CLAW_US_PER_S 1000000

/* Borrowed synchronous call scope; other tasks and HTTP clients keep their
 * normal select semantics. The Rust driver owns the overall request deadline. */
static _Thread_local bool s_http_poll_scope;
static atomic_bool s_log_filter_installed;
static vprintf_like_t s_next_vprintf;

/* ESP-IDF log formats that async perform turns into EAGAIN/Pending: every
 * 10 ms poll timeout, and a non-blocking TLS write that hit a full send buffer.
 * The same formats also report real socket errors, which keep a non-EAGAIN errno. */
static const char *const s_expected_logs[] = {
    "Poll timeout or error",
    "Connection timed out before data was ready",
    "esp_tls_conn_write error",
};

static bool http_poll_log_expected(const char *format)
{
    if (errno != EAGAIN) {
        return false;
    }
    for (size_t i = 0; i < sizeof(s_expected_logs) / sizeof(s_expected_logs[0]); i++) {
        if (strstr(format, s_expected_logs[i])) {
            return true;
        }
    }
    return false;
}

static int http_poll_vprintf(const char *format, va_list args)
{
    if (s_http_poll_scope && format && http_poll_log_expected(format)) {
        return 0;
    }
    vprintf_like_t next = s_next_vprintf;
    return next ? next(format, args) : vprintf(format, args);
}

int __real_select(int nfds, fd_set *readfds, fd_set *writefds,
                  fd_set *exceptfds, struct timeval *timeout);

int __wrap_select(int nfds, fd_set *readfds, fd_set *writefds,
                  fd_set *exceptfds, struct timeval *timeout)
{
    if (!s_http_poll_scope) {
        return __real_select(nfds, readfds, writefds, exceptfds, timeout);
    }

    fd_set saved_read, saved_write, saved_except;
    if (readfds) {
        saved_read = *readfds;
    }
    if (writefds) {
        saved_write = *writefds;
    }
    if (exceptfds) {
        saved_except = *exceptfds;
    }
    /* esp_transport_poll_write passes only write and error sets; async connect also passes a read set. */
    long poll_us = writefds && !readfds ? CLAW_HTTP_WRITE_POLL_US : CLAW_HTTP_POLL_US;
    struct timeval poll_timeout = {.tv_sec = poll_us / CLAW_US_PER_S, .tv_usec = poll_us % CLAW_US_PER_S};
    if (timeout && (long long)timeout->tv_sec * CLAW_US_PER_S + timeout->tv_usec < poll_us) {
        poll_timeout = *timeout;
    }
    int result = __real_select(nfds, readfds, writefds, exceptfds, &poll_timeout);
    if (result == 0) {
        /* IDF's async TLS connect reuses its fd_sets across polls. Also mark
         * pending body reads EAGAIN so perform preserves its parser/offsets,
         * rather than closing a partially received response on a poll timeout. */
        if (readfds) {
            *readfds = saved_read;
        }
        if (writefds) {
            *writefds = saved_write;
        }
        if (exceptfds) {
            *exceptfds = saved_except;
        }
        errno = EAGAIN;
    }
    return result;
}

esp_err_t claw_rs_http_perform_step(esp_http_client_handle_t client)
{
    if (!atomic_exchange(&s_log_filter_installed, true)) {
        s_next_vprintf = esp_log_set_vprintf(http_poll_vprintf);
    }
    bool previous_scope = s_http_poll_scope;
    s_http_poll_scope = true;
    esp_err_t result = esp_http_client_perform(client);
    s_http_poll_scope = previous_scope;
    return result;
}
