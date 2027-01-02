//! Pure Safe Rust TAR/PAX/GNU header parser and archive entry security auditor.
//!
//! Handles POSIX ustar, GNU longname (`L`), GNU longlink (`K`), and full PAX
//! extended headers (`x` with `path=`, `linkpath=`, and `size=` overrides)
//! without raw pointer arithmetic or disk extraction.

use std::io::Read;

use crate::model::{FindingKind, SecurityFinding, SecurityReport, Severity};
use crate::script_rules::{audit_script, is_interesting_script_path};

/// 1 TiB sanity ceiling guarding against malformed or overflowed TAR sizes.
const MAX_ALLOWED_TAR_ENTRY_SIZE: u64 = 1u64 << 40;
/// Maximum script payload buffered into memory for regex inspection (512 KiB).
const MAX_SCRIPT_BYTES: u64 = 512 * 1024;
/// Maximum PAX/GNU metadata payload buffered into memory (64 KiB).
const MAX_META_BYTES: u64 = 64 * 1024;

/// Normalizes a raw TAR entry path to a leading-`/` canonical display string.
///
/// ```
/// use nexoid_audit::normalize_tar_path;
/// assert_eq!(normalize_tar_path("./usr/bin/foo"), "/usr/bin/foo");
/// assert_eq!(normalize_tar_path("etc/sudoers"), "/etc/sudoers");
/// ```
#[must_use]
pub fn normalize_tar_path(raw: &str) -> String {
    let mut p = raw.trim();
    while let Some(rest) = p.strip_prefix("./") {
        p = rest;
    }
    if p.starts_with('/') {
        p.to_string()
    } else {
        format!("/{p}")
    }
}

fn is_allowed_core_auth_package(pkg_name: &str) -> bool {
    matches!(
        pkg_name,
        "sudo" | "base-files" | "shadow" | "glibc" | "musl" | "opendoas"
    )
}

fn is_sensitive_auth_path(norm_path: &str) -> bool {
    norm_path == "/etc/sudoers"
        || norm_path.starts_with("/etc/sudoers.d/")
        || norm_path == "/etc/shadow"
        || norm_path == "/etc/passwd"
        || norm_path == "/etc/ld.so.preload"
        || norm_path == "/root/.ssh/authorized_keys"
}

fn is_known_legit_suid_binary(norm_path: &str) -> bool {
    let base = norm_path.rsplit('/').next().unwrap_or(norm_path);
    matches!(
        base,
        "sudo"
            | "su"
            | "doas"
            | "passwd"
            | "chfn"
            | "chsh"
            | "gpasswd"
            | "newgrp"
            | "mount"
            | "umount"
            | "pkexec"
            | "polkit-agent-helper-1"
            | "fusermount"
            | "fusermount3"
            | "unix_chkpwd"
            | "dbus-daemon-launch-helper"
            | "chrome-sandbox"
            | "bwrap"
            | "newuidmap"
            | "newgidmap"
            | "ping"
            | "ping6"
            | "Xorg.wrap"
            | "ksu"
            | "kcheckpass"
            | "expiry"
            | "chage"
            | "crontab"
            | "wall"
            | "write"
            | "ssh-keysign"
    )
}

/// Audits a single TAR entry path, POSIX mode, and type flag (without link target).
#[must_use]
pub fn audit_archive_entry(
    pkgver: &str,
    pkg_name: &str,
    entry_path: &str,
    mode: u32,
    type_flag: u8,
) -> Vec<SecurityFinding> {
    audit_archive_entry_with_link(pkgver, pkg_name, entry_path, mode, type_flag, None)
}

