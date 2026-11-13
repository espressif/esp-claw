#!/usr/bin/env python3
"""Real Feishu wire codec under ASan/UBSan; no transport or protobuf runtime."""
from pathlib import Path
import os
import subprocess
import tempfile
HERE = Path(__file__).resolve().parent
MODULES = HERE.parents[1]
with tempfile.TemporaryDirectory(prefix="claw-feishu-frame-") as directory:
    binary = Path(directory) / "frame-tests"
    command = [os.environ.get("CC", "cc"), "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror",
               "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
               "-I" + str(HERE.parent / "include"), "-I" + str(HERE.parent / "src"), "-I" + str(MODULES / "claw_lua_runtime/test_host/include"),
               str(HERE / "test_feishu_frame.c"), str(HERE.parent / "src/feishu_frame.c"),
               "-Wl,--wrap=malloc,--wrap=calloc", "-o", str(binary)]
    subprocess.run(command, check=True)
    subprocess.run([str(binary)], check=True, timeout=30)
