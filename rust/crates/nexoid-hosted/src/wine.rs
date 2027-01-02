//! Symlink-safe Wine/Proton prefix scanning and native Linux game save discovery.

use std::collections::HashSet;
use std::path::{Path, PathBuf};

use crate::model::{HostedNoteKind, HostedPathCategory, HostedPathEntry};
use crate::parsers::{clean_abs, clean_home, clean_path, is_inside_home, normalize_alnum};

/// Returns `true` if `path` is a real (non-symlink) directory containing at least one entry.
#[must_use]
pub fn is_dir_non_empty_real(path: &Path) -> bool {
    let Ok(meta) = std::fs::symlink_metadata(path) else {
        return false;
    };
    if !meta.file_type().is_dir() || meta.file_type().is_symlink() {
        return false;
    }
    std::fs::read_dir(path)
        .ok()
        .and_then(|mut it| it.next())
        .is_some()
}

/// Appends `path` to `out` if it is inside `home_dir`, non-symlink, non-empty (when dir), and unique.
pub fn add_hosted_path_if_non_empty(
    path: &str,
    category: HostedPathCategory,
    default_selected: bool,
    note_kind: HostedNoteKind,
    home_dir: &str,
    out: &mut Vec<HostedPathEntry>,
) {
    let cleaned = clean_abs(path);
    if !is_inside_home(&cleaned, home_dir) {
        return;
    }
    let p = Path::new(&cleaned);
    let Ok(meta) = std::fs::symlink_metadata(p) else {
        return;
    };
    if meta.file_type().is_symlink() {
        return;
    }
    let is_dir = meta.file_type().is_dir();
    if is_dir && !is_dir_non_empty_real(p) {
        return;
    }
    if out.iter().any(|existing| existing.path == cleaned) {
        return;
    }
    out.push(HostedPathEntry {
        path: cleaned,
        category,
        is_directory: is_dir,
        default_selected,
        note_kind,
    });
}

fn is_windows_boilerplate_dir(name_lower: &str) -> bool {
    matches!(
        name_lower,
        "microsoft"
            | "windows"
            | "temp"
            | "dxvk"
            | "d3dscache"
            | "nvidia"
            | "nvidia corporation"
            | "amd"
            | "intel"
            | "mesa"
            | "vulkan"
            | "wine"
            | "packages"
            | "programs"
            | "publishers"
            | "comms"
            | "connecteddevicesplatform"
            | "application data"
            | "local settings"
            | "desktop"
            | "downloads"
            | "music"
            | "pictures"
            | "videos"
            | "templates"
            | "favorites"
            | "contacts"
            | "links"
            | "searches"
            | "my music"
            | "my pictures"
            | "my videos"
            | "my documents"
            | "start menu"
            | "sendto"
            | "recent"
            | "nethood"
            | "printhood"
            | "cookies"
            | "history"
            | "crashdumps"
            | "unity"
            | "unrealengine"
    )
}

fn is_real_child_inside_prefix(candidate: &Path, canonical_prefix: &str) -> bool {
    let Ok(meta) = std::fs::symlink_metadata(candidate) else {
        return false;
    };
    if !meta.file_type().is_dir() || meta.file_type().is_symlink() {
        return false;
    }
    let Ok(canon) = std::fs::canonicalize(candidate) else {
        return false;
    };
    let clean_canon = clean_path(&canon.to_string_lossy());
    clean_canon.starts_with(&format!("{canonical_prefix}/"))
}

fn sorted_child_dirs(dir: &Path) -> Vec<PathBuf> {
    let Ok(entries) = std::fs::read_dir(dir) else {
        return Vec::new();
    };
    let mut dirs: Vec<PathBuf> = entries
        .filter_map(Result::ok)
        .map(|e| e.path())
        .filter(|p| {
            std::fs::symlink_metadata(p)
                .map(|m| m.file_type().is_dir() && !m.file_type().is_symlink())
                .unwrap_or(false)
        })
        .collect();
    dirs.sort();
    dirs
}

fn descend_single_vendor_dir(dir_path: &Path, canonical_prefix: &str) -> PathBuf {
    let Ok(entries) = std::fs::read_dir(dir_path) else {
        return dir_path.to_path_buf();
    };
    let mut real_subdirs = Vec::new();
    let mut has_files = false;
    for entry in entries.filter_map(Result::ok) {
        let p = entry.path();
        let Ok(meta) = std::fs::symlink_metadata(&p) else {
            continue;
        };
        if meta.file_type().is_symlink() {
            continue;
        }
        if meta.file_type().is_dir() {
            if is_real_child_inside_prefix(&p, canonical_prefix) {
                real_subdirs.push(p);
            }
        } else {
            has_files = true;
        }
    }
    if !has_files && real_subdirs.len() == 1 {
        real_subdirs.remove(0)
    } else {
        dir_path.to_path_buf()
    }
}

