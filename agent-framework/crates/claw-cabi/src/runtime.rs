use core::ffi::{c_char, c_int, CStr};
use core::pin::Pin;
use core::ptr;
use core::task::{Context, Poll};
use std::collections::HashMap;
use std::ffi::CString;
#[cfg(not(target_os = "espidf"))]
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::str::FromStr;
use std::sync::atomic::{AtomicBool, AtomicPtr, AtomicU32, Ordering};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, RwLock, RwLockReadGuard, RwLockWriteGuard};
use std::task::Waker;
use std::time::{Duration, Instant};

use claw_agent::{
    stream::StreamPart, AgentError, AgentPersistenceConfig, AgentSystem, ApiPurpose, InputMode,
    InputRequestId, InputRequestKind, IterationEvent, Message, OpenSessionError, SessionControl,
    SessionControlError, SessionDeleteError, SessionError, SessionEvent, SessionId,
    SessionInputReceipt, SessionPersistence, SessionStream, TurnEvent, TurnOrigin,
};
use claw_api::{BackendKind, ClawApiConfig};
use claw_interface::{ClawThread, CoreAffinity, Priority};
#[cfg(feature = "rich_logging")]
use claw_log::TracingConfig;
#[cfg(feature = "prod_logging")]
use claw_log::{LevelFilter, LogOutput};
use claw_sys::{EspIdfExecutor, EspIdfFs, EspIdfHttp, EspIdfThread, EspIdfTimer};

use futures_core::Stream;

use crate::abi::{
    ClawAgentApiConfig, ClawAgentConfig, ClawAgentErrorEvent, ClawAgentEvent, ClawAgentEventData,
    ClawAgentInputRequestedEvent, ClawAgentIterationEvent, ClawAgentTextDeltaEvent,
    ClawAgentToolCallEvent, ClawAgentToolResultEvent, ClawAgentTurnEndedEvent,
    ClawAgentTurnStartedEvent, EspErr, CLAW_AGENT_API_PURPOSE_COMPACTION,
    CLAW_AGENT_API_PURPOSE_MEMORY, CLAW_AGENT_API_PURPOSE_ROOT_AGENT,
    CLAW_AGENT_API_PURPOSE_SUBAGENT, CLAW_AGENT_EVENT_KIND_CANCELLED, CLAW_AGENT_EVENT_KIND_CLOSED,
    CLAW_AGENT_EVENT_KIND_ERROR, CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED,
    CLAW_AGENT_EVENT_KIND_INTERRUPTED, CLAW_AGENT_EVENT_KIND_ITERATION_ENDED,
    CLAW_AGENT_EVENT_KIND_ITERATION_STARTED, CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA,
    CLAW_AGENT_EVENT_KIND_OUTPUT_END, CLAW_AGENT_EVENT_KIND_REASONING_DELTA,
    CLAW_AGENT_EVENT_KIND_REASONING_END, CLAW_AGENT_EVENT_KIND_TOOL_CALLS_END,
    CLAW_AGENT_EVENT_KIND_TOOL_RESULT, CLAW_AGENT_EVENT_KIND_TOOL_STARTED,
    CLAW_AGENT_EVENT_KIND_TURN_ENDED, CLAW_AGENT_EVENT_KIND_TURN_STARTED, CLAW_AGENT_INPUT_APPEND,
    CLAW_AGENT_INPUT_INTERRUPT, CLAW_AGENT_INPUT_REQUEST_KIND_PERMISSION_APPROVAL,
    CLAW_AGENT_INPUT_RESPOND, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL,
    CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, CLAW_AGENT_TURN_ORIGIN_TOOL_CALL,
    CLAW_AGENT_TURN_ORIGIN_USER, ESP_ERR_INVALID_ARG, ESP_ERR_INVALID_SIZE, ESP_ERR_INVALID_STATE,
    ESP_ERR_NOT_FINISHED, ESP_ERR_NOT_FOUND, ESP_ERR_NO_MEM, ESP_ERR_TIMEOUT, ESP_FAIL, ESP_OK,
};
#[cfg(feature = "cache_profile")]
use crate::abi::{ClawAgentUsageEvent, CLAW_AGENT_EVENT_KIND_USAGE};
use crate::lua_host::LuaHost;
use crate::lua_tools::lua_tool_group;

/// The device agent runtime. `AgentSystem` is now backend-erased and
/// `Send + Sync` (its `Orchestrator` handle owns the drive worker), so it is held
/// directly here and driven concurrently: every open session has one event
/// stream while the FFI thread only enqueues commands and drains events.
type DeviceAgent = AgentSystem<EspIdfFs, EspIdfHttp, EspIdfTimer>;

const AGENT_BOOTSTRAP_STACK_SIZE: usize = 64 * 1024;
const MAX_PENDING_INPUTS: usize = 32;
const MAX_PENDING_INPUT_BYTES: usize = 256 * 1024;
const MAX_INPUT_BYTES: usize = 64 * 1024;
static NEXT_INPUT: AtomicU32 = AtomicU32::new(1);

static RUNTIME: AtomicPtr<RuntimeController> = AtomicPtr::new(ptr::null_mut());
static RUNTIME_LOCK: RwLock<()> = RwLock::new(());

#[derive(Default)]
struct PendingInputs {
    entries: HashMap<u64, (SessionInputReceipt, usize)>,
    bytes: usize,
}

struct RuntimeController {
    /// Constructed by `init` and retained across `stop`/`start`. Only `deinit`
    /// drops it and joins the orchestrator's drive worker.
    agent: Arc<DeviceAgent>,
    /// `start`/`stop` own this lifecycle bit; initialization is represented by
    /// the existence of `RuntimeController` itself.
    started: bool,
    /// Open sessions keyed by numeric session id.
    sessions: Mutex<HashMap<u32, Arc<OpenSession>>>,
    /// Pending asynchronous input receipts tracked under an independent mutex.
    inputs: Mutex<PendingInputs>,
    /// Tracks active blocking RPC leases so `deinit` joins the orchestrator synchronously.
    in_flight: Arc<(Mutex<usize>, Condvar)>,
}

struct AgentLease {
    agent: Option<Arc<DeviceAgent>>,
    in_flight: Arc<(Mutex<usize>, Condvar)>,
}

impl core::ops::Deref for AgentLease {
    type Target = DeviceAgent;

    fn deref(&self) -> &Self::Target {
        self.agent.as_deref().expect("agent lease active")
    }
}

impl Drop for AgentLease {
    fn drop(&mut self) {
        // Release the Arc before notifying deinit so deinit always drops the last reference.
        drop(self.agent.take());
        let mut count = self.in_flight.0.lock().unwrap_or_else(|e| e.into_inner());
        *count -= 1;
        if *count == 0 {
            self.in_flight.1.notify_all();
        }
    }
}

// Preview bounds for tool result summaries emitted to native observers.
const TOOL_RESULT_PREVIEW_BYTES: usize = 192;

/// One open session connection. The stream is drained incrementally — one
/// [`SessionEvent`] per `receive` — while commands use the cloneable control half.
struct OpenSession {
    stream: Mutex<SessionStream>,
    control: SessionControl,
    terminal: AtomicBool,
}

