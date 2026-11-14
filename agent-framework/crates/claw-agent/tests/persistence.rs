#![allow(clippy::unwrap_used)]

mod support;

use core::future::poll_fn;
use core::task::{Poll, Waker};
#[cfg(feature = "multiagent")]
use std::sync::atomic::AtomicUsize;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

use claw_agent::tools::{
    AsyncToolHandler, SyncToolHandler, Tool, ToolFuture, ToolGroup, ToolInvocation, ToolOutput,
    ToolResult, ToolSpec,
};
use claw_agent::{AgentPersistenceConfig, AgentSystem, Message, SessionId, SessionPersistence};
use claw_interface::{
    BlockingHttpAdapter, Cancel, ClawFs, ClawHttp, DiskFs, HttpJsonRequest, HttpResponse,
    HttpResponseFuture, HttpStatusCode, ImmediateTimer, SharedScriptHttp, StdThread, TokioExecutor,
};
#[cfg(feature = "multiagent")]
use claw_interface::{ClawTimer, HttpError, SleepOutcome, TimerFuture};
use futures_lite::future::block_on;
use futures_lite::StreamExt;
use serde_json::{json, Value};

use support::{install_script, llm_config, serialize_script, Sse};
use tempdir::TempDir;

type DiskSystem = AgentSystem<DiskFs, Sse<BlockingHttpAdapter<SharedScriptHttp>>, ImmediateTimer>;
type CancelledToolSystem = AgentSystem<DiskFs, Sse<CancelledToolHttp>, ImmediateTimer>;
#[cfg(feature = "multiagent")]
type PersistentSubagentSystem = AgentSystem<DiskFs, Sse<PersistentSubagentHttp>, PendingTimer>;

static CANCELLED_TOOL_REQUESTS: Mutex<Vec<String>> = Mutex::new(Vec::new());
#[cfg(feature = "multiagent")]
static PERSISTENT_SUBAGENT_POLLS: AtomicUsize = AtomicUsize::new(0);

#[test]
fn persistent_sessions_use_the_documented_layout_and_restore() {
    let _script = serialize_script();
    let temp = TempDir::new("persistence-layout").unwrap();
    let root = temp.path().to_string_lossy().into_owned();

    let first = {
        let system = build_system(&root, Vec::new());
        system.new_session(SessionPersistence::Persistent).unwrap()
    };
    assert!(DiskFs::absolute().exists(&format!("{root}/session_manager.bin")));
    assert!(DiskFs::absolute().exists(&format!("{root}/tool_registry.bin")));
    assert!(DiskFs::absolute().exists(&format!("{root}/sessions/{}.bin", first.to_wire())));

    let system = build_system(&root, Vec::new());
    assert_eq!(system.list_sessions(), vec![first]);
    let second = system.new_session(SessionPersistence::Persistent).unwrap();
    assert_eq!(second, SessionId::new(first.0.saturating_add(1)));
    assert_eq!(system.list_sessions(), vec![first, second]);
}

#[test]
#[cfg(feature = "multiagent")]
fn persistent_session_keeps_only_the_root_agent_on_disk() {
    PERSISTENT_SUBAGENT_POLLS.store(0, Ordering::SeqCst);
    let temp = TempDir::new("in-memory-subagent").unwrap();
    let root = temp.path().to_string_lossy().into_owned();
    let system = PersistentSubagentSystem::new::<StdThread, TokioExecutor>(
        DiskFs::absolute(),
        AgentPersistenceConfig {
            persistence_root: root.clone(),
            writable_skill_root: None,
            skill_roots: Vec::new(),
        },
    )
    .unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    let session = system.new_session(SessionPersistence::Persistent).unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.append(Message::text("spawn a persistent-session child"))).unwrap();
    let _ = support::drain_until_turn_ended(&mut events);
    wait_until_subagent_is_pending();

    assert!(DiskFs::absolute().exists(&format!("{root}/agents/agent-1.bin")));
    assert!(DiskFs::absolute().exists(&format!("{root}/transcript/1.jsonl")));
    assert!(DiskFs::absolute().exists(&format!("{root}/transcript/1.json")));
    assert!(!DiskFs::absolute().exists(&format!("{root}/agents/agent-2.bin")));
    assert!(!DiskFs::absolute().exists(&format!("{root}/transcript/2.jsonl")));
    assert!(!DiskFs::absolute().exists(&format!("{root}/transcript/2.json")));

    block_on(control.close()).unwrap();
}

