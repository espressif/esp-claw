# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""LLM reverse proxy between the device and its provider: per-call records, token usage and fault injection."""
from __future__ import annotations
from contextlib import contextmanager
from dataclasses import dataclass, field
import hashlib
import http.client
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import socket
import sys
import threading
import time
import urllib.parse

from arguments import argument_error, tool_parameters
from device import DeviceError, EdgeAgent

SOCKET_TIMEOUT_S = 300
CONFIG_APPLY_TIMEOUT_S = 30
READ_CHUNK = 4096
HOP_HEADERS = {'host', 'connection', 'content-length', 'transfer-encoding', 'accept-encoding', 'keep-alive'}
FAULT_KINDS = {'status', 'delay_ms', 'drop_after_bytes'}
FAULT_SELECTORS = {'count', 'after_requests'}
HTTP_STATUS_MIN, HTTP_STATUS_MAX = 100, 599
USAGE_KEYS = ('input_tokens', 'output_tokens', 'cache_read_tokens')
# Sent by the device on every LLM request while llm_trace_header is enabled.
TRACE_HEADER = 'x-claw-trace'
TRACE_SETTING = 'llm_trace_header'
ITERATION_PURPOSE = 'iteration'
CHAT_COMPLETIONS_PATH = '/chat/completions'
# Input parts of a Chat Completions request in characters: system messages, tool definitions, tool messages, the rest.
INPUT_PARTS = ('system', 'tool_schemas', 'tool_results', 'conversation')
DESIGN_ID_CHARS = 12
# Task web pages the device can fetch from the host; never forwarded or recorded as LLM calls.
PAGE_PREFIX = '/agent_eval/pages/'


class _RequestError(Exception):
    def __init__(self, status: HTTPStatus, code: str, message: str):
        super().__init__(message)
        self.status = status
        self.code = code


def validate_faults(faults: list[dict]):
    """A fault has exactly one kind; `count` and `after_requests` select which LLM requests it hits."""
    for fault in faults:
        kinds = FAULT_KINDS & set(fault)
        unknown = set(fault) - FAULT_KINDS - FAULT_SELECTORS
        values = [fault[k] for k in kinds | (FAULT_SELECTORS & set(fault))]
        valid = len(kinds) == 1 and not unknown and all(type(v) is int and v >= 0 for v in values)
        if not valid or not HTTP_STATUS_MIN <= fault.get('status', HTTP_STATUS_MIN) <= HTTP_STATUS_MAX:
            raise ValueError(f'Invalid fault {fault}: needs one of {sorted(FAULT_KINDS)} with integer values')


def _usage(body: bytes) -> dict:
    """Token counts from an OpenAI- or Anthropic-compatible JSON or SSE response body."""
    found = dict.fromkeys(USAGE_KEYS, 0)
    text = body.decode(errors='replace')
    payloads = [line[5:].strip() for line in text.splitlines() if line.startswith('data:')] or [text]
    for payload in payloads:
        try:
            item = json.loads(payload)
        except json.JSONDecodeError:
            continue
        if not isinstance(item, dict):
            continue
        nested = item.get('message') or item.get('response') or {}
        usage = item.get('usage') or (nested.get('usage') if isinstance(nested, dict) else None)
        if not isinstance(usage, dict):
            continue
        if 'prompt_tokens' in usage:
            details = usage.get('prompt_tokens_details') or {}
            found.update(input_tokens=usage.get('prompt_tokens') or 0,
                         output_tokens=usage.get('completion_tokens') or 0,
                         cache_read_tokens=usage.get('prompt_cache_hit_tokens') or details.get('cached_tokens') or 0)
        elif 'input_tokens_details' in usage:
            # OpenAI Responses: input_tokens already includes cached tokens.
            found.update(input_tokens=usage.get('input_tokens') or 0, output_tokens=usage.get('output_tokens') or 0,
                         cache_read_tokens=(usage.get('input_tokens_details') or {}).get('cached_tokens') or 0)
        else:
            cached = (usage.get('cache_read_input_tokens') or 0) + (usage.get('cache_creation_input_tokens') or 0)
            if 'input_tokens' in usage:
                found['input_tokens'] = (usage.get('input_tokens') or 0) + cached
                found['cache_read_tokens'] = usage.get('cache_read_input_tokens') or 0
            found['output_tokens'] = max(found['output_tokens'], usage.get('output_tokens') or 0)
    return found


