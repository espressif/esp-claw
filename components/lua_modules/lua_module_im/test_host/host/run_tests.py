#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""IM host ownership and settings application against stubbed backends."""
from pathlib import Path
import os
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[4]
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
IM = REPO / 'components/lua_modules/lua_module_im/src'
with tempfile.TemporaryDirectory(prefix='claw-im-host-') as directory:
    temp = Path(directory)
    (temp / 'sdkconfig.h').write_text(''.join('#define CONFIG_CLAW_IM_' + p + ' 1\n' for p in ('TG', 'QQ', 'FEISHU', 'WECHAT', 'LOCAL')))
    (temp / 'esp_check.h').write_text('''#pragma once
#include "esp_err.h"
#define ESP_RETURN_ON_ERROR(expr, tag, ...) do { (void)(tag); esp_err_t err_ = (expr); if (err_ != ESP_OK) return err_; } while (0)
#define ESP_RETURN_ON_FALSE(cond, err, tag, ...) do { (void)(tag); if (!(cond)) return (err); } while (0)
''')
    includes = [temp, REPO / 'components/runtime/claw_lua_runtime/test_host/include', IM,
                REPO / 'components/runtime/agent_host/include', REPO / 'agent-framework/crates/claw-cabi/include',
                REPO / 'components/foundation/claw_utils/include', REPO / 'components/foundation/settings/include', CJSON]
    sources = [HERE / 'test_im_host.c', IM / 'claw_im_host.c', REPO / 'components/foundation/settings/settings_schema.c',
               REPO / 'components/foundation/claw_utils/src/claw_json.c']
    sources += [IM / name for name in ('telegram_settings.c', 'qq_settings.c', 'feishu_settings.c', 'wechat_settings.c')]
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-Wno-unused-parameter', '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections', '-include', str(REPO / 'components/runtime/claw_lua_runtime/test_host/host_compat.h'),
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    binary = temp / 'test'
    subprocess.run(command + ['-I' + str(p) for p in includes] + list(map(str, sources)) + ['-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