#[test]
fn session_manager_payload_contains_both_counters() {
    let _script = serialize_script();
    let temp = TempDir::new("runtime-payload").unwrap();
    let root = temp.path().to_string_lossy().into_owned();
    {
        let system = build_system(&root, Vec::new());
        let _ = system.new_session(SessionPersistence::Persistent).unwrap();
    }

    let state = read_payload(&format!("{root}/session_manager.bin"));
    assert_eq!(
        state,
        json!({
            "agent_id_allocator": "agent-1",
            "session_id_allocator": "session-2",
        })
    );
}

#[test]
fn root_agent_inflight_toolcall_is_on_disk_before_the_tool_body_can_finish() {
    let _script = serialize_script();
    let temp = TempDir::new("inflight-toolcall").unwrap();
    let root = temp.path().to_string_lossy().into_owned();
    install_script(vec![
        assistant_tool_call("blocking_tool", json!({ "value": "held" })),
        support::assistant_text("done"),
    ]);

    let gate = Arc::new(ToolGate::default());
    let system = build_configured_system_with_tool_groups(
        &root,
        [ToolGroup::new(
            "test",
            true,
            [Tool::from_async(BlockingTool {
                gate: Arc::clone(&gate),
            })],
        )],
    );
    system.start_all().unwrap();
    let session = system.new_session(SessionPersistence::Persistent).unwrap();
    let (control, mut events) = system.open_session(session).unwrap();
    block_on(control.append(Message::text("run the blocking tool"))).unwrap();

    wait_until(&gate.started, "blocking tool did not start");
    let path = format!("{root}/agents/agent-1.bin");
    let inflight = read_payload(&path);
    assert_eq!(
        inflight["inflight_toolcalls"],
        json!([{
            "id": "call_persistence_1",
            "name": "blocking_tool",
            "arguments_json": r#"{"value":"held"}"#
        }])
    );

    gate.release();
    let _ = support::drain_until_turn_ended(&mut events);
    drop(control);
    drop(events);
    drop(system);

    let completed = read_payload(&path);
    assert_eq!(completed["inflight_toolcalls"], json!([]));
}

#[test]
fn cancelling_an_inflight_tool_does_not_poison_reloaded_request_history() {
    let temp = TempDir::new("cancelled-inflight-tool").unwrap();
    let root = temp.path().to_string_lossy().into_owned();
    cancelled_tool_requests().clear();

    let gate = Arc::new(ToolGate::default());
    let system = build_cancelled_tool_system(
        &root,
        [ToolGroup::new(
            "test",
            true,
            [Tool::from_async(BlockingTool {
                gate: Arc::clone(&gate),
            })],
        )],
    );
    system.start_all().unwrap();
    let session = system.new_session(SessionPersistence::Persistent).unwrap();
    let (control, mut events) = system.open_session(session).unwrap();
    block_on(control.append(Message::text("run the blocking tool"))).unwrap();

    wait_until(&gate.started, "blocking tool did not start");
    block_on(control.cancel()).unwrap();
    let _ = support::drain_until_turn_ended(&mut events);
    drop(control);
    drop(events);
    drop(system);

    let system = build_cancelled_tool_system(&root, std::iter::empty());
    system.start_all().unwrap();
    let (control, mut events) = system.open_session(session).unwrap();
    block_on(control.append(Message::text("continue after restart"))).unwrap();
    let _ = support::drain_until_turn_ended(&mut events);

    let requests = cancelled_tool_requests();
    assert_eq!(requests.len(), 2, "unexpected agent requests: {requests:?}");
    let request: Value = serde_json::from_str(&requests[1]).unwrap();
    let messages = request["messages"].as_array().unwrap();
    assert_tool_calls_are_closed(messages);
}

