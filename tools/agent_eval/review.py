#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Render an agent_eval report as Markdown for reading trajectories and attributing failures.

The optional triage YAML maps "<task id>#<trial>" or "<task id>" to {cause, note}; cause is one of CAUSES.
"""
from __future__ import annotations
import argparse
from collections import Counter
import json
from pathlib import Path
import sys

import yaml

from report import verdict

CAUSES = ('agent', 'task', 'grader', 'infra')
UNTRIAGED = 'untriaged'
PREVIEW_CHARS = 800
FENCE = '```'


def load_triage(path: Path | None) -> dict:
    triage = (yaml.safe_load(path.read_text(encoding='utf-8')) or {}) if path else {}
    for key, value in triage.items():
        if not isinstance(value, dict) or value.get('cause') not in CAUSES:
            raise ValueError(f'{path}: {key} needs cause in {CAUSES}')
    return triage


def _block(text: str) -> list[str]:
    text = text if len(text) <= PREVIEW_CHARS else text[:PREVIEW_CHARS] + '...'
    return [f'{FENCE}text', text.replace(FENCE, "'''"), FENCE]


def _quote(text: str) -> list[str]:
    return [f'> {line}' if line else '>' for line in (text or '(empty)').splitlines()]


def _status(ok) -> str:
    return {True: 'ok', False: 'failed'}.get(ok, 'no result')


def render_result(result: dict, triaged: dict | None) -> list[str]:
    device = f' on {result["device"]}' if result.get('device') else ''
    lines = [f'## {result["id"]} #{result["trial"]}{device} {verdict(result)}', '',
             f'- suite: {result["suite"]}, category: {result["category"]}',
             f'- expect: {result["expect"]}']
    if triaged:
        lines.append(f'- triage: **{triaged["cause"]}** {triaged.get("note", "")}')
    lines += [f'- failure: {item}' for item in result['failures']]
    lines += [f'- needs review: {item}' for item in result['review']]
    lines += [f'- cleanup error: {item}' for item in result['cleanup_errors']]
    for step in result['steps']:
        lines += ['', f'### step {step["step"]} ({step["rounds"]} rounds, source {step["source"]})', '',
                  *_quote(step['send']), '']
        multi_agent = len({c.get('agent') for c in step['calls'] if c.get('agent') is not None}) > 1
        for call in step['calls']:
            agent_tag = f', agent {call["agent"]}' if multi_agent and call.get('agent') is not None else ''
            took = f', {call["device_ms"]} ms on device' if call.get('device_ms') is not None else ''
            took += '' if call.get('on_device', True) else ', never reported by the device'
            lines += [f'{call["index"]}. `{call["name"]}` round {call["round"]}{agent_tag}, {_status(call["ok"])}{took}', '',
                      *_block(call['arguments']), *_block(call['result']), '']
        for text in step.get('detached_results', []):
            lines += ['- Detached result:', '', *_block(text), '']
        lines += ['Answer:', '', *_quote(step['answer'])]
        lines += ['', *[f'- LLM {_llm_call(call)}' for call in step.get('llm_calls', [])]]
    lines += [f'- background LLM {_llm_call(call)}' for call in result.get('background_llm_calls', [])]
    return lines + ['']


def _llm_call(call: dict) -> str:
    step_round = call.get('round', call.get('iteration'))  # older reports name it iteration
    where = f'round {step_round}: ' if step_round is not None else f'{call.get("purpose") or "untraced"}: '
    if request_error := call.get('request_error'):
        outcome = f'proxy rejected {request_error} (HTTP {call["request_error_status"]})'
        if call.get('content_length') is not None:
            outcome += f', received {call["received_body_bytes"]}/{call["content_length"]} bytes'
    else:
        outcome = ' '.join(filter(None, [str(call['status']), call['fault'] and f'fault {call["fault"]}', call['error']]))
    return (f'{where}{outcome}, {call["duration_ms"]} ms, {call["input_tokens"]}/{call["output_tokens"]} tokens, '
            f'{len(call["tool_calls"])} tool calls')


def render(report: dict, triage: dict, include_passed: bool) -> str:
    llm = report.get('llm') or {}
    lines = [f'# agent_eval {report["started_at"]}', '',
             f'- label: {report.get("label") or "-"}',
             f'- llm: {llm.get("llm_model")} @ {llm.get("llm_base_url")}',
             f'- judge: {report.get("judge_model") or "-"}, proxy: {report.get("llm_proxy")}',
             *(f'- device {d["name"]}: {d["url"]}, {d["board"] or "unknown board"}, firmware {d["firmware_version"]}'
               for d in report.get('devices', [])),
             f'- aborted: {report.get("aborted") or "no"}', '',
             '| task | suite | pass | rounds | in_tok | needs review |', '| --- | --- | --- | --- | --- | --- |']
    for task_id, row in report['summary']['tasks'].items():
        lines.append(f'| {task_id} | {row["suite"]} | {row["successes"]}/{row["trials"]} | {row["rounds"]} | '
                     f'{row["input_tokens"]} | {row["needs_review"]} |')
    failed = [r for r in report['results'] if r['passed'] is False]
    verdicts = {id(r): triage.get(f'{r["id"]}#{r["trial"]}') or triage.get(r['id']) for r in report['results']}
    causes = Counter((verdicts[id(r)] or {}).get('cause', UNTRIAGED) for r in failed)
    lines += ['', 'Failure causes: ' + (', '.join(f'{k} {v}' for k, v in causes.most_common()) or 'none'), '']
    for result in report['results']:
        if include_passed or result['passed'] is not True or result['review']:
            lines += render_result(result, verdicts[id(result)])
    return '\n'.join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('report', type=Path)
    parser.add_argument('--triage', type=Path, help='YAML with failure causes')
    parser.add_argument('--all', action='store_true', help='Also render passed trials')
    parser.add_argument('-o', '--output', type=Path, help='Markdown path (default: stdout)')
    args = parser.parse_args()
    text = render(json.loads(args.report.read_text(encoding='utf-8')), load_triage(args.triage), args.all)
    if args.output:
        args.output.write_text(text, encoding='utf-8')
    else:
        print(text)
    return 0


if __name__ == '__main__':
    sys.exit(main())
