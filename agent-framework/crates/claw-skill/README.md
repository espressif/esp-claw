# claw-skill

Filesystem-backed skill catalog and one-shot document activation for ESP-Claw.

A skill lives at `<root>/<id>/SKILL.md`. `FsSkillRegistry` scans one or more
priority-ordered roots and keeps a metadata catalog snapshot in memory. On
activation, `SkillSet` reads the document and returns an owned `SkillDocument`
for that use.

## `SKILL.md`

The front-matter is JSON fenced by `---`:

```text
---
{
  "name": "light_switch",
  "description": "Turn a board light on or off.",
  "metadata": {
    "manage_mode": "readonly"
  }
}
---
# Light switch
Use the appropriate Lua module to control the light ...
```

Required top-level fields: `name` and `description`. `author` and `metadata` are
optional. `metadata.manage_mode` accepts `readonly` or `runtime`; device
runtime derives package ownership from its explicitly configured writable root. `metadata.category`,
`metadata.peripherals`, and `metadata.tags` are parsed and retained.

## API Shape

| Type | Role |
|------|------|
| `FsSkillRegistry` | FS-backed catalog source. Build with `FsSkillRegistry::<F>::new(fs).with_writable_root(data).set_root(data)?.set_root(system)?`; roots are priority ordered. |
| `SkillRegistry` | Shared discovery, document loading and package publication/removal. |
| `CatalogSnapshot` | Immutable versioned catalog with `Arc<[Skill]>`. Internal registry scans swap in a new snapshot. |
| `Skill` | One catalog row: id/name/description/author/metadata/document file. |
| `SkillSet` | Per-agent cache and tool surface: `catalog_context()`, `list_skill()`, `activate_skill()`, `activate_skills()`, `reload()`. |
| `SkillDocument` | Owned activated document snapshot. |

## Usage

This example stages a Skill in an in-memory filesystem, builds the catalog, and
activates the Skill.

```rust
use std::sync::Arc;

use claw_interface::{ClawFs, MemFs};
use claw_skill::{FsSkillRegistry, SkillId};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let filesystem = Arc::new(MemFs::new());
    filesystem.write_atomic(
        "/data/skills/light_switch/SKILL.md",
        br#"---
{"name":"light_switch","description":"Turn a board light on or off."}
---
# Light switch
Use the board's Lua module to control the light.
"#,
    )?;

    let registry = Arc::new(
        FsSkillRegistry::new(filesystem)
            .with_writable_root("/data/skills")
            .set_root("/data/skills")?
            .set_root("/system/skills")?,
    );
    let mut skills = registry.skill_set();

    println!("{}", skills.catalog_context());
    println!("{}", skills.list_skill()?);

    let document = skills.activate_skill(&SkillId::new("light_switch"))?;
    println!("{}", document.content());
    Ok(())
}
```

`activate_skill()` strips front-matter, expands `{CUR_SKILL_DIR}`, and wraps the
body as:

```xml
<skill_content name="light_switch">
...
</skill_content>
```

`activate_skills()` renders several documents in request order, skipping
duplicate ids, within one shared `MAX_SKILL_BYTES` budget. It returns the
rendered documents together with each failed id and its error, so one missing
skill does not discard the others.

## Notes

- Callers stage package files in DATA. The registry publishes staged packages
  into the catalog and can remove DATA packages from disk.
- DATA roots should be added before SYSTEM roots so user-installed skills shadow
  firmware-baked skills with the same id.
- `SkillSet` owns reusable `catalog_buffer` and `document_buffer`. Share one
  `SkillSet` between the context provider and skill tools, typically behind a
  mutex, so both paths use the same buffers.
- `reload()` re-scans the registry roots after external filesystem changes; a
  failed reload leaves the previous snapshot in place.

## Firmware ownership

AgentSystem exposes the same `Arc<dyn SkillRegistry>` used by all Agent projections.
The C ABI and Lua `skill` module borrow that service; no C registry or legacy adapter
is involved. Successful `publish/remove` refreshes the shared snapshot immediately.
Use `reload` after changes made outside these APIs. Only the explicitly configured
DATA root is writable; SYSTEM fallback remains available after deleting an override.

Documents and expanded output are bounded to 64 KiB. Catalogs allow at most 64 entries
and bounded aggregate escaped metadata. Oversized inputs fail explicitly; a failed
scan preserves the last snapshot. Mutations serialize with document reads and return
Busy when another operation is active. Deletion can fail after partial changes;
the registry attempts one refresh and callers must not automatically replay it.

The ESP-IDF filesystem removes directory trees with a heap-backed traversal
limited to 32 directory levels, avoiding recursive task-stack growth and POSIX
functions unavailable in the FATFS/SD VFS. Exceeding this limit is a removal
failure and can follow partial deletion.
