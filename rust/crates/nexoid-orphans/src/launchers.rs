//! Broken user `.desktop` launcher & autostart scanner.

use std::collections::HashSet;
use std::fs::File;
use std::io::{BufRead, BufReader};
use std::os::unix::fs::PermissionsExt;
use std::path::Path;
use std::sync::OnceLock;

use nexoid_resolver::clean_abs;
use regex::Regex;

use crate::model::{OrphanCandidate, OrphanCategory, OrphanReasonKind, OrphanScanReq};

#[derive(Default)]
struct DesktopLauncherInfo {
    entry_type: String,
    name: String,
    exec_line: String,
    try_exec: String,
    hidden: bool,
    no_display: bool,
}

fn parse_desktop_entry_header(path: &Path) -> DesktopLauncherInfo {
    let mut info = DesktopLauncherInfo::default();
    let Ok(f) = File::open(path) else {
        return info;
    };
    let reader = BufReader::new(f);
    let mut in_desktop_entry = false;

    for line in reader.lines().map_while(Result::ok) {
        let trimmed = line.trim();
        if trimmed.is_empty() || trimmed.starts_with('#') {
            continue;
        }
        if trimmed.starts_with('[') && trimmed.ends_with(']') {
            if in_desktop_entry {
                break;
            }
            in_desktop_entry = trimmed == "[Desktop Entry]";
            continue;
        }
        if !in_desktop_entry {
            continue;
        }
        let Some((k, v)) = trimmed.split_once('=') else {
            continue;
        };
        let key = k.trim();
        let val = v.trim();
        match key {
            "Type" => info.entry_type = val.to_string(),
            "Name" => info.name = val.to_string(),
            "Exec" => info.exec_line = val.to_string(),
            "TryExec" => info.try_exec = val.to_string(),
            "Hidden" => info.hidden = val.eq_ignore_ascii_case("true"),
            "NoDisplay" => info.no_display = val.eq_ignore_ascii_case("true"),
            _ => {}
        }
    }
    info
}

fn split_exec_tokens(exec_line: &str) -> Vec<String> {
    let mut tokens = Vec::new();
    let mut current = String::new();
    let mut quote: Option<char> = None;
    let mut escaped = false;

    for ch in exec_line.chars() {
        if escaped {
            current.push(ch);
            escaped = false;
            continue;
        }
        if ch == '\\' && quote != Some('\'') {
            escaped = true;
            continue;
        }
        if let Some(q) = quote {
            if ch == q {
                quote = None;
            } else {
                current.push(ch);
            }
            continue;
        }
        if ch == '"' || ch == '\'' {
            quote = Some(ch);
            continue;
        }
        if ch.is_whitespace() {
            if !current.is_empty() {
                tokens.push(std::mem::take(&mut current));
            }
            continue;
        }
        current.push(ch);
    }
    if !current.is_empty() {
        tokens.push(current);
    }
    tokens
}

fn is_safe_helper_command(cmd_lower: &str) -> bool {
    matches!(
        cmd_lower,
        "xdg-open"
            | "kioclient"
            | "kioclient5"
            | "kioclient6"
            | "dbus-send"
            | "qdbus"
            | "qdbus6"
            | "qdbus-qt6"
            | "xprop"
            | "xrandr"
            | "setxkbmap"
            | "sh"
            | "bash"
            | "dash"
            | "fish"
            | "zsh"
            | "true"
            | "false"
            | "sleep"
            | "kdialog"
            | "notify-send"
    )
}

fn is_wrapper_command(cmd_lower: &str) -> bool {
    matches!(
        cmd_lower,
        "env"
            | "kstart"
            | "kstart5"
            | "kstart6"
            | "prime-run"
            | "gamemoderun"
            | "mangohud"
            | "nice"
            | "ionice"
            | "nohup"
            | "setsid"
            | "firejail"
    )
}

