#!/usr/bin/env python3
"""Real attachment files/cJSON/Gateway controls under ASan, with SDK transport doubles."""
from pathlib import Path
import os
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
MODULES = REPO / "components/claw_modules"
RUNTIME = MODULES / "claw_lua_runtime"
CJSON = REPO / "application/edge_agent/managed_components/espressif__cjson/cJSON"
with tempfile.TemporaryDirectory(prefix="claw-im-attachments-") as directory:
    binary = Path(directory) / "attachments"
    sources = [HERE / "test_attachments.c", HERE.parent / "src/claw_im_attachment.c", CJSON / "cJSON.c",
               MODULES / "claw_im_gateway/src/claw_im_gateway.c", MODULES / "claw_utils/src/claw_http_policy.c",
               RUNTIME / "test_host/host_sync.c"]
    includes = [RUNTIME / "test_host/include", HERE.parent / "include", MODULES / "claw_im_gateway/include",
                MODULES / "claw_utils/include", CJSON]
    command = [os.environ.get("CC", "cc"), "-std=gnu11", "-D_GNU_SOURCE", "-g", "-Wall", "-Wextra", "-Werror",
               "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    command += ["-I" + str(p) for p in includes] + list(map(str, sources))
    subprocess.run(command + ["-pthread", "-o", str(binary)], check=True)
    subprocess.run([str(binary), directory], check=True, timeout=30)
