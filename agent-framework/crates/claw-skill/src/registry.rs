//! Filesystem-backed skill registry.

use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError, RwLock, RwLockReadGuard, RwLockWriteGuard};

use claw_interface::{ClawFile, ClawFs, FsError};

use super::skill::{
    front_matter_sections, parse_front_matter, Skill, SkillError, SkillId, SkillManageMode,
};
use super::skill_set::SkillSet;

pub type SkillRegistryVersion = u32;

/// Maximum source document and rendered output size, in bytes.
pub const MAX_SKILL_BYTES: usize = 64 * 1024;
const MAX_SKILLS: usize = 64;
const MAX_SKILL_ID_BYTES: usize = 63;
const MAX_SKILL_ROOT_BYTES: usize = 191;
// Bounds field names, arrays and punctuation in both catalog representations.
const CATALOG_ENTRY_OVERHEAD_BYTES: usize = 512;
const DOCUMENT_OPEN_PREFIX: &str = "<skill_content name=\"";
const DOCUMENT_OPEN_SUFFIX: &str = "\">\n";
const DOCUMENT_CLOSE: &str = "\n</skill_content>";

/// A skill id is one portable directory component, never a path.
pub fn is_valid_skill_id(id: &str) -> bool {
    !id.is_empty()
        && id.len() <= MAX_SKILL_ID_BYTES
        && id
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || matches!(c, b'_' | b'-'))
}
const CUR_SKILL_DIR_PLACEHOLDER: &str = "{CUR_SKILL_DIR}";

/// Immutable point-in-time catalog view.
#[derive(Debug)]
pub struct CatalogSnapshot {
    version: SkillRegistryVersion,
    skills: Arc<[Skill]>,
}

impl CatalogSnapshot {
    pub(crate) fn empty() -> Self {
        Self {
            version: 0,
            skills: Arc::from([]),
        }
    }

    /// Build an owned catalog snapshot supplied by an external registry.
    pub fn from_skills(version: SkillRegistryVersion, skills: Vec<Skill>) -> Self {
        Self {
            version,
            skills: Arc::from(skills),
        }
    }

    /// Snapshot version, bumped by every successful registry reload.
    pub fn version(&self) -> SkillRegistryVersion {
        self.version
    }

    /// Skills sorted by id, with root priority already resolved.
    pub fn skills(&self) -> &[Skill] {
        &self.skills
    }

    /// Look up one skill by id.
    pub fn get(&self, id: &SkillId) -> Option<&Skill> {
        self.skills.iter().find(|skill| skill.id() == id)
    }
}

/// Shared skill catalog and document backend.
///
/// Implementations own discovery and document loading. [`SkillSet`] adds the
/// per-agent render buffers over this shared registry.
pub trait SkillRegistry: Send + Sync + 'static {
    /// Create a per-agent [`SkillSet`] projection backed by this registry.
    fn skill_set(self: Arc<Self>) -> SkillSet {
        let registry: Arc<dyn SkillRegistry> = Arc::new(ErasedSkillRegistry(self));
        SkillSet::from_registry(registry)
    }

    /// Return the current immutable catalog snapshot.
    fn catalog(&self) -> Arc<CatalogSnapshot>;

    /// Refresh the registry while preserving the previous snapshot on failure.
    fn reload(&self) -> Result<(), SkillError>;

    /// Render one activated skill document into `out`.
    fn load_document_into(&self, id: &SkillId, out: &mut String) -> Result<(), SkillError>;

    /// Validate an already staged writable package and refresh the shared catalog.
    fn publish(&self, id: &SkillId) -> Result<(), SkillError> {
        Err(SkillError::Readonly(id.clone()))
    }

    /// Remove a writable package and refresh the catalog, including SYSTEM fallback.
    /// Errors may follow partial removal; the caller must not replay automatically.
    fn remove(&self, id: &SkillId) -> Result<(), SkillError> {
        Err(SkillError::Readonly(id.clone()))
    }
}

