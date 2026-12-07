# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Tool call arguments checked against the schemas the device itself sent to the LLM.

Only the declared contract is checked (JSON, required keys, types, enums, undeclared keys when forbidden); whether the
tool was the right choice is left to the task outcome.
"""
from __future__ import annotations
import json

UNKNOWN_TOOL = 'unknown tool'
JSON_TYPES = {'string': str, 'integer': int, 'number': (int, float), 'boolean': bool, 'object': dict, 'array': list,
              'null': type(None)}


def _reject_constant(name: str):
    """NaN and Infinity are Python extensions; the device's strict JSON parser rejects them."""
    raise ValueError(f'{name} is not JSON')


def tool_parameters(tools: list) -> dict[str, dict]:
    """Parameter schema by tool name from Chat Completions `tools`."""
    found = {}
    for tool in tools:
        function = tool.get('function') if isinstance(tool, dict) else None
        if isinstance(function, dict) and function.get('name'):
            found[function['name']] = function.get('parameters') or {}
    return found


def _type_ok(value, expected) -> bool:
    names = expected if isinstance(expected, list) else [expected]
    for name in names:
        kind = JSON_TYPES.get(name)
        # bool is an int subclass in Python but not a JSON number.
        if kind is None or (isinstance(value, kind) and not (isinstance(value, bool) and name in {'integer', 'number'})):
            return True
    return False


def _schema_error(value, schema: dict, where: str) -> str:
    if not isinstance(schema, dict):
        return ''
    if 'type' in schema and not _type_ok(value, schema['type']):
        return f'{where}: expected {schema["type"]}'
    if 'enum' in schema and value not in schema['enum']:
        return f'{where}: not one of {schema["enum"]}'
    if isinstance(value, dict):
        properties = schema.get('properties') or {}
        missing = [key for key in schema.get('required', []) if key not in value]
        if missing:
            return f'{where}: missing {missing}'
        if schema.get('additionalProperties') is False:
            extra = sorted(set(value) - set(properties))
            if extra:
                return f'{where}: undeclared {extra}'
        for key, item in value.items():
            error = _schema_error(item, properties.get(key), f'{where}.{key}')
            if error:
                return error
    if isinstance(value, list):
        for index, item in enumerate(value):
            error = _schema_error(item, schema.get('items'), f'{where}[{index}]')
            if error:
                return error
    return ''


def argument_error(name: str, arguments: str, parameters: dict[str, dict]) -> str:
    """Why a requested call breaks the advertised contract; empty when it does not."""
    if name not in parameters:
        return UNKNOWN_TOOL
    try:
        value = json.loads(arguments or '{}', parse_constant=_reject_constant)
    except (json.JSONDecodeError, ValueError):
        return 'arguments are not JSON'
    return _schema_error(value, parameters[name], 'arguments')
