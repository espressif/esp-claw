//! The model-callable `profile` tool for editable profile documents.

use core::str::FromStr;

use claw_interface::ClawFs;
use claw_memory::{ProfileDocument, ProfileStore};
use claw_permission::{Action, Resource, RiskClass};
use claw_tool::{
    tool_metadata, SyncToolHandler, Tool, ToolError, ToolGroup, ToolInvocation, ToolInvokeError,
    ToolOutput, ToolSpec,
};
use serde_json::Value;

use crate::agent::tools::helper::action_argument;

/// Build the profile tool. The documents are always in context, so agent
/// manifests that must not edit them blacklist the whole tool.
pub(crate) fn profile_tools<F: ClawFs + 'static>(store: ProfileStore<F>) -> ToolGroup {
    ToolGroup::new(
        "profile_documents",
        true,
        [Tool::from_sync(ProfileTool { store })],
    )
}

#[derive(Clone, Copy)]
enum ProfileAction {
    Replace,
    Clear,
    Read,
}

impl ProfileAction {
    const NAMES: [(&'static str, Self); 3] = [
        ("replace", Self::Replace),
        ("clear", Self::Clear),
        ("read", Self::Read),
    ];

    /// Permission verb, matching the names the per-command tools used.
    fn verb(self) -> &'static str {
        match self {
            Self::Replace => "profile_replace",
            Self::Clear => "profile_clear",
            Self::Read => "profile_read",
        }
    }
}

struct ProfileTool<F: ClawFs + 'static> {
    store: ProfileStore<F>,
}

impl<F: ClawFs + 'static> ToolSpec for ProfileTool<F> {
    tool_metadata!("profile");

    fn classify(&self, call: &ToolInvocation) -> Action {
        let Ok(args) = call.arguments_value() else {
            return Action::new(self.name(), RiskClass::High);
        };
        let action = match action_argument(&args, &ProfileAction::NAMES) {
            Ok(ProfileAction::Read) => Action::new(ProfileAction::Read.verb(), RiskClass::Safe),
            Ok(action) => Action::new(action.verb(), RiskClass::High),
            Err(_) => Action::new(self.name(), RiskClass::High),
        };
        match document_from_args(&args) {
            Ok(document) => action.with_resource(Resource::Path(self.store.path(document))),
            Err(_) => action,
        }
    }
}

impl<F: ClawFs + 'static> SyncToolHandler for ProfileTool<F> {
    fn invoke(&self, call: &ToolInvocation) -> Result<ToolOutput, ToolInvokeError> {
        let args = call.arguments_value()?;
        let action = action_argument(&args, &ProfileAction::NAMES)?;
        let document = document_from_args(&args)?;
        match action {
            ProfileAction::Replace => self.replace(document, &args),
            ProfileAction::Clear => Ok(self.clear(document)),
            ProfileAction::Read => Ok(self.read(document)),
        }
    }
}

impl<F: ClawFs + 'static> ProfileTool<F> {
    fn replace(
        &self,
        document: ProfileDocument,
        args: &Value,
    ) -> Result<ToolOutput, ToolInvokeError> {
        let content = args.get("content").and_then(Value::as_str).ok_or_else(|| {
            ToolInvokeError::new(ToolError::InvokeRejected(
                "missing required string field 'content'".into(),
            ))
        })?;
        Ok(match self.store.replace(document, content) {
            Ok(()) => ok(format!("Replaced profile document {document}.")),
            Err(error) => failed(format!(
                "Could not replace profile document {document}: {error}."
            )),
        })
    }

    fn clear(&self, document: ProfileDocument) -> ToolOutput {
        match self.store.clear(document) {
            Ok(()) => ok(format!("Cleared profile document {document}.")),
            Err(error) => failed(format!(
                "Could not clear profile document {document}: {error}."
            )),
        }
    }

    fn read(&self, document: ProfileDocument) -> ToolOutput {
        match self.store.read(document) {
            Ok(Some(content)) if content.trim().is_empty() => {
                ok(format!("Profile document {document} is empty."))
            }
            Ok(Some(content)) => ok(format!("Profile document {document}:\n{content}")),
            Ok(None) => ok(format!("Profile document {document} does not exist.")),
            Err(error) => failed(format!(
                "Could not read profile document {document}: {error}."
            )),
        }
    }
}

fn ok(content: String) -> ToolOutput {
    ToolOutput { content, ok: true }
}

fn failed(content: String) -> ToolOutput {
    ToolOutput { content, ok: false }
}

fn document_from_args(args: &Value) -> Result<ProfileDocument, ToolInvokeError> {
    let document = args
        .get("document")
        .and_then(Value::as_str)
        .map(str::trim)
        .filter(|text| !text.is_empty())
        .ok_or_else(|| {
            ToolInvokeError::new(ToolError::InvokeRejected(
                "missing required string field 'document'".into(),
            ))
        })?;
    ProfileDocument::from_str(document).map_err(|error| {
        ToolInvokeError::new(ToolError::InvokeRejected(format!(
            "{error}; expected one of: soul, assistant_identity, user_profile"
        )))
    })
}
