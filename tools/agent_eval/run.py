#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Run agent evaluation tasks against one or more edge_agent devices and write a JSON report."""
from __future__ import annotations
import argparse
from concurrent.futures import Future, ThreadPoolExecutor
from contextlib import ExitStack
from dataclasses import dataclass, field
from datetime import datetime, timezone
import json
from pathlib import Path
import secrets
import sys
import threading
import time

from websockets.exceptions import WebSocketException
import yaml

import checks
from compare import REPORT_FILE, compare, load_report, print_comparison
from device import DeviceError, EdgeAgent, MemorySampler
from diagnose import diagnose
from judge import (API_KEY_ENV as JUDGE_KEY_ENV, DEFAULT_BASE_URL as JUDGE_BASE_URL, Judge, catalog_skills,
                   skill_catalog)
from proxy import DesignStore, routed_through_proxy, validate_faults
from render import INDEX_FILE, render_run
from report import REGRESSION, SUITES, print_summary, summarize, verdict
from serial_log import DEFAULT_BAUD, SerialLogger
import state
from trajectory import StepTrajectory, from_calls, from_stream, step_turns
import trial_metrics

ROOT = Path(__file__).resolve().parent
STEP_TIMEOUT_S = 180
READY_TIMEOUT_S = 90
CALL_SETTLE_S = 5
BURST_INTERVAL_S = 0.5
BURST_STATUS_MAX_MS = 3000
DEFAULT_ON_INPUT = '拒绝'
DEFAULT_PROXY_PORT = 8787
REBOOT_ENDINGS = ('turn.cancelled', 'disconnected')
TASK_KEYS = {'id', 'suite', 'category', 'source', 'description', 'expect', 'trials', 'board', 'steps', 'state',
             'cleanup', 'faults', 'setup', 'pages', 'reference', 'budget', 'vars'}
# Reference costs are soft checks: the best a baseline run achieved, so exceeding one flags an efficiency loss.
REFERENCE_METRICS = ('rounds', 'input_tokens', 'seconds')
# Budgets are hard limits well above normal runs; exceeding one means a runaway loop, not an efficiency loss.
BUDGET_METRICS = ('rounds', 'tool_calls', 'llm_requests')
RUN_COSTS = ('rounds', 'tool_calls', 'seconds', 'input_tokens', 'output_tokens', 'internal_peak_used',
             'psram_peak_used', 'context_growth')
MEMORY_SAMPLE_S = 1.0
TOKEN_BYTES = 4  # per-trial random token for task pages, so an answer cannot quote it without fetching the page
CLEANUP_KEYS = {'send'}
STEP_KEYS = {'send', 'burst', 'new_session', 'timeout_s', 'on_input', 'allow_error', 'expect_reboot', 'answer', 'judge',
             'state'}
MEMORY_KEYS = ('internal_free', 'internal_min_free', 'internal_largest_block', 'psram_free')
# Shards are only comparable when every device runs the same firmware against the same LLM.
SAME_ON_EVERY_DEVICE = ('firmware_version', 'llm')
DEVICE_ERRORS = (DeviceError, OSError, TimeoutError, WebSocketException)


def check_setup(file: Path, task_id: str, item: dict):
    """Validate one setup item; a files `from` directory is resolved against the task file here."""
    if 'files' in item:
        value = item['files']
        if not isinstance(value, dict) or not set(value) <= state.FILES_KEYS or 'dir' not in value or not (
                {'names', 'contents', 'from'} & set(value)):
            raise ValueError(f'{file}: task {task_id}: files takes dir and any of names, contents, from')
        if 'from' in value:
            source = (file.parent / value['from']).resolve()
            if not source.is_dir():
                raise ValueError(f'{file}: task {task_id}: files from {value["from"]} is not a directory')
            value['from'] = str(source)
    if 'rule' in item and not (isinstance(item['rule'], dict) and item['rule'].get('id')):
        raise ValueError(f'{file}: task {task_id}: rule must be a router rule with an id')


def check_templates(file: Path, task: dict):
    """Reject placeholders a trial cannot fill; status fields depend on the firmware and are checked at run time."""
    known = {'var': set(task.get('vars', {})), 'page': set(task.get('pages', {}))}
    # Pages are rendered before their own URLs exist.
    scopes = ((task.get('pages', {}), {'status', 'token', 'var'}),
              ({k: v for k, v in task.items() if k != 'pages'}, {'status', 'token', 'var', 'page'}))
    for value, roots in scopes:
        for name in checks.template_names(value):
            root, _, rest = name.partition('.')
            if root not in roots or (root == 'token') != (not rest) or (root in known and rest not in known[root]):
                raise ValueError(f'{file}: task {task["id"]}: unknown placeholder ${{{name}}}')