struct ErasedSkillRegistry<R: SkillRegistry + ?Sized>(Arc<R>);

impl<R: SkillRegistry + ?Sized> SkillRegistry for ErasedSkillRegistry<R> {
    fn skill_set(self: Arc<Self>) -> SkillSet {
        SkillSet::from_registry(self)
    }

    fn catalog(&self) -> Arc<CatalogSnapshot> {
        self.0.catalog()
    }

    fn reload(&self) -> Result<(), SkillError> {
        self.0.reload()
    }

    fn load_document_into(&self, id: &SkillId, out: &mut String) -> Result<(), SkillError> {
        self.0.load_document_into(id, out)
    }

    fn publish(&self, id: &SkillId) -> Result<(), SkillError> {
        self.0.publish(id)
    }
    fn remove(&self, id: &SkillId) -> Result<(), SkillError> {
        self.0.remove(id)
    }
}

/// Empty registry used by agents without skill backing.
#[derive(Debug, Default)]
pub struct EmptySkillRegistry;

impl SkillRegistry for EmptySkillRegistry {
    fn skill_set(self: Arc<Self>) -> SkillSet {
        SkillSet::from_registry(self)
    }

    fn catalog(&self) -> Arc<CatalogSnapshot> {
        Arc::new(CatalogSnapshot::empty())
    }

    fn reload(&self) -> Result<(), SkillError> {
        Ok(())
    }

    fn load_document_into(&self, id: &SkillId, _out: &mut String) -> Result<(), SkillError> {
        Err(SkillError::NotFound(id.clone()))
    }
}

/// Filesystem-backed registry over one or more priority-ordered skill roots.
pub struct FsSkillRegistry<F: ClawFs> {
    pub(crate) filesystem: Arc<F>,
    pub(crate) writable_root: Option<String>,
    mutation: Mutex<()>,
    roots: Vec<String>,
    snapshot: RwLock<Arc<CatalogSnapshot>>,
    next_version: AtomicU32,
}

impl<F: ClawFs> FsSkillRegistry<F> {
    /// Create an empty registry builder.
    pub fn new(filesystem: Arc<F>) -> Self {
        Self {
            filesystem,
            writable_root: None,
            mutation: Mutex::new(()),
            roots: Vec::new(),
            snapshot: RwLock::new(Arc::new(CatalogSnapshot::empty())),
            next_version: AtomicU32::new(1),
        }
    }

    /// Set the only writable root before adding discovery roots. With this policy,
    /// root ownership overrides front-matter manage_mode (DATA before SYSTEM).
    pub fn with_writable_root(mut self, root: impl Into<String>) -> Self {
        self.writable_root = Some(root.into());
        self
    }

    /// Append one skills root, rescan, and return the registry builder.
    ///
    /// Add roots in priority order, e.g. DATA before SYSTEM.
    pub fn set_root(mut self, root: impl Into<String>) -> Result<Self, SkillError> {
        let root = root.into();
        if root.is_empty() || root.len() > MAX_SKILL_ROOT_BYTES {
            return Err(SkillError::TooLarge);
        }
        if !self.roots.contains(&root) {
            self.roots.push(root);
        }
        let snapshot = self.scan_catalog_next_version()?;
        *self.write_snapshot() = Arc::new(snapshot);
        Ok(self)
    }

    /// Create a per-agent [`SkillSet`] projection backed by this registry.
    pub fn skill_set(self: &Arc<Self>) -> SkillSet
    where
        F: 'static,
    {
        let registry: Arc<dyn SkillRegistry> = self.clone();
        SkillSet::from_registry(registry)
    }

    pub(crate) fn catalog(&self) -> Arc<CatalogSnapshot> {
        Arc::clone(&self.read_snapshot())
    }

    pub(crate) fn reload(&self) -> Result<(), SkillError> {
        let _guard = self.lock_mutation()?;
        self.reload_unlocked()
    }

