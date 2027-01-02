//! Pure Safe Rust maintenance exclusion database engine for Nexoid.
//!
//! Enforces `#![forbid(unsafe_code)]`, provides ReDoS-immune `O(n)` regular
//! expression validation and matching, log normalization, merged regex pattern
//! generation, and schema-v1 JSON load/save/backup inspection.
//!
//! # Quick Example
//!
//! ```
//! use nexoid_maintdb::{built_in_defaults, normalize_log_line};
//!
//! assert_eq!(built_in_defaults().len(), 9);
//! let norm = normalize_log_line("2026-12-28T23:10:00Z daemon.warn: NetworkManager[1234]: [12.345] ok");
//! assert!(norm.contains("NetworkManager[<pid>]:"));
//! assert!(norm.contains("[<ts>]"));
//! ```

#![forbid(unsafe_code)]

pub mod defaults;
pub mod model;
pub mod patterns;
pub mod storage;

pub use defaults::built_in_defaults;
pub use model::{
    ExclusionMatchType, ExclusionScope, MaintenanceBackupInfo, MaintenanceChangeRecord,
    MaintenanceDbSnapshot, MaintenanceExclusion, MaintenanceHostProfile, MaintenanceRunRecord,
};
pub use patterns::{
    build_merged_regex_pattern, clean_display_line, find_matching_exclusion_index,
    matches_exclusion, normalize_log_line, split_regex_branches, suggest_pattern_from_result,
    validate_pattern,
};
pub use storage::{
    append_unique_excluded_items, inspect_backup_file, load_from_file, load_from_json_str,
    serialize_to_json,
};
