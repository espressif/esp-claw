#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Measure heap, task stacks and CPU counters through board-owned Iris diagnostics."""
from __future__ import annotations
import argparse
import base64
import json
from pathlib import Path
import struct
import subprocess
import sys
import time
from client import DeviceMCP


def collect(wrapper: Path, device_id: str, url: str | None, seconds: float, report: Path):
    def iris(*parts):
        process = subprocess.run([sys.executable, str(wrapper), '--json', 'iris', *parts,
                                  '--device-id', device_id], check=True, capture_output=True, text=True, timeout=25)
        return json.loads(process.stdout)
    def tasks():
        offset, generation, rows = 0, 0, []
        for _ in range(32):
            reply = iris('rpc', '0x434c', '2', '--payload-hex', struct.pack('<II', offset, generation).hex())
            page = json.loads(base64.b64decode(reply['response']['payload_base64']))
            rows.extend(page['tasks'])
            offset, generation = page['next'], page['snapshot']
            if not offset:
                return dict(tasks=rows, runtime_total=page['runtime_total'], uptime_ms=page['uptime_ms'])
        raise RuntimeError('Task pagination did not terminate')
    client = DeviceMCP(url) if url else None
    before_heap = iris('memory')
    before = tasks()
    count, latencies = 0, []
    deadline = time.monotonic() + seconds
    try:
        while time.monotonic() < deadline:
            if client:
                started = time.monotonic()
                client.call('lua.jobs')
                latencies.append((time.monotonic() - started) * 1000)
                count += 1
            time.sleep(.2 if client else .1)
        after = tasks()
        after_heap = iris('memory')
        old = {task['id']: task for task in before['tasks']}
        elapsed = after['runtime_total'] - before['runtime_total']
        task_deltas = []
        for task in after['tasks']:
            previous = old.get(task['id'])
            if previous and elapsed > 0 and task['runtime'] >= previous['runtime']:
                task_deltas.append(dict(id=task['id'], name=task['name'],
                                        percent_one_core=100 * (task['runtime'] - previous['runtime']) / elapsed,
                                        stack_free_min_bytes=task['stack_free']))
        value = dict(device_id=device_id, mode='poll_5hz' if client else 'idle',
                     before_heap=before_heap, after_heap=after_heap,
                     before_tasks=before, after_tasks=after, task_cpu=task_deltas,
                     requests=count, request_latencies_ms=latencies,
                     elapsed_device_ms=after['uptime_ms'] - before['uptime_ms'])
        report.parent.mkdir(parents=True, exist_ok=True)
        report.write_text(json.dumps(value, indent=2) + '\n')
        print(json.dumps(dict(report=str(report), tasks=len(after['tasks']), requests=count,
                              http_cpu=sum(t['percent_one_core'] for t in task_deltas if t['name']=='httpd'))))
    finally:
        if client:
            client.close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--iris-wrapper', type=Path, required=True)
    parser.add_argument('--device-id', required=True)
    parser.add_argument('--url', help='Also poll MCP jobs at up to 5 Hz')
    parser.add_argument('--seconds', type=float, default=10)
    parser.add_argument('--report', type=Path, required=True)
    args = parser.parse_args()
    collect(args.iris_wrapper.resolve(), args.device_id, args.url, args.seconds, args.report)
