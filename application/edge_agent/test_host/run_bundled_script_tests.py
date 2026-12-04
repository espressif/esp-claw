#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
from pathlib import Path
import os
import subprocess
import tempfile
HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[2]
LUA=ROOT/'application/edge_agent/managed_components/espressif__lua/lua'
RUNTIME=ROOT / 'components/runtime/claw_lua_runtime'
with tempfile.TemporaryDirectory(prefix='claw-bundled-') as temporary:
    binary=Path(temporary)/'test'
    sources=sorted(p for p in LUA.glob('*.c') if p.name not in ('lua.c','luac.c','onelua.c'))
    sources += [ROOT / 'components/runtime/claw_lua_runtime/src/claw_lua_value.c', HERE/'test_bundled_scripts.c']
    command=[os.environ.get('CC','cc'),'-std=gnu11','-DLUA_32BITS=1','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer']
    subprocess.run(command+['-I'+str(LUA),'-I'+str(ROOT / 'components/runtime/claw_lua_runtime/include')]+list(map(str,sources))+['-lm','-ldl','-o',str(binary)],check=True)
    subprocess.run([str(binary),str(HERE/'lua/bundled_scripts.lua'),str(ROOT)],check=True)
    # Contract scripts resolve the shipped sources relative to the repository root.
    for contract in (HERE/'lua/app_store_worker.lua', ROOT/'tools/lua_lvgl_web_sim/tests/ipc_contract.lua'):
        subprocess.run([str(binary),str(contract),str(ROOT)],cwd=ROOT,check=True)