#[no_mangle]
/// Initialize the C agent runtime.
///
/// # Safety
/// `config` must point to valid UTF-8 C strings for this call.
pub unsafe extern "C" fn claw_agent_init(config: *const ClawAgentConfig) -> EspErr {
    ffi_result(|| init(config))
}

#[no_mangle]
/// Link or replace an LLM API configuration for one runtime purpose.
///
/// # Safety
/// `config` must point to valid UTF-8 C strings for this call.
pub unsafe extern "C" fn claw_agent_link_api(
    config: *const ClawAgentApiConfig,
    purpose: c_int,
    is_default: bool,
) -> EspErr {
    ffi_result(|| link_api(config, purpose, is_default))
}

#[no_mangle]
pub extern "C" fn claw_agent_start() -> EspErr {
    ffi_result(start)
}

#[no_mangle]
pub extern "C" fn claw_agent_stop() -> EspErr {
    ffi_result(stop)
}

#[no_mangle]
pub extern "C" fn claw_agent_deinit() -> EspErr {
    ffi_result(deinit)
}

#[no_mangle]
/// Nonblockingly read the number of currently active child subagents.
///
/// Writes `0` when the runtime is uninitialized or stopped.
///
/// # Safety
/// `out_count` must be non-NULL and writable for one `usize`.
pub unsafe extern "C" fn claw_agent_try_get_active_subagents(out_count: *mut usize) -> EspErr {
    if out_count.is_null() {
        return ESP_ERR_INVALID_ARG;
    }
    let Ok(guard) = RUNTIME_LOCK.try_read() else {
        return ESP_ERR_NOT_FINISHED;
    };
    let count = match runtime_ref(&guard) {
        Ok(runtime) if runtime.started => runtime.agent.active_subagents(),
        _ => 0,
    };
    unsafe {
        *out_count = count;
    }
    ESP_OK
}

#[no_mangle]
/// Submit one inbound message to an explicit numeric session.
///
/// # Safety
/// `input` must point to valid UTF-8 C strings for this call.
pub unsafe extern "C" fn claw_agent_session_submit(session_id: u32, text: *const c_char) -> EspErr {
    ffi_result(|| submit_session(session_id, text))
}

#[no_mangle]
/// Enqueue an append, interrupt-then-append, or response according to `mode`.
/// # Safety
/// text is a valid UTF-8 C string and out_operation is writable for one u64.
pub unsafe extern "C" fn claw_agent_session_input_begin(
    session_id: u32,
    mode: c_int,
    request_id: u32,
    text: *const c_char,
    out_operation: *mut u64,
) -> EspErr {
    ffi_result(|| {
        let out = unsafe { out_operation.as_mut() }.ok_or(CabiError::InvalidArgument)?;
        *out = 0;
        let input_mode = match (mode, request_id) {
            (CLAW_AGENT_INPUT_APPEND, 0) => InputMode::Append,
            (CLAW_AGENT_INPUT_INTERRUPT, 0) => InputMode::Interrupt,
            (CLAW_AGENT_INPUT_RESPOND, id) if id != 0 => {
                InputMode::Respond(InputRequestId::new(id))
            }
            _ => return Err(CabiError::InvalidArgument),
        };
        if session_id == 0 || text.is_null() {
            return Err(CabiError::InvalidArgument);
        }
        let text = unsafe { CStr::from_ptr(text) }
            .to_str()
            .map_err(|_| CabiError::InvalidArgument)?;
        if text.len() > MAX_INPUT_BYTES {
            return Err(CabiError::InvalidSize);
        }
        let guard = RUNTIME_LOCK.try_read().map_err(|_| CabiError::Pending)?;
        let runtime = runtime_ref(&guard)?;
        running_agent(runtime)?;
        // Clone the session handle before locking inputs to avoid nesting sessions inside inputs.
        let session = runtime
            .sessions
            .try_lock()
            .map_err(|_| CabiError::Pending)?
            .get(&session_id)
            .cloned()
            .ok_or(CabiError::NotFound)?;
        let mut inputs = runtime.inputs.try_lock().map_err(|_| CabiError::Pending)?;
        if inputs.entries.len() >= MAX_PENDING_INPUTS
            || text.len() > MAX_PENDING_INPUT_BYTES.saturating_sub(inputs.bytes)
        {
            return Err(CabiError::InputCapacity);
        }
        let operation = NEXT_INPUT
            .fetch_update(Ordering::AcqRel, Ordering::Acquire, |value| {
                value.checked_add(1)
            })
            .map_err(|_| CabiError::InputCapacity)?;
        let receipt = session
            .control
            .try_input(Message::text(text), input_mode)
            .map_err(session_control_error)?;
        inputs.bytes = inputs.bytes.saturating_add(text.len());
        inputs
            .entries
            .insert(u64::from(operation), (receipt, text.len()));
        *out = u64::from(operation);
        Ok(())
    })
}

#[no_mangle]
/// Pending returns NOT_FINISHED. ESP_OK consumes the operation and writes its outcome.
/// # Safety
/// out_result is writable for one EspErr.
pub unsafe extern "C" fn claw_agent_session_input_poll(
    operation: u64,
    out_result: *mut EspErr,
) -> EspErr {
    ffi_result(|| {
        let out = unsafe { out_result.as_mut() }.ok_or(CabiError::InvalidArgument)?;
        let guard = RUNTIME_LOCK.try_read().map_err(|_| CabiError::Pending)?;
        let runtime = runtime_ref(&guard)?;
        let mut inputs = runtime.inputs.try_lock().map_err(|_| CabiError::Pending)?;
        let (receipt, bytes) = inputs.entries.get(&operation).ok_or(CabiError::NotFound)?;
        let result = receipt.try_result().ok_or(CabiError::Pending)?;
        *out = result.map_or_else(|error| session_control_error(error).esp_err(), |()| ESP_OK);
        inputs.bytes = inputs.bytes.saturating_sub(*bytes);
        inputs.entries.remove(&operation);
        Ok(())
    })
}

#[no_mangle]
/// Request cancellation before actor acceptance; continue polling to terminal.
pub extern "C" fn claw_agent_session_input_cancel(operation: u64) -> EspErr {
    ffi_result(|| {
        let guard = RUNTIME_LOCK.try_read().map_err(|_| CabiError::Pending)?;
        let runtime = runtime_ref(&guard)?;
        let inputs = runtime.inputs.try_lock().map_err(|_| CabiError::Pending)?;
        inputs
            .entries
            .get(&operation)
            .ok_or(CabiError::NotFound)?
            .0
            .cancel();
        Ok(())
    })
}

#[no_mangle]
/// Respond to an input request inside the open session's current turn.
///
/// # Safety
/// `text` must point to a valid UTF-8 C string for this call.
pub unsafe extern "C" fn claw_agent_session_respond(
    session_id: u32,
    request_id: u32,
    text: *const c_char,
) -> EspErr {
    ffi_result(|| respond_session(session_id, request_id, text))
}

#[no_mangle]
/// Open a numeric session's event stream.
pub extern "C" fn claw_agent_session_open(session_id: u32) -> EspErr {
    ffi_result(|| session_open(session_id))
}

