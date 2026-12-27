#![allow(clippy::unwrap_used)]

mod support;
use support::Sse;

use core::future::Future;
use core::pin::Pin;
use core::task::{Context, Poll, Waker};
use std::collections::BTreeMap;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::{Mutex, MutexGuard};

use claw_agent::{
    stream::StreamPart, AgentSystem, InputRequestId, InputRequestKind, IterationEvent, IterationId,
    Message, PermissionLevel, SessionEvent, TurnEvent, TurnId, TurnOrigin,
};
use claw_interface::{
    Cancel, ClawHttp, ClawTimer, HttpJsonRequest, HttpResponse, HttpResponseFuture, HttpStatusCode,
    MemFs, SleepOutcome, StdThread, TimerFuture, TokioExecutor,
};
use futures_lite::future::block_on;
use futures_lite::StreamExt;
use serde_json::{json, Value};
use support::{
    assistant_text, csv_dicts, drain_until_turn_ended, llm_config, mem_root, persistence,
};

type SubagentSystem = AgentSystem<MemFs, Sse<SubagentHttp>, ManualTimer>;

static SUBAGENT_LOCK: Mutex<()> = Mutex::new(());
static SUBAGENT_STATE: Mutex<Option<SubagentCaseState>> = Mutex::new(None);
static CONTROL_WORKER_POLLS: AtomicUsize = AtomicUsize::new(0);
static RELEASE_HELD_WORKER: std::sync::atomic::AtomicBool =
    std::sync::atomic::AtomicBool::new(false);
static RELEASE_TIMEOUTS: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);
static TIMEOUT_WAKERS: Mutex<Vec<Waker>> = Mutex::new(Vec::new());

#[derive(Default)]
struct ManualTimer;

impl ClawTimer for ManualTimer {
    fn sleep<'a>(
        &'a mut self,
        _duration: core::time::Duration,
        cancel: Cancel<'a>,
    ) -> TimerFuture<'a> {
        Box::pin(ManualSleep { cancel })
    }
}

struct ManualSleep<'a> {
    cancel: Cancel<'a>,
}

impl Future for ManualSleep<'_> {
    type Output = SleepOutcome;

    fn poll(self: Pin<&mut Self>, context: &mut Context<'_>) -> Poll<Self::Output> {
        if self.cancel.is_cancelled() {
            return Poll::Ready(SleepOutcome::Cancelled);
        }
        if RELEASE_TIMEOUTS.load(Ordering::SeqCst) {
            return Poll::Ready(SleepOutcome::Completed);
        }
        let mut wakers = TIMEOUT_WAKERS
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner());
        if !wakers.iter().any(|waker| waker.will_wake(context.waker())) {
            wakers.push(context.waker().clone());
        }
        Poll::Pending
    }
}

#[test]
fn subagent_lifecycle_csv_matrix_drives_background_results_and_graph_updates() {
    let _lock = SUBAGENT_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());

    for row in csv_dicts(include_str!("fixtures/subagent_lifecycle_cases.csv")) {
        let fixture = Fixture::from_row(&row);
        install_case(fixture.clone(), SpawnMode::Detached);

        let root = mem_root("subagent-lifecycle");
        let system =
            SubagentSystem::new::<StdThread, TokioExecutor>(MemFs::new(), persistence(&root))
                .unwrap();
        system
            .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
            .unwrap();
        let session = system
            .new_session(claw_agent::SessionPersistence::Persistent)
            .unwrap();
        let (control, mut events) = system.open_session(session).unwrap();

        block_on(control.append(Message::text(format!("delegate {}", fixture.case)))).unwrap();
        let delegated_turn = drain_until_turn_ended(&mut events);
        assert_turn(&delegated_turn, TurnId(1), TurnOrigin::User, &fixture.case);
        assert_eq!(
            iteration_ids(&delegated_turn),
            vec![IterationId(0), IterationId(1), IterationId(2)],
            "case {}",
            fixture.case
        );
        assert_eq!(
            tools_events(&delegated_turn),
            vec!["subagent_spawn".to_string()],
            "case {}",
            fixture.case
        );
        assert_eq!(
            output_fragments(&delegated_turn),
            vec![fixture.spawn_ack.clone(), fixture.background_output.clone()],
            "case {}",
            fixture.case
        );

        block_on(control.append(Message::text(format!("supervise {}", fixture.case)))).unwrap();
        let supervision_turn = drain_until_turn_ended(&mut events);
        assert_turn(
            &supervision_turn,
            TurnId(2),
            TurnOrigin::User,
            &fixture.case,
        );
        assert_eq!(
            iteration_ids(&supervision_turn),
            vec![IterationId(0), IterationId(1), IterationId(2)],
            "case {}",
            fixture.case
        );
        assert_eq!(
            tools_events(&supervision_turn),
            vec![
                "subagent".to_string(),
                "subagent".to_string(),
                "subagent".to_string(),
                "subagent".to_string(),
            ],
            "case {}",
            fixture.case
        );
        assert_eq!(
            output_fragments(&supervision_turn),
            vec![fixture.supervision_output.clone()],
            "case {}",
            fixture.case
        );
        assert!(error_messages(&supervision_turn).is_empty());

        assert_request_history(&fixture);
    }
}

