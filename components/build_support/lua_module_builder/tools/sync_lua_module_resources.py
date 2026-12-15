#
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
#
# SPDX-License-Identifier: Apache-2.0

from __future__ import annotations

import argparse
import sys
from pathlib import Path

from lua_compact import compact_lua
from lua_sync_common import ComponentSource, FileSyncPlan, LuaSyncConsole, LuaSyncError
from lua_sync_common import collect_lua_module_sources, load_synced_files_manifest


console = LuaSyncConsole()

# Libraries stay on the shared lua scripts path so require() can find them at
# runtime; examples and library docs are bundled into the generated builtin_lua_modules
# skill so they can be reached via {CUR_SKILL_DIR}/scripts/builtin/{examples,lib}/<name>.
GENERATED_SKILL_DIR = Path(__file__).resolve().parents[1] / 'skills' / 'builtin_lua_modules'
# The examples plan owns this whole directory, so pruning also drops outputs of retired categories.
EXAMPLES_ROOT_DIR = GENERATED_SKILL_DIR / 'scripts' / 'builtin'
EXAMPLES_DIR_NAME = 'examples'
LIB_DIR_NAME = 'lib'
# Per-module directory overlaid onto the SYSTEM image staging root.
SYSTEM_IMAGE_DIR_NAME = 'fs_image'


def add_lib_script(plan: FileSyncPlan, category_dir: Path, script_path: Path, owner: str) -> None:
    relative_path = script_path.relative_to(category_dir)
    # Libraries are read through require() and documented by their .md files, so only line numbers must survive.
    plan.add(str(Path(LIB_DIR_NAME) / relative_path), script_path, owner, compact_lua)


def add_skill_file(plan: FileSyncPlan, category_dir: Path, path: Path, owner: str) -> None:
    plan.add(str(Path(category_dir.name) / path.relative_to(category_dir)), path, owner)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description='Sync builtin Lua module libraries and examples.')
    parser.add_argument('--build-dir', required=True)
    parser.add_argument('--builtin-output-dir', required=True,
                        help='Output dir for libs (require() search path); examples and library docs are placed inside the builtin_lua_modules skill.')
    parser.add_argument('--libs-manifest-path', required=True)
    parser.add_argument('--examples-manifest-path', required=True)
    parser.add_argument('--system-output-dir',
                        help=f'SYSTEM image staging root; each module {SYSTEM_IMAGE_DIR_NAME}/ tree is overlaid onto it.')
    parser.add_argument('--system-manifest-path')
    return parser.parse_args()


def collect_builtin_lua_module_libs(sources: list[ComponentSource], output_dir: Path, manifest_path: Path) -> FileSyncPlan:
    plan = FileSyncPlan(output_dir, manifest_path)

    for source in sources:
        category_dir = source.root / 'lib'
        if not category_dir.is_dir():
            continue
        for script_path in sorted(category_dir.rglob('*.lua')):
            if not script_path.is_file():
                continue
            add_lib_script(plan, category_dir, script_path, source.name)

    return plan


def collect_builtin_lua_module_skill_files(sources: list[ComponentSource], output_dir: Path, manifest_path: Path) -> FileSyncPlan:
    plan = FileSyncPlan(output_dir, manifest_path)

    for source in sources:
        examples_dir = source.root / EXAMPLES_DIR_NAME
        for script_path in sorted(examples_dir.rglob('*.lua')) if examples_dir.is_dir() else []:
            if script_path.is_file():
                add_skill_file(plan, examples_dir, script_path, source.name)
        lib_dir = source.root / LIB_DIR_NAME
        for script_path in sorted(lib_dir.rglob('*.lua')) if lib_dir.is_dir() else []:
            doc_path = script_path.with_suffix('.md')
            if not doc_path.is_file():
                raise LuaSyncError(f"Lua library '{script_path}' must have same-name markdown doc '{doc_path.name}'")
            add_skill_file(plan, lib_dir, doc_path, source.name)

    return plan


def collect_system_image_files(sources: list[ComponentSource], output_dir: Path, manifest_path: Path) -> FileSyncPlan:
    plan = FileSyncPlan(output_dir, manifest_path)

    for source in sources:
        image_dir = source.root / SYSTEM_IMAGE_DIR_NAME
        if not image_dir.is_dir():
            continue
        for path in sorted(image_dir.rglob('*')):
            relative_path = path.relative_to(image_dir)
            # Hidden entries are skipped, matching board fatfs_image overlays.
            if path.is_file() and not any(part.startswith('.') for part in relative_path.parts):
                plan.add(str(relative_path), path, source.name)

    # Application and board SYSTEM files are staged first; a module must not silently replace them.
    owned = load_synced_files_manifest(manifest_path)
    for name in plan.output_names:
        if name not in owned and (output_dir / name).exists():
            raise LuaSyncError(f"Module {SYSTEM_IMAGE_DIR_NAME} file '{name}' conflicts with an existing SYSTEM image file")
    return plan


def main() -> int:
    args = parse_args()
    build_dir = Path(args.build_dir).resolve()
    libs_output_dir = Path(args.builtin_output_dir).resolve()
    examples_output_dir = EXAMPLES_ROOT_DIR.resolve()
    libs_manifest = Path(args.libs_manifest_path).resolve()
    examples_manifest = Path(args.examples_manifest_path).resolve()
    if bool(args.system_output_dir) != bool(args.system_manifest_path):
        raise LuaSyncError('--system-output-dir and --system-manifest-path must be given together')

    sources = collect_lua_module_sources(build_dir)
    libs_plan = collect_builtin_lua_module_libs(sources, libs_output_dir, libs_manifest)
    examples_plan = collect_builtin_lua_module_skill_files(sources, examples_output_dir, examples_manifest)
    system_plan = None
    if args.system_output_dir:
        system_plan = collect_system_image_files(sources, Path(args.system_output_dir).resolve(), Path(args.system_manifest_path).resolve())
    libs_plan.apply()
    examples_plan.apply(prune_output=True)
    if system_plan:
        system_plan.apply()
    console.success(
        f'CLAW lua module resource sync updated {libs_plan.count} libs into {libs_output_dir}, '
        f'{examples_plan.count} examples and library docs into {examples_output_dir}'
        + (f' and {system_plan.count} SYSTEM image files' if system_plan else '')
    )
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except LuaSyncError as exc:
        console.error(f'sync_lua_module_resources.py: error: {exc}')
        sys.exit(1)
