#![allow(clippy::unwrap_used)]

mod support;

use std::sync::{Arc, Mutex, MutexGuard};

use claw_agent::{AgentPersistenceConfig, AgentSystem, Message};
use claw_interface::{
    BlockingHttpAdapter, DiskFs, ImmediateTimer, SharedScriptHttp, StdThread, TokioExecutor,
};
use claw_log::{FlatTreeSubscriber, TraceSink};
use futures_lite::future::block_on;
use tempdir::TempDir;
use tracing::Level;

use support::{
    assistant_text, drain_until_turn_ended, install_script, llm_config, serialize_script, Sse,
};

type TraceAgentSystem =
    AgentSystem<DiskFs, Sse<BlockingHttpAdapter<SharedScriptHttp>>, ImmediateTimer>;

#[derive(Clone, Default)]
struct RecordingSink(Arc<Mutex<Vec<String>>>);

impl RecordingSink {
    fn lines(&self) -> Vec<String> {
        lock(&self.0).clone()
    }
}

impl TraceSink for RecordingSink {
    fn write_line(&self, _level: Level, _tag: &str, line: &str) {
        lock(&self.0).push(line.to_string());
    }
}

#[test]
fn async_runtime_roots_use_logical_task_lanes_with_full_context() {
    let sink = RecordingSink::default();
    let subscriber = FlatTreeSubscriber::with_sink(sink.clone())
        .with_allowed_target_prefix("claw")
        .with_context_group_keys("run", ["system", "session", "turn", "agent", "iteration"]);
    tracing::subscriber::set_global_default(subscriber)
        .expect("this single-test binary installs tracing exactly once");

    let _script = serialize_script();
    let root = TempDir::new("logical-task-trace").unwrap();
    let root = root.path().to_string_lossy().into_owned();
    let first_system = build_trace_system(&root, vec![assistant_text("done"); 8]);
    let restored_session = first_system
        .new_session(claw_agent::SessionPersistence::Persistent)
        .unwrap();
    let (control, mut events) = first_system.open_session(restored_session).unwrap();

    block_on(control.append(Message::text("trace one agent turn"))).unwrap();
    let _ = drain_until_turn_ended(&mut events);
    block_on(control.close()).unwrap();

    drop(control);
    drop(events);
    drop(first_system);

    let second_system = build_trace_system(&root, Vec::new());
    let created_session = second_system
        .new_session(claw_agent::SessionPersistence::Ephemeral)
        .unwrap();
    let (restored_control, restored_events) = second_system.open_session(restored_session).unwrap();
    drop(restored_control);
    drop(restored_events);
    drop(second_system);

    let lines = sink.lines();
    let runtimes = lines
        .iter()
        .filter(|line| {
            line_type(line) == Some("enter") && token(line, "span-name") == Some("agent.runtime")
        })
        .collect::<Vec<_>>();
    assert_eq!(runtimes.len(), 2, "{}", lines.join("\n"));
    for runtime in &runtimes {
        assert_eq!(token(runtime, "system"), Some("agent-system"));
        assert_eq!(token(runtime, "task"), Some("agent-runtime"));
        let runtime_span = token(runtime, "span").expect("agent runtime span id");
        let manager = lines
            .iter()
            .find(|line| {
                line_type(line) == Some("enter")
                    && token(line, "span-name") == Some("agent.manager")
                    && token(line, "parent") == Some(runtime_span)
            })
            .expect("agent manager is system-scoped startup");
        let manager_span = token(manager, "span").expect("agent manager span id");
        assert!(lines.iter().any(|line| {
            line_type(line) == Some("enter")
                && token(line, "span-name") == Some("skill.catalog")
                && token(line, "parent") == Some(manager_span)
        }));
    }

    let restored_session_wire = restored_session.to_wire();
    let created_session_wire = created_session.to_wire();
    let session_create = lines
        .iter()
        .find(|line| {
            line_type(line) == Some("enter")
                && token(line, "span-name") == Some("session.create")
                && token(line, "session") == Some(created_session_wire.as_str())
        })
        .expect("session create enter line");
    assert_eq!(token(session_create, "system"), Some("agent-system"));

    let session_actor = lines
        .iter()
        .find(|line| {
            line_type(line) == Some("enter")
                && token(line, "span-name") == Some("session")
                && token(line, "target") == Some("claw_core::session::manager")
                && token(line, "session") == Some(restored_session_wire.as_str())
        })
        .expect("session actor enter line");
    let session_id = token(session_actor, "session").expect("session context id");
    assert_eq!(
        token(session_actor, "task"),
        Some(session_id),
        "{session_actor}"
    );
    assert_eq!(
        token(session_actor, "system"),
        Some("agent-system"),
        "{session_actor}"
    );
    assert!(!session_actor.contains("trace.task="), "{session_actor}");

    let session_span = token(session_actor, "span").expect("session actor span id");
    let turn = lines
        .iter()
        .find(|line| {
            line_type(line) == Some("enter")
                && token(line, "span-name") == Some("turn")
                && token(line, "parent") == Some(session_span)
        })
        .expect("turn span under the session actor");
    let turn_span = token(turn, "span").expect("turn span id");
    assert_eq!(token(turn, "turn"), Some("turn-1"), "{turn}");
    assert_eq!(token(turn, "cause"), Some("user"), "{turn}");

    let agent = lines
        .iter()
        .find(|line| {
            line_type(line) == Some("enter")
                && token(line, "span-name") == Some("agent")
                && token(line, "parent") == Some(turn_span)
        })
        .expect("agent enter line");
    let agent_id = token(agent, "agent").expect("agent context id");

    assert_eq!(token(agent, "task"), Some(agent_id), "{agent}");
    assert_eq!(token(agent, "system"), Some("agent-system"), "{agent}");
    assert!(token(agent, "session").is_some(), "{agent}");
    assert!(token(agent, "turn").is_some(), "{agent}");
    assert!(!agent.contains("trace.task="), "{agent}");
}

fn token<'a>(line: &'a str, key: &str) -> Option<&'a str> {
    line.split(' ').find_map(|raw| {
        let token = raw.trim_matches(|ch| ch == '<' || ch == '>');
        token.strip_prefix(key)?.strip_prefix('=')
    })
}

fn line_type(line: &str) -> Option<&str> {
    line.split(' ').nth(2)
}

fn build_trace_system(root: &str, bodies: Vec<String>) -> TraceAgentSystem {
    install_script(bodies);
    let system = TraceAgentSystem::new::<StdThread, TokioExecutor>(
        DiskFs::absolute(),
        AgentPersistenceConfig {
            persistence_root: root.to_string(),
            writable_skill_root: None,
            skill_roots: Vec::new(),
        },
    )
    .unwrap();
    system
        .link_api(llm_config(), claw_agent::ApiPurpose::RootAgent, true)
        .unwrap();
    system
}

fn lock<T>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
    mutex
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}
