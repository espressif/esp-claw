#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""WeChat bounded HTTP transport with SDK event/read/write doubles."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[5]
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
with tempfile.TemporaryDirectory(prefix='claw-wechat-http-') as directory:
    sources = [REPO / 'components/lua_modules/lua_module_im/test_host/platform/test_wechat_http.c', REPO / 'components/lua_modules/lua_module_im/src/wechat_http.c', REPO / 'components/lua_modules/lua_module_im/src/im_http.c',
               REPO / 'components/foundation/claw_utils/src/claw_json.c', CJSON / 'cJSON.c',
               REPO / 'components/lua_modules/lua_module_im/src/claw_im_gateway.c', REPO / 'components/foundation/claw_utils/src/claw_http_policy.c',
               REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c']
    includes = [REPO / 'components/lua_modules/lua_module_im/src', REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/lua_modules/lua_module_im/src', REPO / 'components/lua_modules/lua_module_im/src',
                REPO / 'components/foundation/claw_utils/include', CJSON]
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-ffunction-sections', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    binary = Path(directory) / 'wechat-http'
    command += [str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/test_host/host_tasks.c')]
    subprocess.run(command + ['-pthread', '-lm', '-Wl,--gc-sections,--wrap=malloc,--wrap=calloc,--wrap=realloc', '-o', str(binary)], check=True)
    data = Path(directory) / 'data'
    data.mkdir()
    subprocess.run([str(binary), str(data)], check=True, timeout=45)
