//! Package changes share the catalog mutation lock and its filesystem instance.
use crate::{is_valid_skill_id, FsSkillRegistry, SkillError, SkillId};
use claw_interface::ClawFs;

impl<F: ClawFs> FsSkillRegistry<F> {
    fn writable_package(&self, id: &SkillId) -> Result<String, SkillError> {
        if !is_valid_skill_id(id.as_str()) {
            return Err(SkillError::InvalidId(id.clone()));
        }
        let snapshot = self.catalog();
        let skill = snapshot
            .get(id)
            .ok_or_else(|| SkillError::NotFound(id.clone()))?;
        if self.writable_root.as_deref() != Some(skill.root.as_str()) {
            return Err(SkillError::Readonly(id.clone()));
        }
        Ok(format!(
            "{}/{}",
            skill.root.trim_end_matches('/'),
            id.as_str()
        ))
    }

    pub(crate) fn publish_package(&self, id: &SkillId) -> Result<(), SkillError> {
        if !is_valid_skill_id(id.as_str()) {
            return Err(SkillError::InvalidId(id.clone()));
        }
        let _guard = self.lock_mutation()?;
        self.reload_unlocked()?;
        self.writable_package(id)?;
        Ok(())
    }

    pub(crate) fn remove_package(&self, id: &SkillId) -> Result<(), SkillError> {
        let _guard = self.lock_mutation()?;
        let path = self.writable_package(id)?;
        let removed = self
            .filesystem
            .remove_dir_all(&path)
            .map_err(|error| SkillError::RemoveFailed(id.clone(), error));
        // Even partial deletion changes storage. Refresh once; never replay it.
        let refreshed = self.reload_unlocked();
        removed.and(refreshed)
    }
}
