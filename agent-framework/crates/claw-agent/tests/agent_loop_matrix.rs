#![allow(clippy::unwrap_used)]

mod support;
use support::Sse;

use std::collections::{BTreeMap, VecDeque};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Mutex, MutexGuard};
use std::task::{Poll, Waker};

use claw_agent::tools::{
    SyncToolHandler, Tool, ToolError, ToolGroup, ToolInvocation, ToolInvokeError, ToolOutput,
    ToolResult, ToolSpec,
};
#[cfg(feature = "cache_profile")]
use claw_agent::ProviderUsage;
use claw_agent::{
    stream::StreamPart, AgentSystem, InputRequestId, InputRequestKind, IterationEvent, IterationId,
    Message, PermissionLevel, ReasoningEffort, SessionControlError, SessionEvent, ToolCall,
    TurnEvent, TurnId, TurnOrigin,
};
use claw_interface::{
    Cancel, ClawHttp, HttpJsonRequest, HttpResponse, HttpResponseFuture, HttpStatusCode,
    ImmediateTimer, MemFs, StdThread, TokioExecutor,
};
use futures_lite::future::{block_on, poll_fn};
use futures_lite::StreamExt;
use serde_json::{json, Value};
use support::{
    assistant_text, csv_dicts, drain_until_turn_ended, llm_config, mem_root, persistence,
};

type MatrixAgentSystem = AgentSystem<MemFs, Sse<AgentLoopHttp>, ImmediateTimer>;

static AGENT_LOOP_LOCK: Mutex<()> = Mutex::new(());
static AGENT_REPLIES: Mutex<VecDeque<String>> = Mutex::new(VecDeque::new());
static AGENT_REQUEST_BODIES: Mutex<Vec<String>> = Mutex::new(Vec::new());
static TOOL_INVOCATIONS: AtomicUsize = AtomicUsize::new(0);
static HOLD_AGENT_RESPONSES: AtomicBool = AtomicBool::new(false);
static AGENT_RESPONSE_WAKER: Mutex<Option<Waker>> = Mutex::new(None);

#[test]
fn session_events_close_each_content_stream_explicitly() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    let arguments = r#"{"value":"boundary"}"#;
    install_agent_replies(vec![
        assistant_tool_call("matrix_echo", arguments, Some("thinking")),
        assistant_text("finished"),
    ]);

    let root = mem_root("agent-loop-stream-parts");
    let system = build_matrix_system_with_tool(&root, MatrixToolBehavior::Echo);
    apply_registry_ops(&system, "register|start");
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.append(Message::text("exercise stream boundaries"))).unwrap();
    let protocol = drain_until_turn_ended(&mut events)
        .into_iter()
        .filter(|event| matches!(event, SessionEvent::Turn(TurnEvent::Iteration(_))))
        .collect::<Vec<_>>();

    assert!(matches!(
        protocol.as_slice(),
        [
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Started {
                iteration: IterationId(0),
            })),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Reasoning(
                StreamPart::Delta(reasoning),
            ))),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Reasoning(
                StreamPart::End,
            ))),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Output(
                StreamPart::End,
            ))),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::ToolStarted(started))),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::ToolResult(
                StreamPart::Delta(event),
            ))),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::ToolResult(
                StreamPart::End,
            ))),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Ended)),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Started {
                iteration: IterationId(1),
            })),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Reasoning(
                StreamPart::End,
            ))),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Output(
                StreamPart::Delta(output),
            ))),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Output(
                StreamPart::End,
            ))),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::ToolResult(
                StreamPart::End,
            ))),
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Ended)),
        ] if reasoning == "thinking" && started == &event.call
            && event.call == ToolCall {
                id: "call_matrix_1".to_string(),
                name: "matrix_echo".to_string(),
                arguments_json: arguments.to_string(),
            }
            && !event.background
            && output == "finished"
    ));
}

