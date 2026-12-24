//! Exact mirrors of claw_lua_runtime.h and claw_execution_context.h.
use core::ffi::{c_char, c_int, c_void};

pub(crate) const JOB_ID_BYTES: usize = 17;
pub(crate) const JOB_DONE: c_int = 3;
pub(crate) const MODEL_SOURCE: c_int = 0;

pub(crate) const CLAW_APPROVAL_DENY: c_int = 0;
pub(crate) const CLAW_APPROVAL_ASK: c_int = 1;

#[repr(C)]
#[derive(Default)]
pub(crate) struct ExecutionContext {
    pub source: c_int,
    pub approval_policy: c_int,
    pub session_id: u64,
    pub agent_id: u64,
    pub turn_id: u64,
    pub request_id: u64,
    pub principal: *const c_char,
    pub tool_call_id: *const c_char,
    pub channel: *const c_char,
    pub chat_id: *const c_char,
    pub correlation_id: *const c_char,
    pub event_lane: *const c_char,
    pub deadline_us: i64,
    pub event_hops: u32,
}

pub(crate) type CompletionCallback = unsafe extern "C" fn(*const c_char, c_int, *mut c_void);

#[repr(C)]
#[derive(Default)]
pub(crate) struct LuaRequest {
    pub code: *const c_char,
    pub path: *const c_char,
    pub args_json: *const c_char,
    pub name: *const c_char,
    pub exclusive: *const c_char,
    pub timeout_ms: u32,
    pub timeout_set: bool,
    pub max_inline_result_bytes: usize,
    pub replace: bool,
    pub on_complete: Option<CompletionCallback>,
    pub completion_ctx: *mut c_void,
    pub on_approval:
        Option<unsafe extern "C" fn(*const c_char, *const c_char, *mut c_void) -> c_int>,
    pub capture_output: bool,
}

#[repr(C)]
#[derive(Default)]
pub(crate) struct JobState {
    pub job_id: [c_char; JOB_ID_BYTES],
    pub status: c_int,
}

#[repr(C)]
#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum JobSelector {
    Id = 0,
    Name = 1,
}

#[repr(C)]
#[derive(Default)]
pub(crate) struct JobSnapshot {
    pub job_id: [c_char; JOB_ID_BYTES],
    pub status: c_int,
    pub json: *mut c_char,
    pub length: usize,
}

#[repr(C)]
#[derive(Clone)]
pub struct ToolRoute {
    pub channel: [c_char; 16],
    pub chat_id: [c_char; 96],
    pub correlation_id: [c_char; 96],
    pub request_id: u64,
    pub disable_tool_yield: bool,
}

pub(crate) type RouteCallback = unsafe extern "C" fn(c_int, *const ToolRoute, *mut c_void);
pub(crate) type ResolveRoute =
    unsafe extern "C" fn(*mut c_void, u32, u32, RouteCallback, *mut c_void) -> c_int;

extern "C" {
    pub(crate) fn claw_lua_runtime_default_timeout_ms(runtime: *mut c_void) -> u32;
    pub(crate) fn claw_lua_runtime_submit(
        runtime: *mut c_void,
        request: *const LuaRequest,
        context: *const ExecutionContext,
        job_id: *mut c_char,
    ) -> c_int;
    pub(crate) fn claw_lua_runtime_job_state(
        runtime: *mut c_void,
        kind: JobSelector,
        key: *const c_char,
        context: *const ExecutionContext,
        state: *mut JobState,
    ) -> c_int;
    pub(crate) fn claw_lua_job_status_terminal(status: c_int) -> bool;
    pub(crate) fn claw_lua_runtime_get(
        runtime: *mut c_void,
        kind: JobSelector,
        key: *const c_char,
        context: *const ExecutionContext,
        snapshot: *mut JobSnapshot,
    ) -> c_int;
    pub(crate) fn claw_lua_runtime_list(
        runtime: *mut c_void,
        context: *const ExecutionContext,
        out_json: *mut *mut c_char,
    ) -> c_int;
    pub(crate) fn claw_lua_runtime_tail(
        runtime: *mut c_void,
        kind: JobSelector,
        key: *const c_char,
        context: *const ExecutionContext,
        since: u64,
        max_bytes: usize,
        out_json: *mut *mut c_char,
    ) -> c_int;
    pub(crate) fn claw_lua_runtime_cancel(
        runtime: *mut c_void,
        kind: JobSelector,
        key: *const c_char,
        context: *const ExecutionContext,
        out_snapshot: *mut JobSnapshot,
    ) -> c_int;
    pub(crate) fn claw_lua_runtime_snapshot_free(snapshot: *mut JobSnapshot);
    pub(crate) fn claw_lua_runtime_buffer_free(buffer: *mut c_void);
}
