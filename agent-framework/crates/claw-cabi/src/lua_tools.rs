//! The firmware's fixed Lua tool surface; business APIs are loaded with require.
use crate::lua_abi::{JobSelector, LuaRequest};
use crate::lua_args::*;
use crate::lua_host::{delay, native_error, InvocationContext, LuaHost, ESP_ERR_NOT_FOUND};
use crate::lua_result::{compact_job, compact_list, compact_output, View};
use claw_tool::{
    Action, AsyncToolHandler, DetachedTool, DetachedToolFuture, DetachedToolHandler, RetryCount,
    RiskClass, Tool, ToolFuture, ToolGroup, ToolInvocation, ToolOutput, ToolResult, ToolSpec,
};
use serde_json::{json, value::RawValue, Value};
use std::ffi::CString;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

const STOP_POLL_MS: u64 = 10;
const APPROVAL_POLL_MS: u64 = 50;
const DEFAULT_TAIL_BYTES: usize = 4096;
const SHELL_SCRIPT: &str =
    "return require(\"sh\").run(args.command, args.cwd and {cwd = args.cwd} or nil)";

#[derive(Clone, Copy)]
enum Kind {
    Shell,
    Exec,
    Run,
    Jobs,
}

/// `data_root` is the writable DATA root that users call the data directory; when known, the tool descriptions
/// and path rejections name it so the model need not guess.
/// `default_yield_ms` sets the foreground wait budget for `lua_exec` before yielding a running job ID;
/// `0` disables automatic background yield.
pub(crate) fn lua_tool_group(
    host: LuaHost,
    data_root: Option<&str>,
    default_yield_ms: u32,
) -> ToolGroup {
    ToolGroup::new(
        "lua",
        true,
        [
            Tool::from_async(LuaTool::new(Kind::Shell, host, data_root, 0)),
            Tool::from_detached(LuaTool::new(Kind::Exec, host, data_root, default_yield_ms)),
            Tool::from_detached(LuaTool::new(Kind::Run, host, data_root, 0)),
            Tool::from_async(LuaTool::new(Kind::Jobs, host, data_root, 0)),
        ],
    )
}

struct LuaTool {
    kind: Kind,
    host: LuaHost,
    schema: String,
    path_rule: String,
    default_yield_ms: u32,
}