#[test]
fn subagent_run_returns_the_child_result_to_the_same_tool_call_and_turn() {
    let _lock = SUBAGENT_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    let fixture = csv_dicts(include_str!("fixtures/subagent_lifecycle_cases.csv"))
        .into_iter()
        .map(|row| Fixture::from_row(&row))
        .next()
        .expect("subagent fixture");
    install_case(fixture.clone(), SpawnMode::Joined);

    let root = mem_root("subagent-foreground");
    let system =
        SubagentSystem::new::<StdThread, TokioExecutor>(MemFs::new(), persistence(&root)).unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.append(Message::text("delegate in foreground"))).unwrap();
    let turn = drain_until_turn_ended(&mut events);
    assert_turn(&turn, TurnId(1), TurnOrigin::User, &fixture.case);
    assert_eq!(iteration_ids(&turn), vec![IterationId(0), IterationId(1)]);
    assert_eq!(tools_events(&turn), vec!["subagent_run".to_string()]);
    assert_eq!(output_fragments(&turn), vec![fixture.spawn_ack.clone()]);

    let requests = recorded_requests();
    let root_requests = requests
        .iter()
        .filter(|request| request.kind == RequestKind::Root)
        .collect::<Vec<_>>();
    assert_eq!(root_requests.len(), 2);
    assert_eq!(worker_request_count(), 1);
    let child = extract_child_id(&root_requests[1].body).expect("foreground result has child id");
    assert!(tool_message_content(&root_requests[1].body)
        .join("\n")
        .contains(&format!(
            "[subagent] id: {child}, result: true, message: {}",
            fixture.worker_output
        )));
    let request: Value = serde_json::from_str(&root_requests[1].body).expect("valid request body");
    assert!(!request["messages"]
        .as_array()
        .expect("request messages")
        .iter()
        .any(|message| {
            message["role"].as_str() == Some("user")
                && message["content"]
                    .as_str()
                    .is_some_and(|content| content.starts_with("[subagent]"))
        }));
}

#[test]
fn subagent_run_child_approval_resumes_the_child_without_entering_either_transcript() {
    let _lock = SUBAGENT_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    install_approval_case();

    let root = mem_root("subagent-foreground-approval");
    let system =
        SubagentSystem::new::<StdThread, TokioExecutor>(MemFs::new(), persistence(&root)).unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.set_permission_level(PermissionLevel::Ask)).unwrap();
    block_on(control.append(Message::text("delegate with approval"))).unwrap();
    let (root_approval, root_kind) = block_on(wait_for_input_request(&mut events));
    assert!(matches!(
        root_kind,
        InputRequestKind::PermissionApproval { tool_call, reason }
            if tool_call.name == "subagent_run" && reason.contains("subagent_run")
    ));
    block_on(control.respond(root_approval, Message::text("approve"))).unwrap();

    let (child_approval, child_kind) = block_on(wait_for_input_request(&mut events));
    assert!(matches!(
        child_kind,
        InputRequestKind::PermissionApproval { tool_call, reason }
            if tool_call.name == "conversation_end" && reason.contains("conversation_end")
    ));
    block_on(control.respond(child_approval, Message::text("approve"))).unwrap();

    let turn = drain_until_turn_ended(&mut events);
    assert_eq!(root_approval, InputRequestId(1));
    assert_eq!(child_approval, InputRequestId(2));
    assert_eq!(output_fragments(&turn), vec!["root received child"]);

    let requests = recorded_requests();
    assert_eq!(
        requests
            .iter()
            .filter(|request| request.kind == RequestKind::Root)
            .count(),
        2
    );
    assert_eq!(
        requests
            .iter()
            .filter(|request| request.kind == RequestKind::Worker)
            .count(),
        1,
        "the child must execute its held call instead of asking the AI to repeat it"
    );
    assert_eq!(
        requests
            .iter()
            .filter(|request| request.kind == RequestKind::Permission)
            .count(),
        2
    );
    assert!(requests
        .iter()
        .all(|request| !request.body.contains("[approval]")));
}

#[test]
fn subagent_run_child_timeout_cancels_its_pending_approval_and_resumes_the_root() {
    let _lock = SUBAGENT_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    install_approval_case();

    let root = mem_root("subagent-approval-timeout");
    let system =
        SubagentSystem::new::<StdThread, TokioExecutor>(MemFs::new(), persistence(&root)).unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.set_permission_level(PermissionLevel::Ask)).unwrap();
    block_on(control.append(Message::text("delegate and let approval time out"))).unwrap();
    let (root_approval, _) = block_on(wait_for_input_request(&mut events));
    block_on(control.respond(root_approval, Message::text("approve"))).unwrap();
    let (_child_approval, child_kind) = block_on(wait_for_input_request(&mut events));
    assert!(matches!(
        child_kind,
        InputRequestKind::PermissionApproval { tool_call, reason }
            if tool_call.name == "conversation_end" && reason.contains("conversation_end")
    ));

    release_timers();
    let turn = drain_until_turn_ended(&mut events);

    assert_eq!(output_fragments(&turn), vec!["root received child"]);
    assert!(recorded_requests()
        .iter()
        .filter(|request| request.kind == RequestKind::Root)
        .any(|request| {
            request.body.contains("result: false")
                && request.body.contains("timed out after 60000 ms")
        }));
}

