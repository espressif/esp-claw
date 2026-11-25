#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Render the production home tile with real LVGL and a deterministic clock."""
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
UI = HERE.parent
LVGL = REPO / 'application/edge_agent/managed_components/lvgl__lvgl'
BUILD = REPO / 'build/system-ui-tests'
SANITIZERS = ['-fsanitize=address,undefined', '-fno-omit-frame-pointer']


def main():
    BUILD.mkdir(parents=True, exist_ok=True)
    config = BUILD / 'lv_conf.h'
    config.write_text(
        '#pragma once\n#define LV_CONF_H\n#define LV_COLOR_DEPTH 16\n'
        '#define LV_USE_OS LV_OS_NONE\n#define LV_USE_SNAPSHOT 1\n#define LV_USE_QRCODE 1\n'
        '#define LV_USE_LOG 0\n#define LV_MEM_SIZE (4 * 1024 * 1024)\n'
        '#define LV_FONT_MONTSERRAT_24 1\n#define LV_FONT_DEFAULT &lv_font_montserrat_24\n'
    )
    (BUILD / 'sdkconfig.h').write_text(
        '#pragma once\n#define CONFIG_SYSTEM_UI_HOME_LOBSTER 1\n#define CONFIG_ESP_LCD_TOUCH_MAX_POINTS 1\n'
    )
    (BUILD / 'esp_random.h').write_text('#pragma once\n#include <stdint.h>\nuint32_t esp_random(void);\n')
    (BUILD / 'esp_heap_caps.h').write_text(
        '#pragma once\n#include <stddef.h>\n#define MALLOC_CAP_SPIRAM 1\n#define MALLOC_CAP_8BIT 2\n'
        'void *heap_caps_malloc(size_t bytes, unsigned caps);\n'
    )
    (BUILD / 'host_compat.h').write_text(
        '#pragma once\n#include <stddef.h>\nsize_t strlcpy(char *dst, const char *src, size_t size);\n'
    )
    subprocess.run([
        'cmake', '-S', LVGL, '-B', BUILD / 'lvgl', '-G', 'Ninja',
        f'-DLV_BUILD_CONF_PATH={config}', '-DCONFIG_LV_BUILD_DEMOS=OFF',
        '-DCONFIG_LV_BUILD_EXAMPLES=OFF', '-DCONFIG_LV_USE_THORVG_INTERNAL=OFF',
        '-DCMAKE_C_FLAGS=' + ' '.join(SANITIZERS),
    ], check=True)
    subprocess.run(['cmake', '--build', BUILD / 'lvgl', '--target', 'lvgl', '-j', '8'], check=True)

    includes = [
        BUILD, LVGL, UI / 'include', UI / 'src', UI / 'src/lobster',
        REPO / 'components/runtime/app_registry/include',
        REPO / 'components/media/display_service/include',
        REPO / 'tools/lua_lvgl_web_sim/sim/compat',
        REPO / 'components/runtime/claw_lua_runtime/test_host/include',
    ]
    sources = [UI / 'src/home_screen.c', *sorted((UI / 'src/lobster').glob('*.c')), HERE / 'test_home.c']
    binary = BUILD / 'test_home'
    subprocess.run([
        os.environ.get('CC', 'cc'), '-std=c11', '-D_GNU_SOURCE', '-Wall', '-Wextra', '-Werror', '-g',
        '-no-pie', *SANITIZERS, f'-DLV_CONF_PATH="{config}"', '-include', BUILD / 'host_compat.h',
        *['-I' + str(path) for path in includes], *sources, BUILD / 'lvgl/lib/liblvgl.a',
        '-lm', '-o', binary,
    ], check=True)
    subprocess.run([binary, *sys.argv[1:]], check=True)


if __name__ == '__main__':
    main()
