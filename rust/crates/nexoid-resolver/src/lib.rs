//! Pure Safe Rust app path resolver, rule indexer, heuristic matcher, and
//! symlink-safe cancellable filesystem size walker for Nexoid.
//!
//! Enforces `#![forbid(unsafe_code)]` across every module.
//!
//! # Quick Example
//!
//! ```
//! use nexoid_resolver::{build_heuristic_tokens, is_protected_path};
//!
//! let toks = build_heuristic_tokens("org.kde.kwalletmanager5", "kwalletmanager5", "", "", "KWallet");
//! assert!(toks.iter().any(|t| t == "kwalletmanager"));
//! assert!(is_protected_path("/etc/passwd", "/home/nity", "/nexoidappimg", &[], false));
//! ```

#![forbid(unsafe_code)]

pub mod heuristics;
pub mod model;
pub mod rules;
pub mod size_walk;

pub use heuristics::{
    build_heuristic_tokens, deduplicate_and_sort_paths, resolve_heuristics_batch,
    resolve_heuristics_paths,
};
pub use model::{
    CuratedEntry, CuratedRule, HeuristicAppTarget, ParsedRulesBundle, PathCandidate, PathCategory,
    PathConfidence, ResolveHeuristicsBatchReq, ResolveHeuristicsReq,
};
pub use rules::{clean_abs, clean_path, is_protected_path, parse_rules_json};
pub use size_walk::{compute_path_size, compute_path_size_with_flag};
