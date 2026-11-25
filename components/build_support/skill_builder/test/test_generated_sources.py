# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Generated skills share source conflict and stale-file rules without modifying source trees."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1] / 'tools'
sys.path.insert(0, str(TOOLS))
from generate_board_skill import render_markdown
from sync_component_skills import parse_skill_meta


class GeneratedSourceTests(unittest.TestCase):
    def test_build_isolation_sync_conflicts_and_cleanup(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = root / 'build'
            build.mkdir()
            (build / 'project_description.json').write_text(json.dumps({'build_component_info': {}}))
            output = root / 'system' / 'skills'
            generated = [root / 'board_a', root / 'board_b']
            for source, name in zip(generated, ['Board A', 'Board B']):
                package = source / 'skills' / 'board_hardware_info'
                package.mkdir(parents=True)
                document = package / 'SKILL.md'
                document.write_text(render_markdown({'board': name, 'chip': 'test'}, [], False))
                self.assertEqual(parse_skill_meta(document)['name'], 'board_hardware_info')
                self.assertNotIn('cap_groups', document.read_text())
            command = [sys.executable, str(TOOLS / 'sync_component_skills.py'), '--build-dir', str(build),
                       '--skill-output-dir', str(output)]
            subprocess.run(command + ['--generated-source-root', str(generated[0])], check=True, capture_output=True)
            self.assertIn('Board A', (output / 'board_hardware_info' / 'SKILL.md').read_text())
            subprocess.run(command + ['--generated-source-root', str(generated[1])], check=True, capture_output=True)
            self.assertIn('Board B', (output / 'board_hardware_info' / 'SKILL.md').read_text())
            self.assertIn('Board A', (generated[0] / 'skills' / 'board_hardware_info' / 'SKILL.md').read_text())
            conflict = subprocess.run(command + [arg for source in generated for arg in ['--generated-source-root', str(source)]], capture_output=True, text=True)
            self.assertNotEqual(conflict.returncode, 0)
            self.assertIn('Duplicate skill id', conflict.stderr)
            subprocess.run(command, check=True, capture_output=True)
            self.assertFalse((output / 'board_hardware_info' / 'SKILL.md').exists())


if __name__ == '__main__':
    unittest.main()
