//! Bounded directory removal over the POSIX subset implemented by ESP-IDF.
use claw_interface::FsError;
use std::fs::{self, ReadDir};
use std::path::{Path, PathBuf};

const MAX_DIRECTORY_DEPTH: usize = 32;
struct Directory {
    path: PathBuf,
    entries: ReadDir,
}

fn metadata(path: &Path) -> std::io::Result<fs::Metadata> {
    // FATFS/SD VFS has no symlinks. std::fs::remove_dir_all and DirEntry::metadata
    // use lstat, which ESP-IDF does not export. Host tests retain symlink safety.
    #[cfg(target_os = "espidf")]
    {
        fs::metadata(path)
    }
    #[cfg(not(target_os = "espidf"))]
    {
        fs::symlink_metadata(path)
    }
}

pub(crate) fn remove_tree(path: &Path) -> Result<(), FsError> {
    match metadata(path) {
        Ok(meta) if meta.is_dir() => (),
        Ok(_) => return fs::remove_file(path).map_err(FsError::from),
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => return Ok(()),
        Err(error) => return Err(error.into()),
    }
    let mut stack = vec![Directory {
        path: path.to_owned(),
        entries: fs::read_dir(path)?,
    }];
    while let Some(directory) = stack.last_mut() {
        match directory.entries.next() {
            Some(entry) => {
                let child = entry?.path();
                if metadata(&child)?.is_dir() {
                    if stack.len() >= MAX_DIRECTORY_DEPTH {
                        return Err(FsError::io_message("skill directory depth limit exceeded"));
                    }
                    let entries = fs::read_dir(&child)?;
                    stack.push(Directory {
                        path: child,
                        entries,
                    });
                } else {
                    fs::remove_file(&child)?;
                }
            }
            None => {
                if let Some(Directory { path, entries }) = stack.pop() {
                    drop(entries); // Release the VFS directory before removing it.
                    fs::remove_dir(path)?;
                }
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    struct Temp(PathBuf);
    impl Temp {
        fn new() -> Self {
            let path = std::env::temp_dir().join(format!(
                "claw-fs-tree-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            fs::create_dir_all(&path).unwrap();
            Self(path)
        }
    }
    impl Drop for Temp {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    #[test]
    fn nested_removal_is_idempotent_and_keeps_siblings() {
        let temp = Temp::new();
        let package = temp.0.join("package");
        fs::create_dir_all(package.join("scripts/deep")).unwrap();
        fs::write(package.join("scripts/deep/a.bin"), b"binary\0data").unwrap();
        fs::write(temp.0.join("sibling"), b"keep").unwrap();
        remove_tree(&package).unwrap();
        remove_tree(&package).unwrap();
        assert!(!package.exists());
        assert_eq!(fs::read(temp.0.join("sibling")).unwrap(), b"keep");
    }

    #[test]
    fn excessive_depth_fails_without_call_stack_recursion() {
        let temp = Temp::new();
        let mut deep = temp.0.clone();
        for _ in 0..MAX_DIRECTORY_DEPTH {
            deep.push("nested");
        }
        fs::create_dir_all(&deep).unwrap();
        fs::write(deep.join("keep"), b"keep").unwrap();
        assert!(remove_tree(&temp.0).is_err());
        assert!(deep.join("keep").exists());
    }

    #[cfg(unix)]
    #[test]
    fn host_backend_does_not_follow_symbolic_links() {
        let temp = Temp::new();
        let package = temp.0.join("package");
        fs::create_dir(&package).unwrap();
        fs::write(temp.0.join("keep"), b"keep").unwrap();
        std::os::unix::fs::symlink(&temp.0, package.join("outside")).unwrap();
        remove_tree(&package).unwrap();
        assert!(temp.0.join("keep").exists());
    }
}
