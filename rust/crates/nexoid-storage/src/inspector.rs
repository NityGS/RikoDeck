//! Directory inspection and Flatpak / isolated AppImage storage intelligence.

use std::fs::File;
use std::io::Read;
use std::path::{Path, PathBuf};

use crate::config_parser::{
    inspect_config_file_content, is_config_like_file, is_database_file, is_sensitive_file_name,
    is_wallet_or_keyring_file,
};
use crate::model::{
    ConfigSummaryData, IsolatedItem, IsolatedItemNote, IsolatedRootResult, PathInspectionResult,
    StorageCategory, SummaryPart,
};

/// Returns `true` if a directory name is a well-known regenerable cache/log directory.
#[must_use]
pub fn is_safe_cache_dir_name(name: &str) -> bool {
    let low = name.to_ascii_lowercase();
    matches!(
        low.as_str(),
        "cache"
            | "caches"
            | "code cache"
            | "gpucache"
            | "gpupersistentcache"
            | "grshadercache"
            | "shadercache"
            | "dawnwebgpucache"
            | "dawngraphitecache"
            | "graphitedawncache"
            | "mesa_shader_cache"
            | "mesa_shader_cache_sf"
            | "glcache"
            | "vulkan-pipeline-cache"
            | "component_crx_cache"
            | "service worker"
            | "crashpad"
            | "crash reports"
            | "crashes"
            | "logs"
            | "log"
            | "profiler_data"
            | "thumbnails"
            | "tmp"
            | "fontconfig"
    ) || low.ends_with("_cache")
        || low.ends_with("-cache")
        || low.ends_with("_logs")
}

/// Returns `true` if an entry name signals browser/app authentication or user profile data.
#[must_use]
pub fn is_auth_or_profile_indicator(name: &str) -> bool {
    matches!(
        name.to_ascii_lowercase().as_str(),
        "cookies"
            | "cookies-journal"
            | "local storage"
            | "session storage"
            | "login data"
            | "login data for account"
            | "bookmarks"
            | "history"
            | "extensions"
            | "indexeddb"
            | "web data"
            | "profiles.ini"
            | "places.sqlite"
            | "logins.json"
            | "key4.db"
            | "cert9.db"
            | "scenes"
            | "profiles"
            | "sessions"
            | "sessions_encrypted"
            | "sync data"
            | "tokens.json"
    )
}

fn is_noise_sandbox_entry(name: &str) -> bool {
    matches!(
        name.to_ascii_lowercase().as_str(),
        "pulse"
            | "ibus"
            | "dconf"
            | "user-dirs.dirs"
            | "user-dirs.locale"
            | "fontconfig"
            | "tmp"
    )
}