@dataclass
class LlmCall:
    """One HTTP request from the device to its LLM, as the proxy saw it."""
    started: float  # Host time after parsing the request headers, before reading the body.
    trace: dict = field(default_factory=dict)  # parsed TRACE_HEADER: purpose, session, agent, turn, iteration
    tool_results: dict[str, str] = field(default_factory=dict)  # tool results the request carries, by call id
    user_texts: list[str] = field(default_factory=list)  # user messages the request carries
    input_chars: dict[str, int] = field(default_factory=dict)  # request size per INPUT_PARTS
    prompt_id: str = ''  # DesignStore ids of the system prompt and the tool schemas
    tools_id: str = ''
    status: int | None = None
    fault: str = ''
    error: str = ''  # transport error towards the device or the upstream
    first_chunk_ms: float | None = None
    duration_ms: float | None = None
    content_length: int | None = None
    received_body_bytes: int = 0
    body_read_ms: int | None = None
    request_error: str = ''  # Rejected locally before forwarding.
    request_error_status: int | None = None
    text: str = ''
    tool_calls: list[dict] = field(default_factory=list)  # {id, name, arguments, arg_error} requested by the model
    usage: dict = field(default_factory=lambda: dict.fromkeys(USAGE_KEYS, 0))
    done: bool = False

    @property
    def turn(self) -> tuple | None:
        """(session, turn) of an Agent iteration request; None for background work."""
        if self.trace.get('purpose') != ITERATION_PURPOSE:
            return None
        return self.trace.get('session'), self.trace.get('turn')

    @property
    def iteration(self) -> tuple:
        """Retries of one Agent iteration share this key."""
        return tuple(self.trace.get(k) for k in ('session', 'agent', 'turn', 'iteration'))

    def summary(self) -> dict:
        return dict(purpose=self.trace.get('purpose', ''), started=self.started, status=self.status, fault=self.fault,
                    error=self.error, first_chunk_ms=self.first_chunk_ms, duration_ms=self.duration_ms,
                    content_length=self.content_length, received_body_bytes=self.received_body_bytes,
                    body_read_ms=self.body_read_ms, request_error=self.request_error,
                    request_error_status=self.request_error_status,
                    tool_calls=[c['id'] for c in self.tool_calls], input_chars=self.input_chars,
                    prompt_id=self.prompt_id, tools_id=self.tools_id, **self.usage)


class DesignStore:
    """Distinct system prompts and tool schema sets the device sent, keyed by content hash; shared by all tasks."""

    def __init__(self):
        self.lock = threading.Lock()
        self.prompts: dict[str, str] = {}
        self.tool_sets: dict[str, list] = {}

    @staticmethod
    def content_id(value) -> str:
        text = value if isinstance(value, str) else json.dumps(value, ensure_ascii=False, sort_keys=True)
        return hashlib.sha256(text.encode()).hexdigest()[:DESIGN_ID_CHARS]

    def add(self, prompt: str, tools: list) -> tuple[str, str]:
        prompt_id, tools_id = self.content_id(prompt), self.content_id(tools)
        with self.lock:
            self.prompts.setdefault(prompt_id, prompt)
            self.tool_sets.setdefault(tools_id, tools)
        return prompt_id, tools_id

    def merge(self, other: DesignStore):
        with self.lock, other.lock:
            self.prompts.update(other.prompts)
            self.tool_sets.update(other.tool_sets)


def _parse_trace(value: str) -> dict:
    """`purpose=iteration;session=3;agent=1;turn=2;iteration=1`; numeric values become ints."""
    pairs = (part.split('=', 1) for part in value.split(';') if '=' in part)
    return {k.strip(): int(v) if v.strip().isdigit() else v.strip() for k, v in pairs}


def _content(value) -> str:
    return value if isinstance(value, str) else json.dumps(value, ensure_ascii=False)