#[test]
fn deleting_an_inflight_session_removes_its_root_agent_and_transcript() {
    let _script = serialize_script();
    let temp = TempDir::new("delete-inflight-session").unwrap();
    let root = temp.path().to_string_lossy().into_owned();
    install_script(vec![
        assistant_tool_call("blocking_tool", json!({ "value": "held" })),
        support::assistant_text("done"),
    ]);

    let gate = Arc::new(ToolGate::default());
    let system = Arc::new(build_configured_system_with_tool_groups(
        &root,
        [ToolGroup::new(
            "test",
            true,
            [Tool::from_async(BlockingTool {
                gate: Arc::clone(&gate),
            })],
        )],
    ));
    system.start_all().unwrap();
    let session = system.new_session(SessionPersistence::Persistent).unwrap();
    let (control, mut events) = system.open_session(session).unwrap();
    block_on(control.append(Message::text("run the blocking tool"))).unwrap();

    wait_until(&gate.started, "blocking tool did not start");
    let agent_state = format!("{root}/agents/agent-1.bin");
    let transcript_data = format!("{root}/transcript/1.jsonl");
    let transcript_index = format!("{root}/transcript/1.json");
    assert!(DiskFs::absolute().exists(&agent_state));

    let deleting = Arc::clone(&system);
    let delete = thread::spawn(move || deleting.delete_session(session));
    gate.release();
    delete.join().unwrap().unwrap();

    assert!(!DiskFs::absolute().exists(&agent_state));
    assert!(!DiskFs::absolute().exists(&transcript_data));
    assert!(!DiskFs::absolute().exists(&transcript_index));
    assert!(!DiskFs::absolute().exists(&format!("{root}/sessions/{}.bin", session.to_wire())));
    block_on(async {
        while let Some(event) = events.next().await {
            let event = event.expect("Session stream failed");
            if matches!(event, claw_agent::SessionEvent::Closed(_)) {
                return;
            }
        }
        panic!("deleted Session stream ended without Closed");
    });
}

#[test]
fn session_payload_contains_only_restart_relevant_state() {
    let _script = serialize_script();
    let temp = TempDir::new("session-payload").unwrap();
    let root = temp.path().to_string_lossy().into_owned();
    let session = {
        let system = build_system(&root, Vec::new());
        system.new_session(SessionPersistence::Persistent).unwrap()
    };

    let json = read_payload(&format!("{root}/sessions/{}.bin", session.to_wire()));
    assert_eq!(
        json,
        json!({
            "reasoning_effort": "medium",
            "permission_level": "allow_all",
            "root_agent": null,
        })
    );
}

#[test]
fn startup_purges_agent_and_transcript_without_a_referencing_session() {
    let _script = serialize_script();
    let temp = TempDir::new("purge-orphan-agent").unwrap();
    let root = temp.path().to_string_lossy().into_owned();
    let session = create_persisted_root(&root);
    let session_state = format!("{root}/sessions/{}.bin", session.to_wire());
    let agent_state = format!("{root}/agents/agent-1.bin");
    let transcript_data = format!("{root}/transcript/1.jsonl");
    let transcript_index = format!("{root}/transcript/1.json");

    DiskFs::absolute().remove(&session_state).unwrap();
    assert!(DiskFs::absolute().exists(&agent_state));
    assert!(DiskFs::absolute().exists(&transcript_data));
    assert!(DiskFs::absolute().exists(&transcript_index));

    drop(build_system(&root, Vec::new()));

    assert!(!DiskFs::absolute().exists(&agent_state));
    assert!(!DiskFs::absolute().exists(&transcript_data));
    assert!(!DiskFs::absolute().exists(&transcript_index));
}

