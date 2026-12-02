#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""WeChat owner/queue/message parsing with native gateway/files and protocol call doubles."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[5]
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
IDF = Path(os.environ['IDF_PATH'])
CRYPTO = IDF / 'components/mbedtls/mbedtls/tf-psa-crypto'
with tempfile.TemporaryDirectory(prefix='claw-wechat-backend-') as directory:
    sources = [REPO / 'components/lua_modules/lua_module_im/test_host/platform/test_wechat_backend.c', REPO / 'components/lua_modules/lua_module_im/test_host/platform/host_wechat_crypto.c', REPO / 'components/lua_modules/lua_module_im/src/wechat_cipher.c', REPO / 'components/lua_modules/lua_module_im/src/wechat_http.c', REPO / 'components/lua_modules/lua_module_im/src/wechat_upload.c', REPO / 'components/lua_modules/lua_module_im/src/wechat_api.c', REPO / 'components/lua_modules/lua_module_im/src/wechat_send.c',
               *[REPO / 'components/lua_modules/lua_module_im/src' / name for name in ('claw_im_wechat.c', 'wechat_chats.c', 'wechat_message.c', 'wechat_inbound.c', 'claw_im_attachment.c', 'wechat_download.c')],
               REPO / 'components/foundation/claw_utils/src/claw_utils_time.c',
               REPO / 'components/foundation/claw_utils/src/claw_json.c', REPO / 'components/foundation/claw_utils/src/claw_utils_string.c', CJSON / 'cJSON.c',
               REPO / 'components/foundation/claw_utils/src/claw_http_policy.c', REPO / 'components/foundation/claw_utils/src/claw_utils_file.c',
               REPO / 'components/lua_modules/lua_module_im/src/claw_im_gateway.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c',
               CRYPTO / 'utilities/base64.c', CRYPTO / 'utilities/constant_time.c']
    includes = [REPO / 'components/lua_modules/lua_module_im/src', REPO / 'components/lua_modules/lua_module_im/test_host/platform/include', REPO / 'components/runtime/claw_lua_runtime/test_host/include', REPO / 'components/lua_modules/lua_module_im/src',
                REPO / 'components/lua_modules/lua_module_im/src', REPO / 'components/foundation/claw_utils/include', CJSON,
                CRYPTO / 'include', CRYPTO / 'core', CRYPTO / 'utilities', CRYPTO / 'drivers/builtin/include']
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-ffunction-sections', '-DTF_PSA_CRYPTO_CONFIG_FILE="qq_crypto_config.h"', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    binary = Path(directory) / 'wechat-backend'
    command += [str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/test_host/host_tasks.c')]
    subprocess.run(command + ['-pthread', '-lm', '-lcrypto', '-Wl,--gc-sections,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=claw_im_wechat_api_poll,--wrap=claw_im_wechat_api_send_text,--wrap=claw_im_wechat_api_send_image,--wrap=claw_im_wechat_download_file', '-o', str(binary)], check=True)
    data = Path(directory) / 'data'; data.mkdir()
    subprocess.run([str(binary), str(data)], check=True, timeout=60)