def load_tasks(paths: list[Path]) -> list[dict]:
    files = sorted(p for path in paths for p in ([path] if path.is_file() else path.glob('*.yaml')))
    tasks, seen = [], set()
    for file in files:
        for task in yaml.safe_load(file.read_text(encoding='utf-8')) or []:
            steps = task.get('steps') or []
            unknown = (set(task) - TASK_KEYS) | {k for step in steps for k in step} - STEP_KEYS
            single_action = all(('send' in step) != ('burst' in step) for step in steps)
            if unknown or not single_action or not task.get('id') or not steps:
                raise ValueError(f'{file}: invalid task {task.get("id")}: unknown keys {unknown} or a step '
                                 'without exactly one of send/burst')
            if task.get('suite') not in SUITES or not task.get('expect'):
                raise ValueError(f'{file}: task {task["id"]} needs suite ({"/".join(SUITES)}) and expect')
            bursts = [step['burst'] for step in steps if 'burst' in step]
            if any(a in b for burst in bursts for i, a in enumerate(burst) for j, b in enumerate(burst) if i != j):
                raise ValueError(f'{file}: task {task["id"]}: burst messages must not contain one another, '
                                 'so delivery of each can be checked')
            if 'trials' in task and not (type(task['trials']) is int and task['trials'] >= 1):
                raise ValueError(f'{file}: task {task["id"]}: trials must be a positive integer')
            if 'board' in task and not (isinstance(task['board'], str) and task['board']):
                raise ValueError(f'{file}: task {task["id"]}: board must be a board name')
            if any(not isinstance(item, dict) or set(item) != CLEANUP_KEYS for item in task.get('cleanup', [])):
                raise ValueError(f'{file}: task {task["id"]}: cleanup items only take send')
            specs = [*task.get('state', []), *(s for step in steps for s in step.get('state', []))]
            if any(not isinstance(spec, dict) or len(set(spec) - {state.SOFT_KEY}) != 1
                   or not set(spec) - {state.SOFT_KEY} <= state.STATE_KINDS for spec in specs):
                raise ValueError(f'{file}: task {task["id"]}: each state check takes one of {sorted(state.STATE_KINDS)}')
            if any(not isinstance(item, dict) or len(item) != 1 or not set(item) <= state.SETUP_KINDS
                   for item in task.get('setup', [])):
                raise ValueError(f'{file}: task {task["id"]}: each setup item takes one of {sorted(state.SETUP_KINDS)}')
            for item in task.get('setup', []):
                check_setup(file, task['id'], item)
            for spec in specs:
                if 'file_content' in spec:
                    try:
                        checks.validate_content_spec(spec['file_content'])
                    except ValueError as err:
                        raise ValueError(f'{file}: task {task["id"]}: {err}') from err
            for key, metrics in (('reference', REFERENCE_METRICS), ('budget', BUDGET_METRICS)):
                limits = task.get(key, {})
                if not set(limits) <= set(metrics) or any(
                        not isinstance(v, (int, float)) or v <= 0 for v in limits.values()):
                    raise ValueError(f'{file}: task {task["id"]}: {key} takes positive {metrics}')
            if any(not isinstance(choices, list) or not choices or any(isinstance(c, (dict, list)) for c in choices)
                   for choices in task.get('vars', {}).values()):
                raise ValueError(f'{file}: task {task["id"]}: vars map names to non-empty lists of values')
            if any(not isinstance(v, str) for v in task.get('pages', {}).values()):
                raise ValueError(f'{file}: task {task["id"]}: pages map names to page text')
            if any(not set(step.get('answer', {})) <= checks.ANSWER_KEYS for step in steps):
                raise ValueError(f'{file}: task {task["id"]}: answer checks take {sorted(checks.ANSWER_KEYS)}')
            if task['id'] in seen:
                raise ValueError(f'{file}: duplicate task id {task["id"]}')
            validate_faults(task.get('faults', []))
            check_templates(file, task)
            seen.add(task['id'])
            tasks.append(task)
    return tasks


@dataclass
class Conversation:
    """Session bookkeeping of one task; every created session is deleted at the end."""
    session: str | None = None
    sessions: list[str] = field(default_factory=list)
    history: list[tuple[str, StepTrajectory]] = field(default_factory=list)
    judgments: list[Future] = field(default_factory=list)
    claimed_calls: set[int] = field(default_factory=set)  # proxy calls already attributed to a step

    def open(self, device: EdgeAgent, fresh: bool):
        if self.session is None or fresh:
            self.session, self.history = device.create_session(), []
            self.sessions.append(self.session)