#[test]
fn startup_purges_transcript_without_an_agent_record() {
    let _script = serialize_script();
    let temp = TempDir::new("purge-orphan-transcript").unwrap();
    let root = temp.path().to_string_lossy().into_owned();
    let transcript_data = format!("{root}/transcript/41.jsonl");
    let transcript_index = format!("{root}/transcript/41.json");

    DiskFs::absolute()
        .write_atomic(&transcript_data, b"")
        .unwrap();
    DiskFs::absolute()
        .write_atomic(&transcript_index, b"")
        .unwrap();
    assert!(DiskFs::absolute().exists(&transcript_data));
    assert!(DiskFs::absolute().exists(&transcript_index));

    drop(build_system(&root, Vec::new()));

    assert!(!DiskFs::absolute().exists(&transcript_data));
    assert!(!DiskFs::absolute().exists(&transcript_index));
}

#[test]
fn startup_clears_a_session_root_whose_agent_record_is_missing() {
    let _script = serialize_script();
    let temp = TempDir::new("purge-dangling-root").unwrap();
    let root = temp.path().to_string_lossy().into_owned();
    let session = create_persisted_root(&root);
    let session_state = format!("{root}/sessions/{}.bin", session.to_wire());
    let agent_state = format!("{root}/agents/agent-1.bin");
    let transcript_data = format!("{root}/transcript/1.jsonl");
    let transcript_index = format!("{root}/transcript/1.json");

    DiskFs::absolute().remove(&agent_state).unwrap();
    assert!(DiskFs::absolute().exists(&transcript_data));
    assert!(DiskFs::absolute().exists(&transcript_index));

    drop(build_system(&root, Vec::new()));

    let state = read_payload(&session_state);
    assert_eq!(state["root_agent"], Value::Null);
    assert!(state.get("root_inflight_toolcalls").is_none());
    assert!(!DiskFs::absolute().exists(&transcript_data));
    assert!(!DiskFs::absolute().exists(&transcript_index));
}

#[test]
fn ephemeral_sessions_do_not_enter_the_persisted_collection() {
    let _script = serialize_script();
    let temp = TempDir::new("ephemeral-session").unwrap();
    let root = temp.path().to_string_lossy().into_owned();

    let ephemeral = {
        let system = build_system(&root, Vec::new());
        let session = system.new_session(SessionPersistence::Ephemeral).unwrap();
        assert_eq!(system.list_sessions(), vec![session]);
        assert!(!DiskFs::absolute().exists(&format!("{root}/sessions/{}.bin", session.to_wire())));
        session
    };

    let system = build_system(&root, Vec::new());
    assert!(system.list_sessions().is_empty());
    assert_eq!(
        system.new_session(SessionPersistence::Persistent).unwrap(),
        SessionId::new(ephemeral.0.saturating_add(1))
    );
}

#[test]
fn explicit_tool_override_survives_rebuild() {
    let _script = serialize_script();
    let temp = TempDir::new("tool-overrides").unwrap();
    let root = temp.path().to_string_lossy().into_owned();

    {
        install_script(Vec::new());
        let system = build_configured_system_with_tool_groups(
            &root,
            [ToolGroup::new("test", true, [Tool::from_sync(EchoTool)])],
        );
        system.disable_tool("echo").unwrap();
    }

    install_script(Vec::new());
    let system = build_configured_system_with_tool_groups(
        &root,
        [ToolGroup::new("test", true, [Tool::from_sync(EchoTool)])],
    );
    system.start_all().unwrap();

    let json = read_payload(&format!("{root}/tool_registry.bin"));
    assert_eq!(json["overrides"]["echo"], false);
}

