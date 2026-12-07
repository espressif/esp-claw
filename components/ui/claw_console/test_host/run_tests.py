#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
from pathlib import Path
import os
import subprocess
import tempfile
HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[3]
RUNTIME=ROOT / 'components/runtime/claw_lua_runtime'
UTILS=ROOT / 'components/foundation/claw_utils'
with tempfile.TemporaryDirectory(prefix='console-owner-') as directory:
    binary=Path(directory)/'console_owner'
    includes=[HERE.parent/'src',HERE/'include',HERE.parent/'include',ROOT / 'components/runtime/claw_lua_runtime/test_host/include',UTILS/'include']
    sources=[UTILS/'src/claw_utils_file.c',HERE.parent/'src/claw_console_file.c',HERE/'test_console_owner.c',HERE.parent/'src/claw_console.c',ROOT / 'components/runtime/claw_lua_runtime/test_host/host_sync.c']
    command=[os.environ.get('CC','cc'),'-std=gnu11','-D_GNU_SOURCE','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-fno-omit-frame-pointer']
    subprocess.run(command+['-I'+str(x) for x in includes]+list(map(str,sources))+['-pthread','-Wl,--wrap=write','-Wl,--wrap=rename','-o',str(binary)],check=True)
    subprocess.run([str(binary)],check=True,timeout=15)
