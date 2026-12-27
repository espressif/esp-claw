//! Owned Rust values around borrowed, synchronized native services.
use crate::lua_abi::*;
use crate::lua_args::{cstring, invalid};
use claw_tool::{
    ToolCompletionFuture, ToolError, ToolExecutionContext, ToolInvocation, ToolOutput, ToolResult,
};
use core::ffi::{c_char, c_int, c_void, CStr};
use futures_channel::oneshot;
use std::ffi::CString;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

const ESP_OK: c_int = 0;
const ESP_ERR_INVALID_ARG: c_int = 0x102;
pub(crate) const ESP_ERR_NOT_FOUND: c_int = 0x105;
const ESP_ERR_NOT_FINISHED: c_int = 0x10c;

#[derive(Clone, Copy)]
pub(crate) struct LuaHost {
    runtime: *mut c_void,
    resolve: ResolveRoute,
    route_ctx: *mut c_void,
}

// Native runtime/service APIs synchronize their instances. The application keeps
// these borrowed owners alive through Agent shutdown and callback drain; Rust
// never deletes them. No model-controlled value can manufacture a LuaHost.
unsafe impl Send for LuaHost {}
unsafe impl Sync for LuaHost {}

pub(crate) struct InvocationContext {
    identity: ToolExecutionContext,
    principal: CString,
    call_id: CString,
    route: Option<ToolRoute>,
}

impl InvocationContext {
    pub(crate) fn new(call: &ToolInvocation) -> ToolResult<Self> {
        let identity = *call.host_context().ok_or_else(|| {
            ToolError::InvokeRejected("trusted tool execution context is missing".into())
        })?;
        if identity.session_id == 0 || identity.agent_id == 0 || identity.turn_id == 0 {
            return Err(ToolError::InvokeRejected("invalid host execution identity".into()).into());
        }
        Ok(Self {
            identity,
            principal: cstring(
                &format!("agent:{}", identity.agent_id),
                32,
                "host principal",
            )?,
            call_id: cstring(
                call.id().ok_or_else(|| {
                    claw_tool::ToolError::InvokeRejected("tool call id is missing".into())
                })?,
                1024,
                "tool call id",
            )?,
            route: None,
        })
    }

    pub(crate) fn disable_tool_yield(&self) -> bool {
        self.route
            .as_ref()
            .is_some_and(|route| route.disable_tool_yield)
    }

    fn ffi(&self) -> ExecutionContext {
        ExecutionContext {
            source: MODEL_SOURCE,
            approval_policy: CLAW_APPROVAL_DENY,
            session_id: u64::from(self.identity.session_id),
            agent_id: u64::from(self.identity.agent_id),
            turn_id: u64::from(self.identity.turn_id),
            request_id: self.route.as_ref().map_or(0, |route| route.request_id),
            principal: self.principal.as_ptr(),
            tool_call_id: self.call_id.as_ptr(),
            channel: self
                .route
                .as_ref()
                .map_or(core::ptr::null(), |route| route.channel.as_ptr()),
            chat_id: self
                .route
                .as_ref()
                .map_or(core::ptr::null(), |route| route.chat_id.as_ptr()),
            correlation_id: self
                .route
                .as_ref()
                .map_or(core::ptr::null(), |route| route.correlation_id.as_ptr()),
            event_lane: core::ptr::null(),
            deadline_us: 0, // Runtime sets the request deadline; children inherit it.
            event_hops: 0,
        }
    }
}

pub(crate) fn native_error(operation: &str, error: c_int) -> claw_tool::ToolInvokeError {
    ToolError::InvokeRejected(format!("{operation} failed (native error 0x{error:x})")).into()
}

type RouteSender = oneshot::Sender<Result<ToolRoute, c_int>>;
unsafe extern "C" fn route_ready(error: c_int, route: *const ToolRoute, ctx: *mut c_void) {
    let sender = unsafe { Box::from_raw(ctx.cast::<RouteSender>()) };
    let result = if error == ESP_OK {
        unsafe { route.as_ref() }.cloned().ok_or(0x103)
    } else {
        Err(error)
    };
    let _ = sender.send(result);
}

fn valid_route(route: &ToolRoute) -> bool {
    [
        &route.channel[..],
        &route.chat_id[..],
        &route.correlation_id[..],
    ]
    .into_iter()
    .all(|field| {
        let bytes: Vec<u8> = field.iter().map(|byte| *byte as u8).collect();
        CStr::from_bytes_until_nul(&bytes).is_ok_and(|text| text.to_str().is_ok())
    })
}