/// Audits a single TAR entry including an optional symlink/hardlink target.
///
/// In addition to checking `entry_path` for `..` traversal, sensitive auth file
/// payloads, world-writable system binaries, and unexpected SUID/SGID bits, this
/// checks whether a symlink (`'2'`) or hardlink (`'1'`) points directly at a
/// sensitive authentication/privilege file.
#[must_use]
pub fn audit_archive_entry_with_link(
    pkgver: &str,
    pkg_name: &str,
    entry_path: &str,
    mode: u32,
    type_flag: u8,
    link_target: Option<&str>,
) -> Vec<SecurityFinding> {
    let mut findings = Vec::new();
    if entry_path.is_empty() {
        return findings;
    }

    // 1. Path traversal check (".." component)
    if entry_path.split('/').any(|seg| seg == "..") {
        findings.push(SecurityFinding {
            severity: Severity::Critical,
            kind: FindingKind::ArchivePathTraversal,
            rule_id: FindingKind::ArchivePathTraversal.rule_id().to_string(),
            pkgver: pkgver.to_string(),
            source_file: "archive".to_string(),
            line_number: 0,
            detail: entry_path.to_string(),
            mode_octal: None,
        });
        return findings;
    }

    let norm_path = normalize_tar_path(entry_path);
    let is_regular = type_flag == b'0' || type_flag == 0;
    let is_link = type_flag == b'1' || type_flag == b'2';

    // 2. Sensitive system authentication/privilege files written or linked by non-core packages
    let mut flagged_sensitive = false;
    if (is_regular || is_link)
        && is_sensitive_auth_path(&norm_path)
        && !is_allowed_core_auth_package(pkg_name)
    {
        flagged_sensitive = true;
        findings.push(SecurityFinding {
            severity: Severity::Critical,
            kind: FindingKind::SensitiveAuthFilePayload,
            rule_id: FindingKind::SensitiveAuthFilePayload.rule_id().to_string(),
            pkgver: pkgver.to_string(),
            source_file: norm_path.clone(),
            line_number: 0,
            detail: norm_path.clone(),
            mode_octal: None,
        });
    }

    // 2b. Symlink/hardlink target pointing directly at a sensitive auth file
    if !flagged_sensitive && is_link && !is_allowed_core_auth_package(pkg_name) {
        if let Some(target) = link_target.filter(|t| !t.trim().is_empty()) {
            let norm_target = normalize_tar_path(target);
            if is_sensitive_auth_path(&norm_target) {
                findings.push(SecurityFinding {
                    severity: Severity::Critical,
                    kind: FindingKind::SensitiveAuthFilePayload,
                    rule_id: FindingKind::SensitiveAuthFilePayload.rule_id().to_string(),
                    pkgver: pkgver.to_string(),
                    source_file: norm_path.clone(),
                    line_number: 0,
                    detail: format!("{norm_path} -> {norm_target}"),
                    mode_octal: None,
                });
            }
        }
    }

    // 3. World-writable system binaries or configs (o+w)
    if is_regular && (mode & 0o002) != 0 {
        let in_sensitive_dir = norm_path.starts_with("/usr/bin/")
            || norm_path.starts_with("/usr/sbin/")
            || norm_path.starts_with("/bin/")
            || norm_path.starts_with("/sbin/")
            || norm_path.starts_with("/usr/libexec/")
            || norm_path.starts_with("/etc/");
        if in_sensitive_dir {
            findings.push(SecurityFinding {
                severity: Severity::Critical,
                kind: FindingKind::WorldWritableSystemFile,
                rule_id: FindingKind::WorldWritableSystemFile.rule_id().to_string(),
                pkgver: pkgver.to_string(),
                source_file: norm_path.clone(),
                line_number: 0,
                detail: norm_path.clone(),
                mode_octal: Some(mode & 0o7777),
            });
        }
    }

    // 4. Unexpected SUID/SGID binary
    if is_regular && (mode & 0o6000) != 0 && !is_known_legit_suid_binary(&norm_path) {
        findings.push(SecurityFinding {
            severity: Severity::Warning,
            kind: FindingKind::UnexpectedSuidSgid,
            rule_id: FindingKind::UnexpectedSuidSgid.rule_id().to_string(),
            pkgver: pkgver.to_string(),
            source_file: norm_path.clone(),
            line_number: 0,
            detail: norm_path,
            mode_octal: Some(mode & 0o7777),
        });
    }

    findings
}