#[test]
fn agent_loop_csv_tool_matrix_runs_tools_and_feeds_results_to_next_iteration() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());

    for row in csv_dicts(include_str!("fixtures/tool_loop_cases.csv")) {
        let case = field(&row, "case");
        let arguments = field(&row, "tool_arguments");
        let final_output = field(&row, "final_output");
        install_agent_replies(vec![
            assistant_tool_call("matrix_echo", arguments, Some(&format!("reasoning-{case}"))),
            assistant_text(final_output),
        ]);

        let root = mem_root("agent-loop-tools");
        let behavior = parse_tool_behavior(field(&row, "tool_behavior"));
        let system = build_matrix_system_with_tool(&root, behavior);
        apply_registry_ops(&system, field(&row, "registry_ops"));
        let session = system
            .new_session(claw_agent::SessionPersistence::Persistent)
            .unwrap();
        let (control, mut events) = system.open_session(session).unwrap();

        block_on(control.append(Message::text(format!("run tool matrix {case}")))).unwrap();
        let events = drain_until_turn_ended(&mut events);

        assert_turn_bracket(&events, case);
        assert_eq!(
            iteration_ids(&events),
            vec![IterationId(0), IterationId(1)],
            "case {case}: expected tool iteration followed by final iteration"
        );
        assert_eq!(
            tools_events(&events),
            vec!["matrix_echo".to_string()],
            "case {case}"
        );
        assert!(
            reasoning_fragments(&events)
                .iter()
                .any(|text| text == &format!("reasoning-{case}")),
            "case {case}: reasoning event missing from first iteration: {events:?}"
        );
        assert_eq!(output_fragments(&events), vec![final_output.to_string()]);
        assert!(
            error_messages(&events).is_empty(),
            "case {case}: {events:?}"
        );
        assert_eq!(
            TOOL_INVOCATIONS.load(Ordering::SeqCst),
            parse_usize(&row, "expected_invocations"),
            "case {case}"
        );

        let bodies = agent_request_bodies().clone();
        assert_eq!(
            bodies.len(),
            2,
            "case {case}: expected one tool-call request and one follow-up request"
        );
        assert_agent_request_offered_expected_tool(&bodies[0], field(&row, "registry_ops"), case);
        assert_followup_received_tool_result(
            &bodies[1],
            arguments,
            field(&row, "expected_tool_error_contains"),
            case,
        );
    }
}

#[test]
fn agent_loop_csv_llm_response_matrix_reports_errors_and_preserves_reasoning() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());

    for row in csv_dicts(include_str!("fixtures/llm_response_cases.csv")) {
        let case = field(&row, "case");
        install_agent_replies(vec![llm_response_for_case(
            field(&row, "response_kind"),
            field(&row, "expected_output"),
            parse_usize(&row, "reasoning_bytes"),
        )]);

        let root = mem_root("agent-loop-llm");
        let system = build_matrix_system(&root);
        let session = system
            .new_session(claw_agent::SessionPersistence::Persistent)
            .unwrap();
        let (control, mut events) = system.open_session(session).unwrap();

        block_on(control.append(Message::text(format!("run llm response matrix {case}")))).unwrap();
        let events = drain_until_turn_ended(&mut events);

        assert_turn_bracket(&events, case);
        assert_eq!(iteration_ids(&events), vec![IterationId(0)], "case {case}");
        assert_expected_output_and_error(
            &events,
            field(&row, "expected_output"),
            field(&row, "expected_error_contains"),
            case,
        );
        assert_reasoning_shape(
            &events,
            parse_usize(&row, "expected_reasoning_len"),
            field(&row, "expected_reasoning_suffix"),
            case,
        );
    }
}

#[test]
fn reasoning_effort_replaces_the_root_system_prompt_block_on_the_next_turn() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    install_agent_replies(vec![assistant_text("medium"), assistant_text("high")]);

    let root = mem_root("agent-loop-reasoning-effort");
    let system = build_matrix_system(&root);
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.append(Message::text("first turn"))).unwrap();
    let _ = drain_until_turn_ended(&mut events);
    block_on(control.set_reasoning_effort(ReasoningEffort::High)).unwrap();
    block_on(control.append(Message::text("second turn"))).unwrap();
    let _ = drain_until_turn_ended(&mut events);

    let bodies = agent_request_bodies().clone();
    assert_eq!(bodies.len(), 2);
    let first_system = system_prompt(&bodies[0]);
    let second_system = system_prompt(&bodies[1]);
    assert!(first_system.contains("# Reasoning effort: medium"));
    assert!(!first_system.contains("# Reasoning effort: high"));
    assert!(second_system.contains("# Reasoning effort: high"));
    assert!(!second_system.contains("# Reasoning effort: medium"));
}

#[test]
fn permission_level_changes_during_a_turn_before_the_next_action_authorization() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    install_agent_replies(vec![assistant_tool_call(
        "conversation_end",
        r#"{"final_message":"allowed immediately"}"#,
        None,
    )]);
    let response_hold = hold_agent_responses();

    let root = mem_root("agent-loop-live-permission-level");
    let system = build_matrix_system(&root);
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.set_permission_level(PermissionLevel::Deny)).unwrap();
    block_on(control.append(Message::text("switch while this turn is active"))).unwrap();
    block_on(wait_for_iteration_started(&mut events));
    block_on(control.set_permission_level(PermissionLevel::AllowAll)).unwrap();
    drop(response_hold);
    let remaining_events = drain_until_turn_ended(&mut events);

    assert!(
        output_fragments(&remaining_events)
            .iter()
            .any(|output| output == "allowed immediately"),
        "events={remaining_events:?}"
    );
}

