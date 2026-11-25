#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Exercise uploads, real Lua jobs, references and scope boundaries on a device."""
from __future__ import annotations
import argparse
import json
from pathlib import Path
import time
import urllib.request
import zlib
from client import DeviceMCP


def verify(url: str, report: Path, rounds: int):
    client, stranger = DeviceMCP(url), DeviceMCP(url)
    checks, paths = [], []
    started = time.time()
    def status():
        with urllib.request.urlopen(client.status_url, timeout=3) as response:
            return json.load(response)
    before = status()
    output = dict(started_at_unix=started, before=before, checks=checks)
    def check(name, condition):
        if not condition:
            raise AssertionError(name)
        checks.append(name)
    def script(name, source):
        uploaded = client.upload(name, source, chunk_bytes=37)
        paths.append(uploaded['path'])
        return uploaded['path']
    try:
        tools = client.rpc('tools/list')['tools']
        check('typed development tool discovery', any(t['name']=='lua.start' and t['inputSchema']['properties']['args']['type']=='object' for t in tools))
        guide_resource = client.rpc('resources/read', dict(uri='espclaw://lua/guide'))
        check('guide resource', bool(guide_resource['contents'][0]['text']))
        doc_resource = client.rpc('resources/read', dict(uri='espclaw://lua/docs/runtime'))
        check('module documentation resource', 'runtime.' in doc_resource['contents'][0]['text'])
        check('job list uses structured object', isinstance(client.call('lua.jobs')['jobs'], list))
        guide = client.call('device.describe')
        capabilities = client.call('lua.modules')
        modules = capabilities['modules']
        check('actual runtime budgets are discoverable', int(capabilities['limits']['max_concurrent']) > 0 and int(capabilities['limits']['max_vm_bytes']) > 0)
        check('bootstrap without executing user Lua', bool(guide['guide']) and any(m['name'] == 'runtime' for m in modules))
        reference = client.call('lua.reference', dict(module='runtime'))
        check('firmware-matched module documentation', 'runtime.' in reference['text'] and len(reference['sha256']) == 64)
        catalogue = client.call('lua.reference', dict(kind='index'))
        check('bounded reference catalogue', bool(catalogue['references']))
        example_entries = []
        position = 0
        for _ in range(32):
            page = client.call('lua.reference', dict(module='storage', kind='index', offset=position))
            example_entries.extend(e for e in page['references'] if e['kind'] == 'example')
            if not page['has_more']:
                break
            position = page['next_offset']
        check('module examples are discoverable', bool(example_entries))
        example = client.call('lua.reference', dict(kind='example', path=example_entries[0]['path']))
        check('example content read without execution', bool(example['text']))
        source = "print('你好 MCP'); return {answer=args.value+1}"
        path = script('echo.lua', source)
        check('syntax preflight', client.call('lua.check', dict(path=path))['valid'])
        check('bad syntax is reported', 'error' in client.call('lua.check', dict(path=script('invalid.lua', 'not valid Lua !')), allow_error=True))
        for i in range(rounds):
            receipt = client.call('lua.start', dict(path=path, args=dict(value=i), timeout_ms=2000))
            check(f'async receipt {i}', receipt['status'] == 'accepted')
            job = client.wait(receipt['job_id'])
            check(f'structured result {i}', job['status'] == 'done' and job['value']['answer'] == i + 1)
        large_source = 'return 7\n--' + '文' * 6000 + '\n'
        published = client.upload('chunked.lua', large_source)
        paths.append(published['path'])
        check('script larger than wire request uploaded in chunks', published['next_offset'] == len(large_source.encode()))
        check('uploaded source CRC32', published['crc32'] == f'{zlib.crc32(large_source.encode()):08x}')
        check('chunked script preflight', client.call('lua.check', dict(path=published['path']))['valid'])
        logs = client.call('lua.logs', dict(job_id=receipt['job_id']))
        check('UTF-8 logs and cursor', '你好 MCP' in logs['log'] and isinstance(logs['log_next_seq'], str))
        check('incremental log cursor', client.call('lua.logs', dict(job_id=receipt['job_id'], since_seq=logs['log_next_seq']))['log'] == '')
        loop = script('loop.lua', "local d=require('delay'); while true do print('tick'); d.delay_ms(20) end")
        jobs = [client.call('lua.start', dict(path=loop, timeout_ms=0))['job_id'] for _ in range(4)]
        time.sleep(.15)
        output['saturated'] = status()
        check('all worker slots occupied', all(client.call('lua.jobs', dict(job_id=j))['status'] == 'running' for j in jobs))
        check('worker overload is explicit', 'error' in client.call('lua.start', dict(path=loop), allow_error=True))
        check('module inspection while saturated', bool(client.call('lua.modules')['modules']))
        check('documentation while saturated', bool(client.call('lua.reference', dict(module='delay'))['text']))
        check('cross-session log access denied', 'error' in stranger.call('lua.logs', dict(job_id=jobs[0]), allow_error=True))
        check('cross-session cancellation denied', 'error' in stranger.call('lua.cancel', dict(job_id=jobs[0]), allow_error=True))
        check('cross-session source execution denied', 'error' in stranger.call('lua.start', dict(path=path), allow_error=True))
        for job_id in jobs:
            client.call('lua.cancel', dict(job_id=job_id))
        check('all cancelled jobs cleaned up', all(client.wait(j)['status'] == 'stopped' for j in jobs))
        timeout_path = script('timeout.lua', 'while true do end')
        job_id = client.call('lua.start', dict(path=timeout_path, timeout_ms=50))['job_id']
        check('deadline enforced', client.wait(job_id)['status'] == 'timeout')
        error_path = script('error.lua', "local function fail() error('EXPECTED') end; fail()")
        job_id = client.call('lua.start', dict(path=error_path))['job_id']
        failed = client.wait(job_id)
        check('runtime traceback preserved', failed['status'] == 'failed' and 'EXPECTED' in failed['error']['message'])
        large_path = script('large.lua', "return string.rep('大',5000)")
        job_id = client.call('lua.start', dict(path=large_path))['job_id']
        check('large result reference', 'result_ref' in client.wait(job_id))
        offset, pieces = 0, []
        for _ in range(64):
            page = client.call('lua.result', dict(job_id=job_id, offset=offset, max_bytes=127))
            pieces.append(page['text'])
            check('result pagination advances', page['next_offset'] > offset)
            offset = page['next_offset']
            if not page['has_more']:
                break
        else:
            # Read the remaining bytes with larger pages, preserving UTF-8 boundaries.
            while True:
                page = client.call('lua.result', dict(job_id=job_id, offset=offset, max_bytes=4096))
                pieces.append(page['text']); offset = page['next_offset']
                if not page['has_more']: break
        check('large UTF-8 result reconstructed', json.loads(''.join(pieces)) == '大' * 5000)
        check('cross-session result denied', 'error' in stranger.call('lua.result', dict(job_id=job_id), allow_error=True))
        check('path traversal rejected', 'error' in client.call('lua.upload', dict(name='../bad.lua', content='return 1'), allow_error=True))
        try:
            client.call('lua.logs', dict(job_id=job_id, max_bytes=1.5))
            raise AssertionError('fractional limit accepted')
        except ValueError:
            checks.append('typed argument validation')
        # Session deletion must cancel accepted work; a broken POST alone does not.
        stray = stranger.upload('delete.lua', "local d=require('delay'); while true do d.delay_ms(20) end")
        stranger.call('lua.start', dict(path=stray['path'], timeout_ms=0))
        stranger.close()
        time.sleep(.15)
        for path in paths:
            client.call('lua.remove', dict(path=path))
        output.update(ok=True, after=status(), modules=len(modules), timings=client.timings)
        check('unchanged Boot ID', output['after']['boot_id'] == before['boot_id'])
    except BaseException as error:
        output.update(ok=False, error=f'{type(error).__name__}: {error}', timings=client.timings)
        raise
    finally:
        output['duration_seconds'] = time.time() - started
        report.parent.mkdir(parents=True, exist_ok=True)
        report.write_text(json.dumps(output, ensure_ascii=False, indent=2) + '\n')
        client.close()
        stranger.close()
    print(f'PASS: {len(checks)} checks; report: {report}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('url')
    parser.add_argument('--report', type=Path, required=True)
    parser.add_argument('--rounds', type=int, default=20)
    args = parser.parse_args()
    verify(args.url, args.report, args.rounds)
