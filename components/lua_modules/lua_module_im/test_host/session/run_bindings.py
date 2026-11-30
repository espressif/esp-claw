#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Exercise real IM cursor ownership, NVS format and user commands under ASan/UBSan."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[5]
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
with tempfile.TemporaryDirectory(prefix='claw-im-bindings-') as directory:
    binary = Path(directory) / 'bindings'
    sources = [REPO / 'components/lua_modules/lua_module_im/test_host/session/test_bindings.c', REPO / 'components/lua_modules/lua_module_im/src/claw_im_session.c',
               REPO / 'components/lua_modules/lua_module_im/src/claw_im_session_command.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c']
    includes = [REPO / 'components/lua_modules/lua_module_im/test_host/session/include', REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/lua_modules/lua_module_im/src', CJSON,
                REPO / 'components/runtime/agent_host/include', REPO / 'components/foundation/claw_utils/include',
                REPO / 'agent-framework/crates/claw-cabi/include']
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-include',
               str(REPO / 'components/runtime/claw_lua_runtime/test_host/host_compat.h')]
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    subprocess.run(command + ['-pthread', '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=30)
