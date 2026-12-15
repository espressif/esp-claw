use std::sync::Arc;

use claw_permission::{Action, RiskClass};
use claw_tool::{
    tool_metadata, AsyncToolHandler, Tool, ToolError, ToolFuture, ToolInvocation, ToolInvokeError,
    ToolOutput, ToolSpec,
};
use serde_json::Value;

use crate::agent::tools::helper::{action_argument, non_blank_argument};
use crate::Message;

use super::super::policy::SpawnPolicy;
use super::super::tool_port::SubagentControl;
use super::helper::{action_with_agent_resource, required_agent_id};

const TOOL_NAME: &str = "subagent";

pub(super) fn tool(control: Arc<SubagentControl>, policy: SpawnPolicy) -> Tool {
    Tool::from_async(ManageSubagentTool { control, policy })
}

#[derive(Clone, Copy)]
enum ManageAction {
    List,
    Watch,
    Interrupt,
    Delete,
}

impl ManageAction {
    const NAMES: [(&'static str, Self); 4] = [
        ("list", Self::List),
        ("watch", Self::Watch),
        ("interrupt", Self::Interrupt),
        ("delete", Self::Delete),
    ];

    /// Permission verb and risk, matching the per-command tools this replaced.
    fn permission(self) -> (&'static str, RiskClass) {
        match self {
            Self::List => ("subagent_list", RiskClass::Safe),
            Self::Watch => ("subagent_watch", RiskClass::Safe),
            Self::Interrupt => ("subagent_interrupt", RiskClass::Moderate),
            Self::Delete => ("subagent_delete", RiskClass::High),
        }
    }
}

/// Lists, inspects, retasks, and deletes the caller's subagents.
struct ManageSubagentTool {
    control: Arc<SubagentControl>,
    policy: SpawnPolicy,
}

impl ToolSpec for ManageSubagentTool {
    tool_metadata!("subagent");

    fn classify(&self, call: &ToolInvocation) -> Action {
        let action = call
            .arguments_value()
            .ok()
            .and_then(|args| action_argument(&args, &ManageAction::NAMES).ok());
        match action {
            Some(action) => {
                let (verb, risk) = action.permission();
                action_with_agent_resource(verb, risk, call)
            }
            None => Action::new(TOOL_NAME, RiskClass::High),
        }
    }
}

impl AsyncToolHandler for ManageSubagentTool {
    fn invoke<'a>(&'a self, call: &'a ToolInvocation) -> ToolFuture<'a> {
        Box::pin(async move {
            let args = call.arguments_value()?;
            match action_argument(&args, &ManageAction::NAMES)? {
                ManageAction::List => Ok(self.list()),
                ManageAction::Watch => self.watch(&args),
                ManageAction::Interrupt => self.interrupt(&args, call).await,
                ManageAction::Delete => self.delete(&args).await,
            }
        })
    }
}

impl ManageSubagentTool {
    fn list(&self) -> ToolOutput {
        let spawnable: Vec<Value> = self
            .policy
            .catalog()
            .iter()
            .map(|(kind, description)| {
                serde_json::json!({ "kind": kind.as_str(), "description": description })
            })
            .collect();
        ToolOutput {
            content: serde_json::json!({
                "spawnable_agents": spawnable,
                "subagents": self.control.list(),
            })
            .to_string(),
            ok: true,
        }
    }

    fn watch(&self, args: &Value) -> Result<ToolOutput, ToolInvokeError> {
        let target = required_agent_id(args, ManageAction::Watch.permission().0)?;
        let Some(snapshot) = self.control.get(target) else {
            return Ok(failed(format!(
                "No subagent {target} in your subtree (unknown id, or not one of yours)."
            )));
        };
        let content = serde_json::to_string(&snapshot).map_err(|error| {
            ToolError::InvokeRejected(format!("failed to serialize subagent snapshot: {error}"))
        })?;
        Ok(ToolOutput { content, ok: true })
    }

    async fn interrupt(
        &self,
        args: &Value,
        call: &ToolInvocation,
    ) -> Result<ToolOutput, ToolInvokeError> {
        let target = required_agent_id(args, ManageAction::Interrupt.permission().0)?;
        let message = Message::text(non_blank_argument(args, "message")?);
        if self.control.get(target).is_none() {
            return Ok(failed(format!(
                "Cannot interrupt {target}: it is not a subagent in your subtree."
            )));
        }
        Ok(
            match self
                .control
                .followup(target, message, call.host_context().copied())
                .await
            {
                Ok(()) => ToolOutput {
                    content: format!("Subagent {target} interrupted and sent the new input."),
                    ok: true,
                },
                Err(error) => failed(format!("Cannot interrupt {target}: {error}.")),
            },
        )
    }

    async fn delete(&self, args: &Value) -> Result<ToolOutput, ToolInvokeError> {
        let target = required_agent_id(args, ManageAction::Delete.permission().0)?;
        if self.control.get(target).is_none() {
            return Ok(failed(format!(
                "Cannot delete {target}: it is not a subagent in your subtree."
            )));
        }
        Ok(match self.control.delete(target).await {
            Ok(()) => ToolOutput {
                content: format!("Subagent {target} and its subtree deleted."),
                ok: true,
            },
            Err(error) => failed(format!("Cannot delete {target}: {error}.")),
        })
    }
}

fn failed(content: String) -> ToolOutput {
    ToolOutput { content, ok: false }
}
