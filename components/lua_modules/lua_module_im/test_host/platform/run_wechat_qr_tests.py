#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""WeChat QR generations and lifecycle with real workers and bounded HTTP."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[5]
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
IDF = Path(os.environ.get('IDF_PATH', '/home/lishenhang/esp/idf-gitlab/esp-idf-v6.1'))
CRYPTO = IDF / 'components/mbedtls/mbedtls/tf-psa-crypto'
with tempfile.TemporaryDirectory(prefix='claw-wechat-qr-') as directory:
    sources = [REPO / 'components/lua_modules/lua_module_im/test_host/platform/test_wechat_qr.c', REPO / 'components/lua_modules/lua_module_im/src/claw_im_wechat_qr.c', REPO / 'components/lua_modules/lua_module_im/src/wechat_qr_worker.c', REPO / 'components/lua_modules/lua_module_im/src/wechat_http.c', REPO / 'components/lua_modules/lua_module_im/src/wechat_api.c',
               REPO / 'components/foundation/claw_utils/src/claw_json.c', REPO / 'components/foundation/claw_utils/src/claw_utils_string.c', CJSON / 'cJSON.c',
               REPO / 'components/foundation/claw_utils/src/claw_http_policy.c',
               REPO / 'components/lua_modules/lua_module_im/src/claw_im_gateway.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c',
               CRYPTO / 'utilities/base64.c', CRYPTO / 'utilities/constant_time.c']
    includes = [REPO / 'components/lua_modules/lua_module_im/src', REPO / 'components/lua_modules/lua_module_im/test_host/platform/include', REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/lua_modules/lua_module_im/src',
                REPO / 'components/lua_modules/lua_module_im/src', REPO / 'components/foundation/claw_utils/include', CJSON,
                CRYPTO / 'include', CRYPTO / 'core', CRYPTO / 'utilities', CRYPTO / 'drivers/builtin/include']
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-ffunction-sections', '-DTF_PSA_CRYPTO_CONFIG_FILE="qq_crypto_config.h"', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    binary = Path(directory) / 'wechat-qr'
    command += [str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/test_host/host_tasks.c')]
    subprocess.run(command + ['-pthread', '-lm', '-lcrypto', '-Wl,--gc-sections,--wrap=malloc,--wrap=calloc,--wrap=realloc', '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=60)
