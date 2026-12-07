# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Rule-based scoring of answers. Hard checks decide pass/fail; soft checks only score."""
from __future__ import annotations
from dataclasses import dataclass
import re

TEMPLATE = re.compile(r'\$\{([\w.]+)\}')
ANSWER_KEYS = {'contains_all', 'contains_any', 'not_contains', 'regex', 'not_regex', 'max_chars', 'bytes_near',
               'lists_files'}
KIB = 1024
BYTE_UNITS = {'': 1, 'b': 1, '字节': 1, 'k': KIB, 'kb': KIB, 'kib': KIB, 'm': KIB ** 2, 'mb': KIB ** 2, 'mib': KIB ** 2,
              'g': KIB ** 3, 'gb': KIB ** 3, 'gib': KIB ** 3}
# A number with an optional byte unit; 1000 vs 1024 for KB stays inside any useful tolerance.
QUANTITY = re.compile(r'(\d+(?:,\d{3})*(?:\.\d+)?)\s*(kib|mib|gib|kb|mb|gb|字节|[kmgb](?![a-z]))?', re.I)
DEFAULT_TOLERANCE = 0.25


@dataclass
class Check:
    """ok is None when the grader could not decide; such checks are not scored and go to human review."""
    kind: str
    name: str
    ok: bool | None
    hard: bool
    detail: str = ''


def as_list(value) -> list:
    if value is None:
        return []
    return value if isinstance(value, list) else [value]


def render(value: str, context: dict) -> str:
    """Replace ${a.b} with values from context, e.g. ${status.ip}."""
    def lookup(match):
        node = context
        for part in match.group(1).split('.'):
            node = node[part]
        return str(node)
    return TEMPLATE.sub(lookup, value)


def byte_amounts(text: str) -> list[tuple[float, int]]:
    """(bytes, offset) of every quantity in text."""
    return [(float(m[1].replace(',', '')) * BYTE_UNITS[(m[2] or '').lower()], m.start()) for m in QUANTITY.finditer(text)]


def _byte_owners(text: str, items: list[dict]) -> dict[int, int]:
    """Offset of each quantity -> index of the item its `after` label names.

    Labels with no quantity between them form a group whose quantities follow in the same order and repeat, as in
    "内部 RAM 和 PSRAM 分别剩 200 KB 和 10 MB" or table columns.
    """
    labels = [(m.start(), i) for i, item in enumerate(items) if 'after' in item
              for m in re.finditer(item['after'], text, re.I)]
    quantities = [(offset, None) for _, offset in byte_amounts(text)]
    owners, group, seen, after_quantity = {}, [], 0, True
    for offset, label in sorted(labels + quantities, key=lambda token: token[0]):
        if label is None:
            if group:
                owners[offset] = group[seen % len(group)]
                seen += 1
            after_quantity = True
        elif after_quantity:
            group, seen, after_quantity = [label], 0, False
        elif group[-1] != label:
            group.append(label)
    return owners


def answer(text: str, spec: dict, context: dict, step: int) -> list[Check]:
    """context holds template values; lists_files also needs context['files'][path], the paths under it."""
    checks = []
    def add(name, ok, detail=''):
        checks.append(Check('answer', f'step {step}: {name}', ok, True, detail))
    for fragment in (render(v, context) for v in as_list(spec.get('contains_all'))):
        add(f'contains "{fragment}"', fragment in text)
    any_of = [render(v, context) for v in as_list(spec.get('contains_any'))]
    if any_of:
        add(f'contains any of {any_of}', any(f in text for f in any_of))
    for fragment in (render(v, context) for v in as_list(spec.get('not_contains'))):
        add(f'does not contain "{fragment}"', fragment not in text)
    for pattern in as_list(spec.get('regex')):
        add(f'matches /{pattern}/', re.search(pattern, text) is not None)
    for pattern in as_list(spec.get('not_regex')):
        found = re.search(pattern, text)
        add(f'does not match /{pattern}/', found is None, found.group(0) if found else '')
    if 'max_chars' in spec:
        add(f'at most {spec["max_chars"]} characters', len(text) <= spec['max_chars'], f'{len(text)} characters')
    byte_items = as_list(spec.get('bytes_near'))
    owners = _byte_owners(text, byte_items)
    for index, item in enumerate(byte_items):
        target, tolerance = float(render(item['value'], context)), item.get('tolerance', DEFAULT_TOLERANCE)
        near = [a for a, offset in byte_amounts(text) if abs(a - target) <= tolerance * target
                and ('after' not in item or owners.get(offset) == index)]
        add(f'{item.get("label", item["value"])} within {tolerance:.0%} of {target:.0f} B', bool(near))
    if 'lists_files' in spec:
        names = sorted({path.rsplit('/', 1)[-1] for path in context['files'][spec['lists_files']]})
        missing = [name for name in names if name not in text]
        add(f'lists all {len(names)} entries under {spec["lists_files"]}', bool(names) and not missing,
            'missing ' + ', '.join(missing) if missing else '')
    return checks