#[test]
fn deleting_a_session_removes_it_from_the_directory_registry() {
    let _script = serialize_script();
    let temp = TempDir::new("delete-session").unwrap();
    let root = temp.path().to_string_lossy().into_owned();
    let session = {
        let system = build_system(&root, Vec::new());
        let session = system.new_session(SessionPersistence::Persistent).unwrap();
        system.delete_session(session).unwrap();
        assert!(!DiskFs::absolute().exists(&format!("{root}/sessions/{}.bin", session.to_wire())));
        session
    };

    let system = build_system(&root, Vec::new());
    assert!(!system.list_sessions().contains(&session));
}

fn create_persisted_root(root: &str) -> SessionId {
    let system = build_system(root, vec![support::assistant_text("done")]);
    system.start_all().unwrap();
    let session = system.new_session(SessionPersistence::Persistent).unwrap();
    let (control, mut events) = system.open_session(session).unwrap();
    block_on(control.append(Message::text("create the root agent"))).unwrap();
    let _ = support::drain_until_turn_ended(&mut events);
    drop(events);
    drop(system);
    session
}

fn read_payload(path: &str) -> Value {
    let bytes = DiskFs::absolute().read(path).unwrap();
    assert!(bytes.len() >= std::mem::size_of::<u32>());
    serde_json::from_slice(&bytes[std::mem::size_of::<u32>()..]).unwrap()
}

fn build_system(root: &str, bodies: Vec<String>) -> DiskSystem {
    install_script(bodies);
    build_configured_system(root)
}

fn build_configured_system(root: &str) -> DiskSystem {
    build_configured_system_with_tool_groups(root, std::iter::empty())
}

fn build_configured_system_with_tool_groups(
    root: &str,
    tool_groups: impl IntoIterator<Item = ToolGroup>,
) -> DiskSystem {
    let system = DiskSystem::with_tool_groups::<StdThread, TokioExecutor>(
        DiskFs::absolute(),
        AgentPersistenceConfig {
            persistence_root: root.to_owned(),
            writable_skill_root: None,
            skill_roots: Vec::new(),
        },
        tool_groups,
    )
    .unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    system
}

fn build_cancelled_tool_system(
    root: &str,
    tool_groups: impl IntoIterator<Item = ToolGroup>,
) -> CancelledToolSystem {
    let system = CancelledToolSystem::with_tool_groups::<StdThread, TokioExecutor>(
        DiskFs::absolute(),
        AgentPersistenceConfig {
            persistence_root: root.to_owned(),
            writable_skill_root: None,
            skill_roots: Vec::new(),
        },
        tool_groups,
    )
    .unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    system
}

#[derive(Default)]
struct CancelledToolHttp;

impl ClawHttp for CancelledToolHttp {
    fn post_json<'a>(
        &'a mut self,
        request: &'a HttpJsonRequest<'a>,
        _cancel: Cancel<'a>,
    ) -> HttpResponseFuture<'a> {
        let body = request.body.to_owned();
        Box::pin(async move {
            let response = if is_agent_iteration_request(&body) {
                let request_number = {
                    let mut requests = cancelled_tool_requests();
                    requests.push(body);
                    requests.len()
                };
                if request_number == 1 {
                    assistant_tool_call("blocking_tool", json!({ "value": "held" }))
                } else {
                    support::assistant_text("continued")
                }
            } else {
                support::assistant_text("[]")
            };
            Ok(HttpResponse {
                status_code: HttpStatusCode::OK,
                body: response,
            })
        })
    }
}

fn is_agent_iteration_request(body: &str) -> bool {
    let Ok(value) = serde_json::from_str::<Value>(body) else {
        return false;
    };
    value.get("tools").is_some() && value.get("response_format").is_none()
}

