#![allow(
    clippy::unwrap_used,
    clippy::indexing_slicing,
    clippy::arithmetic_side_effects
)]
use super::*;
use crate::lua_abi::*;
use claw_tool::ToolExecutionContext;
use core::ffi::{c_char, c_int, c_void, CStr};
use futures_lite::future::{block_on, poll_once};
use futures_lite::StreamExt as _;
use std::sync::{Arc, Mutex};

#[derive(Default)]
struct Native {
    state: Mutex<State>,
}
#[derive(Default)]
struct State {
    jobs: Vec<Job>,
    delayed_routes: Vec<(RouteCallback, usize)>,
    delay_route: bool,
    busy_route: bool,
    reject_submit: Option<c_int>,
    inline_complete: bool,
    cancel_completes: bool,
    cancels: usize,
    snapshots: usize,
    default_timeout_ms: u32,
    disable_tool_yield: bool,
}
struct Job {
    id: String,
    name: String,
    exclusive: String,
    code: String,
    args_json: String,
    path: String,
    session: u64,
    agent: u64,
    turn: u64,
    request: u64,
    principal: String,
    chat: String,
    status: c_int,
    result: Value,
    extra: Value,
    capture: bool,
    interactive: bool,
    approval_policy: c_int,
    callback: Option<(CompletionCallback, usize)>,
}

fn native() -> Box<Native> {
    Box::new(Native::default())
}
fn host(native: &Native) -> LuaHost {
    let ptr = (native as *const Native).cast_mut().cast();
    LuaHost::new(ptr, Some(resolve), ptr).unwrap()
}
unsafe fn owner<'a>(ptr: *mut c_void) -> &'a Native {
    unsafe { &*ptr.cast::<Native>() }
}
unsafe fn text(ptr: *const c_char) -> String {
    if ptr.is_null() {
        String::new()
    } else {
        unsafe { CStr::from_ptr(ptr) }.to_str().unwrap().to_owned()
    }
}
fn route() -> ToolRoute {
    let mut result = ToolRoute {
        channel: [0; 16],
        chat_id: [0; 96],
        correlation_id: [0; 96],
        request_id: 77,
        disable_tool_yield: false,
    };
    for (to, byte) in result.channel.iter_mut().zip(b"telegram") {
        *to = *byte as c_char;
    }
    for (to, byte) in result.chat_id.iter_mut().zip(b"chat-original") {
        *to = *byte as c_char;
    }
    result
}
unsafe extern "C" fn resolve(
    ptr: *mut c_void,
    _session: u32,
    _turn: u32,
    callback: RouteCallback,
    ctx: *mut c_void,
) -> c_int {
    let mut state = unsafe { owner(ptr) }.state.lock().unwrap();
    if state.busy_route {
        return 0x10c;
    }
    if state.delay_route {
        state.delayed_routes.push((callback, ctx as usize));
    } else {
        let mut destination = route();
        destination.disable_tool_yield = state.disable_tool_yield;
        drop(state);
        unsafe {
            callback(0, &destination, ctx);
        }
    }
    0
}
fn resolve_pending(native: &Native) {
    let callbacks = std::mem::take(&mut native.state.lock().unwrap().delayed_routes);
    for (callback, ctx) in callbacks {
        unsafe {
            callback(0, &route(), ctx as *mut c_void);
        }
    }
}
fn call(name: &str, args: &str) -> ToolInvocation {
    ToolInvocation::try_new(Some("call-1"), name, args)
        .unwrap()
        .with_host_context(ToolExecutionContext {
            session_id: 5,
            agent_id: 7,
            turn_id: 9,
        })
}
fn snapshot(job: &Job) -> Value {
    let mut value = json!({"job_id":job.id,"name":job.name,"path":job.path,"exclusive":job.exclusive,
        "correlation_id":"corr","tool_call_id":"call-1","elapsed_ms":3,"log_next_seq":"0","log_truncated":false,
        "status":match job.status {1=>"running",2=>"stopping",3=>"done",4=>"failed",5=>"timeout",_=>"stopped"},
        "value":job.result});
    if let (Some(to), Some(extra)) = (value.as_object_mut(), job.extra.as_object()) {
        to.extend(extra.clone());
    }
    value
}
fn find<'a>(
    state: &'a State,
    kind: JobSelector,
    key: &str,
    context: &ExecutionContext,
) -> Option<&'a Job> {
    state.jobs.iter().rev().find(|job| {
        job.session == context.session_id
            && job.principal == unsafe { text(context.principal) }
            && match kind {
                JobSelector::Id => job.id.eq_ignore_ascii_case(key),
                JobSelector::Name => job.name == key,
            }
    })
}
fn finish(native: &Native, id: &str, status: c_int) {
    let callback = {
        let mut state = native.state.lock().unwrap();
        let job = state.jobs.iter_mut().find(|job| job.id == id).unwrap();
        job.status = status;
        job.callback.take()
    };
    if let Some((callback, ctx)) = callback {
        unsafe {
            callback(
                CString::new(id).unwrap().as_ptr(),
                status,
                ctx as *mut c_void,
            );
        }
    }
}