impl LuaTool {
    fn new(kind: Kind, host: LuaHost, data_root: Option<&str>, default_yield_ms: u32) -> Self {
        let path_rule = match data_root {
            Some(root) => {
                format!("an absolute Lua file under the DATA root {root} or under SYSTEM")
            }
            None => "an absolute DATA or SYSTEM Lua file".to_owned(),
        };
        let path_description = format!("Must be {path_rule}; at most 255 UTF-8 bytes.");
        let shell_root = data_root.map_or_else(
            || "the DATA root".to_owned(),
            |root| format!("the DATA root {root}"),
        );
        let shell_description = format!(
            "Run a POSIX-like shell command line (pipes, &&, ||, redirections, globs) on the device and wait for its text output. Prefer shell for listing/searching files, reading logs, HTTP GET/POST via curl/wget, and system inspection instead of writing Lua scripts. Accessible roots are {shell_root} (default cwd) and /system; '/' is outside scope. No shell loops (for/while/if) or $var expansion; pass globs directly to ls/head/cat/grep or use lua_exec for loops. Built-in commands: ls (-alhR), cat, head, tail, wc, grep (-E/-i/-n/-r/-A/-B/-C), sed (-n/-i/-E), find, sort, uniq, cut, hexdump, mkdir, rm, touch, cp, mv, df, du (-sh), pwd, cd, date, uptime, free, tasks/ps/top, uname, reboot (pauses for user confirmation), ping, dns, ifinfo, nc, curl, wget, help; pass COMMAND --help for usage. For Lua scripting, sh.edit(path, old, new), or device hardware/service APIs, use lua_exec."
        );
        let exec_description = format!("Run Lua code or a file. On a running receipt, tell the user work continues; the result arrives automatically, so wait for it before dependent actions without resubmitting or polling. Prefer shell for command-line file, text, curl or system inspection; use lua_exec for Lua logic, require(\"sh\").edit(path, old, new) targeted edits, and native device modules. Returns the script's return value and its printed output (print, io.write, warn; head and tail kept when long). Return data tables directly as the value; print only progress or diagnostics. For file I/O use io.open/os.remove/os.rename and require(\"storage\").listdir/mkdir/stat/remove_tree. Module calls report failures as nil, err rather than throwing: return fn(...) or capture local val, err = fn(...) instead of two-value pcall(fn), which drops err. Activate builtin_lua_modules or a matching skill before guessing unfamiliar module APIs. Large values come back as a result_ref file. Use lua_run for loops, UIs or long work. Only lua_exec (and shell reboot) can pause for user confirmation of a critical operation.{}",
            data_root.map_or(String::new(), |root| format!(" User files, the data directory, live under {root}.")));
        let cwd_description = format!(
            "Optional starting directory under DATA ({}); at most 255 UTF-8 bytes.",
            data_root.unwrap_or("DATA root")
        );
        let (name, description, properties, required) = match kind {
            Kind::Shell => ("shell", shell_description.as_str(), json!({
                "command":{"type":"string","description":"Shell command line to run (max 64 KiB)."},
                "cwd":{"type":"string","description":cwd_description},
                "timeout_ms":{"type":"integer","minimum":0,"maximum":u32::MAX,"description":"Omit for host default; 0 runs until cancelled."}
            }), json!(["command"])),
            Kind::Exec => ("lua_exec", exec_description.as_str(), json!({
                "code":{"type":"string","description":"Lua source; supply exactly one of code or path (max 64 KiB)."},
                "path":{"type":"string","description":path_description},
                "args":{"type":"object","description":"JSON object passed as Lua global table args (script input only; pass code/path/timeout_ms at top level, not inside args, and pass an object rather than a JSON string); at most 64 KiB."},
                "timeout_ms":{"type":"integer","minimum":0,"maximum":u32::MAX,"description":"Omit for host default; 0 runs until cancelled."},
                "yield_time_ms":{"type":"integer","minimum":0,"maximum":u32::MAX,"description":"Foreground wait before returning a running job_id. Omit for device default; 0 waits for completion."}
            }), json!([])),
            Kind::Run => ("lua_run", "Start a Lua file in the background and return its job_id at once; the result, with printed output, arrives later as this call's completion. Replacing a running named/exclusive job requests cancellation and returns busy until cleanup finishes.", json!({
                "path":{"type":"string","description":path_description},
                "args":{"type":"object","description":"JSON object passed as Lua global table args (script input only; pass code/path/timeout_ms at top level, not inside args, and pass an object rather than a JSON string); at most 64 KiB."},
                "timeout_ms":{"type":"integer","minimum":0,"maximum":u32::MAX},
                "name":{"type":"string","maxLength":31},
                "exclusive":{"type":"string","maxLength":31},
                "replace":{"type":"boolean"}
            }), json!(["path"])),
            Kind::Jobs => ("lua_jobs", "Manage background Lua jobs. list: owned jobs. get: status, or result when finished. tail: newest log bytes; since_seq is a decimal string. stop: cancel, optionally waiting up to wait_ms for cleanup; a nonterminal status is a receipt, not completed cancellation. get/tail/stop take exactly one of job_id or name; stop may use all=true instead, optionally filtered by exclusive.", json!({
                "action":{"type":"string","enum":["list","get","tail","stop"]},
                "job_id":{"type":"string","pattern":"^[0-9a-fA-F]{16}$"},
                "name":{"type":"string","maxLength":31},
                "since_seq":{"type":"string","pattern":"^[0-9]+$","description":"tail only"},
                "max_bytes":{"type":"integer","minimum":1,"maximum":16384,"description":"tail only"},
                "all":{"type":"boolean","description":"stop only"},
                "exclusive":{"type":"string","maxLength":31,"description":"stop with all=true only"},
                "wait_ms":{"type":"integer","minimum":0,"maximum":10000,"description":"stop only"}
            }), json!(["action"])),
        };
        let schema = json!({"type":"function","function":{"name":name,"description":description,
            "parameters":{"type":"object","properties":properties,"required":required,"additionalProperties":false}}}).to_string();
        Self {
            kind,
            host,
            schema,
            path_rule,
            default_yield_ms,
        }
    }