fn find_in_path(cmd: &str, path_env: &str) -> bool {
    for dir in path_env.split(':').filter(|s| !s.is_empty()) {
        let candidate = Path::new(dir).join(cmd);
        if let Ok(meta) = std::fs::metadata(&candidate) {
            if meta.is_file() && (meta.permissions().mode() & 0o111) != 0 {
                return true;
            }
        }
    }
    false
}

fn executable_exists(
    cmd: &str,
    installed_execs: &HashSet<String>,
    using_override_env: bool,
    path_env: &str,
) -> bool {
    if cmd.is_empty() {
        return true;
    }
    if cmd.starts_with('/') {
        return Path::new(cmd).exists();
    }
    if installed_execs.contains(&cmd.to_lowercase()) {
        return true;
    }
    if !using_override_env {
        return find_in_path(cmd, path_env);
    }
    false
}

pub(crate) fn resolve_symlink_target_abs(link_path: &Path) -> Option<String> {
    let raw = std::fs::read_link(link_path).ok()?;
    let joined = if raw.is_absolute() {
        raw
    } else {
        link_path
            .parent()
            .unwrap_or_else(|| Path::new("/"))
            .join(raw)
    };
    Some(clean_abs(&joined.to_string_lossy()))
}

/// Scans `~/.local/share/applications` and `~/.config/autostart` for broken `.desktop` entries.
pub fn scan_broken_launchers<F, G>(
    req: &OrphanScanReq,
    home: &str,
    active_flatpaks: &HashSet<String>,
    installed_execs: &HashSet<String>,
    is_protected_or_claimed: F,
    mut push_orphan: G,
) where
    F: Fn(&str) -> bool,
    G: FnMut(OrphanCandidate),
{
    static ABS_PATH_RE: OnceLock<Regex> = OnceLock::new();
    let abs_path_re = ABS_PATH_RE
        .get_or_init(|| Regex::new(r#"(?:^|[\s"';&|])(/(?:[A-Za-z0-9_.+@-]+/)*[A-Za-z0-9_.+@-]+)"#).unwrap());

    let launcher_dirs = [
        (".local/share/applications", OrphanCategory::Data, false),
        (".config/autostart", OrphanCategory::Config, true),
    ];

    for &(rel_dir, category, is_autostart) in &launcher_dirs {
        let dir_path = Path::new(home).join(rel_dir);
        let Ok(entries) = std::fs::read_dir(&dir_path) else {
            continue;
        };
        let mut files: Vec<_> = entries
            .filter_map(Result::ok)
            .map(|e| e.path())
            .filter(|p| {
                p.file_name()
                    .and_then(|n| n.to_str())
                    .is_some_and(|n| n.ends_with(".desktop"))
            })
            .collect();
        files.sort();

        for path in files {
            let Ok(sym_meta) = std::fs::symlink_metadata(&path) else {
                continue;
            };
            let is_sym = sym_meta.file_type().is_symlink();
            if !is_sym && !sym_meta.file_type().is_file() {
                continue;
            }
            let abs_path = clean_abs(&path.to_string_lossy());
            if is_protected_or_claimed(&abs_path) {
                continue;
            }

            let file_name = path
                .file_name()
                .and_then(|n| n.to_str())
                .unwrap_or_default();
            let base_name = file_name.strip_suffix(".desktop").unwrap_or(file_name);

            if is_sym {
                if let Some(target_abs) = resolve_symlink_target_abs(&path) {
                    if !Path::new(&target_abs).exists() {
                        push_orphan(OrphanCandidate {
                            path: abs_path,
                            app_hint: base_name.to_string(),
                            category,
                            is_flatpak: false,
                            is_browser_integration_stub: false,
                            is_broken_launcher: true,
                            is_broken_symlink: true,
                            is_directory: false,
                            reason_kind: OrphanReasonKind::BrokenLauncherSymlink,
                            reason_arg: target_abs,
                        });
                        continue;
                    }
                }
            }

            let dli = parse_desktop_entry_header(&path);
            if dli.hidden
                || (!dli.entry_type.is_empty() && !dli.entry_type.eq_ignore_ascii_case("Application"))
            {
                continue;
            }
            if !is_autostart
                && dli.no_display
                && (Path::new(&format!("/usr/share/applications/{file_name}")).exists()
                    || Path::new(&format!("/usr/local/share/applications/{file_name}")).exists())
            {
                continue;
            }

            let mut missing_target = String::new();
            let mut missing_flatpak = false;

            if !dli.try_exec.is_empty()
                && !executable_exists(
                    &dli.try_exec,
                    installed_execs,
                    req.using_override_env,
                    &req.path_env,
                )
            {
                missing_target = dli.try_exec;
            } else if !dli.exec_line.is_empty() {
                let tokens = split_exec_tokens(&dli.exec_line);
                let mut idx = 0usize;
                while idx < tokens.len() {
                    let tok = &tokens[idx];
                    if tok.contains('=') && !tok.starts_with('/') {
                        idx += 1;
                        continue;
                    }
                    let base = Path::new(tok)
                        .file_name()
                        .and_then(|n| n.to_str())
                        .unwrap_or(tok)
                        .to_ascii_lowercase();
                    if is_wrapper_command(&base) {
                        idx += 1;
                        while idx < tokens.len() && tokens[idx].starts_with('-') {
                            idx += 1;
                        }
                        continue;
                    }
                    break;
                }

                if idx < tokens.len() {
                    let cmd = &tokens[idx];
                    let cmd_base = Path::new(cmd)
                        .file_name()
                        .and_then(|n| n.to_str())
                        .unwrap_or(cmd)
                        .to_ascii_lowercase();

                    if cmd_base == "flatpak"
                        && idx + 1 < tokens.len()
                        && tokens[idx + 1] == "run"
                    {
                        for arg in &tokens[idx + 2..] {
                            if arg.starts_with('-') || arg.starts_with('%') {
                                continue;
                            }
                            let app_id = arg.split('/').next().unwrap_or(arg);
                            if app_id.contains('.') && !active_flatpaks.contains(app_id) {
                                missing_target = app_id.to_string();
                                missing_flatpak = true;
                            }
                            break;
                        }
                    } else if matches!(cmd_base.as_str(), "sh" | "bash" | "dash")
                        && idx + 2 < tokens.len()
                        && matches!(tokens[idx + 1].as_str(), "-c" | "-lc")
                    {
                        let script = &tokens[idx + 2];
                        let mut candidates = Vec::new();
                        for cap in abs_path_re.captures_iter(script) {
                            let p = &cap[1];
                            if p.starts_with("/dev/")
                                || p.starts_with("/tmp/")
                                || p.starts_with("/proc/")
                                || p.starts_with("/sys/")
                                || p.starts_with("/run/")
                            {
                                continue;
                            }
                            candidates.push(p.to_string());
                        }
                        if !candidates.is_empty()
                            && !candidates.iter().any(|p| Path::new(p).exists())
                        {
                            missing_target = candidates.remove(0);
                        }
                    } else if !is_safe_helper_command(&cmd_base)
                        && !executable_exists(
                            cmd,
                            installed_execs,
                            req.using_override_env,
                            &req.path_env,
                        )
                    {
                        missing_target = cmd.clone();
                    }
                }
            }

            if missing_target.is_empty() {
                continue;
            }

            let reason_kind = match (missing_flatpak, is_autostart) {
                (true, true) => OrphanReasonKind::BrokenAutostartFlatpak,
                (true, false) => OrphanReasonKind::BrokenLauncherFlatpak,
                (false, true) => OrphanReasonKind::BrokenAutostartMissingExec,
                (false, false) => OrphanReasonKind::BrokenLauncherMissingExec,
            };

            push_orphan(OrphanCandidate {
                path: abs_path,
                app_hint: if dli.name.is_empty() {
                    base_name.to_string()
                } else {
                    dli.name
                },
                category,
                is_flatpak: missing_flatpak,
                is_browser_integration_stub: false,
                is_broken_launcher: true,
                is_broken_symlink: false,
                is_directory: false,
                reason_kind,
                reason_arg: missing_target,
            });
        }
    }
}
