#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[4]
HOST = ROOT / 'components/runtime/claw_lua_runtime/test_host/include'
CJSON = ROOT / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
with tempfile.TemporaryDirectory(prefix='http-json-') as directory:
    build = Path(directory)
    (build / 'sdkconfig.h').write_text('#define CONFIG_APP_HTTP_WS_CLIENTS 2\n')
    includes = [HERE / 'include', build, HOST, HERE.parent, HERE.parent / 'include',
                ROOT / 'application/edge_agent/components/app_config/include',
                ROOT / 'components/foundation/settings/include',
                ROOT / 'components/foundation/claw_utils/include',
                ROOT / 'components/foundation/claw_hw_registry/include',
                ROOT / 'components/runtime/claw_lua_runtime/include', CJSON]
    includes += [p.parent for p in (ROOT / 'components').rglob('*_settings.def')]
    sources = [HERE / 'test_json.c', HERE.parent / 'http_server_json.c',
               ROOT / 'components/foundation/claw_utils/src/claw_json.c', CJSON / 'cJSON.c']
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
               '-include', str(ROOT / 'components/runtime/claw_lua_runtime/test_host/host_compat.h')]
    binary = build / 'test'
    subprocess.run(command + ['-I' + str(p) for p in includes] + list(map(str, sources)) + ['-lm', '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
