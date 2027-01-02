//! Streaming Zstandard `.xbps` archive decompression and transaction auditing.
//!
//! Links against the host system `libzstd` library via `pkg-config` so decompression
//! throughput matches C/SIMD reference performance with zero bundled C code.

use std::collections::HashMap;
use std::fs::File;
use std::io::BufReader;
use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};
use zstd::stream::read::Decoder;

use crate::model::{FindingKind, SecurityFinding, SecurityReport, Severity};
use crate::tar_audit::audit_tar_reader;

/// Repository signing metadata for transaction verification.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RepoSignatureInfo {
    pub url: String,
    pub rsa_signed: bool,
}

/// Single package item inside a previewed XBPS install transaction.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct InstallTarget {
    pub action: String,
    pub pkgver: String,
    pub arch: String,
    pub repo_url: String,
}

fn split_pkg_name_from_pkgver(pkgver: &str) -> &str {
    match pkgver.rfind('-') {
        Some(idx) if idx > 0 => &pkgver[..idx],
        _ => pkgver,
    }
}

fn normalize_repo_url(url: &str) -> &str {
    url.trim_end_matches('/')
}

fn is_http_scheme(url: &str) -> bool {
    url.len() >= 7 && url[..7].eq_ignore_ascii_case("http://")
}

fn is_remote_url(url: &str) -> bool {
    is_http_scheme(url) || (url.len() >= 8 && url[..8].eq_ignore_ascii_case("https://"))
}

/// Locates a downloaded `.xbps` archive inside `cache_dir` or a local `repo_url`.
#[must_use]
pub fn locate_package_archive(
    pkgver: &str,
    arch: &str,
    repo_url: &str,
    cache_dir: &str,
) -> Option<PathBuf> {
    let mut search_dirs: Vec<&str> = Vec::new();
    if !cache_dir.is_empty() {
        search_dirs.push(cache_dir);
    }
    if !repo_url.is_empty() && !is_remote_url(repo_url) {
        search_dirs.push(repo_url);
    }

    for dir in search_dirs {
        let base = Path::new(dir);
        if !arch.is_empty() {
            let exact = base.join(format!("{pkgver}.{arch}.xbps"));
            if exact.exists() {
                return Some(exact);
            }
        }
        let noarch = base.join(format!("{pkgver}.noarch.xbps"));
        if noarch.exists() {
            return Some(noarch);
        }
        if let Ok(entries) = std::fs::read_dir(base) {
            let prefix = format!("{pkgver}.");
            let mut matches: Vec<PathBuf> = entries
                .filter_map(Result::ok)
                .filter_map(|e| {
                    let name = e.file_name();
                    let name_str = name.to_string_lossy();
                    if name_str.starts_with(&prefix)
                        && name_str.ends_with(".xbps")
                        && e.file_type().map(|t| t.is_file()).unwrap_or(false)
                    {
                        Some(e.path())
                    } else {
                        None
                    }
                })
                .collect();
            matches.sort();
            if let Some(first) = matches.into_iter().next() {
                return Some(first);
            }
        }
    }
    None
}

/// Decompresses a `.xbps` (Zstandard-compressed TAR) archive via system `libzstd`
/// and audits all TAR entries, permissions, link targets, and scripts in memory.
#[must_use]
pub fn audit_archive_file(
    archive_path: &Path,
    pkgver: &str,
    repo_url: &str,
    repo_rsa_signed: bool,
    require_sig2: bool,
) -> SecurityReport {
    let mut report = SecurityReport::default();
    let pkg_name = split_pkg_name_from_pkgver(pkgver);

    if !repo_url.is_empty() {
        if !repo_rsa_signed {
            report.findings.push(SecurityFinding {
                severity: Severity::Warning,
                kind: FindingKind::UnsignedRepository,
                rule_id: FindingKind::UnsignedRepository.rule_id().to_string(),
                pkgver: pkgver.to_string(),
                source_file: "repository".to_string(),
                line_number: 0,
                detail: repo_url.to_string(),
                mode_octal: None,
            });
        }
        if is_http_scheme(repo_url) {
            report.findings.push(SecurityFinding {
                severity: Severity::Warning,
                kind: FindingKind::PlaintextHttpRepo,
                rule_id: FindingKind::PlaintextHttpRepo.rule_id().to_string(),
                pkgver: pkgver.to_string(),
                source_file: "repository".to_string(),
                line_number: 0,
                detail: repo_url.to_string(),
                mode_octal: None,
            });
        }
    }

    if require_sig2 && repo_rsa_signed {
        let mut sig2 = archive_path.as_os_str().to_os_string();
        sig2.push(".sig2");
        if !Path::new(&sig2).exists() {
            report.findings.push(SecurityFinding {
                severity: Severity::Warning,
                kind: FindingKind::MissingSig2File,
                rule_id: FindingKind::MissingSig2File.rule_id().to_string(),
                pkgver: pkgver.to_string(),
                source_file: "signature".to_string(),
                line_number: 0,
                detail: PathBuf::from(sig2).to_string_lossy().into_owned(),
                mode_octal: None,
            });
        }
    }

    let file = match File::open(archive_path) {
        Ok(f) => f,
        Err(_) => {
            report.archives_missing = 1;
            report.findings.push(SecurityFinding {
                severity: Severity::Critical,
                kind: FindingKind::ArchiveUnreadable,
                rule_id: FindingKind::ArchiveUnreadable.rule_id().to_string(),
                pkgver: pkgver.to_string(),
                source_file: "archive".to_string(),
                line_number: 0,
                detail: archive_path.to_string_lossy().into_owned(),
                mode_octal: None,
            });
            report.passed = false;
            return report;
        }
    };

    let buf_reader = BufReader::with_capacity(64 * 1024, file);
    let mut decoder = match Decoder::new(buf_reader) {
        Ok(d) => d,
        Err(_) => {
            report.findings.push(SecurityFinding {
                severity: Severity::Critical,
                kind: FindingKind::ZstdInitFailed,
                rule_id: FindingKind::ZstdInitFailed.rule_id().to_string(),
                pkgver: pkgver.to_string(),
                source_file: "archive".to_string(),
                line_number: 0,
                detail: archive_path.to_string_lossy().into_owned(),
                mode_octal: None,
            });
            report.passed = false;
            return report;
        }
    };

    report.packages_scanned = 1;
    audit_tar_reader(&mut decoder, pkgver, pkg_name, &mut report);
    report.refresh_passed();
    report
}

