#!/usr/bin/env python3
"""Exercise production gateway ownership/admission with real concurrent callbacks."""
from pathlib import Path
import os
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
RUNTIME = HERE.parents[1] / "claw_lua_runtime"
with tempfile.TemporaryDirectory(prefix="claw-im-gateway-") as directory:
    binary = Path(directory) / "gateway"
    command = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror",
               "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
               "-I" + str(HERE.parent / "include"), "-I" + str(RUNTIME / "test_host/include"),
               str(HERE / "test_gateway.c"), str(HERE.parent / "src/claw_im_gateway.c"),
               str(RUNTIME / "test_host/host_sync.c"), "-pthread", "-o", str(binary)]
    subprocess.run(command, check=True)
    subprocess.run([str(binary)], check=True, timeout=30)