impl LuaHost {
    pub(crate) fn new(
        runtime: *mut c_void,
        resolve: Option<ResolveRoute>,
        route_ctx: *mut c_void,
    ) -> ToolResult<Self> {
        if runtime.is_null() || route_ctx.is_null() {
            return invalid("Lua runtime and tool route service are required");
        }
        let resolve = resolve
            .ok_or_else(|| ToolError::InvalidArguments("tool route resolver is required".into()))?;
        Ok(Self {
            runtime,
            resolve,
            route_ctx,
        })
    }

    pub(crate) async fn resolve_context(
        self,
        mut context: InvocationContext,
    ) -> ToolResult<Arc<InvocationContext>> {
        const ROUTE_TIMEOUT: Duration = Duration::from_secs(2);
        let started = Instant::now();
        let receiver = loop {
            match self.resolve_attempt(&context) {
                Ok(receiver) => break receiver,
                Err(ESP_ERR_NOT_FINISHED) if started.elapsed() < ROUTE_TIMEOUT => {
                    delay(Duration::from_millis(10), "tool route admission timer").await?;
                }
                Err(error) => return Err(native_error("resolve tool route", error)),
            }
        };
        let remaining = ROUTE_TIMEOUT.saturating_sub(started.elapsed());
        let route = futures_lite::future::or(
            async {
                receiver
                    .await
                    .map_err(|_| native_error("resolve tool route callback", 0x103))?
                    .map_err(|error| native_error("resolve tool route", error))
            },
            async {
                delay(remaining, "tool route timeout timer").await?;
                Err(native_error("resolve tool route deadline", 0x107))
            },
        )
        .await?;
        if !valid_route(&route) {
            return Err(native_error("invalid host tool route", 0x102));
        }
        context.route = Some(route);
        Ok(Arc::new(context))
    }

    fn resolve_attempt(
        self,
        context: &InvocationContext,
    ) -> Result<oneshot::Receiver<Result<ToolRoute, c_int>>, c_int> {
        let (sender, receiver) = oneshot::channel::<Result<ToolRoute, c_int>>();
        let raw = Box::into_raw(Box::new(sender));
        let error = unsafe {
            (self.resolve)(
                self.route_ctx,
                context.identity.session_id,
                context.identity.turn_id,
                route_ready,
                raw.cast(),
            )
        };
        if error != ESP_OK {
            // Rejected admission never consumes callback ownership.
            drop(unsafe { Box::from_raw(raw) });
            return Err(error);
        }
        Ok(receiver)
    }

    pub(crate) fn default_timeout_ms(self) -> u32 {
        unsafe { claw_lua_runtime_default_timeout_ms(self.runtime) }
    }

    /// `path_rule` describes the accepted script paths for a path request; the runtime rejects a path outside them
    /// as an invalid argument, and the error then says what a valid path is.
    pub(crate) fn submit(
        self,
        mut request: LuaRequest,
        context: Arc<InvocationContext>,
        path_rule: Option<&str>,
    ) -> ToolResult<(String, ToolCompletionFuture, Arc<AtomicBool>)> {
        let (sender, receiver) = oneshot::channel();
        let approval_active = Arc::new(AtomicBool::new(false));
        let completion = Box::new(JobCompletion {
            host: self,
            context: Arc::clone(&context),
            sender,
            approval_active: Arc::clone(&approval_active),
            #[cfg(target_os = "espidf")]
            operation: None,
        });
        let raw = Box::into_raw(completion);
        request.on_complete = Some(job_complete);
        request.completion_ctx = raw.cast();
        let mut id = [0; JOB_ID_BYTES];
        let mut execution = context.ffi();
        if request.on_approval.is_some() {
            execution.approval_policy = CLAW_APPROVAL_ASK;
        }
        let error =
            unsafe { claw_lua_runtime_submit(self.runtime, &request, &execution, id.as_mut_ptr()) };
        if error != ESP_OK {
            drop(unsafe { Box::from_raw(raw) });
            return Err(match path_rule {
                Some(rule) if error == ESP_ERR_INVALID_ARG => ToolError::InvalidArguments(format!(
                    "Lua job rejected (native error 0x{error:x}); path must be {rule}"
                ))
                .into(),
                _ => native_error("submit Lua job", error),
            });
        }
        // Success guarantees a bounded, NUL-terminated native-generated ID.
        let id_bytes = id.map(|byte| byte as u8);
        let id = CStr::from_bytes_until_nul(&id_bytes)
            .map_err(|_| native_error("invalid Lua job id", 0x102))?
            .to_owned();
        let id_string = id
            .to_str()
            .map_err(|_| native_error("invalid Lua job id", 0x102))?
            .to_owned();
        let guard = JobGuard {
            host: self,
            context,
            id,
            armed: true,
        };
        let future = Box::pin(async move {
            let mut guard = guard;
            let result = receiver
                .await
                .map_err(|_| native_error("Lua completion callback", 0x103))?;
            guard.armed = false;
            result
        });
        Ok((id_string, future, approval_active))
    }

