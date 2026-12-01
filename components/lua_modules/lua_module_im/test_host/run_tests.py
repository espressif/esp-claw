#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Real Lua, gateway and IM bindings; NVS/Agent/network are explicit host doubles."""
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
with tempfile.TemporaryDirectory(prefix='claw-lua-im-') as directory:
    (Path(directory) / 'sdkconfig.h').write_text('')
    sources = sorted(p for p in LUA.glob('*.c') if p.name not in {'lua.c', 'luac.c', 'onelua.c'})
    sources += [RUNTIME / ('src/' + name + '.c') for name in
                ('claw_lua_value', 'claw_lua_vm', 'claw_lua_stdlib', 'claw_lua_runtime', 'claw_lua_result', 'claw_lua_buffer', 'claw_lua_ipc')]
    sources += [REPO / 'components/runtime/claw_lua_runtime/test_host/host_platform.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c', CJSON / 'cJSON.c',
                REPO / 'components/lua_modules/lua_module_im/src/claw_im_gateway.c',
                REPO / 'components/lua_modules/lua_module_im/src/claw_im_session.c',
                REPO / 'components/lua_modules/lua_module_im/src/claw_im_session_command.c',
                HERE.parent / 'src/lua_module_im.c', HERE / 'test_im.c']
    includes = [REPO / 'components/lua_modules/lua_module_im/test_host/session/include', REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/runtime/claw_lua_runtime/include', LUA, CJSON, HERE.parent / 'src',
                REPO / 'components/lua_modules/lua_module_im/src', REPO / 'components/lua_modules/lua_module_im/src',
                REPO / 'components/runtime/agent_host/include',
                REPO / 'components/foundation/claw_utils/include',
                REPO / 'agent-framework/crates/claw-cabi/include', REPO / 'components/foundation/claw_hw_registry/include', Path(directory)]
    binary = Path(directory) / 'test_im'
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-DLUA_32BITS=1',
               '-include', str(REPO / 'components/runtime/claw_lua_runtime/test_host/host_compat.h'), '-g', '-Wall', '-Wextra',
               '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    subprocess.run(command + ['-lm', '-ldl', '-pthread', '-o', str(binary)], check=True)
    subprocess.run([str(binary), directory], check=True, timeout=45)
