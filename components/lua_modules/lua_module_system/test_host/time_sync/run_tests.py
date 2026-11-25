#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Production time worker with host threads and a controllable SDK/clock."""
import os
from pathlib import Path
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[5]
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
HOST = REPO / 'components/runtime/claw_lua_runtime/test_host'
with tempfile.TemporaryDirectory(prefix='claw-time-') as temporary:
    binary = Path(temporary) / 'time-tests'
    includes = [REPO / 'components/lua_modules/lua_module_system/test_host/time_sync/include', REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/lua_modules/lua_module_system/src', REPO / 'components/runtime/claw_lua_runtime/include',
                REPO/'application/edge_agent/managed_components/espressif__lua/lua',
                REPO / 'components/foundation/claw_utils/include', REPO/'components/foundation/claw_hw_registry/include']
    sources = [REPO / 'components/lua_modules/lua_module_system/test_host/time_sync/test_time_sync.c', REPO / 'components/lua_modules/lua_module_system/src/claw_time_sync.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_platform.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c']
    command = [os.environ.get('CC','cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I'+str(p) for p in includes]
    subprocess.run(command + list(map(str,sources)) + ['-pthread','-o',str(binary)],check=True)
    subprocess.run([str(binary)],check=True)
