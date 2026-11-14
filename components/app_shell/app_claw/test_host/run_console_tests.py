#!/usr/bin/env python3
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
with tempfile.TemporaryDirectory(prefix='claw-console-') as directory:
    runtime = ROOT / 'components/runtime/claw_lua_runtime'
    includes = [HERE/'include', HERE.parent/'include', runtime/'include', runtime/'test_host/include', ROOT/'components/foundation/claw_hw_registry/include', ROOT / 'components/foundation/claw_utils/include']
    binary = Path(directory)/'console'
    command = [os.environ.get('CC','cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    subprocess.run(command + ['-I'+str(p) for p in includes] + [str(HERE/'test_lua_console.c'), str(HERE.parent/'cmd_lua.c'), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
