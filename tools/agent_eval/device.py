# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""HTTP and WebIM client for an edge_agent device."""
from __future__ import annotations
from dataclasses import dataclass, field
import json
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import uuid

from websockets.exceptions import WebSocketException
from websockets.sync.client import connect

HTTP_TIMEOUT_S = 10
TRANSIENT_TIMEOUT_ATTEMPTS = 2  # retry transient timeouts only on idempotent reads or opted-in handshakes
TRANSIENT_RETRY_DELAY_S = 0.5
HISTORY_PAGE = 50  # largest page the history API serves
WS_POLL_S = 2
BURST_QUIET_S = 6
TERMINAL_KINDS = {'turn.ended', 'turn.cancelled', 'turn.interrupted'}


class DeviceError(RuntimeError):
    pass


def _timed_out(err: BaseException) -> bool:
    """True when urllib gave up on HTTP_TIMEOUT_S. Other URLErrors are not retried."""
    reason = getattr(err, 'reason', None)
    return isinstance(err, TimeoutError) or isinstance(reason, TimeoutError)


@dataclass
class TurnEvents:
    """Live stream view of one user turn; timings are host-side unless prefixed with device_."""
    events: list[dict] = field(default_factory=list)
    text: str = ''
    ended: str | None = None
    disconnect: str = ''
    errors: list[str] = field(default_factory=list)
    input_requests: int = 0
    stream_gap: bool = False
    session_id: int | None = None  # the Agent session the device reported when accepting the message
    ttft_ms: float | None = None
    duration_ms: float | None = None
    device_ttft_ms: float | None = None
    device_duration_ms: float | None = None

    def metrics(self) -> dict:
        return dict(ttft_ms=self.ttft_ms, duration_ms=self.duration_ms, device_ttft_ms=self.device_ttft_ms,
                    device_duration_ms=self.device_duration_ms, iterations=sum(
                        e.get('kind') == 'iteration.started' for e in self.events),
                    input_requests=self.input_requests, stream_gap=self.stream_gap, ended=self.ended,
                    disconnect=self.disconnect, errors=self.errors)


@dataclass
class BurstEvents:
    """Messages sent back to back; the burst ends once no turn is active for BURST_QUIET_S."""
    events: list[dict] = field(default_factory=list)
    sent: list[str] = field(default_factory=list)  # messages the device accepted
    rejected: list[str] = field(default_factory=list)
    turns_ended: int = 0
    status_ms: list[float] = field(default_factory=list)
    status_errors: list[str] = field(default_factory=list)
    ended: str | None = None
    duration_ms: float | None = None
    errors: list[str] = field(default_factory=list)
    text: str = ''
    stream_gap: bool = False
    session_id: int | None = None  # the Agent session the device reported when accepting the messages

    @property
    def accepted(self) -> int:
        return len(self.sent)

    def metrics(self) -> dict:
        return dict(accepted=self.accepted, rejected=self.rejected, turns_ended=self.turns_ended,
                    status_max_ms=max(self.status_ms, default=None), status_errors=self.status_errors,
                    stream_gap=self.stream_gap, ended=self.ended, duration_ms=self.duration_ms, errors=self.errors)


class MemorySampler:
    """Reads /api/status in the background while a task runs and keeps the lowest free memory of each kind."""

    def __init__(self, device: EdgeAgent, keys: tuple[str, ...], interval_s: float):
        self.device, self.keys, self.interval_s = device, keys, interval_s
        self.lowest: dict[str, int] = {}
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)

    def __enter__(self) -> MemorySampler:
        self._thread.start()
        return self

    def __exit__(self, *exc):
        self._stop.set()
        self._thread.join()

    def _run(self):
        while not self._stop.wait(self.interval_s):
            try:
                memory = self.device.status().get('memory', {})
            except (OSError, DeviceError):
                continue  # a reboot or a busy device; the next read catches up
            for key in self.keys:
                if isinstance(memory.get(key), int):
                    self.lowest[key] = min(self.lowest.get(key, memory[key]), memory[key])


