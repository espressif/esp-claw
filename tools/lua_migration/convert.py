"""Only transformations with known old/new semantics. Unknown workflows block."""
import copy
import re
import struct
from pathlib import PurePosixPath
from common import MigrationError, encoded, loads

GROUP_MODULES = {
    'cap_agent': 'agent', 'cap_lua': 'thread', 'cap_files': 'storage',
    'cap_app_manage': 'app', 'cap_skill_manage': 'skill', 'cap_scheduler': 'scheduler',
    'cap_router_mgr': 'router', 'cap_http_request': 'http', 'cap_web_search': 'web_search',
    'cap_llm_inspect': 'llm_inspect', 'cap_mcp_client': 'mcp', 'cap_mcp_server': 'mcp_server',
    'cap_system': 'system', 'cap_cli': 'cli',
    'cap_im_tg': 'im', 'cap_im_qq': 'im', 'cap_im_feishu': 'im',
    'cap_im_wechat': 'im', 'cap_im_local': 'im',
}
CHANNELS = {'cap_im_tg': 'telegram', 'cap_im_qq': 'qq', 'cap_im_feishu': 'feishu', 'cap_im_wechat': 'wechat'}
LEGACY_CALL = re.compile(r'call_capability|[\"\']capability[\"\']|\bcapability\s*\.\s*call\b|\bassess_agent_capabilities\b|\bget_system_info\b|\bget_wifi_info\b|\blua_run_script(?:_async)?\b|\bscheduler_add\b|\badd_router_rule\b')
FORBIDDEN_LUA = re.compile(r'\b(?:io|debug)\s*[.\[]|\bos\s*\.\s*(?:execute|remove|rename|exit)|\b(?:dofile|loadfile)\s*\(')

LEGACY_TOOLS = set("agent send_message send_image send_file add_router_rule copy_file delete_file delete_router_rule get_current_time get_router_rule get_system_info http_request inspect_image list_dir list_router_rules lua_get_async_job lua_list_async_jobs lua_run_script lua_run_script_async lua_stop_all_async_jobs lua_stop_async_job lua_tail_async_job mcp_call_tool mcp_discover mcp_list_tools move_file publish_app publish_skill read_file reload_router_rules remove_app remove_skill restart_device scheduler_add scheduler_disable scheduler_enable scheduler_get scheduler_list scheduler_pause scheduler_reload scheduler_remove scheduler_resume scheduler_trigger_now scheduler_update update_router_rule web_search write_file".split())


def dynamic_require(text):
    # Conservative preflight, not a Lua rewrite or a security sandbox. Aliased
    # loaders and concatenated names need a human review even if syntax is valid.
    for match in re.finditer(r'\brequire\b', text):
        tail = text[match.end():]
        if not re.match(r"\s*(?:\(\s*[\"'][A-Za-z0-9_./-]+[\"']\s*\)|[\"'][A-Za-z0-9_./-]+[\"'])",tail):
            return True
    return False


def require(condition, reason):
    if not condition:
        raise MigrationError(reason)


def csv(value):
    require(isinstance(value, str), 'selection must be a CSV string')
    result = [v.strip() for v in value.split(',') if v.strip()]
    require(len(set(result)) == len(result), 'duplicate selection')
    if result in (['none'], ['__none__']):
        return []
    require('none' not in result and '__none__' not in result, 'mixed none selection')
    return result


def configuration(old, options):
    require(old.get('runtime_format', '1') in ('', '1'), 'expected legacy format 1 (not invalid or already migrated)')
    require(old.get('enabled_cap_groups_present', 'enabled_cap_groups' in old), 'legacy group selection is absent; recover the NVS backup')
    groups = csv(old['enabled_cap_groups'])
    if not old['enabled_cap_groups'].strip():
        require(options.compiled_groups is not None, 'empty groups require --compiled-groups from the old build')
        groups = csv(options.compiled_groups)
    require(not (set(groups) - GROUP_MODULES.keys()), 'unknown external groups require manual conversion: ' + ','.join(sorted(set(groups) - GROUP_MODULES.keys())))
    visibility = csv(old.get('llm_visible_cap_groups', ''))
    require(not (set(visibility) - GROUP_MODULES.keys()), 'unknown legacy visible groups')
    require('enabled_lua_modules' in old, 'old Lua module selection is missing')
    modules = csv(old['enabled_lua_modules'])
    if not old['enabled_lua_modules'].strip():
        require(options.compiled_modules is not None, 'empty modules require --compiled-modules from the old build')
        modules = csv(options.compiled_modules)
    known_modules = {'adc','gpio','i2c','mcpwm','pcnt','rmt','touch','uart','audio','ble','ble_hid','camera','delay','display','environmental_sensor','event_publisher','http_server','json','mqtt','image','thread','imu','ir','knob','lcd','ledc','led_strip','lvgl','magnetometer','sci','storage','system','vision','capability','call_capability'} | set(GROUP_MODULES.values())
    require(not (set(modules)-known_modules), 'unknown external Lua modules require manual review')
    modules = set(modules) - {'capability', 'call_capability'}
    modules.update(GROUP_MODULES[g] for g in groups)
    # Runtime/route bootstrap and JSON/file discovery must remain usable.
    modules.update(('agent', 'im', 'json', 'storage', 'thread', 'event_publisher', 'router'))
    result = {'runtime_format': '2', 'enabled_lua_modules': ','.join(sorted(modules)),
              'enabled_channels': ','.join(CHANNELS[g] for g in CHANNELS if g in groups) or 'none'}
    for name in ('scheduler', 'time_sync', 'mcp_server'):
        result[name + '_enabled'] = getattr(options, name)
    require(all(len(v.encode()) < 320 for v in result.values()), 'migrated selection exceeds configuration capacity')
    return result