#[no_mangle]
/// Create a new numeric session with caller-selected persistence.
///
/// # Safety
/// `out_session_id` must point to writable memory for one u32.
pub unsafe extern "C" fn claw_agent_session_create(
    persistence: c_int,
    out_session_id: *mut u32,
) -> EspErr {
    ffi_result(|| session_create(persistence, out_session_id))
}

#[no_mangle]
/// List live numeric sessions.
///
/// # Safety
/// `out_count` must point to writable memory for one usize. `out_session_ids`
/// must be writable for `capacity` u32 values unless `capacity` is zero.
pub unsafe extern "C" fn claw_agent_session_list(
    out_session_ids: *mut u32,
    capacity: usize,
    out_count: *mut usize,
) -> EspErr {
    ffi_result(|| session_list(out_session_ids, capacity, out_count))
}

#[no_mangle]
/// Close a numeric session stream.
pub extern "C" fn claw_agent_session_close(session_id: u32) -> EspErr {
    ffi_result(|| session_close(session_id))
}

#[no_mangle]
/// Delete a numeric session id.
pub extern "C" fn claw_agent_session_delete(session_id: u32) -> EspErr {
    ffi_result(|| session_delete(session_id))
}

#[no_mangle]
/// Receive the next event from an open session (one event per call).
///
/// # Safety
/// `out_event` must point to writable memory for one event.
pub unsafe extern "C" fn claw_agent_session_receive(
    session_id: u32,
    out_event: *mut ClawAgentEvent,
    timeout_ms: u32,
) -> EspErr {
    ffi_result(|| receive(session_id, out_event, timeout_ms))
}

#[no_mangle]
/// Request graceful interruption of the active foreground turn.
pub extern "C" fn claw_agent_session_interrupt(session_id: u32) -> EspErr {
    ffi_result(|| session_interrupt(session_id))
}

#[no_mangle]
/// Request hard cancellation of foreground and background session work.
pub extern "C" fn claw_agent_session_cancel(session_id: u32) -> EspErr {
    ffi_result(|| session_cancel(session_id))
}

#[no_mangle]
/// Release strings owned by an event returned from `claw_agent_session_receive`.
///
/// # Safety
/// `event` must be null or an event returned by `claw_agent_session_receive`.
pub unsafe extern "C" fn claw_agent_event_free(event: *mut ClawAgentEvent) {
    free_event(event);
}

fn init(config: *const ClawAgentConfig) -> Result<(), CabiError> {
    #[cfg(feature = "prod_logging")]
    let _ = claw_log::init_logger(LevelFilter::Info, LogOutput::Stderr);
    #[cfg(feature = "rich_logging")]
    let _ = claw_log::init_tracing(
        TracingConfig::default()
            .with_context_group_keys("run", ["system", "session", "turn", "agent", "iteration"]),
    );

    let config = unsafe { config.as_ref() }.ok_or(CabiError::InvalidArgument)?;
    let api = parse_initial_api_config(
        config.api_key,
        config.backend_type,
        config.model,
        config.base_url,
    )?;
    let persistence_dir = required_string(config.persistence_dir)?;
    // Skill roots are scanned in priority order: writable DATA skills first, then
    // read-only firmware skills. Both are optional; a missing/blank root is simply
    // skipped so the agent still starts (with fewer skills).
    let mut skill_roots = Vec::new();
    for root in [
        optional_string(config.skills_root_dir)?,
        optional_string(config.system_skills_root_dir)?,
    ]
    .into_iter()
    .flatten()
    {
        if !root.trim().is_empty() {
            skill_roots.push(root);
        }
    }
    let persistence = AgentPersistenceConfig {
        persistence_root: persistence_dir,
        writable_skill_root: optional_string(config.skills_root_dir)?
            .filter(|s| !s.trim().is_empty()),
        skill_roots,
    };
    let data_root = optional_string(config.data_root_dir)?.filter(|s| !s.trim().is_empty());

    let _guard = write_runtime();
    if !RUNTIME.load(Ordering::Acquire).is_null() {
        return Err(CabiError::InvalidState);
    }

    let lua_host = LuaHost::new(
        config.lua_runtime,
        config.resolve_tool_route,
        config.tool_route_ctx,
    )?;

    // Agent construction registers the fixed Lua tool group and can
    // checkpoint deep serde/filesystem state. Keep it off ESP-IDF's small
    // caller task stack, but complete it as part of `init`, not `start`.
    let agent = bootstrap_agent(
        api,
        persistence,
        lua_host,
        data_root,
        config.lua_exec_yield_ms,
    )?;
    let runtime = Box::new(RuntimeController {
        agent: Arc::new(agent),
        started: false,
        sessions: Mutex::new(HashMap::new()),
        inputs: Mutex::new(PendingInputs::default()),
        in_flight: Arc::new((Mutex::new(0), Condvar::new())),
    });
    RUNTIME.store(Box::into_raw(runtime), Ordering::Release);
    Ok(())
}

fn link_api(
    config: *const ClawAgentApiConfig,
    purpose: c_int,
    is_default: bool,
) -> Result<(), CabiError> {
    let config = unsafe { config.as_ref() }.ok_or(CabiError::InvalidArgument)?;
    let mut api = ClawApiConfig::new(
        BackendKind::from_str(&required_string(config.backend_type)?)
            .map_err(|_| CabiError::InvalidArgument)?,
        optional_string(config.api_key)?.unwrap_or_default(),
        required_string(config.model)?,
        required_string(config.base_url)?,
    );
    api.auth = match optional_string(config.auth_type)?.as_deref().unwrap_or("") {
        "" => claw_api::ApiAuth::Backend,
        "bearer" => claw_api::ApiAuth::Bearer,
        "api-key" => claw_api::ApiAuth::ApiKey,
        "none" => claw_api::ApiAuth::None,
        _ => return Err(CabiError::InvalidArgument),
    };
    api.max_tokens_field = optional_string(config.max_tokens_field)?;
    api.reasoning_effort = optional_string(config.reasoning_effort)?;
    if config.timeout_ms > 0 {
        api.timeout_ms = config.timeout_ms;
    }
    if config.max_tokens > 0 {
        api.max_tokens = config.max_tokens;
    }
    if config.image_max_bytes > 0 {
        api.image_max_bytes = config.image_max_bytes;
    }
    api.image_remote_url_only = config.image_remote_url_only;
    api.trace_header = config.trace_header;
    api.validate().map_err(|_| CabiError::InvalidArgument)?;
    let purpose = parse_api_purpose(purpose)?;

    let mut guard = write_runtime();
    let runtime = runtime_mut(&mut guard)?;
    runtime
        .agent
        .link_api(api, purpose, is_default)
        .map_err(link_api_error)
}

fn start() -> Result<(), CabiError> {
    let mut guard = write_runtime();
    let runtime = runtime_mut(&mut guard)?;
    if runtime.started {
        return Ok(());
    }
    runtime.agent.start_all()?;
    runtime.started = true;
    Ok(())
}

// One-shot slot avoiding std::sync::mpmc::CachePadded (align(64)), which triggers an LLVM Xtensa stack bug.
struct BootstrapSender<T> {
    slot: Arc<(Mutex<Option<Option<T>>>, Condvar)>,
    sent: bool,
}

