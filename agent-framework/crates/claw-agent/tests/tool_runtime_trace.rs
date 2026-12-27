#![allow(clippy::unwrap_used)]

mod support;

use claw_agent::tools::{
    SyncToolHandler, Tool, ToolGroup, ToolInvocation, ToolOutput, ToolResult, ToolSpec,
};
use claw_agent::Message;
use futures_lite::future::block_on;
use serde_json::json;

use support::trace::{
    assert_has_exit, assert_parent_named, find_child_with_field, find_enter_with_field, find_event,
    install_recording_subscriber, span_id, token,
};
use support::{
    assistant_text, drain_until_turn_ended, mem_root, serialize_script,
    try_build_mem_system_with_tool_groups,
};

const ARGUMENT_PAYLOAD_SECRET: &str = "tool-argument-must-not-appear-in-trace-3c72";
const TOOL_OUTPUT_SECRET: &str = "tool-output-must-not-appear-in-trace-91ab";

struct TraceEcho;

impl ToolSpec for TraceEcho {
    fn name(&self) -> &str {
        "trace_echo"
    }

    fn schema(&self) -> &str {
        r#"{"type":"function","function":{"name":"trace_echo","parameters":{"type":"object"}}}"#
    }
}

impl SyncToolHandler for TraceEcho {
    fn invoke(&self, _call: &ToolInvocation) -> ToolResult<ToolOutput> {
        Ok(ToolOutput {
            content: TOOL_OUTPUT_SECRET.to_owned(),
            ok: true,
        })
    }
}

#[test]
fn toolcalls_follow_the_runtime_trace_contract_without_payloads() {
    let sink = install_recording_subscriber();

    let _script = serialize_script();
    let arguments = json!({ "secret": ARGUMENT_PAYLOAD_SECRET }).to_string();
    let system = try_build_mem_system_with_tool_groups(
        &mem_root("tool-runtime-trace"),
        vec![
            assistant_tool_call(&arguments),
            assistant_text("tool round finished"),
        ],
        [ToolGroup::new("trace", true, [Tool::from_sync(TraceEcho)])],
    )
    .unwrap();
    system.start_all().unwrap();
    let session = system
        .new_session(claw_agent::SessionPersistence::Ephemeral)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.append(Message::text("exercise tool tracing"))).unwrap();
    let _ = drain_until_turn_ended(&mut events);

    drop(control);
    drop(events);
    drop(system);

    let lines = sink.lines();
    let toolcall = find_enter_with_field(&lines, "toolcall", "tool", "trace_echo");
    let iteration = assert_parent_named(&lines, toolcall, "iteration_loop");
    let iteration_id = span_id(iteration);
    let chat = find_child_with_field(&lines, iteration_id, "api.chat", "purpose", "iteration");

    assert_eq!(
        token(toolcall, "iteration"),
        token(iteration, "iteration"),
        "toolcall task must seed the originating iteration context: {toolcall}"
    );
    for key in ["system", "session", "turn", "agent", "iteration"] {
        assert!(
            token(toolcall, key).is_some(),
            "toolcall task is missing run.{key}: {toolcall}"
        );
    }
    assert!(
        token(toolcall, "task").is_some_and(|task| task.starts_with("toolcall-")),
        "toolcall must use an independent logical task: {toolcall}"
    );

    let arguments_event = find_event(&lines, span_id(toolcall), "arguments");
    let expected_argument_bytes = arguments.len().to_string();
    assert_eq!(
        token(arguments_event, "argument_bytes"),
        Some(expected_argument_bytes.as_str()),
        "arguments event must contain only the payload size"
    );
    let result = find_event(&lines, span_id(toolcall), "result");
    assert_eq!(token(result, "ok"), Some("true"), "{result}");
    assert_eq!(token(result, "blocked"), Some("false"), "{result}");

    for span in [toolcall, iteration, chat] {
        assert_has_exit(&lines, span);
    }

    let trace = lines.join("\n");
    for secret in [ARGUMENT_PAYLOAD_SECRET, TOOL_OUTPUT_SECRET] {
        assert!(
            !trace.contains(secret),
            "trace leaked payload marker {secret:?}: {trace}"
        );
    }
}

fn assistant_tool_call(arguments_json: &str) -> String {
    json!({
        "choices": [{
            "message": {
                "role": "assistant",
                "tool_calls": [{
                    "id": "call_trace_1",
                    "type": "function",
                    "function": {
                        "name": "trace_echo",
                        "arguments": arguments_json,
                    },
                }],
            },
        }],
    })
    .to_string()
}
