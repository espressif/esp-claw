use claw_interface::{ClawFs, FsError, MemFile, MemFs};
use claw_skill::{
    FsSkillRegistry, SkillError, SkillId, SkillManageMode, SkillRegistry, MAX_SKILL_BYTES,
};
use std::sync::Arc;

fn document(name: &str, body: &str) -> String {
    format!("---\n{{\"name\":\"{name}\",\"description\":\"{body}\"}}\n---\n{body}")
}
fn put(fs: &impl ClawFs, root: &str, id: &str, body: &str) {
    fs.write_atomic(
        &format!("{root}/{id}/SKILL.md"),
        document(id, body).as_bytes(),
    )
    .unwrap();
}

#[test]
fn shared_projection_observes_publish_remove_and_system_fallback() {
    let fs = Arc::new(MemFs::new());
    put(fs.as_ref(), "system", "demo", "system");
    let registry = Arc::new(
        FsSkillRegistry::new(fs.clone())
            .with_writable_root("data")
            .set_root("data")
            .unwrap()
            .set_root("system")
            .unwrap(),
    );
    let mut agent = registry.clone().skill_set();
    let id = SkillId::new("demo");
    assert!(agent.catalog_context().contains("system"));
    assert!(matches!(registry.remove(&id), Err(SkillError::Readonly(_))));
    put(
        fs.as_ref(),
        "data",
        "demo",
        "{CUR_SKILL_DIR}/scripts/run.lua",
    );
    fs.write_atomic("data/demo/scripts/run.lua", b"return true")
        .unwrap();
    registry.publish(&id).unwrap();
    assert_eq!(
        registry
            .catalog()
            .get(&id)
            .unwrap()
            .metadata()
            .manage_mode(),
        SkillManageMode::Runtime
    );
    assert!(agent
        .activate_skill(&id)
        .unwrap()
        .content()
        .contains("data/demo/scripts/run.lua"));
    registry.remove(&id).unwrap();
    assert!(!fs.exists("data/demo/scripts/run.lua"));
    assert!(agent.catalog_context().contains("system"));
    assert_eq!(
        registry
            .catalog()
            .get(&id)
            .unwrap()
            .metadata()
            .manage_mode(),
        SkillManageMode::Readonly
    );
    assert!(matches!(
        registry.publish(&id),
        Err(SkillError::Readonly(_))
    ));
    assert!(matches!(
        registry.remove(&SkillId::new("../system")),
        Err(SkillError::InvalidId(_))
    ));
}

#[test]
fn failed_publish_retains_snapshot_and_rejects_legacy_permissions() {
    let fs = Arc::new(MemFs::new());
    put(fs.as_ref(), "data", "good", "ok");
    let registry = FsSkillRegistry::new(fs.clone())
        .with_writable_root("data")
        .set_root("data")
        .unwrap();
    let before = registry.catalog();
    fs.write_atomic(
        "data/bad/SKILL.md",
        br#"---
{"name":"bad","description":"old","metadata":{"cap_groups":[]}}
---
body"#,
    )
    .unwrap();
    assert!(matches!(
        registry.publish(&SkillId::new("bad")),
        Err(SkillError::InvalidFrontmatter(_, _))
    ));
    assert!(Arc::ptr_eq(&before, &registry.catalog()));
}

#[test]
fn whole_utf8_document_and_expanded_size_are_bounded() {
    let fs = Arc::new(MemFs::new());
    let mut text = document("demo", "ok");
    text.push_str(&"x".repeat(2047 - text.len()));
    text.push_str("你好"); // Multi-byte UTF-8 crosses the old metadata prefix boundary.
    fs.write_atomic("data/demo/SKILL.md", text.as_bytes())
        .unwrap();
    let registry = FsSkillRegistry::new(fs.clone()).set_root("data").unwrap();
    let mut out = String::new();
    registry
        .load_document_into(&SkillId::new("demo"), &mut out)
        .unwrap();
    assert!(out.contains("你好"));
    fs.write_atomic("data/demo/SKILL.md", &vec![b'x'; MAX_SKILL_BYTES + 1])
        .unwrap();
    let before = out.clone();
    assert!(matches!(
        registry.load_document_into(&SkillId::new("demo"), &mut out),
        Err(SkillError::TooLarge)
    ));
    assert_eq!(before, out);
    let root = "long_root".repeat(12);
    let text = format!(
        "---\n{{\"name\":\"large\",\"description\":\"ok\"}}\n---\n{}",
        "{CUR_SKILL_DIR}".repeat(700)
    );
    fs.write_atomic(&format!("{root}/large/SKILL.md"), text.as_bytes())
        .unwrap();
    let registry = FsSkillRegistry::new(fs).set_root(root).unwrap();
    assert!(matches!(
        registry.load_document_into(&SkillId::new("large"), &mut String::new()),
        Err(SkillError::TooLarge)
    ));
}

