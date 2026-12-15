//! Model-facing views of native job snapshots: keep what the model acts on, drop host bookkeeping.
use crate::lua_host::native_error;
use claw_tool::{ToolOutput, ToolResult};
use serde::{Deserialize, Deserializer, Serialize};
use serde_json::value::RawValue;

// Lua appends the traceback last, so the final header starts it even when the message quotes one.
const TRACEBACK_MARKER: &str = "\nstack traceback:";
const RUNTIME_ERROR_CODES: [&str; 4] = [
    "execution_failed",
    "timeout",
    "cancelled",
    "result_delivery_failed",
];

#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum View {
    /// Synchronous result: the caller already knows which job it awaited.
    Exec,
    /// Background job result or status, identified by job id, name and path.
    Job,
}

#[derive(Deserialize)]
struct Snapshot<'a> {
    job_id: String,
    status: String,
    #[serde(default)]
    name: String,
    #[serde(default)]
    path: String,
    #[serde(default)]
    exclusive: String,
    #[serde(borrow)]
    elapsed_ms: Option<&'a RawValue>,
    #[serde(borrow)]
    value: Option<&'a RawValue>,
    #[serde(borrow)]
    result_ref: Option<&'a RawValue>,
    #[serde(borrow)]
    error: Option<&'a RawValue>,
    output: Option<String>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct RuntimeError {
    code: String,
    message: String,
    #[serde(default)]
    traceback: Option<String>,
    #[serde(default, rename = "traceback_truncated")]
    _traceback_truncated: Option<bool>,
    #[serde(default, deserialize_with = "present_string")]
    path: Option<String>,
}

// Unlike plain Option, rejects an explicit null, which the native shape never contains.
fn present_string<'de, D: Deserializer<'de>>(deserializer: D) -> Result<Option<String>, D::Error> {
    String::deserialize(deserializer).map(Some)
}

#[derive(Serialize)]
struct CompactError {
    code: String,
    message: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    traceback: Option<String>,
}

#[derive(Serialize)]
#[serde(untagged)]
enum ErrorView<'a> {
    Runtime(CompactError),
    Business(&'a RawValue),
}

#[derive(Serialize)]
struct Compact<'a> {
    #[serde(skip_serializing_if = "Option::is_none")]
    ok: Option<bool>,
    #[serde(skip_serializing_if = "Option::is_none")]
    job_id: Option<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    name: Option<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    path: Option<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    exclusive: Option<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    status: Option<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    elapsed_ms: Option<&'a RawValue>,
    #[serde(skip_serializing_if = "Option::is_none")]
    value: Option<&'a RawValue>,
    #[serde(skip_serializing_if = "Option::is_none")]
    result_ref: Option<&'a RawValue>,
    #[serde(skip_serializing_if = "Option::is_none")]
    error: Option<ErrorView<'a>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    output: Option<&'a str>,
}

fn non_empty(text: &str) -> Option<&str> {
    (!text.is_empty()).then_some(text)
}

fn terminal(status: &str) -> bool {
    matches!(status, "done" | "failed" | "timeout" | "stopped")
}

// A native runtime error repeats its message as the traceback; report the error line once and the
// frames separately. Anything else, including a business error that reuses a runtime code, is
// passed through unchanged, because only the native shape can be rewritten without losing data.
fn error_view<'a>(raw: &'a RawValue, job_path: &str) -> ErrorView<'a> {
    let Ok(error) = serde_json::from_str::<RuntimeError>(raw.get()) else {
        return ErrorView::Business(raw);
    };
    let native = RUNTIME_ERROR_CODES.contains(&error.code.as_str())
        && error.traceback.as_deref() == Some(error.message.as_str())
        && error.path.as_deref().is_none_or(|path| path == job_path);
    match error.message.rfind(TRACEBACK_MARKER) {
        Some(at) if native => ErrorView::Runtime(CompactError {
            code: error.code,
            message: error.message[..at].trim_end().to_owned(),
            traceback: Some(error.message[at..].trim_start().to_owned()),
        }),
        _ => ErrorView::Business(raw),
    }
}

fn compact<'a>(snapshot: &'a Snapshot<'a>, view: View) -> Compact<'a> {
    let job = view == View::Job;
    let finished = terminal(&snapshot.status);
    let null = snapshot.value.is_some_and(|value| value.get() == "null");
    Compact {
        ok: finished.then_some(snapshot.status == "done"),
        job_id: job.then_some(snapshot.job_id.as_str()),
        name: job.then(|| non_empty(&snapshot.name)).flatten(),
        path: job.then(|| non_empty(&snapshot.path)).flatten(),
        exclusive: job.then(|| non_empty(&snapshot.exclusive)).flatten(),
        status: (job || !finished).then_some(snapshot.status.as_str()),
        elapsed_ms: job.then_some(snapshot.elapsed_ms).flatten(),
        value: snapshot.value.filter(|_| !null),
        result_ref: snapshot.result_ref,
        error: snapshot
            .error
            .map(|error| error_view(error, &snapshot.path)),
        output: snapshot.output.as_deref().and_then(non_empty),
    }
}

fn parse_snapshot(text: &str) -> ToolResult<Snapshot<'_>> {
    serde_json::from_str(text).map_err(|_| native_error("invalid Lua snapshot JSON", 0x103))
}

fn encode<T: Serialize>(value: &T) -> ToolResult<String> {
    serde_json::to_string(value).map_err(|_| native_error("encode Lua result", 0x103))
}

/// Rewrites a native snapshot tool output in place, preserving its ok flag.
pub(crate) fn compact_output(output: ToolOutput, view: View) -> ToolResult<ToolOutput> {
    let content = encode(&compact(&parse_snapshot(&output.content)?, view))?;
    Ok(ToolOutput {
        content,
        ok: output.ok,
    })
}

/// Compacts the native job list JSON array.
pub(crate) fn compact_list(text: &str) -> ToolResult<String> {
    let snapshots: Vec<Snapshot<'_>> =
        serde_json::from_str(text).map_err(|_| native_error("invalid Lua job list JSON", 0x103))?;
    let jobs: Vec<Compact<'_>> = snapshots
        .iter()
        .map(|snapshot| compact(snapshot, View::Job))
        .collect();
    encode(&jobs)
}

/// Compacts one native snapshot for an aggregate result and reports whether the job finished.
pub(crate) fn compact_job(text: &str) -> ToolResult<(Box<RawValue>, bool)> {
    let snapshot = parse_snapshot(text)?;
    let content = encode(&compact(&snapshot, View::Job))?;
    let raw =
        RawValue::from_string(content).map_err(|_| native_error("encode Lua result", 0x103))?;
    Ok((raw, terminal(&snapshot.status)))
}
