#!/usr/bin/env python3
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[4]
RUNTIME = ROOT / 'components/runtime/claw_lua_runtime'
with tempfile.TemporaryDirectory(prefix='claw-settings-') as directory:
    includes = [HERE.parent/'include', ROOT/'components/app_shell/app_claw/include', ROOT/'components/foundation/settings/include',
                ROOT/'components/foundation/claw_hw_registry/include', ROOT / 'components/runtime/claw_lua_runtime/test_host/include']
    sources = [HERE/'test_settings.c', HERE.parent/'app_config.c', ROOT/'components/app_shell/app_claw/app_service_config.c']
    binary = Path(directory)/'test_settings'
    cmd = [os.environ.get('CC','cc'), '-std=gnu11', '-D_GNU_SOURCE', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-include', str(HERE/'compat.h')]
    subprocess.run(cmd + ['-I'+str(x) for x in includes] + list(map(str,sources)) + ['-o',str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
