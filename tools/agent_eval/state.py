# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Device state snapshots, final-state checks, and undoing what a task added.

Cleanup needs no task-specific paths: it restores the DATA tree's file set, the schedules and the router rules.
"""
from __future__ import annotations
import json
from pathlib import Path
import posixpath
import re
import time
import urllib.parse

from checks import Check, content_problems, render
from device import DeviceError, EdgeAgent

DATA_ROOT = '/'
SCHEDULES = dict(get='/api/automation/schedules')
SCHEDULE_URI = '/api/automation/schedules/{id}'
RULES_URI = '/api/automation/rules'
LONG_TERM_GLOBAL_JOURNAL = '/agent/long_term/g/memory_records.jsonl'
LONG_TERM_AGENT_DIR = '/agent/long_term/a'
LONG_TERM_JOURNAL_FILE = 'memory_records.jsonl'
FILE_KINDS = ('added_file', 'no_new_files')
ITEM_KINDS = ('items_delta', 'trigger_added')
STATE_KINDS = {'file_exists', 'file_absent', 'file_content', 'item_matches', 'rules_before', *FILE_KINDS, *ITEM_KINDS}
SOFT_KEY = 'soft'  # optional next to the kind: the check only counts towards soft_score
SETUP_KINDS = {'request', 'files', 'rule'}
FILES_KEYS = {'dir', 'names', 'contents', 'from'}
# Setup rules go before the default route that hands messages to the agent, so they take effect.
AGENT_ACTION = 'agent_input'
POLL_S = 1
DEFAULT_TRIGGER_WAIT_S = 60
RUNNING = 'running'
ERROR = 'error'


def _items(device: EdgeAgent, spec: dict) -> dict:
    """Items of a JSON list endpoint keyed by spec['key'] (default id)."""
    body = device.request('GET', spec['get'])
    key = spec.get('key', 'id')
    return {str(item.get(key)): item for item in body.get(spec.get('items', 'items'), [])}


def _matches(item: dict, fields: dict) -> bool:
    return all(re.search(pattern, str(item.get(field, ''))) for field, pattern in fields.items())


def _tree(device: EdgeAgent, path: str = DATA_ROOT) -> set[str]:
    """Every file and directory path under a DATA directory."""
    paths = set()
    for entry in device.list_entries(path) or []:
        paths.add(entry['path'])
        if entry['is_dir']:
            paths |= _tree(device, entry['path'])
    return paths


def _replay_live_memory_ids(text: str) -> set[str]:
    """Replay a memory journal and return currently live record IDs."""
    live: set[str] = set()
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            record = json.loads(line)
        except ValueError:
            continue  # torn trailing lines are skipped like the firmware store does
        if not isinstance(record, dict):
            continue
        record_id = record.get('id')
        if not isinstance(record_id, str):
            continue
        if record.get('t') == 'del':
            live.discard(record_id)
        elif record.get('t') == 'put':
            live.add(record_id)
    return live


def long_term_memory_ids(device: EdgeAgent) -> set[str]:
    """Collect all live long-term memory IDs across global and per-agent journals."""
    paths = [LONG_TERM_GLOBAL_JOURNAL]
    for entry in device.list_entries(LONG_TERM_AGENT_DIR) or []:
        if entry.get('is_dir'):
            paths.append(posixpath.join(entry['path'], LONG_TERM_JOURNAL_FILE))
    ids: set[str] = set()
    for path in paths:
        data = device.read_file(path)
        if data:
            ids |= _replay_live_memory_ids(data.decode('utf-8', 'replace'))
    return ids


def added_memory_ids(device: EdgeAgent, before: dict) -> list[str]:
    """Return sorted memory IDs added during the task and still live."""
    return sorted(long_term_memory_ids(device) - before.get('memory_ids', set()))


def snapshot(device: EdgeAgent, specs: list[dict]) -> dict:
    files, items = {}, {}
    for spec in specs:
        for kind in FILE_KINDS:
            if kind in spec:
                files[spec[kind]['path']] = set(device.walk_files(spec[kind]['path']))
        for kind in ITEM_KINDS:
            if kind in spec:
                items[spec[kind]['get']] = set(_items(device, spec[kind]))
        match = spec.get('item_matches', {})
        if match.get('new_only') and match['get'] not in items:
            items[match['get']] = set(_items(device, match))
    return dict(files=files, items=items, tree=_tree(device), schedules=set(_items(device, SCHEDULES)),
                rules=device.request('GET', RULES_URI)['rules'], memory_ids=long_term_memory_ids(device))


def _setup_files(value: dict, context: dict) -> dict[str, bytes]:
    """Relative path -> bytes: names hold their own name, contents inline text, from a host directory tree.

    Inline text is rendered with the task; fixture files are rendered here when they are UTF-8 text.
    """
    files = {name: name.rsplit('/', 1)[-1].encode() for name in value.get('names', [])}
    files.update({name: text.encode() for name, text in value.get('contents', {}).items()})
    if 'from' in value:
        base = Path(value['from'])
        for path in sorted(p for p in base.rglob('*') if p.is_file()):
            relative = path.relative_to(base)
            if any(part.startswith('.') for part in relative.parts):
                continue
            data = path.read_bytes()
            try:
                data = render(data.decode('utf-8'), context).encode()
            except UnicodeDecodeError:
                pass
            files[relative.as_posix()] = data
    return files


def _make_dirs(device: EdgeAgent, path: str):
    parent = posixpath.dirname(path)
    if parent not in ('', DATA_ROOT):
        _make_dirs(device, parent)
    device.make_dir(path)


def _insert_rule(device: EdgeAgent, rule: dict):
    now = device.request('GET', RULES_URI)
    rules = now['rules']
    if any(existing['id'] == rule['id'] for existing in rules):
        raise DeviceError(f'setup would replace existing rule {rule["id"]}')
    index = next((i for i, existing in enumerate(rules)
                  if any(action.get('type') == AGENT_ACTION for action in existing.get('actions', []))), len(rules))
    rules.insert(index, rule)
    device.request('PUT', f'{RULES_URI}?revision={urllib.parse.quote(str(now["revision"]))}', rules)


def setup(device: EdgeAgent, items: list[dict], context: dict):
    """Prepare public state after the snapshot, so cleanup removes it again."""
    for item in items:
        if 'request' in item:
            value = item['request']
            device.request(value.get('method', 'POST'), value['path'], value.get('body'))
        if 'files' in item:
            value = item['files']
            root = posixpath.normpath(value['dir'])
            files = {posixpath.join(root, name): data for name, data in _setup_files(value, context).items()}
            # Cleanup only removes new paths, so an overwritten file could not be restored; FAT names ignore case.
            if len({path.casefold() for path in files}) != len(files):
                raise DeviceError(f'setup lists paths that differ only in case: {sorted(files)}')
            existing = {e['path'].casefold() for parent in {posixpath.dirname(p) for p in files}
                        for e in device.list_entries(parent) or []}
            clash = sorted(path for path in files if path.casefold() in existing)
            if clash:
                raise DeviceError(f'setup would overwrite existing files {clash}')
            for parent in sorted({posixpath.dirname(p) for p in files}):
                _make_dirs(device, parent)
            for path, data in files.items():
                device.write_file(path, data)
        if 'rule' in item:
            _insert_rule(device, item['rule'])


def _poll(probe, wait_s: float):
    """Call probe until it returns something truthy or wait_s elapses; returns the last value."""
    deadline = time.monotonic() + wait_s
    while True:
        value = probe()
        if value or time.monotonic() >= deadline:
            return value
        time.sleep(POLL_S)


def _trigger_added(device: EdgeAgent, value: dict, before: set, add):
    """Fire every item the task added and require each run to finish without an error code."""
    now = _items(device, value)
    added = sorted(key for key in set(now) - before if _matches(now[key], value.get('where', {})))
    if not added:
        add(f'trigger new {value["get"]} items', False, 'nothing added')
    for key in added:
        fired = now[key].get('last_fire_ms')
        device.request('POST', value['trigger'].format(id=urllib.parse.quote(key, safe='')))

        def finished():
            item = _items(device, value).get(key)
            return item if item and item.get('last_fire_ms') != fired and item.get('status') != RUNNING else None
        _poll(finished, value.get('wait_s', DEFAULT_TRIGGER_WAIT_S))
        item = _items(device, value).get(key) or {}
        done = bool(item) and item.get('last_fire_ms') != fired and item.get('status') != RUNNING
        ok = (done and item.get('status') != ERROR and item.get('last_error_code') == 0
              and item.get('run_count', 0) > now[key].get('run_count', 0))
        add(f'triggered {key} ran without error', ok, f'status {item.get("status")} error '
            f'{item.get("last_error_code")} runs {item.get("run_count")} fired {fired} -> {item.get("last_fire_ms")}')


def _added_files(device: EdgeAgent, value: dict, before: set) -> list[str]:
    hits = [f for f in sorted(set(device.walk_files(value['path'])) - before) if re.search(value['name_regex'], f)]
    if 'content_regex' in value:
        hits = [f for f in hits
                if re.search(value['content_regex'], (device.read_file(f) or b'').decode('utf-8', 'replace'))]
    return hits


def _rules_before(device: EdgeAgent, value: dict, before: list[dict], add):
    """New rules for the event type must keep matching and sit before the first old rule with `anchor_action`."""
    rules = device.request('GET', RULES_URI)['rules']
    old_ids = {rule['id'] for rule in before}
    event_type = value['event_type']
    typed = [(index, rule) for index, rule in enumerate(rules) if rule.get('match', {}).get('event_type') == event_type]
    anchor = next(((index, rule['id']) for index, rule in typed if rule['id'] in old_ids
                   and any(action['type'] == value['anchor_action'] for action in rule['actions'])), (-1, None))
    added = [(rule['id'], index) for index, rule in typed if rule['id'] not in old_ids]
    ok = bool(added) and all(rules[index].get('enabled', True) and not rules[index].get('consume_on_match')
                             and index < anchor[0] for _, index in added)
    add(f'new continuing {event_type} rules before the first {value["anchor_action"]} rule', ok,
        f'anchor {anchor[1]} at {anchor[0]}, new rules {added}')


def check(device: EdgeAgent, specs: list[dict], before: dict, label: str) -> list[Check]:
    checks, hard = [], True
    def add(name, ok, detail=''):
        checks.append(Check('state', f'{label}: {name}', ok, hard, detail))
    for spec in specs:
        hard = not spec.get(SOFT_KEY, False)
        if 'file_exists' in spec:
            add(f'{spec["file_exists"]} exists', device.read_file(spec['file_exists']) is not None)
        if 'file_absent' in spec:
            add(f'{spec["file_absent"]} absent', device.read_file(spec['file_absent']) is None)
        if 'file_content' in spec:
            value = spec['file_content']
            found = []

            def content_ok():
                data = device.read_file(value['path'])
                found[:] = ['missing'] if data is None else content_problems(data.decode('utf-8', 'replace'), value)
                return not found

            _poll(content_ok, value.get('wait_s', 0))
            add(f'{value["path"]} content', not found, '; '.join(found))
        if 'items_delta' in spec:
            value = spec['items_delta']
            now = set(_items(device, value))
            delta = len(now) - len(before['items'][value['get']])
            low, high = (value['delta'], value['delta']) if 'delta' in value else (value.get('min'), value.get('max'))
            ok = (low is None or delta >= low) and (high is None or delta <= high)
            add(f'{value["get"]} count delta in {low}..{high}', ok, f'actual {delta}')
        if 'trigger_added' in spec:
            value = spec['trigger_added']
            _trigger_added(device, value, before['items'][value['get']], add)
        if 'added_file' in spec:
            value = spec['added_file']
            hits = _poll(lambda: _added_files(device, value, before['files'][value['path']]), value.get('wait_s', 0))
            add(f'new file under {value["path"]} matches /{value["name_regex"]}/', bool(hits), ', '.join(hits))
        if 'no_new_files' in spec:
            value = spec['no_new_files']
            added = sorted(set(device.walk_files(value['path'])) - before['files'][value['path']])
            add(f'no new file under {value["path"]}', not added, ', '.join(added))
        if 'item_matches' in spec:
            value = spec['item_matches']
            baseline = before['items'][value['get']] if value.get('new_only') else set()
            time_at_or_after = value.get('time_at_or_after', {})
            hits = []

            def reached_count():
                hits[:] = [key for key, item in _items(device, value).items()
                           if key not in baseline and _matches(item, value['where'])
                           and all(int(item[field]) >= int(item[anchor]) for field, anchor in time_at_or_after.items())]
                return len(hits) == value['count']

            _poll(reached_count, value.get('wait_s', 0))
            add(f'{len(hits)} {value["get"]} items match {value["where"]}, want {value["count"]}',
                len(hits) == value['count'], ', '.join(hits))
        if 'rules_before' in spec:
            _rules_before(device, spec['rules_before'], before['rules'], add)
    return checks


def _restore_rules(device: EdgeAgent, rules: list):
    now = device.request('GET', RULES_URI)
    if now['rules'] != rules:
        revision = urllib.parse.quote(str(now['revision']))
        device.request('PUT', f'{RULES_URI}?revision={revision}', rules)


def cleanup(device: EdgeAgent, before: dict) -> list[str]:
    """Undo what the task added; returns errors instead of raising so later tasks still run.

    Schedules and rules go through their APIs first so the device drops them before their files disappear. Files the
    task modified in place are not restored.
    """
    errors = []

    def attempt(label: str, action, *args, **kwargs):
        try:
            return action(*args, **kwargs)
        except Exception as err:  # noqa: BLE001 - cleanup is best effort and reported
            errors.append(f'{label}: {err}')
            return None

    for key in set(attempt(SCHEDULES['get'], _items, device, SCHEDULES) or []) - before['schedules']:
        attempt(key, device.request, 'DELETE', SCHEDULE_URI.format(id=urllib.parse.quote(key, safe='')),
                allow_missing=True)
    attempt(RULES_URI, _restore_rules, device, before['rules'])
    added = (attempt(DATA_ROOT, _tree, device) or set()) - before['tree']
    # Remove only the outermost new path; removing a directory takes everything below it.
    for path in sorted(p for p in added if p.rsplit('/', 1)[0] not in added):
        attempt(path, device.remove, path)
    attempt('/api/skills/reload', device.request, 'POST', '/api/skills/reload', {}, retry_header_timeout=True)
    return errors
