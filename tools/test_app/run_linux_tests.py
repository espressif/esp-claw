#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Build every shared component test app that targets linux and run all of its Unity cases."""
import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
MARKER = 'claw_test_app.cmake'
BUILD_DIR = 'build_linux'
RUN_ALL_ENV = 'CLAW_TEST_RUN_ALL'
RUN_TIMEOUT_S = 300
LOG_TAIL_CHARS = 4000
# The pytest target list is the single record of where an app runs.
LINUX_TARGET = re.compile(r"idf_parametrize\(\s*'target',\s*\[[^\]]*'linux'")


def supports_linux(app):
    return any(LINUX_TARGET.search(pytest.read_text()) for pytest in app.glob('pytest_*.py'))


def discover():
    apps = []
    for root_dir in ('components', 'application'):
        apps.extend(cmake.parent for cmake in REPO.glob(f'{root_dir}/**/test_apps/*/CMakeLists.txt')
                    if MARKER in cmake.read_text() and 'managed_components' not in cmake.parts and supports_linux(cmake.parent))
    return sorted(apps)


def project_name(app):
    for line in (app / 'CMakeLists.txt').read_text().splitlines():
        if line.strip().startswith('project('):
            return line.strip()[len('project('):-1]
    raise SystemExit(f'{app}: project() not found')


def run_app(app):
    build = subprocess.run(['idf.py', '-B', BUILD_DIR, '-DIDF_TARGET=linux', 'build'], cwd=app,
                           capture_output=True, text=True, errors='replace')
    if build.returncode:
        sys.stdout.write(build.stdout[-LOG_TAIL_CHARS:] + build.stderr[-LOG_TAIL_CHARS:])
        return False
    elf = app / BUILD_DIR / f'{project_name(app)}.elf'
    env = dict(os.environ, **{RUN_ALL_ENV: '1'})
    try:
        result = subprocess.run([str(elf)], cwd=app, env=env, stdin=subprocess.DEVNULL, capture_output=True,
                                text=True, errors='replace', timeout=RUN_TIMEOUT_S)
    except subprocess.TimeoutExpired:
        print(f'{elf}: timed out after {RUN_TIMEOUT_S}s')
        return False
    if result.returncode:
        sys.stdout.write(result.stdout[-LOG_TAIL_CHARS:] + result.stderr[-LOG_TAIL_CHARS:])
        return False
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('apps', nargs='*', type=Path, help='test app directories; default: every shared test app whose pytest targets linux')
    apps = [app.resolve() for app in parser.parse_args().apps] or discover()
    failed = []
    for app in apps:
        ok = run_app(app)
        print(f'{"PASS" if ok else "FAIL"}  {app.relative_to(REPO)}', flush=True)
        if not ok:
            failed.append(app)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
