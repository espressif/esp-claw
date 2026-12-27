#![allow(clippy::unwrap_used)]

mod support;

use claw_agent::Message;
use futures_lite::future::block_on;

use support::trace::{
    assert_has_exit, assert_parent_named, find_child, find_child_with_field, find_enter_with_field,
    install_recording_subscriber, span_id, token,
};
use support::{
    assistant_text, build_mem_system, drain_until_turn_ended, mem_root, serialize_script,
};

const USER_PAYLOAD_SECRET: &str = "user-payload-must-not-appear-in-trace-7f91";
const MODEL_PAYLOAD_SECRET: &str = "model-payload-must-not-appear-in-trace-8a42";

#[test]
fn iteration_preparation_traces_auxiliary_llm_work_without_payloads() {
    let sink = install_recording_subscriber();

    let _script = serialize_script();
    let root = mem_root("runtime-trace");
    // Leave ample scripted replies: auxiliary-call throttling is deliberately
    // not part of this trace contract. The same valid assistant reply works for
    // extraction, compaction, and the user-facing iteration.
    let replies = vec![assistant_text(MODEL_PAYLOAD_SECRET); 16];
    let system = build_mem_system(&root, replies);
    let session = system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = system.open_session(session).unwrap();

    // Two oversized committed turns make compaction eligible. Six more turns
    // fill the long-term-memory extraction batch.
    let oversized_input = USER_PAYLOAD_SECRET.repeat(1_024);
    for input in [oversized_input.clone(), oversized_input] {
        block_on(control.append(Message::text(input))).unwrap();
        let _ = drain_until_turn_ended(&mut events);
    }
    for sequence in 0..6 {
        block_on(control.append(Message::text(format!("batch filler {sequence}")))).unwrap();
        let _ = drain_until_turn_ended(&mut events);
    }
    block_on(control.append(Message::text("trigger the next context preparation"))).unwrap();
    let _ = drain_until_turn_ended(&mut events);

    // Join the worker before inspecting the complete trace so every selected
    // span also has its duration-closing exit record.
    drop(control);
    drop(events);
    drop(system);

    let lines = sink.lines();

    let extraction_chat = find_enter_with_field(&lines, "api.chat", "purpose", "memory_extraction");
    let extraction = assert_parent_named(&lines, extraction_chat, "context.extract");
    let extraction_prepare = assert_parent_named(&lines, extraction, "iteration.prepare");
    let extraction_agent = assert_parent_named(&lines, extraction_prepare, "agent");
    assert_iteration_sibling(&lines, extraction_prepare, extraction_agent);
    assert_render_child(&lines, extraction_prepare);
    assert_attempt_child(&lines, extraction_chat);

    let compaction_chat =
        find_enter_with_field(&lines, "api.chat", "purpose", "conversation_compaction");
    let compaction = assert_parent_named(&lines, compaction_chat, "context.compact");
    let compaction_prepare = assert_parent_named(&lines, compaction, "iteration.prepare");
    let compaction_agent = assert_parent_named(&lines, compaction_prepare, "agent");
    assert_iteration_sibling(&lines, compaction_prepare, compaction_agent);
    assert_render_child(&lines, compaction_prepare);
    assert_attempt_child(&lines, compaction_chat);

    for span in [
        extraction_chat,
        extraction,
        extraction_prepare,
        compaction_chat,
        compaction,
        compaction_prepare,
    ] {
        assert_has_exit(&lines, span);
    }

    let trace = lines.join("\n");
    for secret in [USER_PAYLOAD_SECRET, MODEL_PAYLOAD_SECRET] {
        assert!(
            !trace.contains(secret),
            "trace leaked payload marker {secret:?}: {trace}"
        );
    }
}

fn assert_iteration_sibling(lines: &[String], prepare: &str, agent: &str) {
    let agent_id = span_id(agent);
    assert_eq!(
        token(prepare, "parent"),
        Some(agent_id),
        "iteration.prepare must be a direct child of agent: {prepare}"
    );
    let iteration_loop = find_child(lines, agent_id, "iteration_loop");
    assert_eq!(
        token(iteration_loop, "iteration"),
        token(prepare, "iteration"),
        "prepare and iteration_loop siblings must identify the same iteration"
    );
    let iteration_chat = find_child_with_field(
        lines,
        span_id(iteration_loop),
        "api.chat",
        "purpose",
        "iteration",
    );
    assert_attempt_child(lines, iteration_chat);
    assert_has_exit(lines, iteration_chat);
    assert_has_exit(lines, iteration_loop);
}

fn assert_render_child(lines: &[String], prepare: &str) {
    let render = find_child(lines, span_id(prepare), "context.render");
    assert_has_exit(lines, render);
}

fn assert_attempt_child(lines: &[String], chat: &str) {
    assert!(
        token(chat, "max_attempts").is_some(),
        "api.chat must record its attempt budget: {chat}"
    );
    let attempt = find_child(lines, span_id(chat), "api.attempt");
    assert!(
        token(attempt, "attempt").is_some(),
        "api.attempt must record its attempt number: {attempt}"
    );
    assert!(
        token(attempt, "max_attempts").is_some(),
        "api.attempt must record its attempt budget: {attempt}"
    );
    assert_has_exit(lines, attempt);
}