    async fn shell(&self, call: &ToolInvocation) -> ToolResult<ToolOutput> {
        let context = InvocationContext::new(call)?;
        let args: ShellArgs = parse(call.arguments_json())?;
        let _command = cstring(&args.command, MAX_SCRIPT_BYTES, "command")?;
        if let Some(cwd) = args.cwd.as_deref() {
            let _ = cstring(cwd, 255, "cwd")?;
        }
        let mut payload = serde_json::Map::with_capacity(2);
        payload.insert("command".into(), Value::String(args.command));
        if let Some(cwd) = args.cwd {
            payload.insert("cwd".into(), Value::String(cwd));
        }
        let payload_json = Value::Object(payload).to_string();
        let input = cstring(&payload_json, MAX_SCRIPT_BYTES, "args")?;
        let script = CString::new(SHELL_SCRIPT).map_err(|_| native_error("shell script", 0x103))?;
        let context = self.host.resolve_context(context).await?;
        let request = LuaRequest {
            on_approval: Some(crate::lua_host::approve_operation),
            code: script.as_ptr(),
            args_json: input.as_ptr(),
            timeout_ms: args.timeout_ms.unwrap_or(0),
            timeout_set: args.timeout_ms.is_some(),
            capture_output: true,
            ..LuaRequest::default()
        };
        let (_, completion, _) = self.host.submit(request, context, None)?;
        compact_output(completion.await?, View::Exec)
    }

    async fn exec(&self, call: &ToolInvocation) -> ToolResult<DetachedTool> {
        let context = InvocationContext::new(call)?;
        let args: ExecArgs = parse(call.arguments_json())?;
        match (args.code.as_ref(), args.path.as_ref()) {
            (Some(_), Some(_)) => return invalid("supply either code or path, not both"),
            (None, None) => {
                // Surface the common mistake where code/path are nested inside args instead of top level.
                if let Some(raw) = args.args.as_deref() {
                    if let Ok(Value::Object(map)) = serde_json::from_str::<Value>(raw.get()) {
                        if map.contains_key("code") || map.contains_key("path") {
                            return invalid("code/path must be top-level lua_exec parameters, not nested inside args");
                        }
                    }
                }
                return invalid("supply exactly one of code or path");
            }
            _ => {}
        }
        let code = args
            .code
            .as_deref()
            .map(|s| cstring(s, MAX_SCRIPT_BYTES, "code"))
            .transpose()?;
        let path = args
            .path
            .as_deref()
            .map(|s| cstring(s, 255, "path"))
            .transpose()?;
        let input = args_json(args.args)?;
        let context = self.host.resolve_context(context).await?;
        let request = LuaRequest {
            on_approval: Some(crate::lua_host::approve_operation),
            code: pointer(&code),
            path: pointer(&path),
            args_json: pointer(&input),
            timeout_ms: args.timeout_ms.unwrap_or(0),
            timeout_set: args.timeout_ms.is_some(),
            capture_output: true,
            ..LuaRequest::default()
        };
        let path_rule = path.is_some().then_some(self.path_rule.as_str());
        let requested_wait = args.yield_time_ms.unwrap_or(self.default_yield_ms);
        let effective_timeout = args
            .timeout_ms
            .unwrap_or_else(|| self.host.default_timeout_ms());
        let wait_ms = if context.disable_tool_yield()
            || (effective_timeout > 0 && requested_wait >= effective_timeout)
        {
            0
        } else {
            requested_wait
        };
        let (id, completion, approval_active) = self.host.submit(request, context, path_rule)?;
        let mut completion: claw_tool::ToolCompletionFuture =
            Box::pin(async move { compact_output(completion.await?, View::Exec) });
        if wait_ms == 0 {
            return completion.await.map(DetachedTool::completed);
        }
        enum RaceOutcome {
            Completed(ToolResult<ToolOutput>),
            Yield,
            Wait,
        }
        // Borrow completion during the race so dropping the timer does not cancel the job.
        let outcome = futures_lite::future::or(
            async { RaceOutcome::Completed(completion.as_mut().await) },
            async {
                if wait_yield_budget(wait_ms, &approval_active).await {
                    RaceOutcome::Yield
                } else {
                    // Timer failures fall back to waiting instead of cancelling the live job.
                    RaceOutcome::Wait
                }
            },
        )
        .await;
        match outcome {
            RaceOutcome::Completed(result) => result.map(DetachedTool::completed),
            RaceOutcome::Wait => completion.await.map(DetachedTool::completed),
            RaceOutcome::Yield => Ok(Self::background(id, completion)),
        }
    }

    fn background(id: String, completion: claw_tool::ToolCompletionFuture) -> DetachedTool {
        DetachedTool::new(
            output(json!({"accepted":true,"job_id":id,"status":"running"}).to_string()),
            completion,
        )
    }

