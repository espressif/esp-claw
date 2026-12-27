# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Rule-based scoring of answers and file contents. Hard checks decide pass/fail; soft checks only score."""
from __future__ import annotations
from dataclasses import dataclass
import json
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
CONTENT_KEYS = {'path', 'wait_s', 'equals', 'regex', 'not_regex', 'json', 'keys', 'fields'}
FIELD_MATCHERS = {'equals', 'regex', 'near', 'tolerance', 'min', 'max'}
NUMBER_MATCHERS = ('near', 'tolerance', 'min', 'max')
# Values a placeholder may stand for when a spec is validated before any trial renders it.
TEMPLATE_STAND_IN = '0'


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


def template_names(value) -> set[str]:
    """Every ${name} inside nested lists, dicts and strings."""
    if isinstance(value, str):
        return set(TEMPLATE.findall(value))
    items = value.values() if isinstance(value, dict) else value if isinstance(value, list) else []
    return {name for item in items for name in template_names(item)}


def render_spec(value, context: dict):
    """render() applied to every string inside nested lists and dicts."""
    if isinstance(value, str):
        return render(value, context)
    if isinstance(value, list):
        return [render_spec(item, context) for item in value]
    if isinstance(value, dict):
        return {key: render_spec(item, context) for key, item in value.items()}
    return value


def _scalar(value) -> str:
    return value if isinstance(value, str) else json.dumps(value, ensure_ascii=False)


def _equal(value, expected) -> bool:
    """A string expectation (often a rendered template) matches the value's text; others also match its JSON type."""
    if isinstance(expected, str):
        return _scalar(value) == expected
    return not isinstance(value, str) and isinstance(value, bool) == isinstance(expected, bool) and value == expected


def _field(document, dotted: str):
    node = document
    for part in dotted.split('.'):
        if not isinstance(node, dict) or part not in node:
            raise KeyError(dotted)
        node = node[part]
    return node


def _field_problems(name: str, value, matcher: dict) -> list[str]:
    problems = []
    if 'equals' in matcher and not _equal(value, matcher['equals']):
        problems.append(f'{name}={json.dumps(value, ensure_ascii=False)}, '
                        f'want {json.dumps(matcher["equals"], ensure_ascii=False)}')
    if 'regex' in matcher and not re.search(matcher['regex'], _scalar(value)):
        problems.append(f'{name}={_scalar(value)} does not match /{matcher["regex"]}/')
    if {'near', 'min', 'max'} & set(matcher):
        if isinstance(value, bool) or not isinstance(value, (int, float)):
            return problems + [f'{name}={_scalar(value)} is not a number']
        if 'near' in matcher:
            target, tolerance = float(matcher['near']), matcher.get('tolerance', DEFAULT_TOLERANCE)
            if abs(value - target) > tolerance * abs(target):
                problems.append(f'{name}={value} not within {tolerance:.0%} of {target:.0f}')
        if 'min' in matcher and value < float(matcher['min']):
            problems.append(f'{name}={value} below {matcher["min"]}')
        if 'max' in matcher and value > float(matcher['max']):
            problems.append(f'{name}={value} above {matcher["max"]}')
    return problems


def validate_content_spec(spec: dict):
    """Raise ValueError for a file_content spec that could only fail at run time; placeholders stand in as 0."""
    def concrete(value):
        return TEMPLATE.sub(TEMPLATE_STAND_IN, value) if isinstance(value, str) else value

    if not set(spec) <= CONTENT_KEYS or 'path' not in spec:
        raise ValueError(f'file_content takes path and {sorted(CONTENT_KEYS - {"path"})}')
    patterns = [*as_list(spec.get('regex')), *as_list(spec.get('not_regex')),
                *(m['regex'] for m in spec.get('fields', {}).values() if 'regex' in m)]
    try:
        for pattern in patterns:
            re.compile(concrete(pattern))
        if isinstance(spec.get('json'), str):
            json.loads(concrete(spec['json']))
        for matcher in spec.get('fields', {}).values():
            if not set(matcher) <= FIELD_MATCHERS:
                raise ValueError(f'fields take {sorted(FIELD_MATCHERS)}')
            for key in NUMBER_MATCHERS:
                if key in matcher:
                    float(concrete(matcher[key]))
    except (re.error, TypeError, ValueError) as err:
        raise ValueError(f'invalid file_content {spec["path"]}: {err}') from err
    if 'keys' in spec and not (isinstance(spec['keys'], list) and all(isinstance(k, str) for k in spec['keys'])):
        raise ValueError(f'invalid file_content {spec["path"]}: keys must be a list of names')


def content_problems(text: str, spec: dict) -> list[str]:
    """Why a file's text fails spec; empty when it passes. Templates in spec must already be rendered.

    equals ignores trailing whitespace; json is an object, or JSON text so templates can stand for numbers; keys is
    the exact set of top-level names; fields map dotted paths of the parsed JSON to matchers.
    """
    problems = []
    if 'equals' in spec and text.rstrip() != spec['equals'].rstrip():
        problems.append('text differs from the expected content')
    for pattern in as_list(spec.get('regex')):
        if not re.search(pattern, text):
            problems.append(f'no match for /{pattern}/')
    for pattern in as_list(spec.get('not_regex')):
        if found := re.search(pattern, text):
            problems.append(f'unexpected {found.group(0)!r}')
    if not {'json', 'keys', 'fields'} & set(spec):
        return problems
    try:
        document = json.loads(text)
    except ValueError as err:
        return problems + [f'invalid JSON: {err}']
    if 'keys' in spec:
        names = set(document) if isinstance(document, dict) else set()
        if not isinstance(document, dict) or names != set(spec['keys']):
            problems.append(f'top-level keys {sorted(names)}, want {sorted(spec["keys"])}')
    if 'json' in spec:
        expected = json.loads(spec['json']) if isinstance(spec['json'], str) else spec['json']
        if document != expected:
            problems.append(f'JSON differs: {json.dumps(document, ensure_ascii=False)[:300]}')
    for name, matcher in spec.get('fields', {}).items():
        try:
            problems += _field_problems(name, _field(document, name), matcher)
        except KeyError:
            problems.append(f'{name} missing')
    return problems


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
