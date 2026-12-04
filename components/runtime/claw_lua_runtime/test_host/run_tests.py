#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Build the business Lua modules against the real runtime with ASan/UBSan."""
import os
from pathlib import Path
import subprocess
import tempfile
import shutil

HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[4]
COMPONENT = HERE.parent
MANAGED = REPO / 'application/edge_agent/managed_components'
LUA = MANAGED / 'espressif__lua/lua'


def main():
    sources = sorted(p for p in LUA.glob('*.c') if p.name not in {'lua.c', 'luac.c', 'onelua.c'})
    if not sources:
        raise SystemExit('Resolve edge_agent managed Lua dependencies before running tests')
    cjson = MANAGED / 'espressif__cjson/cJSON'
    thread = REPO / 'components/lua_modules/lua_module_thread'
    modules = REPO / 'components/lua_modules'
    time_module = modules / 'lua_module_time/src'
    sources += [cjson / 'cJSON.c', REPO / 'components/foundation/claw_hw_registry/src/claw_hw_registry.c',
                REPO / 'components/foundation/claw_utils/src/claw_utils_file.c',
                REPO / 'components/foundation/claw_utils/src/claw_service_ref.c',
                REPO / 'components/foundation/claw_utils/src/claw_http_policy.c',
                HERE / 'host_platform.c', HERE / 'host_sync.c', HERE / 'test_business.c', HERE / 'host_http.c',
                HERE / 'host_inspect_media.c', HERE / 'host_system.c',
                thread / 'src/lua_module_thread.c', thread / 'src/thread_job.c', thread / 'src/thread_sync.c',
                thread / 'src/thread_ipc.c']
    sources += [COMPONENT / 'src' / name for name in ('claw_lua_value.c', 'claw_lua_ipc.c', 'claw_lua_vm.c', 'claw_lua_stdlib.c',
                                                     'claw_lua_development.c', 'claw_lua_runtime.c', 'claw_lua_result.c',
                                                     'claw_lua_buffer.c')]
    includes = [HERE / 'include', LUA, cjson, COMPONENT / 'include', thread / 'src',
                REPO / 'components/foundation/claw_utils/include', REPO / 'components/foundation/settings/include',
                REPO / 'components/foundation/claw_hw_registry/include', modules / 'lua_module_system/src',
                time_module / 'lua', time_module / 'service']
    for name in ('http', 'web_search', 'storage', 'runtime', 'llm_inspect'):
        component = modules / ('lua_module_' + name)
        sources += sorted(p for p in (component / 'src').glob('*.c') if p.name != 'llm_inspect_media.c')
        includes.append(component / 'src')
    sources += sorted((modules / 'lua_module_system/src').glob('*.c'))
    # The native time service is replaced by host_system.c; only the Lua binding is compiled.
    sources += sorted((time_module / 'lua').glob('*.c'))
    with tempfile.TemporaryDirectory(prefix='claw-lua-business-') as directory:
        (Path(directory) / 'sdkconfig.h').write_text('#define CONFIG_APP_SEARCH_HTTP_ALLOWLIST "*"\n')
        binary = Path(directory) / 'business-tests'
        cmd = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-DLUA_32BITS=1', '-include', str(HERE / 'host_compat.h'),
               '-I' + directory] + ['-I' + str(p) for p in includes]
        subprocess.run(cmd + list(map(str, sources)) + ['-lcrypto', '-lm', '-ldl', '-pthread', '-o', str(binary)], check=True)
        shutil.copytree(modules / 'lua_module_runtime/lib', Path(directory) / 'business', dirs_exist_ok=True)
        shutil.copy(HERE / 'development.lua', Path(directory) / 'business/development.lua')
        subprocess.run([str(binary), directory, str(HERE / 'business.lua'),
                        str(modules / 'lua_module_skill/skills/skills_lab_downloader/scripts/download_package.lua')], check=True)


if __name__ == '__main__':
    main()