    async fn run(&self, call: &ToolInvocation) -> ToolResult<DetachedTool> {
        let context = InvocationContext::new(call)?;
        let args: RunArgs = parse(call.arguments_json())?;
        let path = cstring(&args.path, 255, "path")?;
        let input = args_json(args.args)?;
        let name = args
            .name
            .as_deref()
            .map(|s| cstring(s, 31, "name"))
            .transpose()?;
        let exclusive = args
            .exclusive
            .as_deref()
            .map(|s| cstring(s, 31, "exclusive"))
            .transpose()?;
        if args.replace && name.is_none() && exclusive.is_none() {
            return invalid("replace requires name or exclusive");
        }
        let context = self.host.resolve_context(context).await?;
        let request = LuaRequest {
            path: path.as_ptr(),
            args_json: pointer(&input),
            name: pointer(&name),
            exclusive: pointer(&exclusive),
            timeout_ms: args.timeout_ms.unwrap_or(0),
            timeout_set: args.timeout_ms.is_some(),
            replace: args.replace,
            capture_output: true,
            ..LuaRequest::default()
        };
        let (id, completion, _) = self.host.submit(request, context, Some(&self.path_rule))?;
        Ok(Self::background(
            id,
            Box::pin(async move { compact_output(completion.await?, View::Job) }),
        ))
    }

    async fn jobs(&self, call: &ToolInvocation) -> ToolResult<ToolOutput> {
        let context = InvocationContext::new(call)?;
        let args: JobsArgs = parse(call.arguments_json())?;
        match args.action {
            JobsAction::List => compact_list(&self.host.list(&context)?).map(output),
            JobsAction::Get => {
                let (kind, key) = selector(args.job_id.as_deref(), args.name.as_deref())?;
                // Querying a failed/still-running job is a successful query.
                let snapshot = self.host.snapshot(kind, &key, &context)?;
                compact_output(output(snapshot.content), View::Job)
            }
            JobsAction::Tail => {
                let (kind, key) = selector(args.job_id.as_deref(), args.name.as_deref())?;
                let since = match args.since_seq {
                    None => 0,
                    Some(text) if !text.is_empty() && text.bytes().all(|c| c.is_ascii_digit()) => {
                        text.parse::<u64>().map_err(|_| {
                            claw_tool::ToolError::InvalidArguments(
                                "since_seq exceeds uint64".into(),
                            )
                        })?
                    }
                    Some(_) => return invalid("since_seq must be an unsigned decimal string"),
                };
                let max = args.max_bytes.unwrap_or(DEFAULT_TAIL_BYTES);
                if max == 0 || max > MAX_INLINE_BYTES {
                    return invalid("max_bytes must be 1..=16384");
                }
                self.host.tail(&context, kind, &key, since, max).map(output)
            }
            JobsAction::Stop => self.stop(&context, &args).await,
        }
    }

    async fn stop(&self, context: &InvocationContext, args: &JobsArgs) -> ToolResult<ToolOutput> {
        let wait_ms = args.wait_ms.unwrap_or(0);
        if wait_ms > MAX_WAIT_MS {
            return invalid("wait_ms must be 0..=10000");
        }
        if args.exclusive.is_some() && !args.all {
            return invalid("exclusive requires all=true");
        }
        if let Some(exclusive) = &args.exclusive {
            cstring(exclusive, 31, "exclusive")?;
        }
        if !args.all && wait_ms == 0 {
            let (kind, key) = selector(args.job_id.as_deref(), args.name.as_deref())?;
            let (snapshot, complete) = match self.host.cancel_with_snapshot(context, kind, &key) {
                Ok(result) => compact_job(&result.content)?,
                Err(error) => return Err(native_error("cancel Lua job", error)),
            };
            return Ok(output(
                json!({"accepted":true,"complete":complete,"jobs":[snapshot]}).to_string(),
            ));
        }
        // Resolve once before cancellation. Replacement jobs must never join this set.
        let ids: Vec<CString> = if args.all {
            if args.job_id.is_some() || args.name.is_some() {
                return invalid("all cannot be combined with job_id/name");
            }
            parse_native::<Vec<Value>>(&self.host.list(context)?)?
                .into_iter()
                .filter(|job| {
                    args.exclusive.as_deref().is_none_or(|filter| {
                        job.get("exclusive").and_then(Value::as_str) == Some(filter)
                    })
                })
                .map(|job| {
                    job.get("job_id")
                        .and_then(Value::as_str)
                        .ok_or_else(|| native_error("Lua job id", 0x103))
                        .and_then(|id| cstring(id, 16, "native job id"))
                })
                .collect::<ToolResult<_>>()?
        } else {
            vec![self.host.resolve_job(
                context,
                selector(args.job_id.as_deref(), args.name.as_deref())?,
            )?]
        };
        for id in &ids {
            match self.host.cancel(context, JobSelector::Id, id) {
                Ok(()) | Err(ESP_ERR_NOT_FOUND) => (),
                Err(error) => return Err(native_error("cancel Lua job", error)),
            }
        }
        if wait_ms > 0 {
            let started = Instant::now();
            loop {
                let mut complete = true;
                for id in &ids {
                    if !self.host.terminal(context, id)? {
                        complete = false;
                        break;
                    }
                }
                if complete || started.elapsed() >= Duration::from_millis(u64::from(wait_ms)) {
                    break;
                }
                delay(Duration::from_millis(STOP_POLL_MS), "Lua stop timer").await?;
            }
        }
        let mut snapshots: Vec<Box<RawValue>> = Vec::with_capacity(ids.len());
        let mut complete = true;
        for id in &ids {
            let (snapshot, finished) = match self.host.snapshot_raw(JobSelector::Id, id, context) {
                Ok(result) => compact_job(&result.content)?,
                Err(ESP_ERR_NOT_FOUND) => (
                    RawValue::from_string(
                        json!({"job_id":id.to_string_lossy(),"status":"expired"}).to_string(),
                    )
                    .map_err(|_| native_error("encode Lua result", 0x103))?,
                    true,
                ),
                Err(error) => return Err(native_error("read cancelled Lua job", error)),
            };
            complete &= finished;
            snapshots.push(snapshot);
        }
        Ok(output(
            json!({"accepted":true,"complete":complete,"jobs":snapshots}).to_string(),
        ))
    }
}

