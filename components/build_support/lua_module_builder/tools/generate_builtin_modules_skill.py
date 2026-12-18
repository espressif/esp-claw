#
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
#
# SPDX-License-Identifier: Apache-2.0

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

from lua_sync_common import ComponentSource, LuaSyncConsole, LuaSyncError, collect_lua_module_sources


console = LuaSyncConsole()
from sync_lua_module_docs import collect_lua_module_doc_entries


GENERATED_SKILL_ID = 'builtin_lua_modules'
GENERATED_SKILL_FILE = 'SKILL.md'
GENERATED_SKILL_DESCRIPTION = 'Activate before writing Lua that requires a module: lists each module doc and example and how to read them.'
# Lines that hold a README's purpose and API summary, per the module README layout rule.
DOC_SUMMARY_LINES = 60
# Module used in the generated read examples when the firmware has it.
EXAMPLE_MODULE = 'storage'
DOCS_SKILL_PATH = 'scripts/docs'
LIB_DOCS_SKILL_PATH = 'scripts/builtin/lib'


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description='Generate the builtin Lua modules skill from lua_module docs.')
    parser.add_argument('--build-dir', required=True)
    return parser.parse_args()


EXAMPLES_DIR_NAME = 'examples'
EXAMPLES_SKILL_PATH = f'scripts/builtin/{EXAMPLES_DIR_NAME}'


def collect_lua_module_example_entries(sources: list[ComponentSource]) -> list[dict]:
    entries: list[dict] = []

    for source in sources:
        examples_dir = source.root / EXAMPLES_DIR_NAME
        if not examples_dir.is_dir():
            continue

        for script_path in sorted(examples_dir.rglob('*.lua')):
            if not script_path.is_file():
                continue
            relative_path = script_path.relative_to(examples_dir)
            entries.append({'source_name': source.name, 'script_path': script_path.resolve(), 'file': str(relative_path)})

    entries.sort(key=lambda entry: (str(entry['source_name']), str(entry['file'])))
    return entries


def collect_lua_module_skill_entries(sources: list[ComponentSource]) -> list[dict]:
    entries_by_source: dict[str, dict] = {}

    for doc_entry in collect_lua_module_doc_entries(sources):
        source_name = str(doc_entry['source_name'])
        entry = entries_by_source.setdefault(source_name, {'source_name': source_name, 'docs': [], 'doc_paths': [], 'examples': [], 'example_paths': []})
        entry['docs'].append(str(doc_entry['file']))
        entry['doc_paths'].append(Path(doc_entry['doc_path']))

    for example_entry in collect_lua_module_example_entries(sources):
        source_name = str(example_entry['source_name'])
        entry = entries_by_source.setdefault(source_name, {'source_name': source_name, 'docs': [], 'doc_paths': [], 'examples': [], 'example_paths': []})
        entry['examples'].append(str(example_entry['file']))
        entry['example_paths'].append(Path(example_entry['script_path']))

    return sorted(entries_by_source.values(), key=lambda entry: str(entry['source_name']))


def render_table_cell(values: list[str]) -> str:
    if not values:
        return '-'
    return ', '.join(f'`{value}`' for value in values)


def module_name(source_name: str) -> str:
    return source_name.removeprefix('lua_module_').removeprefix('lua_driver_')


def collect_lua_library_docs(sources: list[ComponentSource]) -> list[dict]:
    """Docs of reusable Lua libraries such as `sh`, bundled into this skill."""
    docs = []
    for source in sources:
        for path in sorted((source.root / 'lib').glob('*.md')):
            docs.append({'name': path.stem, 'file': path.name})
    return sorted(docs, key=lambda doc: doc['name'])


def render_read_examples(entries: list[dict]) -> list[str]:
    entry = next((item for item in entries if module_name(str(item['source_name'])) == EXAMPLE_MODULE and item['docs']),
                 next((item for item in entries if item['docs']), None))
    if entry is None:
        return []
    doc = f'{{CUR_SKILL_DIR}}/{DOCS_SKILL_PATH}/{entry["docs"][0]}'
    return ['```lua',
            'local sh = require("sh")',
            'return {',
            '    -- what the module does and its API summary',
            f'    summary = sh.run("head -n {DOC_SUMMARY_LINES} {doc}"),',
            '    -- line numbers of a function or topic; read that range next with sed -n \'120,170p\'',
            f'    lines = sh.run("grep -n -F join_path {doc} || true"),',
            '    -- which module docs mention a capability',
            f'    modules = sh.run("grep -rl -F restart {{CUR_SKILL_DIR}}/{DOCS_SKILL_PATH} || true"),',
            '}',
            '```']