/// Verifies every install/update/reinstall target in a downloaded XBPS transaction.
pub fn verify_install_transaction<F>(
    items: &[InstallTarget],
    repos: &[RepoSignatureInfo],
    cache_dir: &str,
    mut on_progress: F,
) -> SecurityReport
where
    F: FnMut(usize, usize, &str),
{
    let mut combined = SecurityReport::default();
    let repo_signed: HashMap<&str, bool> = repos
        .iter()
        .map(|r| (normalize_repo_url(&r.url), r.rsa_signed))
        .collect();

    let targets: Vec<&InstallTarget> = items
        .iter()
        .filter(|it| {
            let act = it.action.to_ascii_lowercase();
            act == "install" || act == "update" || act == "reinstall"
        })
        .collect();

    let total = targets.len();
    for (idx, item) in targets.iter().enumerate() {
        on_progress(idx + 1, total, &item.pkgver);

        let Some(archive_path) =
            locate_package_archive(&item.pkgver, &item.arch, &item.repo_url, cache_dir)
        else {
            combined.archives_missing += 1;
            combined.findings.push(SecurityFinding {
                severity: Severity::Critical,
                kind: FindingKind::ArchiveMissingFromCache,
                rule_id: FindingKind::ArchiveMissingFromCache.rule_id().to_string(),
                pkgver: item.pkgver.clone(),
                source_file: "archive".to_string(),
                line_number: 0,
                detail: format!("{} ({})", item.pkgver, item.arch),
                mode_octal: None,
            });
            continue;
        };

        let is_remote = is_remote_url(&item.repo_url);
        let rsa_signed = repo_signed
            .get(normalize_repo_url(&item.repo_url))
            .copied()
            .unwrap_or(true);

        let single = audit_archive_file(
            &archive_path,
            &item.pkgver,
            &item.repo_url,
            rsa_signed,
            is_remote,
        );
        combined.packages_scanned += single.packages_scanned;
        combined.scripts_inspected += single.scripts_inspected;
        combined.archives_missing += single.archives_missing;
        combined.findings.extend(single.findings);
    }

    combined.refresh_passed();
    combined
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    fn make_tar_bytes(files: &[(&str, &[u8])]) -> Vec<u8> {
        let mut out = Vec::new();
        for &(path, data) in files {
            let mut hdr = [0u8; 512];
            let pbytes = path.as_bytes();
            hdr[..pbytes.len()].copy_from_slice(pbytes);
            hdr[100..108].copy_from_slice(b"0000755\0");
            let size_oct = format!("{:011o}\0", data.len());
            hdr[124..136].copy_from_slice(size_oct.as_bytes());
            hdr[156] = b'0';
            hdr[257..263].copy_from_slice(b"ustar\0");
            hdr[263..265].copy_from_slice(b"00");
            out.extend_from_slice(&hdr);
            out.extend_from_slice(data);
            let rem = data.len() % 512;
            if rem != 0 {
                out.resize(out.len() + (512 - rem), 0);
            }
        }
        out.resize(out.len() + 1024, 0);
        out
    }

    fn write_zstd_archive(path: &Path, files: &[(&str, &[u8])]) {
        let tar = make_tar_bytes(files);
        let file = File::create(path).expect("create temp xbps");
        let mut enc = zstd::stream::write::Encoder::new(file, 1).expect("zstd encoder");
        enc.write_all(&tar).expect("write tar");
        enc.finish().expect("finish zstd");
    }

    #[test]
    fn audits_evil_and_clean_zstd_xbps_archives() {
        let dir = std::env::temp_dir().join(format!("nexoid_audit_test_{}", std::process::id()));
        let _ = std::fs::create_dir_all(&dir);

        let evil = dir.join("evil-1.0_1.x86_64.xbps");
        write_zstd_archive(
            &evil,
            &[("./INSTALL", b"#!/bin/sh\nsudo rm -rf --no-preserve-root /\n")],
        );
        let rep = audit_archive_file(
            &evil,
            "evil-1.0_1",
            "https://repo-fastly.voidlinux.org/current",
            true,
            false,
        );
        assert!(!rep.passed);
        assert_eq!(rep.packages_scanned, 1);
        assert_eq!(rep.scripts_inspected, 1);
        assert!(rep.critical_count() >= 1);

        let clean = dir.join("clean-1.0_1.x86_64.xbps");
        write_zstd_archive(&clean, &[("./INSTALL", b"#!/bin/sh\nexit 0\n")]);
        let clean_rep = audit_archive_file(
            &clean,
            "clean-1.0_1",
            "https://repo-fastly.voidlinux.org/current",
            true,
            false,
        );
        assert!(clean_rep.passed);
        assert_eq!(clean_rep.critical_count(), 0);
        assert_eq!(clean_rep.warning_count(), 0);

        let _ = std::fs::remove_dir_all(&dir);
    }
}
