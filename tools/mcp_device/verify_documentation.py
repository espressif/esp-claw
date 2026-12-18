#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Verify document discovery and build the returned photo App on a real device."""
import argparse
import base64
import hashlib
from io import BytesIO
import json
from pathlib import Path
import time
from urllib.error import HTTPError
from urllib.parse import quote, urlencode
from urllib.request import Request, urlopen

from PIL import Image, ImageChops, ImageOps, ImageStat

from client import DeviceMCP


def verify(url: str, photo: Path, report: Path):
    result = dict(ok=False, checks=[])
    client = DeviceMCP(url, timeout=10)
    app_id = 'docs_photo_' + str(time.time_ns())[-12:]
    installed = None
    job = None
    capture = f'/{app_id}.png'
    base = client.status_url.removesuffix('/api/status')
    files_url = base + '/files' + quote(capture)

    def check(name, condition):
        assert condition, name
        result['checks'].append(name)

    def resource(uri):
        return client.rpc('resources/read', dict(uri=uri))['contents'][0]['text']

    def list_apps():
        return {app['app_id'] for app in client.call('app.list')['apps']}

    def boot_id():
        with urlopen(client.status_url, timeout=10) as response:
            return json.load(response)['boot_id']

    def upload(path, encoding, content, limit):
        raw = content if isinstance(content, bytes) else content.encode('utf-8')
        offset = 0
        while offset < len(raw):
            end = min(offset + limit, len(raw))
            payload = raw[offset:end]
            data = base64.b64encode(payload).decode('ascii') if encoding == 'base64' else payload.decode('utf-8')
            receipt = client.call('app.upload', dict(app_id=app_id, path=path, encoding=encoding,
                content=data, offset=offset, final=end == len(raw)))
            assert receipt['next_offset'] == end and receipt['complete'] == (end == len(raw)), path
            offset = receipt['next_offset']

    def wait_for_log(marker):
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            logs = client.call('app.logs', dict(job_id=job))['log']
            if marker in logs:
                return logs
            state = client.call('app.status', dict(job_id=job))
            if state['status'] in {'done', 'failed', 'stopped', 'timeout'}:
                raise RuntimeError(f'App ended before ready: {state}')
            time.sleep(.1)
        raise TimeoutError(marker)

    original = None
    try:
        before = boot_id()
        original = list_apps()
        check('test id is unused', app_id not in original)
        listing = client.rpc('resources/list')
        templates = client.rpc('resources/templates/list')
        check('separate MCP resource and template lists', set(listing) == {'resources'} and
              set(templates) == {'resourceTemplates'})
        resources = {entry['uri'] for entry in listing['resources']}
        check('App references discovered', {f'espclaw://app/{topic}' for topic in ['spec', 'guide', 'example', 'quickstart']} <= resources)
        for module in ('display', 'storage', 'ir'):
            full = resource(f'espclaw://lua/docs/{module}')
            first = client.call('lua.reference', dict(module=module, kind='doc'))
            check(f'full {module} resource matches indexed version', len(full.encode()) > 8192 and first['has_more'] and
                  hashlib.sha256(full.encode()).hexdigest() == first['sha256'])

        project = json.loads(resource('espclaw://app/quickstart'))
        check('same quickstart available to tools-only clients', project == client.call('app.reference', dict(topic='quickstart')))
        for reference in project['references']:
            module, section = reference['module'], reference['section']
            uri = f'espclaw://lua/docs/{module}/sections'
            toc = json.loads(resource(uri))
            listing = client.call('lua.reference', dict(module=module, kind='sections'))
            check(f'{module} section listed: {section}', toc == listing and any(row['id'] == section for row in toc['sections']))
            text = resource(f'{uri}/{section}')
            page = client.call('lua.reference', dict(reference, max_bytes=127))
            check(f'{module} section relative cursor: {section}', page['has_more'] and
                  text.encode().startswith(page['text'].encode()) and page['next_offset'] == len(page['text'].encode()))
            rest = client.call('lua.reference', dict(reference, offset=page['next_offset']))
            check(f'{module} section resource equals tool pages: {section}', not rest['has_more'] and
                  page['text'] + rest['text'] == text and len(text.encode()) == page['section']['bytes'])

        preflight = {step['tool']: client.call(step['tool'], step['arguments']) for step in project['preflight']}
        actual_modules = {module['name'] for module in preflight['lua.modules']['modules']}
        check('required modules present', set(project['required_modules']) <= actual_modules)
        check('display probe available when idle', preflight['lua.probe']['state'] == 'available')
        limits = project['upload']
        photo_bytes = photo.read_bytes()
        with Image.open(BytesIO(photo_bytes)) as source:
            check('input is JPEG within the upload limit', source.format == 'JPEG' and 8192 < len(photo_bytes) <= limits['file_max_bytes'])
            source_image = source.convert('RGB')
        client.call('app.begin', dict(app_id=app_id))
        limit = limits['chunk_max_decoded_bytes']
        for file in project['files']:
            path, encoding = file['path'], file['encoding']
            if path == 'launcher.json':
                manifest = json.loads(file['content'])
                manifest['id'] = app_id
                # Exercise the returned repair hint before restoring the template manifest.
                wrong_manifest = dict(manifest, icon='assets/missing.jpg')
                upload(path, encoding, json.dumps(wrong_manifest), limit)
                continue
            value = photo_bytes if file.get('input') == 'local_jpeg' else file['content']
            upload(path, encoding, value, limit)
        rejected = client.call('app.validate', dict(app_id=app_id), allow_error=True)['error']
        check('missing referenced icon names field, path and repair', rejected['code'] == 'invalid_package' and
              rejected['field'] == 'icon' and rejected['path'] == 'assets/missing.jpg' and 'omit icon' in rejected['message'])
        upload('launcher.json', 'utf8', json.dumps(manifest), limit)
        revision = client.call('app.validate', dict(app_id=app_id))['revision']
        client.call('app.install', dict(app_id=app_id, revision=revision))
        installed = revision
        root = client.call('device.describe')['data_root']
        job = client.call('app.start', dict(app_id=app_id, args=dict(capture_path=root + capture)))['job_id']
        logs = wait_for_log(project['ready_log'])
        check('photo is presented and captured by the App', project['capture_log'] in logs and root + capture in logs)
        check('display probe detects the running App', client.call('lua.probe', dict(topic='display'))['state'] == 'busy')
        with urlopen(files_url, timeout=20) as response:
            screenshot = response.read()
        screenshot_path = report.with_suffix('.png')
        screenshot_path.write_bytes(screenshot)
        with Image.open(BytesIO(screenshot)) as frame:
            expected = ImageOps.contain(source_image, frame.size)
            x = (frame.width - expected.width) // 2
            y = (frame.height - expected.height) // 2
            actual = frame.crop((x, y, x + expected.width, y + expected.height)).convert('RGB')
            difference = ImageChops.difference(actual.resize((32, 32)), expected.resize((32, 32)))
            mean_error = sum(ImageStat.Stat(difference).mean) / 3
            check('rendered pixels match the uploaded JPEG', frame.format == 'PNG' and mean_error < 18)
        result.update(screenshot=str(screenshot_path), screenshot_sha256=hashlib.sha256(screenshot).hexdigest(),
                      photo_bytes=len(photo_bytes), mean_pixel_error=mean_error)
        client.call('app.stop', dict(job_id=job))
        check('App stopped and display released', client.wait(job)['status'] == 'stopped' and
              client.call('lua.probe', dict(topic='display'))['state'] == 'available')
        check('device boot id unchanged', before == boot_id())
        result['ok'] = True
    except Exception as error:
        result['error'] = str(error)
        raise
    finally:
        try:
            if job:
                state = client.call('app.status', dict(job_id=job))['status']
                if state in {'queued', 'running', 'stopping'}:
                    client.call('app.stop', dict(job_id=job))
                    client.wait(job)
            if installed:
                client.call('app.remove', dict(app_id=app_id, expected_revision=installed))
            if original is not None and app_id not in original:
                client.call('app.discard', dict(app_id=app_id))
                check('original App catalogue preserved', original == list_apps())
            if job:
                try:
                    with urlopen(Request(base + '/api/files?' + urlencode(dict(path=capture)), method='DELETE'), timeout=10):
                        pass
                except HTTPError as error:
                    if error.code != 404:
                        raise
        except Exception as error:
            result.update(ok=False, cleanup_error=str(error))
        finally:
            client.close()
            report.write_text(json.dumps(result, indent=2) + '\n')
    if not result['ok']:
        raise RuntimeError(result.get('cleanup_error', 'verification failed'))
    print(json.dumps(dict(ok=True, checks=len(result['checks']), report=str(report))))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('url')
    parser.add_argument('photo', type=Path, help='JPEG larger than 8 KiB to exercise chunking')
    parser.add_argument('--report', type=Path, required=True)
    args = parser.parse_args()
    args.report.parent.mkdir(parents=True, exist_ok=True)
    verify(args.url, args.photo, args.report)
