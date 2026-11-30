#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Exercise the production stream queue with fake HTTP/timer scheduling and ASan/UBSan."""
from pathlib import Path
import os
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[4]
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
HOST = REPO / 'components/runtime/claw_lua_runtime/test_host/include'
with tempfile.TemporaryDirectory(prefix='claw-webim-stream-') as folder:
    directory = Path(folder)
    # Keep the production implementation intact; replace only its platform header.
    source = (HERE.parent / 'http_server_webim_stream.c').read_text()
    (directory / 'http_server_webim_stream.c').write_text(source.replace('"http_server_priv.h"', '"webim_stream_stubs.h"'))
    (directory / 'esp_timer.h').write_text('''#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
typedef struct host_timer_t *esp_timer_handle_t;
typedef struct { void (*callback)(void *); void *arg; const char *name; bool skip_unhandled_events; } esp_timer_create_args_t;
int64_t esp_timer_get_time(void);
esp_err_t esp_timer_create(const esp_timer_create_args_t *, esp_timer_handle_t *);
esp_err_t esp_timer_start_periodic(esp_timer_handle_t, uint64_t);
esp_err_t esp_timer_stop(esp_timer_handle_t);
esp_err_t esp_timer_delete(esp_timer_handle_t);
''')
    includes = [directory, HERE, HOST, CJSON,
                REPO / 'components/runtime/agent_host/include',
                REPO / 'components/foundation/claw_utils/include',
                REPO / 'agent-framework/crates/claw-cabi/include']
    binary = directory / 'test_webim_stream'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-g', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                    '-include', str(REPO / 'components/runtime/claw_lua_runtime/test_host/host_compat.h'),
                    *['-I' + str(path) for path in includes], str(HERE / 'test_webim_stream.c'),
                    str(CJSON / 'cJSON.c'), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
