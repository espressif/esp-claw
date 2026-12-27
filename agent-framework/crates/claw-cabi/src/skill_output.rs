//! Bounded wire representations over the shared Rust skill registry.
use claw_skill::{SkillError, SkillRegistry, MAX_SKILL_BYTES};
use serde::Serialize;
use std::io::{self, Write};
use std::sync::Arc;

struct BoundedJson(Vec<u8>);
impl Write for BoundedJson {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        if self.0.len().saturating_add(bytes.len()) > MAX_SKILL_BYTES {
            return Err(io::Error::other("skill catalog is too large"));
        }
        self.0.extend_from_slice(bytes);
        Ok(bytes.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

#[derive(Serialize)]
struct Entry<'a> {
    id: &'a str,
    file: &'a str,
    summary: &'a str,
    manage_mode: &'a str,
}
#[derive(Serialize)]
struct Catalog<'a> {
    skills: Vec<Entry<'a>>,
}

pub(crate) fn catalog(registry: &dyn SkillRegistry) -> Result<String, SkillError> {
    let snapshot = registry.catalog();
    let skills = snapshot
        .skills()
        .iter()
        .map(|skill| Entry {
            id: skill.id().as_str(),
            file: skill.file(),
            summary: skill.description(),
            manage_mode: skill.metadata().manage_mode().into(),
        })
        .collect();
    let mut out = BoundedJson(Vec::new());
    serde_json::to_writer(&mut out, &Catalog { skills }).map_err(|_| SkillError::TooLarge)?;
    String::from_utf8(out.0).map_err(|_| SkillError::TooLarge)
}

pub(crate) fn list(registry: Arc<dyn SkillRegistry>) -> Result<String, SkillError> {
    let mut skills = registry.skill_set();
    let text = skills.catalog_context();
    if text.len() > MAX_SKILL_BYTES {
        return Err(SkillError::TooLarge);
    }
    Ok(text.to_owned())
}

#[cfg(test)]
#[allow(clippy::unwrap_used)]
mod tests {
    use super::*;
    use claw_interface::{ClawFs, MemFs};
    use claw_skill::FsSkillRegistry;

    #[test]
    fn wire_catalog_uses_the_same_root_policy_and_snapshot() {
        let fs = Arc::new(MemFs::new());
        fs.write_atomic(
            "system/demo/SKILL.md",
            br#"---
{"name":"demo","description":"system"}
---
body"#,
        )
        .unwrap();
        let registry = Arc::new(
            FsSkillRegistry::new(fs.clone())
                .with_writable_root("data")
                .set_root("data")
                .unwrap()
                .set_root("system")
                .unwrap(),
        );
        assert!(catalog(registry.as_ref()).unwrap().contains("readonly"));
        fs.write_atomic(
            "data/demo/SKILL.md",
            br#"---
{"name":"demo","description":"override"}
---
body"#,
        )
        .unwrap();
        registry.publish(&claw_skill::SkillId::new("demo")).unwrap();
        let json = catalog(registry.as_ref()).unwrap();
        assert!(json.contains("override") && json.contains("runtime"));
        assert!(list(registry).unwrap().contains("override"));
    }
}