#[test]
fn live_operations_queue_withdraw_and_require_exact_consent_without_llm() {
    let _lock = AGENT_LOOP_LOCK.lock().unwrap_or_else(|p| p.into_inner());
    install_agent_replies(vec![assistant_text("done")]);
    let hold = hold_agent_responses();
    let system = build_matrix_system(&mem_root("live-operation-approval"));
    let session = system
        .new_session(claw_agent::SessionPersistence::Ephemeral)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();
    block_on(control.append(Message::text("start"))).unwrap();
    block_on(wait_for_iteration_started(&mut events));
    let ask = |name: &str| {
        control
            .request_operation(
                claw_agent::AgentId::new(1),
                TurnId::new(1),
                ToolCall {
                    id: "call".into(),
                    name: name.into(),
                    arguments_json: "{}".into(),
                },
            )
            .unwrap()
    };
    let first = ask("first");
    let second = ask("second");
    let (id, kind, _) = block_on(wait_for_input_request(&mut events));
    assert!(
        matches!(kind, InputRequestKind::OperationApproval { tool_call } if tool_call.name == "first")
    );
    assert!(id.0 > i32::MAX as u32);
    drop(first);
    let (next, _, preceding) = block_on(wait_for_input_request(&mut events));
    assert!(preceding.iter().any(
        |e| matches!(e, SessionEvent::Turn(TurnEvent::InputWithdrawn{request}) if *request == id)
    ));
    assert!(block_on(control.respond(id, Message::text("allow 1"))).is_err());
    block_on(control.respond(next, Message::text("yes"))).unwrap();
    assert_eq!(second.try_result(), Some(false));
    let stale = ask("stale");
    let (current, _, _) = block_on(wait_for_input_request(&mut events));
    block_on(control.respond(current, Message::text(format!("allow {}", id.0)))).unwrap();
    assert_eq!(stale.try_result(), Some(false));
    let third = ask("third");
    let (id, _, _) = block_on(wait_for_input_request(&mut events));
    block_on(control.respond(id, Message::text(format!("allow {}", id.0)))).unwrap();
    assert_eq!(third.try_result(), Some(true));
    assert!(block_on(control.respond(id, Message::text("allow 3"))).is_err());
    let fourth = ask("fourth");
    let (id, _, _) = block_on(wait_for_input_request(&mut events));
    block_on(control.set_permission_level(PermissionLevel::Deny)).unwrap();
    block_on(control.respond(id, Message::text(format!("allow {}", id.0)))).unwrap();
    assert_eq!(fourth.try_result(), Some(false));
    block_on(control.set_permission_level(PermissionLevel::AllowAll)).unwrap();
    let active = ask("active");
    let queued = ask("queued");
    let (id, _, _) = block_on(wait_for_input_request(&mut events));
    drop(hold);
    let tail = drain_until_turn_ended(&mut events);
    assert!(tail.iter().any(|event| matches!(event,
        SessionEvent::Turn(TurnEvent::InputWithdrawn { request }) if *request == id)));
    assert!(!tail
        .iter()
        .any(|event| matches!(event, SessionEvent::Turn(TurnEvent::InputRequested { .. }))));
    assert_eq!(active.try_result(), Some(false));
    assert_eq!(queued.try_result(), Some(false));
    assert_eq!(agent_request_bodies().len(), 1);
}

#[test]
fn ask_permission_level_reaches_the_public_approval_flow() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    let arguments = r#"{"final_message":"approved execution"}"#;
    install_agent_replies(vec![
        assistant_tool_call("conversation_end", arguments, None),
        assistant_tool_call("permission_resolve_reply", r#"{"decision":"yes"}"#, None),
    ]);

    let root = mem_root("agent-loop-ask-permission-level");
    let system = build_matrix_system(&root);
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.set_permission_level(PermissionLevel::Ask)).unwrap();
    block_on(control.append(Message::text("ask before running the tool"))).unwrap();
    let (request, kind, request_events) = block_on(wait_for_input_request(&mut events));
    assert_eq!(request, InputRequestId(1));
    assert!(matches!(
        kind,
        InputRequestKind::PermissionApproval { tool_call, reason }
            if tool_call.id == "call_matrix_1"
                && tool_call.name == "conversation_end"
                && tool_call.arguments_json == arguments
                && reason.contains("'conversation_end'")
    ));
    assert!(
        output_fragments(&request_events).is_empty(),
        "approval request leaked into assistant output: {request_events:?}"
    );

    block_on(control.respond(request, Message::text("approve"))).unwrap();
    let remaining_events = drain_until_turn_ended(&mut events);

    assert!(
        output_fragments(&remaining_events)
            .iter()
            .any(|output| output == "approved execution"),
        "events={remaining_events:?}"
    );
    assert!(
        !remaining_events
            .iter()
            .any(|event| matches!(event, SessionEvent::Turn(TurnEvent::InputRequested { .. }))),
        "an accepted response created another input request: {remaining_events:?}"
    );
    assert_eq!(
        request_events
            .iter()
            .chain(&remaining_events)
            .filter(|event| matches!(event, SessionEvent::Turn(TurnEvent::Started { .. })))
            .count(),
        1
    );
    let bodies = agent_request_bodies();
    assert_eq!(
        bodies.len(),
        2,
        "approval must resume the held call directly"
    );
    assert!(bodies.iter().all(|body| !body.contains("[approval]")));
}

