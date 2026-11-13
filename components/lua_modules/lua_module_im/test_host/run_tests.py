#!/usr/bin/env python3
"""Real Lua, gateway and IM bindings; NVS/Agent/network are explicit host doubles."""
from pathlib import Path
import os
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
MODULES = REPO / "components/claw_modules"
RUNTIME = MODULES / "claw_lua_runtime"
MANAGED = REPO / "application/edge_agent/managed_components"
LUA = MANAGED / "espressif__lua/lua"
CJSON = MANAGED / "espressif__cjson/cJSON"
with tempfile.TemporaryDirectory(prefix="claw-lua-im-") as directory:
    sources = sorted(p for p in LUA.glob("*.c") if p.name not in {"lua.c", "luac.c", "onelua.c"})
    sources += [RUNTIME / ("src/" + name + ".c") for name in
                ("claw_lua_value", "claw_lua_vm", "claw_lua_runtime", "claw_lua_result", "claw_lua_buffer")]
    sources += [RUNTIME / "test_host/host_platform.c", RUNTIME / "test_host/host_sync.c", CJSON / "cJSON.c",
                MODULES / "claw_im_gateway/src/claw_im_gateway.c",
                MODULES / "claw_im_session/src/claw_im_session.c",
                MODULES / "claw_im_session/src/claw_im_session_command.c",
                HERE.parent / "src/lua_module_im.c", HERE / "test_im.c"]
    includes = [MODULES / "claw_im_session/test_host/include", RUNTIME / "test_host/include", RUNTIME / "include", LUA, CJSON, HERE.parent / "src",
                MODULES / "claw_im_gateway/include", MODULES / "claw_im_session/include",
                MODULES / "claw_agent_service/include",
                MODULES / "claw_event_router/include", MODULES / "claw_utils/include",
                REPO / "agent-framework/crates/claw-cabi/include", REPO / "components/common/claw_hw_registry/include"]
    binary = Path(directory) / "test_im"
    command = [os.environ.get("CC", "cc"), "-std=gnu11", "-D_GNU_SOURCE", "-DLUA_32BITS=1",
               "-include", str(MODULES / "claw_agent_service/test_host/host_compat.h"), "-g", "-Wall", "-Wextra",
               "-Werror", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    command += ["-I" + str(p) for p in includes] + list(map(str, sources))
    subprocess.run(command + ["-lm", "-ldl", "-pthread", "-o", str(binary)], check=True)
    subprocess.run([str(binary), directory], check=True, timeout=45)
