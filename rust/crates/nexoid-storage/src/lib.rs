//! Pure Safe Rust live storage analyzer and secret-redacting config parser.
//!
//! Enforces `#![forbid(unsafe_code)]`, parses INI/rc/conf/TOML/JSON/JSONC/XML
//! config files while redacting credentials/tokens/cookies, and classifies
//! Flatpak and isolated AppImage storage layouts automatically.
//!
//! # Quick Example
//!
//! ```
//! use nexoid_storage::{summarize_json_bytes, ConfigSummaryData};
//!
//! let jsonc = b"// comment\n{\"theme\": \"dark\", \"api_key\": \"secret\"}\n";
//! match summarize_json_bytes(jsonc) {
//!     ConfigSummaryData::JsonKeys { keys, redacted_count } => {
//!         assert_eq!(keys, vec!["theme"]);
//!         assert_eq!(redacted_count, 1);
//!     }
//!     other => panic!("unexpected: {other:?}"),
//! }
//! ```

#![forbid(unsafe_code)]

pub mod config_parser;
pub mod inspector;
pub mod model;

pub use config_parser::{
    inspect_config_file_content, is_config_like_file, is_database_file, is_sensitive_file_name,
    is_sensitive_key_name, is_wallet_or_keyring_file, looks_binary, strip_json_comments,
    summarize_ini_or_toml_bytes, summarize_json_bytes, summarize_xml_bytes,
};
pub use inspector::{
    analyze_appimage_live, analyze_flatpak_live, inspect_path, is_auth_or_profile_indicator,
    is_safe_cache_dir_name,
};
pub use model::{
    ConfigSummaryData, IsolatedItem, IsolatedItemNote, IsolatedRootResult, PathInspectionResult,
    StorageCategory, SummaryPart,
};
