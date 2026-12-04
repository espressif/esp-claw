#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Real Feishu HTTP protocol/token concurrency/files with byte-stream HTTP and RTOS doubles."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[5]
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
with tempfile.TemporaryDirectory(prefix='claw-feishu-backend-') as directory:
    sources = [REPO / 'components/lua_modules/lua_module_im/test_host/platform/test_feishu_backend.c', *[REPO / 'components/lua_modules/lua_module_im/src' / name for name in ('claw_im_attachment.c', 'im_http.c', 'feishu_api.c', 'feishu_media.c', 'claw_im_feishu.c', 'feishu_frame.c', 'feishu_ws.c', 'feishu_inbound.c', 'feishu_post.c')],
               REPO / 'components/lua_modules/lua_module_im/src/claw_im_gateway.c', REPO / 'components/foundation/claw_utils/src/claw_json.c',
               REPO / 'components/foundation/claw_utils/src/claw_http_policy.c', REPO / 'components/foundation/claw_utils/src/claw_utils_file.c', REPO / 'components/foundation/claw_utils/src/claw_utils_time.c', REPO / 'components/foundation/claw_utils/src/claw_utils_string.c',
               REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c', CJSON / 'cJSON.c']
    includes = [REPO / 'components/lua_modules/lua_module_im/src', REPO / 'components/lua_modules/lua_module_im/test_host/platform/include', REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/lua_modules/lua_module_im/src', REPO / 'components/lua_modules/lua_module_im/src',
                REPO / 'components/foundation/claw_utils/include', CJSON]
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    binary = Path(directory) / 'feishu-backend'
    command += [str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/test_host/host_tasks.c')]
    subprocess.run(command + ['-pthread', '-lm', '-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc', '-o', str(binary)], check=True)
    data = Path(directory) / 'data'
    data.mkdir()
    subprocess.run([str(binary), str(data)], check=True, timeout=45)