def _parse_request(call: LlmCall, body: bytes, design: DesignStore):
    """Chat Completions request: tool results as the model receives them (the device's stream only previews them),
    the size of each input part, and the system prompt and tool schemas."""
    try:
        request = json.loads(body)
    except (json.JSONDecodeError, UnicodeDecodeError):
        raise _RequestError(HTTPStatus.BAD_REQUEST, 'invalid_request_json',
                            'Invalid Chat Completions request JSON') from None
    messages = request.get('messages') if isinstance(request, dict) else None
    if not isinstance(messages, list):
        raise _RequestError(HTTPStatus.BAD_REQUEST, 'invalid_chat_messages',
                            'Chat Completions requires a messages array')
    tools = request.get('tools') or []
    parts = dict.fromkeys(INPUT_PARTS, 0)
    parts['tool_schemas'] = len(json.dumps(tools, ensure_ascii=False))
    system = []
    for message in (m for m in messages if isinstance(m, dict)):
        role, content = message.get('role'), _content(message.get('content') or '')
        if role == 'system':
            system.append(content)
            parts['system'] += len(content)
        elif role == 'tool':
            call_id = message.get('tool_call_id', '')
            if isinstance(call_id, str):
                call.tool_results[call_id] = content
            parts['tool_results'] += len(content)
        else:
            if role == 'user':
                call.user_texts.append(content)
            requested = message.get('tool_calls')
            reasoning = message.get('reasoning_content')
            parts['conversation'] += len(content) + (len(json.dumps(requested, ensure_ascii=False)) if requested else 0)
            parts['conversation'] += len(reasoning) if isinstance(reasoning, str) else 0
    call.input_chars = parts
    call.prompt_id, call.tools_id = design.add('\n\n'.join(system), tools)


def _parse_response(call: LlmCall, body: bytes):
    """Assistant text and tool calls from a Chat Completions JSON or SSE response."""
    text = body.decode(errors='replace')
    payloads = [line[5:].strip() for line in text.splitlines() if line.startswith('data:')] or [text]
    calls: list[dict] = []
    for payload in payloads:
        try:
            item = json.loads(payload)
        except json.JSONDecodeError:
            continue
        choices = item.get('choices') if isinstance(item, dict) else None
        if not choices or not isinstance(choices[0], dict):
            continue
        part = choices[0].get('delta') or choices[0].get('message') or {}
        call.text += part.get('content') or ''
        for delta in part.get('tool_calls') or []:
            # Same rule as the device: without `index` a new id opens a call, an id-less fragment continues the last.
            index = delta.get('index')
            if not isinstance(index, int):
                ids = [slot['id'] for slot in calls]
                index = (ids.index(delta['id']) if delta['id'] in ids else len(calls)) if delta.get('id') \
                    else max(len(calls) - 1, 0)
            calls.extend(dict(id='', name='', arguments='') for _ in range(index + 1 - len(calls)))
            slot, function = calls[index], delta.get('function') or {}
            slot['id'] = delta.get('id') or slot['id']
            slot['name'] = slot['name'] or function.get('name') or ''
            slot['arguments'] += function.get('arguments') or ''
    call.tool_calls = calls