def render_module_rows(entries: list[dict], libraries: list[dict]) -> list[str]:
    rows = ['| Module | Doc | Examples |', '| --- | --- | --- |']
    for entry in entries:
        docs = [f'{DOCS_SKILL_PATH}/{doc}' for doc in entry['docs']]
        rows.append(f'| `{module_name(str(entry["source_name"]))}` | {render_table_cell(docs)} | {render_table_cell(entry["examples"])} |')
    for library in libraries:
        rows.append(f'| `{library["name"]}` (Lua library) | `{LIB_DOCS_SKILL_PATH}/{library["file"]}` | - |')
    return rows


def render_skill_meta(entries: list[dict]) -> dict:
    # The catalog description is the only per-turn hint of which capabilities this firmware has.
    names = list(dict.fromkeys(module_name(str(entry['source_name'])) for entry in entries))
    description = GENERATED_SKILL_DESCRIPTION
    if names:
        description = f'Lua modules in this firmware: {", ".join(names)}. {description}'
    return {'name': GENERATED_SKILL_ID, 'description': description}


def render_generated_skill(entries: list[dict], libraries: list[dict]) -> str:
    lines = ['---', json.dumps(render_skill_meta(entries), indent=2), '---', '', '# Builtin Lua Modules', '']
    if not entries:
        lines.extend(['No compiled lua_module/lua_driver component currently provides markdown docs or examples.', ''])
        return '\n'.join(lines)

    lines.extend(['Use only documented functions. Each module doc opens with what the module does and an API summary; '
                  'read that first, then only the lines you need. Do the reads in one `lua_exec`:', ''])
    lines.extend(render_read_examples(entries))
    lines.extend(['', '`grep` exits 1 when nothing matches, so add `|| true` to searches that may find nothing. Patterns are '
                  'POSIX basic by default, extended with `-E`. `-F` matches literal text.', '',
                  'Load each module with `local name = require("name")`; modules are not globals. Edit existing files with '
                  '`require("sh").edit(path, old, new)`, which matches exact text, unlike `string.gsub` patterns.', '',
                  'Module calls report failures as `nil, err`; return them directly or capture both values instead of '
                  'two-value `pcall(fn)`, and return tables directly to inspect their fields.', '',
                  f'Paths are relative to `{{CUR_SKILL_DIR}}`; examples are under `{{CUR_SKILL_DIR}}/{EXAMPLES_SKILL_PATH}/`.', ''])
    lines.extend(render_module_rows(entries, libraries))
    lines.append('')

    return '\n'.join(lines)


def write_generated_skill(skill_output_dir: Path, entries: list[dict], libraries: list[dict]) -> None:
    content = render_generated_skill(entries, libraries)
    generated_skill_dir = skill_output_dir / GENERATED_SKILL_ID
    generated_skill_dir.mkdir(parents=True, exist_ok=True)
    (generated_skill_dir / GENERATED_SKILL_FILE).write_text(content, encoding='utf-8')


def markdown_sections(content: bytes) -> list[dict]:
    sections = []
    used = set()
    fence = None
    offset = 0
    for line in content.splitlines(keepends=True):
        text = line.decode('utf-8').rstrip('\r\n')
        marker = re.match(r'^ {0,3}(`{3,}|~{3,})(.*)$', text)
        if marker:
            run, tail = marker.groups()
            if fence is None:
                fence = run
            elif run[0] == fence[0] and len(run) >= len(fence) and not tail.strip():
                fence = None
        elif fence is None and (heading := re.match(r'^ {0,3}#{2,6}\s+(.+)$', text)):
            title = re.sub(r'\s+#+\s*$', '', heading[1]).strip()
            slug = re.sub(r'[^a-z0-9]+', '-', title.lower()).strip('-')[:72] or 'section'
            key = slug
            index = 2
            while key in used:
                key = f'{slug}-{index}'
                index += 1
            if sections:
                sections[-1]['bytes'] = offset - sections[-1]['offset']
            used.add(key)
            sections.append(dict(id=key, title=title, offset=offset))
        offset += len(line)
    if sections:
        sections[-1]['bytes'] = len(content) - sections[-1]['offset']
    return sections


