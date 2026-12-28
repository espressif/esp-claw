#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Board-local Vibe Mode packaging and Iris tools. Standard builds use idf.py directly."""
from pathlib import Path
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys

BOARD = Path(__file__).resolve().parent
APP_DIR = BOARD.parents[2]
DEFAULT_BUILD_DIR = APP_DIR / 'build_mosaico'
BMGR_DEFAULTS = APP_DIR / 'components/gen_bmgr_codes/board_manager.defaults'
TARGET = 'esp32s31'
BOARD_NAME = 'esp_mosaico'
UTILS = BOARD / '.deps/esp-mosaico-utils'
HOST_PYTHON = BOARD / '.deps/host-env/bin/python'
LOCK = json.loads((BOARD / 'utils.lock.json').read_text())


def check_utils():
    if not (UTILS / '.git').exists():
        raise SystemExit("Run this board's mosaico.py setup first")
    revision = subprocess.check_output(['git', '-C', str(UTILS), 'rev-parse', 'HEAD'], text=True).strip()
    if revision != LOCK['commit']:
        raise SystemExit('Utils revision mismatch; expected ' + LOCK['commit'])


def checkout_utils():
    if not UTILS.exists():
        UTILS.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(['git', 'clone', '--no-checkout', LOCK['url'], str(UTILS)], check=True)
        subprocess.run(['git', '-C', str(UTILS), 'checkout', '--detach', LOCK['commit']], check=True)
    check_utils()


def prepare_recovery(argv):
    parser = argparse.ArgumentParser(prog='mosaico.py prepare-recovery')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--bootloader-offset', required=True)
    parser.add_argument('--table-offset', required=True)
    parser.add_argument('--vibe-offset', required=True)
    parser.add_argument('--vibe-size', required=True)
    args = parser.parse_args(argv)
    checkout_utils()

    # Read the pinned manifest, not a potentially modified working copy.
    manifest = json.loads(subprocess.check_output(
        ['git', '-C', str(UTILS), 'show', f"{LOCK['commit']}:firmware/recovery/manifest.json"]))
    compat = manifest['compatibility']
    if compat['chip_target'] != TARGET or compat['board_id'] != 'esp-mosaico' or compat['recovery_abi'] != 2:
        raise SystemExit('Incompatible Mosaico recovery bundle')

    # Claw supplies its own partition table and blank OTA data for normal boot.
    boot_offset = int(args.bootloader_offset, 0)
    images = (
        ('bootloader', 'bootloader.bin', boot_offset, int(args.table_offset, 0) - boot_offset),
        ('recovery', 'vibe-mode.bin', int(args.vibe_offset, 0), int(args.vibe_size, 0)),
    )
    args.output.mkdir(parents=True, exist_ok=True)
    for key, filename, offset, capacity in images:
        info = manifest['images'][key]
        data = (UTILS / 'firmware/recovery' / filename).read_bytes()
        if info['file'] != filename or int(info['offset'], 0) != offset or not 0 < len(data) <= capacity:
            raise SystemExit(f'Incompatible Mosaico image layout: {filename}')
        if len(data) != info['size'] or hashlib.sha256(data).hexdigest() != info['sha256']:
            raise SystemExit(f'Mosaico image verification failed: {filename}')
        (args.output / filename).write_bytes(data)


def setup():
    checkout_utils()
    if not HOST_PYTHON.exists():
        subprocess.run([sys.executable, '-m', 'venv', str(HOST_PYTHON.parent.parent)], check=True)
    subprocess.run([str(HOST_PYTHON), '-m', 'pip', 'install', '-r',
                    str(UTILS / 'ESP-Iris/components/esp_iris/tools/requirements.txt')], check=True)
    print('Mosaico dependencies ready; no device was accessed')


def ensure_setup():
    if (UTILS / '.git').exists() and HOST_PYTHON.exists():
        check_utils()
        return
    setup()


def board_selected():
    if not BMGR_DEFAULTS.exists():
        return False
    return f'CONFIG_ESP_BOARD_NAME="{BOARD_NAME}"' in BMGR_DEFAULTS.read_text()


def build(argv):
    parser = argparse.ArgumentParser(prog='mosaico.py build')
    parser.add_argument('--build-dir', default=str(DEFAULT_BUILD_DIR),
                        help='Isolated CMake build directory (default: application/edge_agent/build_mosaico)')
    parser.add_argument('--bundle', choices=('update', 'install', 'all'), default=None,
                        help='Also build Iris update/install .irisfw bundles')
    parser.add_argument('--bmgr', action='store_true',
                        help='Regenerate Board Manager files even if esp_mosaico is already selected')
    parser.add_argument('--reconfigure', action='store_true',
                        help='Force idf.py reconfigure before building')
    args = parser.parse_args(argv)

    if not shutil.which('idf.py') or not os.environ.get('IDF_PATH'):
        raise SystemExit('Source ESP-IDF export.sh before running mosaico.py build')

    ensure_setup()

    env = os.environ.copy()
    # Allow managed component extensions (esp_board_manager / esp_iris) during Iris builds.
    env['IDF_EXTENSION_ALLOW_UNTRUSTED'] = '1'

    ran_bmgr = False
    if args.bmgr or not board_selected():
        subprocess.run(['idf.py', 'bmgr', '-c', './boards', '-b', BOARD_NAME],
                       cwd=APP_DIR, env=env, check=True)
        ran_bmgr = True

    build_dir = Path(args.build_dir).resolve()
    sdkconfig = build_dir / 'sdkconfig'
    idf_base = [
        'idf.py',
        '-B', str(build_dir),
        '-DMOSAICO_IRIS=1',
        f'-DIDF_TARGET={TARGET}',
        f'-DSDKCONFIG={sdkconfig}',
    ]

    # Force reconfigure when switching boards over an existing build_dir so managed dependencies refresh.
    if args.reconfigure or (ran_bmgr and sdkconfig.exists()):
        subprocess.run([*idf_base, 'reconfigure'], cwd=APP_DIR, env=env, check=True)

    targets = ['build']
    if args.bundle in ('update', 'all'):
        targets.append('system-update-bundle')
    if args.bundle in ('install', 'all'):
        targets.append('mosaico-install-bundle')

    subprocess.run([*idf_base, *targets], cwd=APP_DIR, env=env, check=True)


def main():
    args = sys.argv[1:]
    if args and args[0] == 'prepare-recovery':
        prepare_recovery(args[1:])
        return 0
    if args == ['setup']:
        setup()
        return 0
    if args and args[0] == 'build':
        build(args[1:])
        return 0
    check_utils()
    if not HOST_PYTHON.exists():
        raise SystemExit("Run this board's mosaico.py setup to prepare host dependencies")
    # Workspace is selected explicitly, so calling from another cwd cannot
    # accidentally select a different product or download a second Iris copy.
    command = [str(HOST_PYTHON), str(UTILS / 'mosaico-tools/mosaico.py'),
               '--workspace', str(BOARD), *args]
    return subprocess.call(command)


if __name__ == '__main__':
    raise SystemExit(main())
