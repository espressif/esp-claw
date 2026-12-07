# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Design diagnostics of a run: where rounds and input tokens go, and how each tool behaves.

Derived only from the Chat Completions structure and the tool names found in the data.
"""
from __future__ import annotations
import statistics

from proxy import INPUT_PARTS
from trajectory import HTTP_OK, TRUNCATING_FAULT

# unknown: rounds the event stream counted but no proxied request classifies (no proxy, or older reports).
ROUND_TYPES = ('tool', 'answer', 'failed', 'unknown')
# Input tokens of a trial: the Agent's request parts, tokens without a recorded or known split (other protocols,
# older reports), and background calls such as memory extraction.
COST_PARTS = (*INPUT_PARTS, 'unknown', 'background')
ERROR_PREVIEW_CHARS = 160
LARGEST_RESULTS = 10


def attempt_succeeded(call: dict) -> bool:
    """Same rule as the trajectory: a stream the proxy cut on purpose still reports HTTP 200."""
    return call.get('status') == HTTP_OK and not call.get('error') and call.get('fault') != TRUNCATING_FAULT


def _round_type(names: list[str], succeeded: bool) -> str:
    if not succeeded:
        return 'failed'
    return 'tool' if names else 'answer'


def step_rounds(step: dict) -> list[dict]:
    """One row per round of a step: type, tools, attempts and the input tokens of every attempt."""
    rows: dict[int, dict] = {}
    for call in step.get('llm_calls', []):
        number = call.get('round', call.get('iteration'))  # older reports name it iteration
        row = rows.setdefault(number, dict(round=number, tools=[], attempts=[], input_tokens=0,
                                           parts=dict.fromkeys((*INPUT_PARTS, 'unknown'), 0)))
        row['attempts'].append(call)
        row['input_tokens'] += call.get('input_tokens') or 0
        chars = call.get('input_chars') or {}
        total = sum(chars.values())
        if not total:
            row['parts']['unknown'] += call.get('input_tokens') or 0
        for part, size in chars.items():
            # Providers report one input total, so it is split by each part's share of the request characters.
            row['parts'][part if part in INPUT_PARTS else 'unknown'] += (call.get('input_tokens') or 0) * size / total
    for tool in step.get('calls', []):
        if tool['round'] in rows:
            rows[tool['round']]['tools'].append(tool['name'])
    for row in rows.values():
        row['type'] = _round_type(row['tools'], any(attempt_succeeded(a) for a in row['attempts']))
    return [rows[key] for key in sorted(rows)]


def trial_profile(result: dict) -> dict:
    """Rounds by type and input tokens by part of one trial."""
    rounds = dict.fromkeys(ROUND_TYPES, 0)
    round_tokens = dict.fromkeys(ROUND_TYPES, 0)
    parts = dict.fromkeys(COST_PARTS, 0.0)
    parts['background'] = sum(call.get('input_tokens') or 0 for call in result.get('background_llm_calls', []))
    for step in result['steps']:
        for row in step_rounds(step):
            rounds[row['type']] += 1
            round_tokens[row['type']] += row['input_tokens']
            for part, tokens in row['parts'].items():
                parts[part] += tokens
    # Trials without per-call records still carry the stream's round count and the usage total.
    metrics = result.get('metrics', {})
    rounds['unknown'] = max(0, (metrics.get('rounds') or 0) - sum(rounds.values()))
    unrecorded = max(0, (metrics.get('input_tokens') or 0) - sum(parts.values()))
    parts['unknown'] += unrecorded
    round_tokens['unknown'] = round(unrecorded)
    return dict(rounds=rounds, round_tokens=round_tokens, input_parts={k: round(v) for k, v in parts.items()})


def _mean_dicts(dicts: list[dict]) -> dict:
    return {key: round(statistics.mean(d[key] for d in dicts), 1) for key in dicts[0]} if dicts else {}


def diagnose(report: dict) -> dict:
    results = report['results']
    by_task: dict[str, list[dict]] = {}
    for result in results:
        by_task.setdefault(result['id'], []).append(result)
    tasks = {}
    for task_id, trials in by_task.items():
        # Trials whose setup failed ran nothing and would only dilute the means.
        trials = [r for r in trials if r['metrics'].get('rounds') is not None]
        if not trials:
            continue
        profiles = [trial_profile(r) for r in trials]
        tasks[task_id] = dict(rounds=_mean_dicts([p['rounds'] for p in profiles]),
                              round_tokens=_mean_dicts([p['round_tokens'] for p in profiles]),
                              input_parts=_mean_dicts([p['input_parts'] for p in profiles]), tool_calls={})
        for result in trials:
            for step in result['steps']:
                for call in step['calls']:
                    counts = tasks[task_id]['tool_calls']
                    counts[call['name']] = counts.get(call['name'], 0) + 1 / len(trials)
    tools, largest = {}, []
    for result in results:
        for step in result['steps']:
            for call in step['calls']:
                row = tools.setdefault(call['name'], dict(calls=0, failed=0, result_chars=[], device_ms=[], tasks=set(),
                                                          errors=[], argument_errors=[]))
                row['calls'] += 1
                if call.get('arg_error'):
                    row['argument_errors'].append(call['arg_error'])
                row['tasks'].add(result['id'])
                row['result_chars'].append(len(call['result']))
                if call.get('device_ms') is not None:
                    row['device_ms'].append(call['device_ms'])
                if call['ok'] is False:
                    row['failed'] += 1
                    row['errors'].append(call['result'][:ERROR_PREVIEW_CHARS])
                largest.append(dict(task=result['id'], trial=result['trial'], step=step['step'], tool=call['name'],
                                    chars=len(call['result']), preview=call['result'][:ERROR_PREVIEW_CHARS]))
    tool_rows = {name: dict(calls=row['calls'], failed=row['failed'], tasks=sorted(row['tasks']),
                            mean_result_chars=round(statistics.mean(row['result_chars'])),
                            median_device_ms=statistics.median(row['device_ms']) if row['device_ms'] else None,
                            errors=sorted(set(row['errors']))[:3], argument_errors=len(row['argument_errors']),
                            argument_examples=sorted(set(row['argument_errors']))[:3])
                 for name, row in sorted(tools.items(), key=lambda item: -item[1]['calls'])}
    schemas = {t['name']: t['chars'] for tool_set in (report.get('design') or {}).get('tool_sets', {}).values()
               for t in tool_set}
    totals = dict(rounds=dict.fromkeys(ROUND_TYPES, 0), input_parts=dict.fromkeys(COST_PARTS, 0))
    for result in results:
        profile = trial_profile(result)
        for key in totals:
            for name, value in profile[key].items():
                totals[key][name] += value
    return dict(tasks=tasks, tools=tool_rows, tool_schemas=schemas, unused_tools=sorted(set(schemas) - set(tools)),
                totals=totals, largest_results=sorted(largest, key=lambda row: -row['chars'])[:LARGEST_RESULTS])