#[test]
fn approval_response_requires_the_pending_request_id() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    let arguments = r#"{"final_message":"approved execution"}"#;
    install_agent_replies(vec![
        assistant_tool_call("conversation_end", arguments, None),
        assistant_tool_call("permission_resolve_reply", r#"{"decision":"yes"}"#, None),
    ]);

    let root = mem_root("agent-loop-approval-request-id");
    let system = build_matrix_system(&root);
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.set_permission_level(PermissionLevel::Ask)).unwrap();
    block_on(control.append(Message::text("ask before running the tool"))).unwrap();
    let (request, _, _) = block_on(wait_for_input_request(&mut events));

    assert!(matches!(
        block_on(control.respond(InputRequestId(99), Message::text("approve"))),
        Err(SessionControlError::InputRequestMismatch {
            session: error_session,
            expected,
            received,
        }) if error_session == session && expected == request && received == InputRequestId(99)
    ));

    block_on(control.respond(request, Message::text("approve"))).unwrap();
    let remaining_events = drain_until_turn_ended(&mut events);
    assert!(
        output_fragments(&remaining_events)
            .iter()
            .any(|output| output == "approved execution"),
        "events={remaining_events:?}"
    );
}

#[test]
fn non_affirmative_approval_response_rejects_without_reissuing_input() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    let arguments = r#"{"final_message":"approved execution"}"#;
    install_agent_replies(vec![
        assistant_tool_call("conversation_end", arguments, None),
        assistant_tool_call(
            "permission_resolve_reply",
            r#"{"decision":"other","reason":"the reply did not grant permission"}"#,
            None,
        ),
        assistant_text("ambiguous response rejected"),
    ]);

    let root = mem_root("agent-loop-approval-other");
    let system = build_matrix_system(&root);
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.set_permission_level(PermissionLevel::Ask)).unwrap();
    block_on(control.append(Message::text("ask before running the tool"))).unwrap();
    let (first_request, _, first_events) = block_on(wait_for_input_request(&mut events));

    block_on(control.respond(first_request, Message::text("maybe"))).unwrap();
    let remaining_events = drain_until_turn_ended(&mut events);

    assert_eq!(first_request, InputRequestId(1));
    assert_eq!(
        output_fragments(&remaining_events),
        vec!["ambiguous response rejected".to_string()]
    );
    assert!(!remaining_events
        .iter()
        .any(|event| matches!(event, SessionEvent::Turn(TurnEvent::InputRequested { .. }))));
    assert_eq!(
        first_events
            .iter()
            .chain(&remaining_events)
            .filter(|event| matches!(event, SessionEvent::Turn(TurnEvent::Started { .. })))
            .count(),
        1
    );
}

#[test]
fn approval_resolver_failure_rejects_without_reissuing_input() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    let arguments = r#"{"final_message":"must not run"}"#;
    install_agent_replies(vec![
        assistant_tool_call("conversation_end", arguments, None),
        assistant_text("not a resolver tool call"),
        assistant_text("resolver failure was fail-closed"),
    ]);

    let root = mem_root("agent-loop-approval-resolver-failure");
    let system = build_matrix_system(&root);
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.set_permission_level(PermissionLevel::Ask)).unwrap();
    block_on(control.append(Message::text("ask before running the tool"))).unwrap();
    let (request, _, _) = block_on(wait_for_input_request(&mut events));

    block_on(control.respond(request, Message::text("maybe"))).unwrap();
    let remaining_events = drain_until_turn_ended(&mut events);

    assert!(remaining_events
        .iter()
        .any(|event| matches!(event, SessionEvent::Turn(TurnEvent::Error(_)))));
    assert!(!remaining_events
        .iter()
        .any(|event| matches!(event, SessionEvent::Turn(TurnEvent::InputRequested { .. }))));
    assert_eq!(
        output_fragments(&remaining_events),
        vec!["resolver failure was fail-closed".to_string()]
    );
}

#[test]
fn explicit_rejection_survives_a_switch_from_ask_to_allow_all() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    let arguments = r#"{"final_message":"rejected action ran"}"#;
    install_agent_replies(vec![
        assistant_tool_call("conversation_end", arguments, None),
        assistant_tool_call("permission_resolve_reply", r#"{"decision":"no"}"#, None),
        assistant_text("rejection respected"),
    ]);

    let root = mem_root("agent-loop-rejected-permission");
    let system = build_matrix_system(&root);
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.set_permission_level(PermissionLevel::Ask)).unwrap();
    block_on(control.append(Message::text("ask before running the tool"))).unwrap();
    let (request, _, _) = block_on(wait_for_input_request(&mut events));

    block_on(control.set_permission_level(PermissionLevel::AllowAll)).unwrap();
    block_on(control.respond(request, Message::text("reject"))).unwrap();
    let remaining_events = drain_until_turn_ended(&mut events);

    assert_eq!(
        output_fragments(&remaining_events),
        vec!["rejection respected".to_string()]
    );
    let bodies = agent_request_bodies();
    assert_eq!(bodies.len(), 3);
    assert_followup_received_tool_result(
        &bodies[2],
        arguments,
        "user rejected",
        "rejected approval",
    );
    assert!(bodies.iter().all(|body| !body.contains("[approval]")));
}