    pub(crate) fn lock_mutation(&self) -> Result<MutexGuard<'_, ()>, SkillError> {
        self.mutation.try_lock().map_err(|_| SkillError::Busy)
    }

    pub(crate) fn reload_unlocked(&self) -> Result<(), SkillError> {
        let snapshot = self.scan_catalog_next_version()?;
        *self.write_snapshot() = Arc::new(snapshot);
        Ok(())
    }

    pub(crate) fn load_document_into(
        &self,
        id: &SkillId,
        out: &mut String,
    ) -> Result<(), SkillError> {
        let _guard = self.lock_mutation()?;
        let snapshot = self.catalog();
        let skill = snapshot
            .get(id)
            .ok_or_else(|| SkillError::NotFound(id.clone()))?;
        let skill_dir = skill_directory_path(&skill.root, id.as_str());
        let path = format!("{skill_dir}/SKILL.md");
        let text = read_head(self.filesystem.as_ref(), id, &path)?;
        let (_, body) = front_matter_sections(id, &text)?;
        let body = body.trim();
        // Check the expanded size before allocating or mutating the caller's buffer.
        let count = body.matches(CUR_SKILL_DIR_PLACEHOLDER).count();
        let expanded = body.len() - count * CUR_SKILL_DIR_PLACEHOLDER.len()
            + count * skill_dir.len()
            + id.as_str().len()
            + DOCUMENT_OPEN_PREFIX.len()
            + DOCUMENT_OPEN_SUFFIX.len()
            + DOCUMENT_CLOSE.len();
        if out.len().saturating_add(expanded) > MAX_SKILL_BYTES {
            return Err(SkillError::TooLarge);
        }
        append_wrapped_document(id, body, &skill_dir, out);
        Ok(())
    }

    fn scan_catalog_next_version(&self) -> Result<CatalogSnapshot, SkillError> {
        let version = self.next_version.fetch_add(1, Ordering::Relaxed);
        scan_catalog(
            self.filesystem.as_ref(),
            &self.roots,
            self.writable_root.as_deref(),
            version,
        )
    }

    fn read_snapshot(&self) -> RwLockReadGuard<'_, Arc<CatalogSnapshot>> {
        self.snapshot.read().unwrap_or_else(PoisonError::into_inner)
    }

    fn write_snapshot(&self) -> RwLockWriteGuard<'_, Arc<CatalogSnapshot>> {
        self.snapshot
            .write()
            .unwrap_or_else(PoisonError::into_inner)
    }
}

impl<F: ClawFs + 'static> SkillRegistry for FsSkillRegistry<F> {
    fn skill_set(self: Arc<Self>) -> SkillSet {
        SkillSet::from_registry(self)
    }

    fn catalog(&self) -> Arc<CatalogSnapshot> {
        FsSkillRegistry::catalog(self)
    }

    fn reload(&self) -> Result<(), SkillError> {
        FsSkillRegistry::reload(self)
    }

    fn load_document_into(&self, id: &SkillId, out: &mut String) -> Result<(), SkillError> {
        FsSkillRegistry::load_document_into(self, id, out)
    }

    fn publish(&self, id: &SkillId) -> Result<(), SkillError> {
        self.publish_package(id)
    }
    fn remove(&self, id: &SkillId) -> Result<(), SkillError> {
        self.remove_package(id)
    }
}

