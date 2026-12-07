# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Agent trajectory joined from the device event stream and the LLM calls seen by the proxy."""
from __future__ import annotations
from dataclasses import asdict, dataclass, field
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from proxy import LlmCall

TOOL_KINDS = ('tool.started', 'tool.finished')
HTTP_OK = 200
TRUNCATING_FAULT = 'drop_after_bytes'


@dataclass
class ToolCall:
    name: str
    arguments: str
    ok: bool | None
    result: str
    step: int
    round: int
    index: int
    device_ms: int | None = None  # from the device's tool.started to tool.finished timestamps
    on_device: bool = True  # False when the model requested the call but the device never reported it
    turn: int | str | None = None  # the user turn the call belongs to, from the trace or the stream
    arg_error: str = ''  # how the arguments break the tool schema the device sent; needs the proxy


@dataclass
class StepTrajectory:
    step: int
    source: str = 'proxy'
    rounds: int = 0
    calls: list[ToolCall] = field(default_factory=list)
    answer: str = ''
    llm_calls: list[dict] = field(default_factory=list)

    def to_json(self) -> dict:
        return dict(step=self.step, source=self.source, rounds=self.rounds, answer=self.answer,
                    calls=[asdict(c) for c in self.calls], llm_calls=self.llm_calls)


def from_stream(events: list[dict], step: int, first_index: int) -> StepTrajectory:
    """Fallback without traced LLM calls, i.e. no proxy.

    Live stream arguments and results are truncated previews.
    """
    trajectory = StepTrajectory(step=step, source='stream')
    started: dict[str, ToolCall] = {}
    for event in events:
        kind = event.get('kind')
        if kind == 'iteration.started':
            trajectory.rounds += 1
        elif kind == 'output.delta':
            trajectory.answer += event.get('text', '')
        elif kind in TOOL_KINDS:
            # A call that reboots the device never reports tool.finished.
            item = started.get(event.get('tool_call_id', ''))
            if item is None:
                item = ToolCall(name=event.get('tool_name', ''), arguments=event.get('arguments', ''), ok=None,
                                result='', step=step, round=trajectory.rounds, index=first_index + len(trajectory.calls),
                                turn=event.get('turn_id'))
                trajectory.calls.append(item)
                started[event.get('tool_call_id', '')] = item
            if kind == 'tool.finished':
                item.ok, item.result = event.get('ok'), event.get('result', '')
                item.device_ms = _device_ms(events, event.get('tool_call_id', ''))
    return trajectory


def _device_ms(events: list[dict], tool_call_id: str) -> int | None:
    stamps = {e.get('kind'): e.get('timestamp_ms') for e in events
              if e.get('kind') in TOOL_KINDS and e.get('tool_call_id') == tool_call_id}
    begin, end = stamps.get('tool.started'), stamps.get('tool.finished')
    return end - begin if begin is not None and end is not None else None


def step_turns(events: list[dict]) -> set[tuple]:
    """(session_id, turn_id) of every turn the step's device events belong to."""
    return {(e['session_id'], e['turn_id']) for e in events if 'session_id' in e and 'turn_id' in e}


def from_calls(calls: list[LlmCall], events: list[dict], step: int, first_index: int) -> StepTrajectory:
    """Trajectory of the step's traced LLM calls; each iteration counts once however often it was retried."""
    trajectory = StepTrajectory(step=step)
    finished = {e.get('tool_call_id'): e for e in events if e.get('kind') == 'tool.finished'}
    seen = {e.get('tool_call_id') for e in events if e.get('kind') in TOOL_KINDS}
    results = {k: v for call in calls for k, v in call.tool_results.items()}
    rounds: dict[tuple, int] = {}
    for call in calls:
        iteration = rounds.setdefault(call.iteration, len(rounds) + 1)
        trajectory.llm_calls.append(dict(round=iteration, **call.summary()))
        if call.status != HTTP_OK or call.error or call.fault == TRUNCATING_FAULT:
            continue
        trajectory.answer = call.text or trajectory.answer
        for requested in call.tool_calls:
            event = finished.get(requested['id'], {})
            trajectory.calls.append(ToolCall(
                name=requested['name'], arguments=requested['arguments'], ok=event.get('ok'),
                result=results.get(requested['id'], event.get('result', '')), step=step, round=iteration, index=first_index + len(trajectory.calls),
                device_ms=_device_ms(events, requested['id']), on_device=requested['id'] in seen,
                turn=call.trace.get('turn'), arg_error=requested.get('arg_error', '')))
    trajectory.rounds = len(rounds)
    return trajectory