#[test]
fn a_user_turn_can_run_while_a_background_subagent_is_still_working() {
    let _lock = SUBAGENT_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    install_background_concurrency_case();

    let root = mem_root("subagent-background-concurrency");
    let system =
        SubagentSystem::new::<StdThread, TokioExecutor>(MemFs::new(), persistence(&root)).unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();
    assert_eq!(system.active_subagents(), 0);

    block_on(control.append(Message::text("start background work"))).unwrap();
    let delegated = drain_until_turn_ended(&mut events);
    assert_turn(&delegated, TurnId(1), TurnOrigin::User, "background");
    wait_until_control_worker_is_pending("background");
    assert_eq!(system.active_subagents(), 1);

    block_on(control.append(Message::text("answer while it runs"))).unwrap();
    let concurrent = drain_until_turn_ended(&mut events);
    assert_turn(&concurrent, TurnId(2), TurnOrigin::User, "concurrent user");
    assert_eq!(
        output_fragments(&concurrent),
        vec!["root stayed responsive"]
    );
    assert_eq!(system.active_subagents(), 1);

    RELEASE_HELD_WORKER.store(true, Ordering::SeqCst);
    let delivered = drain_until_turn_ended(&mut events);
    assert!(matches!(
        delivered.first(),
        Some(SessionEvent::Turn(TurnEvent::Started {
            turn: TurnId(3),
            origin: TurnOrigin::ToolCall { .. },
        }))
    ));
    assert!(matches!(
        delivered.last(),
        Some(SessionEvent::Turn(TurnEvent::Ended { turn: TurnId(3) }))
    ));
    assert_eq!(output_fragments(&delivered), vec!["background delivered"]);
    assert_eq!(system.active_subagents(), 0);
}

#[test]
fn completed_background_child_stays_pending_delivery_until_result_enters_context() {
    let _lock = SUBAGENT_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    install_pending_delivery_inspection_case();

    let root = mem_root("subagent-pending-delivery-inspection");
    let system =
        SubagentSystem::new::<StdThread, TokioExecutor>(MemFs::new(), persistence(&root)).unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.append(Message::text("inspect completed delivery"))).unwrap();
    let turn = drain_until_turn_ended(&mut events);

    assert_turn(&turn, TurnId(1), TurnOrigin::User, "pending delivery");
    assert_eq!(
        tools_events(&turn),
        vec![
            "subagent_spawn".to_owned(),
            "subagent".to_owned(),
            "subagent".to_owned(),
        ]
    );
    assert_eq!(output_fragments(&turn), vec!["detached result observed"]);
}

#[test]
fn cancelled_subagent_run_deletes_its_subagent() {
    let _lock = SUBAGENT_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());

    let control_name = "cancel";
    install_control_case(control_name);
    let root = mem_root("subagent-turn-control");
    let system =
        SubagentSystem::new::<StdThread, TokioExecutor>(MemFs::new(), persistence(&root)).unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.append(Message::text(format!("delegate then {control_name}")))).unwrap();
    wait_until_control_worker_is_pending(control_name);
    block_on(control.cancel()).unwrap();
    block_on(control.append(Message::text(format!("inspect after {control_name}")))).unwrap();

    let controlled_turn = drain_until_turn_ended(&mut events);
    assert_turn(&controlled_turn, TurnId(1), TurnOrigin::User, control_name);

    let inspection_turn = drain_until_turn_ended(&mut events);
    assert_turn(&inspection_turn, TurnId(2), TurnOrigin::User, control_name);
    assert_eq!(
        output_fragments(&inspection_turn),
        vec![format!("{control_name} graph inspected")],
    );

    let list_result = control_list_result();
    assert!(
        list_result.contains(r#""subagents":[]"#),
        "cancel should delete every spawned subagent: {list_result}"
    );
}

#[test]
fn subagent_run_timeout_fails_the_tool_call_and_deletes_the_subtree() {
    let _lock = SUBAGENT_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    install_timeout_case(SpawnMode::Joined);

    let root = mem_root("subagent-foreground-timeout");
    let system =
        SubagentSystem::new::<StdThread, TokioExecutor>(MemFs::new(), persistence(&root)).unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.append(Message::text("start foreground timeout"))).unwrap();
    wait_until_control_worker_is_pending("foreground timeout");
    release_timers();
    let turn = drain_until_turn_ended(&mut events);

    assert_eq!(output_fragments(&turn), vec!["foreground timeout observed"]);
    assert!(error_messages(&turn).is_empty());
    assert!(
        control_list_result().contains(r#""subagents":[]"#),
        "foreground timeout must remove the child before the tool resumes"
    );
}

#[test]
fn background_timeout_reports_a_failed_subagent_turn_and_deletes_the_subtree() {
    let _lock = SUBAGENT_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    install_timeout_case(SpawnMode::Detached);

    let root = mem_root("subagent-background-timeout");
    let system =
        SubagentSystem::new::<StdThread, TokioExecutor>(MemFs::new(), persistence(&root)).unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.append(Message::text("start background timeout"))).unwrap();
    let delegated = drain_until_turn_ended(&mut events);
    assert_eq!(
        output_fragments(&delegated),
        vec!["timeout worker requested"]
    );
    wait_until_control_worker_is_pending("background timeout");

    release_timers();
    let timed_out = drain_until_turn_ended(&mut events);

    assert!(matches!(
        timed_out.first(),
        Some(SessionEvent::Turn(TurnEvent::Started {
            origin: TurnOrigin::ToolCall { .. },
            ..
        }))
    ));
    assert_eq!(
        output_fragments(&timed_out),
        vec!["background timeout observed"]
    );
    assert!(error_messages(&timed_out).is_empty());
    assert!(
        control_list_result().contains(r#""subagents":[]"#),
        "background timeout must remove the child before notifying the root"
    );
}

