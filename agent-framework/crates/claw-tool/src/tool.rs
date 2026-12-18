use core::future::Future;
use core::pin::Pin;
use std::fmt;
use std::sync::Arc;

use claw_permission::{Action, RiskClass};

use super::validate;

pub type ToolFuture<'a> = Pin<Box<dyn Future<Output = ToolResult<ToolOutput>> + Send + 'a>>;
pub type ToolCompletionFuture =
    Pin<Box<dyn Future<Output = ToolResult<ToolOutput>> + Send + 'static>>;
pub type DetachedToolFuture<'a> =
    Pin<Box<dyn Future<Output = ToolResult<DetachedTool>> + Send + 'a>>;
pub type ToolResult<T> = Result<T, ToolInvokeError>;
pub(crate) type DeliveryAck = Box<dyn FnOnce() + Send + 'static>;

/// The two settlements produced by a dynamically detached tool.
///
/// The accepted output is returned to the current model turn. The completion
/// future is transferred to the owning Agent runtime and may finish after that
/// turn has ended.
pub struct DetachedTool {
    accepted: ToolOutput,
    completion: ToolCompletionFuture,
    on_delivered: Option<DeliveryAck>,
}

impl DetachedTool {
    pub fn new(accepted: ToolOutput, completion: ToolCompletionFuture) -> Self {
        Self {
            accepted,
            completion,
            on_delivered: None,
        }
    }

    /// Register a callback invoked once when the completed output is delivered into context.
    pub fn with_on_delivered(mut self, on_delivered: impl FnOnce() + Send + 'static) -> Self {
        self.on_delivered = Some(Box::new(on_delivered));
        self
    }

    pub(crate) fn into_parts(self) -> (ToolOutput, ToolCompletionFuture, Option<DeliveryAck>) {
        (self.accepted, self.completion, self.on_delivered)
    }
}

/// Framework-only execution configuration. It is never rendered into a tool's
/// model-facing schema or usage text.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ToolConfig {
    /// Return an acceptance receipt and move execution into the owning runtime.
    pub detached: bool,
}

/// Host-assigned execution identity, separate from the model's call ID and arguments.
/// A child inherits its dispatching turn; continuations retain their originating scope.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ToolExecutionContext {
    pub session_id: u32,
    pub agent_id: u32,
    pub turn_id: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ToolInvocation {
    id: Option<String>,
    name: String,
    arguments_json: String,
    host_context: Option<ToolExecutionContext>,
}

impl ToolInvocation {
    pub fn try_new(id: Option<&str>, name: &str, arguments_json: &str) -> ToolResult<Self> {
        let arguments_json = validate::normalize_arguments_json(arguments_json)?;
        Ok(Self {
            id: id.map(str::to_owned),
            name: name.to_owned(),
            arguments_json: arguments_json.to_owned(),
            host_context: None,
        })
    }

    /// Attach identity from the trusted dispatcher. Never populate it from arguments JSON.
    pub fn with_host_context(mut self, context: ToolExecutionContext) -> Self {
        self.host_context = Some(context);
        self
    }

    pub fn host_context(&self) -> Option<&ToolExecutionContext> {
        self.host_context.as_ref()
    }

    pub fn id(&self) -> Option<&str> {
        self.id.as_deref()
    }

    pub fn name(&self) -> &str {
        &self.name
    }

    pub fn arguments_json(&self) -> &str {
        &self.arguments_json
    }

