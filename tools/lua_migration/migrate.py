#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Prepare, install or restore an offline Lua-modules DATA migration."""
import argparse
import hashlib
from pathlib import Path
import re
import shutil
import sys
import tempfile
import common
from common import MigrationError, atomic_write, digest, document, encoded, inventory, no_links, safe_relative, separate
import convert
import validate

ROUTER = 'router_rules/router_rules.json'
SCHEDULES = 'scheduler/schedules.json'


def prepare(options):
    source, output = no_links(options.data), no_links(options.output)
    separate(source,output)
    if output.exists():
        raise MigrationError('output must not exist; failed bundles are kept for review')
    before = inventory(source)
    output.mkdir(parents=True,mode=0o700)
    report = {'format':2, 'ready':False, 'manual':[], 'changes':[], 'interrupted_calls':[],
              'notes':['All migrated schedules are disabled. Old cap_sched NVS checkpoints are retained in NVS, not reused. Review counters before explicitly enabling schedules.',
                       'Inflight Agent calls remain unknown-completion reminders and are never replayed by migration or native recovery.',
                       'Review Lua script behavior; syntax checking does not prove runtime compatibility.']}
    changes = {}
    known_sources = document(Path(__file__).with_name('known_sources.json'))
    report['known_source_upgrades'] = []
    config = None
    try:
        config = convert.configuration(document(options.config),options)
    except (ValueError,KeyError,TypeError) as err:
        report['manual'].append({'path':'configuration','reason':str(err)})
    for name in before:
        path = source/name
        try:
            replacement = known_sources.get(before[name])
            value = None
            if replacement and (name.endswith('.lua') or name.endswith('/SKILL.md')):
                path = validate.ROOT/safe_relative(replacement)
                value = path.read_bytes()
                report['known_source_upgrades'].append(name)
            if name == ROUTER:
                value = encoded(convert.rules(document(path),options.old_device_root,options.device_data_root))
            elif name == SCHEDULES:
                value = encoded(convert.schedules(document(path)))
            elif name.endswith('/SKILL.md'):
                value = convert.skill(path.read_text(encoding='utf-8')).encode()
            elif name == 'agent/tool_registry.bin' or re.fullmatch(r'agent/agents/agent-[1-9][0-9]*\.bin',name):
                if path.stat().st_size > 256*1024:
                    raise MigrationError('durable record exceeds migration limit')
                value, pending = convert.agent_state(path.read_bytes(),name.endswith('tool_registry.bin'))
                for call in pending:
                    report['interrupted_calls'].append({'path':name,**call})
            elif name.endswith('.lua'):
                if path.stat().st_size > 64*1024:
                    raise MigrationError('script exceeds runtime source limit')
                text = path.read_text(encoding='utf-8')
                if convert.LEGACY_CALL.search(text) or convert.FORBIDDEN_LUA.search(text) or convert.dynamic_require(text):
                    raise MigrationError('legacy dispatch or unavailable standard library; manually convert this script (no regex rewriting)')
            elif name.endswith(('.new','.bak')) and (name.startswith('router_rules/') or name.startswith('scheduler/')):
                raise MigrationError('interrupted legacy replacement: recover the intended definition offline first')
            if value is not None and hashlib.sha256(value).hexdigest()!=before[name]:
                changes[name] = value
        except (ValueError,KeyError,TypeError,UnicodeError) as err:
            report['manual'].append({'path':name,'reason':str(err)})
    # Validate copied bytes, never the input tree (the scheduler supports recovery
    # renames, so its validator must not receive a source directory).
    with tempfile.TemporaryDirectory(prefix='lua-migration-') as temporary:
        try:
            validator = validate.build(Path(temporary))
        except MigrationError as err:
            report['manual'].append({'path':'host-validator','reason':str(err)})
            atomic_write(output/'report.json',encoded(report))
            return 2
        for name in before:
            if name in (ROUTER,SCHEDULES) or name.endswith('.lua'):
                staged = Path(temporary)/'check'/name
                staged.parent.mkdir(parents=True,exist_ok=True)
                staged.write_bytes(changes.get(name, (source/name).read_bytes()))
                try:
                    validate.check(validator,'router' if name==ROUTER else 'scheduler' if name==SCHEDULES else 'lua',staged)
                except MigrationError as err:
                    report['manual'].append({'path':name,'reason':str(err)})
    # Ensure absolute referenced scripts exist in the copied DATA or baked SYSTEM.
    if ROUTER in before and not any(x['path']==ROUTER for x in report['manual']):
        rules = common.loads(changes.get(ROUTER,(source/ROUTER).read_bytes()))
        system = validate.ROOT/'application/edge_agent/fatfs_image/system'
        for rule in rules:
            for action in rule['actions']:
                if action['type']!='run_script':
                    continue
                path = action['input']['path']
                exists = (source/path[len(options.device_data_root)+1:]).is_file() if path.startswith(options.device_data_root+'/') else (system/path[len('/system/'):]).is_file()
                if not exists:
                    report['manual'].append({'path':ROUTER,'reason':'script not present in copied DATA/baked SYSTEM: '+path})
    report['changes'] = sorted(changes)
    if report['manual']:
        atomic_write(output/'report.json',encoded(report))
        return 2
    # Detect a changing device/export before creating an installable artifact.
    if inventory(source)!=before:
        raise MigrationError('DATA changed during preflight; stop the runtime and export again')
    shutil.copytree(source,output/'data')
    if inventory(output/'data') != before:
        raise MigrationError('DATA changed while copying; discard this incomplete bundle')
    for name,value in changes.items():
        atomic_write(output/'data'/name,value)
    atomic_write(output/'config.patch.json',encoded(config))
    selection = document(options.config)
    selection = {k:v for k,v in selection.items() if k in ('runtime_format','enabled_lua_modules','enabled_cap_groups','llm_visible_cap_groups','enabled_cap_groups_present','llm_visible_cap_groups_present')}
    atomic_write(output/'selection.source.json',encoded(selection))
    after = inventory(output/'data')
    report['ready']=True
    manifest = {'format':2,'before':before,'after':after,'changed':sorted(changes),
                'config_sha256':digest(output/'config.patch.json')}
    atomic_write(output/'manifest.json',encoded(manifest))
    atomic_write(output/'report.json',encoded(report))
    return 0


