#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Real Feishu wire codec under ASan/UBSan; no transport or protobuf runtime."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
with tempfile.TemporaryDirectory(prefix='claw-feishu-frame-') as directory:
    binary = Path(directory) / 'frame-tests'
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
               '-I' + str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/src'), '-I' + str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/src'), '-I' + str(Path(__file__).resolve().parents[5] / 'components/runtime/claw_lua_runtime/test_host/include'),
               str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/test_host/platform/test_feishu_frame.c'), str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/src/feishu_frame.c'),
               '-Wl,--wrap=malloc,--wrap=calloc', '-o', str(binary)]
    subprocess.run(command, check=True)
    subprocess.run([str(binary)], check=True, timeout=30)