// A removal can change storage and then fail. The registry must still refresh,
// and must not interpret the error as permission to repeat the deletion.
struct PartialRemove(MemFs);
impl ClawFs for PartialRemove {
    type File = MemFile;
    fn open(&self, p: &str) -> Result<MemFile, FsError> {
        self.0.open(p)
    }
    fn create(&self, p: &str) -> Result<MemFile, FsError> {
        self.0.create(p)
    }
    fn open_append(&self, p: &str) -> Result<MemFile, FsError> {
        self.0.open_append(p)
    }
    fn rename(&self, a: &str, b: &str) -> Result<(), FsError> {
        self.0.rename(a, b)
    }
    fn create_dir_all(&self, p: &str) -> Result<(), FsError> {
        self.0.create_dir_all(p)
    }
    fn exists(&self, p: &str) -> bool {
        self.0.exists(p)
    }
    fn remove(&self, p: &str) -> Result<(), FsError> {
        self.0.remove(p)
    }
    fn list_dir(&self, p: &str) -> Result<Vec<String>, FsError> {
        self.0.list_dir(p)
    }
    fn remove_dir_all(&self, p: &str) -> Result<(), FsError> {
        self.0.remove(&format!("{p}/SKILL.md"))?;
        Err(FsError::io_message(
            "injected failure after document removal",
        ))
    }
}
#[test]
fn partial_removal_refreshes_without_replay() {
    let fs = Arc::new(PartialRemove(MemFs::new()));
    put(fs.as_ref(), "data", "demo", "data");
    put(fs.as_ref(), "system", "demo", "system");
    let registry = FsSkillRegistry::new(fs)
        .with_writable_root("data")
        .set_root("data")
        .unwrap()
        .set_root("system")
        .unwrap();
    let id = SkillId::new("demo");
    assert!(matches!(
        registry.remove(&id),
        Err(SkillError::RemoveFailed(_, _))
    ));
    assert_eq!(registry.catalog().get(&id).unwrap().description(), "system");
}

#[test]
fn rejects_null_legacy_field_and_ignores_unrelated_files() {
    let fs = Arc::new(MemFs::new());
    fs.write_atomic("data/README.txt", b"user notes").unwrap();
    put(fs.as_ref(), "data", "ok", "ok");
    let registry = FsSkillRegistry::new(fs.clone()).set_root("data").unwrap();
    fs.write_atomic(
        "data/bad/SKILL.md",
        br#"---
{"name":"bad","description":"old","metadata":{"cap_groups":null}}
---
body"#,
    )
    .unwrap();
    assert!(matches!(
        registry.reload(),
        Err(SkillError::InvalidFrontmatter(_, _))
    ));
    assert_eq!(registry.catalog().skills().len(), 1);
    for metadata in ["null", "[]", "true"] {
        let text = format!(
            "---\n{{\"name\":\"bad\",\"description\":\"bad\",\"metadata\":{metadata}}}\n---\nbody"
        );
        fs.write_atomic("data/bad/SKILL.md", text.as_bytes())
            .unwrap();
        assert!(matches!(
            registry.reload(),
            Err(SkillError::InvalidJson(_, _))
        ));
        assert_eq!(registry.catalog().skills().len(), 1);
    }
}

#[test]
fn catalog_budget_accounts_for_unicode_control_escaping() {
    let fs = Arc::new(MemFs::new());
    let front =
        serde_json::json!({"name":"large", "description":format!("x{}x", "\u{85}".repeat(11_000))});
    let text = format!("---\n{front}\n---\nbody");
    assert!(text.len() < MAX_SKILL_BYTES);
    fs.write_atomic("data/large/SKILL.md", text.as_bytes())
        .unwrap();
    assert!(matches!(
        FsSkillRegistry::new(fs).set_root("data"),
        Err(SkillError::TooLarge)
    ));
}

#[test]
fn exact_expanded_document_limit_is_accepted_without_truncation() {
    let fs = Arc::new(MemFs::new());
    let root = "root".repeat(40);
    let directory = format!("{root}/demo");
    let wrapper = "<skill_content name=\"demo\">\n".len() + "\n</skill_content>".len();
    let tail = "x".repeat(MAX_SKILL_BYTES - wrapper - directory.len());
    let text =
        format!("---\n{{\"name\":\"demo\",\"description\":\"ok\"}}\n---\n{{CUR_SKILL_DIR}}{tail}");
    let path = format!("{directory}/SKILL.md");
    fs.write_atomic(&path, text.as_bytes()).unwrap();
    let registry = FsSkillRegistry::new(fs.clone()).set_root(root).unwrap();
    let mut out = String::new();
    registry
        .load_document_into(&SkillId::new("demo"), &mut out)
        .unwrap();
    assert_eq!(out.len(), MAX_SKILL_BYTES);
    fs.write_atomic(&path, format!("{text}x").as_bytes())
        .unwrap();
    assert!(matches!(
        registry.load_document_into(&SkillId::new("demo"), &mut String::new()),
        Err(SkillError::TooLarge)
    ));
}
