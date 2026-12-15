#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Render a run directory for human review: index.html with charts and diagnostics, review.md with trajectories.

run.py calls this after every run; run it by hand to re-render an older report or to apply a triage file.
"""
from __future__ import annotations
import argparse
import base64
import html
import io
import json
from pathlib import Path
import sys

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt  # noqa: E402

from diagnose import COST_PARTS, ROUND_TYPES, attempt_succeeded, diagnose, step_rounds  # noqa: E402
from report import summarize, verdict  # noqa: E402
import review  # noqa: E402

ROUND_COLORS = dict(tool='#2a9d8f', answer='#8ab17d', failed='#e76f51', unknown='#dddddd')
PART_COLORS = dict(system='#264653', tool_schemas='#2a9d8f', tool_results='#f4a261', conversation='#8ab17d',
                   unknown='#dddddd', background='#9d9d9d')
SUITE_COLORS = dict(regression='#2a9d8f', capability='#e9c46a')
UNUSED_COLOR = '#c8c8c8'
FIG_WIDTH = 10
ROW_INCH = 0.32
MIN_HEIGHT = 2.0
DPI = 110
MS_PER_S = 1000
KIB = 1024
REVIEW_FILE = 'review.md'
INDEX_FILE = 'index.html'
STYLE = """body{font-family:sans-serif;max-width:1200px;margin:2em auto;padding:0 1em;color:#222}
table{border-collapse:collapse;margin:.5em 0 1.5em}td,th{border:1px solid #ccc;padding:3px 8px;text-align:left;
vertical-align:top;font-size:13px}th{background:#f2f2f2}.fail{color:#c0392b;font-weight:bold}.pass{color:#1e8449}.unscored{color:#7f8c8d}
img{max-width:100%}details{margin:.4em 0}summary{cursor:pointer}code,pre{font-size:12px}pre{white-space:pre-wrap}"""


def _png(fig) -> str:
    buffer = io.BytesIO()
    fig.savefig(buffer, format='png', dpi=DPI, bbox_inches='tight')
    plt.close(fig)
    return f'<img src="data:image/png;base64,{base64.b64encode(buffer.getvalue()).decode()}">'


def _figure(rows: int):
    return plt.subplots(figsize=(FIG_WIDTH, max(MIN_HEIGHT, ROW_INCH * rows + 1)))


def chart_pass(summary: dict) -> str:
    names = [n for n, row in summary['tasks'].items() if row['trials']][::-1]
    rows = [summary['tasks'][n] for n in names]
    fig, ax = _figure(len(names))
    rates = [r['pass_1'] for r in rows]
    errors = [[r['pass_1'] - r['pass_1_ci'][0] for r in rows], [r['pass_1_ci'][1] - r['pass_1'] for r in rows]]
    ax.barh(names, rates, xerr=errors, capsize=3, color=[SUITE_COLORS.get(r['suite'], UNUSED_COLOR) for r in rows])
    ax.set_xlim(0, 1.05)
    ax.set_xlabel('pass^1 with 95% Wilson interval (green: regression, yellow: capability)')
    return _png(fig)


def chart_stacked(labels: list[str], series: dict[str, list[float]], colors: dict, xlabel: str) -> str:
    fig, ax = _figure(len(labels))
    left = [0.0] * len(labels)
    for name, values in ((n, v) for n, v in series.items() if any(v)):
        ax.barh(labels, values, left=left, color=colors[name], label=name)
        left = [a + b for a, b in zip(left, values)]
    ax.set_xlabel(xlabel)
    if ax.get_legend_handles_labels()[0]:
        ax.legend(loc='upper left', bbox_to_anchor=(1.0, 1.0), fontsize=8)
    return _png(fig)


def chart_heatmap(diagnostics: dict) -> str:
    tasks = list(diagnostics['tasks'])
    tools = list(diagnostics['tools'])
    if not tools:
        return '<p>没有工具调用。</p>'
    matrix = [[diagnostics['tasks'][t]['tool_calls'].get(tool, 0) for tool in tools] for t in tasks]
    fig, ax = plt.subplots(figsize=(max(FIG_WIDTH, 0.6 * len(tools) + 3), max(MIN_HEIGHT, ROW_INCH * len(tasks) + 2)))
    ax.imshow(matrix, cmap='Blues', aspect='auto')
    ax.set_xticks(range(len(tools)), tools, rotation=45, ha='right')
    ax.set_yticks(range(len(tasks)), tasks)
    for y, row in enumerate(matrix):
        for x, value in enumerate(row):
            if value:
                ax.text(x, y, f'{value:g}', ha='center', va='center', fontsize=8)
    ax.set_title('tool calls per trial')
    return _png(fig)


def chart_schemas(diagnostics: dict) -> str:
    schemas = diagnostics['tool_schemas']
    if not schemas:
        return '<p>报告没有工具 schema 信息。</p>'
    names = sorted(schemas, key=schemas.get)
    fig, ax = _figure(len(names))
    unused = set(diagnostics['unused_tools'])
    ax.barh(names, [schemas[n] for n in names],
            color=[UNUSED_COLOR if n in unused else PART_COLORS['tool_schemas'] for n in names])
    ax.set_xlabel('schema size in characters (grey: never called in this run)')
    return _png(fig)


def chart_timeline(result: dict) -> str:
    """LLM attempts of one trial on the host clock; the gaps between rounds are tool runs and device work."""
    bars = [(f's{step["step"]} r{row["round"]}', attempt, row) for step in result['steps'] for row in step_rounds(step)
            for attempt in row['attempts'] if attempt.get('started') is not None]
    if not bars:
        return ''
    origin = min(attempt['started'] for _, attempt, _ in bars)
    labels = list(dict.fromkeys(label for label, _, _ in bars))
    fig, ax = _figure(len(labels))
    for label, attempt, row in bars:
        failed = not attempt_succeeded(attempt)
        start, width = attempt['started'] - origin, (attempt.get('duration_ms') or 0) / MS_PER_S
        ax.barh(label, width, left=start, color=ROUND_COLORS['failed' if failed else row['type']])
        reason = attempt.get('request_error') or attempt.get('fault') or ', '.join(row['tools'])
        ax.text(start + width, label, ' ' + reason, va='center', fontsize=7)
    ax.invert_yaxis()
    ax.set_xlabel('seconds since the first LLM request (bars: LLM requests, gaps: tools and device)')
    return _png(fig)


def _table(headers: list[str], rows: list[list]) -> str:
    head = ''.join(f'<th>{html.escape(h)}</th>' for h in headers)
    body = ''.join('<tr>' + ''.join(f'<td>{cell}</td>' for cell in row) + '</tr>' for row in rows)
    return f'<table><tr>{head}</tr>{body}</table>'


def _e(value) -> str:
    return html.escape('' if value is None else str(value))


def _kib(value) -> str:
    return '' if value is None else f'{value / KIB:.0f}'


def _header(report: dict) -> str:
    llm = report.get('llm') or {}
    design = report.get('design') or {}
    items = [f'开始时间：{_e(report["started_at"])}', f'说明：{_e(report.get("label") or "-")}',
             f'LLM：{_e(llm.get("llm_model"))} @ {_e(llm.get("llm_base_url"))}',
             f'评审模型：{_e(report.get("judge_model") or "-")}，代理：{_e(report.get("llm_proxy"))}',
             *(f'设备 {_e(d["name"])}：{_e(d["url"])}，{_e(d["board"])}，固件 {_e(d["firmware_version"])}'
               for d in report.get('devices', [])),
             'system prompt：' + (', '.join(f'<a href="prompts/{_e(i)}.txt">{_e(i)}</a>（{c} 字符）'
                                            for i, c in design.get('prompts', {}).items()) or '-'),
             '工具 schema：' + (', '.join(f'<a href="tools/{_e(i)}.json">{_e(i)}</a>（{len(t)} 个工具，'
                                        f'{sum(x["chars"] for x in t)} 字符）'
                                        for i, t in design.get('tool_sets', {}).items()) or '-'),
             '技能目录：' + (', '.join(f'<a href="skills/{_e(i)}.txt">{_e(i)}</a>（{len(s)} 个技能）'
                                   for i, s in design.get('skill_catalogs', {}).items()) or '-'),
             *(f'内存漂移 {_e(name)}（运行结束减开始，KiB）：' + (', '.join(
                 f'{_e(k)} {v / KIB:+.1f}' for k, v in drift.items()) if drift is not None else '设备重启或离线')
               for name, drift in (report.get('memory_drift') or {}).items()),
             f'中止：{_e(report.get("aborted") or "无")}', f'逐条轨迹：<a href="{REVIEW_FILE}">{REVIEW_FILE}</a>']
    return '<ul>' + ''.join(f'<li>{item}</li>' for item in items) + '</ul>'


def _summary(report: dict) -> str:
    summary = report['summary']
    k = summary['k']
    suites = [[_e(name), row.get('tasks'), row.get('pass_1'), _e(row.get('pass_1_ci')), row.get('pass_k'),
               _e(row.get('pass_at_k'))]
              for name, row in [('overall', summary['overall']), *summary['by_suite'].items()] if row]
    tasks = []
    for task_id, row in summary['tasks'].items():
        css = 'unscored' if not row['trials'] else 'pass' if row['successes'] == row['trials'] else 'fail'
        unscored = f' +{row["unscored"]} 未评分' if row.get('unscored') else ''
        tasks.append([_e(task_id), _e(row['suite']),
                      f'<span class="{css}">{row["successes"]}/{row["trials"]}{unscored}</span>',
                      _e(row.get('pass_1_ci')), row['rounds'], row['tool_calls'], row['failed_tools'],
                      _e(row.get('argument_errors')), row['input_tokens'], _e(row.get('tokens_per_success')),
                      row['seconds'], _e(row.get('seconds_p95')), _kib(row.get('internal_peak_used')),
                      _kib(row.get('psram_peak_used')), _e(row.get('context_growth')), _e(row.get('cpu_percent')),
                      _e(row.get('rssi_dbm'))])
    health = summary.get('reliability') or {}
    reliability = [[_e(health.get('trials')), _e(health.get('crashed_rate')), _e(health.get('timed_out_rate')),
                    _e(health.get('looped_rate')),
                    f'{_e(health.get("error_recovery"))}（{_e(health.get("errored_trials"))} 个出错 trial）',
                    _e(health.get('argument_accuracy')), _e(health.get('unknown_tool_calls')),
                    _e(health.get('tokens_per_success'))]]
    return (_table(['范围', '任务数', 'pass^1', '95% 区间', f'pass^{k}', f'pass@{k}'], suites)
            + _table(['运行 trial', '崩溃率', '超时率', '循环率', '错误恢复率', '参数正确率', '调用不存在的工具',
                      '每次成功 token'], reliability)
            + _table(['任务', '套件', '通过', '95% 区间', '轮次中位数', '工具调用', '失败工具', '参数错误', '输入 token',
                      '每次成功 token', '耗时 P50 s', '耗时 P95 s', '内部 RAM 峰值 KiB', 'PSRAM 峰值 KiB',
                      '每轮上下文增长 token', 'CPU %', 'RSSI dBm'],
                     tasks))


def _comparison(report: dict) -> str:
    if 'regressions' not in report:
        return ''
    names = dict(regressions='回归（影响退出码）', notices='提示（不显著或样本不足）', capability_changes='能力集变化',
                 design_changes='提示词与工具变化')
    return '<h2>与基线对比</h2>' + ''.join(
        f'<h3>{title}</h3><ul>' + (''.join(f'<li>{_e(item)}</li>' for item in report.get(key, [])) or '<li>无</li>')
        + '</ul>' for key, title in names.items())


def _diagnostic_tables(diagnostics: dict) -> str:
    tools = [[_e(name), row['calls'], row['failed'], row['argument_errors'], row['mean_result_chars'],
              _e(row['median_device_ms']), diagnostics['tool_schemas'].get(name, '-'), _e(', '.join(row['tasks'])),
              '<br>'.join(_e(e) for e in row['errors'] + row['argument_examples'])]
             for name, row in diagnostics['tools'].items()]
    largest = [[_e(r['task']), r['trial'], r['step'], _e(r['tool']), r['chars'], f'<code>{_e(r["preview"])}</code>']
               for r in diagnostics['largest_results']]
    return ('<h3>工具</h3>' + _table(['工具', '调用', '失败', '参数错误', '结果平均字符', '设备耗时中位数 ms',
                                     'schema 字符', '任务', '失败与参数错误示例'], tools)
            + '<h3>本次未调用的工具</h3><p>' + (_e(', '.join(diagnostics['unused_tools'])) or '无') + '</p>'
            + '<h3>最大的工具结果</h3>' + _table(['任务', 'trial', 'step', '工具', '字符', '开头'], largest))


def _trial(result: dict) -> str:
    rows = []
    for step in result['steps']:
        for row in step_rounds(step):
            attempts = ', '.join(_e(a.get('request_error') or a.get('fault') or a.get('status')) for a in row['attempts'])
            duration = sum(a.get('duration_ms') or 0 for a in row['attempts'])
            rows.append([step['step'], row['round'], _e(row['type']), _e(', '.join(row['tools'])), attempts,
                         row['input_tokens'], round(duration)])
    css = verdict(result).lower()
    metrics = result['metrics']
    failures = ''.join(f'<li class="fail">{_e(f)}</li>' for f in result['failures'])
    reviews = ''.join(f'<li>待复核：{_e(f)}</li>' for f in result['review'])
    title = (f'{_e(result["id"])} #{result["trial"]} <span class="{css}">{verdict(result)}</span>'
             f' soft={result["soft_score"]} 轮次={metrics["rounds"]} 输入 token={metrics.get("input_tokens")} '
             f'耗时={metrics["seconds"]}s'
             + (f' CPU={metrics["cpu_percent"]}%' if metrics.get('cpu_percent') is not None else ''))
    return (f'<details><summary>{title}</summary><p>{_e(result["expect"])}</p><ul>{failures}{reviews}</ul>'
            f'{chart_timeline(result)}'
            + _table(['step', '轮次', '类型', '工具', '请求结果', '输入 token', 'LLM 耗时 ms'], rows) + '</details>')


def render_html(report: dict, diagnostics: dict) -> str:
    tasks = list(diagnostics['tasks'])[::-1]
    rounds = {t: [diagnostics['tasks'][n]['rounds'].get(t, 0) for n in tasks] for t in ROUND_TYPES}
    parts = {p: [diagnostics['tasks'][n]['input_parts'].get(p, 0) for n in tasks] for p in COST_PARTS}
    totals = diagnostics['totals']
    all_rounds = sum(totals['rounds'].values()) or 1
    all_tokens = sum(totals['input_parts'].values()) or 1
    shares = ('全部 trial 合计：' + '，'.join(f'{t} 轮次 {totals["rounds"][t] / all_rounds:.0%}' for t in ROUND_TYPES)
              + '；输入 token ' + '，'.join(f'{p} {totals["input_parts"][p] / all_tokens:.0%}' for p in COST_PARTS))
    return (f'<!DOCTYPE html><html><head><meta charset="utf-8"><title>agent_eval {_e(report["started_at"])}</title>'
            f'<style>{STYLE}</style></head><body><h1>agent_eval {_e(report["started_at"])}</h1>{_header(report)}'
            f'<h2>结果</h2>{_summary(report)}{chart_pass(report["summary"])}{_comparison(report)}'
            f'<h2>轮次和 token 花在哪里</h2><p>{_e(shares)}</p>'
            + chart_stacked(tasks, rounds, ROUND_COLORS, 'mean rounds per trial by type')
            + chart_stacked(tasks, parts, PART_COLORS, 'mean input tokens per trial, split by request characters')
            + f'<h2>工具</h2>{chart_heatmap(diagnostics)}{chart_schemas(diagnostics)}'
            + _diagnostic_tables(diagnostics)
            + '<h2>每个 trial</h2>' + ''.join(_trial(r) for r in report['results']) + '</body></html>')


def render_run(report_path: Path, triage: dict | None = None):
    """Write index.html and review.md next to report.json."""
    report = json.loads(report_path.read_text(encoding='utf-8'))
    # Both are pure functions of the results, so older reports render with the current definitions.
    report['summary'] = summarize(report['results'], report['summary']['k'])
    diagnostics = diagnose(report)
    out = report_path.parent
    (out / INDEX_FILE).write_text(render_html(report, diagnostics), encoding='utf-8')
    (out / REVIEW_FILE).write_text(review.render(report, triage or {}, True), encoding='utf-8')


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('report', type=Path, help='report.json of a run directory')
    parser.add_argument('--triage', type=Path, help='YAML with failure causes, see review.py')
    args = parser.parse_args()
    render_run(args.report, review.load_triage(args.triage))
    print(f'wrote {args.report.parent / INDEX_FILE} and {args.report.parent / REVIEW_FILE}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
