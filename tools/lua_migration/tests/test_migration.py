# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
import argparse
import copy
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import common
import convert
import migrate
import validate

class MigrationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.compiler = tempfile.TemporaryDirectory()
        cls.validator = validate.build(Path(cls.compiler.name))
    @classmethod
    def tearDownClass(cls):
        cls.compiler.cleanup()
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.data = self.root/'original'
        self.data.mkdir()
        self.config = self.root/'config.json'
        self.old = {'runtime_format':'1','enabled_cap_groups':'cap_lua,cap_files,cap_im_tg,cap_scheduler',
                    'enabled_lua_modules':'json,storage,thread,capability','llm_visible_cap_groups':'cap_files',
                    'llm_api_key':'must-not-be-exported'}
        self.config.write_bytes(common.encoded(self.old))
        self.options = argparse.Namespace(data=self.data,config=self.config,output=self.root/'bundle',
            compiled_groups=None,old_device_root='/old-data',device_data_root='/sdcard',
            scheduler='true',time_sync='true',mcp_server='false')
        self.write('router_rules/router_rules.json', common.encoded([{'id':'session','match':{'source_cap':'im'},'actions':[
            {'type':'call_cap','cap':'agent','input':{'method':'session.command','args':{'text':'{{event.text}}'}}},
            {'type':'send_message','input':{'message':'{{last.output}}'}}]}]))
        self.write('scheduler/schedules.json',common.encoded([{'id':'alarm','kind':'interval','interval_ms':60000,'enabled':True}]))
        self.write('agent/agents/agent-7.bin',struct.pack('<I',1)+common.encoded({'kind':'root','mode':'normal',
            'loaded_tool_groups':['cap_files','memory'],'inflight_toolcalls':[{'id':'call-1','name':'write_file','arguments_json':'{}'}]}))
        self.write('agent/tool_registry.bin',struct.pack('<I',1)+common.encoded({'overrides':{'read_file':False,'internal_tool':False}}))
        self.write('agent/transcripts/agent-7.bin',b'untouched\x00history\xff')
        self.write('memory/facts.txt',b'unchanged user memory')
        self.write('scripts/check.lua',b'return {value = "a\\0b"}')
        self.write('skills/test/SKILL.md',b'---\n{"name":"test","description":"A test","metadata":{"cap_groups":["cap_lua"]}}\n---\n# Test\nUse lua_exec.')
        self.build_patch=patch.object(validate,'build',lambda directory:self.validator)
        self.build_patch.start()
        self.addCleanup(self.build_patch.stop)
    def write(self,name,data):
        path=self.data/name
        path.parent.mkdir(parents=True,exist_ok=True)
        path.write_bytes(data)
    def prepare(self):
        return migrate.prepare(self.options)
    def test_complete_preserves_history_and_never_replays(self):
        before=common.inventory(self.data)
        self.assertEqual(self.prepare(),0)
        self.assertEqual(common.inventory(self.data),before)
        bundle=self.options.output
        config=common.document(bundle/'config.patch.json')
        self.assertEqual(config['enabled_channels'],'telegram')
        self.assertNotIn('llm_api_key',config)
        self.assertNotIn('llm_api_key',common.document(bundle/'selection.source.json'))
        self.assertNotIn('enabled_lua_modules',config)
        rule=common.document(bundle/'data/router_rules/router_rules.json')[0]
        self.assertEqual(len(rule['actions']),1)
        self.assertEqual(rule['actions'][0]['input']['path'],'/system/router_scripts/im_session_command.lua')
        self.assertFalse(common.document(bundle/'data/scheduler/schedules.json')[0]['enabled'])
        for name in ['agent/transcripts/agent-7.bin','memory/facts.txt']:
            self.assertEqual((bundle/'data'/name).read_bytes(),(self.data/name).read_bytes())
        state=common.loads((bundle/'data/agent/agents/agent-7.bin').read_bytes()[4:])
        self.assertEqual(state['loaded_tool_groups'],['memory'])
        self.assertEqual(state['inflight_toolcalls'][0]['name'],'write_file')
        self.assertEqual(common.document(bundle/'report.json')['interrupted_calls'][0]['status'],'interrupted')
        state=common.loads((bundle/'data/agent/tool_registry.bin').read_bytes()[4:])
        self.assertEqual(state['overrides'],{'internal_tool':False})
        args=argparse.Namespace(bundle=bundle,data=self.data,backup=self.root/'backup')
        self.assertEqual(migrate.install(args),0)
        self.assertEqual(migrate.restore(args),0)
        self.assertEqual(common.inventory(self.data),before)
    def test_manual_errors_do_not_create_installable_bundle(self):
        self.old['enabled_cap_groups']='external_custom'
        self.config.write_bytes(common.encoded(self.old))
        self.write('scripts/custom.lua',b'local cap = require("capability"); return cap.call(args.name)')
        self.write('scripts/syntax.lua',b'local x =')
        before=common.inventory(self.data)
        self.assertEqual(self.prepare(),2)
        self.assertEqual(common.inventory(self.data),before)
        report=common.document(self.options.output/'report.json')
        self.assertFalse(report['ready'])
        self.assertGreaterEqual(len(report['manual']),3)
        self.assertFalse((self.options.output/'manifest.json').exists())
    def test_exact_known_source_upgrade(self):
        import hashlib
        legacy = b'local capability = require("capability")'
        self.write('scripts/from_firmware.lua',legacy)
        table = {hashlib.sha256(legacy).hexdigest(): 'application/edge_agent/fatfs_image/system/router_scripts/agent_input.lua'}
        real = migrate.document
        def read(path, *args):
            return table if path.name == 'known_sources.json' else real(path,*args)
        with patch.object(migrate,'document',read): self.assertEqual(self.prepare(),0)
        self.assertIn('scripts/from_firmware.lua',common.document(self.options.output/'report.json')['known_source_upgrades'])
        self.assertEqual((self.data/'scripts/from_firmware.lua').read_bytes(),legacy)

    def test_dynamic_require_is_not_blindly_rewritten(self):
        self.assertTrue(convert.dynamic_require('local x = require("cap" .. "ability")'))
        self.assertTrue(convert.dynamic_require('local loader = require'))
        self.assertFalse(convert.dynamic_require('local x = require("storage")'))
    def test_missing_selection_and_unknown_chain_block(self):
        old=copy.deepcopy(self.old)
        old.pop('enabled_cap_groups')
        with self.assertRaises(common.MigrationError): convert.configuration(old,self.options)
        old=copy.deepcopy(self.old);old['enabled_cap_groups']=''
        with self.assertRaises(common.MigrationError): convert.configuration(old,self.options)
        with self.assertRaises(common.MigrationError):
            convert.rules([{'id':'x','actions':[{'type':'send_message','input':{'message':'{{last.output}}'}}]}],'/old','/new')
        with self.assertRaises(common.MigrationError): common.loads('{"id":1,"id":2}')
    def test_firmware_parser_rejects_schedule_and_router_bounds(self):
        self.write('scheduler/schedules.json',common.encoded([{'id':'x','kind':'interval','interval_ms':0}]))
        self.write('router_rules/router_rules.json',common.encoded([{'id':'x'*64,'actions':[{'type':'drop'}]}]))
        self.assertEqual(self.prepare(),2)
        reasons=str(common.document(self.options.output/'report.json'))
        self.assertIn('firmware parser rejected',reasons)
    def test_no_symlinks_overlap_or_stale_target(self):
        (self.data/'link').symlink_to(self.config)
        with self.assertRaises(common.MigrationError): self.prepare()
        (self.data/'link').unlink()
        self.assertEqual(self.prepare(),0)
        self.write('memory/facts.txt',b'newer facts')
        args=argparse.Namespace(bundle=self.options.output,data=self.data,backup=self.root/'backup')
        with self.assertRaises(common.MigrationError): migrate.install(args)
        self.assertFalse(args.backup.exists())
        with self.assertRaises(common.MigrationError): common.separate(self.data,self.data/'output')
    def test_restore_after_unjournaled_rename(self):
        before=common.inventory(self.data)
        self.assertEqual(self.prepare(),0)
        args=argparse.Namespace(bundle=self.options.output,data=self.data,backup=self.root/'backup')
        real=migrate.atomic_write
        def fail_after_replace(path,data):
            real(path,data)
            if self.data in path.parents: raise OSError('power loss after rename')
        with patch.object(migrate,'atomic_write',fail_after_replace):
            with self.assertRaises(OSError): migrate.install(args)
        self.assertEqual(migrate.restore(args),0)
        self.assertEqual(common.inventory(self.data),before)
        self.assertEqual(migrate.restore(args),0)
    def test_bundle_tampering_and_missing_script(self):
        self.assertEqual(self.prepare(),0)
        (self.options.output/'config.patch.json').write_text('{}')
        with self.assertRaises(common.MigrationError): migrate.check_manifest(self.options.output)
    def test_future_durable_schema_blocks_without_history_loss(self):
        self.write('agent/agents/agent-7.bin',struct.pack('<I',9)+b'{}')
        self.assertEqual(self.prepare(),2)
        self.assertIn('unsupported durable schema',str(common.document(self.options.output/'report.json')))

if __name__=='__main__': unittest.main()
