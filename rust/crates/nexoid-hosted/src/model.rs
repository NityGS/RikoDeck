//! Domain types and typed note identifiers for hosted applications.

use serde::{Deserialize, Serialize};

/// Category of launcher-hosted or wrapper-launched application.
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

/// Display badge identifier translated in C++ for localized platforms (`Web App`, `Shortcut`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum HostedPlatformKind {
    #[default]
    None,
    Steam,
    Lutris,
    Heroic,
    Bottles,
    Prism,
    WebApp,
    Wine,
    Shortcut,
}

/// Storage category for a discovered per-app path.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum HostedPathCategory {
    Config,
    Cache,
    State,
    Data,
    FlatpakOverride,
}

/// Stable note identifier mapped to `QCoreApplication::translate("HostedAppEngine", ...)` in C++.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum HostedNoteKind {
    NativeUnitySave,
    NativeGodotSave,
    WineDxvkCache,
    WineD3dCache,
    WineTempCache,
    WineAppData,
    WineDocSaves,
    SteamInstallDir,
    SteamShaderCache,
    SteamCompatData,
    SteamWorkshop,
    SteamUserData,
    LutrisYaml,
    LutrisInstallDir,
    LutrisWinePrefix,
    HeroicConfigJson,
    HeroicInstallDir,
    HeroicWinePrefix,
    BottlesManifest,
    BottlesPrefix,
    PrismConfig,
    PrismLogs,
    PrismCrashReports,
    PrismInstanceDir,
    WineDedicatedPrefix,
    WebAppUserDataDir,
    FirefoxPwaProfile,
    ChromiumPwaDir,
}

/// Single resolved storage entry for a hosted app.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct HostedPathEntry {
    pub path: String,
    pub category: HostedPathCategory,
    pub is_directory: bool,
    pub default_selected: bool,
    pub note_kind: HostedNoteKind,
}

/// Parsed Lutris per-game YAML metadata.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct LutrisGameMeta {
    pub yaml_path: String,
    pub install_dir: String,
    pub wine_prefix: String,
}

/// Parsed Heroic per-game JSON metadata.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct HeroicGameMeta {
    pub config_json_path: String,
    pub install_dir: String,
    pub wine_prefix: String,
}

/// Input to [`crate::detect_and_classify`].
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct HostedDetectReq {
    pub is_app_image: bool,
    pub desktop_id: String,
    pub name: String,
    pub icon_name: String,
    pub desktop_file_path: String,
    pub exec_raw: String,
    pub binary_name: String,
    pub flatpak_id: String,
    pub home_dir: String,
}

/// Output from [`crate::detect_and_classify`].
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct HostedDetectResp {
    pub matched: bool,
    pub hosted_kind: HostedKind,
    pub platform_kind: HostedPlatformKind,
    pub hosted_app_id: String,
    pub hosted_install_dir: String,
    pub hosted_wine_prefix: String,
    pub resolved_binary_path: String,
}

/// Input to [`crate::resolve_paths`].
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct HostedResolveReq {
    pub is_hosted: bool,
    pub hosted_kind: HostedKind,
    pub desktop_id: String,
    pub name: String,
    pub exec_raw: String,
    pub hosted_app_id: String,
    pub hosted_install_dir: String,
    pub hosted_wine_prefix: String,
    pub home_dir: String,
}

/// Output from [`crate::resolve_paths`].
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct HostedResolveResp {
    pub hosted_install_dir: String,
    pub hosted_wine_prefix: String,
    pub resolved_binary_path: String,
    pub paths: Vec<HostedPathEntry>,
}