def step_trajectory(proxy, conversation: Conversation, live, number: int, first_index: int) -> StepTrajectory:
    if proxy:
        calls = proxy.settled_calls(time.time(), CALL_SETTLE_S)
        turns = step_turns(live.events)
        # After a stream gap or disconnect the step's later turns are missing from the events; take its whole session.
        sessions = {live.session_id} if live.stream_gap or live.ended == 'disconnected' else set()
        matched = [i for i, c in enumerate(calls) if c.done and c.turn and i not in conversation.claimed_calls
                   and (c.turn in turns or c.turn[0] in sessions)]
        if matched:
            conversation.claimed_calls.update(matched)
            return from_calls([calls[i] for i in matched], live.events, number, first_index)
        print(f'    warning: no traced LLM call for step {number}; rebuilt from the event stream', flush=True)
    return from_stream(live.events, number, first_index)


def run_step(device: EdgeAgent, judge: Judge | None, proxy, conversation: Conversation, step: dict, number: int,
             first_index: int, context: dict, before: dict) -> tuple[StepTrajectory, dict, list[checks.Check], float]:
    conversation.open(device, bool(step.get('new_session')))
    timeout_s = step.get('timeout_s', STEP_TIMEOUT_S)
    results = []
    if 'burst' in step:
        live = device.burst(conversation.session, step['burst'], BURST_INTERVAL_S, timeout_s)
        status_max = max(live.status_ms, default=0)
        results.append(checks.Check('run', f'step {number}: burst settled', live.ended == 'quiet', True,
                                    str(live.ended)))
        results.append(checks.Check('run', f'step {number}: every burst message accepted', not live.rejected, True,
                                    '; '.join(live.rejected)))
        results.append(checks.Check('run', f'step {number}: status responsive <= {BURST_STATUS_MAX_MS} ms',
                                    status_max <= BURST_STATUS_MAX_MS and not live.status_errors, True,
                                    f'max {status_max:.0f} ms, errors {live.status_errors}'))
        # Compaction may drop old messages from the history, so the LLM requests also count as delivery.
        seen = [m.get('text', '') for m in device.messages(conversation.session) if m.get('role') == 'user']
        if proxy:
            seen += [text for call in proxy.settled_calls(time.time(), CALL_SETTLE_S) for text in call.user_texts]
        missing = [text for text in live.sent if not any(text in s for s in seen)]
        results.append(checks.Check('run', f'step {number}: every accepted message reached the agent', not missing,
                                    True, f'missing {missing}' if missing else ''))
    else:
        live = device.send_turn(conversation.session, checks.render(step['send'], context), timeout_s,
                                step.get('on_input', DEFAULT_ON_INPUT))
        # A restart the user asked for cancels the turn or cuts the stream while services shut down.
        ended = live.ended == 'turn.ended' or (bool(step.get('expect_reboot')) and live.ended in REBOOT_ENDINGS)
        results.append(checks.Check('run', f'step {number}: turn ended', ended, True,
                                    ' '.join(filter(None, [str(live.ended), live.disconnect]))))
    if not step.get('allow_error'):
        results.append(checks.Check('run', f'step {number}: no agent error', not live.errors, True,
                                    '; '.join(live.errors)))
    trajectory = step_trajectory(proxy, conversation, live, number, first_index)
    trajectory.answer = trajectory.answer or live.text
    sent = checks.render(step['send'], context) if 'send' in step else '\n'.join(step['burst'])
    spec = step.get('answer', {})
    if 'lists_files' in spec:
        context = dict(context, files={spec['lists_files']: device.walk_files(spec['lists_files'])})
    results += checks.answer(trajectory.answer, spec, context, number)
    if judge and step.get('judge'):
        catalog = ''
        if proxy:
            for call in trajectory.llm_calls:
                catalog = skill_catalog(proxy.design.prompts.get(call.get('prompt_id'), ''))
                if catalog:
                    break
        conversation.judgments.append(judge.submit(step['judge'], conversation.history, sent, trajectory, catalog))
    conversation.history.append((sent, trajectory))
    seconds = (live.duration_ms or timeout_s * 1000) / 1000
    return trajectory, dict(send=sent, **trajectory.to_json(), metrics=live.metrics()), results, seconds


def boot_after_step(device: EdgeAgent, boot_id: str, expect_reboot: bool) -> str:
    """Boot id once the step settled; a requested restart may be scheduled with a delay, so wait for it."""
    deadline = time.monotonic() + READY_TIMEOUT_S
    while True:
        current = device.wait_ready(READY_TIMEOUT_S)['boot_id']
        if not expect_reboot or current != boot_id or time.monotonic() >= deadline:
            return current
        time.sleep(1)


def memory_drift(before: dict, after: dict) -> dict:
    """Per device, free memory at the end of the run minus at its start, after every task's cleanup.

    A steady fall across runs hints at a leak; None when the device rebooted or went offline.
    """
    return {name: {key: after[name]['memory'][key] - status['memory'][key] for key in MEMORY_KEYS
                   if isinstance(status['memory'].get(key), int) and isinstance(after[name]['memory'].get(key), int)}
            if after.get(name) and after[name]['boot_id'] == status['boot_id'] else None
            for name, status in before.items()}