fn parse_tar_octal(field: &[u8]) -> u64 {
    // Support GNU binary base-256 extension (high bit set on first byte).
    if let Some(&first) = field.first() {
        if (first & 0x80) != 0 {
            let mut val = 0u64;
            for &b in &field[1..] {
                val = (val << 8) | u64::from(b);
            }
            return val;
        }
    }

    let mut value = 0u64;
    let mut started = false;
    for &b in field {
        if !started && (b == b' ' || b == 0) {
            continue;
        }
        if (b'0'..=b'7').contains(&b) {
            started = true;
            value = (value << 3) | u64::from(b - b'0');
        } else {
            break;
        }
    }
    value
}

fn extract_tar_string(field: &[u8]) -> String {
    let end = field.iter().position(|&b| b == 0).unwrap_or(field.len());
    String::from_utf8_lossy(&field[..end]).into_owned()
}

#[derive(Default)]
struct PaxOverrides {
    path: Option<String>,
    linkpath: Option<String>,
    size: Option<u64>,
}

/// Parses PAX extended header records (`"<len> <key>=<value>\n"`), extracting
/// `path`, `linkpath`, and `size` overrides across all records.
fn parse_pax_records(pax_data: &[u8]) -> PaxOverrides {
    let mut out = PaxOverrides::default();
    let mut pos = 0usize;
    while pos < pax_data.len() {
        let Some(rel_sp) = pax_data[pos..].iter().position(|&b| b == b' ') else {
            break;
        };
        let sp = pos + rel_sp;
        let Ok(len_str) = std::str::from_utf8(&pax_data[pos..sp]) else {
            break;
        };
        let Ok(rec_len) = len_str.parse::<usize>() else {
            break;
        };
        if rec_len == 0 || pos.saturating_add(rec_len) > pax_data.len() || sp + 1 > pos + rec_len {
            break;
        }
        let body = &pax_data[sp + 1..pos + rec_len];
        let body = body.strip_suffix(b"\n").unwrap_or(body);
        if let Some(eq) = body.iter().position(|&b| b == b'=') {
            let key = &body[..eq];
            let val = &body[eq + 1..];
            match key {
                b"path" => out.path = Some(String::from_utf8_lossy(val).into_owned()),
                b"linkpath" => out.linkpath = Some(String::from_utf8_lossy(val).into_owned()),
                b"size" => {
                    if let Ok(s) = std::str::from_utf8(val) {
                        if let Ok(n) = s.trim().parse::<u64>() {
                            out.size = Some(n);
                        }
                    }
                }
                _ => {}
            }
        }
        pos += rec_len;
    }
    out
}

fn read_header_block<R: Read>(reader: &mut R, block: &mut [u8; 512]) -> Result<bool, String> {
    let mut filled = 0usize;
    while filled < 512 {
        match reader.read(&mut block[filled..]) {
            Ok(0) => {
                if filled == 0 {
                    return Ok(false);
                }
                return Err("Truncated or empty Zstandard archive stream.".to_string());
            }
            Ok(n) => filled += n,
            Err(e) => return Err(e.to_string()),
        }
    }
    Ok(true)
}

fn read_exact_bytes<R: Read>(reader: &mut R, len: usize) -> Result<Vec<u8>, String> {
    let mut buf = vec![0u8; len];
    reader.read_exact(&mut buf).map_err(|e| e.to_string())?;
    Ok(buf)
}

fn skip_exact_bytes<R: Read>(reader: &mut R, mut count: u64, scratch: &mut [u8]) -> Result<(), String> {
    while count > 0 {
        let want = usize::try_from(count.min(scratch.len() as u64)).unwrap_or(scratch.len());
        let n = reader.read(&mut scratch[..want]).map_err(|e| e.to_string())?;
        if n == 0 {
            return Err("Truncated or empty Zstandard archive stream.".to_string());
        }
        count -= n as u64;
    }
    Ok(())
}

