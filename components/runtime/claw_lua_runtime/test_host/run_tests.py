#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Build the real Lua sources with ASan/UBSan under both Lua numeric ABIs."""
import os
import argparse
import json
import random
from pathlib import Path
import subprocess
import tempfile
import shutil
import hashlib

HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[4]
COMPONENT = HERE.parent
MANAGED = REPO / 'application/edge_agent/managed_components'
LUA = MANAGED / 'espressif__lua/lua'


def run_registry_tests():
    with tempfile.TemporaryDirectory(prefix='claw-lua-registry-') as directory:
        binary = Path(directory) / 'registry'
        includes = [HERE / 'include', COMPONENT / 'include', REPO / 'components/foundation/claw_utils/include',
                    REPO / 'components/foundation/claw_hw_registry/include']
        sources = [COMPONENT / 'src/claw_lua_module_registry.c', HERE / 'host_sync.c', HERE / 'test_module_registry.c']
        cmd = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
        subprocess.run(cmd + ['-I' + str(p) for p in includes] + list(map(str, sources)) + ['-pthread', '-o', str(binary)],
                       check=True)
        subprocess.run([str(binary)], check=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--suite', choices=('all', 'registry', 'value', 'runtime', 'business', 'storage'), default='all')
    suite = parser.parse_args().suite
    if suite in ('all', 'registry'):
        run_registry_tests()
    if suite == 'registry':
        return
    sources = sorted(p for p in LUA.glob('*.c') if p.name not in {'lua.c', 'luac.c', 'onelua.c'})
    if not sources:
        raise SystemExit('Resolve edge_agent managed Lua dependencies before running tests')
    sources += [REPO / 'components/runtime/claw_lua_runtime/src/claw_lua_value.c', REPO / 'components/runtime/claw_lua_runtime/test_host/test_value.c']
    script = REPO / 'components/lua_modules/lua_module_json/test/json_roundtrip.lua'
    with tempfile.TemporaryDirectory(prefix='claw-lua-value-') as directory:
        (Path(directory)/'sdkconfig.h').write_text('#define CONFIG_APP_SEARCH_HTTP_ALLOWLIST "*"\n#define CONFIG_CLAW_THREAD_IPC_BENCHMARK 1\n')
        rng = random.Random(427)

        def value(depth=0):
            choice = rng.randrange(4 if depth >= 4 else 6)
            if choice == 0:
                return None
            if choice == 1:
                return bool(rng.randrange(2))
            if choice == 2:
                return rng.randrange(-2147483648, 2147483648)
            if choice == 3:
                return ''.join(rng.choice('abc搜索😀\\"\n\x00') for _ in range(rng.randrange(30)))
            if choice == 4:
                return [value(depth + 1) for _ in range(rng.randrange(8))]
            return {f'key{i}': value(depth + 1) for i in range(rng.randrange(8))}

        cases = [{'case': i, 'value': value()} for i in range(200)]
        oracle = Path(directory) / 'oracle.lua'
        oracle.write_text('local json = require("json")\n' + '\n'.join(
            'print(json.encode(json.decode([=[' + json.dumps(case, ensure_ascii=True) + ']=])))'
            for case in cases))
        for bits in ((1, 0) if suite in ('all', 'value') else ()):
            binary = Path(directory) / f'value-{bits}'
            cmd = [os.environ.get('CC', 'cc'), '-std=gnu11', '-g', '-Wall', '-Wextra',
                   '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                   f'-DLUA_32BITS={bits}', '-I' + str(LUA),
                   '-I' + str(REPO / 'components/runtime/claw_lua_runtime/include')]
            subprocess.run(cmd + list(map(str, sources)) + ['-lm', '-ldl', '-o', str(binary)], check=True)
            subprocess.run([str(binary), str(script)], check=True)
            if bits:
                for contract in ('components/lua_modules/lua_module_app/test_host/app_store_worker.lua',
                                 'tools/lua_lvgl_web_sim/tests/ipc_contract.lua'):
                    subprocess.run([str(binary), contract], cwd=REPO, check=True)
            output = subprocess.run([str(binary), str(oracle)], check=True, capture_output=True, text=True)
            decoded = [json.loads(line) for line in output.stdout.splitlines()[:-1]]
            assert decoded == cases, "Lua round trips differ from Python's JSON parser"
            print(f'200 independent JSON oracle cases passed (LUA_32BITS={bits})')

        if suite == 'value':
            return
        cjson = MANAGED / 'espressif__cjson/cJSON'
        thread = REPO / 'components/lua_modules/lua_module_thread'
        runtime_sources = [p for p in sources if p.name != 'test_value.c']
        runtime_sources += [cjson / 'cJSON.c', COMPONENT / 'src/claw_lua_ipc.c', REPO / 'components/runtime/claw_lua_runtime/src/claw_lua_vm.c', COMPONENT / 'src/claw_lua_stdlib.c',
                            COMPONENT / 'src/claw_lua_development.c', REPO / 'components/foundation/claw_hw_registry/src/claw_hw_registry.c',
                            REPO / 'components/runtime/claw_lua_runtime/src/claw_lua_runtime.c', REPO / 'components/runtime/claw_lua_runtime/src/claw_lua_result.c', REPO / 'components/runtime/claw_lua_runtime/src/claw_lua_buffer.c',
                            REPO / 'components/runtime/claw_lua_runtime/test_host/host_platform.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_sync.c', REPO / 'components/runtime/claw_lua_runtime/test_host/test_runtime.c',
                            thread / 'src/lua_module_thread.c', thread / 'src/thread_job.c', thread / 'src/thread_sync.c',
                            thread / 'src/thread_ipc.c', thread / 'src/thread_benchmark.c']
        binary = Path(directory) / 'runtime'
        cmd = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-DLUA_32BITS=1', '-include', str(HERE / 'host_compat.h'),
               '-I' + str(REPO / 'components/runtime/claw_lua_runtime/test_host/include'), '-I' + str(LUA), '-I' + str(cjson),
               '-I' + str(REPO / 'components/runtime/claw_lua_runtime/include'), '-I' + str(thread / 'src'),
               '-I' + str(REPO / 'components/foundation/claw_utils/include'),
               '-I' + str(REPO / 'components/foundation/settings/include'), '-I' + directory,
               '-I' + str(REPO / 'components/foundation/claw_hw_registry/include')]
        if suite in ('all', 'runtime'):
            image = REPO / 'components/lua_modules/lua_module_image'
            media = [image / 'src/lua_image.c', image / 'src/lua_image_transform.c', image / 'test_host/frame_probe.c']
            media_flags = ['-I' + str(image / 'src'), '-I' + str(MANAGED / 'espressif__esp_new_jpeg/include')]
            subprocess.run(cmd + media_flags + list(map(str, runtime_sources + media)) + ['-Wl,--wrap=mkdir', '-lm', '-ldl', '-pthread', '-o', str(binary)], check=True)
            shutil.copytree(thread / 'test_apps/thread_smoke_test/main/lua', Path(directory) / 'data/thread_test')
            shutil.copy(thread / 'test/thread_ipc_benchmark.lua', Path(directory) / 'data/thread_test')
            shutil.copy(image / 'test_host/frame_transfer.lua', Path(directory) / 'data/thread_test')
            shutil.copy(image / 'test_host/frame_transform.lua', Path(directory) / 'data/thread_test')
            (Path(directory) / 'data/environment').mkdir()
            shutil.copy(HERE / 'environment.lua', Path(directory) / 'data/environment/main.lua')
            subprocess.run([str(binary), directory], check=True)
        if suite == 'runtime':
            return
        modules = REPO / 'components/lua_modules'
        business = [p for p in runtime_sources if p.name != 'test_runtime.c']
        for name in ('http', 'web_search', 'storage', 'runtime', 'llm_inspect', 'system'):
            component = modules / ('lua_module_' + name)
            business += sorted(p for p in (component / 'src').glob('*.c') if p.name not in {'llm_inspect_media.c', 'claw_time_sync.c', 'claw_time_sync_service.c'})
            cmd += ['-I' + str(component / 'src')]
        business += [REPO / 'components/foundation/claw_utils/src/claw_service_ref.c', REPO / 'components/foundation/claw_utils/src/claw_http_policy.c', REPO / 'components/runtime/claw_lua_runtime/test_host/test_business.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_http.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_inspect_media.c', REPO / 'components/runtime/claw_lua_runtime/test_host/host_system.c']
        cmd += ['-I' + str(REPO / 'components/lua_modules/lua_module_system/src')]
        if suite in ('all', 'storage'):
            storage = modules / 'lua_module_storage'
            storage_sources = [p for p in business if p.name != 'test_business.c']
            storage_sources += [HERE / 'test_storage.c']
            for bits in (1, 0):
                test_root = Path(directory) / f'storage-{bits}'
                data = test_root / 'data'
                (data / 'fixtures').mkdir(parents=True)
                (test_root / 'system').mkdir()
                large = b'x' * 4093 + b'needle' + b'z' * (300 * 1024) + b'\n'
                (data / 'large.lua').write_bytes(large)
                (data / 'fixtures/search.lua').write_bytes(large)
                (data / 'link.lua').symlink_to('/etc/passwd')
                old_bytes, new_bytes = b'original', b'updated'
                journal = 'CLAW-EDIT-1\n' + hashlib.sha256(old_bytes).hexdigest() + '\n'
                journal += hashlib.sha256(new_bytes).hexdigest() + '\n'
                for name, target, backup, temporary, record in (
                    ('orphan',old_bytes,None,b'unfinished',None),
                    ('rollback',None,old_bytes,b'truncated',journal),
                    ('committed',new_bytes,old_bytes,None,journal),
                    ('ambiguous',b'outside writer',old_bytes,new_bytes,journal),
                    ('malformed',old_bytes,None,new_bytes,'bad journal'),
                ):
                    for suffix, content in (('',target),('.claw-edit.bak',backup),('.claw-edit.new',temporary),('.claw-edit.txn',record)):
                        if content is not None:
                            (data / (name + '.txt' + suffix)).write_bytes(content.encode() if isinstance(content,str) else content)
                pending = data / 'pending'
                pending.mkdir()
                (pending / 'file.lua.claw-edit.bak').write_bytes(old_bytes)
                (pending / 'file.lua.claw-edit.new').write_bytes(new_bytes)
                (pending / 'file.lua.claw-edit.txn').write_text(journal)
                outside = test_root / 'outside.txt'
                outside.write_bytes(old_bytes)
                (data / 'linked.txt.claw-edit.bak').symlink_to(outside)
                (data / 'linked.txt.claw-edit.new').write_bytes(new_bytes)
                (data / 'linked.txt.claw-edit.txn').write_text(journal)
                cases = []
                for i in range(20):
                    old = f'@{i}@'
                    text = ''.join(rng.choice('abc搜索😀\n') for _ in range(80)) + old
                    text += text if i % 2 else ''
                    new = f'replacement{i}搜索'
                    result = text.replace(old, new)
                    cases.append(dict(text=text, version=hashlib.sha256(text.encode()).hexdigest(),
                                      result=result, new_version=hashlib.sha256(result.encode()).hexdigest(),
                                      edits=[dict(old_text=old, new_text=new, expected_matches=2 if i % 2 else 1)]))
                (data / 'oracle.json').write_text(json.dumps(dict(cases=cases,race_version=hashlib.sha256(b'original').hexdigest(),
                    large_version=hashlib.sha256(large).hexdigest(),
                    large_new_version=hashlib.sha256(large.replace(b'needle',b'replacement')).hexdigest())))
                storage_cmd = [f'-DLUA_32BITS={bits}' if part == '-DLUA_32BITS=1' else part for part in cmd]
                binary = test_root / 'storage-tests'
                subprocess.run(storage_cmd + list(map(str, storage_sources)) +
                    ['-Wl,--wrap=rename', '-Wl,--wrap=fsync', '-Wl,--wrap=claw_lua_buffer_resize', '-lcrypto', '-lm', '-ldl', '-pthread', '-o', str(binary)], check=True)
                subprocess.run([str(binary), str(test_root), str(storage / 'test/storage_text.lua'),
                    str(storage / 'test_host/faults.lua'), str(storage / 'test_host/restart.lua')], check=True)
        if suite == 'storage':
            return
        binary = Path(directory) / 'business-tests'
        subprocess.run(cmd + list(map(str, business)) + ['-lcrypto', '-lm', '-ldl', '-pthread', '-o', str(binary)], check=True)
        shutil.copytree(modules / 'lua_module_runtime/lib', Path(directory) / 'business', dirs_exist_ok=True)
        shutil.copy(HERE / 'development.lua', Path(directory) / 'business/development.lua')
        subprocess.run([str(binary), directory, str(REPO / 'components/runtime/claw_lua_runtime/test_host/business.lua'),
            str(modules / 'lua_module_skill/skills/skills_lab_downloader/scripts/download_package.lua')], check=True)


if __name__ == '__main__':
    main()
