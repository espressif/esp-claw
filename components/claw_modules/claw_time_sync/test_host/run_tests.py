#!/usr/bin/env python3
"""Production time worker with host threads and a controllable SDK/clock."""
import os
from pathlib import Path
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
RUNTIME = REPO / 'components/claw_modules/claw_lua_runtime'
HOST = RUNTIME / 'test_host'
with tempfile.TemporaryDirectory(prefix='claw-time-') as temporary:
    binary = Path(temporary) / 'time-tests'
    includes = [HERE/'include', HOST/'include', HERE.parent/'include', RUNTIME/'include',
                REPO/'application/edge_agent/managed_components/espressif__lua/lua',
                REPO/'components/claw_modules/claw_utils/include', REPO/'components/common/claw_hw_registry/include']
    sources = [HERE/'test_time_sync.c', HERE.parent/'src/claw_time_sync.c', HOST/'host_platform.c', HOST/'host_sync.c']
    command = [os.environ.get('CC','cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I'+str(p) for p in includes]
    subprocess.run(command + list(map(str,sources)) + ['-pthread','-o',str(binary)],check=True)
    subprocess.run([str(binary)],check=True)
