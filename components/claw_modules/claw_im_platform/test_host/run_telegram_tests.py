#!/usr/bin/env python3
"""Native Telegram workers/Gateway/files with a byte-stream HTTP SDK double under sanitizers."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
MODULES = REPO / 'components/claw_modules'
RUNTIME = MODULES / 'claw_lua_runtime'
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
with tempfile.TemporaryDirectory(prefix='claw-tg-') as directory:
    sources = [HERE / 'test_telegram.c', *[HERE.parent / 'src' / name for name in ('claw_im_attachment.c', 'claw_im_tg.c', 'im_http.c', 'tg_http.c', 'tg_inbound.c')],
               MODULES / 'claw_im_gateway/src/claw_im_gateway.c', MODULES / 'claw_utils/src/claw_json.c',
               MODULES / 'claw_utils/src/claw_http_policy.c', MODULES / 'claw_utils/src/claw_utils_time.c', MODULES / 'claw_utils/src/claw_utils_string.c',
               RUNTIME / 'test_host/host_sync.c', CJSON / 'cJSON.c']
    includes = [RUNTIME / 'test_host/include', HERE.parent / 'include', MODULES / 'claw_im_gateway/include',
                MODULES / 'claw_utils/include', CJSON]
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    binary = Path(directory) / 'telegram'
    subprocess.run(command + ['-pthread', '-lm', '-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc', '-o', str(binary)], check=True)
    data = Path(directory) / 'data'
    data.mkdir()
    subprocess.run([str(binary), str(data)], check=True, timeout=45)