/// Safely scans a Wine/Proton prefix's `drive_c/users/*` for real per-app AppData
/// config/save folders and safe GPU/Temp caches without ever following symlinks out.
pub fn scan_wine_prefix_user_data(
    prefix_dir: &str,
    home_dir: &str,
    out: &mut Vec<HostedPathEntry>,
) {
    let home = clean_home(home_dir);
    let pfx_path = Path::new(prefix_dir);
    let Ok(pfx_meta) = std::fs::symlink_metadata(pfx_path) else {
        return;
    };
    if !pfx_meta.file_type().is_dir() || pfx_meta.file_type().is_symlink() {
        return;
    }
    let Ok(canon) = std::fs::canonicalize(pfx_path) else {
        return;
    };
    let canonical_pfx = clean_path(&canon.to_string_lossy());
    if canonical_pfx.is_empty() || !is_inside_home(&canonical_pfx, &home) {
        return;
    }

    let users_dir = PathBuf::from(format!("{canonical_pfx}/drive_c/users"));
    if !is_real_child_inside_prefix(&users_dir, &canonical_pfx) {
        return;
    }

    for user_root in sorted_child_dirs(&users_dir) {
        let uname = user_root
            .file_name()
            .and_then(|n| n.to_str())
            .unwrap_or("")
            .to_ascii_lowercase();
        if matches!(uname.as_str(), "public" | "default" | "all users") {
            continue;
        }
        if !is_real_child_inside_prefix(&user_root, &canonical_pfx) {
            continue;
        }
        let user_root_str = user_root.to_string_lossy();

        // 1. Safe GPU & Temp caches inside the Wine/Proton prefix
        let local_app_data = PathBuf::from(format!("{user_root_str}/AppData/Local"));
        if is_real_child_inside_prefix(&local_app_data, &canonical_pfx) {
            for (sub, note) in [
                ("dxvk", HostedNoteKind::WineDxvkCache),
                ("D3DSCache", HostedNoteKind::WineD3dCache),
                ("Temp", HostedNoteKind::WineTempCache),
            ] {
                let candidate = local_app_data.join(sub);
                if is_real_child_inside_prefix(&candidate, &canonical_pfx) {
                    add_hosted_path_if_non_empty(
                        &candidate.to_string_lossy(),
                        HostedPathCategory::Cache,
                        true,
                        note,
                        &home,
                        out,
                    );
                }
            }
        }

        // 2. Per-app Config & Save folders inside AppData/{LocalLow,Roaming,Local}
        for rel in ["AppData/LocalLow", "AppData/Roaming", "AppData/Local"] {
            let ad_root = user_root.join(rel);
            if !is_real_child_inside_prefix(&ad_root, &canonical_pfx) {
                continue;
            }
            for sub in sorted_child_dirs(&ad_root) {
                let sub_low = sub
                    .file_name()
                    .and_then(|n| n.to_str())
                    .unwrap_or("")
                    .to_ascii_lowercase();
                if is_windows_boilerplate_dir(&sub_low) {
                    continue;
                }
                if !is_real_child_inside_prefix(&sub, &canonical_pfx) || !is_dir_non_empty_real(&sub)
                {
                    continue;
                }
                let leaf = descend_single_vendor_dir(&sub, &canonical_pfx);
                add_hosted_path_if_non_empty(
                    &leaf.to_string_lossy(),
                    HostedPathCategory::Config,
                    false,
                    HostedNoteKind::WineAppData,
                    &home,
                    out,
                );
            }
        }

        // 3. Real (non-symlink!) Documents/My Games/<Game> and Saved Games/<Game>
        for rel in ["Documents/My Games", "Saved Games"] {
            let ds_root = user_root.join(rel);
            if !is_real_child_inside_prefix(&ds_root, &canonical_pfx) {
                continue;
            }
            for sub in sorted_child_dirs(&ds_root) {
                let sub_low = sub
                    .file_name()
                    .and_then(|n| n.to_str())
                    .unwrap_or("")
                    .to_ascii_lowercase();
                if is_windows_boilerplate_dir(&sub_low) {
                    continue;
                }
                if !is_real_child_inside_prefix(&sub, &canonical_pfx) || !is_dir_non_empty_real(&sub)
                {
                    continue;
                }
                add_hosted_path_if_non_empty(
                    &sub.to_string_lossy(),
                    HostedPathCategory::Config,
                    false,
                    HostedNoteKind::WineDocSaves,
                    &home,
                    out,
                );
            }
        }
    }
}

/// Discovers native Linux Unity3D and Godot save folders matching the hosted game.
pub fn resolve_native_linux_game_saves(
    app_name: &str,
    hosted_install_dir: &str,
    home: &str,
    out: &mut Vec<HostedPathEntry>,
) {
    let mut match_keys: HashSet<String> = HashSet::new();
    let name_norm = normalize_alnum(app_name);
    if name_norm.len() >= 4 {
        match_keys.insert(name_norm);
    }
    if !hosted_install_dir.is_empty() {
        if let Some(fname) = Path::new(hosted_install_dir)
            .file_name()
            .and_then(|n| n.to_str())
        {
            let dir_norm = normalize_alnum(fname);
            if dir_norm.len() >= 4 {
                match_keys.insert(dir_norm);
            }
        }
    }
    if match_keys.is_empty() {
        return;
    }

    let unity_root = PathBuf::from(format!("{home}/.config/unity3d"));
    for vendor in sorted_child_dirs(&unity_root) {
        for game in sorted_child_dirs(&vendor) {
            let gname = game.file_name().and_then(|n| n.to_str()).unwrap_or("");
            if match_keys.contains(&normalize_alnum(gname)) {
                add_hosted_path_if_non_empty(
                    &game.to_string_lossy(),
                    HostedPathCategory::Config,
                    false,
                    HostedNoteKind::NativeUnitySave,
                    home,
                    out,
                );
            }
        }
    }

    let godot_root = PathBuf::from(format!("{home}/.local/share/godot/app_userdata"));
    for game in sorted_child_dirs(&godot_root) {
        let gname = game.file_name().and_then(|n| n.to_str()).unwrap_or("");
        if match_keys.contains(&normalize_alnum(gname)) {
            add_hosted_path_if_non_empty(
                &game.to_string_lossy(),
                HostedPathCategory::Config,
                false,
                HostedNoteKind::NativeGodotSave,
                home,
                out,
            );
        }
    }
}
