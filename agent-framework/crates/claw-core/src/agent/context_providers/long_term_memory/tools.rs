//! The model-callable `memory` tool over the dual-tier store.

mod args;

use claw_interface::ClawFs;
use claw_memory::{MemoryDraft, MemoryId, MemoryItem, MemoryPatch, StoreOutcome};
use claw_permission::{Action, RiskClass};
use claw_tool::{
    tool_metadata, SyncToolHandler, Tool, ToolGroup, ToolInvocation, ToolInvokeError, ToolOutput,
    ToolSpec,
};
use serde_json::Value;

use self::args::{
    optional_limit, optional_string, optional_string_array, required_string, string_array,
};
use super::MemoryStores;
use crate::agent::tools::helper::action_argument;

pub(crate) fn memory_tools<F: ClawFs + 'static>(stores: MemoryStores<F>) -> ToolGroup {
    ToolGroup::new(
        "long_term_memory",
        true,
        [Tool::from_sync(MemoryTool { stores })],
    )
}

#[derive(Clone, Copy)]
enum MemoryAction {
    Store,
    Recall,
    List,
    Update,
    Forget,
}

impl MemoryAction {
    const NAMES: [(&'static str, Self); 5] = [
        ("store", Self::Store),
        ("recall", Self::Recall),
        ("list", Self::List),
        ("update", Self::Update),
        ("forget", Self::Forget),
    ];

    /// Permission verb, matching the names the per-command tools used.
    fn verb(self) -> &'static str {
        match self {
            Self::Store => "memory_store",
            Self::Recall => "memory_recall",
            Self::List => "memory_list",
            Self::Update => "memory_update",
            Self::Forget => "memory_forget",
        }
    }
}

struct MemoryTool<F: ClawFs + 'static> {
    stores: MemoryStores<F>,
}

impl<F: ClawFs + 'static> ToolSpec for MemoryTool<F> {
    tool_metadata!("memory");

    fn classify(&self, call: &ToolInvocation) -> Action {
        let action = call
            .arguments_value()
            .ok()
            .and_then(|args| action_argument(&args, &MemoryAction::NAMES).ok());
        match action {
            Some(action @ (MemoryAction::Recall | MemoryAction::List)) => {
                Action::new(action.verb(), RiskClass::Safe)
            }
            Some(action) => Action::new(action.verb(), RiskClass::High),
            None => Action::new(self.name(), RiskClass::High),
        }
    }
}

impl<F: ClawFs + 'static> SyncToolHandler for MemoryTool<F> {
    fn invoke(&self, call: &ToolInvocation) -> Result<ToolOutput, ToolInvokeError> {
        let args = call.arguments_value()?;
        match action_argument(&args, &MemoryAction::NAMES)? {
            MemoryAction::Store => self.store(&args),
            MemoryAction::Recall => self.recall(&args),
            MemoryAction::List => self.list(&args),
            MemoryAction::Update => self.update(&args),
            MemoryAction::Forget => self.forget(&args),
        }
    }
}

impl<F: ClawFs + 'static> MemoryTool<F> {
    fn store(&self, args: &Value) -> Result<ToolOutput, ToolInvokeError> {
        let content = required_string(args, "content")?;
        let draft = MemoryDraft::new(content)
            .with_tags(string_array(args, "tags")?)
            .with_keywords(string_array(args, "keywords")?)
            .with_source("manual");

        let output = match self.stores.store(draft) {
            StoreOutcome::Created(item) => format!("Stored memory {}.", item.id),
            StoreOutcome::Duplicate(item) => {
                format!("Already remembered (as {}); nothing changed.", item.id)
            }
        };
        Ok(ok(output))
    }

    fn recall(&self, args: &Value) -> Result<ToolOutput, ToolInvokeError> {
        let tags = string_array(args, "tags")?;
        let query = optional_string(args, "query")?;
        let limit = optional_limit(args)?;
        let items = self.stores.recall(&tags, query.as_deref(), limit);
        if !items.is_empty() {
            return Ok(ok(render_items("Recalled memories", &items)));
        }
        // Word matching misses paraphrases and other languages, so offer the newest facts instead of nothing.
        let mut newest = self.stores.list();
        newest.truncate(limit);
        Ok(ok(render_items(
            "Nothing matched; newest memories",
            &newest,
        )))
    }

    fn list(&self, args: &Value) -> Result<ToolOutput, ToolInvokeError> {
        let limit = optional_limit(args)?;
        let mut items = self.stores.list();
        items.truncate(limit);
        Ok(ok(render_items("All memories", &items)))
    }

    fn update(&self, args: &Value) -> Result<ToolOutput, ToolInvokeError> {
        let id = MemoryId::from(required_string(args, "id")?.as_str());
        let patch = MemoryPatch {
            content: optional_string(args, "content")?,
            tags: optional_string_array(args, "tags")?,
            keywords: optional_string_array(args, "keywords")?,
        };
        Ok(match self.stores.update(&id, patch) {
            Ok(item) => ok(format!("Updated memory {}.", item.id)),
            Err(error) => failed(format!("Could not update {id}: {error}.")),
        })
    }

    fn forget(&self, args: &Value) -> Result<ToolOutput, ToolInvokeError> {
        let id = MemoryId::from(required_string(args, "id")?.as_str());
        Ok(match self.stores.forget(&id) {
            Ok(()) => ok(format!("Forgot memory {id}.")),
            Err(error) => failed(format!("Could not forget {id}: {error}.")),
        })
    }
}

fn ok(content: String) -> ToolOutput {
    ToolOutput { content, ok: true }
}

fn failed(content: String) -> ToolOutput {
    ToolOutput { content, ok: false }
}

fn render_items(header: &str, items: &[MemoryItem]) -> String {
    if items.is_empty() {
        return "No matching memories.".to_string();
    }
    let mut out = format!("{header}:\n");
    for item in items {
        out.push_str("- [");
        out.push_str(item.id.as_str());
        out.push(']');
        if !item.tags.is_empty() {
            out.push_str(" (");
            out.push_str(&item.tags.join(", "));
            out.push(')');
        }
        out.push(' ');
        out.push_str(&item.content);
        out.push('\n');
    }
    out
}