impl<T> BootstrapSender<T> {
    fn send(mut self, value: T) {
        let mut guard = self.slot.0.lock().unwrap_or_else(|e| e.into_inner());
        *guard = Some(Some(value));
        self.sent = true;
        self.slot.1.notify_one();
    }
}

impl<T> Drop for BootstrapSender<T> {
    fn drop(&mut self) {
        if !self.sent {
            let mut guard = self.slot.0.lock().unwrap_or_else(|e| e.into_inner());
            if guard.is_none() {
                *guard = Some(None);
                self.slot.1.notify_one();
            }
        }
    }
}

fn bootstrap_agent(
    api: Option<ClawApiConfig>,
    persistence: AgentPersistenceConfig,
    lua_host: LuaHost,
    data_root: Option<String>,
    lua_exec_yield_ms: u32,
) -> Result<DeviceAgent, CabiError> {
    let slot = Arc::new((Mutex::new(None), Condvar::new()));
    let result_tx = BootstrapSender {
        slot: Arc::clone(&slot),
        sent: false,
    };
    let worker = EspIdfThread::spawn_worker(
        "claw_bootstrap",
        AGENT_BOOTSTRAP_STACK_SIZE,
        Priority::Normal,
        CoreAffinity::Any,
        move || {
            let result = build_agent(
                api,
                persistence,
                lua_host,
                data_root.as_deref(),
                lua_exec_yield_ms,
            );
            result_tx.send(result);
        },
    )
    .map_err(CabiError::BootstrapSpawn)?;

    let result = {
        let mut guard = slot.0.lock().unwrap_or_else(|e| e.into_inner());
        while guard.is_none() {
            guard = slot.1.wait(guard).unwrap_or_else(|e| e.into_inner());
        }
        guard.take().flatten()
    };
    worker.join();
    result.ok_or(CabiError::BootstrapExited)?
}

fn build_agent(
    api: Option<ClawApiConfig>,
    persistence: AgentPersistenceConfig,
    lua_host: LuaHost,
    data_root: Option<&str>,
    lua_exec_yield_ms: u32,
) -> Result<DeviceAgent, CabiError> {
    let tool_groups = [lua_tool_group(lua_host, data_root, lua_exec_yield_ms)];
    let agent = DeviceAgent::with_tool_groups::<EspIdfThread, EspIdfExecutor>(
        EspIdfFs,
        persistence,
        tool_groups,
    )?;
    if let Some(api) = api {
        agent.link_api(api, ApiPurpose::RootAgent, true)?;
    }
    Ok(agent)
}

fn stop() -> Result<(), CabiError> {
    let mut guard = write_runtime();
    let runtime = runtime_mut(&mut guard)?;
    if !runtime.started {
        return Ok(());
    }
    runtime.agent.stop_all()?;
    runtime.started = false;
    Ok(())
}

fn deinit() -> Result<(), CabiError> {
    let ptr = {
        let _guard = write_runtime();
        RUNTIME.swap(ptr::null_mut(), Ordering::AcqRel)
    };
    if ptr.is_null() {
        return Ok(());
    }

    let runtime = unsafe { Box::from_raw(ptr) };
    let stop_result = if runtime.started {
        runtime.agent.stop_all().map_err(CabiError::from)
    } else {
        Ok(())
    };
    {
        let mut count = runtime
            .in_flight
            .0
            .lock()
            .unwrap_or_else(|e| e.into_inner());
        while *count > 0 {
            count = runtime
                .in_flight
                .1
                .wait(count)
                .unwrap_or_else(|e| e.into_inner());
        }
    }
    drop(runtime);
    stop_result
}

fn submit_session(session_id: u32, text: *const c_char) -> Result<(), CabiError> {
    if session_id == 0 {
        return Err(CabiError::InvalidArgument);
    }
    let text = required_string(text)?;
    let session = {
        let guard = read_runtime();
        let runtime = runtime_ref(&guard)?;
        running_agent(runtime)?;
        get_open_session_locked(runtime, session_id)?.ok_or(CabiError::NotFound)?
    };
    futures_lite::future::block_on(session.control.append(Message::text(text)))
        .map_err(session_control_error)
}

fn respond_session(session_id: u32, request_id: u32, text: *const c_char) -> Result<(), CabiError> {
    if session_id == 0 || request_id == 0 {
        return Err(CabiError::InvalidArgument);
    }
    let text = required_string(text)?;
    let session = {
        let guard = read_runtime();
        let runtime = runtime_ref(&guard)?;
        running_agent(runtime)?;
        get_open_session_locked(runtime, session_id)?.ok_or(CabiError::NotFound)?
    };
    futures_lite::future::block_on(
        session
            .control
            .respond(InputRequestId::new(request_id), Message::text(text)),
    )
    .map_err(session_control_error)
}

fn session_open(session_id: u32) -> Result<(), CabiError> {
    if session_id == 0 {
        return Err(CabiError::InvalidArgument);
    }
    let agent = {
        let guard = read_runtime();
        let runtime = runtime_ref(&guard)?;
        if open_sessions(runtime).contains_key(&session_id) {
            return Err(CabiError::InvalidState);
        }
        acquire_agent(runtime)?
    };
    let (control, stream) = agent
        .open_session(SessionId::new(session_id))
        .map_err(open_session_error)?;
    let guard = read_runtime();
    let runtime = match runtime_ref(&guard) {
        Ok(runtime) if runtime.started => runtime,
        _ => {
            drop(guard);
            let _ = futures_lite::future::block_on(control.close());
            return Err(CabiError::InvalidState);
        }
    };
    let mut sessions = open_sessions(runtime);
    if sessions.contains_key(&session_id) {
        drop(sessions);
        drop(guard);
        let _ = futures_lite::future::block_on(control.close());
        return Err(CabiError::InvalidState);
    }
    sessions.insert(
        session_id,
        Arc::new(OpenSession {
            stream: Mutex::new(stream),
            control,
            terminal: AtomicBool::new(false),
        }),
    );
    Ok(())
}

fn session_create(persistence: c_int, out_session_id: *mut u32) -> Result<(), CabiError> {
    let persistence = parse_session_persistence(persistence)?;
    let out_session_id = unsafe { out_session_id.as_mut() }.ok_or(CabiError::InvalidArgument)?;
    let agent = {
        let guard = read_runtime();
        acquire_agent(runtime_ref(&guard)?)?
    };
    *out_session_id = agent.new_session(persistence).map_err(CabiError::Agent)?.0;
    Ok(())
}

fn session_list(
    out_session_ids: *mut u32,
    capacity: usize,
    out_count: *mut usize,
) -> Result<(), CabiError> {
    let out_count = unsafe { out_count.as_mut() }.ok_or(CabiError::InvalidArgument)?;
    if capacity > 0 && out_session_ids.is_null() {
        return Err(CabiError::InvalidArgument);
    }

    let agent = {
        let guard = read_runtime();
        acquire_agent(runtime_ref(&guard)?)?
    };
    let sessions = agent.list_sessions();
    *out_count = sessions.len();
    if capacity < sessions.len() {
        return Err(CabiError::InvalidSize);
    }
    if capacity == 0 {
        return Ok(());
    }

    let out_session_ids = unsafe { core::slice::from_raw_parts_mut(out_session_ids, capacity) };
    for (slot, session) in out_session_ids.iter_mut().zip(sessions) {
        *slot = session.0;
    }
    Ok(())
}