def rewrite_templates(value):
    if isinstance(value, str):
        return value.replace('{{event.source_cap}}', '{{event.source}}').replace('{{event.channel}}', '{{event.source_channel}}')
    if isinstance(value, list):
        return [rewrite_templates(x) for x in value]
    if isinstance(value, dict):
        return {k: rewrite_templates(v) for k, v in value.items()}
    return value


def rules(old, old_root, new_root):
    require(isinstance(old, list) and len(old) <= 32, 'expected at most 32 router rules')
    out, ids = [], set()
    for original in old:
        rule = rewrite_templates(copy.deepcopy(original))
        require(isinstance(rule, dict) and isinstance(rule.get('id'), str), 'rule needs an id')
        require(rule['id'] not in ids, 'duplicate rule id')
        ids.add(rule['id'])
        require(not (rule.keys() - {'id','description','enabled','consume_on_match','ack','match','vars','actions'}), 'unknown rule fields')
        match = rule.setdefault('match', {})
        if 'source_cap' in match:
            require('source' not in match, 'conflicting source/source_cap')
            match['source'] = match.pop('source_cap')
        require(not (match.keys() - {'event_type','event_key','source','channel','chat_id','content_type','text','text_match_rule'}), 'unknown matcher')
        actions = rule.get('actions')
        require(isinstance(actions, list) and 0 < len(actions) <= 8, 'rule needs 1..8 actions')
        converted = []
        index = 0
        while index < len(actions):
            action = actions[index]
            require(isinstance(action, dict) and not (action.keys() - {'type','cap','input','fail_open'}), 'unknown action fields')
            kind, args = action.get('type'), copy.deepcopy(action.get('input', {}))
            require(isinstance(args, dict), 'action input must be an object')
            script = None
            if kind == 'call_cap':
                require(action.get('cap') == 'agent', 'only fixed Agent actions convert automatically')
                require(set(args) == {'method','args'} and isinstance(args['args'],dict) and set(args['args']) == {'text'}, 'Agent action requires fixed text args')
                method = args['method']
                require(method in ('session.input','session.command'), 'unknown Agent method')
                script = 'agent_input' if method == 'session.input' else 'im_session_command'
                args = args['args']
                if method == 'session.command':
                    require(not action.get('fail_open'), 'session.command with fail_open requires manual workflow')
                    require(index + 1 < len(actions), 'session.command needs paired reply')
                    following = actions[index + 1]
                    require(set(following) <= {'type','input'} and following.get('type') == 'send_message', 'session.command reply must be an adjacent send_message')
                    reply = following.get('input', {})
                    require(isinstance(reply,dict) and set(reply) <= {'channel','chat_id','message'} and
                            reply.get('channel', '{{event.source_channel}}') == '{{event.source_channel}}' and
                            reply.get('chat_id', '{{event.chat_id}}') == '{{event.chat_id}}' and
                            reply.get('message', '{{last.output}}') == '{{last.output}}', 'nonstandard last.output chain needs manual Lua workflow')
                    index += 1  # Both old actions become one typed Lua workflow.
            elif kind == 'send_message':
                require('message' in args and set(args) <= {'message','channel','chat_id','message_id','event_type','link_url','link_label'}, 'implicit/unknown send arguments need manual workflow')
                script = 'im_send'
            elif kind == 'run_script':
                require(set(args) <= {'path','args','timeout_ms'} and isinstance(args.get('path'),str), 'invalid run_script')
                path = args['path']
                require('{{' not in path, 'dynamic script path requires manual review')
                if path.startswith(old_root + '/'):
                    args['path'] = new_root + path[len(old_root):]
                require(args['path'].startswith(('/system/', new_root + '/')) and '..' not in PurePosixPath(args['path']).parts, 'script path is outside SYSTEM/DATA')
                timeout = args.get('timeout_ms',5000)
                require(type(timeout) is int and 0 < timeout <= 30000, 'router script timeout must be 1..30000 ms')
            elif kind == 'emit_event':
                if 'source_cap' in args:
                    require('source' not in args, 'conflicting event source')
                    args['source'] = args.pop('source_cap')
                require(not(set(args)-{'source','event_type','source_channel','chat_id','message_id','text','content_type','payload','session_id','request_id','session_policy','tags','event_id','timestamp_ms'}), 'unknown event envelope fields')
            elif kind == 'drop':
                require(not args, 'drop does not take input')
            else:
                raise MigrationError('unsupported action: ' + str(kind))
            require('{{last.' not in str(args), 'last.* dependency requires a single manually converted Lua workflow')
            converted_action = {'type':'run_script' if script else kind}
            if kind != 'drop':
                converted_action['input'] = {'path':'/system/router_scripts/'+script+'.lua','args':args} if script else args
            if 'fail_open' in action:
                require(type(action['fail_open']) is bool, 'fail_open must be boolean')
                converted_action['fail_open'] = action['fail_open']
            converted.append(converted_action)
            index += 1
        rule['actions'] = converted
        require('{{last.' not in str(rule), 'last.* outside action requires manual conversion')
        out.append(rule)
    require(len(encoded(out)) <= 128*1024, 'router rules exceed default document limit')
    return out