#[no_mangle]
unsafe extern "C" fn claw_lua_runtime_default_timeout_ms(ptr: *mut c_void) -> u32 {
    unsafe { owner(ptr) }
        .state
        .lock()
        .unwrap()
        .default_timeout_ms
}

#[no_mangle]
unsafe extern "C" fn claw_lua_runtime_submit(
    ptr: *mut c_void,
    request: *const LuaRequest,
    context: *const ExecutionContext,
    out: *mut c_char,
) -> c_int {
    let native = unsafe { owner(ptr) };
    let mut state = native.state.lock().unwrap();
    if let Some(error) = state.reject_submit {
        return error;
    }
    let request = unsafe { &*request };
    let context = unsafe { &*context };
    let id = format!("{:016x}", state.jobs.len() + 1);
    let c_id = CString::new(id.as_str()).unwrap();
    unsafe {
        core::ptr::copy_nonoverlapping(c_id.as_ptr(), out, JOB_ID_BYTES);
    }
    state.jobs.push(Job {
        id: id.clone(),
        name: unsafe { text(request.name) },
        exclusive: unsafe { text(request.exclusive) },
        code: unsafe { text(request.code) },
        args_json: unsafe { text(request.args_json) },
        path: unsafe { text(request.path) },
        session: context.session_id,
        agent: context.agent_id,
        turn: context.turn_id,
        request: context.request_id,
        principal: unsafe { text(context.principal) },
        chat: unsafe { text(context.chat_id) },
        status: 1,
        result: json!(false),
        extra: json!({}),
        capture: request.capture_output,
        interactive: request.on_approval.is_some(),
        approval_policy: context.approval_policy,
        callback: request
            .on_complete
            .map(|cb| (cb, request.completion_ctx as usize)),
    });
    let inline = state.inline_complete;
    drop(state);
    if inline {
        finish(native, &id, 3);
    }
    0
}
#[no_mangle]
unsafe extern "C" fn claw_lua_runtime_job_state(
    ptr: *mut c_void,
    kind: JobSelector,
    key: *const c_char,
    context: *const ExecutionContext,
    out: *mut JobState,
) -> c_int {
    let state = unsafe { owner(ptr) }.state.lock().unwrap();
    let key = unsafe { text(key) };
    let ctx = unsafe { &*context };
    let Some(job) = find(&state, kind, &key, ctx) else {
        return ESP_ERR_NOT_FOUND;
    };
    let out = unsafe { &mut *out };
    out.status = job.status;
    for (to, byte) in out.job_id.iter_mut().zip(job.id.bytes()) {
        *to = byte as c_char;
    }
    0
}

#[no_mangle]
extern "C" fn claw_lua_job_status_terminal(status: c_int) -> bool {
    (JOB_DONE..=6).contains(&status)
}

#[no_mangle]
unsafe extern "C" fn claw_lua_runtime_get(
    ptr: *mut c_void,
    kind: JobSelector,
    key: *const c_char,
    context: *const ExecutionContext,
    out: *mut JobSnapshot,
) -> c_int {
    let mut state = unsafe { owner(ptr) }.state.lock().unwrap();
    state.snapshots += 1;
    let Some(job) = find(&state, kind, &unsafe { text(key) }, unsafe { &*context }) else {
        return ESP_ERR_NOT_FOUND;
    };
    write_snapshot(job, unsafe { &mut *out });
    0
}

