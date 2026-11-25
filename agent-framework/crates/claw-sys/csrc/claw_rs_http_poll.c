/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <stdbool.h>
#include <sys/select.h>
#include "esp_http_client.h"

#define CLAW_HTTP_POLL_US 10000

/* Borrowed synchronous call scope; other tasks and HTTP clients keep their
 * normal select semantics. The Rust driver owns the overall request deadline. */
static _Thread_local bool s_http_poll_scope;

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
    struct timeval poll_timeout = {.tv_usec = CLAW_HTTP_POLL_US};
    if (timeout && timeout->tv_sec == 0 && timeout->tv_usec < CLAW_HTTP_POLL_US) {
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
    bool previous_scope = s_http_poll_scope;
    s_http_poll_scope = true;
    esp_err_t result = esp_http_client_perform(client);
    s_http_poll_scope = previous_scope;
    return result;
}