fn is_non_empty_dir(path: &Path) -> bool {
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

struct DirEntryMeta {
    path: PathBuf,
    name: String,
    is_dir: bool,
    is_file: bool,
    is_symlink: bool,
}

fn list_dir_sorted(dir: &Path, dirs_first: bool) -> Vec<DirEntryMeta> {
    let Ok(entries) = std::fs::read_dir(dir) else {
        return Vec::new();
    };
    let mut out = Vec::new();
    for entry in entries.filter_map(Result::ok) {
        let path = entry.path();
        let name = entry.file_name().to_string_lossy().into_owned();
        let Ok(sym_meta) = std::fs::symlink_metadata(&path) else {
            continue;
        };
        let is_symlink = sym_meta.file_type().is_symlink();
        let (is_dir, is_file) = if is_symlink {
            match std::fs::metadata(&path) {
                Ok(m) => (m.is_dir(), m.is_file()),
                Err(_) => (false, false),
            }
        } else {
            (sym_meta.file_type().is_dir(), sym_meta.file_type().is_file())
        };
        out.push(DirEntryMeta {
            path,
            name,
            is_dir,
            is_file,
            is_symlink,
        });
    }
    out.sort_by(|a, b| {
        if dirs_first {
            b.is_dir.cmp(&a.is_dir).then_with(|| a.name.cmp(&b.name))
        } else {
            a.name.cmp(&b.name)
        }
    });
    out
}

fn is_plasma_browser_integration_override(path: &Path) -> bool {
    let Ok(meta) = std::fs::metadata(path) else {
        return false;
    };
    if meta.len() == 0 || meta.len() > 512 {
        return false;
    }
    let Ok(mut f) = File::open(path) else {
        return false;
    };
    let mut buf = Vec::new();
    if f.read_to_end(&mut buf).is_err() {
        return false;
    }
    let text = String::from_utf8_lossy(&buf).to_ascii_lowercase();
    text.contains("plasma-browser-integration") || text.contains("native-messaging-hosts")
}

/// Inspects a single file or directory (up to 2 levels deep) for auth/wallet/db/cache/config signals.
#[must_use]
pub fn inspect_path(absolute_path: &Path, category: StorageCategory) -> PathInspectionResult {
    let mut res = PathInspectionResult::default();
    let Ok(sym_meta) = std::fs::symlink_metadata(absolute_path) else {
        return res;
    };
    let is_symlink = sym_meta.file_type().is_symlink();
    let is_dir = !is_symlink && sym_meta.file_type().is_dir();

    let base_name = absolute_path
        .file_name()
        .and_then(|n| n.to_str())
        .unwrap_or_default()
        .to_string();

    if !is_dir {
        res.content_summary = inspect_config_file_content(absolute_path, category);
        if category == StorageCategory::FlatpakOverride {
            if is_plasma_browser_integration_override(absolute_path) {
                res.summary_parts.push(SummaryPart::PlasmaBrowserOverride);
            } else {
                res.summary_parts.push(SummaryPart::FlatpakOverride);
            }
            return res;
        }
        if is_wallet_or_keyring_file(&base_name) {
            res.has_keyring_or_wallet = true;
            res.summary_parts.push(SummaryPart::WalletFile(base_name));
            return res;
        }
        if is_database_file(&base_name) {
            res.has_database = true;
            res.summary_parts.push(SummaryPart::DatabaseFile(base_name));
            return res;
        }
        let low = base_name.to_ascii_lowercase();
        if low.ends_with("staterc") {
            res.summary_parts.push(SummaryPart::StateRcFile(base_name));
            return res;
        }
        if base_name.starts_with("UserFeedback.") {
            res.summary_parts
                .push(SummaryPart::UserFeedbackFile(base_name));
            return res;
        }
        if low.ends_with(".log") {
            res.summary_parts.push(SummaryPart::LogFile(base_name));
            return res;
        }
        if is_config_like_file(&base_name) {
            res.summary_parts.push(SummaryPart::ConfigFile(base_name));
            return res;
        }
        res.summary_parts.push(SummaryPart::GenericFile(base_name));
        return res;
    }

    let level1 = list_dir_sorted(absolute_path, true);
    let mut config_files = Vec::new();
    let mut db_files = Vec::new();
    let mut cache_dirs = Vec::new();
    let mut auth_hits = Vec::new();
    let mut has_gsettings = false;

    let mut inspect_names = |list: &[DirEntryMeta]| {
        for entry in list {
            let n = &entry.name;
            if is_wallet_or_keyring_file(n) {
                res.has_keyring_or_wallet = true;
            }
            if is_auth_or_profile_indicator(n) {
                res.has_auth_or_profile = true;
                if auth_hits.len() < 4 && !auth_hits.contains(n) {
                    auth_hits.push(n.clone());
                }
            }
            if is_database_file(n) {
                res.has_database = true;
                if db_files.len() < 3 && !db_files.contains(n) {
                    db_files.push(n.clone());
                }
            }
            if entry.is_dir && is_safe_cache_dir_name(n) {
                let with_slash = format!("{n}/");
                if cache_dirs.len() < 4 && !cache_dirs.contains(&with_slash) {
                    cache_dirs.push(with_slash);
                }
            }
            if n.eq_ignore_ascii_case("glib-2.0") || n.eq_ignore_ascii_case("keyfile") {
                has_gsettings = true;
            }
            if !entry.is_dir
                && is_config_like_file(n)
                && config_files.len() < 4
                && !config_files.contains(n)
            {
                config_files.push(n.clone());
            }
        }
    };

    inspect_names(&level1);

    let mut subdirs_checked = 0usize;
    for entry in &level1 {
        if !entry.is_dir || entry.is_symlink {
            continue;
        }
        if subdirs_checked >= 12 {
            break;
        }
        subdirs_checked += 1;
        let level2 = list_dir_sorted(&entry.path, true);
        inspect_names(&level2);
    }

    if res.has_keyring_or_wallet {
        res.summary_parts.push(SummaryPart::DirKeyring);
    } else if res.has_auth_or_profile {
        res.summary_parts.push(SummaryPart::DirAuthProfile(auth_hits));
    } else if category == StorageCategory::Cache || is_safe_cache_dir_name(&base_name) {
        if !cache_dirs.is_empty() {
            res.summary_parts
                .push(SummaryPart::DirCacheWithSubs(cache_dirs));
        } else {
            res.summary_parts.push(SummaryPart::DirCacheGeneric);
        }
    } else if has_gsettings && config_files.len() <= 1 && !res.has_database {
        res.summary_parts.push(SummaryPart::DirGSettings);
    } else if !db_files.is_empty() {
        res.summary_parts.push(SummaryPart::DirDatabase(db_files));
    } else if !config_files.is_empty() {
        res.summary_parts.push(SummaryPart::DirSettings(config_files));
    }

    let mut top_names = Vec::new();
    for entry in &level1 {
        if entry.name.starts_with("scoped_dir") || entry.name.starts_with(".org.chromium") {
            continue;
        }
        top_names.push(if entry.is_dir {
            format!("{}/", entry.name)
        } else {
            entry.name.clone()
        });
        if top_names.len() >= 5 {
            break;
        }
    }
    if !top_names.is_empty() {
        let mut listing = top_names.join(", ");
        if level1.len() > top_names.len() {
            listing.push_str(", …");
        }
        if res.summary_parts.is_empty() {
            res.summary_parts.push(SummaryPart::DirContains(listing));
        } else if res.summary_parts.len() == 1 && !res.has_auth_or_profile && !res.has_keyring_or_wallet
        {
            res.summary_parts.push(SummaryPart::DirItems(listing));
        }
    }

    if matches!(category, StorageCategory::Config | StorageCategory::State) {
        let mut primary_config: Option<PathBuf> = None;
        for entry in &level1 {
            if entry.is_file
                && !entry.is_symlink
                && is_config_like_file(&entry.name)
                && !is_sensitive_file_name(&entry.name)
            {
                primary_config = Some(entry.path.clone());
                break;
            }
        }
        if primary_config.is_none() {
            let gs = absolute_path.join("glib-2.0/settings/keyfile");
            if gs.exists() {
                primary_config = Some(gs);
            }
        }
        if primary_config.is_none() {
            let mut checked = 0usize;
            for entry in &level1 {
                if !entry.is_dir || entry.is_symlink || is_noise_sandbox_entry(&entry.name) {
                    continue;
                }
                checked += 1;
                if checked > 6 {
                    break;
                }
                for sf in list_dir_sorted(&entry.path, false) {
                    if sf.is_file
                        && is_config_like_file(&sf.name)
                        && !is_sensitive_file_name(&sf.name)
                    {
                        primary_config = Some(sf.path);
                        break;
                    }
                }
                if primary_config.is_some() {
                    break;
                }
            }
        }
        if let Some(cfg_path) = primary_config {
            let parsed = inspect_config_file_content(&cfg_path, category);
            if parsed != ConfigSummaryData::Empty {
                res.primary_config_name = cfg_path
                    .file_name()
                    .and_then(|n| n.to_str())
                    .map(str::to_string);
                res.content_summary = parsed;
            }
        }
    }

    res
}

fn analyze_isolated_xdg_root(base: &Path, include_state_dir: bool) -> IsolatedRootResult {
    let mut out = IsolatedRootResult::default();
    let config_dir = base.join("config");
    let cache_dir = base.join("cache");
    let state_dir = base.join("state");
    let data_dir = base.join("data");

    if is_non_empty_dir(&config_dir) {
        let children = list_dir_sorted(&config_dir, true);
        let mut split_children = false;
        let mut split_items = Vec::new();

        for child in &children {
            if is_noise_sandbox_entry(&child.name) {
                continue;
            }
            if child.is_dir && !child.is_symlink && !is_non_empty_dir(&child.path) {
                continue;
            }
            let insp = inspect_path(&child.path, StorageCategory::Config);
            if child.is_dir
                && !child.is_symlink
                && (insp.has_auth_or_profile || insp.has_keyring_or_wallet)
            {
                split_children = true;
                out.is_sensitive = true;
                if out.sensitive_dir_name.is_none() {
                    out.sensitive_dir_name = Some(child.name.clone());
                }

                for se in list_dir_sorted(&child.path, true) {
                    if se.is_dir
                        && !se.is_symlink
                        && is_safe_cache_dir_name(&se.name)
                        && is_non_empty_dir(&se.path)
                    {
                        split_items.push(IsolatedItem {
                            path: se.path.to_string_lossy().into_owned(),
                            category: StorageCategory::Cache,
                            is_directory: true,
                            default_selected: true,
                            note: IsolatedItemNote::AutoDetectedInternalCache(child.name.clone()),
                            primary_config_name: None,
                            content_summary: ConfigSummaryData::Empty,
                        });
                    } else if !se.is_dir
                        && matches!(
                            se.name.as_str(),
                            "settings.json" | "global.ini" | "user.ini" | "config.json"
                        )
                    {
                        split_items.push(IsolatedItem {
                            path: se.path.to_string_lossy().into_owned(),
                            category: StorageCategory::Config,
                            is_directory: false,
                            default_selected: true,
                            note: IsolatedItemNote::DetectedAppSettingsFile(se.name.clone()),
                            primary_config_name: None,
                            content_summary: ConfigSummaryData::Empty,
                        });
                    } else if se.is_dir && !se.is_symlink && se.name == "Default" {
                        for cn in [
                            "GPUCache",
                            "DawnWebGPUCache",
                            "DawnGraphiteCache",
                            "Service Worker",
                        ] {
                            let cp = se.path.join(cn);
                            if is_non_empty_dir(&cp) {
                                split_items.push(IsolatedItem {
                                    path: cp.to_string_lossy().into_owned(),
                                    category: StorageCategory::Cache,
                                    is_directory: true,
                                    default_selected: true,
                                    note: IsolatedItemNote::AutoDetectedChromiumCache(
                                        cn.to_string(),
                                    ),
                                    primary_config_name: None,
                                    content_summary: ConfigSummaryData::Empty,
                                });
                            }
                        }
                    }
                }

                split_items.push(IsolatedItem {
                    path: child.path.to_string_lossy().into_owned(),
                    category: StorageCategory::Data,
                    is_directory: true,
                    default_selected: false,
                    note: IsolatedItemNote::LiveDetectedProfile(insp.summary_parts),
                    primary_config_name: insp.primary_config_name,
                    content_summary: insp.content_summary,
                });
            }
        }

        if split_children {
            out.items.extend(split_items);
        } else {
            let insp = inspect_path(&config_dir, StorageCategory::Config);
            out.items.push(IsolatedItem {
                path: config_dir.to_string_lossy().into_owned(),
                category: StorageCategory::Config,
                is_directory: true,
                default_selected: true,
                note: IsolatedItemNote::SummaryParts(insp.summary_parts),
                primary_config_name: insp.primary_config_name,
                content_summary: insp.content_summary,
            });
        }
    }

    if is_non_empty_dir(&cache_dir) {
        let insp = inspect_path(&cache_dir, StorageCategory::Cache);
        out.items.push(IsolatedItem {
            path: cache_dir.to_string_lossy().into_owned(),
            category: StorageCategory::Cache,
            is_directory: true,
            default_selected: true,
            note: IsolatedItemNote::SummaryParts(insp.summary_parts),
            primary_config_name: insp.primary_config_name,
            content_summary: insp.content_summary,
        });
    }

    if include_state_dir && is_non_empty_dir(&state_dir) {
        let insp = inspect_path(&state_dir, StorageCategory::State);
        out.items.push(IsolatedItem {
            path: state_dir.to_string_lossy().into_owned(),
            category: StorageCategory::State,
            is_directory: true,
            default_selected: true,
            note: IsolatedItemNote::SummaryParts(insp.summary_parts),
            primary_config_name: insp.primary_config_name,
            content_summary: insp.content_summary,
        });
    }

    if is_non_empty_dir(&data_dir) {
        let insp = inspect_path(&data_dir, StorageCategory::Data);
        let note = if insp.summary_parts.is_empty() {
            IsolatedItemNote::DefaultAppData
        } else {
            IsolatedItemNote::SummaryParts(insp.summary_parts)
        };
        out.items.push(IsolatedItem {
            path: data_dir.to_string_lossy().into_owned(),
            category: StorageCategory::Data,
            is_directory: true,
            default_selected: false,
            note,
            primary_config_name: insp.primary_config_name,
            content_summary: insp.content_summary,
        });
    }

    out
}

/// Deeply analyzes an uncurated Flatpak `~/.var/app/<id>/` layout and per-app override.
#[must_use]
pub fn analyze_flatpak_live(flatpak_id: &str, home_dir: &str) -> IsolatedRootResult {
    if flatpak_id.is_empty() {
        return IsolatedRootResult::default();
    }
    let base = PathBuf::from(format!("{home_dir}/.var/app/{flatpak_id}"));
    let mut res = analyze_isolated_xdg_root(&base, false);

    let ov_path = PathBuf::from(format!("{home_dir}/.local/share/flatpak/overrides/{flatpak_id}"));
    if let Ok(meta) = std::fs::metadata(&ov_path) {
        if meta.is_file() && meta.len() > 0 {
            let insp = inspect_path(&ov_path, StorageCategory::FlatpakOverride);
            res.items.push(IsolatedItem {
                path: ov_path.to_string_lossy().into_owned(),
                category: StorageCategory::FlatpakOverride,
                is_directory: false,
                default_selected: false,
                note: IsolatedItemNote::SummaryParts(insp.summary_parts),
                primary_config_name: insp.primary_config_name,
                content_summary: insp.content_summary,
            });
        }
    }
    res
}

/// Deeply analyzes a Nexoid-managed AppImage's isolated storage directory.
#[must_use]
pub fn analyze_appimage_live(appimage_root_dir: &str) -> IsolatedRootResult {
    if appimage_root_dir.is_empty() {
        return IsolatedRootResult::default();
    }
    let root = Path::new(appimage_root_dir);
    if !root.is_dir() {
        return IsolatedRootResult::default();
    }
    analyze_isolated_xdg_root(root, true)
}
