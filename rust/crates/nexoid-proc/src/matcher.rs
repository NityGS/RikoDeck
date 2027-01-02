//! Deterministic running-application process matcher with helper-process guards.

use std::collections::HashMap;
use std::path::Path;

use crate::model::{AppMatchReq, AppOriginKind, HostedKind, ProcEntry, RunningStatusResp};
use crate::scanner::clean_path;

/// Returns `true` if `name` is a protected KDE Plasma / desktop session process.
#[must_use]
pub fn is_critical_session_binary(name: &str) -> bool {
    matches!(
        name.to_ascii_lowercase().as_str(),
        "plasmashell"
            | "kwin_wayland"
            | "kwin_x11"
            | "kded6"
            | "startplasma-wayland"
            | "dbus-daemon"
            | "dbus-run-session"
            | "pipewire"
            | "pipewire-pulse"
            | "wireplumber"
            | "xwayland"
            | "xdg-desktop-portal"
            | "xdg-desktop-portal-kde"
            | "nexoid"
    )
}

fn is_shell_binary_name(name_low: &str) -> bool {
    matches!(name_low, "sh" | "dash" | "bash" | "zsh" | "fish")
}

/// Returns `true` for file managers, editors, terminals, Steam client/helpers,
/// and Wine system daemons that must never falsely mark a hosted game as running.
#[must_use]
pub fn is_non_game_helper_process(exe_low: &str, comm_low: &str) -> bool {
    let check = |s: &str| {
        matches!(
            s,
            "dolphin"
                | "nautilus"
                | "thunar"
                | "pcmanfm"
                | "nemo"
                | "kioworker"
                | "kioslave5"
                | "kate"
                | "kwrite"
                | "code"
                | "codium"
                | "vim"
                | "nvim"
                | "nano"
                | "xdg-open"
                | "kioclient"
                | "kioclient5"
                | "kioclient6"
                | "sh"
                | "dash"
                | "bash"
                | "zsh"
                | "fish"
                | "konsole"
                | "alacritty"
                | "kitty"
                | "foot"
                | "wezterm"
                | "tar"
                | "zstd"
                | "gzip"
                | "baloo_file"
                | "baloo_file_extractor"
                | "steam"
                | "steamwebhelper"
                | "fossilize_replay"
                | "pv-adverb"
                | "srt-bwrap"
                | "bwrap"
                | "reaper"
                | "wineserver"
                | "services.exe"
                | "winedevice.exe"
                | "plugplay.exe"
                | "svchost.exe"
                | "rpcss.exe"
                | "explorer.exe"
                | "tabtip.exe"
                | "conhost.exe"
                | "start.exe"
        )
    };
    check(exe_low) || check(comm_low)
}

/// Returns `true` if `exe_low` or `comm_low` belongs to a desktop web browser.
#[must_use]
pub fn is_browser_process_name(exe_low: &str, comm_low: &str) -> bool {
    let check = |s: &str| {
        matches!(
            s,
            "chromium"
                | "chromium-browser"
                | "chrome"
                | "google-chrome"
                | "brave"
                | "brave-browser"
                | "vivaldi-bin"
                | "vivaldi"
                | "msedge"
                | "opera"
                | "firefox"
                | "firefox-bin"
                | "librewolf"
                | "floorp"
                | "zen-bin"
                | "zen"
                | "epiphany"
        )
    };
    check(exe_low) || check(comm_low)
}

