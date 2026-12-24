#[cfg(feature = "build-support")]
pub mod bake;
mod registry;
mod runner;
mod set;
#[allow(clippy::module_inception)]
mod tool;
mod validate;

pub use claw_permission::{Action, Resource, RiskClass};
pub use registry::{ToolGroup, ToolRegistry, ToolRegistryError, ToolRegistryVersion};
pub use runner::{DetachedOutput, JoinedOutput, ToolDetachHandle, ToolJoinHandle, ToolRunner};
pub use set::{
    ToolCatalogEntry, ToolDiscoveryHandle, ToolGroupCatalog, ToolName, ToolSet, ToolSetError,
    ToolSetHandle,
};
pub use tool::{
    AsyncToolHandler, DetachedTool, DetachedToolFuture, DetachedToolHandler, RetryCount,
    SyncToolHandler, Tool, ToolCompletionFuture, ToolError, ToolExecutionContext, ToolFuture,
    ToolInvocation, ToolInvokeError, ToolOutput, ToolResult, ToolSpec,
};