fn pointer(value: &Option<CString>) -> *const core::ffi::c_char {
    value
        .as_ref()
        .map_or(core::ptr::null(), |value| value.as_ptr())
}
fn output(content: String) -> ToolOutput {
    ToolOutput { content, ok: true }
}
fn parse_native<T: serde::de::DeserializeOwned>(text: &str) -> ToolResult<T> {
    serde_json::from_str(text).map_err(|_| native_error("invalid Lua snapshot JSON", 0x103))
}

impl ToolSpec for LuaTool {
    fn name(&self) -> &str {
        match self.kind {
            Kind::Shell => "shell",
            Kind::Exec => "lua_exec",
            Kind::Run => "lua_run",
            Kind::Jobs => "lua_jobs",
        }
    }
    fn schema(&self) -> &str {
        &self.schema
    }
    fn retry_count(&self) -> RetryCount {
        RetryCount::none()
    }
    fn classify(&self, _call: &ToolInvocation) -> Action {
        Action::new(self.name(), RiskClass::High)
    }
}
impl AsyncToolHandler for LuaTool {
    fn invoke<'a>(&'a self, call: &'a ToolInvocation) -> ToolFuture<'a> {
        Box::pin(async move {
            if call.name() != self.name() {
                return Err(claw_tool::ToolError::NotFound(call.name().into()).into());
            }
            match self.kind {
                Kind::Shell => self.shell(call).await,
                Kind::Jobs => self.jobs(call).await,
                Kind::Exec | Kind::Run => Err(claw_tool::ToolError::InvokeRejected(
                    "lua_exec and lua_run require detached dispatch".into(),
                )
                .into()),
            }
        })
    }
}
impl DetachedToolHandler for LuaTool {
    fn invoke<'a>(&'a self, call: &'a ToolInvocation) -> DetachedToolFuture<'a> {
        Box::pin(async move {
            if call.name() != self.name() {
                return Err(claw_tool::ToolError::NotFound(call.name().into()).into());
            }
            match self.kind {
                Kind::Exec => self.exec(call).await,
                Kind::Run => self.run(call).await,
                _ => Err(claw_tool::ToolError::NotFound(call.name().into()).into()),
            }
        })
    }
}

async fn wait_yield_budget(wait_ms: u32, approval_active: &AtomicBool) -> bool {
    let budget = Duration::from_millis(u64::from(wait_ms));
    loop {
        if delay(budget, "Lua yield timer").await.is_err() {
            return false;
        }
        if !approval_active.load(Ordering::Acquire) {
            return true;
        }
        // Keep the turn alive while an operation approval prompt is pending.
        while approval_active.load(Ordering::Acquire) {
            if delay(
                Duration::from_millis(APPROVAL_POLL_MS),
                "Lua approval wait timer",
            )
            .await
            .is_err()
            {
                return false;
            }
        }
    }
}

#[cfg(test)]
#[path = "lua_tools_test.rs"]
mod tests;
