import copy
from pathlib import Path
import tempfile
import unittest
from router_native_migration import convert, SCRIPTS, MigrationError


class NativeMigrationTest(unittest.TestCase):
    def test_only_known_forwarders_and_no_in_place_changes(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "router_scripts").mkdir()
            for name, data in SCRIPTS.items():
                (root / "router_scripts" / (name + ".lua")).write_bytes(data)
            action = {"type": "run_script", "fail_open": True, "input": {
                "path": "/system/router_scripts/im_send.lua", "args": {"message": "{{event.text}}"}}}
            rules = [{"id": "x", "actions": [action, copy.deepcopy(action)]}]
            rules[0]["actions"][1]["input"]["timeout_ms"] = 300
            original = copy.deepcopy(rules)
            candidate, count = convert(rules, root)
            self.assertEqual(count, 1)
            self.assertEqual(rules, original)
            self.assertEqual(candidate[0]["actions"][0], {
                "type": "im_send", "fail_open": True, "input": {"message": "{{event.text}}"}})
            self.assertEqual(candidate[0]["actions"][1], original[0]["actions"][1])
            (root / "router_scripts/im_send.lua").write_text("custom behavior")
            with self.assertRaises(MigrationError):
                convert(rules, root)


if __name__ == "__main__":
    unittest.main()