#[derive(Default)]
struct SubagentHttp;

impl ClawHttp for SubagentHttp {
    fn post_json<'a>(
        &'a mut self,
        request: &'a HttpJsonRequest<'a>,
        cancel: Cancel<'a>,
    ) -> HttpResponseFuture<'a> {
        let body = request.body.to_owned();
        if should_hold_worker(&body) {
            return Box::pin(async move {
                loop {
                    CONTROL_WORKER_POLLS.fetch_add(1, Ordering::SeqCst);
                    if cancel.is_cancelled() {
                        return Err(claw_interface::HttpError::Aborted);
                    }
                    if RELEASE_HELD_WORKER.load(Ordering::SeqCst) {
                        return Ok(HttpResponse {
                            status_code: HttpStatusCode::OK,
                            body: response_for_request(&body),
                        });
                    }
                    YieldOnce(false).await;
                }
            });
        }
        let delay_once = should_delay_once(&body);
        let wait_for_worker = should_wait_for_worker(&body);
        Box::pin(SubagentResponseFuture {
            body,
            delay_once,
            yielded_pending: false,
            wait_for_worker,
            remaining_after_worker_yields: if wait_for_worker { 4 } else { 0 },
        })
    }
}

struct YieldOnce(bool);

impl Future for YieldOnce {
    type Output = ();

    fn poll(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<Self::Output> {
        if self.0 {
            Poll::Ready(())
        } else {
            self.0 = true;
            cx.waker().wake_by_ref();
            Poll::Pending
        }
    }
}

struct SubagentResponseFuture {
    body: String,
    delay_once: bool,
    yielded_pending: bool,
    wait_for_worker: bool,
    remaining_after_worker_yields: u8,
}

impl Future for SubagentResponseFuture {
    type Output = Result<HttpResponse, claw_interface::HttpError>;

