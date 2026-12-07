# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Device state snapshots, final-state checks, and undoing what a task added.

Cleanup needs no task-specific paths: it restores the DATA tree's file set, the schedules and the router rules.
"""
from __future__ import annotations
import posixpath
import re
import time
import urllib.parse

from checks import Check
from device import DeviceError, EdgeAgent

DATA_ROOT = '/'
SCHEDULES = dict(get='/api/automation/schedules')
SCHEDULE_URI = '/api/automation/schedules/{id}'
RULES_URI = '/api/automation/rules'
FILE_KINDS = ('added_file', 'no_new_files')
ITEM_KINDS = ('items_delta', 'trigger_added')
STATE_KINDS = {'file_exists', 'file_absent', 'item_matches', *FILE_KINDS, *ITEM_KINDS}
SOFT_KEY = 'soft'  # optional next to the kind: the check only counts towards soft_score
SETUP_KINDS = {'request', 'files'}
POLL_S = 1
DEFAULT_TRIGGER_WAIT_S = 60
RUNNING = 'running'
ERROR = 'error'


def _items(device: EdgeAgent, spec: dict) -> dict:
    """Items of a JSON list endpoint keyed by spec['key'] (default id)."""
    body = device.request('GET', spec['get'])
    key = spec.get('key', 'id')
    return {str(item.get(key)): item for item in body.get(spec.get('items', 'items'), [])}


def _tree(device: EdgeAgent, path: str = DATA_ROOT) -> set[str]:
    """Every file and directory path under a DATA directory."""
    paths = set()
    for entry in device.list_entries(path) or []:
        paths.add(entry['path'])
        if entry['is_dir']:
            paths |= _tree(device, entry['path'])
    return paths


def snapshot(device: EdgeAgent, specs: list[dict]) -> dict:
    files, items = {}, {}
    for spec in specs:
        for kind in FILE_KINDS:
            if kind in spec:
                files[spec[kind]['path']] = set(device.walk_files(spec[kind]['path']))
        for kind in ITEM_KINDS:
            if kind in spec:
                items[spec[kind]['get']] = set(_items(device, spec[kind]))
    return dict(files=files, items=items, tree=_tree(device), schedules=set(_items(device, SCHEDULES)),
                rules=device.request('GET', RULES_URI)['rules'])


def setup(device: EdgeAgent, items: list[dict]):
    """Prepare public state after the snapshot, so cleanup removes it again."""
    for item in items:
        if 'request' in item:
            value = item['request']
            device.request(value.get('method', 'POST'), value['path'], value.get('body'))
        if 'files' in item:
            value = item['files']
            paths = [posixpath.join(posixpath.normpath(value['dir']), name) for name in value['names']]
            # Cleanup only removes new paths, so an overwritten file could not be restored; FAT names ignore case.
            existing = {e['path'].casefold() for e in device.list_entries(value['dir']) or []}
            clash = [path for path in paths if path.casefold() in existing]
            if clash:
                raise DeviceError(f'setup would overwrite existing files {clash}')
            device.make_dir(value['dir'])
            for path in paths:
                device.write_file(path, path.rsplit('/', 1)[-1].encode())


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
    added = sorted(set(now) - before)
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
        ok = done and item.get('status') != ERROR and item.get('last_error_code', 0) == 0
        add(f'triggered {key} ran without error', ok, f'status {item.get("status")} error '
            f'{item.get("last_error_code")} runs {item.get("run_count")} fired {fired} -> {item.get("last_fire_ms")}')


def _added_files(device: EdgeAgent, value: dict, before: set) -> list[str]:
    hits = [f for f in sorted(set(device.walk_files(value['path'])) - before) if re.search(value['name_regex'], f)]
    if 'content_regex' in value:
        hits = [f for f in hits
                if re.search(value['content_regex'], (device.read_file(f) or b'').decode('utf-8', 'replace'))]
    return hits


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
            hits = [key for key, item in _items(device, value).items()
                    if all(re.search(pattern, str(item.get(field, ''))) for field, pattern in value['where'].items())]
            add(f'{len(hits)} {value["get"]} items match {value["where"]}, want {value["count"]}',
                len(hits) == value['count'], ', '.join(hits))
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
    return errors
