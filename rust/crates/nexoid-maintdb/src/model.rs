//! Domain model types for Nexoid's Maintenance exclusions database (schema v1).

use serde::{Deserialize, Serialize};

/// Scope to which a maintenance exclusion rule applies.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ExclusionScope {
    #[default]
    Log,
    Xbps,
    Check,
    Any,
}

impl ExclusionScope {
    /// Returns the canonical lowercase JSON key for this scope.
    #[must_use]
    pub const fn as_key(self) -> &'static str {
        match self {
            Self::Log => "log",
            Self::Xbps => "xbps",
            Self::Check => "check",
            Self::Any => "any",
        }
    }

    /// Parses a scope key case-insensitively, defaulting to [`Self::Log`].
    #[must_use]
    pub fn from_key(key: &str) -> Self {
        match key.trim().to_ascii_lowercase().as_str() {
            "xbps" => Self::Xbps,
            "check" => Self::Check,
            "any" => Self::Any,
            _ => Self::Log,
        }
    }
}

/// Matching strategy for a maintenance exclusion pattern.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum ExclusionMatchType {
    #[default]
    Contains,
    Exact,
    Regex,
}

impl ExclusionMatchType {
    /// Returns the canonical lowercase JSON key for this match type.
    #[must_use]
    pub const fn as_key(self) -> &'static str {
        match self {
            Self::Contains => "contains",
            Self::Exact => "exact",
            Self::Regex => "regex",
        }
    }

    /// Parses a match type key case-insensitively, defaulting to [`Self::Contains`].
    #[must_use]
    pub fn from_key(key: &str) -> Self {
        match key.trim().to_ascii_lowercase().as_str() {
            "exact" => Self::Exact,
            "regex" => Self::Regex,
            _ => Self::Contains,
        }
    }
}

/// Single built-in or user-defined exclusion rule.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct MaintenanceExclusion {
    pub id: String,
    pub scope: ExclusionScope,
    pub match_type: ExclusionMatchType,
    pub pattern: String,
    #[serde(default)]
    pub label: String,
    #[serde(default)]
    pub label_es: String,
    #[serde(default)]
    pub reason: String,
    #[serde(default)]
    pub reason_es: String,
    #[serde(default)]
    pub section_hint: String,
    #[serde(default)]
    pub sample_line: String,
    #[serde(default)]
    pub excluded_items: Vec<String>,
    #[serde(default)]
    pub built_in: bool,
    #[serde(default = "default_true")]
    pub enabled: bool,
    #[serde(default, rename = "createdAt")]
    pub created_at_iso: String,
    #[serde(default, rename = "lastMatchedAt")]
    pub last_matched_at_iso: String,
    #[serde(default)]
    pub match_count: i32,
    #[serde(default)]
    pub host_origin: String,
}

const fn default_true() -> bool {
    true
}

/// Audit log record describing an exclusion change.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct MaintenanceChangeRecord {
    #[serde(default, rename = "timestamp")]
    pub timestamp_iso: String,
    #[serde(default)]
    pub action: String,
    #[serde(default)]
    pub exclusion_id: String,
    #[serde(default)]
    pub summary: String,
    #[serde(default)]
    pub host: String,
}

/// Hardware/system snapshot attached to the maintenance database.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct MaintenanceHostProfile {
    #[serde(default)]
    pub hostname: String,
    #[serde(default)]
    pub kernel: String,
    #[serde(default)]
    pub root_fs: String,
    #[serde(default)]
    pub gpus: Vec<String>,
    #[serde(default)]
    pub has_battery: bool,
    #[serde(default)]
    pub has_flatpak: bool,
    #[serde(default, rename = "updatedAt")]
    pub updated_at_iso: String,
}

/// Summary of a past maintenance run.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct MaintenanceRunRecord {
    #[serde(default, rename = "timestamp")]
    pub timestamp_iso: String,
    #[serde(default)]
    pub mode: String,
    #[serde(default)]
    pub status: String,
    #[serde(default)]
    pub ok_count: i32,
    #[serde(default)]
    pub warn_count: i32,
    #[serde(default)]
    pub crit_count: i32,
    #[serde(default)]
    pub excluded_count: i32,
    #[serde(default)]
    pub freed_bytes: i64,
}

/// Inspection summary returned before importing a JSON exclusions backup.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct MaintenanceBackupInfo {
    pub valid: bool,
    pub error: String,
    pub schema_version: i32,
    pub built_in_count: i32,
    pub manual_count: i32,
    pub disabled_built_in_count: i32,
    pub invalid_pattern_count: i32,
    pub host_origin: String,
}

/// Full serialized maintenance database state.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct MaintenanceDbSnapshot {
    pub schema_version: i32,
    pub host_profile: MaintenanceHostProfile,
    pub exclusions: Vec<MaintenanceExclusion>,
    pub change_log: Vec<MaintenanceChangeRecord>,
    pub recent_runs: Vec<MaintenanceRunRecord>,
}
