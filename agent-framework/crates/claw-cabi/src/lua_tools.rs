//! The firmware's fixed Lua tool surface; business APIs are loaded with require.
use crate::lua_abi::LuaRequest;
use crate::lua_args::*;
use crate::lua_host::{delay, native_error, InvocationContext, LuaHost, ESP_ERR_NOT_FOUND};
use claw_tool::{
    AsyncToolHandler, DetachedTool, DetachedToolFuture, DetachedToolHandler, RetryCount, Tool,
    ToolFuture, ToolGroup, ToolInvocation, ToolOutput, ToolResult, ToolSpec,
};
use serde_json::{json, Value};
use std::ffi::CString;
use std::time::{Duration, Instant};

const STOP_POLL_MS: u64 = 10;

#[derive(Clone, Copy)]
enum Kind {
    Exec,
    Run,
    Jobs,
    Stop,
}

pub(crate) fn lua_tool_group(host: LuaHost) -> ToolGroup {
    ToolGroup::new(
        "lua",
        true,
        [
            Tool::from_async(LuaTool::new(Kind::Exec, host)),
            Tool::from_detached(LuaTool::new(Kind::Run, host)),
            Tool::from_async(LuaTool::new(Kind::Jobs, host)),
            Tool::from_async(LuaTool::new(Kind::Stop, host)),
        ],
    )
}

struct LuaTool {
    kind: Kind,
    host: LuaHost,
    schema: String,
}

impl LuaTool {
    fn new(kind: Kind, host: LuaHost) -> Self {
        let (name, description, properties, required) = match kind {
            Kind::Exec => ("lua_exec", "Execute Lua code or a file and await its return value. For shell-style inspection and file chores, return require('sh').run('ls -l logs | tail -n 5'). Use require('runtime').modules() to discover modules and docs, including sh's commands. Logs are separate; large results return a file reference.", json!({
                "code":{"type":"string","description":"Lua source; supply exactly one of code or path (max 64 KiB)."},
                "path":{"type":"string","description":"Absolute DATA or SYSTEM Lua file; at most 255 UTF-8 bytes."},
                "args":{"description":"JSON input available as args; at most 64 KiB."},
                "timeout_ms":{"type":"integer","minimum":0,"maximum":u32::MAX,"description":"Omit for host default; 0 runs until cancelled."},
                "max_inline_result_bytes":{"type":"integer","minimum":1,"maximum":16384}
            }), json!([])),
            Kind::Run => ("lua_run", "Start a Lua file in the background. Returns an acceptance receipt; the owning Agent receives completion later. Replacing a running named/exclusive job requests cancellation and returns busy until cleanup finishes.", json!({
                "path":{"type":"string","description":"Absolute DATA or SYSTEM Lua file; at most 255 UTF-8 bytes."},
                "args":{"description":"JSON input available as args; at most 64 KiB."},
                "timeout_ms":{"type":"integer","minimum":0,"maximum":u32::MAX},
                "name":{"type":"string","maxLength":31},
                "exclusive":{"type":"string","maxLength":31},
                "replace":{"type":"boolean"}
            }), json!(["path"])),
            Kind::Jobs => ("lua_jobs", "List owned jobs, get a result, or tail bounded logs. get/tail require exactly one of job_id or name. since_seq is a decimal string; omitted starts at zero.", json!({
                "action":{"type":"string","enum":["list","get","tail"]},
                "job_id":{"type":"string","pattern":"^[0-9a-fA-F]{16}$"},
                "name":{"type":"string","maxLength":31},
                "since_seq":{"type":"string","pattern":"^[0-9]+$"},
                "max_bytes":{"type":"integer","minimum":1,"maximum":16384}
            }), json!(["action"])),
            Kind::Stop => ("lua_stop", "Request cancellation for exactly one job_id, one name, or all=true. exclusive filters all=true. Optionally wait up to 10000 ms for cleanup. A nonterminal status is a receipt, not completed cancellation.", json!({
                "job_id":{"type":"string","pattern":"^[0-9a-fA-F]{16}$"},
                "name":{"type":"string","maxLength":31},
                "all":{"type":"boolean"},
                "exclusive":{"type":"string","maxLength":31},
                "wait_ms":{"type":"integer","minimum":0,"maximum":10000}
            }), json!([])),
        };
        let schema = json!({"type":"function","function":{"name":name,"description":description,
            "parameters":{"type":"object","properties":properties,"required":required,"additionalProperties":false}}}).to_string();
        Self { kind, host, schema }
    }

    async fn exec(&self, call: &ToolInvocation) -> ToolResult<ToolOutput> {
        let context = InvocationContext::new(call)?;
        let args: ExecArgs = parse(call.arguments_json())?;
        if args.code.is_some() == args.path.is_some() {
            return invalid("supply exactly one of code or path");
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
        let inline = args.max_inline_result_bytes.unwrap_or(0);
        if args.max_inline_result_bytes == Some(0) || inline > MAX_INLINE_BYTES {
            return invalid("max_inline_result_bytes must be 1..=16384");
        }
        let context = self.host.resolve_context(context).await?;
        let request = LuaRequest {
            code: pointer(&code),
            path: pointer(&path),
            args_json: pointer(&input),
            timeout_ms: args.timeout_ms.unwrap_or(0),
            timeout_set: args.timeout_ms.is_some(),
            max_inline_result_bytes: inline,
            ..LuaRequest::default()
        };
        let (_, completion) = self.host.submit(request, context)?;
        completion.await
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
            ..LuaRequest::default()
        };
        let (id, completion) = self.host.submit(request, context)?;
        Ok(DetachedTool::new(
            output(json!({"accepted":true,"job_id":id}).to_string()),
            completion,
        ))
    }