    fn job_state(
        self,
        context: &InvocationContext,
        kind: JobSelector,
        key: &CStr,
    ) -> Result<JobState, c_int> {
        let mut state = JobState::default();
        let error = unsafe {
            claw_lua_runtime_job_state(self.runtime, kind, key.as_ptr(), &context.ffi(), &mut state)
        };
        if error == ESP_OK {
            Ok(state)
        } else {
            Err(error)
        }
    }

    pub(crate) fn resolve_job(
        self,
        context: &InvocationContext,
        selector: (JobSelector, CString),
    ) -> ToolResult<CString> {
        let (kind, key) = selector;
        let state = self
            .job_state(context, kind, &key)
            .map_err(|err| native_error("resolve Lua job", err))?;
        let bytes = state.job_id.map(|byte| byte as u8);
        CStr::from_bytes_until_nul(&bytes)
            .map(CStr::to_owned)
            .map_err(|_| native_error("invalid Lua job id", 0x102))
    }

    pub(crate) fn terminal(self, context: &InvocationContext, id: &CStr) -> ToolResult<bool> {
        match self.job_state(context, JobSelector::Id, id) {
            Ok(state) => Ok(unsafe { claw_lua_job_status_terminal(state.status) }),
            Err(ESP_ERR_NOT_FOUND) => Ok(true), // Retained records may expire after cleanup.
            Err(err) => Err(native_error("poll Lua job", err)),
        }
    }

    pub(crate) fn snapshot(
        self,
        kind: JobSelector,
        key: &CStr,
        context: &InvocationContext,
    ) -> ToolResult<ToolOutput> {
        self.snapshot_raw(kind, key, context)
            .map_err(|error| native_error("get Lua job", error))
    }

    pub(crate) fn snapshot_raw(
        self,
        kind: JobSelector,
        key: &CStr,
        context: &InvocationContext,
    ) -> Result<ToolOutput, c_int> {
        let mut snapshot = JobSnapshot::default();
        let error = unsafe {
            claw_lua_runtime_get(
                self.runtime,
                kind,
                key.as_ptr(),
                &context.ffi(),
                &mut snapshot,
            )
        };
        take_snapshot(error, &mut snapshot)
    }

    pub(crate) fn list(self, context: &InvocationContext) -> ToolResult<String> {
        let mut out = core::ptr::null_mut();
        let error = unsafe { claw_lua_runtime_list(self.runtime, &context.ffi(), &mut out) };
        take_buffer(error, out, "list Lua jobs")
    }

    pub(crate) fn tail(
        self,
        context: &InvocationContext,
        kind: JobSelector,
        key: &CStr,
        since: u64,
        max_bytes: usize,
    ) -> ToolResult<String> {
        let mut out = core::ptr::null_mut();
        let error = unsafe {
            claw_lua_runtime_tail(
                self.runtime,
                kind,
                key.as_ptr(),
                &context.ffi(),
                since,
                max_bytes,
                &mut out,
            )
        };
        take_buffer(error, out, "tail Lua job")
    }

    pub(crate) fn cancel(
        self,
        context: &InvocationContext,
        kind: JobSelector,
        key: &CStr,
    ) -> Result<(), c_int> {
        let error = unsafe {
            claw_lua_runtime_cancel(
                self.runtime,
                kind,
                key.as_ptr(),
                &context.ffi(),
                core::ptr::null_mut(),
            )
        };
        if error == ESP_OK {
            Ok(())
        } else {
            Err(error)
        }
    }

    pub(crate) fn cancel_with_snapshot(
        self,
        context: &InvocationContext,
        kind: JobSelector,
        key: &CStr,
    ) -> Result<ToolOutput, c_int> {
        let mut snapshot = JobSnapshot::default();
        let error = unsafe {
            claw_lua_runtime_cancel(
                self.runtime,
                kind,
                key.as_ptr(),
                &context.ffi(),
                &mut snapshot,
            )
        };
        take_snapshot(error, &mut snapshot)
    }
}

fn take_snapshot(error: c_int, snapshot: &mut JobSnapshot) -> Result<ToolOutput, c_int> {
    let result = if error != ESP_OK {
        Err(error)
    } else if snapshot.json.is_null() {
        Err(0x103)
    } else {
        let bytes =
            unsafe { core::slice::from_raw_parts(snapshot.json.cast::<u8>(), snapshot.length) };
        core::str::from_utf8(bytes)
            .map(|text| ToolOutput {
                content: text.to_owned(),
                ok: snapshot.status == JOB_DONE,
            })
            .map_err(|_| 0x102)
    };
    unsafe {
        claw_lua_runtime_snapshot_free(snapshot);
    }
    result
}

