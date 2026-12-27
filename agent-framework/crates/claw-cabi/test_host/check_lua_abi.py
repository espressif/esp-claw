#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""Compare the production C headers and Rust mirrors, including every field offset."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
CRATE = HERE.parent
REPO = CRATE.parents[2]

LAYOUTS = [
    ('lua_abi::ExecutionContext', 'claw_execution_context_t',
     'source approval_policy session_id agent_id turn_id request_id principal tool_call_id channel chat_id correlation_id '
     'event_lane deadline_us event_hops'),
    ('lua_abi::LuaRequest', 'claw_lua_request_t',
     'code path args_json name exclusive timeout_ms timeout_set max_inline_result_bytes replace on_complete completion_ctx on_approval capture_output'),
    ('lua_abi::JobState', 'claw_lua_job_state_t', 'job_id status'),
    ('lua_abi::JobSnapshot', 'claw_lua_job_snapshot_t', 'job_id status json length'),
    ('lua_abi::ToolRoute', 'claw_agent_tool_route_t', 'channel chat_id correlation_id request_id disable_tool_yield'),
    ('abi::ClawAgentConfig', 'claw_agent_config_t',
     'api_key backend_type model base_url persistence_dir skills_root_dir system_skills_root_dir data_root_dir lua_runtime resolve_tool_route tool_route_ctx lua_exec_yield_ms'),
    ('abi::ClawAgentTurnStartedEvent', 'claw_agent_turn_started_event_t', 'turn_id origin source_turn_id'),
    ('abi::ClawAgentToolCallEvent', 'claw_agent_tool_call_event_t', 'id name arguments_json'),
    ('abi::ClawAgentToolResultEvent', 'claw_agent_tool_result_event_t', 'call ok background summary'),
    ('abi::ClawAgentEventData', 'claw_agent_event_data_t', ''),
    ('abi::ClawAgentEvent', 'claw_agent_event_t', 'kind data'),
]

CONSTANTS = [
    ('abi::CLAW_AGENT_EVENT_KIND_TURN_STARTED', 'CLAW_AGENT_EVENT_KIND_TURN_STARTED'),
    ('abi::CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED', 'CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED'),
    ('abi::CLAW_AGENT_EVENT_KIND_ITERATION_STARTED', 'CLAW_AGENT_EVENT_KIND_ITERATION_STARTED'),
    ('abi::CLAW_AGENT_EVENT_KIND_REASONING_DELTA', 'CLAW_AGENT_EVENT_KIND_REASONING_DELTA'),
    ('abi::CLAW_AGENT_EVENT_KIND_REASONING_END', 'CLAW_AGENT_EVENT_KIND_REASONING_END'),
    ('abi::CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA', 'CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA'),
    ('abi::CLAW_AGENT_EVENT_KIND_OUTPUT_END', 'CLAW_AGENT_EVENT_KIND_OUTPUT_END'),
    ('abi::CLAW_AGENT_EVENT_KIND_TOOL_RESULT', 'CLAW_AGENT_EVENT_KIND_TOOL_RESULT'),
    ('abi::CLAW_AGENT_EVENT_KIND_TOOL_CALLS_END', 'CLAW_AGENT_EVENT_KIND_TOOL_CALLS_END'),
    ('abi::CLAW_AGENT_EVENT_KIND_ITERATION_ENDED', 'CLAW_AGENT_EVENT_KIND_ITERATION_ENDED'),
    ('abi::CLAW_AGENT_EVENT_KIND_TURN_ENDED', 'CLAW_AGENT_EVENT_KIND_TURN_ENDED'),
    ('abi::CLAW_AGENT_EVENT_KIND_ERROR', 'CLAW_AGENT_EVENT_KIND_ERROR'),
    ('abi::CLAW_AGENT_EVENT_KIND_CLOSED', 'CLAW_AGENT_EVENT_KIND_CLOSED'),
    ('abi::CLAW_AGENT_EVENT_KIND_TOOL_STARTED', 'CLAW_AGENT_EVENT_KIND_TOOL_STARTED'),
    ('abi::CLAW_AGENT_EVENT_KIND_CANCELLED', 'CLAW_AGENT_EVENT_KIND_CANCELLED'),
    ('abi::CLAW_AGENT_EVENT_KIND_INTERRUPTED', 'CLAW_AGENT_EVENT_KIND_INTERRUPTED'),
    ('abi::CLAW_AGENT_EVENT_KIND_INPUT_WITHDRAWN', 'CLAW_AGENT_EVENT_KIND_INPUT_WITHDRAWN'),
    ('abi::CLAW_AGENT_INPUT_APPEND', 'CLAW_AGENT_INPUT_APPEND'),
    ('abi::CLAW_AGENT_INPUT_INTERRUPT', 'CLAW_AGENT_INPUT_INTERRUPT'),
    ('abi::CLAW_AGENT_INPUT_RESPOND', 'CLAW_AGENT_INPUT_RESPOND'),
]