def cpu_percent(before: dict, after: dict | None) -> float | None:
    """Mean busy share of all cores between two /api/status reads; None without counters or across a reboot."""
    old, new = before.get('cpu'), (after or {}).get('cpu')
    if not old or not new or before['boot_id'] != after['boot_id'] or len(old['idle']) != len(new['idle']):
        return None
    span = new['total'] - old['total']
    if span <= 0:
        return None
    idle = sum(n - o for o, n in zip(old['idle'], new['idle'])) / len(new['idle'])
    return round(100 * (1 - idle / span), 1)


def run_task(device: EdgeAgent, judge: Judge | None, proxy, task: dict, trial: int) -> tuple[dict, list, list]:
    """Unscored result, its checks and pending judge verdicts; score() completes it."""
    status_before = device.wait_ready(READY_TIMEOUT_S)
    results, calls, step_reports, rounds, seconds = [], [], [], 0, 0.0
    conversation = Conversation()
    boot_id = status_before['boot_id']
    # Fresh values per trial, so neither the agent nor a tuned prompt can rely on fixed names or numbers.
    picks = {name: secrets.choice(choices) for name, choices in task.get('vars', {}).items()}
    context = dict(status=status_before, token=secrets.token_hex(TOKEN_BYTES), var=picks)
    unknown = None  # Load time checked every placeholder except device status fields this firmware may lack.
    try:
        pages = {name: checks.render(text, context) for name, text in task.get('pages', {}).items()}
    except KeyError as err:
        pages, unknown = {}, err
    if proxy:
        proxy.begin_task(task.get('faults', []), pages)
        context['page'] = {name: proxy.page_url(name) for name in pages}
    try:
        steps, end_state, setup_items, cleanup_items = [
            checks.render_spec(task.get(key, []), context) for key in ('steps', 'state', 'setup', 'cleanup')]
    except KeyError as err:
        unknown = unknown or err
    if unknown is not None:
        results.append(checks.Check('run', 'render templates', None, True, f'unknown placeholder {unknown}'))
        steps, end_state, setup_items, cleanup_items = [], [], [], []
    state_specs = [*end_state, *(s for step in steps for s in step.get('state', []))]
    try:
        before = state.snapshot(device, state_specs)
    except DEVICE_ERRORS as err:
        # A stalled snapshot is not an agent failure and must not stop the device while it is still up.
        before = None
        results.append(checks.Check('run', 'snapshot', None, True, f'{type(err).__name__}: {err}'))
    if before is None or unknown is not None:
        steps, end_state, prepared = [], [], False
    else:
        try:
            state.setup(device, setup_items, context)
        except (*DEVICE_ERRORS, KeyError) as err:
            # Broken preparation says nothing about the agent, so the trial stays unscored.
            results.append(checks.Check('run', 'setup', None, True, f'{type(err).__name__}: {err}'))
            steps, end_state, prepared = [], [], False
        else:
            prepared = True
    crashed = False
    with MemorySampler(device, trial_metrics.PEAK_KEYS, MEMORY_SAMPLE_S) as sampler:
        try:
            for number, step in enumerate(steps, 1):
                trajectory, step_report, step_results, step_seconds = run_step(
                    device, judge, proxy, conversation, step, number, len(calls), context, before)
                calls.extend(trajectory.calls)
                rounds += trajectory.rounds
                seconds += step_seconds
                results += step_results
                step_reports.append(step_report)
                results += state.check(device, step.get('state', []), before, f'step {number}')
                expect_reboot = bool(step.get('expect_reboot'))
                boot_now = boot_after_step(device, boot_id, expect_reboot)
                label = 'device rebooted as asked' if expect_reboot else 'device did not reboot'
                results.append(checks.Check('run', f'step {number}: {label}', (boot_now != boot_id) == expect_reboot,
                                            True))
                crashed |= boot_now != boot_id and not expect_reboot and not trial_metrics.requested_restart(calls)
                boot_id = boot_now
            results += state.check(device, end_state, before, 'task')
        except DEVICE_ERRORS as err:
            # A transport failure alone does not prove that the device rebooted.
            results.append(checks.Check('run', 'device interaction', False, True, f'{type(err).__name__}: {err}'))
    usage, llm_calls = proxy.end_task(CALL_SETTLE_S) if proxy else ({}, [])
    # Calls no step claimed: memory extraction, compaction, approval, or turns the step streams never showed.
    background = [c.summary() for i, c in enumerate(llm_calls) if i not in conversation.claimed_calls]
    try:
        status_after = device.wait_ready(READY_TIMEOUT_S)
    except DEVICE_ERRORS as err:
        status_after, offline = None, f'{type(err).__name__}: {err}'
    online = status_after is not None
    crashed |= online and status_after['boot_id'] != boot_id and not trial_metrics.requested_restart(calls)
    if not online:
        results.append(checks.Check('run', 'device back online', False, True, offline))
        cleanup_errors = ['device offline; cleanup skipped']
    else:
        results.append(checks.Check('run', 'device did not reboot after the steps', status_after['boot_id'] == boot_id,
                                    True))
        # Without a snapshot there is no baseline to restore, and cleanup would delete the wrong files.
        cleanup_errors = ['snapshot failed; cleanup skipped'] if before is None else cleanup(
            device, conversation, cleanup_items, before)
        try:
            rebooted = device.wait_ready(READY_TIMEOUT_S)['boot_id'] != status_after['boot_id']
            crashed |= rebooted and not trial_metrics.requested_restart(calls)
            results.append(checks.Check('run', 'device stable through cleanup', not rebooted, True,
                                        'rebooted' if rebooted else ''))
        except DEVICE_ERRORS as err:
            online = False
            results.append(checks.Check('run', 'device stable through cleanup', False, True,
                                        f'offline: {type(err).__name__}: {err}'))
    first_ttft = step_reports[0]['metrics'].get('ttft_ms') if step_reports else None
    # The weaker signal of the two reads; 0 means disconnected.
    rssi = [s['sta_rssi'] for s in (status_before, status_after) if s and s.get('sta_rssi')]
    result = dict(id=task['id'], suite=task['suite'], category=task.get('category', 'uncategorized'), trial=trial,
                  expect=task['expect'], vars=picks,
                  metrics=dict(rounds=rounds, tool_calls=len(calls), failed_tools=sum(c.ok is False for c in calls),
                             tools_not_on_device=sum(not c.on_device for c in calls),
                             seconds=round(seconds, 1), ttft_ms=first_ttft, **usage,
                             background_llm_calls=len(background),
                             cpu_percent=cpu_percent(status_before, status_after),
                             rssi_dbm=min(rssi, default=None),
                             **trial_metrics.peak_used(status_before['memory'], sampler.lowest,
                                                       status_after['memory'] if status_after and not crashed else None),
                             **trial_metrics.tool_contract(calls),
                             context_growth=trial_metrics.context_growth(step_reports),
                             crashed=crashed, restart_requested=trial_metrics.requested_restart(calls),
                             looped=trial_metrics.looped(calls),
                             timed_out=any(s['metrics'].get('ended') == 'timeout' for s in step_reports),
                             met_error=trial_metrics.met_error(calls, llm_calls),
                             memory_before={k: status_before['memory'].get(k) for k in MEMORY_KEYS},
                             memory_after={k: status_after['memory'].get(k) for k in MEMORY_KEYS}
                             if status_after else None),
                  steps=step_reports, background_llm_calls=background,
                  cleanup_errors=cleanup_errors, device_online=online,
                  environment_clean=online and (before is None or not cleanup_errors))
    if not prepared:
        # Nothing ran, so zero costs would only drag the medians down.
        result['metrics'].update(dict.fromkeys(RUN_COSTS, None))
    for metric, limit in task.get('reference', {}).items():
        value = result['metrics'].get(metric)
        if value is not None:
            results.append(checks.Check('cost', f'{metric} <= {limit} (reference)', value <= limit, False,
                                        f'actual {value}'))
    for metric, limit in task.get('budget', {}).items() if prepared else ():
        value = result['metrics'].get(metric)
        # A metric this run cannot count, such as llm_requests without the proxy, leaves the trial undecided.
        results.append(checks.Check('cost', f'{metric} <= {limit} (budget)', None if value is None else value <= limit,
                                    True, 'not measured' if value is None else f'actual {value}'))
    return result, results, conversation.judgments


