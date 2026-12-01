#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
HOST = ROOT / 'components/runtime/claw_lua_runtime/test_host'
with tempfile.TemporaryDirectory(prefix='claw-restart-') as directory:
    binary = Path(directory) / 'restart'
    includes = [HOST / 'include', HERE.parent / 'include']
    sources = [HERE / 'test_restart.c', HERE.parent / 'src/claw_restart.c', HOST / 'host_sync.c']
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    subprocess.run(command + ['-I' + str(x) for x in includes] + list(map(str, sources)) + ['-pthread', '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=15)