fn assert_tool_calls_are_closed(messages: &[Value]) {
    let mut pending = Vec::new();
    for message in messages {
        let role = message["role"].as_str();
        match role {
            Some("assistant") => {
                assert!(
                    pending.is_empty(),
                    "assistant message followed unclosed tool calls {pending:?}"
                );
                pending.extend(
                    message["tool_calls"]
                        .as_array()
                        .into_iter()
                        .flatten()
                        .filter_map(|call| call["id"].as_str().map(str::to_owned)),
                );
            }
            Some("tool") => {
                let id = message["tool_call_id"].as_str().unwrap();
                let Some(index) = pending.iter().position(|pending_id| pending_id == id) else {
                    panic!("tool result {id:?} has no pending tool call");
                };
                pending.remove(index);
            }
            _ => assert!(
                pending.is_empty(),
                "{role:?} message followed unclosed tool calls {pending:?}"
            ),
        }
    }
    assert!(
        pending.is_empty(),
        "request ended with unclosed tool calls {pending:?}"
    );
}

fn cancelled_tool_requests() -> std::sync::MutexGuard<'static, Vec<String>> {
    CANCELLED_TOOL_REQUESTS
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}

#[derive(Default)]
#[cfg(feature = "multiagent")]
struct PendingTimer;

#[cfg(feature = "multiagent")]
impl ClawTimer for PendingTimer {
    fn sleep<'a>(
        &'a mut self,
        _duration: core::time::Duration,
        _cancel: Cancel<'a>,
    ) -> TimerFuture<'a> {
        Box::pin(core::future::pending::<SleepOutcome>())
    }
}

#[derive(Default)]
#[cfg(feature = "multiagent")]
struct PersistentSubagentHttp;

#[cfg(feature = "multiagent")]
impl ClawHttp for PersistentSubagentHttp {
    fn post_json<'a>(
        &'a mut self,
        request: &'a HttpJsonRequest<'a>,
        cancel: Cancel<'a>,
    ) -> HttpResponseFuture<'a> {
        let body = request.body.to_owned();
        Box::pin(async move {
            if body.contains("\"response_format\"") || !body.contains("\"tools\"") {
                return Ok(HttpResponse {
                    status_code: HttpStatusCode::OK,
                    body: support::assistant_text("[]"),
                });
            }
            if body.contains("subagent spawned by the root agent") {
                return futures_lite::future::poll_fn(|context| {
                    PERSISTENT_SUBAGENT_POLLS.fetch_add(1, Ordering::SeqCst);
                    if cancel.is_cancelled() {
                        return Poll::Ready(Err(HttpError::Aborted));
                    }
                    context.waker().wake_by_ref();
                    Poll::Pending
                })
                .await;
            }
            let response = if body.contains("call_persist_child") {
                support::assistant_text("child accepted")
            } else {
                json!({
                    "choices": [{
                        "message": {
                            "role": "assistant",
                            "tool_calls": [{
                                "id": "call_persist_child",
                                "type": "function",
                                "function": {
                                    "name": "subagent_spawn",
                                    "arguments": json!({
                                        "kind": "worker",
                                        "name": "transient",
                                        "goal": "remain pending",
                                        "timeout_ms": 60_000,
                                    }).to_string(),
                                }
                            }]
                        }
                    }]
                })
                .to_string()
            };
            Ok(HttpResponse {
                status_code: HttpStatusCode::OK,
                body: response,
            })
        })
    }
}

#[cfg(feature = "multiagent")]
fn wait_until_subagent_is_pending() {
    let deadline = Instant::now() + Duration::from_secs(1);
    while PERSISTENT_SUBAGENT_POLLS.load(Ordering::SeqCst) == 0 {
        assert!(
            Instant::now() < deadline,
            "subagent did not enter its pending HTTP request"
        );
        thread::yield_now();
    }
}

fn assistant_tool_call(name: &str, arguments: Value) -> String {
    json!({
        "choices": [{
            "message": {
                "role": "assistant",
                "tool_calls": [{
                    "id": "call_persistence_1",
                    "type": "function",
                    "function": {
                        "name": name,
                        "arguments": arguments.to_string()
                    }
                }]
            }
        }]
    })
    .to_string()
}

