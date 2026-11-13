#!/usr/bin/env python3
"""WeChat bounded HTTP transport with SDK event/read/write doubles."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
MODULES = REPO / 'components/claw_modules'
RUNTIME = MODULES / 'claw_lua_runtime'
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
with tempfile.TemporaryDirectory(prefix='claw-wechat-http-') as directory:
    sources = [HERE / 'test_wechat_http.c', HERE.parent / 'src/wechat_http.c', HERE.parent / 'src/im_http.c',
               MODULES / 'claw_utils/src/claw_json.c', CJSON / 'cJSON.c',
               MODULES / 'claw_im_gateway/src/claw_im_gateway.c', MODULES / 'claw_utils/src/claw_http_policy.c',
               RUNTIME / 'test_host/host_sync.c']
    includes = [HERE.parent / 'src', RUNTIME / 'test_host/include', HERE.parent / 'include', MODULES / 'claw_im_gateway/include',
                MODULES / 'claw_utils/include', CJSON]
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-ffunction-sections', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    binary = Path(directory) / 'wechat-http'
    subprocess.run(command + ['-pthread', '-lm', '-Wl,--gc-sections,--wrap=malloc,--wrap=calloc,--wrap=realloc', '-o', str(binary)], check=True)
    data = Path(directory) / 'data'
    data.mkdir()
    subprocess.run([str(binary), str(data)], check=True, timeout=45)