def main():
    rust = [f"#[path={json.dumps(str(CRATE / 'src' / (name + '.rs')))}] mod {name};" for name in ('lua_abi', 'abi')]
    rust += ['fn main() {']
    c = ['#include <stdio.h>', '#include <stddef.h>', '#include "claw_agent.h"',
         '#include "claw_lua_runtime.h"', 'int main(void) {']
    for name in ('CLAW_APPROVAL_DENY', 'CLAW_APPROVAL_ASK'):
        rust += [f'println!("{name} {{}}", lua_abi::{name});']
        c += [f'printf("{name} %d\\n", (int){name});']
    for rust_const, c_const in CONSTANTS:
        rust += [f'println!("{c_const} {{}}", {rust_const});']
        c += [f'printf("{c_const} %d\\n", (int){c_const});']
    rust.append('println!("JOB_DONE {}", lua_abi::JOB_DONE);')
    c.append('printf("JOB_DONE %d\\n", (int)CLAW_LUA_JOB_DONE);')
    rust.append('println!("job selector {} {} {}", size_of::<lua_abi::JobSelector>(), lua_abi::JobSelector::Id as i32, lua_abi::JobSelector::Name as i32);')
    c.append('printf("job selector %zu %d %d\\n", sizeof(claw_lua_job_selector_t), CLAW_LUA_JOB_BY_ID, CLAW_LUA_JOB_BY_NAME);')
    for rust_type, c_type, fields in LAYOUTS:
        rust += [f'println!("{c_type} {{}} {{}}", size_of::<{rust_type}>(), align_of::<{rust_type}>());']
        c += [f'printf("{c_type} %zu %zu\\n", sizeof({c_type}), _Alignof({c_type}));']
        for field in fields.split():
            rust += [f'println!("{field} {{}}", std::mem::offset_of!({rust_type}, {field}));']
            c += [f'printf("{field} %zu\\n", offsetof({c_type}, {field}));']
    rust += ['}']
    c += ['return 0; }']
    with tempfile.TemporaryDirectory(prefix='claw-lua-abi-') as temp:
        root = Path(temp)
        (root / 'main.rs').write_text('\n'.join(rust))
        # Use actual newlines in printf's output, not literal backslash-n.
        (root / 'main.c').write_text('\n'.join(c).replace('\\\\n', '\\n'))
        compiler = shutil.which('rustc') or str(Path.home() / '.cargo/bin/rustc')
        subprocess.run([compiler, '--edition=2021', '-Awarnings', str(root / 'main.rs'), '-o', str(root / 'rust')], check=True)
        includes = [CRATE / 'include', REPO / 'components/runtime/claw_lua_runtime/include',
                    HERE / 'include', REPO / 'components/foundation/claw_utils/include',
                    REPO / 'components/foundation/claw_hw_registry/include']
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-Wall', '-Werror',
                        *['-I' + str(path) for path in includes], str(root / 'main.c'), '-o', str(root / 'c')], check=True)
        c_output = subprocess.check_output([str(root / 'c')], text=True)
        rust_output = subprocess.check_output([str(root / 'rust')], text=True)
        if c_output != rust_output:
            import difflib
            raise SystemExit(''.join(difflib.unified_diff(c_output.splitlines(True), rust_output.splitlines(True), 'C', 'Rust')))
        print('PASS: Lua runtime and Agent C/Rust struct sizes, alignment and field offsets')


if __name__ == '__main__':
    main()