fn history_page(
    session_id: u32,
    before: usize,
    limit: usize,
    size: usize,
) -> Result<CString, CabiError> {
    if session_id == 0 || size == 0 || !(1..=crate::history::MAX_MESSAGES).contains(&limit) {
        return Err(CabiError::InvalidArgument);
    }
    // Lease the Arc and drop the read guard before blocking on the runtime worker to avoid R-W-R deadlocks.
    let agent = {
        let guard = read_runtime();
        acquire_agent(runtime_ref(&guard)?)?
    };
    let history = agent
        .session_history(SessionId::new(session_id))
        .map_err(|err| match err {
            claw_agent::SessionHistoryError::SessionNotFound(_) => CabiError::NotFound,
            claw_agent::SessionHistoryError::Ephemeral(_) => CabiError::InvalidArgument,
            claw_agent::SessionHistoryError::WorkerStopped => CabiError::InvalidState,
            other => CabiError::History(other),
        })?;
    crate::history::render(&history.messages, history.active, before, limit, size).map_err(|err| {
        match err {
            crate::history::RenderError::OutOfMemory => CabiError::OutOfMemory,
            crate::history::RenderError::ExceedsBudget => CabiError::InvalidSize,
        }
    })
}

/// Read a single bounded page. Release the returned JSON with `claw_agent_history_free`.
///
/// # Safety
/// `out_json` must be writable for one pointer.
#[no_mangle]
pub unsafe extern "C" fn claw_agent_session_read_history(
    session_id: u32,
    before: usize,
    limit: usize,
    max_size: usize,
    out_json: *mut *mut c_char,
) -> EspErr {
    ffi_result(|| {
        let out = unsafe { out_json.as_mut() }.ok_or(CabiError::InvalidArgument)?;
        *out = ptr::null_mut();
        *out = history_page(session_id, before, limit, max_size)?.into_raw();
        Ok(())
    })
}

/// # Safety
/// Pass NULL or a still-owned, unmodified page from `claw_agent_session_read_history`.
#[no_mangle]
pub unsafe extern "C" fn claw_agent_history_free(page: *mut c_char) {
    if !page.is_null() {
        drop(unsafe { CString::from_raw(page) });
    }
}

fn session_close(session_id: u32) -> Result<(), CabiError> {
    if session_id == 0 {
        return Err(CabiError::InvalidArgument);
    }
    let session = get_open_session(session_id)?.ok_or(CabiError::NotFound)?;
    futures_lite::future::block_on(session.control.close()).map_err(session_control_error)
}

fn session_delete(session_id: u32) -> Result<(), CabiError> {
    if session_id == 0 {
        return Err(CabiError::InvalidArgument);
    }
    let agent = {
        let guard = read_runtime();
        acquire_agent(runtime_ref(&guard)?)?
    };
    agent
        .delete_session(SessionId::new(session_id))
        .map_err(session_delete_error)
}

fn receive(
    session_id: u32,
    out_event: *mut ClawAgentEvent,
    timeout_ms: u32,
) -> Result<(), CabiError> {
    if session_id == 0 {
        return Err(CabiError::InvalidArgument);
    }
    let out_event = unsafe { out_event.as_mut() }.ok_or(CabiError::InvalidArgument)?;

    let Some(session) = get_open_session(session_id)? else {
        return Err(CabiError::NotFound);
    };
    if session.terminal.load(Ordering::Acquire) {
        return Err(CabiError::Timeout);
    }

    let next = {
        let mut stream = session
            .stream
            .lock()
            .unwrap_or_else(|poison| poison.into_inner());
        if session.terminal.load(Ordering::Acquire) {
            return Err(CabiError::Timeout);
        }
        if timeout_ms == 0 {
            next_ready(&mut stream)
        } else {
            next_within(&mut stream, timeout_ms)
        }
    };

    match next {
        Some(Ok(event)) => {
            let terminal = matches!(&event, SessionEvent::Closed(_));
            write_event(out_event, event)?;
            if terminal {
                session.terminal.store(true, Ordering::Release);
                remove_open_session(session_id, &session);
            }
            Ok(())
        }
        Some(Err(error)) => {
            write_debug_error_event(out_event, &error)?;
            session.terminal.store(true, Ordering::Release);
            remove_open_session(session_id, &session);
            Ok(())
        }
        None => Err(CabiError::Timeout),
    }
}

fn session_interrupt(session_id: u32) -> Result<(), CabiError> {
    if session_id == 0 {
        return Err(CabiError::InvalidArgument);
    }
    let session = get_open_session(session_id)?.ok_or(CabiError::NotFound)?;
    if session.terminal.load(Ordering::Acquire) {
        return Err(CabiError::NotFound);
    }
    futures_lite::future::block_on(session.control.interrupt()).map_err(|_| CabiError::InvalidState)
}

fn session_cancel(session_id: u32) -> Result<(), CabiError> {
    if session_id == 0 {
        return Err(CabiError::InvalidArgument);
    }
    let session = get_open_session(session_id)?.ok_or(CabiError::NotFound)?;
    if session.terminal.load(Ordering::Acquire) {
        return Err(CabiError::NotFound);
    }
    futures_lite::future::block_on(session.control.cancel()).map_err(|_| CabiError::InvalidState)
}

type SessionStreamItem = Result<SessionEvent, SessionError>;

/// Pull the next event already buffered on the stream without blocking.
/// Returns `None` when nothing is ready yet. An unexpected stream end is
/// surfaced as the terminal [`SessionError::RuntimeStopped`].
fn next_ready(stream: &mut SessionStream) -> Option<SessionStreamItem> {
    let mut context = Context::from_waker(Waker::noop());
    match Pin::new(stream).poll_next(&mut context) {
        Poll::Ready(Some(event)) => Some(event),
        Poll::Ready(None) => Some(Err(SessionError::RuntimeStopped)),
        Poll::Pending => None,
    }
}

/// Pull the next event, waiting up to `timeout_ms`. Returns `None` on timeout
/// (the stream is retained for a later `receive`). An unexpected stream end is
/// surfaced as the terminal [`SessionError::RuntimeStopped`].
fn next_within(stream: &mut SessionStream, timeout_ms: u32) -> Option<SessionStreamItem> {
    const POLL_INTERVAL: Duration = Duration::from_millis(20);

    let timeout = Duration::from_millis(u64::from(timeout_ms));
    let started = Instant::now();
    loop {
        if let Some(event) = next_ready(stream) {
            return Some(event);
        }

        let elapsed = started.elapsed();
        if elapsed >= timeout {
            return None;
        }

        // This FFI entrypoint runs on one C event-pump task per open Session.
        // Polling with a no-op waker avoids repeatedly racing and cancelling a
        // `stream.next()` future against an ESP timer. It also keeps short-lived
        // block_on/timer wake state out of async-channel's retained listener
        // across FFI calls. Sleeping here blocks only this Session's C pump
        // task; the Rust Session executor and other Agents continue.
        std::thread::sleep(POLL_INTERVAL.min(timeout - elapsed));
    }
}

