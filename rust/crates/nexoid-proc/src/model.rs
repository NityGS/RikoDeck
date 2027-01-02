//! Domain types for `/proc` process snapshots and running-app matching.

use serde::{Deserialize, Serialize};

/// Application origin matching Nexoid's C++ `AppOrigin`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AppOriginKind {
    #[default]
    Native,
    Local,
    Flatpak,
    AppImage,
    Hosted,
}

/// Hosted app kind matching Nexoid's C++ `HostedAppKind`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum HostedKind {
    #[default]
    None,
    Steam,
    Lutris,
    Heroic,
    Bottles,
    PrismLauncher,
    Wine,
    WebApp,
    LauncherShortcut,
}

/// Snapshot of a single running user process read from `/proc/<pid>`.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct ProcEntry {
    pub pid: i64,
    pub comm_lower: String,
    pub exe_base_lower: String,
    pub exe_path_clean: String,
    pub cmdline: String,
    pub app_image_env: String,
    pub steam_app_id: String,
    pub wine_prefix_env: String,
}

/// Application descriptor queried against a process snapshot.
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct AppMatchReq {
    pub origin: AppOriginKind,
    pub hosted_kind: HostedKind,
    pub binary_name: String,
    pub flatpak_id: String,
    pub app_image_path: String,
    pub app_image_root_dir: String,
    pub hosted_app_id: String,
    pub hosted_install_dir: String,
    pub hosted_wine_prefix: String,
}

/// Running state and matched PIDs for a single application.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct RunningStatusResp {
    pub running: bool,
    pub pids: Vec<i64>,
}
