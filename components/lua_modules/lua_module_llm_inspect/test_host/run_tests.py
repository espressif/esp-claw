#!/usr/bin/env python3
"""Exercise standalone image adapters with fake HTTP and real wire conversion."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
CJSON = REPO/'application/edge_agent/managed_components/espressif__cjson/cJSON'
STUBS = REPO/'components/claw_modules/claw_endpoint/test_host/include'
with tempfile.TemporaryDirectory(prefix='claw-inspect-') as temporary:
    binary = Path(temporary)/'test_providers'
    includes = [HERE.parent/'src', REPO/'components/claw_modules/claw_lua_runtime/include', CJSON, STUBS, REPO/'application/edge_agent/managed_components/espressif__lua/lua',
                REPO/'components/claw_modules/claw_utils/include', REPO/'components/common/claw_hw_registry/include']
    sources = [HERE/'test_providers.c', HERE.parent/'src/llm_inspect_runtime.c',
               HERE.parent/'src/llm_inspect_providers.c', CJSON/'cJSON.c']
    command = [os.environ.get('CC','cc'), '-std=gnu11', '-g', '-Wall',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I'+str(path) for path in includes]
    command += [str(path) for path in sources]+['-lm','-o',str(binary)]
    subprocess.run(command,check=True)
    subprocess.run([str(binary)],check=True)
    print('PASS: Responses images, native content, incomplete errors and explicit auth')