/// Streams a decompressed TAR byte stream and appends all findings to `report`.
pub fn audit_tar_reader<R: Read>(
    reader: &mut R,
    pkgver: &str,
    pkg_name: &str,
    report: &mut SecurityReport,
) {
    let mut pending_pax = PaxOverrides::default();
    let mut pending_gnu_longname: Option<String> = None;
    let mut pending_gnu_longlink: Option<String> = None;
    let mut zero_blocks: u32 = 0;
    let mut entries_seen: u64 = 0;
    let mut stream_err: Option<String> = None;
    let mut scratch = vec![0u8; 64 * 1024];

    let mut header = [0u8; 512];
    loop {
        match read_header_block(reader, &mut header) {
            Ok(true) => {}
            Ok(false) => break,
            Err(e) => {
                stream_err = Some(e);
                break;
            }
        }

        if header.iter().all(|&b| b == 0) {
            zero_blocks += 1;
            if zero_blocks >= 2 {
                break;
            }
            continue;
        }
        zero_blocks = 0;
        entries_seen += 1;

        let base_name = extract_tar_string(&header[0..100]);
        let mode = parse_tar_octal(&header[100..108]) as u32;
        let header_size = parse_tar_octal(&header[124..136]);
        let type_flag = header[156];
        let header_link = extract_tar_string(&header[157..257]);
        let prefix = extract_tar_string(&header[345..500]);

        let file_size = if type_flag != b'x' && type_flag != b'g' && type_flag != b'L' && type_flag != b'K' {
            pending_pax.size.take().unwrap_or(header_size)
        } else {
            header_size
        };

        if file_size > MAX_ALLOWED_TAR_ENTRY_SIZE {
            report.findings.push(SecurityFinding {
                severity: Severity::Critical,
                kind: FindingKind::ArchiveOversizedTarEntry,
                rule_id: FindingKind::ArchiveOversizedTarEntry.rule_id().to_string(),
                pkgver: pkgver.to_string(),
                source_file: "archive".to_string(),
                line_number: 0,
                detail: base_name,
                mode_octal: None,
            });
            break;
        }

        let padded_size = file_size.div_ceil(512).saturating_mul(512);
        let pad_bytes = padded_size - file_size;

        // PAX extended header ('x'), GNU longname ('L'), or GNU longlink ('K')
        if matches!(type_flag, b'x' | b'L' | b'K') {
            if file_size > 0 && file_size <= MAX_META_BYTES {
                let meta = match read_exact_bytes(reader, file_size as usize) {
                    Ok(m) => m,
                    Err(e) => {
                        stream_err = Some(e);
                        break;
                    }
                };
                if pad_bytes > 0 {
                    if let Err(e) = skip_exact_bytes(reader, pad_bytes, &mut scratch) {
                        stream_err = Some(e);
                        break;
                    }
                }
                match type_flag {
                    b'x' => {
                        let parsed = parse_pax_records(&meta);
                        if parsed.path.is_some() {
                            pending_pax.path = parsed.path;
                        }
                        if parsed.linkpath.is_some() {
                            pending_pax.linkpath = parsed.linkpath;
                        }
                        if parsed.size.is_some() {
                            pending_pax.size = parsed.size;
                        }
                    }
                    b'L' => {
                        let trimmed = meta.strip_suffix(b"\0").unwrap_or(&meta);
                        pending_gnu_longname =
                            Some(String::from_utf8_lossy(trimmed).into_owned());
                    }
                    b'K' => {
                        let trimmed = meta.strip_suffix(b"\0").unwrap_or(&meta);
                        pending_gnu_longlink =
                            Some(String::from_utf8_lossy(trimmed).into_owned());
                    }
                    _ => {}
                }
            } else if padded_size > 0 {
                if let Err(e) = skip_exact_bytes(reader, padded_size, &mut scratch) {
                    stream_err = Some(e);
                    break;
                }
            }
            continue;
        }

        // Global PAX header ('g'): skip safely
        if type_flag == b'g' {
            if padded_size > 0 {
                if let Err(e) = skip_exact_bytes(reader, padded_size, &mut scratch) {
                    stream_err = Some(e);
                    break;
                }
            }
            continue;
        }

        let entry_path = if let Some(p) = pending_pax.path.take() {
            p
        } else if let Some(g) = pending_gnu_longname.take() {
            g
        } else if !prefix.is_empty() {
            format!("{prefix}/{base_name}")
        } else {
            base_name
        };

        let link_target = pending_pax
            .linkpath
            .take()
            .or_else(|| pending_gnu_longlink.take())
            .or_else(|| (!header_link.is_empty()).then_some(header_link));

        let entry_findings = audit_archive_entry_with_link(
            pkgver,
            pkg_name,
            &entry_path,
            mode,
            type_flag,
            link_target.as_deref(),
        );
        report.findings.extend(entry_findings);

        let is_regular = type_flag == b'0' || type_flag == 0;
        if is_regular
            && file_size > 0
            && file_size <= MAX_SCRIPT_BYTES
            && is_interesting_script_path(&entry_path)
        {
            let content = match read_exact_bytes(reader, file_size as usize) {
                Ok(c) => c,
                Err(e) => {
                    stream_err = Some(e);
                    break;
                }
            };
            if pad_bytes > 0 {
                if let Err(e) = skip_exact_bytes(reader, pad_bytes, &mut scratch) {
                    stream_err = Some(e);
                    break;
                }
            }
            report.scripts_inspected += 1;
            let text = String::from_utf8_lossy(&content);
            report
                .findings
                .extend(audit_script(pkgver, &entry_path, &text));
        } else if padded_size > 0 {
            if let Err(e) = skip_exact_bytes(reader, padded_size, &mut scratch) {
                stream_err = Some(e);
                break;
            }
        }
    }

    if let Some(err) = stream_err {
        report.findings.push(SecurityFinding {
            severity: Severity::Critical,
            kind: FindingKind::ArchiveCorruptedStream,
            rule_id: FindingKind::ArchiveCorruptedStream.rule_id().to_string(),
            pkgver: pkgver.to_string(),
            source_file: "archive".to_string(),
            line_number: 0,
            detail: err,
            mode_octal: None,
        });
    } else if entries_seen == 0 {
        report.findings.push(SecurityFinding {
            severity: Severity::Critical,
            kind: FindingKind::ArchiveEmpty,
            rule_id: FindingKind::ArchiveEmpty.rule_id().to_string(),
            pkgver: pkgver.to_string(),
            source_file: "archive".to_string(),
            line_number: 0,
            detail: String::new(),
            mode_octal: None,
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn flags_traversal_world_writable_and_sensitive_symlink_target() {
        let trav = audit_archive_entry("bad-1.0_1", "bad", "../../etc/cron.d/pwn", 0o644, b'0');
        assert!(trav
            .iter()
            .any(|f| f.kind == FindingKind::ArchivePathTraversal));

        let ww = audit_archive_entry("bad-1.0_1", "bad", "./usr/bin/helper", 0o777, b'0');
        assert!(ww
            .iter()
            .any(|f| f.kind == FindingKind::WorldWritableSystemFile && f.mode_octal == Some(0o777)));

        let link = audit_archive_entry_with_link(
            "bad-1.0_1",
            "bad",
            "./usr/share/foo/link",
            0o777,
            b'2',
            Some("/etc/shadow"),
        );
        assert!(link
            .iter()
            .any(|f| f.kind == FindingKind::SensitiveAuthFilePayload));
    }

    #[test]
    fn parses_multi_record_pax_headers() {
        let r1 = b"25 path=./usr/bin/long\n";
        let r2 = b"20 linkpath=/etc/a\n";
        let r3 = b"12 size=42\n";
        let mut raw = Vec::new();
        raw.extend_from_slice(format!("{} path=./usr/bin/long\n", " path=./usr/bin/long\n".len() + 2).as_bytes());
        raw.extend_from_slice(format!("{} linkpath=/etc/a\n", " linkpath=/etc/a\n".len() + 2).as_bytes());
        raw.extend_from_slice(format!("{} size=42\n", " size=42\n".len() + 2).as_bytes());
        let _ = (r1, r2, r3);
        let parsed = parse_pax_records(&raw);
        assert_eq!(parsed.path.as_deref(), Some("./usr/bin/long"));
        assert_eq!(parsed.linkpath.as_deref(), Some("/etc/a"));
        assert_eq!(parsed.size, Some(42));
    }
}
