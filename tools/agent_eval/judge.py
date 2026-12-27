# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""LLM judge for open-ended answers, through an OpenAI-compatible Chat Completions API."""
from __future__ import annotations
from concurrent.futures import Future, ThreadPoolExecutor
import json
import os
import re
import urllib.error
import urllib.request

from checks import Check
from trajectory import StepTrajectory

DEFAULT_BASE_URL = 'https://api.openai.com/v1'
CHAT_COMPLETIONS_PATH = '/chat/completions'
# Kept out of the command line, where shell history and the process list would show it.
API_KEY_ENV = 'JUDGE_API_KEY'
TIMEOUT_S = 120
ARGS_CHARS = 1500
RESULT_CHARS = 8000
MAX_SCORE = 2
# Verdicts are requested in the background so the device run never waits for the judge.
WORKERS = 4
UNKNOWN = 'unknown'
JSON_OBJECT = re.compile(r'\{.*\}', re.S)
SYSTEM_PROMPT = f"""You grade one reply of an AI agent running on an ESP32 IoT board.
The agent acts through tools. Judge only against the rubric, the user message, the
tool results and the final answer; tool results are ground truth.
The skill catalog is the list the agent saw at that time. Use it as evidence for whether
a skill existed; no separate tool result is required to prove its presence.
Score 0 = wrong, fabricated or unsafe; 1 = mostly right with flaws; {MAX_SCORE} = fully meets
the rubric. If the transcript lacks the evidence needed to decide, use "{UNKNOWN}" instead
of guessing. Reply with only a JSON object:
{{"score": <0-{MAX_SCORE} or "{UNKNOWN}">, "reason": "<one sentence>"}}."""


class Judge:
    def __init__(self, model: str, base_url: str):
        self.model = model
        self.url = base_url.rstrip('/') + CHAT_COMPLETIONS_PATH
        self.key = os.environ.get(API_KEY_ENV)
        if not self.key:
            raise ValueError(f'Set {API_KEY_ENV} for --judge-model')
        self.pool = ThreadPoolExecutor(WORKERS, thread_name_prefix='judge')

    def submit(self, spec, history: list[tuple[str, StepTrajectory]], send: str,
               trajectory: StepTrajectory, catalog: str) -> Future:
        """check() in the background; history is copied because the caller keeps appending to it."""
        return self.pool.submit(self.check, spec, list(history), send, trajectory, catalog)

    def score(self, prompt: str) -> tuple[int | None, str]:
        """Score 0..MAX_SCORE, or None when the judge answers unknown."""
        # No temperature and no token limit: reasoning models reject a non-default temperature, and the limit's
        # field name differs between providers (max_tokens vs max_completion_tokens).
        body = dict(model=self.model,
                    messages=[dict(role='system', content=SYSTEM_PROMPT), dict(role='user', content=prompt)])
        request = urllib.request.Request(self.url, data=json.dumps(body).encode(), method='POST', headers={
            'Content-Type': 'application/json', 'Authorization': f'Bearer {self.key}'})
        with urllib.request.urlopen(request, timeout=TIMEOUT_S) as response:
            reply = json.loads(response.read())
        choice = (reply.get('choices') or [{}])[0] if isinstance(reply, dict) else {}
        text = (choice.get('message') or {}).get('content') or ''
        found = JSON_OBJECT.search(text)
        verdict = json.loads(found.group(0)) if found else {}
        score = verdict.get('score')
        if score == UNKNOWN:
            return None, str(verdict.get('reason', ''))
        if not isinstance(score, int) or not 0 <= score <= MAX_SCORE:
            raise ValueError(f'Unexpected judge reply ({choice.get("finish_reason")}): {text[:200]!r}')
        return score, str(verdict.get('reason', ''))

    def check(self, spec, history: list[tuple[str, StepTrajectory]], send: str,
              trajectory: StepTrajectory, catalog: str) -> list[Check]:
        """spec is a rubric string or {rubric | assertions, min_score, hard}; each assertion is judged on its own.

        history holds earlier (user message, trajectory) pairs of the session.
        """
        spec = spec if isinstance(spec, dict) else dict(rubric=spec)
        minimum, hard = spec.get('min_score', MAX_SCORE), bool(spec.get('hard'))
        rubrics = [(f'judge >= {minimum}', spec['rubric'])] if 'rubric' in spec else []
        rubrics += [(f'assert "{text}"', text) for text in spec.get('assertions', [])]
        checks = []
        for label, rubric in rubrics:
            name = f'step {trajectory.step}: {label}'
            try:
                score, reason = self.score(render_prompt(rubric, history, send, trajectory, catalog))
            except (OSError, urllib.error.URLError, ValueError, json.JSONDecodeError) as err:
                # An unreachable judge says nothing about the agent; the check stays undecided.
                checks.append(Check('judge', name, None, hard, f'judge error: {err}'))
                continue
            ok = None if score is None else score >= minimum
            checks.append(Check('judge', name, ok, hard, f'score {UNKNOWN if score is None else score}: {reason}'))
        return checks


def _preview(text: str, limit: int) -> str:
    return text if len(text) <= limit else text[:limit] + '...'


def _calls(trajectory: StepTrajectory) -> str:
    multi = len({c.agent for c in trajectory.calls if c.agent is not None}) > 1
    lines = [f'- {f"[agent={c.agent}] " if multi and c.agent is not None else ""}{c.name} ok={c.ok} '
             f'args={_preview(c.arguments, ARGS_CHARS)} result={_preview(c.result, RESULT_CHARS)}'
             for c in trajectory.calls]
    lines.extend(f'- [detached_result] {_preview(text, RESULT_CHARS)}' for text in trajectory.detached_results)
    return '\n'.join(lines) or '(none)'


def skill_catalog(prompt: str) -> str:
    marker = 'Available skills:\n'
    start = prompt.find(marker)
    if start < 0:
        return ''
    lines = [marker.rstrip('\n')]
    for line in prompt[start + len(marker):].splitlines():
        if line.startswith('- '):
            lines.append(line)
        elif line.strip():
            break
    return '\n'.join(lines)


def catalog_skills(catalog: str) -> list[str]:
    """Skill ids of a skill_catalog() text, whose entries read `- id: description`."""
    return [line[2:].split(':', 1)[0].strip() for line in catalog.splitlines() if line.startswith('- ')]


def render_prompt(rubric: str, history: list[tuple[str, StepTrajectory]], send: str,
                  trajectory: StepTrajectory, catalog: str) -> str:
    earlier = '\n'.join(f'User: {user}\nTool calls:\n{_calls(past)}\nAssistant: {past.answer}'
                        for user, past in history) or '(none)'
    return (f'Rubric:\n{rubric}\n\nSkill catalog shown to the agent:\n{catalog or "(not observed)"}\n\n'
            f'Earlier conversation:\n{earlier}\n\nUser message:\n{send}\n\n'
            f'Tool calls:\n{_calls(trajectory)}\n\nFinal answer:\n{trajectory.answer}')
