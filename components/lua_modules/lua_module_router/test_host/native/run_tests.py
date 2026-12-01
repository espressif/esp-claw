#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Exercise the real router, Lua runtime and bindings using only POSIX platform glue."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[5]
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
UTILS = REPO / 'components/foundation/claw_utils'
MANAGED = REPO / 'application/edge_agent/managed_components'
LUA = MANAGED / 'espressif__lua/lua'
CJSON = MANAGED / 'espressif__cjson/cJSON'
with tempfile.TemporaryDirectory(prefix='claw-router-') as directory:
    (Path(directory) / 'sdkconfig.h').write_text('')
    sources = sorted(p for p in LUA.glob('*.c') if p.name not in {'lua.c', 'luac.c', 'onelua.c'})
    sources += [RUNTIME / ('src/' + n + '.c') for n in ('claw_lua_value', 'claw_lua_vm', 'claw_lua_stdlib', 'claw_lua_runtime', 'claw_lua_result', 'claw_lua_buffer', 'claw_lua_ipc')]
    sources += [UTILS / ('src/' + n + '.c') for n in ('claw_event', 'claw_event_json', 'claw_json', 'claw_utils_file', 'claw_utils_time')]
    sources += list((REPO / 'components/lua_modules/lua_module_router/src').glob('*.c'))
    sources += [REPO / 'components/runtime/claw_lua_runtime/test_host/host_platform.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c', CJSON / 'cJSON.c', REPO / 'components/lua_modules/lua_module_router/test_host/native/test_router.c']
    modules = [REPO / ('components/lua_modules/lua_module_' + n + '/src') for n in ('router', 'event_publisher')]
    for module in modules: sources += list(module.glob('*.c'))
    includes = [REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/runtime/claw_lua_runtime/include', LUA, CJSON, REPO / 'components/lua_modules/lua_module_router/src', REPO / 'components/lua_modules/lua_module_router/src', REPO / 'components/foundation/claw_utils/include', REPO / 'components/foundation/claw_hw_registry/include', Path(directory)] + modules
    binary = Path(directory) / 'test_router'
    cmd = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-DLUA_32BITS=1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    sources = list(dict.fromkeys(sources))
    subprocess.run(cmd + ['-I' + str(p) for p in includes] + list(map(str, sources)) + ['-Wl,--wrap=rename', '-Wl,--wrap=mkdir', '-lm', '-ldl', '-pthread', '-o', str(binary)], check=True)
    subprocess.run([str(binary), directory], check=True)
    print('PASS: router snapshots, persistence rollback, cancellation, quotas, templates and Lua authority')
