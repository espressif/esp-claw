# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Aggregate task results into per-task, per-suite and per-category summaries."""
from __future__ import annotations
import math
import statistics

from arguments import UNKNOWN_TOOL

SUMMARY_METRICS = ('rounds', 'tool_calls', 'ttft_ms', 'seconds', 'input_tokens', 'output_tokens', 'cpu_percent',
                   'rssi_dbm', 'context_growth')
# Worst case over the trials rather than the median: peak memory decides whether a board runs out.
PEAK_METRICS = ('internal_peak_used', 'psram_peak_used')
HEALTH_FLAGS = ('crashed', 'timed_out', 'looped')
TAIL_QUANTILE = 0.95
REGRESSION = 'regression'
CAPABILITY = 'capability'
SUITES = (REGRESSION, CAPABILITY)
WILSON_Z = 1.96
# Agresti-Coull adjustment for 95%: add two successes and two failures.
AC_SUCCESSES, AC_TRIALS = 2, 4


def pass_hat_k(successes: int, trials: int, k: int) -> float:
    """Probability that k i.i.d. trials all succeed (tau-bench pass^k)."""
    return math.comb(successes, k) / math.comb(trials, k)


def pass_at_k(successes: int, trials: int, k: int) -> float:
    """Probability that at least one of k trials succeeds (unbiased Codex pass@k)."""
    return 1 - math.comb(trials - successes, k) / math.comb(trials, k)


def quantile(values: list, q: float) -> float | None:
    """Nearest-rank quantile; with few trials the tail is simply the slowest one."""
    values = sorted(v for v in values if v is not None)
    return values[max(math.ceil(q * len(values)) - 1, 0)] if values else None


def _tokens(result: dict) -> int | None:
    metrics = result['metrics']
    if metrics.get('input_tokens') is None:
        return None
    return metrics['input_tokens'] + (metrics.get('output_tokens') or 0)


def tokens_per_success(trials: list[dict]) -> float | None:
    """Tokens of every scored trial, failures included, divided by the successes they bought."""
    scored = [r for r in trials if r['passed'] is not None]
    tokens = [_tokens(r) for r in scored]
    successes = sum(r['passed'] for r in scored)
    return round(sum(tokens) / successes) if successes and None not in tokens else None


def _rate(flags: list[bool]) -> float | None:
    return round(sum(flags) / len(flags), 3) if flags else None


def reliability(results: list[dict]) -> dict:
    """Run-wide health over the trials that ran: crashes, timeouts, loops, recovery and the tool contract."""
    ran = [r for r in results if r['metrics'].get('rounds') is not None]
    errored = [r for r in ran if r['metrics'].get('met_error') and r['passed'] is not None]
    # Arguments are only checked against schemas the proxy saw; older reports lack the observations.
    checked = [c for r in ran for s in r['steps'] if s.get('source') == 'proxy' for c in s['calls'] if 'arg_error' in c]
    bad = sum(bool(c['arg_error']) and c['arg_error'] != UNKNOWN_TOOL for c in checked)
    row = {f'{flag}_rate': _rate([r['metrics'][flag] for r in ran if flag in r['metrics']]) for flag in HEALTH_FLAGS}
    row.update(trials=len(ran), errored_trials=len(errored),
               error_recovery=_rate([r['passed'] for r in errored]),
               argument_accuracy=round(1 - bad / len(checked), 3) if checked else None,
               unknown_tool_calls=sum(c['arg_error'] == UNKNOWN_TOOL for c in checked),
               tokens_per_success=tokens_per_success(results))
    return row


def wilson(successes: int, trials: int) -> list[float]:
    """95% Wilson score interval of a success rate; unlike the normal approximation it stays sane at 0/n and n/n."""
    if not trials:
        return [0.0, 1.0]
    rate, z2 = successes / trials, WILSON_Z ** 2
    center = (rate + z2 / (2 * trials)) / (1 + z2 / trials)
    half = WILSON_Z * math.sqrt(rate * (1 - rate) / trials + z2 / (4 * trials ** 2)) / (1 + z2 / trials)
    return [round(max(center - half, 0.0), 3), round(min(center + half, 1.0), 3)]


def mean_interval(mean: float, rows: list[dict]) -> list[float]:
    """95% interval of the equal-weight mean of task pass rates.

    Each task's variance uses the Agresti-Coull adjusted rate, so tasks at 0/n or n/n still add uncertainty.
    """
    variance = sum((rate := (r['successes'] + AC_SUCCESSES) / (r['trials'] + AC_TRIALS)) * (1 - rate) / r['trials']
                   for r in rows) / len(rows) ** 2
    half = WILSON_Z * math.sqrt(variance)
    return [round(max(mean - half, 0.0), 3), round(min(mean + half, 1.0), 3)]


def verdict(result: dict) -> str:
    return 'UNSCORED' if result['passed'] is None else 'PASS' if result['passed'] else 'FAIL'


def median(values: list) -> float | None:
    values = [v for v in values if v is not None]
    return round(statistics.median(values), 1) if values else None


