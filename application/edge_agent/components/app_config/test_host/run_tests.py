#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Exercise production coordinator/store/schemas with real pthreads and cJSON under sanitizers."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[4]
RUNTIME = ROOT / 'components/runtime/claw_lua_runtime/test_host'
SETTINGS = ROOT / 'components/foundation/settings'
CJSON = ROOT / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
with tempfile.TemporaryDirectory(prefix='claw-settings-') as directory:
    build = Path(directory)
    config = '#define CONFIG_APP_WIFI_SSID ""\n#define CONFIG_APP_WIFI_PASSWORD ""\n#define CONFIG_APP_SEARCH_HTTP_ALLOWLIST "*"\n'
    for name in ('IM_TG', 'IM_QQ', 'IM_FEISHU', 'IM_WECHAT', 'LUA_MODULE_WEB_SEARCH', 'LUA_MODULE_HTTP', 'SCHEDULER', 'TIME_SYNC'):
        config += f'#define CONFIG_APP_{name} 1\n'
    (build / 'sdkconfig.h').write_text(config)
    includes = [build, SETTINGS / 'test_host/include', RUNTIME / 'include', HERE.parent / 'include',
                SETTINGS / 'include', ROOT / 'agent-framework/crates/claw-cabi/include',
                ROOT / 'components/foundation/claw_utils/include', ROOT / 'components/foundation/claw_hw_registry/include',
                ROOT / 'components/runtime/claw_lua_runtime/include', CJSON]
    sources = [HERE / 'test_settings.c', HERE / 'host_task.c', HERE.parent / 'app_config.c', HERE.parent / 'app_config_catalog.c',
               ROOT / 'components/foundation/claw_utils/src/claw_json.c', SETTINGS / 'settings_store.c', SETTINGS / 'settings_schema.c', SETTINGS / 'test_host/host_nvs.c',
               ROOT / 'components/foundation/claw_utils/src/claw_service_ref.c', RUNTIME / 'host_sync.c', CJSON / 'cJSON.c']
    for path in sorted((ROOT / 'components').rglob('*_settings.def')):
        includes.append(path.parent)
        source = path.with_suffix('.c')
        if not source.exists():
            source = next(p for p in (path.parent.parent / source.name, path.parent.parent / 'src' / source.name) if p.exists())
        sources.append(source)
    binary = build / 'test_settings'
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-Wno-unused-parameter', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
               '-include', str(RUNTIME / 'host_compat.h')]
    subprocess.run(command + ['-I' + str(p) for p in includes] + list(map(str, sources)) + ['-pthread', '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=30)
