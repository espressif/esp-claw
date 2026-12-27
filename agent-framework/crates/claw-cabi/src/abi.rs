use core::ffi::{c_char, c_int, c_void};

pub type EspErr = c_int;

pub const ESP_OK: EspErr = 0;
pub const ESP_FAIL: EspErr = -1;
pub const ESP_ERR_NO_MEM: EspErr = 0x101;
pub const ESP_ERR_NOT_FINISHED: EspErr = 0x10c;
pub const ESP_ERR_INVALID_ARG: EspErr = 0x102;
pub const ESP_ERR_INVALID_STATE: EspErr = 0x103;
pub const ESP_ERR_INVALID_SIZE: EspErr = 0x104;
pub const ESP_ERR_NOT_FOUND: EspErr = 0x105;
pub const ESP_ERR_TIMEOUT: EspErr = 0x107;

#[repr(C)]
pub struct ClawAgentConfig {
    pub api_key: *const c_char,
    pub backend_type: *const c_char,
    pub model: *const c_char,
    pub base_url: *const c_char,
    pub persistence_dir: *const c_char,
    pub skills_root_dir: *const c_char,
    pub system_skills_root_dir: *const c_char,
    pub data_root_dir: *const c_char,
    pub lua_runtime: *mut c_void,
    pub resolve_tool_route: Option<crate::lua_abi::ResolveRoute>,
    pub tool_route_ctx: *mut c_void,
    pub lua_exec_yield_ms: u32,
}

/// One LLM API configuration linked to an agent purpose.
#[repr(C)]
pub struct ClawAgentApiConfig {
    pub api_key: *const c_char,
    pub backend_type: *const c_char,
    pub model: *const c_char,
    pub base_url: *const c_char,
    pub auth_type: *const c_char,
    pub max_tokens_field: *const c_char,
    pub reasoning_effort: *const c_char,
    pub timeout_ms: u32,
    pub max_tokens: u32,
    pub image_max_bytes: usize,
    pub image_remote_url_only: bool,
    pub trace_header: bool,
}

pub const CLAW_AGENT_API_PURPOSE_ROOT_AGENT: c_int = 0;
pub const CLAW_AGENT_API_PURPOSE_SUBAGENT: c_int = 1;
pub const CLAW_AGENT_API_PURPOSE_MEMORY: c_int = 2;
pub const CLAW_AGENT_API_PURPOSE_COMPACTION: c_int = 3;

pub const CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT: c_int = 0;
pub const CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL: c_int = 1;

/// Event kinds delivered by `claw_agent_session_receive`, one event per call.
/// The event payload union member is selected by this kind.
pub const CLAW_AGENT_EVENT_KIND_TURN_STARTED: c_int = 0;
pub const CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED: c_int = 1;
pub const CLAW_AGENT_EVENT_KIND_ITERATION_STARTED: c_int = 2;
pub const CLAW_AGENT_EVENT_KIND_REASONING_DELTA: c_int = 3;
pub const CLAW_AGENT_EVENT_KIND_REASONING_END: c_int = 4;
pub const CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA: c_int = 5;
pub const CLAW_AGENT_EVENT_KIND_OUTPUT_END: c_int = 6;
pub const CLAW_AGENT_EVENT_KIND_TOOL_RESULT: c_int = 7;
pub const CLAW_AGENT_EVENT_KIND_TOOL_CALLS_END: c_int = 8;
pub const CLAW_AGENT_EVENT_KIND_ITERATION_ENDED: c_int = 9;
pub const CLAW_AGENT_EVENT_KIND_TURN_ENDED: c_int = 10;
pub const CLAW_AGENT_EVENT_KIND_ERROR: c_int = 11;
pub const CLAW_AGENT_EVENT_KIND_CLOSED: c_int = 12;
#[cfg(feature = "cache_profile")]
pub const CLAW_AGENT_EVENT_KIND_USAGE: c_int = 13;

pub const CLAW_AGENT_EVENT_KIND_TOOL_STARTED: c_int = 14;
pub const CLAW_AGENT_EVENT_KIND_CANCELLED: c_int = 15;
pub const CLAW_AGENT_EVENT_KIND_INPUT_WITHDRAWN: c_int = 17;
pub const CLAW_AGENT_EVENT_KIND_INTERRUPTED: c_int = 16;

pub const CLAW_AGENT_TURN_ORIGIN_USER: c_int = 0;
pub const CLAW_AGENT_TURN_ORIGIN_TOOL_CALL: c_int = 1;

pub const CLAW_AGENT_INPUT_REQUEST_KIND_OPERATION_APPROVAL: c_int = 1;
pub const CLAW_AGENT_INPUT_REQUEST_KIND_PERMISSION_APPROVAL: c_int = 0;

pub const CLAW_AGENT_INPUT_APPEND: c_int = 0;
pub const CLAW_AGENT_INPUT_INTERRUPT: c_int = 1;
pub const CLAW_AGENT_INPUT_RESPOND: c_int = 2;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ClawAgentTurnStartedEvent {
    pub turn_id: u32,
    pub origin: c_int,
    pub source_turn_id: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ClawAgentInputRequestedEvent {
    pub request_id: u32,
    pub kind: c_int,
    pub tool_call: ClawAgentToolCallEvent,
    pub reason: *mut c_char,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ClawAgentIterationEvent {
    pub iteration_id: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ClawAgentTextDeltaEvent {
    pub text: *mut c_char,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ClawAgentToolCallEvent {
    pub id: *mut c_char,
    pub name: *mut c_char,
    pub arguments_json: *mut c_char,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ClawAgentToolResultEvent {
    pub call: ClawAgentToolCallEvent,
    pub ok: bool,
    pub background: bool,
    pub summary: *mut c_char,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ClawAgentTurnEndedEvent {
    pub turn_id: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ClawAgentErrorEvent {
    pub message: *mut c_char,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct ClawAgentUsageEvent {
    pub input_tokens: u64,
    pub output_tokens: u64,
    pub cache_read_tokens: u64,
    pub cache_write_tokens: u64,
}

#[repr(C)]
pub union ClawAgentEventData {
    pub turn_started: ClawAgentTurnStartedEvent,
    pub input_requested: ClawAgentInputRequestedEvent,
    pub iteration: ClawAgentIterationEvent,
    pub text_delta: ClawAgentTextDeltaEvent,
    pub tool_call: ClawAgentToolCallEvent,
    pub tool_result: ClawAgentToolResultEvent,
    pub turn_ended: ClawAgentTurnEndedEvent,
    pub error: ClawAgentErrorEvent,
    pub usage: ClawAgentUsageEvent,
    pub withdrawn_request_id: u32,
    pub reserved: u32,
}

#[repr(C)]
pub struct ClawAgentEvent {
    pub kind: c_int,
    pub data: ClawAgentEventData,
}
