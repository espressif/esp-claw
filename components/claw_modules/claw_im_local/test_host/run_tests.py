#!/usr/bin/env python3
"""Exercise the native Local/Web provider's actual Gateway lifetime and callbacks."""
from pathlib import Path
import os
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
MODULES = HERE.parents[1]
RUNTIME = MODULES / "claw_lua_runtime"
with tempfile.TemporaryDirectory(prefix="claw-im-local-") as directory:
    binary = Path(directory) / "local"
    command = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror",
               "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
               "-I" + str(HERE.parent / "include"), "-I" + str(MODULES / "claw_im_gateway/include"),
               "-I" + str(RUNTIME / "test_host/include"), str(HERE / "test_local.c"),
               str(HERE.parent / "src/claw_im_local.c"), str(MODULES / "claw_im_gateway/src/claw_im_gateway.c"),
               str(RUNTIME / "test_host/host_sync.c"), "-pthread", "-o", str(binary)]
    subprocess.run(command, check=True)
    subprocess.run([str(binary)], check=True, timeout=30)
