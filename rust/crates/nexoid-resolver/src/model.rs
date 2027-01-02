//! Domain types for curated rule loading, heuristic resolution, and path deduplication.

use serde::{Deserialize, Serialize};

/// Entry category ordered identically to Nexoid's C++ `EntryCategory`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum PathCategory {
    Config = 0,
    Cache = 1,
    State = 2,
    Data = 3,
    FlatpakOverride = 4,
}

impl PathCategory {
    /// Parses a rule JSON category name, defaulting to [`Self::Config`].
    #[must_use]
    pub fn from_rule_str(name: &str) -> Self {
        match name.trim().to_ascii_lowercase().as_str() {
            "cache" => Self::Cache,
            "state" => Self::State,
            "data" => Self::Data,
            "flatpak_override" | "override" => Self::FlatpakOverride,
            _ => Self::Config,
        }
    }

    /// Returns whether this category is selected by default during app reset.
    #[must_use]
    pub const fn default_selected(self) -> bool {
        matches!(self, Self::Config | Self::Cache | Self::State)
    }
}

/// Match confidence ordered identically to Nexoid's C++ `MatchConfidence`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum PathConfidence {
    Exact = 0,
    Curated = 1,
    Heuristic = 2,
}

/// Single curated entry loaded from `assets/rules/rules.json`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct CuratedEntry {
    pub relative_path: String,
    pub category: PathCategory,
    pub note: String,
    pub note_es: String,
}

/// Single curated rule matching desktop IDs, binaries, or Flatpak IDs.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct CuratedRule {
    pub desktop_ids: Vec<String>,
    pub binaries: Vec<String>,
    pub flatpak_ids: Vec<String>,
    pub replace_generic_flatpak: bool,
    pub sensitive: bool,
    pub sensitive_reason: String,
    pub sensitive_reason_es: String,
    pub entries: Vec<CuratedEntry>,
}

/// Parsed bundle extracted from `assets/rules/rules.json`.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct ParsedRulesBundle {
    pub protected_paths: Vec<String>,
    pub rules: Vec<CuratedRule>,
}

/// Single resolved path candidate (used by heuristic matching and deduplication).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct PathCandidate {
    pub path: String,
    pub category: PathCategory,
    pub confidence: PathConfidence,
    pub is_directory: bool,
    pub is_symlink: bool,
    pub default_selected: bool,
    pub note: String,
    pub content_summary: String,
}

/// Request payload for heuristic path discovery.
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct ResolveHeuristicsReq {
    pub home_dir: String,
    pub appimage_root_dir: String,
    pub protected_paths: Vec<String>,
    pub allow_protected_paths: bool,
    pub is_system_dangerous: bool,
    pub desktop_id: String,
    pub binary_name: String,
    pub startup_wm_class: String,
    pub appimage_slug: String,
    pub name: String,
}

/// Single app descriptor inside a batched heuristic resolution request.
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct HeuristicAppTarget {
    pub is_system_dangerous: bool,
    pub desktop_id: String,
    pub binary_name: String,
    pub startup_wm_class: String,
    pub appimage_slug: String,
    pub name: String,
}

/// Batched heuristic resolution request sharing a single XDG directory snapshot.
#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct ResolveHeuristicsBatchReq {
    pub home_dir: String,
    pub appimage_root_dir: String,
    pub protected_paths: Vec<String>,
    pub allow_protected_paths: bool,
    pub apps: Vec<HeuristicAppTarget>,
}
