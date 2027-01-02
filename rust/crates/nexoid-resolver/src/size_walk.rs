//! Symlink-safe, cancellable iterative filesystem size walker.
//!
//! Uses `std::fs::symlink_metadata` (`lstat` on POSIX) and `std::fs::read_dir`
//! with zero `unsafe` blocks, never follows symlinks, and checks an optional
//! [`AtomicBool`] cancellation flag on every directory and entry.

use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};

/// Computes total byte size of regular files and item count under `path`.
///
/// Returns `(total_bytes, item_count)`. Symlinks are counted as `1` item with
/// `0` bytes and are never traversed.
#[must_use]
pub fn compute_path_size(path: &Path, cancel: Option<&AtomicBool>) -> (i64, i32) {
    compute_path_size_with_flag(path, || {
        cancel.is_some_and(|c| c.load(Ordering::Relaxed))
    })
}

/// Computes total byte size and item count under `path` with a custom cancellation predicate.
#[must_use]
pub fn compute_path_size_with_flag<F>(path: &Path, is_canceled: F) -> (i64, i32)
where
    F: Fn() -> bool,
{
    if path.as_os_str().is_empty() || is_canceled() {
        return (0, 0);
    }
    let Ok(root_meta) = std::fs::symlink_metadata(path) else {
        return (0, 0);
    };
    if root_meta.file_type().is_symlink() {
        return (0, 1);
    }
    if !root_meta.file_type().is_dir() {
        return (i64::try_from(root_meta.len()).unwrap_or(i64::MAX), 1);
    }

    let mut total: i64 = 0;
    let mut count: i32 = 0;
    let mut stack: Vec<PathBuf> = Vec::with_capacity(64);
    stack.push(path.to_path_buf());

    while let Some(cur_dir) = stack.pop() {
        if is_canceled() {
            break;
        }
        let Ok(entries) = std::fs::read_dir(&cur_dir) else {
            continue;
        };
        for entry in entries.filter_map(Result::ok) {
            if is_canceled() {
                break;
            }
            let child_path = entry.path();
            let Ok(meta) = std::fs::symlink_metadata(&child_path) else {
                continue;
            };
            let ft = meta.file_type();
            if ft.is_dir() && !ft.is_symlink() {
                stack.push(child_path);
            } else {
                if ft.is_file() {
                    total = total.saturating_add(i64::try_from(meta.len()).unwrap_or(i64::MAX));
                }
                count = count.saturating_add(1);
            }
        }
    }

    (total, count)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    #[test]
    fn sums_regular_files_and_skips_symlink_loops() {
        let dir = std::env::temp_dir().join(format!("nexoid_size_walk_{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(dir.join("sub")).unwrap();
        fs::write(dir.join("a.bin"), b"12345").unwrap();
        fs::write(dir.join("sub/b.bin"), b"1234567890").unwrap();
        #[cfg(unix)]
        std::os::unix::fs::symlink(&dir, dir.join("sub/loop_link")).unwrap();

        let (bytes, items) = compute_path_size(&dir, None);
        assert_eq!(bytes, 15);
        assert_eq!(items, 3);

        let canceled = AtomicBool::new(true);
        let (c_bytes, c_items) = compute_path_size(&dir, Some(&canceled));
        assert_eq!(c_bytes, 0);
        assert_eq!(c_items, 0);

        let _ = fs::remove_dir_all(&dir);
    }
}
