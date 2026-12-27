#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Verify that compacted Lua keeps every token, string and line number."""
from pathlib import Path
import sys
import unittest
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from lua_compact import LuaCompactError, compact_lua


class LuaCompactTest(unittest.TestCase):
    def test_drops_indentation_comments_and_blank_runs(self):
        source = '-- header\nlocal  a = 1   -- trailing\n    if a then\n\treturn a - -1 --[[ inline ]] + 2\n    end\n'
        self.assertEqual(compact_lua(source), '\nlocal a = 1\nif a then\nreturn a - -1 + 2\nend\n')

    def test_keeps_strings_verbatim(self):
        source = 'local s = "  -- not a comment \\" [[ "\nlocal t = \'a\\\n    b\'\nlocal u = "x\\z\n      y"\n'
        self.assertEqual(compact_lua(source), source)

    def test_keeps_long_strings_and_line_count_of_long_comments(self):
        source = 'local s = [==[\n    keep ]] -- this\n]==]\n--[[ two\nlines ]] local x = 1\nf[[a]]\n'
        compacted = compact_lua(source)
        self.assertEqual(compacted, 'local s = [==[\n    keep ]] -- this\n]==]\n\nlocal x = 1\nf[[a]]\n')
        self.assertEqual(compacted.count('\n'), source.count('\n'))

    def test_keeps_adjacent_tokens_and_shebang(self):
        source = '#!/usr/bin/lua -x\nlocal n=1e-5+t[1]--c\nreturn n..s\r\n'
        self.assertEqual(compact_lua(source), '#!/usr/bin/lua -x\nlocal n=1e-5+t[1]\nreturn n..s\n')

    def test_rejects_unfinished_strings(self):
        for source in ['local s = "open\n', 'local s = [[open', '--[==[ open ]]']:
            with self.assertRaises(LuaCompactError, msg=source):
                compact_lua(source)


if __name__ == '__main__':
    unittest.main()
