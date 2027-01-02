//! Main orphan leftover scanner and host environment filesystem/`/proc` capturer.

use std::collections::{HashMap, HashSet};
use std::os::unix::fs::PermissionsExt;
use std::path::Path;

use nexoid_resolver::{clean_abs, is_protected_path};

use crate::launchers::{resolve_symlink_target_abs, scan_broken_launchers};
use crate::model::{
    EnvCaptureReq, EnvSnapshotData, OrphanCandidate, OrphanCategory, OrphanReasonKind,
    OrphanScanReq,
};
use crate::rules::{
    is_flatpak_browser_stub_dir, is_plasma_override_file, is_system_owned_entry, normalize_stem,
    SoftwareIndex,
};

fn collect_subdirs(dir: &Path, out: &mut HashSet<String>) {
    let Ok(entries) = std::fs::read_dir(dir) else {
        return;
    };
    for entry in entries.filter_map(Result::ok) {
        if entry.path().is_dir() {
            if let Ok(name) = entry.file_name().into_string() {
                out.insert(name);
            }
        }
    }
}

fn collect_executables(dir: &Path, out: &mut HashSet<String>) {
    let Ok(entries) = std::fs::read_dir(dir) else {
        return;
    };
    for entry in entries.filter_map(Result::ok) {
        let p = entry.path();
        if let Ok(meta) = std::fs::metadata(&p) {
            if meta.is_file() && (meta.permissions().mode() & 0o111) != 0 {
                if let Some(name) = p.file_name().and_then(|n| n.to_str()) {
                    out.insert(name.to_lowercase());
                }
            }
        }
    }
}

fn collect_desktop_stems(dir: &Path, out: &mut HashSet<String>) {
    let Ok(entries) = std::fs::read_dir(dir) else {
        return;
    };
    for entry in entries.filter_map(Result::ok) {
        let p = entry.path();
        if !p.is_file() {
            continue;
        }
        let Some(fname) = p.file_name().and_then(|n| n.to_str()) else {
            continue;
        };
        let low = fname.to_lowercase();
        let Some(stem) = low.strip_suffix(".desktop") else {
            continue;
        };
        out.insert(stem.to_string());
        if let Some(tail) = stem.rsplit('.').next() {
            if tail.chars().count() >= 3 {
                out.insert(tail.to_string());
            }
        }
    }
}

/// Captures Flatpaks, `PATH` executables, `.desktop` stems, and `/proc` processes.
#[must_use]
pub fn capture_environment_fs(req: &EnvCaptureReq) -> EnvSnapshotData {
    let home = clean_abs(&req.home_dir);
    let mut flatpak_ids = HashSet::new();
    let mut flatpak_runtimes = HashSet::new();
    collect_subdirs(Path::new("/var/lib/flatpak/app"), &mut flatpak_ids);
    collect_subdirs(
        &Path::new(&home).join(".local/share/flatpak/app"),
        &mut flatpak_ids,
    );
    collect_subdirs(Path::new("/var/lib/flatpak/runtime"), &mut flatpak_runtimes);
    collect_subdirs(
        &Path::new(&home).join(".local/share/flatpak/runtime"),
        &mut flatpak_runtimes,
    );

    let mut bin_dirs = HashSet::new();
    let mut add_bin_dir = |d: &str| {
        if d.is_empty() {
            return;
        }
        if let Ok(canon) = std::fs::canonicalize(d) {
            bin_dirs.insert(canon);
        }
    };
    add_bin_dir("/usr/bin");
    add_bin_dir("/usr/local/bin");
    add_bin_dir(&format!("{home}/.local/bin"));
    add_bin_dir(&format!("{home}/.opencode/bin"));
    for seg in req.path_env.split(':').filter(|s| !s.is_empty()) {
        add_bin_dir(seg);
    }
    let mut installed_execs = HashSet::new();
    for d in &bin_dirs {
        collect_executables(d, &mut installed_execs);
    }

    let mut desktop_stems = HashSet::new();
    for d in [
        "/usr/share/applications".to_string(),
        "/usr/local/share/applications".to_string(),
        format!("{home}/.local/share/applications"),
        "/var/lib/flatpak/exports/share/applications".to_string(),
        format!("{home}/.local/share/flatpak/exports/share/applications"),
    ] {
        collect_desktop_stems(Path::new(&d), &mut desktop_stems);
    }

    let running_processes = match &req.preloaded_running_processes {
        Some(list) => list.clone(),
        None => nexoid_proc::collect_user_running_process_names(req.uid),
    };

    EnvSnapshotData {
        populated: true,
        installed_flatpak_ids: flatpak_ids.into_iter().collect(),
        installed_flatpak_runtimes: flatpak_runtimes.into_iter().collect(),
        installed_xbps_packages: req.preloaded_xbps_packages.clone().unwrap_or_default(),
        installed_executables: installed_execs.into_iter().collect(),
        all_desktop_stems: desktop_stems.into_iter().collect(),
        running_process_names: running_processes,
    }
}