/// Evaluates whether `req` is currently running against a captured process snapshot.
#[must_use]
pub fn status_for_app(
    user_procs: &[ProcEntry],
    flatpak_pids: &HashMap<String, Vec<i64>>,
    req: &AppMatchReq,
) -> RunningStatusResp {
    let mut status = RunningStatusResp::default();

    if req.origin == AppOriginKind::Flatpak && !req.flatpak_id.is_empty() {
        if let Some(pids) = flatpak_pids.get(&req.flatpak_id) {
            if !pids.is_empty() {
                status.running = true;
                status.pids = pids.clone();
            }
        }
        return status;
    }

    if req.origin == AppOriginKind::AppImage && !req.app_image_path.is_empty() {
        let target_appimg = clean_path(&req.app_image_path);
        let target_launcher = if req.app_image_root_dir.is_empty() {
            String::new()
        } else {
            clean_path(&format!("{}/launch.sh", req.app_image_root_dir))
        };
        for proc_entry in user_procs {
            let match_env =
                !proc_entry.app_image_env.is_empty() && proc_entry.app_image_env == target_appimg;
            let match_exe = !proc_entry.exe_path_clean.is_empty()
                && proc_entry.exe_path_clean == target_appimg;
            let mut match_cmd = false;
            if !proc_entry.cmdline.is_empty() {
                let mut argv = proc_entry.cmdline.split(' ').filter(|s| !s.is_empty());
                let arg0 = argv.next().map(clean_path).unwrap_or_default();
                let arg0_base = Path::new(&arg0)
                    .file_name()
                    .and_then(|n| n.to_str())
                    .unwrap_or("")
                    .to_ascii_lowercase();
                let arg1 = argv.next().map(clean_path).unwrap_or_default();
                match_cmd = arg0 == target_appimg
                    || (!target_launcher.is_empty()
                        && (arg0 == target_launcher
                            || (is_shell_binary_name(&arg0_base) && arg1 == target_launcher)));
            }
            if match_env || match_exe || match_cmd {
                status.pids.push(proc_entry.pid);
            }
        }
        status.running = !status.pids.is_empty();
        return status;
    }

    if req.origin == AppOriginKind::Hosted {
        match req.hosted_kind {
            HostedKind::Steam if !req.hosted_app_id.is_empty() => {
                let install_prefix = if req.hosted_install_dir.is_empty() {
                    String::new()
                } else {
                    format!("{}/", clean_path(&req.hosted_install_dir))
                };
                for p in user_procs {
                    if is_non_game_helper_process(&p.exe_base_lower, &p.comm_lower) {
                        continue;
                    }
                    let match_env = p.steam_app_id == req.hosted_app_id;
                    let match_exe = !install_prefix.is_empty()
                        && !p.exe_path_clean.is_empty()
                        && p.exe_path_clean.starts_with(&install_prefix);
                    if match_env || match_exe {
                        status.pids.push(p.pid);
                    }
                }
            }
            HostedKind::Wine | HostedKind::Bottles
                if !req.hosted_wine_prefix.is_empty() || !req.hosted_install_dir.is_empty() =>
            {
                let clean_pfx = clean_path(if !req.hosted_wine_prefix.is_empty() {
                    &req.hosted_wine_prefix
                } else {
                    &req.hosted_install_dir
                });
                let pfx_prefix = format!("{clean_pfx}/");
                for p in user_procs {
                    if is_non_game_helper_process(&p.exe_base_lower, &p.comm_lower) {
                        continue;
                    }
                    let match_pfx = !p.wine_prefix_env.is_empty() && p.wine_prefix_env == clean_pfx;
                    let match_exe = !p.exe_path_clean.is_empty()
                        && p.exe_path_clean.starts_with(&pfx_prefix);
                    if match_pfx || match_exe {
                        status.pids.push(p.pid);
                    }
                }
            }
            HostedKind::WebApp if !req.hosted_app_id.is_empty() => {
                let needle1 = format!("--app-id={}", req.hosted_app_id);
                let needle2 = format!("--app={}", req.hosted_app_id);
                for p in user_procs {
                    if !is_browser_process_name(&p.exe_base_lower, &p.comm_lower) {
                        continue;
                    }
                    if !p.cmdline.is_empty()
                        && (p.cmdline.contains(&needle1) || p.cmdline.contains(&needle2))
                    {
                        status.pids.push(p.pid);
                    }
                }
            }
            HostedKind::PrismLauncher if !req.hosted_install_dir.is_empty() => {
                let inst_dir = clean_path(&req.hosted_install_dir);
                for p in user_procs {
                    if p.exe_base_lower != "java" && p.comm_lower != "java" {
                        continue;
                    }
                    if !p.cmdline.is_empty() && p.cmdline.contains(&inst_dir) {
                        status.pids.push(p.pid);
                    }
                }
            }
            _ => {}
        }
        status.running = !status.pids.is_empty();
        return status;
    }

    let bin_low = req.binary_name.to_ascii_lowercase();
    if bin_low.is_empty() || is_critical_session_binary(&bin_low) {
        return status;
    }

    for p in user_procs {
        if p.exe_base_lower == bin_low && !status.pids.contains(&p.pid) {
            status.pids.push(p.pid);
        }
    }
    if bin_low.len() <= 15 {
        for p in user_procs {
            if p.comm_lower == bin_low && !status.pids.contains(&p.pid) {
                status.pids.push(p.pid);
            }
        }
    }

    status.running = !status.pids.is_empty();
    status
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn steam_matcher_ignores_helpers_and_matches_real_game() {
        let req = AppMatchReq {
            origin: AppOriginKind::Hosted,
            hosted_kind: HostedKind::Steam,
            hosted_app_id: "945360".into(),
            hosted_install_dir: "/home/nity/.local/share/Steam/steamapps/common/Among Us".into(),
            ..Default::default()
        };
        let helpers = vec![
            ProcEntry {
                pid: 100,
                comm_lower: "dolphin".into(),
                exe_base_lower: "dolphin".into(),
                exe_path_clean: "/usr/bin/dolphin".into(),
                cmdline: "dolphin /home/nity/.local/share/Steam/steamapps/common/Among Us".into(),
                ..Default::default()
            },
            ProcEntry {
                pid: 101,
                comm_lower: "fossilize_replay".into(),
                exe_base_lower: "fossilize_replay".into(),
                steam_app_id: "945360".into(),
                ..Default::default()
            },
            ProcEntry {
                pid: 102,
                comm_lower: "wineserver".into(),
                exe_base_lower: "wineserver".into(),
                steam_app_id: "945360".into(),
                ..Default::default()
            },
        ];
        assert!(!status_for_app(&helpers, &HashMap::new(), &req).running);

        let mut with_game = helpers;
        with_game.push(ProcEntry {
            pid: 7777,
            comm_lower: "among us.exe".into(),
            exe_base_lower: "wine64-preloader".into(),
            steam_app_id: "945360".into(),
            ..Default::default()
        });
        let st = status_for_app(&with_game, &HashMap::new(), &req);
        assert!(st.running);
        assert_eq!(st.pids, vec![7777]);
    }
}
