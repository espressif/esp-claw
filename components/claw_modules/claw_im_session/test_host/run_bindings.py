#!/usr/bin/env python3
"""Exercise real IM cursor ownership, NVS format and user commands under ASan/UBSan."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
MODULES = REPO / "components/claw_modules"
RUNTIME = MODULES / "claw_lua_runtime"
CJSON = REPO / "application/edge_agent/managed_components/espressif__cjson/cJSON"
with tempfile.TemporaryDirectory(prefix="claw-im-bindings-") as directory:
    binary = Path(directory) / "bindings"
    sources = [HERE / "test_bindings.c", HERE.parent / "src/claw_im_session.c",
               HERE.parent / "src/claw_im_session_command.c", RUNTIME / "test_host/host_sync.c"]
    includes = [HERE / "include", RUNTIME / "test_host/include", HERE.parent / "include", CJSON,
                MODULES / "claw_agent_service/include", MODULES / "claw_utils/include",
                MODULES / "claw_event_router/include", REPO / "agent-framework/crates/claw-cabi/include"]
    command = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror",
               "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-include",
               str(MODULES / "claw_endpoint/test_host/include/host_compat.h")]
    command += ["-I" + str(p) for p in includes] + list(map(str, sources))
    subprocess.run(command + ["-pthread", "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=30)
