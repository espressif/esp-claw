# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Compile read-only host validators from the checked-out firmware sources."""
import os
from pathlib import Path
import subprocess
from common import MigrationError
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def build(directory):
    lua = ROOT/'application/edge_agent/managed_components/espressif__lua/lua'
    cjson = ROOT/'application/edge_agent/managed_components/espressif__cjson/cJSON'
    if not (lua/'lapi.c').is_file() or not (cjson/'cJSON.c').is_file():
        raise MigrationError('Resolve edge_agent managed dependencies before migration (idf.py reconfigure)')
    runtime = ROOT / 'components/runtime/claw_lua_runtime'
    scheduler = ROOT / 'components/lua_modules/lua_module_scheduler'
    router = ROOT / 'components/lua_modules/lua_module_router'
    utils = ROOT / 'components/foundation/claw_utils'
    includes = [runtime/'test_host/include', runtime/'include', scheduler/'test_host/include',
                scheduler/'include', scheduler/'src', router/'include', router/'src', utils/'include', lua, cjson,
                ROOT/'components/foundation/claw_hw_registry/include']
    sources = sorted(p for p in lua.glob('*.c') if p.name not in {'lua.c','luac.c','onelua.c'})
    sources += [HERE/'validate.c', cjson/'cJSON.c', scheduler/'src/claw_scheduler_parser.c',
                router/'src/router_template.c', utils/'src/claw_json.c', runtime/'test_host/host_platform.c']
    binary = directory/'validator'
    command = [os.environ.get('CC','cc'), '-std=gnu11', '-D_GNU_SOURCE', '-DLUA_32BITS=1', '-O1',
               '-ffunction-sections', '-fdata-sections']
    result = subprocess.run(command + ['-I'+str(p) for p in includes] + list(map(str,sources)) +
                            ['-Wl,--gc-sections','-lm','-ldl','-pthread','-o',str(binary)], capture_output=True, text=True)
    if result.returncode:
        raise MigrationError('validator compilation failed:\n' + result.stderr[:4000])
    return binary


def check(binary, kind, path):
    result = subprocess.run([str(binary), kind, str(path)], capture_output=True, text=True)
    if result.returncode:
        raise MigrationError(kind + ' validation failed: ' + result.stderr[:1000])