def schedules(old):
    require(isinstance(old,list) and len(old) <= 32, 'expected at most 32 schedules')
    out, ids = copy.deepcopy(old), set()
    for item in out:
        require(isinstance(item,dict) and isinstance(item.get('id'),str) and item['id'] not in ids, 'invalid/duplicate schedule id')
        ids.add(item['id'])
        require(item.get('kind') in ('once','interval','cron'), 'unknown schedule kind')
        require(not(set(item)-{'id','enabled','kind','start_at_ms','end_at_ms','interval_ms','cron_expr','event_type','event_key','source_channel','chat_id','content_type','session_policy','text','payload_json','max_runs'}), 'unknown schedule fields; review checkpoint separately')
        item['enabled'] = False
    return out


def skill(text):
    require(text.startswith('---\n'), 'Skill needs JSON frontmatter')
    end = text.find('\n---',4)
    require(end >= 0, 'invalid Skill frontmatter')
    meta = loads(text[4:end])
    require(isinstance(meta,dict) and isinstance(meta.get('metadata',{}),dict), 'invalid Skill metadata')
    groups = meta.get('metadata',{}).pop('cap_groups',[])
    require(isinstance(groups,list) and all(g in GROUP_MODULES for g in groups), 'unknown Skill groups')
    body = text[end:]
    require(not LEGACY_CALL.search(body), 'Skill instructions need manual conversion to Lua tools')
    return '---\n' + encoded(meta).decode().rstrip() + body


def agent_state(data, registry=False):
    require(len(data)>=4 and struct.unpack('<I',data[:4])[0]==1, 'unsupported durable schema; preserve backup')
    value = loads(data[4:].decode())
    require(isinstance(value,dict), 'durable state must be an object')
    pending = []
    if registry:
        require(isinstance(value.get('overrides'),dict), 'unknown tool registry shape')
        # Visibility is presentation state, never permission. A fresh registry
        # installs the new firmware tools; unrelated Rust tool overrides survive.
        require(all(isinstance(k,str) and type(v) is bool for k,v in value['overrides'].items()), 'invalid visibility overrides')
        value['overrides'] = {k:v for k,v in value['overrides'].items() if k not in LEGACY_TOOLS}
    else:
        require(set(value) == {'kind','mode','loaded_tool_groups','inflight_toolcalls'}, 'unknown BaseAgent state shape')
        groups, calls = value['loaded_tool_groups'], value['inflight_toolcalls']
        require(isinstance(groups,list) and all(isinstance(x,str) for x in groups) and isinstance(calls,list), 'invalid BaseAgent state')
        value['loaded_tool_groups'] = [g for g in groups if g not in GROUP_MODULES]
        require(not any(g.startswith('cap_') for g in value['loaded_tool_groups']), 'unknown external loaded group')
        # Keep the existing recovery warning: the native core does NOT replay
        # these calls. Clearing them would hide an uncertain side effect.
        for call in calls:
            require(isinstance(call,dict) and set(call)=={'id','name','arguments_json'}, 'unknown pending tool call')
            pending.append({'id':call['id'], 'name':call['name'], 'status':'interrupted', 'completion':'unknown', 'replayed':False})
    return data[:4]+encoded(value), pending