fn write_snapshot(job: &Job, out: &mut JobSnapshot) {
    let json = CString::new(snapshot(job).to_string()).unwrap();
    out.status = job.status;
    out.length = json.as_bytes().len();
    out.json = json.into_raw();
    for (to, byte) in out.job_id.iter_mut().zip(job.id.bytes()) {
        *to = byte as c_char;
    }
}
#[no_mangle]
unsafe extern "C" fn claw_lua_runtime_list(
    ptr: *mut c_void,
    context: *const ExecutionContext,
    out: *mut *mut c_char,
) -> c_int {
    let state = unsafe { owner(ptr) }.state.lock().unwrap();
    let context = unsafe { &*context };
    let list: Vec<Value> = state
        .jobs
        .iter()
        .filter(|job| {
            job.session == context.session_id && job.principal == unsafe { text(context.principal) }
        })
        .map(snapshot)
        .collect();
    unsafe {
        *out = CString::new(json!(list).to_string()).unwrap().into_raw();
    }
    0
}
#[no_mangle]
unsafe extern "C" fn claw_lua_runtime_tail(
    _ptr: *mut c_void,
    _kind: JobSelector,
    _key: *const c_char,
    _context: *const ExecutionContext,
    since: u64,
    max: usize,
    out: *mut *mut c_char,
) -> c_int {
    unsafe {
        *out = CString::new(json!({"since":since.to_string(),"max":max}).to_string())
            .unwrap()
            .into_raw();
    }
    0
}
#[no_mangle]
unsafe extern "C" fn claw_lua_runtime_cancel(
    ptr: *mut c_void,
    kind: JobSelector,
    key: *const c_char,
    context: *const ExecutionContext,
    out_snapshot: *mut JobSnapshot,
) -> c_int {
    let native = unsafe { owner(ptr) };
    let mut state = native.state.lock().unwrap();
    let Some(job) = find(&state, kind, &unsafe { text(key) }, unsafe { &*context }) else {
        return ESP_ERR_NOT_FOUND;
    };
    let id = job.id.clone();
    let complete = state.cancel_completes;
    if !complete {
        if let Some(out) = unsafe { out_snapshot.as_mut() } {
            write_snapshot(job, out);
        }
    }
    state.cancels += 1;
    drop(state);
    if complete {
        finish(native, &id, 6);
        if let Some(out) = unsafe { out_snapshot.as_mut() } {
            let state = native.state.lock().unwrap();
            if let Some(job) = state.jobs.iter().find(|j| j.id == id) {
                write_snapshot(job, out);
            }
        }
    }
    0
}
#[no_mangle]
unsafe extern "C" fn claw_lua_runtime_snapshot_free(snapshot: *mut JobSnapshot) {
    let snapshot = unsafe { &mut *snapshot };
    if !snapshot.json.is_null() {
        drop(unsafe { CString::from_raw(snapshot.json) });
        snapshot.json = core::ptr::null_mut();
    }
}
#[no_mangle]
unsafe extern "C" fn claw_lua_runtime_buffer_free(buffer: *mut c_void) {
    if !buffer.is_null() {
        drop(unsafe { CString::from_raw(buffer.cast()) });
    }
}

fn run_detached(
    tool: LuaTool,
    invocation: ToolInvocation,
) -> (claw_tool::JoinedOutput, Option<claw_tool::ToolDetachHandle>) {
    let mut tools = claw_tool::ToolSet::empty();
    tools
        .add_group(ToolGroup::new("lua", true, [Tool::from_detached(tool)]))
        .unwrap();
    let handle = tools.begin().unwrap();
    let (mut join, detach) = claw_tool::ToolRunner::new(&handle).run(vec![invocation]);
    let joined = block_on(join.next()).unwrap();
    (joined, detach)
}

fn completed(tool: LuaTool, invocation: ToolInvocation) -> ToolOutput {
    let (joined, detach) = run_detached(tool, invocation);
    assert!(!joined.background, "unexpected background job");
    if let Some(mut detach) = detach {
        assert!(block_on(detach.next()).is_none());
    }
    joined.output
}

