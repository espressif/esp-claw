#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Small standard-library client for the device's 2025 Streamable HTTP profile."""
from __future__ import annotations
import argparse
import json
import time
import urllib.request
import urllib.parse


class DeviceMCP:
    def __init__(self, url: str, timeout: float = 5):
        address = urllib.parse.urlsplit(url)
        host = address.hostname
        if not host or address.scheme not in {'http', 'https'}:
            raise ValueError('Expected an HTTP(S) device URL')
        authority = f'[{host}]' if ':' in host else host
        self.status_url = urllib.parse.urlunsplit((address.scheme, authority, '/api/status', '', ''))
        port = address.port or 18791
        self.url = urllib.parse.urlunsplit((address.scheme, f'{authority}:{port}', '/mcp', '', ''))
        self.timeout = timeout
        self.session = None
        self.request_id = 0
        self.protocol = '2025-11-25'
        self.timings = []
        self.rpc('initialize', dict(protocolVersion=self.protocol, capabilities={},
                                   clientInfo=dict(name='esp-claw-device-tools', version='1')))
        self.rpc('notifications/initialized', notification=True)

    def rpc(self, method: str, params: dict | None = None, *, notification: bool = False):
        body = dict(jsonrpc='2.0', method=method)
        if not notification:
            self.request_id += 1
            body['id'] = self.request_id
        if params is not None:
            body['params'] = params
        headers = {'Content-Type': 'application/json', 'Accept': 'application/json, text/event-stream'}
        if self.session:
            headers.update({'Mcp-Session-Id': self.session, 'MCP-Protocol-Version': self.protocol})
        request = urllib.request.Request(self.url, json.dumps(body, ensure_ascii=False).encode(), headers)
        started = time.monotonic()
        # Mutations are never retried: a lost response can follow acceptance.
        with urllib.request.urlopen(request, timeout=self.timeout) as response:
            self.session = response.headers.get('Mcp-Session-Id', self.session)
            data = response.read()
        self.timings.append(dict(method=method, tool=(params or {}).get('name'), milliseconds=(time.monotonic() - started) * 1000))
        if not data:
            return None
        result = json.loads(data)
        if 'error' in result:
            raise ValueError(result['error'])
        return result['result']

    def call(self, name: str, arguments: dict | None = None, *, allow_error: bool = False):
        result = self.rpc('tools/call', dict(name=name, arguments=arguments or {}))
        if result.get('isError') and not allow_error:
            raise RuntimeError(result.get('structuredContent', result))
        value = result['structuredContent']
        if not isinstance(value, dict):
            raise ValueError('2025 MCP structuredContent must be an object')
        return value

    def upload(self, name: str, source: str, chunk_bytes: int = 4096):
        # Split on Python character boundaries, but offsets remain UTF-8 byte counts.
        chunks, chunk, size = [], '', 0
        for char in source:
            width = len(char.encode())
            if size + width > chunk_bytes:
                chunks.append(chunk)
                chunk, size = '', 0
            chunk += char
            size += width
        chunks.append(chunk)
        offset = 0
        for i, chunk in enumerate(chunks):
            result = self.call('lua.upload', dict(name=name, content=chunk, offset=offset, final=i == len(chunks) - 1))
            offset = result['next_offset']
        return result

    def wait(self, job_id: str, timeout: float = 5):
        deadline = time.monotonic() + timeout
        while True:
            job = self.call('lua.jobs', dict(job_id=job_id), allow_error=True)
            if job.get('status') in {'done', 'failed', 'timeout', 'stopped'}:
                return job
            if time.monotonic() >= deadline:
                raise TimeoutError(f'Job still active: {job_id}')
            time.sleep(.03)

    def close(self):
        if self.session:
            request = urllib.request.Request(self.url, method='DELETE', headers={
                'Mcp-Session-Id': self.session, 'MCP-Protocol-Version': self.protocol})
            with urllib.request.urlopen(request, timeout=self.timeout) as response:
                response.read()
            self.session = None


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('url')
    parser.add_argument('tool', nargs='?')
    parser.add_argument('arguments', nargs='?', default='{}')
    args = parser.parse_args()
    client = DeviceMCP(args.url)
    try:
        value = client.call(args.tool, json.loads(args.arguments)) if args.tool else client.rpc('tools/list')
        print(json.dumps(value, ensure_ascii=False, indent=2))
    finally:
        client.close()