#[test]
fn each_asked_call_is_resolved_separately_while_safe_calls_keep_running() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    install_agent_replies(vec![
        assistant_tool_calls(&[
            (
                "call_asked_1",
                "conversation_end",
                r#"{"final_message":"first should not run"}"#,
            ),
            ("call_safe", "tool_search", r#"{}"#),
            (
                "call_asked_2",
                "conversation_end",
                r#"{"final_message":"second completed"}"#,
            ),
        ]),
        assistant_tool_call(
            "permission_resolve_reply",
            r#"{"decision":"other","reason":"first denied"}"#,
            None,
        ),
        assistant_tool_call("permission_resolve_reply", r#"{"decision":"yes"}"#, None),
        assistant_text("history inspected"),
    ]);

    let root = mem_root("agent-loop-distinct-approvals");
    let system = build_matrix_system(&root);
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    block_on(control.set_permission_level(PermissionLevel::Ask)).unwrap();
    block_on(control.append(Message::text("run all three calls"))).unwrap();
    let (first_request, _, _) = block_on(wait_for_input_request(&mut events));
    block_on(control.respond(first_request, Message::text("reject"))).unwrap();
    let (second_request, _, _) = block_on(wait_for_input_request(&mut events));
    block_on(control.respond(second_request, Message::text("approve"))).unwrap();
    let remaining_events = drain_until_turn_ended(&mut events);

    assert_eq!(first_request, InputRequestId(1));
    assert_eq!(second_request, InputRequestId(2));
    assert_eq!(
        output_fragments(&remaining_events),
        vec!["second completed".to_string()]
    );

    block_on(control.append(Message::text("inspect prior tool results"))).unwrap();
    let inspection_events = drain_until_turn_ended(&mut events);
    assert_eq!(
        output_fragments(&inspection_events),
        vec!["history inspected".to_string()]
    );

    let bodies = agent_request_bodies();
    assert_eq!(bodies.len(), 4);
    assert!(bodies.iter().all(|body| !body.contains("[approval]")));
    let final_messages = serde_json::from_str::<Value>(&bodies[3]).unwrap()["messages"]
        .as_array()
        .unwrap()
        .clone();
    let tool_results = final_messages
        .iter()
        .filter(|message| message["role"] == "tool")
        .map(|message| {
            (
                message["tool_call_id"].as_str().unwrap(),
                message["content"].as_str().unwrap(),
                message["is_error"].as_bool().unwrap(),
            )
        })
        .collect::<Vec<_>>();
    assert!(tool_results.iter().any(|(id, content, is_error)| {
        *id == "call_asked_1" && content.contains("first denied") && *is_error
    }));
    assert!(tool_results
        .iter()
        .any(|(id, _, is_error)| *id == "call_safe" && !is_error));
    assert!(tool_results.iter().any(|(id, content, is_error)| {
        *id == "call_asked_2" && content.contains("Conversation ended") && !*is_error
    }));
}

#[test]
fn permission_levels_are_isolated_between_sessions() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    install_agent_replies(vec![
        assistant_tool_call(
            "conversation_end",
            r#"{"final_message":"denied action ran"}"#,
            None,
        ),
        assistant_text("denied session continued"),
        assistant_tool_call(
            "conversation_end",
            r#"{"final_message":"default session allowed"}"#,
            None,
        ),
    ]);

    let root = mem_root("agent-loop-isolated-permission-levels");
    let system = build_matrix_system(&root);

    let denied_session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (denied_control, mut denied_events) = system.open_session(denied_session).unwrap();
    block_on(denied_control.set_permission_level(PermissionLevel::Deny)).unwrap();
    block_on(denied_control.append(Message::text("deny side effects"))).unwrap();
    let denied_events = drain_until_turn_ended(&mut denied_events);
    assert_eq!(
        output_fragments(&denied_events),
        vec!["denied session continued".to_string()]
    );

    let default_session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (default_control, mut default_events) = system.open_session(default_session).unwrap();
    block_on(default_control.append(Message::text("use the default permission"))).unwrap();
    let default_events = drain_until_turn_ended(&mut default_events);
    assert_eq!(
        output_fragments(&default_events),
        vec!["default session allowed".to_string()]
    );
}