class LlmProxy:
    """Forwards every request path to the upstream origin; calls, faults and pages are reset per task, the design
    store not."""

    def __init__(self, port: int, upstream: str):
        address = urllib.parse.urlsplit(upstream)
        if address.scheme not in {'http', 'https'} or not address.netloc:
            raise ValueError(f'Unsupported LLM base URL: {upstream}')
        self.upstream, self.prefix = address, address.path.rstrip('/')
        self.restore_error = ''
        self.public_url = ''  # how the device reaches this proxy, set once routed
        self.pages: dict[str, bytes] = {}
        self.design = DesignStore()
        self.lock = threading.Condition()
        self.faults: list[dict] = []
        self.calls: list[LlmCall] = []
        self.begin_task([])
        proxy = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = 'HTTP/1.1'
            timeout = SOCKET_TIMEOUT_S

            def do_POST(self):
                proxy.handle(self)

            do_GET = do_POST

            def log_message(self, *args):
                pass

        self.server = ThreadingHTTPServer(('0.0.0.0', port), Handler)
        self.server.daemon_threads = True
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    def start(self):
        self.thread.start()

    def stop(self):
        self.server.shutdown()
        self.server.server_close()

    def begin_task(self, faults: list[dict], pages: dict[str, str] | None = None):
        with self.lock:
            self.faults = [dict(f, remaining=f.get('count', 1)) for f in faults]
            self.calls = []
            self.accepted_requests = 0
            self.pages = {name: text.encode() for name, text in (pages or {}).items()}

    def page_url(self, name: str) -> str:
        return f'{self.public_url}{PAGE_PREFIX}{urllib.parse.quote(name)}'

    def _serve_page(self, request: BaseHTTPRequestHandler, name: str):
        page = self.pages.get(name)
        request.send_response(200 if page is not None else 404)
        request.send_header('Content-Type', 'text/html; charset=utf-8')
        request.send_header('Content-Length', str(len(page or b'')))
        request.end_headers()
        request.wfile.write(page or b'')

    def end_task(self, settle_s: float) -> tuple[dict, list[LlmCall]]:
        """Usage counters and the task's calls, after waiting up to settle_s for calls still running."""
        calls = self.settled_calls(time.time(), settle_s)
        totals = dict(llm_requests=len(calls), faults_injected=sum(bool(c.fault) for c in calls),
                      upstream_errors=sum(bool(c.error) for c in calls),
                      request_errors=sum(bool(c.request_error) for c in calls))
        for key in USAGE_KEYS:
            totals[key] = sum(c.usage[key] for c in calls)
        return totals, calls

    def settled_calls(self, before: float, timeout_s: float) -> list[LlmCall]:
        """The task's calls once every call that arrived by `before` (time.time()) has finished."""
        deadline = time.monotonic() + timeout_s
        with self.lock:
            while any(not c.done and c.started <= before for c in self.calls):
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    break
                self.lock.wait(remaining)
            return list(self.calls)

    def _take_fault(self, index: int) -> dict:
        for fault in self.faults:
            if fault['remaining'] > 0 and index > fault.get('after_requests', 0):
                fault['remaining'] -= 1
                return fault
        return {}

    def handle(self, request: BaseHTTPRequestHandler):
        path = urllib.parse.urlsplit(request.path).path
        if request.command == 'GET' and path.startswith(PAGE_PREFIX):
            self._serve_page(request, urllib.parse.unquote(path[len(PAGE_PREFIX):]))
            return
        begin, captured = time.monotonic(), bytearray()
        call = LlmCall(started=time.time(), trace=_parse_trace(request.headers.get(TRACE_HEADER, '')))
        with self.lock:
            task_calls = self.calls
            task_calls.append(call)
        try:
            chat_request = request.command == 'POST' and path.endswith(CHAT_COMPLETIONS_PATH)
            body = self._read_body(request, call, length_required=chat_request)
            if chat_request:
                _parse_request(call, body, self.design)
            with self.lock:
                fault = {}
                if task_calls is self.calls:
                    self.accepted_requests += 1
                    fault = self._take_fault(self.accepted_requests)
            if 'status' in fault:
                call.status, call.fault = fault['status'], 'status'
                payload = json.dumps(dict(error=dict(message='agent_eval injected fault', type='injected'))).encode()
                request.send_response(fault['status'])
                request.send_header('Content-Type', 'application/json')
                request.send_header('Content-Length', str(len(payload)))
                request.end_headers()
                request.wfile.write(payload)
                return
            if 'delay_ms' in fault:
                call.fault = 'delay_ms'
                time.sleep(fault['delay_ms'] / 1000)
            self._forward(request, body, call, fault, begin, captured)
        except _RequestError as err:
            self._reject_request(request, call, err)
        except (OSError, http.client.HTTPException) as err:
            call.error = type(err).__name__
            request.close_connection = True
        finally:
            call.duration_ms = round((time.monotonic() - begin) * 1000)
            call.usage = _usage(bytes(captured))
            _parse_response(call, bytes(captured))
            if call.tools_id:
                parameters = tool_parameters(self.design.tool_sets.get(call.tools_id, []))
                for requested in call.tool_calls:
                    requested['arg_error'] = argument_error(requested['name'], requested['arguments'], parameters)
            with self.lock:
                call.done = True
                self.lock.notify_all()

    @staticmethod
    def _read_body(request: BaseHTTPRequestHandler, call: LlmCall, *, length_required: bool) -> bytes:
        length = request.headers.get('Content-Length')
        if length is None:
            if length_required:
                raise _RequestError(HTTPStatus.LENGTH_REQUIRED, 'missing_content_length',
                                    'Content-Length is required for Chat Completions')
            return b''
        if not length.strip().isdecimal():
            raise _RequestError(HTTPStatus.BAD_REQUEST, 'invalid_content_length', 'Expected a nonnegative Content-Length')
        call.content_length = int(length)

        body = bytearray()
        started = time.monotonic()
        try:
            while len(body) < call.content_length:
                chunk = request.rfile.read1(min(READ_CHUNK, call.content_length - len(body)))
                if not chunk:
                    raise _RequestError(HTTPStatus.REQUEST_TIMEOUT, 'incomplete_request_body',
                                        'Connection ended before Content-Length bytes arrived')
                body.extend(chunk)
        except OSError as err:
            code = 'request_body_timeout' if isinstance(err, TimeoutError) else 'request_body_read_failed'
            raise _RequestError(HTTPStatus.REQUEST_TIMEOUT, code, 'Failed to read the request body') from None
        finally:
            call.received_body_bytes = len(body)
            call.body_read_ms = round((time.monotonic() - started) * 1000)
        return bytes(body)

    @staticmethod
    def _reject_request(request: BaseHTTPRequestHandler, call: LlmCall, err: _RequestError):
        call.request_error = err.code
        call.request_error_status = int(err.status)
        request.close_connection = True
        payload = json.dumps({'error': {'type': 'proxy_request', 'code': err.code, 'message': str(err)}}).encode()
        try:
            request.send_response(err.status)
            request.send_header('Content-Type', 'application/json')
            request.send_header('Content-Length', str(len(payload)))
            request.send_header('Connection', 'close')
            request.end_headers()
            request.wfile.write(payload)
        except OSError:
            # The peer may have already closed. Keep the original ingress error.
            pass

    def _forward(self, request: BaseHTTPRequestHandler, body: bytes, call: LlmCall, fault: dict, begin: float,
                 captured: bytearray):
        connection_type = http.client.HTTPSConnection if self.upstream.scheme == 'https' else http.client.HTTPConnection
        upstream = connection_type(self.upstream.netloc, timeout=SOCKET_TIMEOUT_S)
        try:
            headers = {k: v for k, v in request.headers.items() if k.lower() not in HOP_HEADERS}
            upstream.request(request.command, request.path, body=body or None, headers=headers)
            response = upstream.getresponse()
            call.status = response.status
            request.send_response(response.status)
            for key, value in response.getheaders():
                if key.lower() not in HOP_HEADERS:
                    request.send_header(key, value)
            request.send_header('Transfer-Encoding', 'chunked')
            request.end_headers()
            limit = fault.get('drop_after_bytes')
            while chunk := response.read1(READ_CHUNK):
                if call.first_chunk_ms is None:
                    call.first_chunk_ms = round((time.monotonic() - begin) * 1000)
                if limit is not None and len(captured) + len(chunk) > limit:
                    call.fault = 'drop_after_bytes'
                    chunk = chunk[:max(limit - len(captured), 0)]
                    request.wfile.write(b'%x\r\n%s\r\n' % (len(chunk), chunk) if chunk else b'')
                    request.close_connection = True
                    return
                captured += chunk
                request.wfile.write(b'%x\r\n%s\r\n' % (len(chunk), chunk))
                request.wfile.flush()
            request.wfile.write(b'0\r\n\r\n')
        finally:
            upstream.close()


