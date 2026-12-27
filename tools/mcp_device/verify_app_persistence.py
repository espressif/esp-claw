#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Verify installed App persistence and debug-job cancellation on a real board."""
import argparse
import base64
import json
from pathlib import Path
import subprocess
import sys
import time
import urllib.request
from client import DeviceMCP


def verify(url, wrapper, device_id, output):
    report = dict(ok=False, checks=[], intentional_restart=True)
    client = DeviceMCP(url)
    initial = None
    app_id = 'mcp_persist_' + str(time.time_ns())[-12:]
    report['app_id'] = app_id
    installed = False
    query = None
    def check(name, condition):
        assert condition, name
        report['checks'].append(name)
    def upload(path, data):
        client.call('app.upload',dict(app_id=app_id,path=path,encoding='base64',content=base64.b64encode(data.encode()).decode()))
    def status():
        with urllib.request.urlopen(client.status_url,timeout=5) as response: return json.load(response)
    def run(**args):
        return client.call('app.start',dict(app_id=app_id,args=args))['job_id']
    try:
        initial = {app['app_id'] for app in client.call('app.list')['apps']}
        report['before'] = status()
        client.call('app.begin',dict(app_id=app_id))
        upload('scripts/helper.lua','return {value=17}')
        upload('scripts/main.lua', '''local helper=require("helper")
if args.hold then
  local screen <close> = assert(require("display").open())
  screen:beginFrame({clear="#123456"}); screen:endFrame()
  print("PERSIST_READY")
  while true do require("time").sleep_ms(20) end
end
return {value=helper.value,source=require("runtime").context().source}
''')
        upload('launcher.json',json.dumps(dict(schema_version=1,id=app_id,display_name='MCP persistence test',entry='scripts/main.lua',visible=False)))
        revision = client.call('app.validate',dict(app_id=app_id))['revision']
        client.call('app.install',dict(app_id=app_id,revision=revision));installed=True
        job = run(hold=True)
        for _ in range(100):
            if 'PERSIST_READY' in client.call('app.logs',dict(job_id=job))['log']: break
            time.sleep(.05)
        else: raise TimeoutError('App did not become ready')
        client.close()
        client = DeviceMCP(url)
        check('installed package survives session DELETE',client.call('app.list',dict(app_id=app_id))['revision']==revision)
        check('deleted session job is not visible to a new session','error' in client.call('app.status',dict(job_id=job),allow_error=True))
        query = client.upload('persistence-display-query.lua','return require("display").status()')['path']
        for _ in range(50):
            receipt = client.call('lua.start',dict(path=query,timeout_ms=2000))
            result = client.wait(receipt['job_id'])
            if result['status']=='done' and result['value']['state']!='busy': break
            time.sleep(.05)
        else: raise TimeoutError('Session DELETE did not release the display')
        check('session DELETE cancels debug App and releases display',True)
        result = client.wait(run())
        check('installed App restarts in a new session',result['status']=='done' and result['value']['value']==17)
        client.call('lua.remove',dict(path=query));query=None
        client.close()
        process = subprocess.run([sys.executable,str(wrapper),'--json','iris','restart','--device-id',device_id],
            capture_output=True,text=True,timeout=50)
        if process.returncode: raise RuntimeError(process.stderr or process.stdout)
        report['restart'] = json.loads(process.stdout)
        # Reconnect only read operations after the deliberate restart; no write is replayed.
        deadline = time.monotonic()+40
        while True:
            try:
                with urllib.request.urlopen(client.status_url,timeout=3) as response: after=json.load(response)
                if after['boot_id'] != report['before']['boot_id']: break
            except (OSError,ValueError): pass
            if time.monotonic()>deadline: raise TimeoutError('Device did not return on LAN')
            time.sleep(.25)
        client = DeviceMCP(url)
        report['after'] = after
        check('deliberate device restart confirmed',after['boot_id']!=report['before']['boot_id'])
        check('package and revision survive device restart',client.call('app.list',dict(app_id=app_id))['revision']==revision)
        result=client.wait(run())
        check('package-local module loads after cold start',result['status']=='done' and result['value']['value']==17)
        client.call('app.remove',dict(app_id=app_id,expected_revision=revision));installed=False
        check('persistent package uninstalled',app_id not in {a['app_id'] for a in client.call('app.list')['apps']})
        report['ok']=True
    except Exception as error:
        report['error']=f'{type(error).__name__}: {error}'
        raise
    finally:
        try:
            if installed:
                current=client.call('app.list',dict(app_id=app_id))
                client.call('app.remove',dict(app_id=app_id,expected_revision=current['revision']))
            client.call('app.discard',dict(app_id=app_id))
            if query:client.call('lua.remove',dict(path=query))
            if initial is not None:check('original App catalogue preserved',initial=={a['app_id'] for a in client.call('app.list')['apps']})
            client.close()
        except Exception as error:
            report['cleanup_error']=str(error);report['ok']=False
        output.parent.mkdir(parents=True,exist_ok=True)
        output.write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n')
    if not report['ok']:raise RuntimeError(report.get('cleanup_error'))
    print(json.dumps(dict(ok=True,checks=len(report['checks']),report=str(output))))


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('url');parser.add_argument('--iris-wrapper',type=Path,required=True)
    parser.add_argument('--device-id',required=True);parser.add_argument('--report',type=Path,required=True)
    args=parser.parse_args()
    verify(args.url,args.iris_wrapper.resolve(),args.device_id,args.report.resolve())
