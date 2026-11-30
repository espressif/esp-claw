#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Run the IM catalog adapter against a fake Rust ABI and real JSON/storage."""
from pathlib import Path
import os
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[5]
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
STUBS = REPO / 'components/runtime/claw_lua_runtime/test_host/include'

with tempfile.TemporaryDirectory(prefix='claw-im-catalog-') as temporary:
    temp = Path(temporary)
    (temp / 'freertos').mkdir()
    (temp / 'freertos/semphr.h').write_text('''#pragma once
#include <stdlib.h>
typedef void *SemaphoreHandle_t;
#define portMAX_DELAY 0xffffffff
static inline void *xSemaphoreCreateMutex(void) { return malloc(1); }
static inline int xSemaphoreTake(void *lock, unsigned ticks) { return lock != NULL; }
static inline int xSemaphoreGive(void *lock) { return lock != NULL; }
static inline void vSemaphoreDelete(void *lock) { free(lock); }
''')
    (temp / 'esp_random.h').write_text('''#pragma once
#include <stdint.h>
static inline uint32_t esp_random(void) { static uint32_t next; return ++next; }
''')
    binary = temp / 'test_catalog'
    includes = [temp, STUBS, CJSON, REPO / 'components/lua_modules/lua_module_im/src',
                REPO / 'components/runtime/agent_host/include', REPO / 'components/foundation/claw_utils/include',
                REPO/'agent-framework/crates/claw-cabi/include']
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-g', '-Wall',
               '-Wno-unused-parameter', '-fsanitize=address,undefined',
               '-fno-omit-frame-pointer', '-include', str(REPO/'components/runtime/claw_lua_runtime/test_host/host_compat.h')]
    command += ['-I'+str(path) for path in includes]
    command += [str(REPO / 'components/lua_modules/lua_module_im/test_host/session/test_catalog.c'), str(REPO / 'components/foundation/claw_utils/src/claw_utils_file.c'),
                str(CJSON/'cJSON.c'), '-lm', '-o', str(binary)]
    subprocess.run(command, check=True)
    (temp / 'agent').mkdir()
    subprocess.run([str(binary), str(temp)], check=True)
