//! Structured domain types for live storage inspection and config summaries.

use serde::{Deserialize, Serialize};

/// Entry storage category matching Nexoid's C++ `EntryCategory`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum StorageCategory {
    Config,
    Cache,
    State,
    Data,
    FlatpakOverride,
}

/// Structured summary extracted from a single text config file (secrets redacted).
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
pub enum ConfigSummaryData {
    #[default]
    Empty,
    JsonKeys {
        keys: Vec<String>,
        redacted_count: usize,
    },
    Xml {
        root: String,
        settings: Vec<String>,
    },
    FlatpakPermissions {
        directives: Vec<String>,
    },
    IniToml {
        sections: Vec<String>,
        keys: Vec<String>,
        redacted_count: usize,
    },
}

/// Typed summary fragments localized in the C++ wrapper via `QCoreApplication::translate`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "kind", content = "value", rename_all = "snake_case")]
pub enum SummaryPart {
    PlasmaBrowserOverride,
    FlatpakOverride,
    WalletFile(String),
    DatabaseFile(String),
    StateRcFile(String),
    UserFeedbackFile(String),
    LogFile(String),
    ConfigFile(String),
    GenericFile(String),
    DirKeyring,
    DirAuthProfile(Vec<String>),
    DirCacheWithSubs(Vec<String>),
    DirCacheGeneric,
    DirGSettings,
    DirDatabase(Vec<String>),
    DirSettings(Vec<String>),
    DirContains(String),
    DirItems(String),
}

/// Result of inspecting a single file or directory up to 2 levels deep.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct PathInspectionResult {
    pub summary_parts: Vec<SummaryPart>,
    pub primary_config_name: Option<String>,
    pub content_summary: ConfigSummaryData,
    pub has_auth_or_profile: bool,
    pub has_keyring_or_wallet: bool,
    pub has_database: bool,
}

/// Typed note attached to an isolated Flatpak/AppImage storage item.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "kind", content = "value", rename_all = "snake_case")]
pub enum IsolatedItemNote {
    AutoDetectedInternalCache(String),
    DetectedAppSettingsFile(String),
    AutoDetectedChromiumCache(String),
    LiveDetectedProfile(Vec<SummaryPart>),
    SummaryParts(Vec<SummaryPart>),
    DefaultAppData,
}

/// Single resolved entry discovered inside an isolated XDG root.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct IsolatedItem {
    pub path: String,
    pub category: StorageCategory,
    pub is_directory: bool,
    pub default_selected: bool,
    pub note: IsolatedItemNote,
    pub primary_config_name: Option<String>,
    pub content_summary: ConfigSummaryData,
}

/// Result of analyzing a Flatpak `~/.var/app/<id>` or AppImage isolated root.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct IsolatedRootResult {
    pub is_sensitive: bool,
    pub sensitive_dir_name: Option<String>,
    pub items: Vec<IsolatedItem>,
}
