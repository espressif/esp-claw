#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Run the production app bridge against IM, router and App doubles under ASan/UBSan."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[4]
MAIN = HERE.parent
MANAGED = MAIN.parent / 'managed_components'
CJSON = MANAGED / 'espressif__cjson/cJSON'
COMPONENTS = REPO / 'components'
with tempfile.TemporaryDirectory(prefix='claw-app-bridges-') as directory:
    (Path(directory)/'sdkconfig.h').write_text('#define CONFIG_APP_SCHEDULER 1\n')
    sources = [HERE / 'test_app_bridges.c', MAIN / 'app_bridges.c', CJSON / 'cJSON.c',
        COMPONENTS / 'runtime/agent_host/src/agent_host_router_event.c']
    includes = [Path(directory), MAIN, CJSON, MANAGED / 'espressif__lua/lua', COMPONENTS / 'runtime/claw_lua_runtime/test_host/include',
        COMPONENTS / 'runtime/claw_lua_runtime/include', COMPONENTS / 'runtime/agent_host/include',
        COMPONENTS / 'runtime/agent_host/src', REPO / 'agent-framework/crates/claw-cabi/include',
        COMPONENTS / 'lua_modules/lua_module_app/src', COMPONENTS / 'runtime/app_registry/include',
        COMPONENTS / 'lua_modules/lua_module_im/src', COMPONENTS / 'lua_modules/lua_module_router/src',
        COMPONENTS / 'lua_modules/lua_module_scheduler/src', COMPONENTS / 'foundation/settings/include',
        COMPONENTS / 'network/mcp_mdns/include', COMPONENTS / 'network/wifi_manager/include',
        COMPONENTS / 'foundation/claw_utils/include', COMPONENTS / 'foundation/claw_hw_registry/include']
    binary = Path(directory) / 'test_app_bridges'
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-DLUA_32BITS=1',
        '-include', str(COMPONENTS / 'runtime/claw_lua_runtime/test_host/host_compat.h'), '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    subprocess.run(command + ['-lm', '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
    print('PASS: app bridge routing, delivery authority, IM pending state and Wi-Fi events')
