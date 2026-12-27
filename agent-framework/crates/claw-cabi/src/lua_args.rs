//! Strict model-facing inputs. Identity and routing never come from this JSON.
use crate::lua_abi::JobSelector;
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
pub(crate) struct ShellArgs {
    pub command: String,
    pub cwd: Option<String>,
    pub timeout_ms: Option<u32>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct ExecArgs {
    pub code: Option<String>,
    pub path: Option<String>,
    pub args: Option<Box<RawValue>>,
    pub timeout_ms: Option<u32>,
    pub yield_time_ms: Option<u32>,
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

#[derive(Deserialize, Clone, Copy, PartialEq, Eq)]
#[serde(rename_all = "snake_case")]
pub(crate) enum JobsAction {
    List,
    Get,
    Tail,
    Stop,
}

/// One flat shape for every action: fields another action uses are ignored, so a model that
/// carries over e.g. max_bytes from tail to get is not bounced; only conflicts are rejected.
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct JobsArgs {
    pub action: JobsAction,
    pub job_id: Option<String>,
    pub name: Option<String>,
    pub since_seq: Option<String>,
    pub max_bytes: Option<usize>,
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

pub(crate) fn selector(
    job_id: Option<&str>,
    name: Option<&str>,
) -> ToolResult<(JobSelector, CString)> {
    match (job_id, name) {
        (Some(id), None) if id.len() == 16 && id.bytes().all(|b| b.is_ascii_hexdigit()) => {
            Ok((JobSelector::Id, cstring(id, 16, "job_id")?))
        }
        (None, Some(name)) => Ok((JobSelector::Name, cstring(name, 31, "name")?)),
        _ => invalid("supply exactly one of job_id (16 hex digits) or name"),
    }
}

pub(crate) fn args_json(value: Option<Box<RawValue>>) -> ToolResult<Option<CString>> {
    value
        .map(|value| {
            // Reject stringified or non-object JSON before entering the Lua VM.
            let trimmed = value.get().trim_start();
            if trimmed.starts_with('"') {
                return invalid("args must be a JSON object, not a JSON string");
            }
            if !trimmed.starts_with('{') {
                return invalid("args must be a JSON object");
            }
            cstring(value.get(), MAX_SCRIPT_BYTES, "args")
        })
        .transpose()
}
