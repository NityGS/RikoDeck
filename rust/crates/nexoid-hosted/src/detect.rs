//! Classifier detecting launcher-hosted or wrapper-launched applications.

use std::path::Path;
use std::sync::OnceLock;

use regex::{Regex, RegexBuilder};

use crate::model::{HostedDetectReq, HostedDetectResp, HostedKind, HostedPlatformKind};
use crate::parsers::{
    clean_home, clean_path, expand_home_prefix, extract_uri_host, find_heroic_game_meta,
    find_matching_lutris_yaml, find_steam_game_install_dir, parse_lutris_game_yaml,
    split_shell_tokens,
};

fn is_user_desktop_entry(desktop_file_path: &str, home: &str) -> bool {
    if desktop_file_path.is_empty() {
        return false;
    }
    let prefix = format!(
        "{}/",
        clean_path(&format!("{home}/.local/share/applications"))
    );
    clean_path(desktop_file_path).starts_with(&prefix)
}

fn is_browser_binary(bin_low: &str) -> bool {
    matches!(
        bin_low,
        "chromium"
            | "chromium-browser"
            | "google-chrome"
            | "google-chrome-stable"
            | "google-chrome-beta"
            | "google-chrome-unstable"
            | "brave"
            | "brave-browser"
            | "vivaldi"
            | "vivaldi-stable"
            | "microsoft-edge"
            | "microsoft-edge-stable"
            | "opera"
            | "firefox"
            | "firefox-esr"
            | "firefoxpwa"
            | "librewolf"
            | "floorp"
            | "zen"
            | "zen-browser"
            | "epiphany"
            | "ungoogled-chromium"
            | "thorium-browser"
    )
}

fn is_browser_flatpak(fp_low: &str) -> bool {
    matches!(
        fp_low,
        "org.chromium.chromium"
            | "com.google.chrome"
            | "com.brave.browser"
            | "com.vivaldi.vivaldi"
            | "com.microsoft.edge"
            | "com.opera.opera"
            | "org.mozilla.firefox"
            | "io.gitlab.librewolf-community"
            | "one.ablaze.floorp"
            | "io.github.zen_browser.zen"
            | "org.gnome.epiphany"
            | "io.github.ungoogled_software.ungoogled_chromium"
    )
}

fn is_url_opener_binary(bin_low: &str) -> bool {
    matches!(
        bin_low,
        "xdg-open" | "kioclient" | "kioclient5" | "kioclient6" | "gio"
    )
}

struct DetectRegexes {
    steam_uri: Regex,
    steam_icon: Regex,
    lutris: Regex,
    heroic: Regex,
    uri: Regex,
}