fn take_buffer(error: c_int, buffer: *mut c_char, operation: &str) -> ToolResult<String> {
    let result = if error != ESP_OK {
        Err(native_error(operation, error))
    } else if buffer.is_null() {
        Err(native_error(operation, 0x103))
    } else {
        unsafe { CStr::from_ptr(buffer) }
            .to_str()
            .map(str::to_owned)
            .map_err(|_| native_error(operation, 0x102))
    };
    unsafe {
        claw_lua_runtime_buffer_free(buffer.cast());
    }
    result
}

// Only the owning VM task polls this callback, before the terminal callback consumes the box.
// A null API withdraws a pending request on timeout or cancellation.
pub(crate) unsafe extern "C" fn approve_operation(
    api: *const c_char,
    args: *const c_char,
    ctx: *mut c_void,
) -> c_int {
    #[cfg(not(target_os = "espidf"))]
    {
        let _ = (api, args, ctx);
        ESP_ERR_INVALID_ARG
    }
    #[cfg(target_os = "espidf")]
    {
        use claw_agent::{AgentId, ToolCall, TurnId};
        let Some(job) = (unsafe { ctx.cast::<JobCompletion>().as_mut() }) else {
            return ESP_ERR_INVALID_ARG;
        };
        if api.is_null() || args.is_null() || job.sender.is_canceled() {
            job.operation = None;
            job.approval_active.store(false, Ordering::Release);
            return ESP_ERR_INVALID_ARG;
        }
        if job.operation.is_none() {
            // Mark approval active before publishing the request so foreground yield cannot end the turn early.
            job.approval_active.store(true, Ordering::Release);
            let identity = job.context.identity;
            let control = match crate::runtime::operation_control(identity.session_id) {
                Ok(control) => control,
                Err(error) => {
                    job.approval_active.store(false, Ordering::Release);
                    return error;
                }
            };
            let (Ok(name), Ok(arguments), Ok(id)) = (
                unsafe { CStr::from_ptr(api) }.to_str(),
                unsafe { CStr::from_ptr(args) }.to_str(),
                job.context.call_id.to_str(),
            ) else {
                job.approval_active.store(false, Ordering::Release);
                return ESP_ERR_INVALID_ARG;
            };
            let call = ToolCall {
                id: id.to_owned(),
                name: name.to_owned(),
                arguments_json: arguments.to_owned(),
            };
            let Ok(operation) = control.request_operation(
                AgentId::new(identity.agent_id),
                TurnId::new(identity.turn_id),
                call,
            ) else {
                job.approval_active.store(false, Ordering::Release);
                return crate::abi::ESP_ERR_INVALID_STATE;
            };
            job.operation = Some(operation);
        }
        let Some(allowed) = job
            .operation
            .as_ref()
            .and_then(claw_agent::SessionOperation::try_result)
        else {
            return ESP_ERR_NOT_FINISHED;
        };
        job.operation = None;
        job.approval_active.store(false, Ordering::Release);
        if allowed {
            ESP_OK
        } else {
            crate::abi::ESP_FAIL
        }
    }
}

struct JobCompletion {
    #[cfg(target_os = "espidf")]
    operation: Option<claw_agent::SessionOperation>,
    host: LuaHost,
    context: Arc<InvocationContext>,
    sender: oneshot::Sender<ToolResult<ToolOutput>>,
    approval_active: Arc<AtomicBool>,
}

unsafe extern "C" fn job_complete(id: *const c_char, _status: c_int, ctx: *mut c_void) {
    let completion = unsafe { Box::from_raw(ctx.cast::<JobCompletion>()) };
    completion.approval_active.store(false, Ordering::Release);
    if !completion.sender.is_canceled() {
        // Capture while the native record is pinned; future polling may happen
        // after a new job has evicted it. Always use the native allocator to free.
        let result = completion.host.snapshot(
            JobSelector::Id,
            unsafe { CStr::from_ptr(id) },
            &completion.context,
        );
        let _ = completion.sender.send(result);
    }
}

struct JobGuard {
    host: LuaHost,
    context: Arc<InvocationContext>,
    id: CString,
    armed: bool,
}
impl Drop for JobGuard {
    fn drop(&mut self) {
        if self.armed {
            let _ = self.host.cancel(&self.context, JobSelector::Id, &self.id);
        }
    }
}

// One timer object on ESP-IDF's shared timer task, no per-wait worker.
pub(crate) async fn delay(duration: Duration, operation: &str) -> ToolResult<()> {
    #[cfg(target_os = "espidf")]
    {
        claw_sys::EspIdfTimer::try_sleep(duration)
            .await
            .map_err(|error| native_error(operation, error))
    }
    #[cfg(not(target_os = "espidf"))]
    {
        let (tx, rx) = oneshot::channel();
        std::thread::spawn(move || {
            std::thread::sleep(duration);
            let _ = tx.send(());
        });
        rx.await.map_err(|_| native_error(operation, 0x103))
    }
}
