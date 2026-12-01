//! Skill tools owned by the skill context provider.

use std::fmt::Write as _;
use std::sync::{Arc, Mutex};

use claw_skill::{SkillError, SkillId, SkillSet, MAX_SKILL_BYTES};
use claw_tool::{
    tool_metadata, SyncToolHandler, Tool, ToolError, ToolGroup, ToolInvocation, ToolInvokeError,
    ToolOutput, ToolSpec,
};
use serde_json::Value;

use super::lock_skill_set;

pub(super) fn skill_tools(skills: Arc<Mutex<SkillSet>>) -> ToolGroup {
    ToolGroup::new(
        "skill",
        true,
        [
            Tool::from_sync(ListSkillTool {
                skills: Arc::clone(&skills),
            }),
            Tool::from_sync(ActivateSkillTool {
                skills: Arc::clone(&skills),
            }),
            Tool::from_sync(ReloadSkillsTool { skills }),
        ],
    )
}

/// Serves the available-skills JSON catalog resolved from the agent's SkillSet.
struct ListSkillTool {
    skills: Arc<Mutex<SkillSet>>,
}

impl ToolSpec for ListSkillTool {
    tool_metadata!("skill_list");
}

impl SyncToolHandler for ListSkillTool {
    fn invoke(&self, _call: &ToolInvocation) -> Result<ToolOutput, ToolInvokeError> {
        let mut skills = lock_skill_set(&self.skills);
        let output = match skills.list_skill() {
            Ok(output) => output.to_owned(),
            Err(error) => {
                return Ok(ToolOutput {
                    content: format!("Could not list skills: {error}"),
                    ok: false,
                });
            }
        };
        Ok(ToolOutput {
            content: output,
            ok: true,
        })
    }
}

const SKILL_IDS_REQUIRED: &str =
    "`skill_ids` is required: pass a non-empty array of skill ids from the skill catalog.";
/// Must match `maxItems` in the `skill_activate` schema.
const MAX_ACTIVATE_SKILLS: usize = 8;

/// Activates one or more skills and returns their processed documents as the tool result.
struct ActivateSkillTool {
    skills: Arc<Mutex<SkillSet>>,
}

impl ToolSpec for ActivateSkillTool {
    tool_metadata!("skill_activate");
}

impl SyncToolHandler for ActivateSkillTool {
    fn invoke(&self, call: &ToolInvocation) -> Result<ToolOutput, ToolInvokeError> {
        let args = call.arguments_value()?;
        let ids = parse_skill_ids(&args)?;

        let mut skills = lock_skill_set(&self.skills);
        let (document, failures) = skills.activate_skills(&ids);
        let mut content = document.into_content();
        if content.is_empty()
            && failures
                .iter()
                .all(|(_, error)| matches!(error, SkillError::NotFound(_)))
        {
            return Err(ToolError::InvokeRejected(failure_report(&failures)).into());
        }
        if !failures.is_empty() {
            if !content.is_empty() {
                content.push_str("\n\n");
            }
            content.push_str(&failure_report(&failures));
        }
        Ok(ToolOutput {
            content,
            ok: failures.is_empty(),
        })
    }
}

fn parse_skill_ids(args: &Value) -> Result<Vec<SkillId>, ToolInvokeError> {
    let Some(values) = args.get("skill_ids") else {
        return Err(ToolError::InvokeRejected(SKILL_IDS_REQUIRED.to_string()).into());
    };
    let Value::Array(values) = values else {
        return Err(ToolError::InvalidArguments("`skill_ids` must be an array".into()).into());
    };
    if values.len() > MAX_ACTIVATE_SKILLS {
        return Err(ToolError::InvalidArguments(format!(
            "`skill_ids` accepts at most {MAX_ACTIVATE_SKILLS} ids per call"
        ))
        .into());
    }
    let mut ids = Vec::with_capacity(values.len());
    for value in values {
        let Value::String(id) = value else {
            return Err(
                ToolError::InvalidArguments("`skill_ids` entries must be strings".into()).into(),
            );
        };
        let id = id.trim();
        if id.is_empty() {
            return Err(ToolError::InvokeRejected(SKILL_IDS_REQUIRED.to_string()).into());
        }
        ids.push(SkillId::new(id.to_string()));
    }
    if ids.is_empty() {
        return Err(ToolError::InvokeRejected(SKILL_IDS_REQUIRED.to_string()).into());
    }
    Ok(ids)
}

fn failure_report(failures: &[(SkillId, SkillError)]) -> String {
    let mut report = String::new();
    for (index, (id, error)) in failures.iter().enumerate() {
        if index > 0 {
            report.push('\n');
        }
        let id = id.as_str();
        match error {
            SkillError::NotFound(_) => {
                let _ = write!(
                    report,
                    "unknown skill \"{id}\"; call skill_list to see what is available."
                );
            }
            SkillError::TooLarge => {
                let _ = write!(
                    report,
                    "Could not activate skill \"{id}\": {error}; documents in one call share {} KiB.",
                    MAX_SKILL_BYTES / 1024
                );
            }
            error => {
                let _ = write!(report, "Could not activate skill \"{id}\": {error}");
            }
        }
    }
    report
}

/// Re-scans the skill registry's roots and swaps in a fresh catalog.
struct ReloadSkillsTool {
    skills: Arc<Mutex<SkillSet>>,
}

impl ToolSpec for ReloadSkillsTool {
    tool_metadata!("skill_reload");
}

impl SyncToolHandler for ReloadSkillsTool {
    fn invoke(&self, _call: &ToolInvocation) -> Result<ToolOutput, ToolInvokeError> {
        let skills = lock_skill_set(&self.skills);
        if let Err(error) = skills.reload() {
            return Ok(ToolOutput {
                content: format!("Could not refresh skills from disk: {error}"),
                ok: false,
            });
        }
        Ok(ToolOutput {
            content: "Skills refreshed. Use skill_list to inspect the catalog.".to_string(),
            ok: true,
        })
    }
}
