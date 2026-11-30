#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Run real Lua and native session service and app event bridge under ASan/UBSan."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[4]
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
MANAGED = REPO / 'application/edge_agent/managed_components'
LUA = MANAGED / 'espressif__lua/lua'
CJSON = MANAGED / 'espressif__cjson/cJSON'
with tempfile.TemporaryDirectory(prefix='claw-agent-service-') as directory:
    (Path(directory)/'sdkconfig.h').write_text('#define CONFIG_APP_SCHEDULER 1\n')
    sources = sorted(p for p in LUA.glob('*.c') if p.name not in {'lua.c', 'luac.c', 'onelua.c'})
    sources += [RUNTIME / ('src/' + name + '.c') for name in
        ('claw_lua_value', 'claw_lua_vm', 'claw_lua_stdlib', 'claw_lua_runtime', 'claw_lua_result', 'claw_lua_buffer', 'claw_lua_ipc')]
    sources += [REPO / 'components/foundation/claw_utils/src/claw_service_ref.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_platform.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c', CJSON / 'cJSON.c',
        REPO / 'components/runtime/agent_host/src/agent_host.c', HERE / 'test_agent_service.c', HERE / 'agent_ffi_double.c',
        REPO / 'components/lua_modules/lua_module_agent/src/lua_module_agent.c',
        REPO / 'application/edge_agent/main/app_bridges.c',
        REPO / 'components/runtime/agent_host/src/agent_host_router_event.c',
        REPO / 'components/runtime/agent_host/src/agent_host_mailbox.c',
        REPO / 'components/runtime/agent_host/src/agent_host_console.c']
    includes = [Path(directory), REPO / 'components/runtime/agent_host/src', REPO / 'components/lua_modules/lua_module_scheduler/src', REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/runtime/claw_lua_runtime/include', LUA, CJSON, REPO / 'components/runtime/agent_host/include',
        REPO / 'agent-framework/crates/claw-cabi/include',
        REPO / 'components/lua_modules/lua_module_agent/src',
        REPO / 'components/lua_modules/lua_module_app/src',
        REPO / 'components/runtime/app_registry/include',
        REPO / 'components/lua_modules/lua_module_im/src',
        REPO / 'components/lua_modules/lua_module_router/src',
        REPO / 'application/edge_agent/main',
        REPO / 'components/foundation/settings/include',
        REPO / 'components/network/mcp_mdns/include',
        REPO / 'components/network/wifi_manager/include',
        REPO / 'components/foundation/claw_utils/include', REPO / 'components/foundation/claw_hw_registry/include']
    binary = Path(directory) / 'test_agent_service'
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-DLUA_32BITS=1',
        '-include', str(REPO / 'components/runtime/claw_lua_runtime/test_host/host_compat.h'), '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    subprocess.run(command + ['-lm', '-ldl', '-pthread', '-o', str(binary)], check=True)
    subprocess.run([str(binary), directory], check=True)
    print('PASS: Agent FIFO, stream ownership, aggregation, reentry, Lua scope and app bridge')
