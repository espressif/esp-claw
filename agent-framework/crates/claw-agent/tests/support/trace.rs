//! Shared helpers for trace-contract tests. Each trace test is its own binary
//! because it installs the process-global tracing subscriber exactly once.

use std::sync::{Arc, Mutex, MutexGuard};

use claw_log::{FlatTreeSubscriber, TraceSink};
use tracing::Level;

#[derive(Clone, Default)]
pub struct RecordingSink(Arc<Mutex<Vec<String>>>);

impl RecordingSink {
    pub fn lines(&self) -> Vec<String> {
        lock(&self.0).clone()
    }
}

impl TraceSink for RecordingSink {
    fn write_line(&self, _level: Level, _tag: &str, line: &str) {
        lock(&self.0).push(line.to_string());
    }
}

/// Install a global flat-tree subscriber for `claw*` targets that records every line.
pub fn install_recording_subscriber() -> RecordingSink {
    let sink = RecordingSink::default();
    let subscriber = FlatTreeSubscriber::with_sink(sink.clone())
        .with_allowed_target_prefix("claw")
        .with_context_group_keys("run", ["system", "session", "turn", "agent", "iteration"]);
    tracing::subscriber::set_global_default(subscriber)
        .expect("this single-test binary installs tracing exactly once");
    sink
}

pub fn token<'a>(line: &'a str, key: &str) -> Option<&'a str> {
    line.split(' ').find_map(|raw| {
        let token = raw.trim_matches(|ch| ch == '<' || ch == '>');
        token.strip_prefix(key)?.strip_prefix('=')
    })
}

/// Record type (`enter`, `exit` or `event`) of a `TRACE <ts> <type> ...` line.
pub fn line_type(line: &str) -> Option<&str> {
    line.split(' ').nth(2)
}

pub fn span_id(line: &str) -> &str {
    token(line, "span").unwrap_or_else(|| panic!("line has no span id: {line}"))
}

pub fn find_enter_by_id<'a>(lines: &'a [String], id: &str) -> &'a str {
    lines
        .iter()
        .find(|line| line_type(line) == Some("enter") && token(line, "span") == Some(id))
        .map(String::as_str)
        .unwrap_or_else(|| panic!("missing enter record for span {id}: {lines:#?}"))
}

pub fn find_enter_with_field<'a>(
    lines: &'a [String],
    name: &str,
    field: &str,
    value: &str,
) -> &'a str {
    lines
        .iter()
        .find(|line| {
            line_type(line) == Some("enter")
                && token(line, "span-name") == Some(name)
                && token(line, field) == Some(value)
        })
        .map(String::as_str)
        .unwrap_or_else(|| panic!("missing {name} span with {field}={value}: {lines:#?}"))
}

pub fn find_child<'a>(lines: &'a [String], parent_id: &str, name: &str) -> &'a str {
    lines
        .iter()
        .find(|line| {
            line_type(line) == Some("enter")
                && token(line, "parent") == Some(parent_id)
                && token(line, "span-name") == Some(name)
        })
        .map(String::as_str)
        .unwrap_or_else(|| panic!("missing {name} child of span {parent_id}: {lines:#?}"))
}

pub fn find_child_with_field<'a>(
    lines: &'a [String],
    parent_id: &str,
    name: &str,
    field: &str,
    value: &str,
) -> &'a str {
    lines
        .iter()
        .find(|line| {
            line_type(line) == Some("enter")
                && token(line, "parent") == Some(parent_id)
                && token(line, "span-name") == Some(name)
                && token(line, field) == Some(value)
        })
        .map(String::as_str)
        .unwrap_or_else(|| {
            panic!("missing {name} child of span {parent_id} with {field}={value}: {lines:#?}")
        })
}

pub fn find_event<'a>(lines: &'a [String], span: &str, name: &str) -> &'a str {
    lines
        .iter()
        .find(|line| {
            line_type(line) == Some("event")
                && token(line, "span") == Some(span)
                && token(line, "event-name") == Some(name)
        })
        .map(String::as_str)
        .unwrap_or_else(|| panic!("missing {name} event for span {span}: {lines:#?}"))
}

pub fn assert_parent_named<'a>(lines: &'a [String], child: &str, expected: &str) -> &'a str {
    let parent_id = token(child, "parent")
        .filter(|parent| *parent != "none")
        .unwrap_or_else(|| panic!("span has no structural parent: {child}"));
    let parent = find_enter_by_id(lines, parent_id);
    assert_eq!(
        token(parent, "span-name"),
        Some(expected),
        "unexpected parent for {child}"
    );
    parent
}

pub fn assert_has_exit(lines: &[String], enter: &str) {
    let id = span_id(enter);
    assert!(
        lines
            .iter()
            .any(|line| line_type(line) == Some("exit") && token(line, "span") == Some(id)),
        "missing exit record for span {id}: {enter}"
    );
}

fn lock<T>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
    mutex
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}
