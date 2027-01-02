//! Domain models for orphan leftover scanning and typed localized reasons.

use serde::{Deserialize, Serialize};

/// Storage category matching Nexoid's C++ `EntryCategory`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum OrphanCategory {
    Config,
    Cache,
    State,
    Data,
    FlatpakOverride,
}

/// Typed reason identifier mapped to `QCoreApplication::translate("OrphanScanner", ...)` in C++.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum OrphanReasonKind {
    FlatpakBrowserStub,
    FlatpakNotInstalled,
    PlasmaOverrideUninstalledBrowser,
    FlatpakOverrideUninstalledApp,
    BrokenSymlink,
    CuratedLeftover,
    NoMatchingApp,
    OrphanKxmlgui,
    BrokenLauncherSymlink,
    BrokenAutostartFlatpak,
    BrokenLauncherFlatpak,
    BrokenAutostartMissingExec,
    BrokenLauncherMissingExec,
}

/// Pre-captured host software environment snapshot.
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct EnvSnapshotData {
    pub populated: bool,
    pub installed_flatpak_ids: Vec<String>,
    pub installed_flatpak_runtimes: Vec<String>,
    pub installed_xbps_packages: Vec<String>,
    pub installed_executables: Vec<String>,
    pub all_desktop_stems: Vec<String>,
    pub running_process_names: Vec<String>,
}

/// Request to capture host environment metadata from the filesystem and `/proc`.
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct EnvCaptureReq {
    pub home_dir: String,
    pub uid: u32,
    pub path_env: String,
    pub preloaded_xbps_packages: Option<Vec<String>>,
    pub preloaded_running_processes: Option<Vec<String>>,
}

/// Minimal installed application projection needed for orphan claiming.
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct InstalledAppRef {
    pub desktop_id: String,
    pub binary_name: String,
    pub name: String,
    pub flatpak_id: String,
    pub appimage_slug: String,
    pub xbps_package: String,
    pub startup_wm_class: String,
    pub claimed_paths: Vec<String>,
}

/// Minimal curated rule projection from `rules.json`.
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct CuratedRuleRef {
    pub desktop_ids: Vec<String>,
    pub binaries: Vec<String>,
    pub flatpak_ids: Vec<String>,
    pub entry_relative_paths: Vec<String>,
}

/// Full input to [`crate::scan_orphans`].
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct OrphanScanReq {
    pub home_dir: String,
    pub appimage_root_dir: String,
    pub protected_paths: Vec<String>,
    pub using_override_env: bool,
    pub path_env: String,
    pub env: EnvSnapshotData,
    pub installed_apps: Vec<InstalledAppRef>,
    pub curated_rules: Vec<CuratedRuleRef>,
}

/// Single detected orphan leftover, broken symlink, or dead `.desktop` launcher.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct OrphanCandidate {
    pub path: String,
    pub app_hint: String,
    pub category: OrphanCategory,
    pub is_flatpak: bool,
    pub is_browser_integration_stub: bool,
    pub is_broken_launcher: bool,
    pub is_broken_symlink: bool,
    pub is_directory: bool,
    pub reason_kind: OrphanReasonKind,
    pub reason_arg: String,
}
