//! Filesystem-backed skills: catalog context plus one-shot document activation.
//!
//! [`FsSkillRegistry`] scans priority-ordered roots such as DATA then SYSTEM.
//! [`SkillSet`] is the per-agent projection that renders the catalog and
//! activates one or more `SKILL.md` documents on demand. Activation returns an
//! owned [`SkillDocument`]; it does not create persistent loaded-skill state.

mod package;
mod registry;
mod skill;
mod skill_set;

pub use registry::{
    is_valid_skill_id, CatalogSnapshot, EmptySkillRegistry, FsSkillRegistry, SkillRegistry,
    SkillRegistryVersion, MAX_SKILL_BYTES,
};
pub use skill::{
    ParseSkillManageModeError, Skill, SkillDocument, SkillError, SkillFrontmatterMetadata, SkillId,
    SkillManageMode,
};
pub use skill_set::SkillSet;