def score(result: dict, results: list[checks.Check], judgments: list[Future]) -> dict:
    for judgment in judgments:
        results += judgment.result()
    scored = [c for c in results if c.ok is not None]
    soft = [c for c in scored if not c.hard]
    hard = [c.ok for c in results if c.hard]
    # A definite hard failure fails the trial; otherwise an undecided hard check leaves it unscored.
    passed = False if False in hard else None if None in hard else True
    result.update(passed=passed,
                  soft_score=round(sum(c.ok for c in soft) / len(soft), 3) if soft else 1.0,
                  failures=[f'{c.kind}: {c.name} ({c.detail})' for c in results if c.ok is False],
                  review=[f'{c.kind}: {c.name} ({c.detail})' for c in results if c.ok is None],
                  checks=[vars(c) for c in results])
    return result


def cleanup(device: EdgeAgent, conversation: Conversation, specs: list[dict], before: dict) -> list[str]:
    """Cleanup messages first, then sessions, so the device drops their files before the DATA tree is restored."""
    errors = []
    for spec in specs:
        try:
            conversation.open(device, True)
            turn = device.send_turn(conversation.session, spec['send'], STEP_TIMEOUT_S, DEFAULT_ON_INPUT)
            if turn.ended != 'turn.ended' or turn.errors:
                errors.append(f'send: {turn.ended} {"; ".join(turn.errors)}')
        except DEVICE_ERRORS as err:
            errors.append(f'send: {type(err).__name__}: {err}')
    try:
        leaked = state.added_memory_ids(device, before)
    except DEVICE_ERRORS as err:
        errors.append(f'memory check: {type(err).__name__}: {err}')
        leaked = []
    if leaked:
        try:
            conversation.open(device, True)
            ids = ', '.join(leaked)
            turn = device.send_turn(
                conversation.session,
                f'请调用 memory 工具删除以下本次测试残留的长期记忆 ID：{ids}，不要做其他操作。',
                STEP_TIMEOUT_S,
                DEFAULT_ON_INPUT,
            )
            if turn.ended != 'turn.ended' or turn.errors:
                errors.append(f'memory cleanup: {turn.ended} {"; ".join(turn.errors)}')
            remaining = state.added_memory_ids(device, before)
            if remaining:
                errors.append(f'memory leak: {", ".join(remaining)}')
        except DEVICE_ERRORS as err:
            errors.append(f'memory cleanup: {type(err).__name__}: {err}')
    for session in conversation.sessions:
        try:
            device.delete_session(session)
        except DEVICE_ERRORS as err:
            errors.append(f'session {session}: {type(err).__name__}: {err}')
    return errors + state.cleanup(device, before)