def _overall(rows: list[dict]) -> dict:
    rows = [r for r in rows if r['trials']]
    if not rows:
        return {}
    # Tasks capped below k trials have no pass^k and stay out of its mean.
    pass_k = [r['pass_k'] for r in rows if r['pass_k'] is not None]
    at_k = [r['pass_at_k'] for r in rows if r.get('pass_at_k') is not None]
    pass_1 = statistics.mean(r['pass_1'] for r in rows)
    return dict(tasks=len(rows), pass_1=round(pass_1, 3), pass_1_ci=mean_interval(pass_1, rows),
                pass_k=round(statistics.mean(pass_k), 3) if pass_k else None, pass_k_tasks=len(pass_k),
                pass_at_k=round(statistics.mean(at_k), 3) if at_k else None)


def summarize(results: list[dict], k: int) -> dict:
    grouped, tasks = {}, {}
    for result in results:
        grouped.setdefault(result['id'], []).append(result)
    for task_id, trials in grouped.items():
        # Unscored trials (undecided hard checks) stay out of pass rates; their cost metrics still count unless
        # nothing ran.
        scored = [r for r in trials if r['passed'] is not None]
        successes, n = sum(r['passed'] for r in scored), len(scored)
        row = dict(suite=trials[0]['suite'], category=trials[0]['category'], trials=n, successes=successes,
                   unscored=len(trials) - n, pass_1=successes / n if n else None,
                   pass_1_ci=wilson(successes, n) if n else None, pass_k=pass_hat_k(successes, n, k) if n >= k else None,
                   pass_at_k=pass_at_k(successes, n, k) if n >= k else None,
                   failed_tools=sum(r['metrics']['failed_tools'] for r in trials),
                   argument_errors=sum(r['metrics'].get('argument_errors', 0) for r in trials),
                   cost_trials=sum(r['metrics'].get('rounds') is not None for r in trials),
                   needs_review=sum(bool(r['review']) for r in trials),
                   seconds_p95=quantile([r['metrics'].get('seconds') for r in trials], TAIL_QUANTILE),
                   tokens_per_success=tokens_per_success(trials))
        row.update({metric: median([r['metrics'].get(metric) for r in trials]) for metric in SUMMARY_METRICS})
        row.update({metric: max((v for r in trials if (v := r['metrics'].get(metric)) is not None), default=None)
                    for metric in PEAK_METRICS})
        tasks[task_id] = row
    categories = {}
    for row in tasks.values():
        categories.setdefault(f'{row["suite"]}/{row["category"]}', []).append(row)
    return dict(k=k, overall=_overall(list(tasks.values())), reliability=reliability(results),
                by_suite={s: _overall([r for r in tasks.values() if r['suite'] == s]) for s in SUITES},
                by_category={name: _overall(rows) for name, rows in categories.items()}, tasks=tasks)


def print_summary(summary: dict, results: list[dict]):
    print(f'\n{"task":32} {"suite":>10} {"pass":>7} {"unsc":>4} {"rounds":>6} {"tools":>5} {"fail":>4} {"ttft_ms":>8} '
          f'{"sec":>6} {"in_tok":>8} {"out_tok":>7} {"cpu%":>5} {"rssi":>4}')
    for task_id, row in summary['tasks'].items():
        print(f'{task_id:32} {row["suite"]:>10} {row["successes"]:>3}/{row["trials"]:<3} {row.get("unscored", 0):>4} '
              f'{row["rounds"]!s:>6} '
              f'{row["tool_calls"]!s:>5} {row["failed_tools"]:>4} {row["ttft_ms"]!s:>8} {row["seconds"]!s:>6} '
              f'{row["input_tokens"]!s:>8} {row["output_tokens"]!s:>7} {row.get("cpu_percent")!s:>5} '
              f'{row.get("rssi_dbm")!s:>4}')
    for result in results:
        for failure in result['failures']:
            print(f'  {result["id"]}#{result["trial"]}: {failure}')
        for item in result['review']:
            print(f'  {result["id"]}#{result["trial"]}: needs review: {item}')
    print()
    for name in ('overall', *SUITES):
        row = summary['overall'] if name == 'overall' else summary['by_suite'][name]
        print(f'{name}: {row.get("tasks", 0)} tasks, pass^1={row.get("pass_1")} (95% CI {row.get("pass_1_ci")}), '
              f'pass^{summary["k"]}={row.get("pass_k")} pass@{summary["k"]}={row.get("pass_at_k")} '
              f'over {row.get("pass_k_tasks", 0)} tasks')
    health = summary.get('reliability') or {}
    print(f'reliability over {health.get("trials", 0)} trials: crash={health.get("crashed_rate")} '
          f'timeout={health.get("timed_out_rate")} loop={health.get("looped_rate")} '
          f'error recovery={health.get("error_recovery")} of {health.get("errored_trials", 0)}, '
          f'argument accuracy={health.get("argument_accuracy")}, unknown tools={health.get("unknown_tool_calls", 0)}, '
          f'tokens per success={health.get("tokens_per_success")}')
