#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Run production diagnostics/events with real Lua jobs and a headless LVGL renderer."""
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import zlib

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
MANAGED = REPO / 'application/edge_agent/managed_components'
RUNTIME = REPO / 'components/runtime/claw_lua_runtime'
BUILD = REPO / 'build/agent-ui-tests'


def run(command):
    result = subprocess.run(list(map(str, command)), text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if result.returncode:
        print(result.stdout[-16000:])
        raise SystemExit(result.returncode)


def verify_png(path):
    data = path.read_bytes()
    assert data[:8] == b'\x89PNG\r\n\x1a\n'
    offset, compressed, size = 8, bytearray(), None
    while offset < len(data):
        count = struct.unpack_from('>I', data, offset)[0]
        kind = data[offset + 4:offset + 8]
        payload = data[offset + 8:offset + 8 + count]
        checksum = struct.unpack_from('>I', data, offset + 8 + count)[0]
        assert checksum == zlib.crc32(kind + payload)
        if kind == b'IHDR':
            size = struct.unpack_from('>II', payload)
        if kind == b'IDAT':
            compressed.extend(payload)
        offset += count + 12
    assert size == (96, 64)
    raw = zlib.decompress(compressed)
    assert len(raw) == (96 * 3 + 1) * 64
    assert all(raw[y * (96 * 3 + 1)] == 0 for y in range(64))
    return len(data)


def main():
    BUILD.mkdir(parents=True, exist_ok=True)
    config = BUILD / 'lv_conf.h'
    config.write_text('#pragma once\n#define LV_CONF_H\n#define LV_COLOR_DEPTH 16\n#define LV_USE_OS LV_OS_NONE\n'
                      '#define LV_USE_SNAPSHOT 1\n#define LV_USE_LOG 0\n#define LV_USE_SYSMON 0\n'
                      '#define LV_MEM_SIZE (2 * 1024 * 1024)\n')
    run(['cmake', '-S', MANAGED / 'lvgl__lvgl', '-B', BUILD / 'lvgl', '-G', 'Ninja',
         f'-DLV_BUILD_CONF_PATH={config}', '-DCONFIG_LV_BUILD_DEMOS=OFF', '-DCONFIG_LV_BUILD_EXAMPLES=OFF',
         '-DCONFIG_LV_USE_THORVG_INTERNAL=OFF', '-DCMAKE_C_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer -g'])
    run(['cmake', '--build', BUILD / 'lvgl', '--target', 'lvgl', '-j', '8'])
    lua = MANAGED / 'espressif__lua/lua'
    cjson = MANAGED / 'espressif__cjson/cJSON'
    sources = [p for p in lua.glob('*.c') if p.name not in {'lua.c', 'luac.c', 'onelua.c'}]
    sources += [RUNTIME / 'src' / name for name in (
        'claw_lua_value.c', 'claw_lua_buffer.c', 'claw_lua_vm.c', 'claw_lua_stdlib.c', 'claw_lua_runtime.c', 'claw_lua_ipc.c', 'claw_lua_result.c', 'claw_lua_development.c')]
    sources += [RUNTIME / 'test_host/host_platform.c', RUNTIME / 'test_host/host_sync.c', cjson / 'cJSON.c',
                REPO / 'components/foundation/claw_hw_registry/src/claw_hw_registry.c',
                REPO / 'components/foundation/claw_utils/src/claw_png.c', REPO / 'components/foundation/claw_utils/src/claw_utils_file.c',
                REPO / 'components/lua_modules/lua_module_image/src/lua_image_snapshot.c',
                HERE.parent / 'src/lua_lvgl_diagnostics.c', HERE.parent / 'src/lua_lvgl_events.c', HERE / 'test_ui.c']
    sources += [REPO / 'components/lua_modules/lua_module_display/src' / name for name in
                ('display_core.c', 'display_color.c', 'display_raster.c', 'display_dirty.c')]
    includes = [RUNTIME / 'test_host/include', REPO / 'tools/lua_lvgl_web_sim/sim/compat', lua, cjson,
                RUNTIME / 'include', HERE.parent / 'src', MANAGED / 'lvgl__lvgl',
                REPO / 'components/foundation/claw_hw_registry/include', REPO / 'components/foundation/claw_utils/include',
                REPO / 'components/lua_modules/lua_module_image/src']
    includes += [REPO / 'components/lua_modules/lua_module_display/src']
    binary = BUILD / 'ui-tests'
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-DLUA_32BITS=1', f'-DLV_CONF_PATH="{config}"',
               '-include', RUNTIME / 'test_host/host_compat.h',
               '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I' + str(path) for path in includes]
    run(command + sources + [BUILD / 'lvgl/lib/liblvgl.a', '-pthread', '-lm', '-ldl', '-o', binary])
    with tempfile.TemporaryDirectory(prefix='ui-data-', dir=BUILD) as directory:
        run([binary, directory, HERE / 'ui_feedback.lua'])
        image = Path(directory) / 'screen.png'
        count = verify_png(image)
        shutil.copy(image, BUILD / 'screen.png')
        print(f'UI feedback: scoped inspection, synthetic owner callbacks, PNG ({count} bytes), bounds and stale targets passed')


if __name__ == '__main__':
    main()
