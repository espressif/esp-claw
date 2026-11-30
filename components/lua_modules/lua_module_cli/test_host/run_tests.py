#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Run real Lua and bounded libc streams under ASan/UBSan."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
MANAGED = REPO / 'application/edge_agent/managed_components'
LUA = MANAGED / 'espressif__lua/lua'
CJSON = MANAGED / 'espressif__cjson/cJSON'
with tempfile.TemporaryDirectory(prefix='claw-cli-') as directory:
    sources = sorted(p for p in LUA.glob('*.c') if p.name not in {'lua.c', 'luac.c', 'onelua.c'})
    sources += [RUNTIME / ('src/' + name + '.c') for name in
        ('claw_lua_value', 'claw_lua_vm', 'claw_lua_stdlib', 'claw_lua_runtime', 'claw_lua_result', 'claw_lua_buffer', 'claw_lua_ipc')]
    sources += [REPO / 'components/runtime/claw_lua_runtime/test_host/host_platform.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c', CJSON / 'cJSON.c',
        HERE.parent / 'src/lua_module_cli.c', HERE / 'test_cli.c']
    includes = [REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/runtime/claw_lua_runtime/include', LUA, CJSON, HERE.parent / 'src',
        REPO / 'components/foundation/claw_utils/include', REPO / 'components/foundation/claw_hw_registry/include']
    binary = Path(directory) / 'test_cli'
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-DLUA_32BITS=1',
        '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    subprocess.run(command + ['-lm', '-ldl', '-pthread', '-o', str(binary)], check=True)
    subprocess.run([str(binary), directory], check=True)
    print('PASS: CLI quoting, allowlist, bounded/binary output, cancellation, recursion and OOM cleanup')
