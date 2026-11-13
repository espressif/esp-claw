#!/usr/bin/env python3
"""WeChat streaming decryption into atomic files, with production native code and host SDK/crypto drivers."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
MODULES = REPO / 'components/claw_modules'
RUNTIME = MODULES / 'claw_lua_runtime'
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
IDF = Path(os.environ.get('IDF_PATH', '/home/lishenhang/esp/idf-gitlab/esp-idf-v6.1'))
CRYPTO = IDF / 'components/mbedtls/mbedtls/tf-psa-crypto'
with tempfile.TemporaryDirectory(prefix='claw-wechat-download-') as directory:
    sources = [HERE / 'test_wechat_download.c', HERE / 'host_wechat_crypto.c', HERE.parent / 'src/wechat_cipher.c', HERE.parent / 'src/wechat_http.c', HERE.parent / 'src/wechat_download.c', HERE.parent / 'src/claw_im_attachment.c', CJSON / 'cJSON.c',
               MODULES / 'claw_utils/src/claw_http_policy.c',
               MODULES / 'claw_im_gateway/src/claw_im_gateway.c', RUNTIME / 'test_host/host_sync.c',
               CRYPTO / 'utilities/base64.c', CRYPTO / 'utilities/constant_time.c']
    includes = [HERE.parent / 'src', HERE / 'include', RUNTIME / 'test_host/include', HERE.parent / 'include',
                MODULES / 'claw_im_gateway/include', MODULES / 'claw_utils/include', CJSON,
                CRYPTO / 'include', CRYPTO / 'core', CRYPTO / 'utilities', CRYPTO / 'drivers/builtin/include']
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-ffunction-sections', '-DTF_PSA_CRYPTO_CONFIG_FILE="qq_crypto_config.h"', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(p) for p in includes] + list(map(str, sources))
    binary = Path(directory) / 'wechat-download'
    subprocess.run(command + ['-pthread', '-lm', '-lcrypto', '-Wl,--gc-sections,--wrap=malloc,--wrap=calloc,--wrap=realloc', '-o', str(binary)], check=True)
    data = Path(directory) / 'data'; data.mkdir()
    subprocess.run([str(binary), str(data)], check=True, timeout=60)
