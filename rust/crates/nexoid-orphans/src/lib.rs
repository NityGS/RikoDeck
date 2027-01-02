//! Pure Safe Rust orphan leftover, broken launcher, and dangling symlink scanner.
//!
//! Consolidates disk scanning (`~/.var/app`, Flatpak overrides, XDG dirs,
//! `kxmlgui5`/`kxmlgui6`, user `.desktop` launchers & autostart) with
//! `nexoid-resolver` protected-path guards and `nexoid-proc` `/proc` inspection
//! under strict `#![forbid(unsafe_code)]`.
//!
//! # Quick Example
//!
//! ```
//! use nexoid_orphans::{is_system_owned_entry, normalize_stem};
//!
//! assert!(is_system_owned_entry("plasmashellrc"));
//! assert_eq!(normalize_stem("katerc.bak"), "kate");
//! assert_eq!(normalize_stem("UserFeedback.org.kde.elisa"), "org.kde.elisa");
//! ```

#![forbid(unsafe_code)]

pub mod launchers;
pub mod model;
pub mod rules;
pub mod scanner;

pub use model::{
    CuratedRuleRef, EnvCaptureReq, EnvSnapshotData, InstalledAppRef, OrphanCandidate,
    OrphanCategory, OrphanReasonKind, OrphanScanReq,
};
pub use rules::{
    is_flatpak_browser_stub_dir, is_plasma_override_file, is_system_owned_entry, normalize_stem,
};
pub use scanner::{capture_environment_fs, scan_orphans};