/// Runs the 5-stage orphan leftover, dangling symlink, and broken launcher scan.
#[must_use]
pub fn scan_orphans(req: &OrphanScanReq) -> Vec<OrphanCandidate> {
    let home = clean_abs(&req.home_dir);
    let sw_index = SoftwareIndex::build(&req.installed_apps, &req.env);

    let mut claimed_paths: HashSet<String> = HashSet::new();
    let mut claimed_ancestors: HashSet<String> = HashSet::new();
    let mut add_claimed_path = |abs_path: &str| {
        let cleaned = clean_abs(abs_path);
        if cleaned.is_empty() || !claimed_paths.insert(cleaned.clone()) {
            return;
        }
        let mut cur = cleaned.as_str();
        while let Some(slash) = cur.rfind('/') {
            if slash == 0 {
                break;
            }
            let parent = &cur[..slash];
            if !claimed_ancestors.insert(parent.to_string()) {
                break;
            }
            cur = parent;
        }
    };

    let mut active_flatpaks: HashSet<String> =
        req.env.installed_flatpak_ids.iter().cloned().collect();
    let mut active_flatpaks_lower: HashSet<String> = active_flatpaks
        .iter()
        .map(|s| s.to_lowercase())
        .collect();
    let flatpak_runtimes: HashSet<String> =
        req.env.installed_flatpak_runtimes.iter().cloned().collect();
    let installed_execs: HashSet<String> = req
        .env
        .installed_executables
        .iter()
        .map(|s| s.to_lowercase())
        .collect();

    for app in &req.installed_apps {
        if !app.flatpak_id.is_empty() {
            active_flatpaks.insert(app.flatpak_id.clone());
            active_flatpaks_lower.insert(app.flatpak_id.to_lowercase());
        }
        for p in &app.claimed_paths {
            add_claimed_path(p);
        }
    }

    // Cross-reference curated rules.json
    let mut uninstalled_curated: HashMap<String, String> = HashMap::new();
    for rule in &req.curated_rules {
        let rule_installed = rule
            .flatpak_ids
            .iter()
            .any(|fp| active_flatpaks_lower.contains(&fp.to_lowercase()))
            || rule.binaries.iter().any(|b| sw_index.matches(b))
            || rule.desktop_ids.iter().any(|d| sw_index.matches(d));

        let label = rule
            .binaries
            .first()
            .or_else(|| rule.desktop_ids.first())
            .or_else(|| rule.flatpak_ids.first())
            .cloned()
            .unwrap_or_default();

        for rel in &rule.entry_relative_paths {
            let abs = clean_abs(&format!("{home}/{rel}"));
            if rule_installed {
                add_claimed_path(&abs);
            } else if !label.is_empty() {
                uninstalled_curated.insert(abs, label.clone());
            }
        }
    }

    let is_claimed = |abs_path: &str| -> bool {
        let cleaned = clean_abs(abs_path);
        if claimed_paths.contains(&cleaned) || claimed_ancestors.contains(&cleaned) {
            return true;
        }
        let mut cur = cleaned.as_str();
        while let Some(slash) = cur.rfind('/') {
            if slash == 0 {
                break;
            }
            if claimed_paths.contains(&cur[..slash]) {
                return true;
            }
            cur = &cur[..slash];
        }
        false
    };

    let is_protected = |abs_path: &str| -> bool {
        is_protected_path(
            abs_path,
            &home,
            &req.appimage_root_dir,
            &req.protected_paths,
            false,
        )
    };

    let mut orphans: Vec<OrphanCandidate> = Vec::new();
    let mut seen_paths: HashSet<String> = HashSet::new();
    let mut add_orphan = |item: OrphanCandidate| {
        let key = clean_abs(&item.path);
        if seen_paths.insert(key) {
            orphans.push(item);
        }
    };

    // 1. Orphan Flatpak directories in ~/.var/app/
    let var_app_dir = Path::new(&home).join(".var/app");
    if let Ok(entries) = std::fs::read_dir(&var_app_dir) {
        let mut dirs: Vec<_> = entries.filter_map(Result::ok).map(|e| e.path()).collect();
        dirs.sort();
        for p in dirs {
            if !p.is_dir() {
                continue;
            }
            let Some(app_id) = p.file_name().and_then(|n| n.to_str()) else {
                continue;
            };
            if active_flatpaks.contains(app_id) || flatpak_runtimes.contains(app_id) {
                continue;
            }
            let abs_path = clean_abs(&p.to_string_lossy());
            if is_protected(&abs_path) {
                continue;
            }
            let is_stub = is_flatpak_browser_stub_dir(Path::new(&abs_path));
            add_orphan(OrphanCandidate {
                path: abs_path,
                app_hint: app_id.to_string(),
                category: OrphanCategory::Data,
                is_flatpak: true,
                is_browser_integration_stub: is_stub,
                is_broken_launcher: false,
                is_broken_symlink: false,
                is_directory: true,
                reason_kind: if is_stub {
                    OrphanReasonKind::FlatpakBrowserStub
                } else {
                    OrphanReasonKind::FlatpakNotInstalled
                },
                reason_arg: app_id.to_string(),
            });
        }
    }

    // 2. Orphan Flatpak per-app overrides
    let overrides_dir = Path::new(&home).join(".local/share/flatpak/overrides");
    if let Ok(entries) = std::fs::read_dir(&overrides_dir) {
        let mut files: Vec<_> = entries.filter_map(Result::ok).map(|e| e.path()).collect();
        files.sort();
        for p in files {
            if !p.is_file() {
                continue;
            }
            let Some(app_id) = p.file_name().and_then(|n| n.to_str()) else {
                continue;
            };
            if app_id == "global"
                || active_flatpaks.contains(app_id)
                || flatpak_runtimes.contains(app_id)
            {
                continue;
            }
            let abs_path = clean_abs(&p.to_string_lossy());
            if is_protected(&abs_path) {
                continue;
            }
            let is_stub = is_plasma_override_file(Path::new(&abs_path));
            add_orphan(OrphanCandidate {
                path: abs_path,
                app_hint: app_id.to_string(),
                category: OrphanCategory::FlatpakOverride,
                is_flatpak: true,
                is_browser_integration_stub: is_stub,
                is_broken_launcher: false,
                is_broken_symlink: false,
                is_directory: false,
                reason_kind: if is_stub {
                    OrphanReasonKind::PlasmaOverrideUninstalledBrowser
                } else {
                    OrphanReasonKind::FlatpakOverrideUninstalledApp
                },
                reason_arg: app_id.to_string(),
            });
        }
    }

    // 3. Orphan XDG leftovers & broken symlinks
    let xdg_roots = [
        (".config", OrphanCategory::Config),
        (".cache", OrphanCategory::Cache),
        (".local/state", OrphanCategory::State),
        (".local/share", OrphanCategory::Data),
    ];
    for &(rel_dir, category) in &xdg_roots {
        let dir_path = Path::new(&home).join(rel_dir);
        let Ok(entries) = std::fs::read_dir(&dir_path) else {
            continue;
        };
        let mut paths: Vec<_> = entries.filter_map(Result::ok).map(|e| e.path()).collect();
        paths.sort();
        for p in paths {
            let Ok(sym_meta) = std::fs::symlink_metadata(&p) else {
                continue;
            };
            let is_sym = sym_meta.file_type().is_symlink();
            let is_file = sym_meta.file_type().is_file();
            let is_dir = sym_meta.file_type().is_dir();
            if !is_sym && !is_file && !is_dir {
                continue;
            }
            let Some(name) = p.file_name().and_then(|n| n.to_str()) else {
                continue;
            };
            let abs_path = clean_abs(&p.to_string_lossy());
            if is_protected(&abs_path) || is_claimed(&abs_path) {
                continue;
            }

            if is_sym {
                if let Some(target_abs) = resolve_symlink_target_abs(&p) {
                    if !Path::new(&target_abs).exists() {
                        add_orphan(OrphanCandidate {
                            path: abs_path,
                            app_hint: normalize_stem(name),
                            category,
                            is_flatpak: false,
                            is_browser_integration_stub: false,
                            is_broken_launcher: false,
                            is_broken_symlink: true,
                            is_directory: false,
                            reason_kind: OrphanReasonKind::BrokenSymlink,
                            reason_arg: target_abs,
                        });
                        continue;
                    }
                }
            }

            if is_system_owned_entry(name) {
                continue;
            }
            let low_name = name.to_lowercase();
            let stem = normalize_stem(name);

            if low_name.starts_with("userfeedback.") {
                let is_core_uf = matches!(
                    stem.as_str(),
                    "org.kde.plasmashell"
                        | "org.kde.kwin"
                        | "org.kde.systemsettings"
                        | "org.kde.krunner"
                        | "org.kde.discover"
                        | "org.kde.kded"
                        | "org.kde.kded6"
                        | "org.kde.kinfocenter"
                );
                if is_core_uf || sw_index.matches(&stem) {
                    continue;
                }
            } else if sw_index.matches(&stem) {
                continue;
            }

            let curated = uninstalled_curated.get(&abs_path);
            let (app_hint, reason_kind, reason_arg) = match curated {
                Some(label) => (
                    label.clone(),
                    OrphanReasonKind::CuratedLeftover,
                    label.clone(),
                ),
                None => (stem.clone(), OrphanReasonKind::NoMatchingApp, stem),
            };

            add_orphan(OrphanCandidate {
                path: abs_path,
                app_hint,
                category,
                is_flatpak: false,
                is_browser_integration_stub: false,
                is_broken_launcher: false,
                is_broken_symlink: false,
                is_directory: is_dir && !is_sym,
                reason_kind,
                reason_arg,
            });
        }
    }

    // 4. Orphaned kxmlgui5 / kxmlgui6 folders
    for rel_dir in [".local/share/kxmlgui5", ".local/share/kxmlgui6"] {
        let dir_path = Path::new(&home).join(rel_dir);
        let Ok(entries) = std::fs::read_dir(&dir_path) else {
            continue;
        };
        let mut dirs: Vec<_> = entries.filter_map(Result::ok).map(|e| e.path()).collect();
        dirs.sort();
        for p in dirs {
            if !p.is_dir() {
                continue;
            }
            let Some(app_name) = p.file_name().and_then(|n| n.to_str()) else {
                continue;
            };
            let low = app_name.to_lowercase();
            let is_core = matches!(
                low.as_str(),
                "kparts"
                    | "khtml"
                    | "ktexteditor"
                    | "kxmlgui"
                    | "plasma"
                    | "kwin"
                    | "kded"
                    | "kio"
                    | "konqueror"
            );
            let abs_path = clean_abs(&p.to_string_lossy());
            if is_core || is_protected(&abs_path) || is_claimed(&abs_path) {
                continue;
            }
            if sw_index.matches(&normalize_stem(app_name)) {
                continue;
            }
            add_orphan(OrphanCandidate {
                path: abs_path,
                app_hint: low,
                category: OrphanCategory::Config,
                is_flatpak: false,
                is_browser_integration_stub: false,
                is_broken_launcher: false,
                is_broken_symlink: false,
                is_directory: true,
                reason_kind: OrphanReasonKind::OrphanKxmlgui,
                reason_arg: app_name.to_string(),
            });
        }
    }

    // 5. Broken user .desktop launchers & autostart entries
    scan_broken_launchers(
        req,
        &home,
        &active_flatpaks,
        &installed_execs,
        |abs_path| is_protected(abs_path) || is_claimed(abs_path),
        add_orphan,
    );

    orphans.sort_by(|a, b| {
        a.is_browser_integration_stub
            .cmp(&b.is_browser_integration_stub)
            .then_with(|| b.is_broken_launcher.cmp(&a.is_broken_launcher))
            .then_with(|| b.is_broken_symlink.cmp(&a.is_broken_symlink))
            .then_with(|| b.is_flatpak.cmp(&a.is_flatpak))
            .then_with(|| a.path.to_lowercase().cmp(&b.path.to_lowercase()))
    });

    orphans
}

#[cfg(test)]
mod tests {
    use super::*;
    use proptest::prelude::*;

    #[test]
    fn normalizes_stems_and_protects_kde_entries() {
        assert!(is_system_owned_entry("plasmashellrc"));
        assert!(is_system_owned_entry("mesa_shader_cache_sf"));
        assert!(!is_system_owned_entry("neofy"));
        assert_eq!(normalize_stem("katerc.bak"), "kate");
        assert_eq!(normalize_stem("Brokkr Flashstaterc"), "brokkr flash");
    }

    proptest! {
        #[test]
        fn normalize_stem_never_panics(s in ".*") {
            let _ = normalize_stem(&s);
        }
    }
}