fn scan_catalog<F: ClawFs>(
    filesystem: &F,
    roots: &[String],
    writable_root: Option<&str>,
    version: SkillRegistryVersion,
) -> Result<CatalogSnapshot, SkillError> {
    let mut skills = Vec::new();
    let mut catalog_bytes = 0usize;
    for root in roots {
        let names = match filesystem.list_dir(root) {
            Ok(names) => names,
            Err(FsError::NotFound) => continue,
            Err(error) => return Err(SkillError::ScanFailed(root.clone(), error)),
        };
        for name in names {
            if name.starts_with('.') {
                continue;
            }
            let id = SkillId::new(name);
            if skills.iter().any(|skill: &Skill| skill.id() == &id) {
                continue;
            }
            let path = skill_document_path(root, id.as_str());
            if !filesystem.exists(&path) {
                continue;
            }
            if !is_valid_skill_id(id.as_str()) {
                return Err(SkillError::InvalidId(id));
            }
            let head = read_head(filesystem, &id, &path)?;
            let mut skill = parse_front_matter(id, root, &head)?;
            if let Some(writable) = writable_root {
                skill.set_manage_mode(if root == writable {
                    SkillManageMode::Runtime
                } else {
                    SkillManageMode::Readonly
                });
            }
            // Bound aggregate metadata as well as the number of entries. Include
            // JSON escaping and field/array punctuation before retaining strings.
            let metadata = skill.metadata();
            let fields = [
                skill.id().as_str(),
                skill.name(),
                skill.description(),
                skill.file(),
                skill.author().unwrap_or(""),
            ];
            let bytes = fields
                .into_iter()
                .chain(metadata.category().iter().map(String::as_str))
                .chain(metadata.peripherals().iter().map(String::as_str))
                .chain(metadata.tags().iter().map(String::as_str))
                .map(|text| {
                    3 + text
                        .chars()
                        .map(|c| match c {
                            c if c.is_control() => 6,
                            '"' | '\\' => 2,
                            _ => c.len_utf8(),
                        })
                        .sum::<usize>()
                })
                .sum::<usize>();
            catalog_bytes = catalog_bytes
                .saturating_add(bytes)
                .saturating_add(CATALOG_ENTRY_OVERHEAD_BYTES);
            if skills.len() >= MAX_SKILLS || catalog_bytes > MAX_SKILL_BYTES {
                return Err(SkillError::TooLarge);
            }
            skills.push(skill);
        }
    }
    skills.sort_by(|left, right| left.id().cmp(right.id()));
    Ok(CatalogSnapshot {
        version,
        skills: Arc::from(skills),
    })
}

fn skill_document_path(root: &str, id: &str) -> String {
    format!("{}/SKILL.md", skill_directory_path(root, id))
}

fn skill_directory_path(root: &str, id: &str) -> String {
    format!("{}/{}", root.trim_end_matches('/'), id)
}

fn append_wrapped_document(id: &SkillId, body: &str, skill_dir: &str, out: &mut String) {
    out.push_str(DOCUMENT_OPEN_PREFIX);
    append_xml_attribute_escaped(id.as_str(), out);
    out.push_str(DOCUMENT_OPEN_SUFFIX);
    append_with_cur_skill_dir_expanded(body.trim(), skill_dir, out);
    out.push_str(DOCUMENT_CLOSE);
}

fn append_with_cur_skill_dir_expanded(body: &str, skill_dir: &str, out: &mut String) {
    let mut pieces = body.split(CUR_SKILL_DIR_PLACEHOLDER);
    if let Some(first) = pieces.next() {
        out.push_str(first);
    }
    for piece in pieces {
        out.push_str(skill_dir);
        out.push_str(piece);
    }
}

fn append_xml_attribute_escaped(text: &str, out: &mut String) {
    for ch in text.chars() {
        match ch {
            '&' => out.push_str("&amp;"),
            '"' => out.push_str("&quot;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '\'' => out.push_str("&apos;"),
            _ => out.push(ch),
        }
    }
}

fn read_head<F: ClawFs>(filesystem: &F, id: &SkillId, path: &str) -> Result<String, SkillError> {
    let read_failed = |error| SkillError::ReadFailed(id.clone(), error);
    let mut file = filesystem.open(path).map_err(read_failed)?;
    let size = file.size().map_err(read_failed)?;
    if size > MAX_SKILL_BYTES as u64 {
        return Err(SkillError::TooLarge);
    }
    let bytes = file.read_exact_at(0, size as usize).map_err(read_failed)?;
    String::from_utf8(bytes).map_err(|_| SkillError::InvalidUtf8(id.clone()))
}
