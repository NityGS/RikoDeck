//! Domain data structures for `.xbps` security verification.
//!
//! All finding kinds are represented as strongly typed enums so the C++/Qt6 UI
//! wrapper can localize human-readable titles via `QCoreApplication::translate`
//! without losing `lupdate` tracking in `nexoid_es_ES.ts`.

use serde::{Deserialize, Serialize};

/// Severity classification for a single security finding.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Severity {
    /// Non-blocking informational or defense-in-depth warning.
    Warning,
    /// Blocking critical security threat that aborts installation.
    Critical,
}

/// Strongly typed finding identifier mapped to localized titles in C++/Qt6.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum FindingKind {
    DestructiveRmNoPreserveRoot,
    DestructiveRmRootFs,
    DestructiveDiskWipe,
    ForkBomb,
    SudoersBackdoor,
    AuthFileTampering,
    SshBackdoor,
    DangerousSystemChmod,
    RemoteCodeExecPipe,
    ReverseShell,
    ObfuscatedShellExec,
    LdPreloadHijack,
    FirewallDisable,
    ScriptUsesSudo,
    ScriptNetworkDownload,
    ArchivePathTraversal,
    SensitiveAuthFilePayload,
    WorldWritableSystemFile,
    UnexpectedSuidSgid,
    UnsignedRepository,
    PlaintextHttpRepo,
    MissingSig2File,
    ArchiveUnreadable,
    ZstdInitFailed,
    ArchiveOversizedTarEntry,
    ArchiveCorruptedStream,
    ArchiveEmpty,
    ArchiveMissingFromCache,
}

impl FindingKind {
    /// Returns the stable kebab-case rule identifier used by tests and logs.
    ///
    /// ```
    /// use nexoid_audit::FindingKind;
    /// assert_eq!(FindingKind::SudoersBackdoor.rule_id(), "sudoers-backdoor");
    /// assert_eq!(FindingKind::ArchiveOversizedTarEntry.rule_id(), "archive-corrupted");
    /// ```
    #[must_use]
    pub const fn rule_id(self) -> &'static str {
        match self {
            Self::DestructiveRmNoPreserveRoot => "destructive-rm-no-preserve-root",
            Self::DestructiveRmRootFs => "destructive-rm-root-fs",
            Self::DestructiveDiskWipe => "destructive-disk-wipe",
            Self::ForkBomb => "fork-bomb",
            Self::SudoersBackdoor => "sudoers-backdoor",
            Self::AuthFileTampering => "auth-file-tampering",
            Self::SshBackdoor => "ssh-backdoor",
            Self::DangerousSystemChmod => "dangerous-system-chmod",
            Self::RemoteCodeExecPipe => "remote-code-exec-pipe",
            Self::ReverseShell => "reverse-shell",
            Self::ObfuscatedShellExec => "obfuscated-shell-exec",
            Self::LdPreloadHijack => "ld-preload-hijack",
            Self::FirewallDisable => "firewall-disable",
            Self::ScriptUsesSudo => "script-uses-sudo",
            Self::ScriptNetworkDownload => "script-network-download",
            Self::ArchivePathTraversal => "archive-path-traversal",
            Self::SensitiveAuthFilePayload => "sensitive-auth-file-payload",
            Self::WorldWritableSystemFile => "world-writable-system-file",
            Self::UnexpectedSuidSgid => "unexpected-suid-sgid",
            Self::UnsignedRepository => "unsigned-repository",
            Self::PlaintextHttpRepo => "plaintext-http-repo",
            Self::MissingSig2File => "missing-sig2-file",
            Self::ArchiveUnreadable => "archive-unreadable",
            Self::ZstdInitFailed => "zstd-init-failed",
            Self::ArchiveOversizedTarEntry
            | Self::ArchiveCorruptedStream
            | Self::ArchiveEmpty => "archive-corrupted",
            Self::ArchiveMissingFromCache => "archive-missing-from-cache",
        }
    }
}

/// A single structured security finding emitted by an archive or script audit.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SecurityFinding {
    /// Whether this finding blocks installation (`Critical`) or only warns.
    pub severity: Severity,
    /// Stable enum identifying the triggered rule for localization.
    pub kind: FindingKind,
    /// Canonical rule ID string (matches legacy C++ `XbpsSecurityFinding::ruleId`).
    pub rule_id: String,
    /// Package version string (e.g. `evil-1.0_1`).
    pub pkgver: String,
    /// Source file or subsystem (`./INSTALL`, `archive`, `repository`, etc.).
    pub source_file: String,
    /// 1-indexed line number for script findings, or `0` otherwise.
    pub line_number: i32,
    /// Unlocalized detail payload (matched line, normalized path, URL, or error).
    pub detail: String,
    /// Optional POSIX permission bits (`mode & 0o7777`) for mode-related findings.
    pub mode_octal: Option<u32>,
}

/// Aggregated result of auditing one or more `.xbps` packages.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct SecurityReport {
    /// `true` iff `critical_count() == 0`.
    pub passed: bool,
    /// Number of `.xbps` archives opened and scanned.
    pub packages_scanned: i32,
    /// Number of shell scripts / hooks audited inside scanned archives.
    pub scripts_inspected: i32,
    /// Number of archives that could not be located or opened.
    pub archives_missing: i32,
    /// Ordered list of all critical and warning findings.
    pub findings: Vec<SecurityFinding>,
}

impl SecurityReport {
    /// Counts findings with [`Severity::Critical`].
    #[must_use]
    pub fn critical_count(&self) -> usize {
        self.findings
            .iter()
            .filter(|f| f.severity == Severity::Critical)
            .count()
    }

    /// Counts findings with [`Severity::Warning`].
    #[must_use]
    pub fn warning_count(&self) -> usize {
        self.findings
            .iter()
            .filter(|f| f.severity == Severity::Warning)
            .count()
    }

    /// Recomputes [`Self::passed`] from the current finding list.
    pub fn refresh_passed(&mut self) {
        self.passed = self.critical_count() == 0;
    }
}