#[cfg(feature = "cache_profile")]
#[test]
fn agent_loop_emits_provider_usage_for_cli_consumers() {
    let _lock = AGENT_LOOP_LOCK
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner());
    install_agent_replies(vec![json!({
        "choices": [{ "message": { "role": "assistant", "content": "done" } }],
        "usage": {
            "prompt_tokens": 21,
            "completion_tokens": 4,
            "prompt_tokens_details": { "cached_tokens": 13 }
        }
    })
    .to_string()]);

    let root = mem_root("agent-loop-usage");
    let system = build_matrix_system(&root);
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();
    block_on(control.append(Message::text("report usage"))).unwrap();
    let events = drain_until_turn_ended(&mut events);

    assert!(events.iter().any(|event| matches!(
        event,
        SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Usage {
            usage: ProviderUsage {
                input_tokens: Some(21),
                output_tokens: Some(4),
                cache_read_tokens: Some(13),
                cache_write_tokens: None,
            },
        }))
    )));
}

#[derive(Default)]
struct AgentLoopHttp;

impl ClawHttp for AgentLoopHttp {
    fn post_json<'a>(
        &'a mut self,
        request: &'a HttpJsonRequest<'a>,
        _cancel: Cancel<'a>,
    ) -> HttpResponseFuture<'a> {
        Box::pin(async move {
            let body = if is_agent_iteration_request(request.body) {
                wait_for_agent_response_release().await;
                agent_request_bodies().push(request.body.to_owned());
                agent_replies()
                    .pop_front()
                    .expect("agent loop request consumed more replies than scripted")
            } else {
                assistant_text("[]")
            };
            Ok(HttpResponse {
                status_code: HttpStatusCode::OK,
                body,
            })
        })
    }
}

#[derive(Clone, Copy)]
enum MatrixToolBehavior {
    Echo,
    Reject,
    OkFalse,
}

struct MatrixTool {
    behavior: MatrixToolBehavior,
}

impl ToolSpec for MatrixTool {
    fn name(&self) -> &str {
        "matrix_echo"
    }

    fn schema(&self) -> &str {
        r#"{"type":"function","function":{"name":"matrix_echo","description":"test echo tool","parameters":{"type":"object","properties":{"value":{"type":"string"}}}}}"#
    }

    fn usage(&self) -> Option<&str> {
        Some("Use matrix_echo only when the test fixture asks for it.")
    }
}

impl SyncToolHandler for MatrixTool {
    fn invoke(&self, call: &ToolInvocation) -> ToolResult<ToolOutput> {
        TOOL_INVOCATIONS.fetch_add(1, Ordering::SeqCst);
        match self.behavior {
            MatrixToolBehavior::Echo => Ok(ToolOutput {
                content: format!("tool-output:{}", call.arguments_json()),
                ok: true,
            }),
            MatrixToolBehavior::Reject => Err(ToolInvokeError::new(ToolError::InvokeRejected(
                "denied-by-test".to_string(),
            ))),
            MatrixToolBehavior::OkFalse => Ok(ToolOutput {
                content: "soft-failed".to_string(),
                ok: false,
            }),
        }
    }
}

fn build_matrix_system(root: &str) -> MatrixAgentSystem {
    build_matrix_system_with_tool_groups(root, std::iter::empty())
}

fn build_matrix_system_with_tool(root: &str, behavior: MatrixToolBehavior) -> MatrixAgentSystem {
    build_matrix_system_with_tool_groups(
        root,
        [ToolGroup::new(
            "matrix",
            true,
            [Tool::from_sync(MatrixTool { behavior })],
        )],
    )
}

fn build_matrix_system_with_tool_groups(
    root: &str,
    tool_groups: impl IntoIterator<Item = ToolGroup>,
) -> MatrixAgentSystem {
    let system = MatrixAgentSystem::with_tool_groups::<StdThread, TokioExecutor>(
        MemFs::new(),
        persistence(root),
        tool_groups,
    )
    .unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    system
}

fn apply_registry_ops(system: &MatrixAgentSystem, operations: &str) {
    for operation in operations.split('|') {
        match operation {
            // Registration is now a construction-time operation.
            "register" => {}
            "start" => system.start_all().unwrap(),
            "stop" => system.stop_all().unwrap(),
            "enable" => system.enable_tool("matrix_echo").unwrap(),
            "disable" => system.disable_tool("matrix_echo").unwrap(),
            other => panic!("unknown registry op in fixture: {other}"),
        }
    }
}

fn assistant_tool_call(name: &str, arguments_json: &str, reasoning: Option<&str>) -> String {
    let mut message = json!({
        "role": "assistant",
        "tool_calls": [{
            "id": "call_matrix_1",
            "type": "function",
            "function": {
                "name": name,
                "arguments": arguments_json,
            },
        }],
    });
    if let Some(reasoning) = reasoning {
        message["reasoning_content"] = Value::String(reasoning.to_string());
    }
    json!({ "choices": [{ "message": message }] }).to_string()
}

fn assistant_tool_calls(calls: &[(&str, &str, &str)]) -> String {
    let tool_calls = calls
        .iter()
        .map(|(id, name, arguments_json)| {
            json!({
                "id": id,
                "type": "function",
                "function": {
                    "name": name,
                    "arguments": arguments_json,
                },
            })
        })
        .collect::<Vec<_>>();
    json!({
        "choices": [{
            "message": {
                "role": "assistant",
                "tool_calls": tool_calls,
            }
        }]
    })
    .to_string()
}