    fn poll(mut self: Pin<&mut Self>, cx: &mut Context<'_>) -> Poll<Self::Output> {
        if self.wait_for_worker && worker_request_count() == 0 {
            cx.waker().wake_by_ref();
            return Poll::Pending;
        }
        if self.wait_for_worker && self.remaining_after_worker_yields > 0 {
            self.remaining_after_worker_yields -= 1;
            cx.waker().wake_by_ref();
            return Poll::Pending;
        }
        if self.delay_once && !self.yielded_pending {
            self.yielded_pending = true;
            cx.waker().wake_by_ref();
            return Poll::Pending;
        }

        Poll::Ready(Ok(HttpResponse {
            status_code: HttpStatusCode::OK,
            body: response_for_request(&self.body),
        }))
    }
}

#[derive(Clone)]
struct Fixture {
    case: String,
    worker_output: String,
    spawn_ack: String,
    background_output: String,
    supervision_output: String,
    expected_watch_fragment: String,
    expected_delete_fragment: String,
    expected_after_delete_fragment: String,
}

impl Fixture {
    fn from_row(row: &BTreeMap<String, String>) -> Self {
        Self {
            case: field(row, "case").to_string(),
            worker_output: field(row, "worker_output").to_string(),
            spawn_ack: field(row, "spawn_ack").to_string(),
            background_output: field(row, "background_output").to_string(),
            supervision_output: field(row, "supervision_output").to_string(),
            expected_watch_fragment: field(row, "expected_watch_fragment").to_string(),
            expected_delete_fragment: field(row, "expected_delete_fragment").to_string(),
            expected_after_delete_fragment: field(row, "expected_after_delete_fragment")
                .to_string(),
        }
    }
}

struct SubagentCaseState {
    fixture: Fixture,
    control: Option<String>,
    spawn_mode: SpawnMode,
    background_concurrency: bool,
    pending_delivery_inspection: bool,
    approval_flow: bool,
    timeout_flow: Option<SpawnMode>,
    hold_worker: bool,
    wait_root_for_worker: bool,
    root_requests: usize,
    worker_requests: usize,
    permission_requests: usize,
    worker_delay_used: bool,
    child_id: Option<String>,
    requests: Vec<RecordedRequest>,
}

#[derive(Clone, Debug)]
struct RecordedRequest {
    kind: RequestKind,
    body: String,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum RequestKind {
    Extraction,
    Permission,
    Root,
    Worker,
    Other,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum SpawnMode {
    Joined,
    Detached,
}

impl SpawnMode {
    fn tool_name(self) -> &'static str {
        match self {
            Self::Joined => "subagent_run",
            Self::Detached => "subagent_spawn",
        }
    }
}

fn install_case(fixture: Fixture, spawn_mode: SpawnMode) {
    reset_timers();
    *state() = Some(SubagentCaseState {
        fixture,
        control: None,
        spawn_mode,
        background_concurrency: false,
        pending_delivery_inspection: false,
        approval_flow: false,
        timeout_flow: None,
        hold_worker: false,
        wait_root_for_worker: spawn_mode == SpawnMode::Detached,
        root_requests: 0,
        worker_requests: 0,
        permission_requests: 0,
        worker_delay_used: false,
        child_id: None,
        requests: Vec::new(),
    });
}

fn install_control_case(control: &str) {
    reset_timers();
    CONTROL_WORKER_POLLS.store(0, Ordering::SeqCst);
    RELEASE_HELD_WORKER.store(false, Ordering::SeqCst);
    *state() = Some(SubagentCaseState {
        fixture: Fixture {
            case: control.to_string(),
            worker_output: "must not finish".to_string(),
            spawn_ack: "root delegated".to_string(),
            background_output: String::new(),
            supervision_output: String::new(),
            expected_watch_fragment: String::new(),
            expected_delete_fragment: String::new(),
            expected_after_delete_fragment: String::new(),
        },
        control: Some(control.to_string()),
        spawn_mode: SpawnMode::Joined,
        background_concurrency: false,
        pending_delivery_inspection: false,
        approval_flow: false,
        timeout_flow: None,
        hold_worker: true,
        wait_root_for_worker: false,
        root_requests: 0,
        worker_requests: 0,
        permission_requests: 0,
        worker_delay_used: false,
        child_id: None,
        requests: Vec::new(),
    });
}

fn install_background_concurrency_case() {
    reset_timers();
    CONTROL_WORKER_POLLS.store(0, Ordering::SeqCst);
    RELEASE_HELD_WORKER.store(false, Ordering::SeqCst);
    *state() = Some(SubagentCaseState {
        fixture: Fixture {
            case: "background-concurrency".to_owned(),
            worker_output: "held worker result".to_owned(),
            spawn_ack: "background requested".to_owned(),
            background_output: "background delivered".to_owned(),
            supervision_output: String::new(),
            expected_watch_fragment: String::new(),
            expected_delete_fragment: String::new(),
            expected_after_delete_fragment: String::new(),
        },
        control: None,
        spawn_mode: SpawnMode::Detached,
        background_concurrency: true,
        pending_delivery_inspection: false,
        approval_flow: false,
        timeout_flow: None,
        hold_worker: true,
        wait_root_for_worker: false,
        root_requests: 0,
        worker_requests: 0,
        permission_requests: 0,
        worker_delay_used: false,
        child_id: None,
        requests: Vec::new(),
    });
}

fn install_pending_delivery_inspection_case() {
    reset_timers();
    *state() = Some(SubagentCaseState {
        fixture: Fixture {
            case: "pending-delivery-inspection".to_owned(),
            worker_output: "pending worker result".to_owned(),
            spawn_ack: String::new(),
            background_output: String::new(),
            supervision_output: String::new(),
            expected_watch_fragment: String::new(),
            expected_delete_fragment: String::new(),
            expected_after_delete_fragment: String::new(),
        },
        control: None,
        spawn_mode: SpawnMode::Detached,
        background_concurrency: false,
        pending_delivery_inspection: true,
        approval_flow: false,
        timeout_flow: None,
        hold_worker: false,
        wait_root_for_worker: true,
        root_requests: 0,
        worker_requests: 0,
        permission_requests: 0,
        worker_delay_used: false,
        child_id: None,
        requests: Vec::new(),
    });
}

fn install_approval_case() {
    reset_timers();
    *state() = Some(SubagentCaseState {
        fixture: Fixture {
            case: "approval".to_owned(),
            worker_output: "worker approved".to_owned(),
            spawn_ack: "root received child".to_owned(),
            background_output: String::new(),
            supervision_output: String::new(),
            expected_watch_fragment: String::new(),
            expected_delete_fragment: String::new(),
            expected_after_delete_fragment: String::new(),
        },
        control: None,
        spawn_mode: SpawnMode::Joined,
        background_concurrency: false,
        pending_delivery_inspection: false,
        approval_flow: true,
        timeout_flow: None,
        hold_worker: false,
        wait_root_for_worker: false,
        root_requests: 0,
        worker_requests: 0,
        permission_requests: 0,
        worker_delay_used: false,
        child_id: None,
        requests: Vec::new(),
    });
}

fn install_timeout_case(spawn_mode: SpawnMode) {
    reset_timers();
    CONTROL_WORKER_POLLS.store(0, Ordering::SeqCst);
    RELEASE_HELD_WORKER.store(false, Ordering::SeqCst);
    *state() = Some(SubagentCaseState {
        fixture: Fixture {
            case: if spawn_mode == SpawnMode::Joined {
                "foreground-timeout".to_owned()
            } else {
                "background-timeout".to_owned()
            },
            worker_output: "must not finish".to_owned(),
            spawn_ack: "timeout worker requested".to_owned(),
            background_output: String::new(),
            supervision_output: String::new(),
            expected_watch_fragment: String::new(),
            expected_delete_fragment: String::new(),
            expected_after_delete_fragment: String::new(),
        },
        control: None,
        spawn_mode,
        background_concurrency: false,
        pending_delivery_inspection: false,
        approval_flow: false,
        timeout_flow: Some(spawn_mode),
        hold_worker: true,
        wait_root_for_worker: false,
        root_requests: 0,
        worker_requests: 0,
        permission_requests: 0,
        worker_delay_used: false,
        child_id: None,
        requests: Vec::new(),
    });
}

fn reset_timers() {
    RELEASE_TIMEOUTS.store(false, Ordering::SeqCst);
    TIMEOUT_WAKERS
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
        .clear();
}

fn release_timers() {
    RELEASE_TIMEOUTS.store(true, Ordering::SeqCst);
    let wakers = std::mem::take(
        &mut *TIMEOUT_WAKERS
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()),
    );
    for waker in wakers {
        waker.wake();
    }
}

fn should_hold_worker(body: &str) -> bool {
    classify_request(body) == RequestKind::Worker
        && state().as_ref().is_some_and(|state| state.hold_worker)
}

fn should_delay_once(body: &str) -> bool {
    if classify_request(body) != RequestKind::Worker {
        return false;
    }

    let mut guard = state();
    let state = guard.as_mut().expect("subagent test case installed");
    if state.worker_delay_used {
        return false;
    }
    state.worker_delay_used = true;
    true
}

fn should_wait_for_worker(body: &str) -> bool {
    classify_request(body) == RequestKind::Root
        && state()
            .as_ref()
            .is_some_and(|state| state.wait_root_for_worker && state.root_requests == 1)
}

fn worker_request_count() -> usize {
    state().as_ref().map_or(0, |state| state.worker_requests)
}

fn response_for_request(body: &str) -> String {
    let kind = classify_request(body);
    let mut guard = state();
    let state = guard.as_mut().expect("subagent test case installed");
    state.requests.push(RecordedRequest {
        kind,
        body: body.to_string(),
    });

    match kind {
        RequestKind::Extraction => assistant_text("[]"),
        RequestKind::Permission => {
            let request_index = state.permission_requests;
            state.permission_requests += 1;
            match request_index {
                0 | 1 => assistant_tool_calls(vec![tool_call(
                    "call_permission",
                    "permission_resolve_reply",
                    json!({ "decision": "yes" }),
                )]),
                other => panic!("unexpected permission request index {other}"),
            }
        }
        RequestKind::Worker => {
            state.worker_requests += 1;
            if state.approval_flow {
                assistant_tool_calls(vec![tool_call(
                    "call_worker_end",
                    "conversation_end",
                    json!({ "final_message": state.fixture.worker_output }),
                )])
            } else {
                assistant_text(&state.fixture.worker_output)
            }
        }
        RequestKind::Root if state.approval_flow => {
            let request_index = state.root_requests;
            state.root_requests += 1;
            match request_index {
                0 => assistant_tool_calls(vec![tool_call(
                    "call_spawn",
                    "subagent_run",
                    json!({
                        "kind": "worker",
                        "name": "approval-worker",
                        "goal": "finish after approval",
                        "timeout_ms": 60_000,
                    }),
                )]),
                1 => assistant_text(&state.fixture.spawn_ack),
                other => panic!("unexpected approval root request index {other}"),
            }
        }
        RequestKind::Root => root_response(state, body),
        RequestKind::Other => panic!("unexpected HTTP request body: {body}"),
    }
}

fn root_response(state: &mut SubagentCaseState, body: &str) -> String {
    let request_index = state.root_requests;
    state.root_requests += 1;

    if let Some(spawn_mode) = state.timeout_flow {
        return timeout_root_response(body, request_index, spawn_mode);
    }
    if let Some(control) = state.control.clone() {
        return control_root_response(state, body, request_index, &control);
    }
    if state.background_concurrency {
        return background_concurrency_root_response(state, body, request_index);
    }
    if state.pending_delivery_inspection {
        return pending_delivery_inspection_root_response(state, body, request_index);
    }

    match request_index {
        0 => assistant_tool_calls(vec![tool_call(
            "call_spawn",
            state.spawn_mode.tool_name(),
            json!({
                "kind": "worker",
                "name": "helper",
                "goal": format!("worker goal {}", state.fixture.case),
                "timeout_ms": 60_000,
            }),
        )]),
        1 => {
            state.child_id = extract_child_id(body);
            assistant_text(&state.fixture.spawn_ack)
        }
        2 => assistant_text(&state.fixture.background_output),
        3 => {
            let child_id = state.child_id.as_deref().expect("spawn response recorded");
            assistant_tool_calls(vec![
                tool_call(
                    "call_list_before_delete",
                    "subagent",
                    json!({ "action": "list" }),
                ),
                tool_call(
                    "call_watch_before_delete",
                    "subagent",
                    json!({ "action": "watch", "agent": child_id }),
                ),
                tool_call(
                    "call_subagent_delete",
                    "subagent",
                    json!({ "action": "delete", "agent": child_id }),
                ),
            ])
        }
        4 => assistant_tool_calls(vec![tool_call(
            "call_list_after_delete",
            "subagent",
            json!({ "action": "list" }),
        )]),
        5 => assistant_text(&state.fixture.supervision_output),
        other => panic!(
            "unexpected root request index {other} for {}",
            state.fixture.case
        ),
    }
}

fn timeout_root_response(body: &str, request_index: usize, spawn_mode: SpawnMode) -> String {
    let list_call = || {
        assistant_tool_calls(vec![tool_call(
            "call_list_after_timeout",
            "subagent",
            json!({ "action": "list" }),
        )])
    };
    match (spawn_mode, request_index) {
        (_, 0) => assistant_tool_calls(vec![tool_call(
            "call_spawn_timeout",
            spawn_mode.tool_name(),
            json!({
                "kind": "worker",
                "name": "timeout-worker",
                "goal": "hold until runtime timeout",
                "timeout_ms": 10,
            }),
        )]),
        (SpawnMode::Detached, 1) => assistant_text("timeout worker requested"),
        (SpawnMode::Joined, 1) | (SpawnMode::Detached, 2) => {
            assert!(
                body.contains("result: false") && body.contains("timed out after 10 ms"),
                "timeout failure missing from parent request: {body}"
            );
            list_call()
        }
        (SpawnMode::Joined, 2) => assistant_text("foreground timeout observed"),
        (SpawnMode::Detached, 3) => assistant_text("background timeout observed"),
        _ => {
            panic!("unexpected timeout root request index {request_index}, mode={spawn_mode:?}")
        }
    }
}

fn background_concurrency_root_response(
    state: &mut SubagentCaseState,
    body: &str,
    request_index: usize,
) -> String {
    match request_index {
        0 => assistant_tool_calls(vec![tool_call(
            "call_spawn",
            "subagent_spawn",
            json!({
                "kind": "worker",
                "name": "helper",
                "goal": "held background work",
                "timeout_ms": 60_000,
            }),
        )]),
        1 => {
            state.child_id = extract_child_id(body);
            assistant_text("background requested")
        }
        2 => assistant_text("root stayed responsive"),
        3 => assistant_text("background delivered"),
        other => panic!("unexpected background concurrency request index {other}"),
    }
}

fn pending_delivery_inspection_root_response(
    state: &mut SubagentCaseState,
    body: &str,
    request_index: usize,
) -> String {
    match request_index {
        0 => assistant_tool_calls(vec![tool_call(
            "call_spawn",
            "subagent_spawn",
            json!({
                "kind": "worker",
                "name": "pending-worker",
                "goal": "finish while the root remains in flight",
                "timeout_ms": 60_000,
            }),
        )]),
        1 => {
            state.child_id = extract_child_id(body);
            let child = state.child_id.as_deref().expect("spawn returned child id");
            assistant_tool_calls(vec![tool_call(
                "call_watch_pending",
                "subagent",
                json!({ "action": "watch", "agent": child }),
            )])
        }
        2 => {
            assert!(
                tool_message_content(body)
                    .join("\n")
                    .contains("completed_pending_delivery"),
                "completed child missing pending delivery state before entering context: {body}"
            );
            let child = state.child_id.as_deref().expect("spawn returned child id");
            assert!(
                body.contains(&format!("[subagent] id: {child}, result: true")),
                "background result did not enter root context: {body}"
            );
            let request: Value =
                serde_json::from_str(body).expect("background completion request is valid JSON");
            assert!(
                !request["messages"]
                    .as_array()
                    .expect("request messages")
                    .iter()
                    .any(|message| {
                        message["role"].as_str() == Some("user")
                            && message["content"]
                                .as_str()
                                .is_some_and(|content| content.starts_with("[subagent]"))
                    }),
                "background result was rendered as a user message: {body}"
            );
            assistant_tool_calls(vec![tool_call(
                "call_list_after_delivery",
                "subagent",
                json!({ "action": "list" }),
            )])
        }
        3 => {
            assert!(
                tool_message_content(body)
                    .join("\n")
                    .contains("\"subagents\":[]"),
                "delivered child remained in the graph after entering context: {body}"
            );
            assistant_text("detached result observed")
        }
        other => panic!("unexpected pending delivery request index {other}"),
    }
}

fn control_root_response(
    _state: &mut SubagentCaseState,
    _body: &str,
    request_index: usize,
    control: &str,
) -> String {
    match request_index {
        0 => assistant_tool_calls(vec![tool_call(
            "call_spawn",
            "subagent_run",
            json!({
                "kind": "worker",
                "name": "helper",
                "goal": format!("worker held for {control}"),
                "timeout_ms": 60_000,
            }),
        )]),
        1 => assistant_tool_calls(vec![tool_call(
            "call_list_after_control",
            "subagent",
            json!({ "action": "list" }),
        )]),
        2 => assistant_text(&format!("{control} graph inspected")),
        other => panic!("unexpected control root request index {other} for {control}"),
    }
}

fn wait_until_control_worker_is_pending(control: &str) {
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
    while std::time::Instant::now() < deadline {
        if CONTROL_WORKER_POLLS.load(Ordering::SeqCst) > 0 {
            return;
        }
        std::thread::yield_now();
    }
    panic!("{control}: worker did not enter its pending task");
}

fn control_list_result() -> String {
    recorded_requests()
        .into_iter()
        .rev()
        .find(|request| request.kind == RequestKind::Root)
        .map(|request| tool_message_content(&request.body).join("\n"))
        .unwrap_or_default()
}

fn assistant_tool_calls(calls: Vec<Value>) -> String {
    json!({
        "choices": [{
            "message": {
                "role": "assistant",
                "tool_calls": calls,
            }
        }]
    })
    .to_string()
}

fn tool_call(id: &str, name: &str, args: Value) -> Value {
    json!({
        "id": id,
        "type": "function",
        "function": {
            "name": name,
            "arguments": args.to_string(),
        },
    })
}

fn classify_request(body: &str) -> RequestKind {
    let Ok(value) = serde_json::from_str::<Value>(body) else {
        return RequestKind::Other;
    };
    if value.get("response_format").is_some() {
        return RequestKind::Extraction;
    }
    let system = value["messages"]
        .as_array()
        .and_then(|messages| messages.first())
        .and_then(|message| message["content"].as_str())
        .unwrap_or_default();
    if value.get("tools").is_none() {
        return RequestKind::Extraction;
    }

    if system.contains("resolve a user's natural-language reply") {
        RequestKind::Permission
    } else if system.contains("subagent spawned by the root agent") {
        RequestKind::Worker
    } else if system.contains("user-facing assistant") {
        RequestKind::Root
    } else {
        RequestKind::Other
    }
}

async fn wait_for_input_request(
    events: &mut claw_agent::SessionStream,
) -> (InputRequestId, InputRequestKind) {
    while let Some(event) = events.next().await {
        let event = event.expect("Session stream failed");
        if let SessionEvent::Turn(TurnEvent::InputRequested { request, kind }) = event {
            return (request, kind);
        }
    }
    panic!("session event stream closed before input was requested");
}

fn extract_child_id(body: &str) -> Option<String> {
    let value: Value = serde_json::from_str(body).ok()?;
    value["messages"]
        .as_array()?
        .iter()
        .filter(|message| message["role"].as_str() == Some("tool"))
        .filter_map(|message| message["content"].as_str())
        .flat_map(str::split_whitespace)
        .map(|word| word.trim_matches(|ch: char| !ch.is_ascii_alphanumeric() && ch != '-'))
        .find(|word| {
            word.strip_prefix("agent-").is_some_and(|digits| {
                !digits.is_empty() && digits.chars().all(|ch| ch.is_ascii_digit())
            })
        })
        .map(str::to_string)
}

fn assert_request_history(fixture: &Fixture) {
    let requests = recorded_requests();
    let root_requests = requests
        .iter()
        .filter(|request| request.kind == RequestKind::Root)
        .collect::<Vec<_>>();
    let worker_requests = requests
        .iter()
        .filter(|request| request.kind == RequestKind::Worker)
        .collect::<Vec<_>>();

    assert_eq!(
        root_requests.len(),
        6,
        "case {}: root request count in {requests:?}",
        fixture.case
    );
    assert_eq!(
        worker_requests.len(),
        1,
        "case {}: worker request count in {requests:?}",
        fixture.case
    );
    assert!(
        worker_requests[0]
            .body
            .contains(&format!("worker goal {}", fixture.case)),
        "case {}: worker did not receive delegated goal",
        fixture.case
    );

    let child_id = extract_child_id(&root_requests[1].body)
        .unwrap_or_else(|| panic!("case {}: child id missing", fixture.case));
    assert!(
        root_requests[2].body.contains(&format!(
            "[subagent] id: {child_id}, result: true, message: {}",
            fixture.worker_output
        )),
        "case {}: background root request did not receive subagent result",
        fixture.case
    );

    let first_supervision_followup = &root_requests[4].body;
    assert_fragments(
        first_supervision_followup,
        &fixture.expected_watch_fragment,
        &fixture.case,
    );
    assert_fragments(
        first_supervision_followup,
        &fixture.expected_delete_fragment,
        &fixture.case,
    );

    assert_fragments(
        &root_requests[5].body,
        &fixture.expected_after_delete_fragment,
        &fixture.case,
    );
}

fn assert_fragments(body: &str, fragments: &str, case: &str) {
    let message_content = tool_message_content(body).join("\n");
    for fragment in fragments.split('|').filter(|fragment| !fragment.is_empty()) {
        assert!(
            body.contains(fragment) || message_content.contains(fragment),
            "case {case}: request body did not contain {fragment:?}: {body}"
        );
    }
}

fn tool_message_content(body: &str) -> Vec<String> {
    let Ok(value) = serde_json::from_str::<Value>(body) else {
        return Vec::new();
    };
    value["messages"]
        .as_array()
        .into_iter()
        .flatten()
        .filter(|message| message["role"].as_str() == Some("tool"))
        .filter_map(|message| message["content"].as_str())
        .map(str::to_string)
        .collect()
}

fn assert_turn(events: &[SessionEvent], turn: TurnId, origin: TurnOrigin, case: &str) {
    assert!(
        matches!(
            events.first(),
            Some(SessionEvent::Turn(TurnEvent::Started {
                turn: event_turn,
                origin: event_origin,
            })) if *event_turn == turn && *event_origin == origin
        ),
        "case {case}"
    );
    assert!(
        matches!(
            events.last(),
            Some(SessionEvent::Turn(TurnEvent::Ended { turn: event_turn }))
                if *event_turn == turn
        ),
        "case {case}"
    );
}

fn iteration_ids(events: &[SessionEvent]) -> Vec<IterationId> {
    events
        .iter()
        .filter_map(|event| match event {
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Started { iteration })) => {
                Some(*iteration)
            }
            _ => None,
        })
        .collect()
}