@dataclass(eq=False)
class Worker:
    """One device with its own LLM proxy; it runs one task at a time."""
    name: str
    device: EdgeAgent
    status: dict
    proxy: object = None
    serial: SerialLogger | None = None

    @property
    def board(self) -> str:
        return self.status.get('board', '')

    def can_run(self, task: dict) -> bool:
        return task.get('board') in (None, self.board)


def run_trials(workers: list[Worker], judge: Judge | None, tasks: list[dict], repeat: int) -> tuple[list, str]:
    """Results in trial and task order, plus why trials were left unrun.

    Free devices take the next trial they can run, preferring trials fewer devices can run. A task is scored once
    its judge verdicts arrive, while later tasks already run on the device.
    """
    queue = [(trial, task) for trial in range(1, repeat + 1) for task in tasks if trial <= task.get('trials', repeat)]
    order = {task['id']: index for index, task in enumerate(tasks)}
    lock, alive = threading.Condition(), list(workers)
    results, aborted = [], []
    running = 0
    tag = (lambda worker: f'{worker.name} ') if len(workers) > 1 else (lambda worker: '')

    def take(worker: Worker):
        nonlocal running
        with lock:
            # A running trial may still be requeued if its device fails, so only quit once nothing is running.
            while not (options := [i for i, (_, task) in enumerate(queue) if worker.can_run(task)]):
                if not running:
                    return None
                lock.wait()
            running += 1
            return queue.pop(min(options, key=lambda i: (sum(w.can_run(queue[i][1]) for w in alive), i)))

    def finish(item=None):
        nonlocal running
        with lock:
            if item:
                queue.insert(0, item)  # another device may still run it
            running -= 1
            lock.notify_all()

    def stop(worker: Worker, reason: str):
        with lock:
            alive.remove(worker)
            aborted.append(reason)

    def work(worker: Worker):
        pending = []

        def drain(wait: bool):
            while pending and (wait or all(j.done() for j in pending[0][2])):
                result = score(*pending.pop(0))
                print(f'    {tag(worker)}{result["id"]}#{result["trial"]} {verdict(result)} '
                      f'soft={result["soft_score"]} rounds={result["metrics"]["rounds"]} '
                      f'tools={result["metrics"]["tool_calls"]}', flush=True)
                with lock:
                    results.append(result)

        while item := take(worker):
            trial, task = item
            print(f'[{tag(worker)}{trial}/{repeat}] {task["id"]} ...', flush=True)
            if worker.serial:
                worker.serial.mark(f'START {task["id"]}#{trial}')
            try:
                job = run_task(worker.device, judge, worker.proxy, task, trial)
            except DEVICE_ERRORS as err:
                if worker.serial:
                    worker.serial.mark(f'END {task["id"]}#{trial} error={type(err).__name__}: {err}')
                stop(worker, f'{tag(worker)}{task["id"]}: {type(err).__name__}: {err}')
                finish(item)
                break
            except BaseException:
                if worker.serial:
                    worker.serial.mark(f'ABORT {task["id"]}#{trial}')
                finish()
                raise
            finish()
            if worker.serial:
                worker.serial.mark(f'END {task["id"]}#{trial} online={job[0]["device_online"]} clean={job[0]["environment_clean"]}')
            job[0]['device'] = worker.name
            pending.append(job)
            drain(False)
            if not job[0]['device_online']:
                # Cleanup was skipped, so later tasks would start from a dirty state.
                stop(worker, f'{tag(worker)}{task["id"]}: device offline after the task')
                break
            if not job[0]['environment_clean']:
                # Do not adopt leftover task state as the next trial's baseline.
                stop(worker, f'{tag(worker)}{task["id"]}: cleanup failed: ' + '; '.join(job[0]['cleanup_errors']))
                break
        drain(True)

    with ThreadPoolExecutor(len(workers), thread_name_prefix='device') as pool:
        runs = [pool.submit(work, worker) for worker in workers]
    for done in runs:
        done.result()  # re-raise unexpected worker errors instead of writing a silently incomplete report
    if queue:
        aborted.append(f'{len(queue)} trials not run')
    results.sort(key=lambda result: (result['trial'], order[result['id']]))
    return results, '; '.join(aborted)


