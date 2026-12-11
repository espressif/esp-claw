# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Per-trial health and resource metrics derived from black-box observations.

None of them prescribes how the Agent should solve a task: they describe what was observed (memory, repeated
identical calls, context size per turn, errors met on the way).
"""
from __future__ import annotations
from collections import Counter
import json
import re
import statistics
from typing import TYPE_CHECKING

from arguments import UNKNOWN_TOOL
from trajectory import HTTP_OK, TRUNCATING_FAULT

if TYPE_CHECKING:
    from proxy import LlmCall
    from trajectory import ToolCall

PEAK_KEYS = ('internal_free', 'psram_free')
# The same tool with the same arguments this often within one user turn counts as a loop.
LOOP_REPEATS = 3
# Fewer turns give no meaningful slope.
MIN_GROWTH_TURNS = 3
SYSTEM_REQUIRE = r'require\s*\(\s*[\'"]system[\'"]\s*\)'
RESTART_CALL = re.compile(r'\bsystem\s*\.\s*restart\s*\(|' + SYSTEM_REQUIRE + r'\s*\.\s*restart\s*\(')
SYSTEM_ALIAS = re.compile(r'\blocal\s+([A-Za-z_]\w*)\s*=\s*' + SYSTEM_REQUIRE)


def peak_used(before: dict, lowest: dict, after: dict | None) -> dict:
    """Most memory the task took on top of what was in use before it, per PEAK_KEYS; after is None across a reboot."""
    used = {}
    for key in PEAK_KEYS:
        reads = [v for v in (lowest.get(key), (after or {}).get(key)) if isinstance(v, int)]
        start = before.get(key)
        used[key.replace('_free', '_peak_used')] = max(start - min(reads), 0) if reads and isinstance(start, int) else None
    return used


def _canonical(arguments: str) -> str:
    try:
        return json.dumps(json.loads(arguments), sort_keys=True, ensure_ascii=False)
    except json.JSONDecodeError:
        return arguments


def looped(calls: list[ToolCall]) -> bool:
    repeats = Counter((c.step, c.turn, c.name, _canonical(c.arguments)) for c in calls)
    return any(count >= LOOP_REPEATS for count in repeats.values())


def requested_restart(calls: list[ToolCall]) -> bool:
    """Whether tool arguments contain a Lua system.restart call, including a required module alias."""
    for call in calls:
        # Tool arguments are JSON text, so Lua string delimiters may still be escaped.
        arguments = call.arguments.replace(r'\"', '"')
        if RESTART_CALL.search(arguments):
            return True
        for match in SYSTEM_ALIAS.finditer(arguments):
            if re.search(r'\b' + re.escape(match.group(1)) + r'\s*\.\s*restart\s*\(', arguments[match.end():]):
                return True
    return False


def context_growth(step_reports: list[dict]) -> float | None:
    """Input tokens added per user turn: slope of each step's first request across the steps."""
    points = []
    for number, step in enumerate(step_reports):
        first = [c for c in step.get('llm_calls', []) if c.get('round') == 1 and c.get('status') == HTTP_OK]
        if first and first[0].get('input_tokens'):
            points.append((number, first[0]['input_tokens']))
    if len(points) < MIN_GROWTH_TURNS:
        return None
    return round(statistics.linear_regression(*zip(*points)).slope)


def tool_contract(calls: list[ToolCall]) -> dict:
    """Calls whose arguments break the advertised schema, and calls of tools the device never offered."""
    return dict(argument_errors=sum(bool(c.arg_error) and c.arg_error != UNKNOWN_TOOL for c in calls),
                unknown_tools=sum(c.arg_error == UNKNOWN_TOOL for c in calls))


def met_error(calls: list[ToolCall], llm_calls: list[LlmCall]) -> bool:
    """A failed tool call or a failed LLM request, injected or not, happened during the task; a delay is no failure."""
    return any(c.ok is False for c in calls) or any(
        c.status != HTTP_OK or c.error or c.fault == TRUNCATING_FAULT for c in llm_calls)