pub(crate) fn operation_control(session_id: u32) -> Result<SessionControl, EspErr> {
    let guard = RUNTIME_LOCK.try_read().map_err(|_| ESP_ERR_NOT_FINISHED)?;
    let runtime = runtime_ref(&guard).map_err(|_| ESP_ERR_INVALID_STATE)?;
    running_agent(runtime).map_err(|_| ESP_ERR_INVALID_STATE)?;
    let sessions = runtime
        .sessions
        .try_lock()
        .map_err(|_| ESP_ERR_NOT_FINISHED)?;
    sessions
        .get(&session_id)
        .map(|session| session.control.clone())
        .ok_or(ESP_ERR_NOT_FOUND)
}

fn get_open_session(session_id: u32) -> Result<Option<Arc<OpenSession>>, CabiError> {
    let guard = read_runtime();
    let runtime = runtime_ref(&guard)?;
    running_agent(runtime)?;
    get_open_session_locked(runtime, session_id)
}

fn get_open_session_locked(
    runtime: &RuntimeController,
    session_id: u32,
) -> Result<Option<Arc<OpenSession>>, CabiError> {
    Ok(open_sessions(runtime).get(&session_id).cloned())
}

fn remove_open_session(session_id: u32, session: &Arc<OpenSession>) {
    let guard = read_runtime();
    if let Ok(runtime) = runtime_ref(&guard) {
        let mut sessions = open_sessions(runtime);
        if sessions
            .get(&session_id)
            .is_some_and(|stored| Arc::ptr_eq(stored, session))
        {
            sessions.remove(&session_id);
        }
    }
}

fn open_sessions(runtime: &RuntimeController) -> MutexGuard<'_, HashMap<u32, Arc<OpenSession>>> {
    runtime
        .sessions
        .lock()
        .unwrap_or_else(|poison| poison.into_inner())
}

fn runtime_ref<'a>(
    _guard: &'a RwLockReadGuard<'_, ()>,
) -> Result<&'a RuntimeController, CabiError> {
    let ptr = RUNTIME.load(Ordering::Acquire);
    if ptr.is_null() {
        return Err(CabiError::InvalidState);
    }
    Ok(unsafe { &*ptr })
}

fn runtime_mut<'a>(
    _guard: &'a mut RwLockWriteGuard<'_, ()>,
) -> Result<&'a mut RuntimeController, CabiError> {
    let ptr = RUNTIME.load(Ordering::Acquire);
    if ptr.is_null() {
        return Err(CabiError::InvalidState);
    }
    Ok(unsafe { &mut *ptr })
}

fn running_agent(runtime: &RuntimeController) -> Result<&Arc<DeviceAgent>, CabiError> {
    if !runtime.started {
        return Err(CabiError::InvalidState);
    }
    Ok(&runtime.agent)
}

fn acquire_agent(runtime: &RuntimeController) -> Result<AgentLease, CabiError> {
    let agent = Arc::clone(running_agent(runtime)?);
    let mut count = runtime
        .in_flight
        .0
        .lock()
        .unwrap_or_else(|e| e.into_inner());
    *count += 1;
    Ok(AgentLease {
        agent: Some(agent),
        in_flight: Arc::clone(&runtime.in_flight),
    })
}

/// Marshal one [`SessionEvent`] into its corresponding tagged C payload.
fn write_event(out_event: &mut ClawAgentEvent, event: SessionEvent) -> Result<(), CabiError> {
    let event = match event {
        SessionEvent::Turn(event) => write_turn_event(event)?,
        SessionEvent::Error(error) => debug_error_event(&error)?,
        SessionEvent::Closed(_) => empty_event(CLAW_AGENT_EVENT_KIND_CLOSED),
    };
    *out_event = event;
    Ok(())
}

fn write_turn_event(event: TurnEvent) -> Result<ClawAgentEvent, CabiError> {
    match event {
        TurnEvent::Started { turn, origin } => {
            let (origin, source_turn_id) = match origin {
                TurnOrigin::User => (CLAW_AGENT_TURN_ORIGIN_USER, 0),
                TurnOrigin::ToolCall { source_turn, .. } => (
                    CLAW_AGENT_TURN_ORIGIN_TOOL_CALL,
                    source_turn.map_or(0, |turn| turn.0),
                ),
            };
            Ok(ClawAgentEvent {
                kind: CLAW_AGENT_EVENT_KIND_TURN_STARTED,
                data: ClawAgentEventData {
                    turn_started: ClawAgentTurnStartedEvent {
                        turn_id: turn.0,
                        origin,
                        source_turn_id,
                    },
                },
            })
        }
        TurnEvent::InputWithdrawn { request } => Ok(ClawAgentEvent {
            kind: crate::abi::CLAW_AGENT_EVENT_KIND_INPUT_WITHDRAWN,
            data: ClawAgentEventData {
                withdrawn_request_id: request.0,
            },
        }),
        TurnEvent::InputRequested { request, kind } => {
            let (kind, tool_call, reason) = match kind {
                InputRequestKind::PermissionApproval { tool_call, reason } => (CLAW_AGENT_INPUT_REQUEST_KIND_PERMISSION_APPROVAL, tool_call, reason),
                InputRequestKind::OperationApproval { tool_call } => (crate::abi::CLAW_AGENT_INPUT_REQUEST_KIND_OPERATION_APPROVAL, tool_call,
                    format!("Reply exactly allow {} to permit this operation once. Any other reply denies it.", request.0)),
            };
            let tool_call = tool_call_event(&tool_call)?;
            let reason = cstring(&reason)?;
            Ok(ClawAgentEvent {
                kind: CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED,
                data: ClawAgentEventData {
                    input_requested: ClawAgentInputRequestedEvent {
                        request_id: request.0,
                        kind,
                        tool_call,
                        reason: reason.into_raw(),
                    },
                },
            })
        }
        TurnEvent::Iteration(event) => write_iteration_event(event),
        TurnEvent::EffectOutput(StreamPart::Delta(text)) => {
            text_event(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, &text)
        }
        TurnEvent::EffectOutput(StreamPart::End) => {
            Ok(empty_event(CLAW_AGENT_EVENT_KIND_OUTPUT_END))
        }
        TurnEvent::Error(error) => debug_error_event(&error),
        TurnEvent::Cancelled => Ok(empty_event(CLAW_AGENT_EVENT_KIND_CANCELLED)),
        TurnEvent::Interrupted => Ok(empty_event(CLAW_AGENT_EVENT_KIND_INTERRUPTED)),
        TurnEvent::Ended { turn } => Ok(ClawAgentEvent {
            kind: CLAW_AGENT_EVENT_KIND_TURN_ENDED,
            data: ClawAgentEventData {
                turn_ended: ClawAgentTurnEndedEvent { turn_id: turn.0 },
            },
        }),
    }
}

