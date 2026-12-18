#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Compare two agent_eval reports.

Only statistically significant drops of the regression suite gate; smaller changes are notices, capability-suite
changes are informational, and changed system prompts or tool schemas are listed so results can be tied to them.
"""
from __future__ import annotations
import argparse
import json
import math
from pathlib import Path
import statistics
import sys

from report import CAPABILITY

ALPHA = 0.05  # one-sided significance level of the per-task drop
# Two-sided 95% Student t critical values by degrees of freedom.
T_975 = {4: 2.776, 5: 2.571, 6: 2.447, 7: 2.365, 8: 2.306, 9: 2.262, 10: 2.228, 12: 2.179, 15: 2.131, 20: 2.086,
         30: 2.042, 60: 2.000, 120: 1.980}
PASS_DROP = 0.10  # smaller pass^1 drops are not even listed as notices
GROWTH = 0.20
# A metric grows only when it grows by GROWTH and by at least this absolute amount.
GROWTH_FLOOR = dict(rounds=1, tool_calls=1, seconds=2, ttft_ms=500, input_tokens=2000, output_tokens=500)
# Medians of fewer trials are too noisy to gate on.
MIN_METRIC_TRIALS = 3
# The suite-level test estimates its spread from the per-task changes, which needs a few tasks.
MIN_SUITE_TASKS = 5
# Reports are only comparable when these header fields match; the label (firmware version) may differ.
SAME_HEADER = ('llm', 'judge_model', 'llm_proxy')
REPORT_FILE = 'report.json'


def load_report(path: Path) -> dict:
    """A report.json, or a run directory containing one."""
    return json.loads((path / REPORT_FILE if path.is_dir() else path).read_text(encoding='utf-8'))


def mismatches(baseline: dict, current: dict) -> list[str]:
    return [f'{key} differs: {baseline.get(key)} -> {current.get(key)}'
            for key in SAME_HEADER if baseline.get(key) != current.get(key)]


def drop_p_value(old_successes: int, old_trials: int, successes: int, trials: int) -> float:
    """One-sided Fisher exact test: probability of this few current successes if both runs share one rate."""
    total = old_successes + successes
    population = old_trials + trials
    return sum(math.comb(total, k) * math.comb(population - total, trials - k)
               for k in range(max(0, trials - (population - total)), successes + 1)) / math.comb(population, trials)


def paired_drop(differences: list[float]) -> tuple[float, float]:
    """Mean per-task pass^1 change and the upper end of its 95% Student t interval, clustered by task."""
    mean = statistics.mean(differences)
    # The largest tabulated df not above the actual one keeps the interval conservative.
    t_value = T_975[max(df for df in T_975 if df <= len(differences) - 1)]
    return mean, mean + t_value * statistics.stdev(differences) / math.sqrt(len(differences))


def design_changes(baseline: dict, current: dict) -> list[str]:
    """System prompt and tool schema differences between the runs, from the report headers."""
    old, new = baseline.get('design') or {}, current.get('design') or {}
    changes = []
    old_prompts, new_prompts = old.get('prompts', {}), new.get('prompts', {})
    if old_prompts and new_prompts and set(old_prompts) != set(new_prompts):
        changes.append(f'system prompt: {sorted(old_prompts.items())} -> {sorted(new_prompts.items())} (id: chars)')
    old_tools = {t['name']: t for tools in old.get('tool_sets', {}).values() for t in tools}
    new_tools = {t['name']: t for tools in new.get('tool_sets', {}).values() for t in tools}
    if old_tools and new_tools:
        changes += [f'tool added: {name}' for name in sorted(set(new_tools) - set(old_tools))]
        changes += [f'tool removed: {name}' for name in sorted(set(old_tools) - set(new_tools))]
        changes += [f'tool schema changed: {name} ({old_tools[name]["chars"]} -> {new_tools[name]["chars"]} chars)'
                    for name in sorted(set(old_tools) & set(new_tools)) if old_tools[name]['id'] != new_tools[name]['id']]
    # Captured prompts without a catalog mean no skills; a report from before catalogs existed lacks the field.
    known = all(design.get('prompts') and 'skill_catalogs' in design for design in (old, new))
    old_catalogs, new_catalogs = old.get('skill_catalogs', {}), new.get('skill_catalogs', {})
    if known and set(old_catalogs) != set(new_catalogs):
        old_skills = {s for skills in old_catalogs.values() for s in skills}
        new_skills = {s for skills in new_catalogs.values() for s in skills}
        changes.append(f'skill catalog: {sorted(old_catalogs)} -> {sorted(new_catalogs)} (ids, see skills/<id>.txt)')
        changes += [f'skill added: {name}' for name in sorted(new_skills - old_skills)]
        changes += [f'skill removed: {name}' for name in sorted(old_skills - new_skills)]
    return changes


def compare(baseline: dict, current: dict) -> dict:
    """regressions (gate), notices, capability_changes and design_changes over the tasks both reports ran.

    Mismatched configuration or suite membership makes the differences meaningless, so only that is reported.
    """
    base_tasks, tasks = baseline['summary']['tasks'], current['summary']['tasks']
    shared = {task_id: row for task_id, row in tasks.items() if task_id in base_tasks}
    mismatch = mismatches(baseline, current)
    moved = [task_id for task_id, row in shared.items() if row.get('suite') != base_tasks[task_id].get('suite')]
    if moved:
        mismatch.append(f'suite changed for {", ".join(moved)}')
    result = dict(regressions=[], notices=[], capability_changes=[], design_changes=design_changes(baseline, current))
    if mismatch:
        result['regressions'] = [f'baseline not comparable: {m}' for m in mismatch]
        return result

    def report(row: dict, significant: bool, text: str):
        if row.get('suite') == CAPABILITY:
            result['capability_changes'].append(text)
        else:
            result['regressions' if significant else 'notices'].append(text)

    suites = {}
    for task_id, row in shared.items():
        old = base_tasks[task_id]
        comparable = old['trials'] and row['trials']
        if comparable:
            suites.setdefault(row.get('suite'), []).append(row['pass_1'] - old['pass_1'])
        if comparable and old['pass_1'] - row['pass_1'] > PASS_DROP:
            p_value = drop_p_value(old['successes'], old['trials'], row['successes'], row['trials'])
            report(row, p_value < ALPHA, f'{task_id}: pass^1 {old["successes"]}/{old["trials"]} -> '
                                         f'{row["successes"]}/{row["trials"]} (p={p_value:.3f})')
        enough = min(old.get('cost_trials', old['trials']), row.get('cost_trials', row['trials'])) >= MIN_METRIC_TRIALS
        for metric, floor in GROWTH_FLOOR.items():
            before, after = old.get(metric), row.get(metric)
            if before is not None and after is not None and after - before >= floor and after > before * (1 + GROWTH):
                report(row, enough, f'{task_id}: median {metric} {before} -> {after}'
                                    + ('' if enough else f' (under {MIN_METRIC_TRIALS} trials)'))
    for suite, differences in suites.items():
        if len(differences) < MIN_SUITE_TASKS:
            continue
        mean, upper = paired_drop(differences)
        if upper < 0:
            text = f'suite {suite}: mean pass^1 change {mean:+.3f}, 95% CI upper bound {upper:+.3f}'
            (result['capability_changes'] if suite == CAPABILITY else result['regressions']).append(text)
    return result


def print_comparison(result: dict):
    for key in ('regressions', 'notices', 'capability_changes', 'design_changes'):
        print(f'{key}:\n  ' + ('\n  '.join(result[key]) or 'none'))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline', type=Path, help='report.json or run directory')
    parser.add_argument('current', type=Path, help='report.json or run directory')
    args = parser.parse_args()
    result = compare(load_report(args.baseline), load_report(args.current))
    print_comparison(result)
    return 1 if result['regressions'] else 0


if __name__ == '__main__':
    sys.exit(main())
