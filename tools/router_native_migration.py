#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Prepare a separate, validated native-router candidate from exported DATA rules."""
import argparse
import copy
import hashlib
import json
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent / 'lua_migration'))
from common import MigrationError, document, encoded
import validate

SCRIPTS = {
    'im_send': b'local receipt, err = require("im").send_message(args)\nif not receipt then error(err.message) end\nreturn receipt\n',
    'agent_input': b'local receipt, err = require("agent").session.input {text = args.text}\nif not receipt then error(err.message) end\nreturn receipt\n',
}
MESSAGE_FIELDS = {'message', 'channel', 'chat_id', 'message_id', 'event_type', 'link_url', 'link_label'}


def convert(rules, system_root, *, remove_working_reply=False):
    result = copy.deepcopy(rules)
    changed = 0
    for rule in result:
        for action in rule.get('actions', []):
            value = action.get('input', {})
            if action.get('type') != 'run_script' or set(value) != {'path', 'args'}:
                continue
            for kind, expected in SCRIPTS.items():
                if value['path'] != f'/system/router_scripts/{kind}.lua':
                    continue
                script = system_root / 'router_scripts' / f'{kind}.lua'
                if script.is_symlink() or script.read_bytes() != expected:
                    raise MigrationError(f'Custom forwarding script must be reviewed manually: {script}')
                args = value['args']
                allowed = MESSAGE_FIELDS if kind == 'im_send' else {'text'}
                required = 'message' if kind == 'im_send' else 'text'
                if not isinstance(args, dict) or set(args) - allowed or not isinstance(args.get(required), str):
                    continue
                action['type'] = kind
                action['input'] = args
                changed += 1
    if remove_working_reply:
        for rule in result:
            if (rule.get('id') == 'im_any_message_working_reply'
                    and rule.get('consume_on_match', False) is False
                    and rule.get('match') == {'event_type': 'message', 'event_key': 'text', 'content_type': 'text'}
                    and rule.get('actions') == [{'type': 'im_send', 'input': {
                        'channel': '{{event.source_channel}}', 'chat_id': '{{event.chat_id}}',
                        'message': '🦞 ESP-Claw is snapping on it...'}, 'fail_open': True}]):
                rule['enabled'] = False
    return result, changed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('rules', type=Path, help='Exported DATA router_rules/router_rules.json')
    parser.add_argument('--system-root', required=True, type=Path, help='Exported SYSTEM including actual forwarding scripts')
    parser.add_argument('--output', required=True, type=Path, help='New review directory; must not exist')
    parser.add_argument('--remove-working-reply', action='store_true',
                        help='Disable only the unchanged built-in pre-input working reply in the candidate')
    args = parser.parse_args()
    if args.output.exists() or args.rules.is_symlink():
        parser.error('Output must be new and input must be a regular exported file')
    try:
        original = args.rules.read_bytes()
        with tempfile.TemporaryDirectory(prefix='router-native-') as directory:
            temporary = Path(directory)
            validator = validate.build(temporary)
            validate.check(validator, 'router', args.rules)
            candidate, changed = convert(document(args.rules), args.system_root, remove_working_reply=args.remove_working_reply)
            candidate_path = temporary / 'router_rules.json'
            candidate_path.write_bytes(encoded(candidate))
            validate.check(validator, 'router', candidate_path)
            args.output.mkdir(parents=True, exist_ok=False)
            (args.output / 'router_rules.original.json').write_bytes(original)
            (args.output / 'router_rules.json').write_bytes(candidate_path.read_bytes())
            (args.output / 'manifest.json').write_text(json.dumps({
                'source_sha256': hashlib.sha256(original).hexdigest(), 'converted_actions': changed,
                'source_unchanged': True, 'remove_working_reply': args.remove_working_reply,
            }, indent=2) + '\n')
        print(f'Prepared {changed} native actions in {args.output}; original DATA was not modified')
    except (OSError, MigrationError, ValueError) as error:
        parser.exit(1, str(error) + '\n')


if __name__ == '__main__':
    main()
