//! Safe Linux `/proc` process scanner using `MetadataExt::uid()`.

use std::collections::HashSet;
use std::fs::File;
use std::io::Read;
use std::os::unix::fs::MetadataExt;
use std::path::Path;

use crate::model::ProcEntry;

const MAX_CMDLINE_BYTES: u64 = 4096;
const MAX_ENVIRON_BYTES: u64 = 65536;

/// Lexically normalizes a POSIX path like `QDir::cleanPath`.
#[must_use]
pub(crate) fn clean_path(raw: &str) -> String {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return String::new();
    }
    let is_abs = trimmed.starts_with('/');
    let mut stack: Vec<&str> = Vec::new();
    for seg in trimmed.split('/') {
        match seg {
            "" | "." => {}
            ".." => {
                if let Some(&top) = stack.last() {
                    if top != ".." {
                        stack.pop();
                    } else if !is_abs {
                        stack.push("..");
                    }
                } else if !is_abs {
                    stack.push("..");
                }
            }
            other => stack.push(other),
        }
    }
    if is_abs {
        if stack.is_empty() {
            "/".to_string()
        } else {
            format!("/{}", stack.join("/"))
        }
    } else if stack.is_empty() {
        ".".to_string()
    } else {
        stack.join("/")
    }
}

fn read_capped_bytes(path: &Path, limit: u64) -> Option<Vec<u8>> {
    let f = File::open(path).ok()?;
    let mut buf = Vec::new();
    f.take(limit).read_to_end(&mut buf).ok()?;
    Some(buf)
}

fn extract_env_var<'a>(raw_env: &'a [u8], key_with_eq: &[u8]) -> Option<&'a str> {
    for entry in raw_env.split(|&b| b == 0) {
        if let Some(val) = entry.strip_prefix(key_with_eq) {
            return std::str::from_utf8(val).ok();
        }
    }
    None
}

/// Returns the current effective UID by inspecting `/proc/self` (100% Safe Rust).
#[must_use]
pub fn current_uid() -> u32 {
    std::fs::metadata("/proc/self")
        .map(|m| m.uid())
        .unwrap_or(u32::MAX)
}

/// Scans `/proc` for all live processes owned by `my_uid` (excluding `self_pid`).
#[must_use]
pub fn scan_user_processes(my_uid: u32, self_pid: i64, scan_appimage_env: bool) -> Vec<ProcEntry> {
    let Ok(entries) = std::fs::read_dir("/proc") else {
        return Vec::new();
    };
    let mut out = Vec::with_capacity(128);

    for entry in entries.filter_map(Result::ok) {
        let name_os = entry.file_name();
        let Some(name) = name_os.to_str() else {
            continue;
        };
        let Ok(pid) = name.parse::<i64>() else {
            continue;
        };
        if pid <= 1 || pid == self_pid {
            continue;
        }

        let pid_path = entry.path();
        let Ok(meta) = std::fs::metadata(&pid_path) else {
            continue;
        };
        if meta.uid() != my_uid {
            continue;
        }

        let mut proc_entry = ProcEntry {
            pid,
            ..Default::default()
        };

        if let Some(comm_bytes) = read_capped_bytes(&pid_path.join("comm"), 256) {
            proc_entry.comm_lower = String::from_utf8_lossy(&comm_bytes)
                .trim()
                .to_ascii_lowercase();
        }

        if let Ok(target) = std::fs::read_link(pid_path.join("exe")) {
            let mut t_str = target.to_string_lossy().into_owned();
            if let Some(stripped) = t_str.strip_suffix(" (deleted)") {
                t_str = stripped.to_string();
            }
            proc_entry.exe_path_clean = clean_path(&t_str);
            if let Some(base) = Path::new(&t_str).file_name().and_then(|n| n.to_str()) {
                proc_entry.exe_base_lower = base.to_ascii_lowercase();
            }
        }

        if scan_appimage_env {
            if let Some(mut raw_cmd) = read_capped_bytes(&pid_path.join("cmdline"), MAX_CMDLINE_BYTES)
            {
                for b in &mut raw_cmd {
                    if *b == 0 {
                        *b = b' ';
                    }
                }
                proc_entry.cmdline = String::from_utf8_lossy(&raw_cmd).trim().to_string();
            }

            if let Some(raw_env) = read_capped_bytes(&pid_path.join("environ"), MAX_ENVIRON_BYTES) {
                if let Some(appimg) = extract_env_var(&raw_env, b"APPIMAGE=") {
                    if !appimg.is_empty() {
                        proc_entry.app_image_env = clean_path(appimg);
                    }
                }
                if let Some(sid) = extract_env_var(&raw_env, b"SteamAppId=") {
                    if !sid.is_empty() && sid != "0" {
                        proc_entry.steam_app_id = sid.to_string();
                    }
                }
                if proc_entry.steam_app_id.is_empty() {
                    if let Some(sgid) = extract_env_var(&raw_env, b"SteamGameId=") {
                        if !sgid.is_empty() && sgid != "0" {
                            proc_entry.steam_app_id = sgid.to_string();
                        }
                    }
                }
                if let Some(wpfx) = extract_env_var(&raw_env, b"WINEPREFIX=") {
                    if !wpfx.is_empty() {
                        proc_entry.wine_prefix_env = clean_path(wpfx);
                    }
                }
            }
        }

        if !proc_entry.comm_lower.is_empty()
            || !proc_entry.exe_base_lower.is_empty()
            || !proc_entry.app_image_env.is_empty()
            || !proc_entry.steam_app_id.is_empty()
        {
            out.push(proc_entry);
        }
    }

    out
}

/// Lightweight `/proc/<pid>/comm` collector for `OrphanScanner` when no snapshot was preloaded.
#[must_use]
pub fn collect_user_running_process_names(my_uid: u32) -> Vec<String> {
    let Ok(entries) = std::fs::read_dir("/proc") else {
        return Vec::new();
    };
    let mut names = HashSet::new();
    for entry in entries.filter_map(Result::ok) {
        let name_os = entry.file_name();
        let Some(name) = name_os.to_str() else {
            continue;
        };
        if name.parse::<i64>().is_err() {
            continue;
        }
        let pid_path = entry.path();
        let Ok(meta) = std::fs::metadata(&pid_path) else {
            continue;
        };
        if meta.uid() != my_uid {
            continue;
        }
        if let Some(comm_bytes) = read_capped_bytes(&pid_path.join("comm"), 256) {
            let comm = String::from_utf8_lossy(&comm_bytes)
                .trim()
                .to_ascii_lowercase();
            if comm.chars().count() >= 3 {
                names.insert(comm);
            }
        }
    }
    let mut list: Vec<String> = names.into_iter().collect();
    list.sort();
    list
}