def check_manifest(bundle):
    manifest = document(bundle/'manifest.json',16*1024*1024)
    if manifest.get('format')!=2 or not document(bundle/'report.json')['ready']:
        raise MigrationError('bundle is not ready')
    before,after = manifest['before'],manifest['after']
    if not isinstance(before,dict) or not isinstance(after,dict) or set(before)!=set(after):
        raise MigrationError('invalid migration manifest')
    for name in before:
        safe_relative(name)
        if not all(isinstance(v,str) and re.fullmatch('[0-9a-f]{64}',v) for v in (before[name],after[name])):
            raise MigrationError('invalid file digest')
    if sorted(manifest['changed'])!=sorted(k for k in after if after[k]!=before[k]):
        raise MigrationError('invalid changed-file list')
    if inventory(bundle/'data')!=after or digest(bundle/'config.patch.json')!=manifest['config_sha256']:
        raise MigrationError('bundle changed after validation; prepare a fresh bundle')
    return manifest


def install(options):
    bundle,target,backup = map(no_links,(options.bundle,options.data,options.backup))
    for a,b in ((bundle,target),(bundle,backup),(target,backup)):
        separate(a,b)
    if backup.exists():
        raise MigrationError('backup must not exist')
    manifest=check_manifest(bundle)
    if inventory(target)!=manifest['before']:
        raise MigrationError('target differs from offline input; do not overwrite newer data')
    backup.mkdir(parents=True,mode=0o700)
    # Back up every file to change before the first target mutation.
    for name in manifest['changed']:
        atomic_write(backup/'data'/name,(target/name).read_bytes())
    journal={'format':2,'target':str(target.resolve()),'before':manifest['before'],'after':manifest['after'],
             'changed':manifest['changed'],'completed':[], 'ready_for_config':False}
    atomic_write(backup/'install.json',encoded(journal))
    for name in manifest['changed']:
        if digest(target/name)!=manifest['before'][name]:
            raise MigrationError('target changed during install; leave firmware paused and restore backup')
        atomic_write(target/name,(bundle/'data'/name).read_bytes())
        journal['completed'].append(name)
        atomic_write(backup/'install.json',encoded(journal))
    if inventory(target)!=manifest['after']:
        raise MigrationError('DATA verification failed; leave firmware paused')
    journal['ready_for_config']=True
    atomic_write(backup/'install.json',encoded(journal))
    print('DATA installed and verified. Apply config.patch.json with POST /api/config LAST; wait for the returned operation_id at /api/config/operations to report done=true and ok=true, then restart.')
    return 0


def restore(options):
    backup,target=map(no_links,(options.backup,options.data))
    separate(backup,target)
    journal=document(backup/'install.json',16*1024*1024)
    if journal.get('format')!=2 or str(target.resolve())!=journal['target']:
        raise MigrationError('backup does not match target')
    for name in journal['changed']:
        safe_relative(name)
        no_links(target/name)
        no_links(backup/'data'/name)
        if digest(backup/'data'/name)!=journal['before'][name] or digest(target/name) not in (journal['before'][name],journal['after'][name]):
            raise MigrationError('backup damaged or target edited since migration; preserve both for manual recovery')
    # Restore all planned files, including a rename that happened before its
    # completion entry was flushed. Repeating restore is safe.
    for name in journal['changed']:
        atomic_write(target/name,(backup/'data'/name).read_bytes())
    journal['restored']=True
    journal['ready_for_config']=False
    atomic_write(backup/'install.json',encoded(journal))
    print('Original DATA restored. Keep format 1 / restore NVS backup before starting legacy firmware.')
    return 0


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    sub=parser.add_subparsers(dest='command',required=True)
    p=sub.add_parser('prepare')
    p.add_argument('--data',type=Path,required=True)
    p.add_argument('--config',type=Path,required=True)
    p.add_argument('--output',type=Path,required=True)
    p.add_argument('--compiled-groups')
    p.add_argument('--old-device-root',required=True)
    p.add_argument('--device-data-root',required=True)
    for name in ('scheduler','time-sync','mcp-server'):
        p.add_argument('--'+name,choices=('true','false'),required=True)
    for command in ('install','restore'):
        p=sub.add_parser(command)
        p.add_argument('--data',type=Path,required=True)
        p.add_argument('--backup',type=Path,required=True)
        p.add_argument('--offline',action='store_true',required=True,help='confirm firmware is stopped and the DATA directory is mounted offline')
        if command=='install': p.add_argument('--bundle',type=Path,required=True)
    args=parser.parse_args()
    try:
        if args.command=='prepare':
            for root in (args.old_device_root,args.device_data_root):
                if not root.startswith('/') or root=='/' or root.endswith('/') or '..' in root.split('/'):
                    raise MigrationError('device roots must be canonical absolute mount paths without trailing slash')
        return globals()[args.command](args)
    except (MigrationError,OSError,ValueError,KeyError,TypeError) as err:
        print('Migration stopped: '+str(err),file=sys.stderr)
        return 2

if __name__=='__main__':
    sys.exit(main())