fn llm_response_for_case(kind: &str, output: &str, reasoning_bytes: usize) -> String {
    match kind {
        "plain" => assistant_plain_response(output, reasoning_bytes),
        "missing_message" => json!({ "choices": [{}] }).to_string(),
        "non_assistant" => {
            json!({ "choices": [{ "message": { "role": "user", "content": output } }] }).to_string()
        }
        "empty_message" => {
            json!({ "choices": [{ "message": { "role": "assistant", "content": "" } }] })
                .to_string()
        }
        "invalid_json" => "not-json".to_string(),
        "malformed_tool_call" => json!({
            "choices": [{
                "message": {
                    "role": "assistant",
                    "tool_calls": [{
                        "id": "call_bad",
                        "type": "function",
                        "function": { "arguments": "{}" }
                    }]
                }
            }]
        })
        .to_string(),
        other => panic!("unknown response kind in fixture: {other}"),
    }
}

fn assistant_plain_response(output: &str, reasoning_bytes: usize) -> String {
    let mut message = json!({ "role": "assistant", "content": output });
    if reasoning_bytes > 0 {
        message["reasoning_content"] = Value::String("r".repeat(reasoning_bytes));
    }
    json!({ "choices": [{ "message": message }] }).to_string()
}

fn install_agent_replies(replies: Vec<String>) {
    release_agent_responses();
    *agent_replies() = replies.into();
    agent_request_bodies().clear();
    TOOL_INVOCATIONS.store(0, Ordering::SeqCst);
}

struct AgentResponseHold;

impl Drop for AgentResponseHold {
    fn drop(&mut self) {
        release_agent_responses();
    }
}

fn hold_agent_responses() -> AgentResponseHold {
    HOLD_AGENT_RESPONSES.store(true, Ordering::Release);
    AgentResponseHold
}

fn release_agent_responses() {
    HOLD_AGENT_RESPONSES.store(false, Ordering::Release);
    if let Some(waker) = AGENT_RESPONSE_WAKER
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
        .take()
    {
        waker.wake();
    }
}

async fn wait_for_agent_response_release() {
    poll_fn(|context| {
        if !HOLD_AGENT_RESPONSES.load(Ordering::Acquire) {
            return Poll::Ready(());
        }
        *AGENT_RESPONSE_WAKER
            .lock()
            .unwrap_or_else(|poisoned| poisoned.into_inner()) = Some(context.waker().clone());
        if HOLD_AGENT_RESPONSES.load(Ordering::Acquire) {
            Poll::Pending
        } else {
            Poll::Ready(())
        }
    })
    .await
}

async fn wait_for_iteration_started(events: &mut claw_agent::SessionStream) {
    while let Some(event) = events.next().await {
        let event = event.expect("Session stream failed");
        if matches!(
            event,
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Started { .. }))
        ) {
            return;
        }
    }
    panic!("session event stream closed before an iteration started");
}

async fn wait_for_input_request(
    events: &mut claw_agent::SessionStream,
) -> (InputRequestId, InputRequestKind, Vec<SessionEvent>) {
    let mut received = Vec::new();
    while let Some(event) = events.next().await {
        let event = event.expect("Session stream failed");
        if let SessionEvent::Turn(TurnEvent::InputRequested { request, kind }) = event {
            return (request, kind, received);
        }
        received.push(event);
    }
    panic!("session event stream closed before input was requested");
}

fn is_agent_iteration_request(body: &str) -> bool {
    let Ok(value) = serde_json::from_str::<Value>(body) else {
        return false;
    };
    value.get("tools").is_some() && value.get("response_format").is_none()
}

fn system_prompt(body: &str) -> String {
    let value: Value = serde_json::from_str(body).unwrap();
    value["messages"]
        .as_array()
        .and_then(|messages| messages.first())
        .filter(|message| message["role"] == "system")
        .and_then(|message| message["content"].as_str())
        .map(str::to_owned)
        .unwrap_or_else(|| panic!("agent request has no system prompt: {body}"))
}

fn assert_agent_request_offered_expected_tool(body: &str, operations: &str, case: &str) {
    let value: Value = serde_json::from_str(body).unwrap();
    let offered_tool_names = value["tools"]
        .as_array()
        .unwrap_or_else(|| panic!("case {case}: tools should be an array in {body}"))
        .iter()
        .filter_map(|tool| {
            tool.get("function")
                .and_then(|function| function.get("name"))
                .and_then(Value::as_str)
        })
        .collect::<Vec<_>>();
    let should_offer_matrix_tool = registry_ops_leave_tool_started_and_enabled(operations);
    assert_eq!(
        offered_tool_names.contains(&"matrix_echo"),
        should_offer_matrix_tool,
        "case {case}: offered tools were {offered_tool_names:?}"
    );
}

