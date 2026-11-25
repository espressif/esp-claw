#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Use the shared real-SDK sanitizer harness with server/platform doubles."""
from pathlib import Path
import subprocess
import sys
REPO = Path(__file__).resolve().parents[5]
subprocess.run([sys.executable, str(REPO / 'components/lua_modules/lua_module_mcp/test_host/run_tests.py'), '--server'], check=True)
