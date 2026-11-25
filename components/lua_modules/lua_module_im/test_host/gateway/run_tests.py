#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Exercise production gateway ownership/admission with real concurrent callbacks."""
from pathlib import Path
import os
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
RUNTIME = Path(__file__).resolve().parents[5] / 'components/runtime/claw_lua_runtime'
with tempfile.TemporaryDirectory(prefix='claw-im-gateway-') as directory:
    binary = Path(directory) / 'gateway'
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
               '-I' + str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/src'), '-I' + str(Path(__file__).resolve().parents[5] / 'components/runtime/claw_lua_runtime/test_host/include'),
               str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/test_host/gateway/test_gateway.c'), str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/src/claw_im_gateway.c'),
               str(Path(__file__).resolve().parents[5] / 'components/runtime/claw_lua_runtime/test_host/host_sync.c'), '-pthread', '-o', str(binary)]
    command += [str(Path(__file__).resolve().parents[5] / 'components/lua_modules/lua_module_im/test_host/host_tasks.c')]
    subprocess.run(command, check=True)
    subprocess.run([str(binary)], check=True, timeout=30)