def write_reference_index(skill_output_dir: Path, sources: list[ComponentSource]) -> None:
    """One firmware-matched catalogue for device and external Agents."""
    references = []
    section_index = bytearray()
    destination = skill_output_dir / GENERATED_SKILL_ID / 'scripts' / 'reference_index.json'
    destination.parent.mkdir(parents=True, exist_ok=True)
    quickstart_output = destination.with_name('app_quickstart.json')
    quickstart_output.unlink(missing_ok=True)
    for source in sources:
        module = module_name(source.name)
        files = [('doc', module, source.root / 'README.md',
                  f'skills/{GENERATED_SKILL_ID}/scripts/docs/{source.name}.md')]
        if source.name == 'lua_module_app':
            files.append(('package_spec', module, source.root / 'skills/app_creator/references/app-package-spec.md',
                          'skills/app_creator/references/app-package-spec.md'))
            quickstart_path = source.root / 'quickstart/photo.json'
            if quickstart_path.is_file():
                quickstart = json.loads(quickstart_path.read_text(encoding='utf-8'))
                for file in quickstart['files']:
                    if 'source' in file:
                        file['content'] = (quickstart_path.parent / file.pop('source')).read_text(encoding='utf-8')
                quickstart_output.write_text(json.dumps(quickstart, ensure_ascii=False, separators=(',', ':')) + '\n', encoding='utf-8')
                if quickstart_output.stat().st_size > 8192:
                    raise LuaSyncError('App quickstart exceeds the 8192-byte reference budget')
                files.append(('quickstart', module, quickstart_output,
                              f'skills/{GENERATED_SKILL_ID}/scripts/app_quickstart.json'))
        for path in sorted((source.root / EXAMPLES_DIR_NAME).rglob('*.lua')):
            files.append(('example', module, path,
                          f'skills/{GENERATED_SKILL_ID}/{EXAMPLES_SKILL_PATH}/{path.relative_to(source.root / EXAMPLES_DIR_NAME)}'))
        for path in sorted((source.root / 'lib').rglob('*.md')):
            relative = path.relative_to(source.root / 'lib')
            files.append(('doc', str(relative.with_suffix('')).replace('/', '.'), path,
                          f'skills/{GENERATED_SKILL_ID}/{LIB_DOCS_SKILL_PATH}/{relative}'))
        for kind, name, path, target in files:
            if not path.is_file():
                continue
            content = path.read_bytes()
            entry = dict(module=name, owner=source.name, kind=kind, path=target,
                         bytes=len(content), sha256=hashlib.sha256(content).hexdigest())
            if kind in ('doc', 'package_spec'):
                sections = markdown_sections(content)
                if sections:
                    encoded = json.dumps(sections, ensure_ascii=False, separators=(',', ':')).encode('utf-8')
                    if len(encoded) > 8192:
                        raise LuaSyncError(f'Section list exceeds 8192 bytes: {path}')
                    entry.update(sections_offset=len(section_index), sections_bytes=len(encoded))
                    section_index.extend(encoded)
                    section_index.extend(b'\n')
            references.append(entry)
    encoded = json.dumps(dict(version=2, references=references), ensure_ascii=False,
                         separators=(',', ':')) + '\n'
    destination.write_text(encoded, encoding='utf-8')
    destination.with_name('reference_sections.jsonl').write_bytes(section_index)


def main() -> int:
    args = parse_args()
    build_dir = Path(args.build_dir).resolve()
    skill_output_dir = Path(__file__).resolve().parents[1] / 'skills'

    sources = collect_lua_module_sources(build_dir)
    entries = collect_lua_module_skill_entries(sources)
    write_generated_skill(skill_output_dir, entries, collect_lua_library_docs(sources))
    write_reference_index(skill_output_dir, sources)
    console.success(f'CLAW lua modules skill generation updated {len(entries)} module entries into {skill_output_dir}')
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except LuaSyncError as exc:
        console.error(f'generate_builtin_modules_skill.py: error: {exc}')
        sys.exit(1)