def host_address_for(device: EdgeAgent) -> str:
    """Local address the device can reach, from the route used towards it."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.connect((urllib.parse.urlsplit(device.base).hostname, 80))
        return probe.getsockname()[0]


def set_llm_route(device: EdgeAgent, base_url: str, trace: str):
    operation = device.request('POST', '/api/config', {'llm_base_url': base_url, TRACE_SETTING: trace})
    deadline = time.monotonic() + CONFIG_APPLY_TIMEOUT_S
    while not operation.get('done'):
        if time.monotonic() >= deadline:
            raise DeviceError('LLM route change was not applied in time')
        time.sleep(0.5)
        operation = device.request('GET', f'/api/config/operations?operation_id={operation["operation_id"]}')
    if not operation.get('ok'):
        raise DeviceError(f'LLM route change failed: {operation.get("error")}')


@contextmanager
def routed_through_proxy(device: EdgeAgent, port: int):
    """Point the device LLM at a local proxy with trace headers on; always restore both settings."""
    config = device.request('GET', '/api/config')
    if TRACE_SETTING not in config:
        raise DeviceError(f'firmware lacks the {TRACE_SETTING} setting; flash a newer build to use the LLM proxy')
    original, original_trace = config['llm_base_url'], config[TRACE_SETTING]
    proxy = LlmProxy(port, original)
    proxy.start()
    try:
        proxy.public_url = f'http://{host_address_for(device)}:{port}'
        set_llm_route(device, proxy.public_url + proxy.prefix, 'true')
        print(f'LLM routed through proxy; original base URL: {original}', flush=True)
        yield proxy
    finally:
        try:
            set_llm_route(device, original, original_trace)
        except (DeviceError, OSError) as err:
            proxy.restore_error = (f'restore the device settings llm_base_url={original} '
                                   f'{TRACE_SETTING}={original_trace} manually: {err}')
            print(f'WARNING: {proxy.restore_error}', file=sys.stderr)
        finally:
            proxy.stop()
