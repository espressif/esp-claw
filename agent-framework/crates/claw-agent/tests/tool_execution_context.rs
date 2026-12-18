#![allow(clippy::unwrap_used)]
mod support;
use claw_agent::tools::{
    SyncToolHandler, Tool, ToolExecutionContext, ToolGroup, ToolInvocation, ToolOutput, ToolResult,
    ToolSpec,
};
use claw_agent::{AgentSystem, ApiPurpose, Message, SessionPersistence};
use claw_interface::{
    BlockingHttpAdapter, Cancel, ClawTimer, MemFs, SharedScriptHttp, StdThread, TimerFuture,
    TokioExecutor,
};
use futures_lite::future::block_on;
use serde_json::{json, Value};
use std::sync::{Arc, Mutex};
use support::{
    assistant_text, drain_until_turn_ended, llm_config, mem_root, persistence, serialize_script,
    Sse,
};
type TestSystem = AgentSystem<MemFs, Sse<BlockingHttpAdapter<SharedScriptHttp>>, PendingTimer>;
#[derive(Default)]
struct PendingTimer;
impl ClawTimer for PendingTimer {
    fn sleep<'a>(&'a mut self, _: core::time::Duration, _: Cancel<'a>) -> TimerFuture<'a> {
        Box::pin(core::future::pending())
    }
}
struct Probe(Arc<Mutex<Vec<ToolExecutionContext>>>);
impl ToolSpec for Probe {
    fn name(&self) -> &str {
        "probe_context"
    }
    fn schema(&self) -> &str {
        r#"{"type":"function","function":{"name":"probe_context","parameters":{"type":"object"}}}"#
    }
}
impl SyncToolHandler for Probe {
    fn invoke(&self, call: &ToolInvocation) -> ToolResult<ToolOutput> {
        let context = *call
            .host_context()
            .expect("Session supplies a trusted context");
        assert_ne!(context.session_id, 999);
        self.0.lock().unwrap().push(context);
        Ok(ToolOutput {
            content: "captured".into(),
            ok: true,
        })
    }
}
fn call(name: &str, args: Value) -> String {
    json!({"choices":[{"message":{"role":"assistant","tool_calls":[{
        "id":"provider-call", "type":"function", "function":{"name":name,"arguments":args.to_string()}
    }]}}]}).to_string()
}
fn system(script: Vec<String>, seen: Arc<Mutex<Vec<ToolExecutionContext>>>) -> TestSystem {
    SharedScriptHttp::install(script);
    let system = TestSystem::with_tool_groups::<StdThread, TokioExecutor>(
        MemFs::new(),
        persistence(&mem_root("host-context")),
        [ToolGroup::new(
            "probe",
            true,
            [Tool::from_sync(Probe(seen))],
        )],
    )
    .unwrap();
    system
        .link_api(llm_config(), ApiPurpose::RootAgent, true)
        .unwrap();
    system.start_all().unwrap();
    system
}
#[test]
fn sessions_and_turns_supply_identity_independent_of_model_arguments() {
    let _script = serialize_script();
    let probe = call(
        "probe_context",
        json!({"session_id":999,"agent_id":999,"turn_id":999,"host_context":{"session_id":999}}),
    );
    let seen = Arc::new(Mutex::new(Vec::new()));
    let system = system(
        vec![
            probe.clone(),
            assistant_text("one"),
            probe.clone(),
            assistant_text("two"),
            probe,
            assistant_text("three"),
        ],
        Arc::clone(&seen),
    );
    let first = system.new_session(SessionPersistence::Ephemeral).unwrap();
    let second = system.new_session(SessionPersistence::Ephemeral).unwrap();
    let (one, mut events_one) = system.open_session(first).unwrap();
    let (two, mut events_two) = system.open_session(second).unwrap();
    block_on(one.append(Message::text("first"))).unwrap();
    drain_until_turn_ended(&mut events_one);
    block_on(two.append(Message::text("second"))).unwrap();
    drain_until_turn_ended(&mut events_two);
    block_on(one.append(Message::text("next turn"))).unwrap();
    drain_until_turn_ended(&mut events_one);
    let seen = seen.lock().unwrap();
    assert_eq!(seen.len(), 3);
    assert_eq!((seen[0].session_id, seen[0].turn_id), (first.0, 1));
    assert_eq!((seen[1].session_id, seen[1].turn_id), (second.0, 1));
    assert_eq!((seen[2].session_id, seen[2].turn_id), (first.0, 2));
    assert_eq!(seen[0].agent_id, seen[2].agent_id);
    assert_ne!(seen[0].agent_id, seen[1].agent_id);
}
#[cfg(feature = "multiagent")]
#[test]
fn child_dispatch_inherits_the_callers_session_and_turn_but_uses_its_own_agent_id() {
    let _script = serialize_script();
    let seen = Arc::new(Mutex::new(Vec::new()));
    let system = system(
        vec![
            call("probe_context", json!({})),
            call(
                "subagent_run",
                json!({"kind":"worker","name":"child","goal":"inspect identity","timeout_ms":60000}),
            ),
            call("probe_context", json!({})),
            assistant_text("child done"),
            assistant_text("root done"),
        ],
        Arc::clone(&seen),
    );
    let session = system.new_session(SessionPersistence::Ephemeral).unwrap();
    let (control, mut events) = system.open_session(session).unwrap();
    block_on(control.append(Message::text("delegate"))).unwrap();
    drain_until_turn_ended(&mut events);
    let seen = seen.lock().unwrap();
    assert_eq!(seen.len(), 2);
    assert_eq!((seen[0].session_id, seen[0].turn_id), (session.0, 1));
    assert_eq!((seen[1].session_id, seen[1].turn_id), (session.0, 1));
    assert_ne!(seen[0].agent_id, seen[1].agent_id);
}
