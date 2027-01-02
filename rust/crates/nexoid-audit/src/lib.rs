//! Pure Safe Rust security verifier for Void Linux `.xbps` packages.
//!
//! This crate enforces `#![forbid(unsafe_code)]` and audits `.xbps` archives
//! (Zstandard-compressed TAR streams using the system `libzstd` via `pkg-config`),
//! TAR/PAX/GNU archive headers, symlink/hardlink targets, and shell install/remove
//! scripts using guaranteed linear-time `O(n)` finite-automaton regular expressions.
//!
//! # Quick Example
//!
//! ```
//! use nexoid_audit::{audit_script, Severity};
//!
//! let findings = audit_script(
//!     "evil-1.0_1",
//!     "./INSTALL",
//!     "#!/bin/sh\nsudo rm -rf --no-preserve-root /\n",
//! );
//! assert!(findings.iter().any(|f| f.severity == Severity::Critical));
//! ```

#![forbid(unsafe_code)]

pub mod archive;
pub mod model;
pub mod script_rules;
pub mod tar_audit;

pub use archive::{
    audit_archive_file, locate_package_archive, verify_install_transaction, InstallTarget,
    RepoSignatureInfo,
};
pub use model::{FindingKind, SecurityFinding, SecurityReport, Severity};
pub use script_rules::{audit_script, is_interesting_script_path, strip_shell_comment};
pub use tar_audit::{
    audit_archive_entry, audit_archive_entry_with_link, audit_tar_reader, normalize_tar_path,
};
