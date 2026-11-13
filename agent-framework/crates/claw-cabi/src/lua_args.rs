//! Strict model-facing inputs. Identity and routing never come from this JSON.
use claw_tool::{ToolError, ToolResult};
use serde::{de::DeserializeOwned, Deserialize};
use serde_json::value::RawValue;
use std::ffi::CString;

pub(crate) const MAX_ARGUMENT_BYTES: usize = 128 * 1024;
pub(crate) const MAX_SCRIPT_BYTES: usize = 64 * 1024;
pub(crate) const MAX_INLINE_BYTES: usize = 16 * 1024;
pub(crate) const MAX_WAIT_MS: u32 = 10_000;

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct ExecArgs {
    pub code: Option<String>,
    pub path: Option<String>,
    pub args: Option<Box<RawValue>>,
    pub timeout_ms: Option<u32>,
    pub max_inline_result_bytes: Option<usize>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct RunArgs {
    pub path: String,
    pub args: Option<Box<RawValue>>,
    pub timeout_ms: Option<u32>,
    pub name: Option<String>,
    pub exclusive: Option<String>,
    #[serde(default)]
    pub replace: bool,
}

#[derive(Deserialize)]
#[serde(tag = "action", rename_all = "snake_case", deny_unknown_fields)]
pub(crate) enum JobsArgs {
    List {},
    Get {
        job_id: Option<String>,
        name: Option<String>,
    },
    Tail {
        job_id: Option<String>,
        name: Option<String>,
        since_seq: Option<String>,
        max_bytes: Option<usize>,
    },
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct StopArgs {
    pub job_id: Option<String>,
    pub name: Option<String>,
    #[serde(default)]
    pub all: bool,
    pub exclusive: Option<String>,
    pub wait_ms: Option<u32>,
}

pub(crate) fn parse<T: DeserializeOwned>(text: &str) -> ToolResult<T> {
    if text.len() > MAX_ARGUMENT_BYTES {
        return invalid("tool arguments exceed 128 KiB");
    }
    // Deserialize into the typed struct directly: serde rejects duplicate fields.
    serde_json::from_str(text)
        .map_err(|error| ToolError::InvalidArguments(error.to_string()).into())
}

pub(crate) fn invalid<T>(message: impl Into<String>) -> ToolResult<T> {
    Err(ToolError::InvalidArguments(message.into()).into())
}

pub(crate) fn cstring(text: &str, max: usize, label: &str) -> ToolResult<CString> {
    if text.is_empty() || text.len() > max {
        return invalid(format!("{label} must contain 1..={max} UTF-8 bytes"));
    }
    CString::new(text)
        .map_err(|_| ToolError::InvalidArguments(format!("{label} contains NUL")).into())
}

pub(crate) fn selector(job_id: Option<&str>, name: Option<&str>) -> ToolResult<CString> {
    match (job_id, name) {
        (Some(id), None) if id.len() == 16 && id.bytes().all(|b| b.is_ascii_hexdigit()) => {
            cstring(id, 16, "job_id")
        }
        (None, Some(name)) => cstring(name, 31, "name"),
        _ => invalid("supply exactly one of job_id (16 hex digits) or name"),
    }
}

pub(crate) fn args_json(value: Option<Box<RawValue>>) -> ToolResult<Option<CString>> {
    value
        .map(|value| cstring(value.get(), MAX_SCRIPT_BYTES, "args"))
        .transpose()
}