fn registry_ops_leave_tool_started_and_enabled(operations: &str) -> bool {
    let mut registered = false;
    let mut enabled = false;
    let mut started = false;
    for operation in operations.split('|') {
        match operation {
            "register" => {
                registered = true;
                enabled = true;
            }
            "enable" => enabled = true,
            "disable" => enabled = false,
            "start" => started = true,
            "stop" => started = false,
            other => panic!("unknown registry op in fixture: {other}"),
        }
    }
    registered && enabled && started
}

fn assert_followup_received_tool_result(
    body: &str,
    original_arguments: &str,
    expected_error: &str,
    case: &str,
) {
    let value: Value = serde_json::from_str(body).unwrap();
    let messages = value["messages"]
        .as_array()
        .unwrap_or_else(|| panic!("case {case}: messages should be an array"));
    let tool_message = messages
        .iter()
        .find(|message| message["role"].as_str() == Some("tool"))
        .unwrap_or_else(|| panic!("case {case}: follow-up request missing tool message"));
    let content = tool_message["content"]
        .as_str()
        .unwrap_or_else(|| panic!("case {case}: tool content should be a string"));

    if expected_error.is_empty() {
        assert_eq!(
            tool_message["is_error"].as_bool(),
            Some(false),
            "case {case}: {tool_message:?}"
        );
        assert!(
            content.contains(original_arguments),
            "case {case}: {content:?} should include {original_arguments:?}"
        );
    } else {
        assert_eq!(
            tool_message["is_error"].as_bool(),
            Some(true),
            "case {case}: {tool_message:?}"
        );
        assert!(
            content.contains(expected_error),
            "case {case}: {content:?} should include {expected_error:?}"
        );
    }
}

fn assert_expected_output_and_error(
    events: &[SessionEvent],
    expected_output: &str,
    expected_error: &str,
    case: &str,
) {
    if expected_output.is_empty() && expected_error.is_empty() {
        assert!(
            output_fragments(events).is_empty(),
            "case {case}: {events:?}"
        );
    } else if !expected_output.is_empty() {
        assert_eq!(
            output_fragments(events),
            vec![expected_output.to_string()],
            "case {case}"
        );
    }

    if expected_error.is_empty() {
        assert!(error_messages(events).is_empty(), "case {case}: {events:?}");
    } else {
        let errors = error_messages(events);
        let failure_texts = output_fragments(events)
            .into_iter()
            .chain(errors)
            .collect::<Vec<_>>();
        assert!(
            failure_texts
                .iter()
                .any(|message| message.contains(expected_error)),
            "case {case}: {failure_texts:?} should contain {expected_error:?}"
        );
    }
}

fn assert_reasoning_shape(
    events: &[SessionEvent],
    expected_len: usize,
    expected_suffix: &str,
    case: &str,
) {
    let reasonings = reasoning_fragments(events);
    if expected_len == 0 {
        assert!(reasonings.is_empty(), "case {case}: {reasonings:?}");
        return;
    }

    assert_eq!(reasonings.len(), 1, "case {case}: {reasonings:?}");
    assert_eq!(reasonings[0].len(), expected_len, "case {case}");
    if !expected_suffix.is_empty() {
        assert!(
            reasonings[0].ends_with(expected_suffix),
            "case {case}: {:?}",
            reasonings[0]
        );
    }
}

fn assert_turn_bracket(events: &[SessionEvent], case: &str) {
    assert!(
        matches!(
            events.first(),
            Some(SessionEvent::Turn(TurnEvent::Started {
                turn: TurnId(1),
                origin: TurnOrigin::User,
            }))
        ),
        "case {case}"
    );
    assert!(
        matches!(
            events.last(),
            Some(SessionEvent::Turn(TurnEvent::Ended { turn: TurnId(1) }))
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

fn reasoning_fragments(events: &[SessionEvent]) -> Vec<String> {
    events
        .iter()
        .filter_map(|event| match event {
            SessionEvent::Turn(TurnEvent::Iteration(IterationEvent::Reasoning(
                StreamPart::Delta(text),
            ))) => Some(text.clone()),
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

fn parse_tool_behavior(value: &str) -> MatrixToolBehavior {
    match value {
        "echo" => MatrixToolBehavior::Echo,
        "reject" => MatrixToolBehavior::Reject,
        "ok_false" => MatrixToolBehavior::OkFalse,
        other => panic!("invalid tool behavior in fixture: {other}"),
    }
}

fn parse_usize(row: &BTreeMap<String, String>, field_name: &str) -> usize {
    field(row, field_name).parse::<usize>().unwrap()
}

fn field<'a>(row: &'a BTreeMap<String, String>, name: &str) -> &'a str {
    row.get(name)
        .unwrap_or_else(|| panic!("missing csv column {name}"))
        .as_str()
}

fn agent_replies() -> MutexGuard<'static, VecDeque<String>> {
    AGENT_REPLIES
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}

fn agent_request_bodies() -> MutexGuard<'static, Vec<String>> {
    AGENT_REQUEST_BODIES
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}