fn write_iteration_event(event: IterationEvent) -> Result<ClawAgentEvent, CabiError> {
    match event {
        IterationEvent::Started { iteration } => Ok(ClawAgentEvent {
            kind: CLAW_AGENT_EVENT_KIND_ITERATION_STARTED,
            data: ClawAgentEventData {
                iteration: ClawAgentIterationEvent {
                    iteration_id: iteration.0,
                },
            },
        }),
        IterationEvent::Reasoning(StreamPart::Delta(text)) => {
            text_event(CLAW_AGENT_EVENT_KIND_REASONING_DELTA, &text)
        }
        IterationEvent::Reasoning(StreamPart::End) => {
            Ok(empty_event(CLAW_AGENT_EVENT_KIND_REASONING_END))
        }
        IterationEvent::Output(StreamPart::Delta(text)) => {
            text_event(CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA, &text)
        }
        IterationEvent::Output(StreamPart::End) => {
            Ok(empty_event(CLAW_AGENT_EVENT_KIND_OUTPUT_END))
        }
        IterationEvent::ToolStarted(call) => Ok(ClawAgentEvent {
            kind: CLAW_AGENT_EVENT_KIND_TOOL_STARTED,
            data: ClawAgentEventData {
                tool_call: tool_call_event(&call)?,
            },
        }),
        IterationEvent::ToolResult(StreamPart::Delta(result)) => Ok(ClawAgentEvent {
            kind: CLAW_AGENT_EVENT_KIND_TOOL_RESULT,
            data: ClawAgentEventData {
                tool_result: ClawAgentToolResultEvent {
                    call: tool_call_event(&result.call)?,
                    ok: result.output.ok,
                    background: result.background,
                    summary: tool_result_preview(&result.output.content)?,
                },
            },
        }),
        IterationEvent::ToolResult(StreamPart::End) => {
            Ok(empty_event(CLAW_AGENT_EVENT_KIND_TOOL_CALLS_END))
        }
        #[cfg(feature = "cache_profile")]
        IterationEvent::Usage { usage } => Ok(ClawAgentEvent {
            kind: CLAW_AGENT_EVENT_KIND_USAGE,
            data: ClawAgentEventData {
                usage: ClawAgentUsageEvent {
                    input_tokens: usage.input_tokens.unwrap_or(u64::MAX),
                    output_tokens: usage.output_tokens.unwrap_or(u64::MAX),
                    cache_read_tokens: usage.cache_read_tokens.unwrap_or(u64::MAX),
                    cache_write_tokens: usage.cache_write_tokens.unwrap_or(u64::MAX),
                },
            },
        }),
        IterationEvent::Ended => Ok(empty_event(CLAW_AGENT_EVENT_KIND_ITERATION_ENDED)),
    }
}

fn text_event(kind: c_int, text: &str) -> Result<ClawAgentEvent, CabiError> {
    Ok(ClawAgentEvent {
        kind,
        data: ClawAgentEventData {
            text_delta: ClawAgentTextDeltaEvent {
                text: cstring(text)?.into_raw(),
            },
        },
    })
}

fn tool_result_preview(text: &str) -> Result<*mut c_char, CabiError> {
    // Bound before allocation, and again after escaping embedded NULs.
    let sanitized = preview_prefix(text)?.replace('\0', "\\0");
    cstring(preview_prefix(&sanitized)?).map(CString::into_raw)
}

fn preview_prefix(text: &str) -> Result<&str, CabiError> {
    let mut end = text.len().min(TOOL_RESULT_PREVIEW_BYTES);
    while !text.is_char_boundary(end) {
        end = end.saturating_sub(1);
    }
    text.get(..end).ok_or(CabiError::InvalidArgument)
}

fn tool_call_event(call: &claw_agent::ToolCall) -> Result<ClawAgentToolCallEvent, CabiError> {
    let id = cstring(&call.id)?;
    let name = cstring(&call.name)?;
    let arguments_json = cstring(&call.arguments_json)?;
    Ok(ClawAgentToolCallEvent {
        id: id.into_raw(),
        name: name.into_raw(),
        arguments_json: arguments_json.into_raw(),
    })
}

fn error_event(message: &str) -> Result<ClawAgentEvent, CabiError> {
    Ok(ClawAgentEvent {
        kind: CLAW_AGENT_EVENT_KIND_ERROR,
        data: ClawAgentEventData {
            error: ClawAgentErrorEvent {
                message: cstring(message)?.into_raw(),
            },
        },
    })
}

fn debug_error_event(error: &impl core::fmt::Debug) -> Result<ClawAgentEvent, CabiError> {
    error_event(&format!("{error:?}"))
}

fn write_debug_error_event(
    out_event: &mut ClawAgentEvent,
    error: &impl core::fmt::Debug,
) -> Result<(), CabiError> {
    *out_event = debug_error_event(error)?;
    Ok(())
}

fn free_event(event: *mut ClawAgentEvent) {
    let Some(event) = (unsafe { event.as_mut() }) else {
        return;
    };
    match event.kind {
        CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED => {
            let input = unsafe { event.data.input_requested };
            free_cstring(input.tool_call.id);
            free_cstring(input.tool_call.name);
            free_cstring(input.tool_call.arguments_json);
            free_cstring(input.reason);
        }
        CLAW_AGENT_EVENT_KIND_REASONING_DELTA | CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA => {
            free_cstring(unsafe { event.data.text_delta.text });
        }
        CLAW_AGENT_EVENT_KIND_TOOL_STARTED => {
            let call = unsafe { event.data.tool_call };
            free_cstring(call.id);
            free_cstring(call.name);
            free_cstring(call.arguments_json);
        }
        CLAW_AGENT_EVENT_KIND_TOOL_RESULT => {
            let result = unsafe { event.data.tool_result };
            free_cstring(result.call.id);
            free_cstring(result.call.name);
            free_cstring(result.call.arguments_json);
            free_cstring(result.summary);
        }
        CLAW_AGENT_EVENT_KIND_ERROR => {
            free_cstring(unsafe { event.data.error.message });
        }
        _ => {}
    }
    *event = empty_event(CLAW_AGENT_EVENT_KIND_CLOSED);
}

fn empty_event(kind: c_int) -> ClawAgentEvent {
    ClawAgentEvent {
        kind,
        data: ClawAgentEventData { reserved: 0 },
    }
}

fn cstring(value: &str) -> Result<CString, CabiError> {
    let sanitized = value.replace('\0', "\\0");
    CString::new(sanitized).map_err(|_| CabiError::InvalidArgument)
}

fn free_cstring(value: *mut c_char) {
    if value.is_null() {
        return;
    }
    let _ = unsafe { CString::from_raw(value) };
}

fn parse_api_config(
    api_key: *const c_char,
    backend_type: *const c_char,
    model: *const c_char,
    base_url: *const c_char,
) -> Result<ClawApiConfig, CabiError> {
    let backend_type = required_string(backend_type)?;
    let backend = BackendKind::from_str(&backend_type).map_err(|_| CabiError::InvalidArgument)?;
    let config = ClawApiConfig::new(
        backend,
        required_string(api_key)?,
        required_string(model)?,
        required_string(base_url)?,
    );
    config.validate().map_err(|_| CabiError::InvalidArgument)?;
    Ok(config)
}