#[test]
fn foreground_yield_transfers_running_job_and_preserves_cancel_guard() {
    for cancel in [false, true] {
        let native = native();
        let tool = LuaTool::new(Kind::Exec, host(&native), None, 0);
        let invocation = call("lua_exec", r#"{"code":"return false","yield_time_ms":5}"#);
        let (joined, detach) = run_detached(tool, invocation);
        assert!(joined.background);
        let receipt: Value = serde_json::from_str(&joined.output.content).unwrap();
        let id = receipt["job_id"].as_str().unwrap();
        assert_eq!(receipt["accepted"], true);
        assert_eq!(receipt["status"], "running");
        assert_eq!(native.state.lock().unwrap().jobs.len(), 1);
        assert_eq!(native.state.lock().unwrap().cancels, 0);
        let mut detach = detach.unwrap();
        if cancel {
            drop(detach);
            assert_eq!(native.state.lock().unwrap().cancels, 1);
            finish(&native, id, 6);
        } else {
            finish(&native, id, 3);
            let done = block_on(detach.next()).unwrap();
            assert!(done.output().ok);
            assert_eq!(native.state.lock().unwrap().cancels, 0);
        }
    }
}

#[test]
fn zero_yield_and_timeout_clamping_wait_for_completion() {
    let native = native();
    native.state.lock().unwrap().default_timeout_ms = 20;
    let tool = LuaTool::new(Kind::Exec, host(&native), None, 20);
    let invocation = call("lua_exec", r#"{"code":"return true"}"#);
    let mut tools = claw_tool::ToolSet::empty();
    tools
        .add_group(ToolGroup::new("lua", true, [Tool::from_detached(tool)]))
        .unwrap();
    let handle = tools.begin().unwrap();
    let (mut join, mut detach) = claw_tool::ToolRunner::new(&handle).run(vec![invocation]);
    let mut next_joined = join.next();
    assert!(block_on(poll_once(&mut next_joined)).is_none());
    std::thread::sleep(Duration::from_millis(30));
    assert!(block_on(poll_once(&mut next_joined)).is_none());
    finish(&native, "0000000000000001", 3);
    let joined = block_on(next_joined).unwrap();
    assert!(!joined.background);
    assert!(joined.output.ok);
    assert!(detach.as_mut().is_none_or(|d| block_on(d.next()).is_none()));

    let explicit_zero = call("lua_exec", r#"{"code":"return true","yield_time_ms":0}"#);
    let (mut join, mut detach) = claw_tool::ToolRunner::new(&handle).run(vec![explicit_zero]);
    let mut next_joined = join.next();
    assert!(block_on(poll_once(&mut next_joined)).is_none());
    std::thread::sleep(Duration::from_millis(30));
    assert!(block_on(poll_once(&mut next_joined)).is_none());
    finish(&native, "0000000000000002", 3);
    let joined = block_on(next_joined).unwrap();
    assert!(!joined.background);
    assert!(joined.output.ok);
    assert!(detach.as_mut().is_none_or(|d| block_on(d.next()).is_none()));
}

#[test]
fn route_disable_tool_yield_overrides_explicit_yield_time() {
    let native = native();
    native.state.lock().unwrap().disable_tool_yield = true;
    let tool = LuaTool::new(Kind::Exec, host(&native), None, 5);
    let invocation = call("lua_exec", r#"{"code":"return true","yield_time_ms":5}"#);
    let mut tools = claw_tool::ToolSet::empty();
    tools
        .add_group(ToolGroup::new("lua", true, [Tool::from_detached(tool)]))
        .unwrap();
    let handle = tools.begin().unwrap();
    let (mut join, mut detach) = claw_tool::ToolRunner::new(&handle).run(vec![invocation]);
    let mut next_joined = join.next();
    assert!(block_on(poll_once(&mut next_joined)).is_none());
    std::thread::sleep(Duration::from_millis(30));
    assert!(block_on(poll_once(&mut next_joined)).is_none());
    finish(&native, "0000000000000001", 3);
    let joined = block_on(next_joined).unwrap();
    assert!(!joined.background);
    assert!(joined.output.ok);
    assert!(detach.as_mut().is_none_or(|d| block_on(d.next()).is_none()));
}

#[test]
fn wait_yield_budget_defers_while_approval_is_active() {
    let approval_active = Arc::new(AtomicBool::new(true));
    let flag = Arc::clone(&approval_active);
    let releaser = std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(80));
        flag.store(false, Ordering::Release);
    });
    let started = Instant::now();
    assert!(block_on(wait_yield_budget(10, &approval_active)));
    assert!(started.elapsed() >= Duration::from_millis(80));
    releaser.join().unwrap();
}

#[test]
fn exec_keeps_host_identity_and_result_while_other_jobs_can_progress() {
    let native = native();
    let tool = LuaTool::new(Kind::Exec, host(&native), None, 0);
    let invocation = call("lua_exec", r#"{"code":"return false"}"#);
    let mut tools = claw_tool::ToolSet::empty();
    tools
        .add_group(ToolGroup::new("lua", true, [Tool::from_detached(tool)]))
        .unwrap();
    let handle = tools.begin().unwrap();
    let (mut join, mut detach) = claw_tool::ToolRunner::new(&handle).run(vec![invocation]);
    let mut future = join.next();
    assert!(block_on(poll_once(&mut future)).is_none());
    {
        let state = native.state.lock().unwrap();
        let job = &state.jobs[0];
        assert_eq!(
            (job.session, job.agent, job.turn, job.request),
            (5, 7, 9, 77)
        );
        assert_eq!(
            (&job.code, &job.chat, &job.principal),
            (
                &"return false".to_string(),
                &"chat-original".to_string(),
                &"agent:7".to_string()
            )
        );
    }
    let jobs = LuaTool::new(Kind::Jobs, host(&native), None, 0);
    assert!(block_on(AsyncToolHandler::invoke(&jobs, &call_for_jobs()))
        .unwrap()
        .content
        .contains("running"));
    native.state.lock().unwrap().jobs[0].result = json!("中".repeat(16_384));
    finish(&native, "0000000000000001", 3);
    native.state.lock().unwrap().jobs.clear(); // Completion owns its snapshot.
    let joined = block_on(future).unwrap();
    assert!(!joined.background);
    assert!(detach.as_mut().is_none_or(|d| block_on(d.next()).is_none()));
    let result = joined.output;
    assert!(result.ok);
    assert_eq!(
        serde_json::from_str::<Value>(&result.content).unwrap()["value"]
            .as_str()
            .unwrap()
            .len(),
        49_152
    );
    assert_eq!(native.state.lock().unwrap().cancels, 0);
    let _group = lua_tool_group(host(&native), None, 10_000);
}
fn call_for_jobs() -> ToolInvocation {
    call("lua_jobs", r#"{"action":"list"}"#)
}

#[test]
fn cancellation_during_resolution_submits_nothing_and_running_drop_cancels() {
    let native = native();
    let tool = LuaTool::new(Kind::Exec, host(&native), None, 0);
    let call = call("lua_exec", r#"{"code":"return false"}"#);
    native.state.lock().unwrap().delay_route = true;
    let mut future = DetachedToolHandler::invoke(&tool, &call);
    assert!(block_on(poll_once(&mut future)).is_none());
    drop(future);
    resolve_pending(&native);
    assert!(native.state.lock().unwrap().jobs.is_empty());
    native.state.lock().unwrap().delay_route = false;
    let mut future = DetachedToolHandler::invoke(&tool, &call);
    assert!(block_on(poll_once(&mut future)).is_none());
    drop(future);
    assert_eq!(native.state.lock().unwrap().cancels, 1);
    finish(&native, "0000000000000001", 6);
}

#[test]
fn inline_completion_and_submit_rejection_have_single_owner() {
    let native = native();
    let tool = LuaTool::new(Kind::Exec, host(&native), None, 0);
    let call = call("lua_exec", r#"{"code":"return false"}"#);
    native.state.lock().unwrap().inline_complete = true;
    let result = completed(tool, call.clone());
    assert_eq!(
        serde_json::from_str::<Value>(&result.content).unwrap()["value"],
        false
    );
    let tool = LuaTool::new(Kind::Exec, host(&native), None, 0);
    native.state.lock().unwrap().reject_submit = Some(0x7e01);
    assert!(block_on(DetachedToolHandler::invoke(&tool, &call)).is_err());
    assert_eq!(native.state.lock().unwrap().jobs.len(), 1);
}

#[test]
fn data_root_is_described_and_named_when_a_path_is_rejected() {
    const ROOT: &str = "/sdcard";
    let native = native();
    let shell_tool = LuaTool::new(Kind::Shell, host(&native), Some(ROOT), 0);
    assert!(shell_tool.schema().contains(&format!("DATA root {ROOT}")));
    let exec = LuaTool::new(Kind::Exec, host(&native), Some(ROOT), 0);
    let run = LuaTool::new(Kind::Run, host(&native), Some(ROOT), 0);
    assert!(exec.schema().contains(&format!("live under {ROOT}")));
    assert!(run.schema().contains(&format!("DATA root {ROOT}")));
    for schema_json in [exec.schema(), run.schema()] {
        let schema: Value = serde_json::from_str(schema_json).unwrap();
        assert_eq!(
            schema["function"]["parameters"]["properties"]["args"]["type"],
            "object"
        );
    }
    native.state.lock().unwrap().reject_submit = Some(0x102);
    let path = call("lua_exec", r#"{"path":"/data/x.lua"}"#);
    let error = block_on(DetachedToolHandler::invoke(&exec, &path))
        .map(|_| ())
        .unwrap_err();
    assert!(error.to_string().contains(&format!("DATA root {ROOT}")));
    let code = call("lua_exec", r#"{"code":"return 1"}"#);
    let error = block_on(DetachedToolHandler::invoke(&exec, &code))
        .map(|_| ())
        .unwrap_err();
    assert!(!error.to_string().contains(ROOT));
}

#[test]
fn rejects_identity_injection_ambiguous_selectors_and_invalid_limits_before_effects() {
    let native = native();
    for (kind, name, args) in [
        (Kind::Shell, "shell", r#"{}"#),
        (Kind::Shell, "shell", r#"{"command":""}"#),
        (Kind::Shell, "shell", r#"{"command":"ls","extra":1}"#),
        (Kind::Shell, "shell", r#"{"command":"ls","timeout_ms":1.5}"#),
        (
            Kind::Shell,
            "shell",
            r#"{"command":"ls","yield_time_ms":100}"#,
        ),
        (Kind::Exec, "lua_exec", r#"{"code":"x","session_id":999}"#),
        (Kind::Exec, "lua_exec", r#"{"code":"a","code":"b"}"#),
        (
            Kind::Exec,
            "lua_exec",
            r#"{"code":"a","path":"/system/a.lua"}"#,
        ),
        (
            Kind::Exec,
            "lua_exec",
            r#"{"code":"a","max_inline_result_bytes":1024}"#,
        ),
        (Kind::Exec, "lua_exec", r#"{"code":"a","timeout_ms":1.5}"#),
        (Kind::Exec, "lua_exec", r#"{"code":"a","yield_time_ms":-1}"#),
        (
            Kind::Exec,
            "lua_exec",
            r#"{"code":"a","approve":["system.restart"]}"#,
        ),
        (Kind::Exec, "lua_exec", r#"{"code":"a","args":"{\"x\":1}"}"#),
        (Kind::Exec, "lua_exec", r#"{"code":"a","args":[1,2]}"#),
        (Kind::Exec, "lua_exec", r#"{"code":"a","args":123}"#),
        (Kind::Jobs, "lua_jobs", r#"{"action":"get"}"#),
        (Kind::Jobs, "lua_jobs", r#"{"action":"list","unknown":1}"#),
        (
            Kind::Jobs,
            "lua_jobs",
            r#"{"action":"get","name":"a","job_id":"0000000000000001"}"#,
        ),
        (
            Kind::Jobs,
            "lua_jobs",
            r#"{"action":"tail","name":"a","since_seq":"18446744073709551616"}"#,
        ),
        (
            Kind::Jobs,
            "lua_jobs",
            r#"{"action":"stop","all":true,"name":"a"}"#,
        ),
        (
            Kind::Jobs,
            "lua_jobs",
            r#"{"action":"stop","all":true,"wait_ms":10001}"#,
        ),
        (
            Kind::Jobs,
            "lua_jobs",
            r#"{"action":"stop","name":"a","exclusive":"b"}"#,
        ),
    ] {
        let tool = LuaTool::new(kind, host(&native), None, 0);
        assert!(
            match kind {
                Kind::Exec => block_on(tool.exec(&call(name, args))).is_err(),
                _ => block_on(AsyncToolHandler::invoke(&tool, &call(name, args))).is_err(),
            },
            "accepted {args}"
        );
    }
    let tool = LuaTool::new(Kind::Exec, host(&native), None, 0);
    let untrusted =
        ToolInvocation::try_new(Some("untrusted"), "lua_exec", r#"{"code":"return true"}"#)
            .unwrap();
    assert!(block_on(DetachedToolHandler::invoke(&tool, &untrusted)).is_err());
    let both_err = block_on(DetachedToolHandler::invoke(
        &tool,
        &call("lua_exec", r#"{"code":"a","path":"/system/a.lua"}"#),
    ))
    .map(|_| ())
    .unwrap_err();
    assert!(both_err.to_string().contains("not both"));
    let nested_err = block_on(DetachedToolHandler::invoke(
        &tool,
        &call(
            "lua_exec",
            r#"{"args":{"path":"/system/a.lua","args":{"x":1}}}"#,
        ),
    ))
    .map(|_| ())
    .unwrap_err();
    assert!(nested_err.to_string().contains("not nested inside args"));
    let missing_err = block_on(DetachedToolHandler::invoke(
        &tool,
        &call("lua_exec", r#"{}"#),
    ))
    .map(|_| ())
    .unwrap_err();
    assert!(missing_err
        .to_string()
        .contains("supply exactly one of code or path"));
    let string_args_err = block_on(DetachedToolHandler::invoke(
        &tool,
        &call("lua_exec", r#"{"code":"return true","args":"{\"x\":1}"}"#),
    ))
    .map(|_| ())
    .unwrap_err();
    assert!(string_args_err.to_string().contains("JSON object"));
    let run_tool = LuaTool::new(Kind::Run, host(&native), None, 0);
    let run_string_err = block_on(DetachedToolHandler::invoke(
        &run_tool,
        &call(
            "lua_run",
            r#"{"path":"/system/task.lua","args":"{\"x\":1}"}"#,
        ),
    ))
    .map(|_| ())
    .unwrap_err();
    assert!(run_string_err.to_string().contains("JSON object"));
    assert!(native.state.lock().unwrap().jobs.is_empty());
    let res = block_on(DetachedToolHandler::invoke(
        &run_tool,
        &call("lua_run", r#"{"path":"/system/task.lua","args":{"x":1}}"#),
    ));
    assert!(res.is_ok(), "unexpected lua_run error: {:?}", res.err());
    assert_eq!(native.state.lock().unwrap().jobs.len(), 1);
}

#[test]
fn shell_tool_wraps_command_and_cwd_safely_in_args_json() {
    let native = native();
    native.state.lock().unwrap().inline_complete = true;
    let shell_tool = LuaTool::new(Kind::Shell, host(&native), Some("/sdcard"), 0);
    let schema: Value = serde_json::from_str(shell_tool.schema()).unwrap();
    assert_eq!(schema["function"]["name"], "shell");
    let shell_desc = schema["function"]["description"].as_str().unwrap();
    assert!(shell_desc.contains("for/while/if"));
    assert!(shell_desc.contains("du (-sh)") && shell_desc.contains("/system"));
    assert!(schema["function"]["parameters"]["properties"]["yield_time_ms"].is_null());
    assert_eq!(
        schema["function"]["parameters"]["required"],
        json!(["command"])
    );
    let invocation = call(
        "shell",
        r#"{"command":"grep -n \"TODO\" notes.txt","cwd":"/sdcard/logs","timeout_ms":4500}"#,
    );
    let result = block_on(AsyncToolHandler::invoke(&shell_tool, &invocation)).unwrap();
    assert_eq!(
        serde_json::from_str::<Value>(&result.content).unwrap()["ok"],
        true
    );
    let state = native.state.lock().unwrap();
    assert_eq!(state.jobs.len(), 1);
    let job = &state.jobs[0];
    assert_eq!(job.code, SHELL_SCRIPT);
    assert!(job.path.is_empty());
    assert!(job.capture);
    assert!(job.interactive);
    assert_eq!(
        serde_json::from_str::<Value>(&job.args_json).unwrap(),
        json!({"command":"grep -n \"TODO\" notes.txt","cwd":"/sdcard/logs"})
    );
}

#[test]
fn detached_job_is_accepted_and_stop_uses_frozen_owned_ids() {
    let native = native();
    let tool = LuaTool::new(Kind::Run, host(&native), None, 0);
    let call = call("lua_run", r#"{"path":"/system/task.lua","name":"task"}"#);
    let detached = block_on(DetachedToolHandler::invoke(&tool, &call)).unwrap();
    assert_eq!(
        native.state.lock().unwrap().jobs[0].path,
        "/system/task.lua"
    );
    let stop = LuaTool::new(Kind::Jobs, host(&native), None, 0);
    let stop_call =
        super::tests::call("lua_jobs", r#"{"action":"stop","name":"task","wait_ms":0}"#);
    let result = block_on(AsyncToolHandler::invoke(&stop, &stop_call)).unwrap();
    assert_eq!(
        serde_json::from_str::<Value>(&result.content).unwrap()["complete"],
        false
    );
    native.state.lock().unwrap().cancel_completes = true;
    let result = block_on(AsyncToolHandler::invoke(&stop, &stop_call)).unwrap();
    assert_eq!(
        serde_json::from_str::<Value>(&result.content).unwrap()["complete"],
        true
    );
    drop(detached);
}

#[test]
fn stop_by_name_does_not_select_a_different_job_with_the_same_id() {
    let native = native();
    let run = LuaTool::new(Kind::Run, host(&native), None, 0);
    let first = block_on(DetachedToolHandler::invoke(
        &run,
        &call("lua_run", r#"{"path":"/system/a.lua","name":"first"}"#),
    ))
    .unwrap();
    let second = block_on(DetachedToolHandler::invoke(
        &run,
        &call(
            "lua_run",
            r#"{"path":"/system/b.lua","name":"0000000000000001"}"#,
        ),
    ))
    .unwrap();
    native.state.lock().unwrap().cancel_completes = true;
    let stop = LuaTool::new(Kind::Jobs, host(&native), None, 0);
    let result = block_on(AsyncToolHandler::invoke(
        &stop,
        &call("lua_jobs", r#"{"action":"stop","name":"0000000000000001"}"#),
    ))
    .unwrap();
    let data: Value = serde_json::from_str(&result.content).unwrap();
    assert_eq!(data["jobs"][0]["job_id"], "0000000000000002");
    assert_eq!(native.state.lock().unwrap().jobs[0].status, 1);
    finish(&native, "0000000000000001", 3);
    drop((first, second));
}

#[test]
fn stop_wait_yields_and_does_not_access_another_agents_jobs() {
    let native = native();
    let run = LuaTool::new(Kind::Run, host(&native), None, 0);
    let invocation = call("lua_run", r#"{"path":"/system/job.lua","name":"owned"}"#);
    let detached = block_on(DetachedToolHandler::invoke(&run, &invocation)).unwrap();
    let stop = LuaTool::new(Kind::Jobs, host(&native), None, 0);
    let other = call("lua_jobs", r#"{"action":"stop","name":"owned"}"#).with_host_context(
        ToolExecutionContext {
            session_id: 5,
            agent_id: 8,
            turn_id: 9,
        },
    );
    assert!(block_on(AsyncToolHandler::invoke(&stop, &other)).is_err());
    assert_eq!(native.state.lock().unwrap().cancels, 0);
    let invocation = call("lua_jobs", r#"{"action":"stop","all":true,"wait_ms":30}"#);
    let mut waiting = AsyncToolHandler::invoke(&stop, &invocation);
    assert!(block_on(poll_once(&mut waiting)).is_none());
    let jobs = LuaTool::new(Kind::Jobs, host(&native), None, 0);
    assert!(block_on(AsyncToolHandler::invoke(&jobs, &call_for_jobs())).is_ok());
    let result = block_on(waiting).unwrap();
    assert_eq!(native.state.lock().unwrap().snapshots, 1);
    assert_eq!(
        serde_json::from_str::<Value>(&result.content).unwrap()["complete"],
        false
    );
    finish(&native, "0000000000000001", 6);
    drop(detached);
}

#[test]
fn busy_route_admission_yields_then_retries_without_submitting_early() {
    let native = native();
    native.state.lock().unwrap().busy_route = true;
    let tool = LuaTool::new(Kind::Exec, host(&native), None, 0);
    let invocation = call("lua_exec", r#"{"code":"return false"}"#);
    let mut tools = claw_tool::ToolSet::empty();
    tools
        .add_group(ToolGroup::new("lua", true, [Tool::from_detached(tool)]))
        .unwrap();
    let handle = tools.begin().unwrap();
    let (mut join, mut detach) = claw_tool::ToolRunner::new(&handle).run(vec![invocation]);
    let mut future = join.next();
    assert!(block_on(poll_once(&mut future)).is_none());
    assert!(native.state.lock().unwrap().jobs.is_empty());
    {
        let mut state = native.state.lock().unwrap();
        state.busy_route = false;
        state.inline_complete = true;
    }
    let joined = block_on(future).unwrap();
    assert!(!joined.background);
    assert!(joined.output.ok);
    assert!(detach.as_mut().is_none_or(|d| block_on(d.next()).is_none()));
    assert_eq!(native.state.lock().unwrap().jobs.len(), 1);
}

#[test]
fn results_keep_value_output_and_error_line_but_drop_host_bookkeeping() {
    let native = native();
    native.state.lock().unwrap().inline_complete = true;
    let exec = LuaTool::new(Kind::Exec, host(&native), None, 0);
    let result = completed(exec, call("lua_exec", r#"{"code":"return false"}"#));
    assert_eq!(result.content, r#"{"ok":true,"value":false}"#);
    assert!(native.state.lock().unwrap().jobs[0].capture);
    assert!(native.state.lock().unwrap().jobs[0].interactive);
    assert_eq!(
        native.state.lock().unwrap().jobs[0].approval_policy,
        CLAW_APPROVAL_ASK
    );

    native.state.lock().unwrap().inline_complete = false;
    let run = LuaTool::new(Kind::Run, host(&native), None, 0);
    let detached = block_on(DetachedToolHandler::invoke(
        &run,
        &call("lua_run", r#"{"path":"/system/job.lua"}"#),
    ))
    .unwrap();
    let message = "/system/job.lua:2: quoted stack traceback: here\nstack traceback:\n\t[C]: in ?";
    {
        let mut state = native.state.lock().unwrap();
        let job = &mut state.jobs[1];
        assert!(job.capture);
        assert!(!job.interactive);
        assert_eq!(job.approval_policy, CLAW_APPROVAL_DENY);
        job.result = Value::Null;
        job.extra = json!({"output":"step 1\n","error":{"code":"execution_failed","message":message,
            "traceback":message,"traceback_truncated":false,"path":"/system/job.lua"}});
    }
    let jobs = LuaTool::new(Kind::Jobs, host(&native), None, 0);
    let get = call(
        "lua_jobs",
        r#"{"action":"get","job_id":"0000000000000002","max_bytes":100}"#,
    );
    let running = block_on(AsyncToolHandler::invoke(&jobs, &get)).unwrap();
    assert_eq!(
        serde_json::from_str::<Value>(&running.content).unwrap()["status"],
        "running"
    );
    finish(&native, "0000000000000002", 4);
    let result = block_on(AsyncToolHandler::invoke(&jobs, &get)).unwrap();
    assert_eq!(
        serde_json::from_str::<Value>(&result.content).unwrap(),
        json!({"ok":false,"job_id":"0000000000000002","path":"/system/job.lua","status":"failed","elapsed_ms":3,
            "error":{"code":"execution_failed","message":"/system/job.lua:2: quoted stack traceback: here",
                "traceback":"stack traceback:\n\t[C]: in ?"},"output":"step 1\n"})
    );
    // Business errors pass through even when they reuse a runtime code or a traceback text.
    for business in [
        json!({"code":"offline","message":"search unavailable"}),
        json!({"code":"timeout","message":"upstream slow","path":"/data/upstream.json"}),
        json!({"code":"execution_failed","message":message,"traceback":"stack traceback:"}),
        json!({"code":"execution_failed","message":message,"traceback":message,"path":null}),
    ] {
        native.state.lock().unwrap().jobs[1].extra = json!({"error":business});
        let result = block_on(AsyncToolHandler::invoke(&jobs, &get)).unwrap();
        assert_eq!(
            serde_json::from_str::<Value>(&result.content).unwrap()["error"],
            business
        );
    }
    drop(detached);
}