class EdgeAgent:
    def __init__(self, url: str):
        address = urllib.parse.urlsplit(url if '://' in url else f'http://{url}')
        if address.scheme not in {'http', 'https'} or not address.hostname:
            raise ValueError('Expected an HTTP(S) device URL')
        self.base = f'{address.scheme}://{address.netloc}'
        self.ws_url = f'{"wss" if address.scheme == "https" else "ws"}://{address.netloc}/ws/webim'
        # Web IM attributes an operation approval to the sender of the turn that raised it.
        self.client_id = uuid.uuid4().hex
        self._answered_approvals: set[tuple[str, int]] = set()

    def request(self, method: str, path: str, body=None, *, raw: bool = False, allow_missing: bool = False,
                retry_header_timeout: bool = False):
        """JSON request; a bytes body is sent as is. Timed-out GETs (and opted-in header timeouts) retry once."""
        binary = isinstance(body, bytes)
        data = body if binary or body is None else json.dumps(body, ensure_ascii=False).encode()
        attempts = TRANSIENT_TIMEOUT_ATTEMPTS if method == 'GET' or retry_header_timeout else 1
        started = time.monotonic()
        for attempt in range(attempts):
            request = urllib.request.Request(self.base + path, data=data, method=method, headers={
                'Content-Type': 'application/octet-stream' if binary else 'application/json'})
            phase = 'request/response headers'
            try:
                with urllib.request.urlopen(request, timeout=HTTP_TIMEOUT_S) as response:
                    phase = 'response body'
                    payload = response.read()
                break
            except urllib.error.HTTPError as err:
                if allow_missing and err.code == 404:
                    return None
                raise DeviceError(f'{method} {path}: HTTP {err.code} {err.read()[:200]!r}') from err
            except OSError as err:
                can_retry = method == 'GET' or (retry_header_timeout and phase == 'request/response headers')
                if attempt + 1 == attempts or not _timed_out(err) or not can_retry:
                    elapsed = time.monotonic() - started
                    raise OSError(f'{method} {path}: {phase}, attempt {attempt + 1}/{attempts}, '
                                  f'{elapsed:.1f}s: {type(err).__name__}: {err}') from err
                time.sleep(TRANSIENT_RETRY_DELAY_S)
        if raw:
            return payload
        try:
            return json.loads(payload) if payload else None
        except ValueError as err:
            raise DeviceError(f'{method} {path}: invalid JSON response: {err}') from err

    def status(self) -> dict:
        return self.request('GET', '/api/status')

    def wait_ready(self, timeout_s: float) -> dict:
        deadline = time.monotonic() + timeout_s
        while True:
            try:
                status = self.status()
                if status.get('runtime_ready'):
                    return status
            except (OSError, DeviceError):
                pass
            if time.monotonic() >= deadline:
                raise DeviceError('Device did not become ready')
            time.sleep(1)

    def llm_config(self) -> dict:
        config = self.request('GET', '/api/config')
        keys = ('llm_backend_type', 'llm_model', 'llm_base_url', 'llm_reasoning_effort')
        return {key: config.get(key) for key in keys}

    def list_entries(self, path: str) -> list[dict] | None:
        """Entries under a DATA path, or None when the directory does not exist."""
        entries, offset = [], None
        while True:
            query = dict(path=path) | ({'offset': offset} if offset is not None else {})
            page = self.request('GET', '/api/files?' + urllib.parse.urlencode(query), allow_missing=True)
            if page is None:
                return None
            entries.extend(page['entries'])
            offset = page.get('next_offset')
            if offset is None:
                return entries

    def list_dir(self, path: str) -> list[str] | None:
        entries = self.list_entries(path)
        return None if entries is None else [entry['name'] for entry in entries]

    def walk_files(self, path: str) -> list[str]:
        files = []
        for entry in self.list_entries(path) or []:
            files.extend(self.walk_files(entry['path']) if entry['is_dir'] else [entry['path']])
        return files

    def read_file(self, path: str) -> bytes | None:
        return self.request('GET', '/files' + urllib.parse.quote(path), raw=True, allow_missing=True)

    def make_dir(self, path: str):
        if self.list_entries(path) is None:
            self.request('POST', '/api/files/mkdir', {'path': path})

    def write_file(self, path: str, data: bytes):
        self.request('POST', '/api/files/upload?' + urllib.parse.urlencode(dict(path=path)), data)

    def remove(self, path: str):
        query = urllib.parse.urlencode(dict(path=path, recursive='1'))
        self.request('DELETE', '/api/files?' + query, allow_missing=True)

    def create_session(self) -> str:
        return self.request('POST', '/api/webim/sessions', {}, retry_header_timeout=True)['session']

    def delete_session(self, session: str):
        self.request('DELETE', f'/api/webim/sessions/{session}', allow_missing=True)

    def cancel(self, session: str):
        self.request('POST', f'/api/webim/sessions/{session}/cancel', {}, allow_missing=True)

    def history(self, session: str) -> dict:
        return self.request('GET', f'/api/webim/sessions/{session}/messages?limit=1')

    def messages(self, session: str) -> list[dict]:
        """The whole session history, oldest first."""
        found, before = [], 0
        while True:
            page = self.request('GET', f'/api/webim/sessions/{session}/messages?limit={HISTORY_PAGE}&before={before}')
            found = page['messages'] + found
            if not page.get('has_more'):
                return found
            before = page['next_before']

    def post_message(self, session: str, text: str, *, boot_id=None, request_id=None) -> dict:
        body = dict(session=session, client_message_id=uuid.uuid4().hex, client_id=self.client_id, text=text)
        if request_id is not None:
            body.update(boot_id=boot_id, request_id=request_id)
        return self.request('POST', '/api/webim/send', body)

    def answer_input(self, session: str, on_input: str):
        """Answer one pending approval.

        A critical operation is answered on the same Web IM send. The body carries the pending
        request_id and the current boot_id, and the text must be exactly 「确认 <code>」 or 「取消」.
        That reply does not start a new turn. 同意, 确认 and 允许 confirm it; any other on_input
        cancels it. An ordinary permission request is still answered by sending on_input as the
        next user message.
        """
        page, approval = {}, None
        for attempt in range(3):
            page = self.history(session)
            candidate = page.get('approval') if isinstance(page, dict) else None
            if isinstance(candidate, dict) and candidate.get('code') is not None and candidate.get('request_id') is not None:
                approval = candidate
                break
            if attempt + 1 < 3:
                time.sleep(0.2)
        if approval is None:
            self.post_message(session, on_input)
            return
        request_id = int(approval['request_id'])
        if (session, request_id) in self._answered_approvals:
            return
        allow = on_input.strip() in {'同意', '确认', '允许'}
        text = f'确认 {int(approval["code"])}' if allow else '取消'
        self.post_message(session, text, boot_id=page.get('boot_id'), request_id=request_id)
        self._answered_approvals.add((session, request_id))

    def _open_webim_ws(self, session: str):
        """Open and subscribe a WebSocket for one session, retrying idempotent handshake timeouts."""
        for attempt in range(TRANSIENT_TIMEOUT_ATTEMPTS):
            phase, ws = 'ws connect', None
            try:
                ws = connect(self.ws_url, open_timeout=HTTP_TIMEOUT_S, max_size=None)
                phase = 'ws subscribe'
                ws.send(json.dumps(dict(type='subscribe', scope='webim', session=session)))
                if json.loads(ws.recv(timeout=HTTP_TIMEOUT_S)).get('type') != 'subscribed':
                    raise DeviceError('WebIM subscription rejected')
                return ws
            except (TimeoutError, WebSocketException, OSError) as err:
                if ws is not None:
                    try:
                        ws.close()
                    except OSError:
                        pass
                if attempt + 1 == TRANSIENT_TIMEOUT_ATTEMPTS:
                    raise OSError(f'WS {self.ws_url}: {phase}, attempt {attempt + 1}/{TRANSIENT_TIMEOUT_ATTEMPTS}: '
                                  f'{type(err).__name__}: {err}') from err
                time.sleep(TRANSIENT_RETRY_DELAY_S)
            except BaseException:
                if ws is not None:
                    try:
                        ws.close()
                    except OSError:
                        pass
                raise

    def send_turn(self, session: str, text: str, timeout_s: float, on_input: str) -> TurnEvents:
        """Send one user message and follow the live stream until its turn ends.

        Permission approvals and critical-operation confirmations are answered with on_input.
        """
        turn = TurnEvents()
        with self._open_webim_ws(session) as ws:
            before_total = self.history(session)['total']
            started = time.monotonic()
            turn.session_id = self.post_message(session, text).get('session_id')
            try:
                self._follow(ws, session, turn, started, timeout_s, on_input, before_total)
            except (WebSocketException, OSError) as err:
                # A reboot or network loss ends the turn; the LLM calls already seen still describe it.
                turn.ended = 'disconnected'
                turn.duration_ms = (time.monotonic() - started) * 1000
                turn.disconnect = f'{type(err).__name__}: {err}'
        return turn

    def _follow(self, ws, session: str, turn: TurnEvents, started: float, timeout_s: float, on_input: str,
                before_total: int):
        turn_id, device_start = None, None
        deadline = started + timeout_s
        while time.monotonic() < deadline:
            try:
                message = json.loads(ws.recv(timeout=WS_POLL_S))
            except TimeoutError:
                if turn.stream_gap and self._history_done(session, before_total):
                    turn.ended = 'turn.ended'
                    turn.duration_ms = (time.monotonic() - started) * 1000
                    break
                continue
            if message.get('type') == 'stream.reset':
                turn.stream_gap = True
                continue
            if message.get('type') != 'agent.event':
                continue
            kind = message['kind']
            if kind == 'turn.started' and message.get('origin') == 'user' and turn_id is None:
                turn_id, device_start = message['turn_id'], message['timestamp_ms']
            if turn_id is None or message['turn_id'] != turn_id:
                continue
            turn.events.append(message)
            now_ms = (time.monotonic() - started) * 1000
            if kind == 'output.delta':
                turn.text += message.get('text', '')
                if turn.ttft_ms is None:
                    turn.ttft_ms = now_ms
                    turn.device_ttft_ms = message['timestamp_ms'] - device_start
            elif kind == 'input.requested':
                turn.input_requests += 1
                self.answer_input(session, on_input)
            elif kind == 'error':
                turn.errors.append(message.get('text', ''))
            elif kind in TERMINAL_KINDS:
                turn.ended = kind
                turn.duration_ms = now_ms
                turn.device_duration_ms = message['timestamp_ms'] - device_start
                break
        else:
            turn.ended = 'timeout'
            turn.duration_ms = (time.monotonic() - started) * 1000
            try:
                self.cancel(session)
            except (WebSocketException, OSError, DeviceError) as err:
                # Preserve the timeout outcome even when the device stops answering cancel.
                turn.disconnect = f'cancel failed: {type(err).__name__}: {err}'

    def burst(self, session: str, messages: list[str], interval_s: float, timeout_s: float) -> BurstEvents:
        """Send messages without waiting for replies while probing /api/status once per poll."""
        burst = BurstEvents()
        active, quiet_since = set(), None

        def probe_status():
            begin = time.monotonic()
            try:
                self.status()
                burst.status_ms.append((time.monotonic() - begin) * 1000)
            except (OSError, DeviceError) as err:
                burst.status_errors.append(f'{type(err).__name__}: {err}')

        with connect(self.ws_url, open_timeout=HTTP_TIMEOUT_S, max_size=None) as ws:
            ws.send(json.dumps(dict(type='subscribe', scope='webim', session=session)))
            if json.loads(ws.recv(timeout=HTTP_TIMEOUT_S)).get('type') != 'subscribed':
                raise DeviceError('WebIM subscription rejected')
            started = time.monotonic()
            for text in messages:
                sent = time.monotonic()
                try:
                    burst.session_id = self.post_message(session, text).get('session_id')
                    burst.sent.append(text)
                except DeviceError as err:
                    burst.rejected.append(str(err))
                probe_status()
                time.sleep(max(interval_s - (time.monotonic() - sent), 0))
            if not burst.accepted:
                raise DeviceError('Every burst message was rejected')
            try:
                while time.monotonic() - started < timeout_s:
                    probe_status()
                    try:
                        message = json.loads(ws.recv(timeout=WS_POLL_S))
                    except TimeoutError:
                        message = {}
                    # Lost events make turn counting unreliable; fall back to the session history.
                    burst.stream_gap = burst.stream_gap or message.get('type') == 'stream.reset'
                    kind = message.get('kind') if message.get('type') == 'agent.event' else None
                    if kind:
                        burst.events.append(message)
                        if burst.stream_gap:
                            quiet_since = None
                    if kind == 'turn.started':
                        active.add(message.get('turn_id'))
                        quiet_since = None
                    elif kind in TERMINAL_KINDS and message.get('turn_id') in active:
                        active.discard(message.get('turn_id'))
                        burst.turns_ended += 1
                    elif kind == 'output.delta':
                        burst.text += message.get('text', '')
                    elif kind == 'error':
                        burst.errors.append(message.get('text', ''))
                    idle = self._history_answered(session) if burst.stream_gap else burst.turns_ended and not active
                    if idle:
                        quiet_since = quiet_since or time.monotonic()
                        if time.monotonic() - quiet_since >= BURST_QUIET_S:
                            burst.ended = 'quiet'
                            break
                else:
                    self.cancel(session)
                    burst.ended = 'timeout'
            except (WebSocketException, OSError) as err:
                burst.ended = 'disconnected'
                burst.errors.append(f'{type(err).__name__}: {err}')
            burst.duration_ms = (time.monotonic() - started) * 1000
        return burst

    def _history_answered(self, session: str) -> bool:
        """User messages enter the history when posted, so a trailing reply means none is pending."""
        messages = self.history(session)['messages']
        return bool(messages) and messages[-1].get('role') == 'assistant'

    def _history_done(self, session: str, before_total: int) -> bool:
        history = self.history(session)
        last = history['messages'][-1] if history['messages'] else {}
        return history['total'] > before_total + 1 and last.get('role') == 'assistant'