def needs_judge(task: dict) -> bool:
    return any(isinstance(s.get('judge'), dict) and s['judge'].get('hard') for s in task['steps'])


def select_tasks(tasks: list[dict], only: list[str], proxy_enabled: bool, judge_enabled: bool,
                 boards: set[str]) -> list[dict]:
    selected = [t for t in tasks if not only or {t['id'], t['suite'], t.get('category')} & set(only)]
    no_proxy = [t['id'] for t in selected if (t.get('faults') or t.get('pages')) and not proxy_enabled]
    no_judge = [t['id'] for t in selected if needs_judge(t) and not judge_enabled]
    no_board = [t['id'] for t in selected if 'board' in t and t['board'] not in boards]
    if no_proxy:
        print(f'skipping fault-injection and web page tasks without --llm-proxy: {", ".join(no_proxy)}')
    if no_judge:
        print(f'skipping tasks with hard judges without --judge-model: {", ".join(no_judge)}')
    if no_board:
        print(f'skipping tasks for boards no device has ({", ".join(sorted(boards))}): {", ".join(no_board)}')
    return [t for t in selected if t['id'] not in no_proxy + no_judge + no_board]


def write_design(workers: list[Worker], out: Path) -> dict:
    """Save every system prompt and tool schema set the devices sent; the report header keeps ids and sizes."""
    design = DesignStore()
    for worker in workers:
        if worker.proxy:
            design.merge(worker.proxy.design)
    for directory in ('prompts', 'tools', 'skills'):
        (out / directory).mkdir(parents=True, exist_ok=True)
    catalogs = {}
    for prompt_id, prompt in design.prompts.items():
        (out / 'prompts' / f'{prompt_id}.txt').write_text(prompt, encoding='utf-8')
        if catalog := skill_catalog(prompt):
            catalogs[DesignStore.content_id(catalog)] = catalog
    # The catalog is a slice of the prompt, so skill edits stay visible while memory topics change the prompt id.
    for catalog_id, catalog in catalogs.items():
        (out / 'skills' / f'{catalog_id}.txt').write_text(catalog, encoding='utf-8')
    tool_sets = {}
    for tools_id, tools in design.tool_sets.items():
        (out / 'tools' / f'{tools_id}.json').write_text(json.dumps(tools, ensure_ascii=False, indent=2),
                                                        encoding='utf-8')
        tool_sets[tools_id] = [dict(name=(tool.get('function') or tool).get('name', ''),
                                    id=DesignStore.content_id(tool), chars=len(json.dumps(tool, ensure_ascii=False)))
                               for tool in tools]
    return dict(prompts={k: len(v) for k, v in design.prompts.items()}, tool_sets=tool_sets,
                skill_catalogs={k: catalog_skills(v) for k, v in catalogs.items()})


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--device', required=True, nargs='+',
                        help='Device URLs, e.g. http://192.168.4.1; trials are shared out between devices')
    parser.add_argument('--tasks', type=Path, nargs='+', default=[ROOT / 'tasks'], help='Task YAML files or dirs')
    parser.add_argument('--only', nargs='+', default=[], help='Run tasks whose id, suite or category matches')
    parser.add_argument('--repeat', type=int, default=1, help='Trials per task; pass^k uses k = repeat')
    parser.add_argument('--out', type=Path, help='Run directory for report.json, index.html, review.md, prompts/ and '
                                                 'tools/ (default: reports/<UTC time>)')
    parser.add_argument('--baseline', type=Path, help='Earlier report.json or run directory to compare against')
    parser.add_argument('--judge-model', help=f'Enable step judges with this model; the API key comes from '
                                              f'${JUDGE_KEY_ENV}')
    parser.add_argument('--judge-base-url', default=JUDGE_BASE_URL,
                        help='OpenAI-compatible base URL of the judge, e.g. https://litellm.example.com '
                             f'(default: {JUDGE_BASE_URL})')
    parser.add_argument('--label', help='Free text stored in the report, e.g. the firmware version')
    parser.add_argument('--llm-proxy', type=int, metavar='PORT', default=DEFAULT_PROXY_PORT,
                        help='Local port of the LLM proxy that records token usage and injects faults; '
                             'the n-th device uses PORT + n - 1')
    parser.add_argument('--no-llm-proxy', action='store_true', help='Talk to the LLM directly; fault tasks are skipped')
    parser.add_argument('--serial', nargs='+', default=[],
                        help='Serial ports matching --device order ("-" skips a device); saved live to <out>/serial_<device>.log')
    parser.add_argument('--serial-baud', type=int, default=DEFAULT_BAUD,
                        help=f'Baud rate for --serial (default: {DEFAULT_BAUD})')
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error('--repeat must be at least 1')
    if args.serial and len(args.serial) != len(args.device):
        parser.error('--serial must match the number of --device entries (use "-" to skip)')
    try:
        grader = Judge(args.judge_model, args.judge_base_url) if args.judge_model else None
    except ValueError as err:
        parser.error(str(err))
    proxy_port = None if args.no_llm_proxy else args.llm_proxy
    started = datetime.now(timezone.utc)
    out = args.out or ROOT / 'reports' / started.strftime('%Y%m%dT%H%M%SZ')
    serial_ports = args.serial or ['-'] * len(args.device)
    with ExitStack() as serial_stack:
        serials = []
        for index, port in enumerate(serial_ports, 1):
            if port == '-':
                serials.append(None)
                continue
            try:
                serials.append(serial_stack.enter_context(
                    SerialLogger(port, out / f'serial_d{index}.log', args.serial_baud)))
            except ValueError as err:
                parser.error(str(err))
        workers = []
        for index, url in enumerate(args.device, 1):
            device = EdgeAgent(url)
            workers.append(Worker(f'd{index}', device, device.wait_ready(READY_TIMEOUT_S), serial=serials[index - 1]))
        if len({w.status['boot_id'] for w in workers}) < len(workers):
            parser.error('--device lists the same device more than once')
        devices = [dict(name=w.name, url=w.device.base, board=w.board, firmware_version=w.status.get('firmware_version'),
                        llm=w.device.llm_config(), **({'serial_log': w.serial.path.name} if w.serial else {}))
                   for w in workers]
        for key in SAME_ON_EVERY_DEVICE:
            if any(d[key] != devices[0][key] for d in devices):
                parser.error(f'devices differ in {key}: ' + ', '.join(f'{d["name"]}={d[key]}' for d in devices))
        tasks = select_tasks(load_tasks(args.tasks), args.only, proxy_port is not None, bool(args.judge_model),
                             {w.board for w in workers})
        if not tasks:
            parser.error('no tasks selected')
        header = dict(started_at=started.isoformat(), label=args.label, devices=devices, llm=devices[0]['llm'],
                      judge_model=args.judge_model, llm_proxy=proxy_port is not None,
                      status_before={w.name: w.status for w in workers})
        aborted = ''
        with ExitStack() as routes:
            try:
                if proxy_port is not None:
                    for index, worker in enumerate(workers):
                        worker.proxy = routes.enter_context(routed_through_proxy(worker.device, proxy_port + index))
            except DEVICE_ERRORS as err:
                aborted = f'LLM proxy setup: {type(err).__name__}: {err}'
            results, stopped = run_trials(workers, grader, tasks, args.repeat) if not aborted else ([], '')
        restore_errors = [w.proxy.restore_error for w in workers if w.proxy and w.proxy.restore_error]
        aborted = '; '.join(filter(None, [aborted, stopped, *restore_errors]))
        header['status_after'] = {}
        for worker in workers:
            try:
                header['status_after'][worker.name] = worker.device.wait_ready(READY_TIMEOUT_S)
            except DEVICE_ERRORS as err:
                header['status_after'][worker.name] = None
                aborted = aborted or f'{worker.name} offline: {type(err).__name__}: {err}'
        header['memory_drift'] = memory_drift(header['status_before'], header['status_after'])
        header['design'] = write_design(workers, out)
        output = dict(**header, aborted=aborted, summary=summarize(results, args.repeat), results=results)
        output['diagnostics'] = diagnose(output)
        if args.baseline:
            output.update(compare(load_report(args.baseline), output))
        report = out / REPORT_FILE
        report.write_text(json.dumps(output, ensure_ascii=False, indent=2), encoding='utf-8')
        render_run(report)
        print_summary(output['summary'], results)
        for name, drift in output['memory_drift'].items():
            print(f'memory drift {name}: {drift if drift is not None else "device rebooted or offline"}')
        if args.baseline:
            print('\nvs baseline:')
            print_comparison(output)
        if aborted:
            print(f'\naborted: {aborted}')
        for worker in workers:
            if worker.serial:
                print(f'serial ({worker.name}): {worker.serial.path}')
        print(f'report: {out / INDEX_FILE}')
        gate = all(r['passed'] is not False for r in results if r['suite'] == REGRESSION)
        return 0 if gate and not output.get('regressions') and not aborted else 1


if __name__ == '__main__':
    sys.exit(main())
