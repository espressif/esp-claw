#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Production event/UTF-8 code with ASan/UBSan and deterministic strdup failures."""
import os
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
REPO = Path(__file__).resolve().parents[4]
CJSON = REPO / 'application/edge_agent/managed_components/espressif__cjson/cJSON'
HOST = REPO / 'components/runtime/claw_lua_runtime/test_host/include'
with tempfile.TemporaryDirectory(prefix='claw-event-') as directory:
    binary = Path(directory) / 'event'
    sources = [REPO / 'components/foundation/claw_utils/test_host/test_event.c', REPO / 'components/foundation/claw_utils/src/claw_event.c',
               REPO / 'components/foundation/claw_utils/src/claw_json.c', CJSON / 'cJSON.c']
    command = [os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-g',
               '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
               '-I' + str(REPO / 'components/foundation/claw_utils/include'), '-I' + str(CJSON), '-I' + str(HOST)]
    subprocess.run(command + list(map(str, sources)) + ['-Wl,--wrap=strdup', '-lm', '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=15)