fn detect_regexes() -> &'static DetectRegexes {
    static RE: OnceLock<DetectRegexes> = OnceLock::new();
    RE.get_or_init(|| {
        let ci = |pat: &str| {
            RegexBuilder::new(pat)
                .case_insensitive(true)
                .build()
                .unwrap()
        };
        DetectRegexes {
            steam_uri: ci(r"steam://(?:rungameid|run)/(\d+)"),
            steam_icon: ci(r"^steam_icon_(\d+)$"),
            lutris: ci(r"lutris:rungameid/([A-Za-z0-9._-]+)"),
            heroic: ci(r#"heroic://launch(?:/([^/\s"']+))?/([^\s"']+)"#),
            uri: ci(r#"(?:https?|steam|lutris|heroic|itch|epic)://?[^\s"']+"#),
        }
    })
}

/// Classifies whether a desktop entry is a launcher-hosted or wrapper-launched app.
#[must_use]
pub fn detect_and_classify(req: &HostedDetectReq) -> HostedDetectResp {
    if req.is_app_image {
        return HostedDetectResp::default();
    }

    let home = clean_home(&req.home_dir);
    let exec = &req.exec_raw;
    let exec_low = exec.to_ascii_lowercase();
    let bin_low = req.binary_name.to_ascii_lowercase();
    let fp_low = req.flatpak_id.to_ascii_lowercase();
    let id_low = req.desktop_id.to_ascii_lowercase();
    let user_entry = is_user_desktop_entry(&req.desktop_file_path, &home);
    let re = detect_regexes();

    // 1. Steam games & apps
    let steam_app_id = if let Some(cap) = re.steam_uri.captures(exec) {
        Some(cap[1].to_string())
    } else if let Some(cap) = re.steam_icon.captures(req.icon_name.trim()) {
        if matches!(bin_low.as_str(), "steam" | "steam-runtime" | "steam-native")
            || fp_low == "com.valvesoftware.steam"
            || exec_low.contains("steam")
        {
            Some(cap[1].to_string())
        } else {
            None
        }
    } else {
        None
    };

    if let Some(app_id) = steam_app_id {
        let install_dir = find_steam_game_install_dir(&app_id, &home);
        return HostedDetectResp {
            matched: true,
            hosted_kind: HostedKind::Steam,
            platform_kind: HostedPlatformKind::Steam,
            hosted_app_id: app_id,
            resolved_binary_path: install_dir.clone(),
            hosted_install_dir: install_dir,
            hosted_wine_prefix: String::new(),
        };
    }

    // 2. Lutris games
    if let Some(cap) = re.lutris.captures(exec) {
        let mut resp = HostedDetectResp {
            matched: true,
            hosted_kind: HostedKind::Lutris,
            platform_kind: HostedPlatformKind::Lutris,
            hosted_app_id: cap[1].to_string(),
            ..Default::default()
        };
        let yaml_path = find_matching_lutris_yaml(&req.name, &req.desktop_id, &home);
        if !yaml_path.is_empty() {
            if let Ok(content) = std::fs::read_to_string(&yaml_path) {
                let capped = &content[..content.len().min(64 * 1024)];
                let meta = parse_lutris_game_yaml(capped, &yaml_path);
                if !meta.install_dir.is_empty() && Path::new(&meta.install_dir).is_dir() {
                    resp.hosted_install_dir = meta.install_dir.clone();
                    resp.resolved_binary_path = meta.install_dir;
                }
                if !meta.wine_prefix.is_empty() {
                    resp.hosted_wine_prefix = meta.wine_prefix;
                }
            }
        }
        return resp;
    }

    // 3. Heroic Games Launcher
    if let Some(cap) = re.heroic.captures(exec) {
        let app_id = cap[2].to_string();
        let meta = find_heroic_game_meta(&app_id, &home);
        let mut resp = HostedDetectResp {
            matched: true,
            hosted_kind: HostedKind::Heroic,
            platform_kind: HostedPlatformKind::Heroic,
            hosted_app_id: app_id,
            ..Default::default()
        };
        if !meta.install_dir.is_empty() && Path::new(&meta.install_dir).is_dir() {
            resp.hosted_install_dir = meta.install_dir.clone();
            resp.resolved_binary_path = meta.install_dir;
        }
        if !meta.wine_prefix.is_empty() {
            resp.hosted_wine_prefix = meta.wine_prefix;
        }
        return resp;
    }

    // 4. Bottles shortcuts
    if exec_low.contains("bottles-cli") && exec_low.contains("run") {
        let tokens = split_shell_tokens(exec);
        let mut bottle_name = String::new();
        for (i, t) in tokens.iter().enumerate() {
            if (t == "-b" || t == "--bottle") && i + 1 < tokens.len() {
                bottle_name = tokens[i + 1].clone();
                break;
            }
            if let Some(val) = t.strip_prefix("--bottle=") {
                bottle_name = val.to_string();
                break;
            }
        }
        if !bottle_name.is_empty() {
            let mut install_dir = String::new();
            for dir in [
                format!("{home}/.local/share/bottles/bottles/{bottle_name}"),
                format!(
                    "{home}/.var/app/com.usebottles.bottles/data/bottles/bottles/{bottle_name}"
                ),
            ] {
                if Path::new(&dir).is_dir() {
                    install_dir = clean_path(&dir);
                    break;
                }
            }
            return HostedDetectResp {
                matched: true,
                hosted_kind: HostedKind::Bottles,
                platform_kind: HostedPlatformKind::Bottles,
                hosted_app_id: bottle_name,
                resolved_binary_path: install_dir.clone(),
                hosted_install_dir: install_dir,
                hosted_wine_prefix: String::new(),
            };
        }
    }

    // 5. Prism Launcher instances
    if bin_low.contains("prismlauncher") || fp_low == "org.prismlauncher.prismlauncher" {
        let tokens = split_shell_tokens(exec);
        let mut instance_id = String::new();
        for (i, t) in tokens.iter().enumerate() {
            if (t == "-l" || t == "--launch") && i + 1 < tokens.len() {
                instance_id = tokens[i + 1].clone();
                break;
            }
            if let Some(val) = t.strip_prefix("--launch=") {
                instance_id = val.to_string();
                break;
            }
        }
        if !instance_id.is_empty() {
            let mut install_dir = String::new();
            for dir in [
                format!("{home}/.local/share/PrismLauncher/instances/{instance_id}"),
                format!(
                    "{home}/.var/app/org.prismlauncher.PrismLauncher/data/PrismLauncher/instances/{instance_id}"
                ),
            ] {
                if Path::new(&dir).is_dir() {
                    install_dir = clean_path(&dir);
                    break;
                }
            }
            return HostedDetectResp {
                matched: true,
                hosted_kind: HostedKind::PrismLauncher,
                platform_kind: HostedPlatformKind::Prism,
                hosted_app_id: instance_id,
                resolved_binary_path: install_dir.clone(),
                hosted_install_dir: install_dir,
                hosted_wine_prefix: String::new(),
            };
        }
    }

    // 6. Browser Web Apps / PWAs
    if is_browser_binary(&bin_low) || is_browser_flatpak(&fp_low) {
        let tokens = split_shell_tokens(exec);
        let mut pwa_id = String::new();
        let mut app_url = String::new();
        let mut is_web_app_flag = bin_low == "firefoxpwa";
        for (i, t) in tokens.iter().enumerate() {
            if let Some(val) = t.strip_prefix("--app-id=") {
                pwa_id = val.trim().to_string();
                is_web_app_flag = true;
            } else if t == "--app-id" && i + 1 < tokens.len() {
                pwa_id = tokens[i + 1].trim().to_string();
                is_web_app_flag = true;
            } else if let Some(val) = t.strip_prefix("--app=") {
                app_url = val.trim().to_string();
                is_web_app_flag = true;
            } else if bin_low == "firefoxpwa" && t == "launch" && i + 1 < tokens.len() {
                pwa_id = tokens[i + 1].trim().to_string();
                is_web_app_flag = true;
            } else if t == "--ssb" || t.starts_with("--ssb=") || t == "--application-mode" {
                is_web_app_flag = true;
            }
        }
        let user_pwa_name = user_entry
            && (id_low.starts_with("chrome-")
                || id_low.starts_with("brave-")
                || id_low.starts_with("msedge-")
                || id_low.starts_with("vivaldi-")
                || id_low.starts_with("webapp-")
                || id_low.starts_with("ffpwa-")
                || id_low.starts_with("epiphany-"));

        if is_web_app_flag || user_pwa_name {
            let app_id = if !pwa_id.is_empty() {
                pwa_id
            } else if !app_url.is_empty() {
                extract_uri_host(&app_url).unwrap_or(app_url)
            } else {
                req.desktop_id.clone()
            };
            return HostedDetectResp {
                matched: true,
                hosted_kind: HostedKind::WebApp,
                platform_kind: HostedPlatformKind::WebApp,
                hosted_app_id: app_id,
                ..Default::default()
            };
        }
    }

    // 7. Standalone user Wine shortcuts
    if user_entry && matches!(bin_low.as_str(), "wine" | "wine64" | "wine-stable" | "wine-staging")
    {
        let tokens = split_shell_tokens(exec);
        let mut wine_prefix = String::new();
        for t in &tokens {
            if let Some(val) = t.strip_prefix("WINEPREFIX=") {
                wine_prefix = expand_home_prefix(val, &home);
                break;
            }
        }
        let install_dir = if !wine_prefix.is_empty() && Path::new(&wine_prefix).is_dir() {
            wine_prefix.clone()
        } else {
            String::new()
        };
        return HostedDetectResp {
            matched: true,
            hosted_kind: HostedKind::Wine,
            platform_kind: HostedPlatformKind::Wine,
            hosted_app_id: req.desktop_id.clone(),
            resolved_binary_path: install_dir.clone(),
            hosted_install_dir: install_dir,
            hosted_wine_prefix: wine_prefix,
        };
    }

    // 8. Generic URL / URI launcher shortcuts
    if user_entry && is_url_opener_binary(&bin_low) {
        if let Some(m) = re.uri.find(exec) {
            let app_id = extract_uri_host(m.as_str()).unwrap_or_else(|| req.desktop_id.clone());
            return HostedDetectResp {
                matched: true,
                hosted_kind: HostedKind::LauncherShortcut,
                platform_kind: HostedPlatformKind::Shortcut,
                hosted_app_id: app_id,
                ..Default::default()
            };
        }
    }

    HostedDetectResp::default()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::parsers::{parse_steam_library_folders_vdf, parse_steam_manifest_install_dir};
    use proptest::prelude::*;

    #[test]
    fn steam_client_is_not_reclassified_as_hosted() {
        let req = HostedDetectReq {
            desktop_id: "steam".into(),
            name: "Steam".into(),
            binary_name: "steam".into(),
            exec_raw: "/usr/bin/steam %U".into(),
            ..Default::default()
        };
        assert!(!detect_and_classify(&req).matched);
    }

    #[test]
    fn steam_game_uri_detected() {
        let req = HostedDetectReq {
            name: "Among Us".into(),
            binary_name: "steam".into(),
            exec_raw: "steam steam://rungameid/945360".into(),
            icon_name: "steam_icon_945360".into(),
            ..Default::default()
        };
        let resp = detect_and_classify(&req);
        assert!(resp.matched);
        assert_eq!(resp.hosted_kind, HostedKind::Steam);
        assert_eq!(resp.hosted_app_id, "945360");
    }

    proptest! {
        #[test]
        fn vdf_acf_yaml_parsers_never_panic(s in ".*") {
            let _ = parse_steam_library_folders_vdf(&s);
            let _ = parse_steam_manifest_install_dir(&s);
            let _ = parse_lutris_game_yaml(&s, "/tmp/test.yml");
        }
    }
}