#[derive(Default)]
struct ToolGate {
    started: AtomicBool,
    released: AtomicBool,
    waker: Mutex<Option<Waker>>,
}

impl ToolGate {
    fn release(&self) {
        self.released.store(true, Ordering::SeqCst);
        if let Some(waker) = self
            .waker
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner())
            .take()
        {
            waker.wake();
        }
    }
}

struct BlockingTool {
    gate: Arc<ToolGate>,
}

impl ToolSpec for BlockingTool {
    fn name(&self) -> &str {
        "blocking_tool"
    }

    fn schema(&self) -> &str {
        r#"{"type":"function","function":{"name":"blocking_tool"}}"#
    }
}

impl AsyncToolHandler for BlockingTool {
    fn invoke<'a>(&'a self, _call: &'a ToolInvocation) -> ToolFuture<'a> {
        Box::pin(poll_fn(move |context| {
            self.gate.started.store(true, Ordering::SeqCst);
            if self.gate.released.load(Ordering::SeqCst) {
                return Poll::Ready(Ok(ToolOutput {
                    content: "released".to_owned(),
                    ok: true,
                }));
            }
            *self
                .gate
                .waker
                .lock()
                .unwrap_or_else(|poisoned| poisoned.into_inner()) = Some(context.waker().clone());
            Poll::Pending
        }))
    }
}

fn wait_until(flag: &AtomicBool, failure: &str) {
    let deadline = Instant::now() + Duration::from_secs(5);
    while !flag.load(Ordering::SeqCst) {
        assert!(Instant::now() < deadline, "{failure}");
        thread::yield_now();
    }
}

struct EchoTool;

impl ToolSpec for EchoTool {
    fn name(&self) -> &str {
        "echo"
    }

    fn schema(&self) -> &str {
        r#"{"type":"function","function":{"name":"echo"}}"#
    }
}

impl SyncToolHandler for EchoTool {
    fn invoke(&self, call: &ToolInvocation) -> ToolResult<ToolOutput> {
        Ok(ToolOutput {
            content: call.arguments_json().to_owned(),
            ok: true,
        })
    }
}

#[test]
fn history_reads_committed_messages_without_taking_the_session_stream() {
    let _script = serialize_script();
    let temp = TempDir::new("session-history").unwrap();
    let root = temp.path().to_string_lossy().into_owned();
    let session;
    {
        let system = build_system(
            &root,
            vec![
                support::assistant_text("first reply"),
                support::assistant_text("second reply"),
            ],
        );
        session = system.new_session(SessionPersistence::Persistent).unwrap();
        assert!(system.session_history(session).unwrap().messages.is_empty());
        let ephemeral = system.new_session(SessionPersistence::Ephemeral).unwrap();
        assert!(matches!(
            system.session_history(ephemeral),
            Err(claw_agent::SessionHistoryError::Ephemeral(_))
        ));
        let (control, mut events) = system.open_session(session).unwrap();
        for prompt in ["first question", "second question"] {
            block_on(control.append(Message::text(prompt))).unwrap();
            support::drain_until_turn_ended(&mut events);
            assert!(!system.session_history(session).unwrap().active);
        }
        let history = system.session_history(session).unwrap();
        let content: Vec<_> = history
            .messages
            .iter()
            .filter_map(|message| message.get("content").and_then(Value::as_str))
            .collect();
        assert!(content.contains(&"first question"));
        assert!(content.contains(&"second reply"));
        block_on(control.close()).unwrap();
    }
    let system = build_system(&root, Vec::new());
    assert!(!system.session_history(session).unwrap().messages.is_empty());
    system.delete_session(session).unwrap();
    assert!(matches!(
        system.session_history(session),
        Err(claw_agent::SessionHistoryError::SessionNotFound(_))
    ));
}
