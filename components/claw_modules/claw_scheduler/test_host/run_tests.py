#!/usr/bin/env python3
"""Production scheduler, persistence and Lua API with ASan/UBSan and controllable publication/NVS."""
import os
from pathlib import Path
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
RUNTIME = REPO / 'components/claw_modules/claw_lua_runtime'
HOST = RUNTIME / 'test_host'
LUA = REPO / 'application/edge_agent/managed_components/espressif__lua/lua'
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
MODULE = REPO / 'components/lua_modules/lua_module_scheduler'
with tempfile.TemporaryDirectory(prefix='claw-scheduler-') as temporary:
    binary = Path(temporary) / 'scheduler-tests'
    includes = [HERE/'include', HOST/'include', HERE.parent/'include', HERE.parent/'src', RUNTIME/'include', LUA, CJSON,
                REPO/'components/claw_modules/claw_event_router/include', MODULE/'src',
                REPO/'components/claw_modules/claw_utils/include', REPO/'components/common/claw_hw_registry/include']
    sources = sorted(p for p in LUA.glob('*.c') if p.name not in {'lua.c','luac.c','onelua.c'})
    sources += [CJSON/'cJSON.c'] + sorted((HERE.parent/'src').glob('*.c'))
    sources += [RUNTIME/'src'/name for name in ['claw_lua_value.c','claw_lua_vm.c','claw_lua_runtime.c','claw_lua_result.c','claw_lua_buffer.c']]
    sources += [HERE/'test_scheduler.c', HERE/'host_nvs.c', HOST/'host_platform.c', HOST/'host_sync.c', MODULE/'src/lua_module_scheduler.c']
    command = [os.environ.get('CC','cc'), '-std=gnu11', '-D_GNU_SOURCE', '-DLUA_32BITS=1', '-g', '-Wall', '-Wextra', '-Werror',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
    command += ['-I'+str(p) for p in includes]
    subprocess.run(command + list(map(str,sources)) + ['-pthread','-lm','-ldl','-o',str(binary)],check=True)
    subprocess.run([str(binary), temporary],check=True)
