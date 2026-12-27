#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Verify that reference indexes follow compiled sources and source file contents."""
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from generate_builtin_modules_skill import ComponentSource, write_reference_index


class ReferenceIndexTest(unittest.TestCase):
    def test_section_ranges_match_utf8_source_and_ignore_fenced_headings(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / 'module'
            source.mkdir()
            content = '# 图像\n\n## `image.load_file`\n读取 JPEG\n```text\n## Not a section\n```\n## Limits\n边界\n'.encode()
            (source / 'README.md').write_bytes(content)
            output = root / 'out'
            write_reference_index(output, [ComponentSource('lua_module_image', source)])
            scripts = output / 'builtin_lua_modules/scripts'
            entry = json.loads((scripts / 'reference_index.json').read_bytes())['references'][0]
            data = (scripts / 'reference_sections.jsonl').read_bytes()
            begin = entry['sections_offset']
            sections = json.loads(data[begin:begin + entry['sections_bytes']])
            self.assertEqual([section['id'] for section in sections], ['image-load-file', 'limits'])
            self.assertEqual(content[sections[0]['offset']:sections[0]['offset'] + sections[0]['bytes']].decode(),
                             '## `image.load_file`\n读取 JPEG\n```text\n## Not a section\n```\n')

    def test_sources_hashes_and_library_names(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source = root / 'module'
            for name, text in [('README.md', '# 模块'), ('examples/read.lua', 'return 1'), ('lib/sub/helper.md', '# Helper')]:
                path = source / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text)
            write_reference_index(root / 'out', [ComponentSource('lua_driver_gpio', source)])
            index = root / 'out/builtin_lua_modules/scripts/reference_index.json'
            entries = json.loads(index.read_text())['references']
            self.assertEqual([(e['module'], e['kind']) for e in entries], [('gpio', 'doc'), ('gpio', 'example'), ('sub.helper', 'doc')])
            self.assertEqual(entries[0]['sha256'], hashlib.sha256('# 模块'.encode()).hexdigest())
            self.assertEqual(entries[0]['bytes'], len('# 模块'.encode()))
            self.assertEqual(entries[1]['path'], 'skills/builtin_lua_modules/scripts/builtin/examples/read.lua')
            self.assertEqual(entries[2]['path'], 'skills/builtin_lua_modules/scripts/builtin/lib/sub/helper.md')
            write_reference_index(root / 'out', [])
            self.assertEqual(json.loads(index.read_text())['references'], [])


if __name__ == '__main__':
    unittest.main()
