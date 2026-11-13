#!/usr/bin/env python3
"""Real Feishu HTTP protocol/token concurrency/files with byte-stream HTTP and RTOS doubles."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
MODULES = REPO / 'components/claw_modules'
RUNTIME = MODULES / 'claw_lua_runtime'
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
with tempfile.TemporaryDirectory(prefix='claw-feishu-backend-') as directory:
    sources = [HERE / 'test_feishu_backend.c', *[HERE.parent / 'src' / name for name in ('claw_im_attachment.c', 'im_http.c', 'feishu_api.c', 'feishu_media.c', 'claw_im_feishu.c', 'feishu_frame.c', 'feishu_ws.c', 'feishu_inbound.c', 'feishu_post.c')],
               MODULES / 'claw_im_gateway/src/claw_im_gateway.c', MODULES / 'claw_utils/src/claw_json.c',
               MODULES / 'claw_utils/src/claw_http_policy.c', MODULES / 'claw_utils/src/claw_utils_time.c', MODULES / 'claw_utils/src/claw_utils_string.c',
               RUNTIME / 'test_host/host_sync.c', CJSON / 'cJSON.c']
    includes = [HERE.parent / 'src', HERE / 'include', RUNTIME / 'test_host/include', HERE.parent / 'include', MODULES / 'claw_im_gateway/include',
                MODULES / 'claw_utils/include', CJSON]
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    binary = Path(directory) / 'feishu-backend'
    subprocess.run(command + ['-pthread', '-lm', '-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc', '-o', str(binary)], check=True)
    data = Path(directory) / 'data'
    data.mkdir()
    subprocess.run([str(binary), str(data)], check=True, timeout=45)