fn parse_initial_api_config(
    api_key: *const c_char,
    backend_type: *const c_char,
    model: *const c_char,
    base_url: *const c_char,
) -> Result<Option<ClawApiConfig>, CabiError> {
    let fields = [
        optional_string(api_key)?,
        optional_string(backend_type)?,
        optional_string(model)?,
        optional_string(base_url)?,
    ];
    let configured = fields
        .iter()
        .filter(|field| {
            field
                .as_deref()
                .is_some_and(|value| !value.trim().is_empty())
        })
        .count();
    if configured == 0 {
        return Ok(None);
    }
    if configured != fields.len() {
        return Err(CabiError::InvalidArgument);
    }
    parse_api_config(api_key, backend_type, model, base_url).map(Some)
}

fn parse_api_purpose(purpose: c_int) -> Result<ApiPurpose, CabiError> {
    match purpose {
        CLAW_AGENT_API_PURPOSE_ROOT_AGENT => Ok(ApiPurpose::RootAgent),
        CLAW_AGENT_API_PURPOSE_SUBAGENT => Ok(ApiPurpose::SubAgent),
        CLAW_AGENT_API_PURPOSE_MEMORY => Ok(ApiPurpose::Memory),
        CLAW_AGENT_API_PURPOSE_COMPACTION => Ok(ApiPurpose::Compaction),
        _ => Err(CabiError::InvalidArgument),
    }
}

fn parse_session_persistence(persistence: c_int) -> Result<SessionPersistence, CabiError> {
    match persistence {
        CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT => Ok(SessionPersistence::Persistent),
        CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL => Ok(SessionPersistence::Ephemeral),
        _ => Err(CabiError::InvalidArgument),
    }
}

fn required_string(ptr: *const c_char) -> Result<String, CabiError> {
    optional_string(ptr)?.ok_or(CabiError::InvalidArgument)
}

fn optional_string(ptr: *const c_char) -> Result<Option<String>, CabiError> {
    if ptr.is_null() {
        return Ok(None);
    }
    let text = unsafe { CStr::from_ptr(ptr) }
        .to_str()
        .map_err(|_| CabiError::InvalidArgument)?;
    Ok(Some(text.to_owned()))
}

fn open_session_error(error: AgentError) -> CabiError {
    match error {
        AgentError::OpenSession(OpenSessionError::SessionNotFound(_)) => CabiError::NotFound,
        AgentError::OpenSession(OpenSessionError::AlreadyOpen(_)) => CabiError::InvalidState,
        AgentError::OpenSession(OpenSessionError::WorkerStopped) => CabiError::InvalidState,
        other => CabiError::Agent(other),
    }
}

fn link_api_error(error: AgentError) -> CabiError {
    match error {
        AgentError::LlmConfig(_) => CabiError::InvalidArgument,
        other => CabiError::Agent(other),
    }
}

fn session_control_error(error: SessionControlError) -> CabiError {
    match error {
        SessionControlError::SessionClosed(_) => CabiError::NotFound,
        SessionControlError::InputCapacity => CabiError::InputCapacity,
        SessionControlError::NotAwaitingInput(_)
        | SessionControlError::InputRequestMismatch { .. }
        | SessionControlError::WorkerStopped
        | SessionControlError::InputCancelled => CabiError::InvalidState,
    }
}

fn session_delete_error(error: SessionDeleteError) -> CabiError {
    match error {
        SessionDeleteError::SessionNotFound(_) => CabiError::NotFound,
        SessionDeleteError::AlreadyDeleting(_)
        | SessionDeleteError::WorkerStopped
        | SessionDeleteError::Agent(_)
        | SessionDeleteError::Persistence(_)
        | SessionDeleteError::InvalidInstanceId(_) => CabiError::InvalidState,
    }
}

fn read_runtime() -> RwLockReadGuard<'static, ()> {
    RUNTIME_LOCK
        .read()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}

fn write_runtime() -> RwLockWriteGuard<'static, ()> {
    RUNTIME_LOCK
        .write()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}

#[cfg(not(target_os = "espidf"))]
fn ffi_result(op: impl FnOnce() -> Result<(), CabiError>) -> EspErr {
    match catch_unwind(AssertUnwindSafe(op)) {
        Ok(Ok(())) => ESP_OK,
        Ok(Err(error)) => {
            let esp_err = error.esp_err();
            if error.should_log() {
                tracing::error!(target: "claw_cabi", error = %error, "C ABI call failed");
                log::error!(target: "claw_cabi", "C ABI call failed: {error}");
            }
            esp_err
        }
        Err(_) => {
            tracing::error!(target: "claw_cabi", "C ABI call panicked");
            log::error!(target: "claw_cabi", "C ABI call panicked");
            ESP_FAIL
        }
    }
}

#[cfg(target_os = "espidf")]
fn ffi_result(op: impl FnOnce() -> Result<(), CabiError>) -> EspErr {
    match op() {
        Ok(()) => ESP_OK,
        Err(error) => {
            let esp_err = error.esp_err();
            if error.should_log() {
                tracing::error!(target: "claw_cabi", error = %error, "C ABI call failed");
                log::error!(target: "claw_cabi", "C ABI call failed: {error}");
            }
            esp_err
        }
    }
}

#[derive(Debug, thiserror::Error)]
enum CabiError {
    #[error("input capacity exhausted")]
    InputCapacity,
    #[error("out of memory")]
    OutOfMemory,
    #[error("operation pending or runtime busy")]
    Pending,
    #[error("invalid argument")]
    InvalidArgument,
    #[error("invalid state")]
    InvalidState,
    #[error("invalid size")]
    InvalidSize,
    #[error("not found")]
    NotFound,
    #[error("timeout")]
    Timeout,
    #[error(transparent)]
    History(#[from] claw_agent::SessionHistoryError),
    #[error("failed to spawn agent bootstrap worker: {0}")]
    BootstrapSpawn(#[source] std::io::Error),
    #[error("agent bootstrap worker exited before returning a result")]
    BootstrapExited,
    #[error(transparent)]
    Agent(#[from] AgentError),
    #[error(transparent)]
    Tool(#[from] claw_tool::ToolInvokeError),
}

impl CabiError {
    fn should_log(&self) -> bool {
        matches!(
            self,
            Self::BootstrapSpawn(_)
                | Self::BootstrapExited
                | Self::Agent(_)
                | Self::Tool(_)
                | Self::History(_)
        )
    }

    fn esp_err(&self) -> EspErr {
        match self {
            Self::InputCapacity | Self::OutOfMemory => ESP_ERR_NO_MEM,
            Self::Pending => ESP_ERR_NOT_FINISHED,
            Self::InvalidArgument => ESP_ERR_INVALID_ARG,
            Self::InvalidState => ESP_ERR_INVALID_STATE,
            Self::InvalidSize => ESP_ERR_INVALID_SIZE,
            Self::NotFound => ESP_ERR_NOT_FOUND,
            Self::Timeout => ESP_ERR_TIMEOUT,
            Self::BootstrapSpawn(_)
            | Self::BootstrapExited
            | Self::Agent(_)
            | Self::Tool(_)
            | Self::History(_) => ESP_FAIL,
        }
    }
}

/// Clone under the runtime lifecycle lock; no borrowed runtime pointer escapes.
pub(crate) fn skill_registry() -> Result<Arc<dyn claw_skill::SkillRegistry>, EspErr> {
    let guard = read_runtime();
    runtime_ref(&guard)
        .map(|runtime| runtime.agent.skill_registry())
        .map_err(|e| e.esp_err())
}