    pub fn arguments_value(&self) -> ToolResult<serde_json::Value> {
        validate::parse_arguments_json(&self.arguments_json)
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ToolOutput {
    pub content: String,
    pub ok: bool,
}

#[derive(Clone, Debug, PartialEq, Eq, thiserror::Error)]
pub enum ToolError {
    #[error("tool not found: {0}")]
    NotFound(String),
    #[error("invalid arguments json: {0}")]
    InvalidArgumentsJson(String),
    #[error("invalid arguments: {0}")]
    InvalidArguments(String),
    #[error("tool invocation rejected: {0}")]
    InvokeRejected(String),
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ToolInvokeError {
    pub error: ToolError,
}

impl ToolInvokeError {
    pub fn new(error: ToolError) -> Self {
        Self { error }
    }
}

impl fmt::Display for ToolInvokeError {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        self.error.fmt(formatter)
    }
}

impl std::error::Error for ToolInvokeError {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        Some(&self.error)
    }
}

impl From<ToolError> for ToolInvokeError {
    fn from(error: ToolError) -> Self {
        Self::new(error)
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct RetryCount {
    extra_attempts: u32,
}

impl RetryCount {
    pub fn none() -> Self {
        Self { extra_attempts: 0 }
    }

    pub fn extra(extra_attempts: u32) -> Self {
        Self { extra_attempts }
    }

    pub fn extra_attempts(self) -> u32 {
        self.extra_attempts
    }
}

pub trait ToolSpec: Send + Sync {
    fn name(&self) -> &str;

    fn schema(&self) -> &str;

    fn usage(&self) -> Option<&str> {
        None
    }

    fn concurrent(&self) -> bool {
        false
    }

    fn retry_count(&self) -> RetryCount {
        RetryCount::none()
    }

    fn classify(&self, _call: &ToolInvocation) -> Action {
        Action::new(self.name(), RiskClass::High)
    }
}

pub trait SyncToolHandler: ToolSpec {
    fn invoke(&self, call: &ToolInvocation) -> ToolResult<ToolOutput>;
}

pub trait AsyncToolHandler: ToolSpec {
    fn invoke<'a>(&'a self, call: &'a ToolInvocation) -> ToolFuture<'a>;
}

/// A tool whose accepted and completed settlements become available at
/// different times.
pub trait DetachedToolHandler: ToolSpec {
    fn invoke<'a>(&'a self, call: &'a ToolInvocation) -> DetachedToolFuture<'a>;
}

#[macro_export]
macro_rules! tool_metadata {
    ($name:literal) => {
        fn name(&self) -> &str {
            $name
        }

        fn schema(&self) -> &str {
            include_str!(concat!(
                env!("CARGO_MANIFEST_DIR"),
                "/resources/tools/",
                $name,
                "/schema.json"
            ))
        }

        fn usage(&self) -> ::std::option::Option<&str> {
            const USAGE: &str = include_str!(concat!(
                env!("CARGO_MANIFEST_DIR"),
                "/resources/tools/",
                $name,
                "/usage.md"
            ));
            if USAGE.trim().is_empty() {
                ::std::option::Option::None
            } else {
                ::std::option::Option::Some(USAGE)
            }
        }
    };
}

#[derive(Clone)]
pub struct Tool {
    inner: Arc<ToolInner>,
    config: ToolConfig,
}

enum ToolInner {
    Sync(Box<dyn SyncToolHandler>),
    Async(Box<dyn AsyncToolHandler>),
    Detached(Box<dyn DetachedToolHandler>),
}

impl Tool {
    pub fn from_sync(handler: impl SyncToolHandler + 'static) -> Self {
        Self {
            inner: Arc::new(ToolInner::Sync(Box::new(handler))),
            config: ToolConfig::default(),
        }
    }

    pub fn from_async(handler: impl AsyncToolHandler + 'static) -> Self {
        Self {
            inner: Arc::new(ToolInner::Async(Box::new(handler))),
            config: ToolConfig::default(),
        }
    }

    pub fn from_detached(handler: impl DetachedToolHandler + 'static) -> Self {
        Self {
            inner: Arc::new(ToolInner::Detached(Box::new(handler))),
            config: ToolConfig::default(),
        }
    }

    pub fn with_config(mut self, config: ToolConfig) -> Self {
        self.config = config;
        self
    }

    pub fn config(&self) -> ToolConfig {
        self.config
    }

    pub fn name(&self) -> &str {
        self.spec().name()
    }

    pub fn schema(&self) -> &str {
        self.spec().schema()
    }

    pub fn usage(&self) -> Option<&str> {
        self.spec().usage()
    }

    pub(crate) fn classify(&self, call: &ToolInvocation) -> Action {
        self.spec().classify(call)
    }

    pub(crate) async fn invoke<'a>(&'a self, call: &'a ToolInvocation) -> ToolResult<ToolOutput> {
        retry_no_backoff(self.spec().retry_count().extra_attempts(), move || {
            self.invoke_once(call)
        })
        .await
    }

    pub(crate) fn is_dynamically_detached(&self) -> bool {
        matches!(self.inner.as_ref(), ToolInner::Detached(_))
    }

    pub(crate) async fn invoke_detached<'a>(
        &'a self,
        call: &'a ToolInvocation,
    ) -> ToolResult<DetachedTool> {
        retry_no_backoff(self.spec().retry_count().extra_attempts(), move || {
            self.invoke_detached_once(call)
        })
        .await
    }

    async fn invoke_once<'a>(&'a self, call: &'a ToolInvocation) -> ToolResult<ToolOutput> {
        match self.inner.as_ref() {
            ToolInner::Sync(handler) => handler.invoke(call),
            ToolInner::Async(handler) => handler.invoke(call).await,
            ToolInner::Detached(_) => Err(ToolError::InvokeRejected(
                "dynamically detached tool requires detached execution".to_owned(),
            )
            .into()),
        }
    }

    async fn invoke_detached_once<'a>(
        &'a self,
        call: &'a ToolInvocation,
    ) -> ToolResult<DetachedTool> {
        match self.inner.as_ref() {
            ToolInner::Detached(handler) => handler.invoke(call).await,
            ToolInner::Sync(_) | ToolInner::Async(_) => Err(ToolError::InvokeRejected(
                "tool does not support dynamic detached execution".to_owned(),
            )
            .into()),
        }
    }

    fn spec(&self) -> &dyn ToolSpec {
        match self.inner.as_ref() {
            ToolInner::Sync(handler) => handler.as_ref(),
            ToolInner::Async(handler) => handler.as_ref(),
            ToolInner::Detached(handler) => handler.as_ref(),
        }
    }
}

impl fmt::Debug for Tool {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        formatter.debug_tuple("Tool").field(&self.name()).finish()
    }
}

/// Retry an attempt with no backoff until it succeeds or the extra attempts run
/// out. Shared by the joined and detached invocation paths so retry handling
/// lives in one place.
async fn retry_no_backoff<T, Fut>(
    extra_attempts: u32,
    mut attempt: impl FnMut() -> Fut,
) -> ToolResult<T>
where
    Fut: Future<Output = ToolResult<T>>,
{
    let mut remaining = extra_attempts;
    loop {
        match attempt().await {
            Ok(output) => return Ok(output),
            Err(_) if remaining > 0 => remaining = remaining.saturating_sub(1),
            Err(error) => return Err(error),
        }
    }
}
