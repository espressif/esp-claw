#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Production scheduler, persistence and Lua API with ASan/UBSan and controllable publication/NVS."""
import os
from pathlib import Path
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[5]
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
HOST = REPO / 'components/runtime/claw_lua_runtime/test_host'
LUA = REPO / 'application/edge_agent/managed_components/espressif__lua/lua'
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
MODULE = REPO / 'components/lua_modules/lua_module_scheduler'
with tempfile.TemporaryDirectory(prefix='claw-scheduler-') as temporary:
    binary = Path(temporary) / 'scheduler-tests'
    (Path(temporary) / 'sdkconfig.h').write_text('')
    includes = [Path(temporary), REPO/'components/foundation/settings/include', REPO / 'components/lua_modules/lua_module_scheduler/test_host/native/include', REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/lua_modules/lua_module_scheduler/src', REPO / 'components/lua_modules/lua_module_scheduler/src', REPO / 'components/runtime/claw_lua_runtime/include', LUA, CJSON,
                MODULE/'src',
                REPO / 'components/foundation/claw_utils/include', REPO/'components/foundation/claw_hw_registry/include']
    sources = sorted(p for p in LUA.glob('*.c') if p.name not in {'lua.c','luac.c','onelua.c'})
    sources += [REPO/'components/foundation/claw_utils/src/claw_service_ref.c', REPO/'components/foundation/claw_utils/src/claw_utils_file.c', CJSON/'cJSON.c'] + sorted(p for p in (REPO / 'components/lua_modules/lua_module_scheduler/src').glob('*.c'))
    sources += [REPO / 'components/runtime/claw_lua_runtime/src'/name for name in ['claw_lua_value.c','claw_lua_vm.c','claw_lua_stdlib.c','claw_lua_runtime.c','claw_lua_ipc.c','claw_lua_result.c','claw_lua_buffer.c']]
    sources += [REPO / 'components/lua_modules/lua_module_scheduler/test_host/native/test_scheduler.c', REPO / 'components/lua_modules/lua_module_scheduler/test_host/native/host_nvs.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_platform.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c', MODULE/'src/lua_module_scheduler.c']
    command = [os.environ.get('CC','cc'), '-std=gnu11', '-D_GNU_SOURCE', '-DLUA_32BITS=1', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-include', str(RUNTIME / 'test_host/host_compat.h')]
    command += ['-I'+str(p) for p in includes]
    sources = list(dict.fromkeys(sources))
    subprocess.run(command + list(map(str,sources)) + ['-Wl,--wrap=mkdir','-pthread','-lm','-ldl','-o',str(binary)],check=True)
    subprocess.run([str(binary), temporary],check=True)
