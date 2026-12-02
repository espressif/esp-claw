#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Run the real Lua bindings, HTTP/SSE transport and MCP SDK with fake network IO."""
from pathlib import Path
import os
import sys
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
MANAGED = REPO / 'application/edge_agent/managed_components'
LUA = MANAGED / 'espressif__lua/lua'
CJSON = MANAGED / 'espressif__cjson/cJSON'

SERVER = '--server' in sys.argv
SERVER_COMPONENT = REPO / 'components/lua_modules/lua_module_mcp_server'

with tempfile.TemporaryDirectory(prefix='claw-mcp-') as directory:
    tmp = Path(directory)
    sdk = tmp / 'sdk'
    shutil.copytree(MANAGED / 'espressif__mcp-c-sdk', sdk)
    # The ESP SDK uses integer pointer handles. Widen only those typedefs on a
    # 64-bit test host; all manager/engine/protocol implementation stays intact.
    header = sdk / 'include/esp_mcp_mgr.h'
    header.write_text(header.read_text().replace('typedef uint32_t esp_mcp_mgr_handle_t;',
        'typedef uintptr_t esp_mcp_mgr_handle_t;').replace('typedef uint32_t esp_mcp_transport_handle_t;',
        'typedef uintptr_t esp_mcp_transport_handle_t;'))
    (tmp / 'sdkconfig.h').write_text('')
    includes = [tmp, REPO / 'components/foundation/settings/include', HERE / 'include', REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/runtime/claw_lua_runtime/include',
        REPO / 'components/network/mcp_protocol/include', LUA, CJSON, sdk / 'include', sdk / 'src/priv_include', HERE.parent / 'src',
        REPO / 'components/lua_modules/lua_module_http/src',
        REPO / 'components/network/mcp_mdns/include', REPO / 'components/foundation/claw_utils/include',
        REPO / 'components/foundation/claw_hw_registry/include']
    sources = sorted(p for p in LUA.glob('*.c') if p.name not in {'lua.c', 'luac.c', 'onelua.c'})
    sources += [RUNTIME / ('src/' + name + '.c') for name in
        ('claw_lua_value', 'claw_lua_development', 'claw_lua_vm', 'claw_lua_stdlib', 'claw_lua_runtime', 'claw_lua_result', 'claw_lua_buffer', 'claw_lua_ipc')]
    sources += [REPO / 'components/runtime/claw_lua_runtime/test_host/host_platform.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c', CJSON / 'cJSON.c',
        REPO / 'components/foundation/claw_hw_registry/src/claw_hw_registry.c', REPO / 'components/foundation/claw_utils/src/claw_service_ref.c', REPO / 'components/foundation/claw_utils/src/claw_utils_file.c', REPO / 'components/foundation/claw_utils/src/claw_http_policy.c']
    sources += sorted((sdk / 'src').glob('*.c')) + sorted((HERE.parent / 'src').glob('*.c'))
    sources += [HERE / 'host_mcp_network.c', REPO / 'components/network/mcp_protocol/src/mcp_protocol.c', REPO / 'components/foundation/claw_utils/src/claw_json.c']
    if SERVER:
        includes.insert(0, REPO / 'components/lua_modules/lua_module_mcp_server/test_host/native/include')
        includes += [REPO / 'components/lua_modules/lua_module_mcp_server/src']
        sources += sorted((REPO / 'components/lua_modules/lua_module_mcp_server/src').glob('*.c')) + sorted((REPO / 'components/lua_modules/lua_module_mcp_server/test_host/native').glob('*.c'))
        sources += [REPO / 'components/network/mcp_mdns/src/mcp_mdns.c']
        includes += [REPO / 'components/runtime/app_registry/include', REPO / 'components/lua_modules/lua_module_app/src']
        sources += sorted((REPO / 'components/runtime/app_registry/src').glob('*.c'))
        sources += sorted((REPO / 'components/lua_modules/lua_module_app/src').glob('*.c'))
        for name in ('mcp_server', 'runtime', 'thread'):
            component = REPO / ('components/lua_modules/lua_module_' + name)
            sources += sorted((component / 'src').glob('*.c'))
            includes.append(component / 'src')
    else:
        sources.append(HERE / 'test_mcp.c')
    binary = tmp / 'test_mcp'
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-DLUA_32BITS=1',
        '-g', '-Wall', '-Wextra', '-Wno-unused-parameter', '-fsanitize=address,undefined',
        '-fno-omit-frame-pointer', '-include', str(HERE / 'include/host_sdk.h'),
        '-include', str(RUNTIME / 'test_host/host_compat.h')]
    if SERVER:
        command += ['-DHOST_REAL_MDNS=1', '-Wl,--wrap=rename']
        import shutil
        shutil.copytree(REPO / 'components/lua_modules/lua_module_app/test_apps/ipc', tmp / 'ipc-apps')
    sources = list(dict.fromkeys(sources))
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    subprocess.run(command + ['-lm', '-ldl', '-pthread', '-o', str(binary)], check=True)
    subprocess.run([str(binary), directory], check=True)
    print('PASS: MCP server/MDNS ownership, asynchronous jobs, inspection and session cancellation' if SERVER else 'PASS: MCP SDK initialize/list/call, SSE, errors, limits, cancellation and cleanup')
