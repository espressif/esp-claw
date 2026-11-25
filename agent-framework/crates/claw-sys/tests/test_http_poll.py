#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Exercise the actual poll shim with a socket and a minimal IDF entrypoint."""
import pathlib
import subprocess
import tempfile

SOURCE = pathlib.Path(__file__).resolve().parents[1] / 'csrc/claw_rs_http_poll.c'
TEST = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "esp_http_client.h"

esp_err_t claw_rs_http_perform_step(esp_http_client_handle_t client);
static int sockets[2];
static int nested;
static int last_errno;
static int last_ready;

static void *ordinary_poll(void *unused)
{
    (void)unused;
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(sockets[0], &readable);
    struct timeval timeout = {0};
    errno = 0;
    assert(select(sockets[0] + 1, &readable, NULL, NULL, &timeout) == 0);
    assert(errno == 0);
    assert(!FD_ISSET(sockets[0], &readable));
    return NULL;
}

esp_err_t esp_http_client_perform(esp_http_client_handle_t client)
{
    if (client == &nested) {
        assert(claw_rs_http_perform_step(NULL) == 0);
        pthread_t other;
        assert(pthread_create(&other, NULL, ordinary_poll, NULL) == 0);
        assert(pthread_join(other, NULL) == 0);
    }
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(sockets[0], &readable);
    struct timeval timeout = {.tv_sec = 1};
    errno = 0;
    int result = select(sockets[0] + 1, &readable, NULL, NULL, &timeout);
    last_errno = errno;
    last_ready = FD_ISSET(sockets[0], &readable);
    return result;
}

int main(void)
{
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    assert(claw_rs_http_perform_step(&nested) == 0);
    clock_gettime(CLOCK_MONOTONIC, &end);
    double elapsed = end.tv_sec - start.tv_sec + (end.tv_nsec - start.tv_nsec) / 1e9;
    assert(elapsed < 0.5); /* Two one-second waits must yield promptly. */
    assert(last_errno == EAGAIN);
    assert(last_ready); /* Async TLS can retry with its original fd_set. */
    ordinary_poll(NULL); /* Scope is restored on return. */

    assert(write(sockets[1], "x", 1) == 1);
    assert(claw_rs_http_perform_step(NULL) == 1);
    assert(last_errno == 0 && last_ready);
    assert(close(sockets[0]) == 0);
    assert(claw_rs_http_perform_step(NULL) == -1);
    assert(last_errno == EBADF); /* Real socket failures remain failures. */
    close(sockets[1]);
    puts("Rust HTTP poll shim: PASS");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='claw-http-poll-') as directory:
    root = pathlib.Path(directory)
    (root / 'esp_http_client.h').write_text(
        'typedef int esp_err_t;\n'
        'typedef void *esp_http_client_handle_t;\n'
        'esp_err_t esp_http_client_perform(esp_http_client_handle_t);\n'
    )
    (root / 'test.c').write_text(TEST)
    binary = root / 'test'
    subprocess.run([
        'cc', '-std=c11', '-D_POSIX_C_SOURCE=200809L', '-Wall', '-Wextra', '-Werror',
        '-pthread', '-I', str(root), str(SOURCE), str(root / 'test.c'),
        '-Wl,--wrap=select', '-o', str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True, timeout=10)