fn tools_events(events: &[SessionEvent]) -> Vec<String> {
    events
        .iter()
        .filter_map(|event| match event {
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::ToolResult(
                StreamPart::Delta(event),
            ))) => Some(event.call.name.clone()),
            _ => None,
        })
        .collect()
}

fn output_fragments(events: &[SessionEvent]) -> Vec<String> {
    events
        .iter()
        .filter_map(|event| match event {
            SessionEvent::Turn(
                TurnEvent::EffectOutput(StreamPart::Delta(text))
                | TurnEvent::Iteration(IterationEvent::Output(StreamPart::Delta(text))),
            ) => Some(text.clone()),
            _ => None,
        })
        .collect()
}

fn error_messages(events: &[SessionEvent]) -> Vec<String> {
    events
        .iter()
        .filter_map(|event| match event {
            SessionEvent::Error(error) => Some(error.to_string()),
            SessionEvent::Turn(TurnEvent::Error(error)) => Some(error.to_string()),
            _ => None,
        })
        .collect()
}

fn recorded_requests() -> Vec<RecordedRequest> {
    state()
        .as_ref()
        .expect("subagent test case installed")
        .requests
        .clone()
}

fn field<'a>(row: &'a BTreeMap<String, String>, name: &str) -> &'a str {
    row.get(name)
        .unwrap_or_else(|| panic!("missing csv column {name}"))
        .as_str()
}

fn state() -> MutexGuard<'static, Option<SubagentCaseState>> {
    SUBAGENT_STATE
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}
