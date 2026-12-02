#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Real attachment files/cJSON/Gateway controls under ASan, with SDK transport doubles."""
from pathlib import Path
import os
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[5]
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
with tempfile.TemporaryDirectory(prefix='claw-im-attachments-') as directory:
    binary = Path(directory) / 'attachments'
    sources = [REPO / 'components/lua_modules/lua_module_im/test_host/platform/test_attachments.c', REPO / 'components/lua_modules/lua_module_im/src/claw_im_attachment.c', CJSON / 'cJSON.c',
               REPO / 'components/lua_modules/lua_module_im/src/claw_im_gateway.c', REPO / 'components/foundation/claw_utils/src/claw_http_policy.c', REPO / 'components/foundation/claw_utils/src/claw_utils_file.c',
               REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c']
    includes = [REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/lua_modules/lua_module_im/src', REPO / 'components/lua_modules/lua_module_im/src',
                REPO / 'components/foundation/claw_utils/include', CJSON]
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    command += [str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/test_host/host_tasks.c')]
    subprocess.run(command + ['-pthread', '-o', str(binary)], check=True)
    subprocess.run([str(binary), directory], check=True, timeout=30)