    fn jobs(&self, call: &ToolInvocation) -> ToolResult<ToolOutput> {
        let context = InvocationContext::new(call)?;
        match parse::<JobsArgs>(call.arguments_json())? {
            JobsArgs::List {} => self.host.list(&context).map(output),
            JobsArgs::Get { job_id, name } => {
                let selector = selector(job_id.as_deref(), name.as_deref())?;
                // Querying a failed/still-running job is a successful query.
                self.host
                    .snapshot(&selector, &context)
                    .map(|result| output(result.content))
            }
            JobsArgs::Tail {
                job_id,
                name,
                since_seq,
                max_bytes,
            } => {
                let selector = selector(job_id.as_deref(), name.as_deref())?;
                let since = match since_seq {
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
                let max = max_bytes.unwrap_or(4096);
                if max == 0 || max > MAX_INLINE_BYTES {
                    return invalid("max_bytes must be 1..=16384");
                }
                self.host.tail(&context, &selector, since, max).map(output)
            }
        }
    }

    async fn stop(&self, call: &ToolInvocation) -> ToolResult<ToolOutput> {
        let context = InvocationContext::new(call)?;
        let args: StopArgs = parse(call.arguments_json())?;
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
        let jobs: Vec<Value> = if args.all {
            if args.job_id.is_some() || args.name.is_some() {
                return invalid("all cannot be combined with job_id/name");
            }
            parse_native::<Vec<Value>>(&self.host.list(&context)?)?
                .into_iter()
                .filter(|job| {
                    args.exclusive.as_deref().is_none_or(|filter| {
                        job.get("exclusive").and_then(Value::as_str) == Some(filter)
                    })
                })
                .collect()
        } else {
            let selector = selector(args.job_id.as_deref(), args.name.as_deref())?;
            vec![parse_native(
                &self.host.snapshot(&selector, &context)?.content,
            )?]
        };
        // Freeze IDs before cancellation; newly created jobs are never swept by
        // a later poll, and a reused name cannot redirect a stop request.
        let ids: Vec<CString> = jobs
            .iter()
            .map(|job| {
                job.get("job_id")
                    .and_then(Value::as_str)
                    .ok_or_else(|| native_error("Lua job id", 0x103))
                    .and_then(|id| cstring(id, 16, "native job id"))
            })
            .collect::<ToolResult<_>>()?;
        for id in &ids {
            match self.host.cancel(&context, id) {
                Ok(()) | Err(ESP_ERR_NOT_FOUND) => (),
                Err(error) => return Err(native_error("cancel Lua job", error)),
            }
        }
        let started = Instant::now();
        loop {
            let mut snapshots = Vec::with_capacity(ids.len());
            let mut complete = true;
            for id in &ids {
                let snapshot = match self.host.snapshot_raw(id, &context) {
                    Ok(result) => parse_native::<Value>(&result.content)?,
                    Err(ESP_ERR_NOT_FOUND) => {
                        json!({"job_id":id.to_string_lossy(),"status":"expired"})
                    }
                    Err(error) => return Err(native_error("read cancelled Lua job", error)),
                };
                let status = snapshot
                    .get("status")
                    .and_then(Value::as_str)
                    .ok_or_else(|| native_error("Lua status", 0x103))?;
                complete &= matches!(
                    status,
                    "done" | "failed" | "timeout" | "stopped" | "expired"
                );
                snapshots.push(snapshot);
            }
            if complete || started.elapsed() >= Duration::from_millis(u64::from(wait_ms)) {
                return Ok(output(
                    json!({"accepted":true,"complete":complete,"jobs":snapshots}).to_string(),
                ));
            }
            delay(Duration::from_millis(STOP_POLL_MS), "Lua stop timer").await?;
        }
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
            Kind::Exec => "lua_exec",
            Kind::Run => "lua_run",
            Kind::Jobs => "lua_jobs",
            Kind::Stop => "lua_stop",
        }
    }
    fn schema(&self) -> &str {
        &self.schema
    }
    fn retry_count(&self) -> RetryCount {
        RetryCount::none()
    }
}
impl AsyncToolHandler for LuaTool {
    fn invoke<'a>(&'a self, call: &'a ToolInvocation) -> ToolFuture<'a> {
        Box::pin(async move {
            if call.name() != self.name() {
                return Err(claw_tool::ToolError::NotFound(call.name().into()).into());
            }
            match self.kind {
                Kind::Exec => self.exec(call).await,
                Kind::Jobs => self.jobs(call),
                Kind::Stop => self.stop(call).await,
                Kind::Run => Err(claw_tool::ToolError::InvokeRejected(
                    "lua_run requires detached dispatch".into(),
                )
                .into()),
            }
        })
    }
}
impl DetachedToolHandler for LuaTool {
    fn invoke<'a>(&'a self, call: &'a ToolInvocation) -> DetachedToolFuture<'a> {
        Box::pin(async move {
            if call.name() != self.name() || !matches!(self.kind, Kind::Run) {
                return Err(claw_tool::ToolError::NotFound(call.name().into()).into());
            }
            self.run(call).await
        })
    }
}

#[cfg(test)]
#[path = "lua_tools_test.rs"]
mod tests;
