#!/usr/bin/env python3
"""Exercise WebIM with real WebSockets and LLM turns on a connected device.

Run with this board's .deps/host-env/bin/python (aiohttp is provided by Iris).
Each successful round removes only its own session, releasing its LLM socket.
On failure, preserve that round's session and collect_diagnostics.py evidence.
"""
import argparse
import asyncio
import json
from pathlib import Path
import time
import uuid

import aiohttp


async def exercise(args, report):
    timeout = aiohttp.ClientTimeout(total=15)
    async with aiohttp.ClientSession(timeout=timeout) as client:
        async def request(method, path, **kwargs):
            async with client.request(method, args.url.rstrip('/') + path, **kwargs) as response:
                text = await response.text()
                if response.status >= 400:
                    raise RuntimeError(f'{method} {path}: HTTP {response.status}: {text}')
                return json.loads(text)

        initial = await request('GET', '/api/status')
        report['boot_id'] = initial['boot_id']

        async def check_status():
            status = await request('GET', '/api/status')
            if status['boot_id'] != report['boot_id']:
                raise RuntimeError('Device rebooted during the test')
            if not status['runtime_ready']:
                raise RuntimeError('Application runtime became unavailable')
            return status

        for index in range(args.rounds):
            started = time.monotonic()
            session = (await request('POST', '/api/webim/sessions'))['session']
            report['sessions'].append(session)
            await request('PATCH', f'/api/webim/sessions/{session}', json={'title': f'WebIM regression {index + 1}'})
            # Use one slot so the operator's browser can remain connected when
            # CONFIG_APP_HTTP_WS_CLIENTS=2. Re-subscribe below to test generations.
            async with client.ws_connect(args.url.rstrip('/') + '/ws/webim') as stream:
                async def receive_type(expected):
                    deadline = time.monotonic() + 10
                    while time.monotonic() < deadline:
                        event = await stream.receive_json(timeout=max(0.1, deadline - time.monotonic()))
                        if event.get('type') == expected:
                            return event
                    raise TimeoutError(f'No {expected} WebSocket event')

                await stream.send_json({'type': 'subscribe', 'scope': 'webim', 'session': session})
                await receive_type('subscribed')
                message = ('请调用 lua_exec，执行 return require("system").info{sections={"memory"}}，然后简短回复 OK。'
                           if index % 3 == 2 else '你好，请只回复：你好。')
                receipt = await request('POST', '/api/webim/send', json={
                    'session': session, 'client_message_id': uuid.uuid4().hex, 'text': message, 'files': [],
                })
                assert receipt['state'] == 'queued', receipt
                kinds = []
                changed = 0
                deadline = time.monotonic() + args.turn_timeout
                while time.monotonic() < deadline:
                    await check_status()
                    try:
                        incoming = await stream.receive(timeout=3)
                    except asyncio.TimeoutError:
                        continue
                    if incoming.type != aiohttp.WSMsgType.TEXT:
                        raise RuntimeError(f'WebSocket closed: {incoming.type}')
                    event = json.loads(incoming.data)
                    if event.get('type') == 'sessions.changed':
                        changed += 1
                    if event.get('type') != 'agent.event':
                        continue
                    kinds.append(event['kind'])
                    if event['kind'] == 'error':
                        raise RuntimeError(f'Agent failed: {event.get("text", "")}')
                    if event['kind'] == 'turn.ended':
                        break
                else:
                    raise TimeoutError(f'Agent turn did not finish within {args.turn_timeout}s')
                history = await request('GET', f'/api/webim/sessions/{session}/messages')
                messages = history['messages']
                assert any(item['role'] == 'user' for item in messages), history
                assert any(item['role'] == 'assistant' and item.get('text') for item in messages), history
                assert 'turn.started' in kinds and 'output.delta' in kinds and 'turn.ended' in kinds, kinds
                if index % 3 == 2:
                    assert 'tool.started' in kinds and 'tool.finished' in kinds, kinds
                # A global subscription must also receive catalog invalidation.
                await stream.send_json({'type': 'subscribe', 'scope': 'webim'})
                await receive_type('subscribed')
                await request('PATCH', f'/api/webim/sessions/{session}', json={'title': f'WebIM regression {index + 1} done'})
                await receive_type('sessions.changed')
            await request('DELETE', f'/api/webim/sessions/{session}')
            report['removed_sessions'].append(session)
            status = await check_status()
            row = {'round': index + 1, 'elapsed_s': round(time.monotonic() - started, 2),
                   'event_kinds': kinds, 'session_notices': changed, 'memory': status.get('memory')}
            report['rounds'].append(row)
            print(json.dumps(row, ensure_ascii=False), flush=True)
        report['final_status'] = await check_status()
        report['test_sessions_removed'] = True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('url', help='Device base URL, such as http://192.168.1.229')
    parser.add_argument('--rounds', type=int, default=10)
    parser.add_argument('--turn-timeout', type=float, default=90)
    parser.add_argument('--report', type=Path, required=True)
    args = parser.parse_args()
    if args.rounds < 1 or args.turn_timeout <= 0:
        parser.error('rounds and turn-timeout must be positive')
    report = {'sessions': [], 'removed_sessions': [], 'rounds': [], 'passed': False, 'test_sessions_removed': False}
    try:
        asyncio.run(exercise(args, report))
        report['passed'] = True
    except Exception as error:
        report['error'] = f'{type(error).__name__}: {error}'
        raise
    finally:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n')


if __name__ == '__main__':
    main()
