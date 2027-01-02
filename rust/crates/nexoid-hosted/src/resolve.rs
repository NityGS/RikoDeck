//! Per-app storage resolution for classified hosted applications.

use std::path::Path;

use crate::model::{
    HostedKind, HostedNoteKind, HostedPathCategory, HostedResolveReq, HostedResolveResp,
};
use crate::parsers::{
    clean_abs, clean_home, clean_path, discover_steam_libraries, discover_steam_roots,
    expand_home_prefix, find_heroic_game_meta, find_matching_lutris_yaml,
    find_steam_game_install_dir, parse_lutris_game_yaml, split_shell_tokens,
};
use crate::wine::{
    add_hosted_path_if_non_empty, is_dir_non_empty_real, resolve_native_linux_game_saves,
    scan_wine_prefix_user_data,
};

/// Resolves per-app storage paths for a classified hosted application.
#[must_use]
pub fn resolve_paths(req: &HostedResolveReq) -> HostedResolveResp {
    let mut resp = HostedResolveResp {
        hosted_install_dir: req.hosted_install_dir.clone(),
        hosted_wine_prefix: req.hosted_wine_prefix.clone(),
        resolved_binary_path: String::new(),
        paths: Vec::new(),
    };
    if !req.is_hosted {
        return resp;
    }

    let home = clean_home(&req.home_dir);
    let default_wine = clean_abs(&format!("{home}/.wine"));

    match req.hosted_kind {
        HostedKind::Steam => resolve_steam(req, &home, &mut resp),
        HostedKind::Lutris => resolve_lutris(req, &home, &default_wine, &mut resp),
        HostedKind::Heroic => resolve_heroic(req, &home, &default_wine, &mut resp),
        HostedKind::Bottles => resolve_bottles(req, &home, &mut resp),
        HostedKind::PrismLauncher => resolve_prism(req, &home, &mut resp),
        HostedKind::Wine => {
            if !req.hosted_wine_prefix.is_empty()
                && clean_abs(&req.hosted_wine_prefix) != default_wine
            {
                scan_wine_prefix_user_data(&req.hosted_wine_prefix, &home, &mut resp.paths);
                add_hosted_path_if_non_empty(
                    &req.hosted_wine_prefix,
                    HostedPathCategory::Data,
                    false,
                    HostedNoteKind::WineDedicatedPrefix,
                    &home,
                    &mut resp.paths,
                );
            }
        }
        HostedKind::WebApp => resolve_webapp(req, &home, &mut resp),
        HostedKind::LauncherShortcut | HostedKind::None => {}
    }

    resp
}

fn resolve_steam(req: &HostedResolveReq, home: &str, resp: &mut HostedResolveResp) {
    if req.hosted_app_id.is_empty() {
        return;
    }
    if resp.hosted_install_dir.is_empty() {
        resp.hosted_install_dir = find_steam_game_install_dir(&req.hosted_app_id, home);
        if !resp.hosted_install_dir.is_empty() {
            resp.resolved_binary_path = resp.hosted_install_dir.clone();
        }
    }
    if !resp.hosted_install_dir.is_empty() {
        add_hosted_path_if_non_empty(
            &resp.hosted_install_dir,
            HostedPathCategory::Data,
            false,
            HostedNoteKind::SteamInstallDir,
            home,
            &mut resp.paths,
        );
    }

    let mut found_compat = false;
    for lib in discover_steam_libraries(home) {
        add_hosted_path_if_non_empty(
            &format!("{lib}/steamapps/shadercache/{}", req.hosted_app_id),
            HostedPathCategory::Cache,
            true,
            HostedNoteKind::SteamShaderCache,
            home,
            &mut resp.paths,
        );

        let compat_root = format!("{lib}/steamapps/compatdata/{}", req.hosted_app_id);
        if is_dir_non_empty_real(Path::new(&compat_root)) {
            found_compat = true;
            let pfx_dir = format!("{compat_root}/pfx");
            if Path::new(&pfx_dir).is_dir() {
                scan_wine_prefix_user_data(&pfx_dir, home, &mut resp.paths);
            }
            add_hosted_path_if_non_empty(
                &compat_root,
                HostedPathCategory::Data,
                false,
                HostedNoteKind::SteamCompatData,
                home,
                &mut resp.paths,
            );
        }

        add_hosted_path_if_non_empty(
            &format!("{lib}/steamapps/workshop/content/{}", req.hosted_app_id),
            HostedPathCategory::Data,
            false,
            HostedNoteKind::SteamWorkshop,
            home,
            &mut resp.paths,
        );
    }

    for root in discover_steam_roots(home) {
        let userdata_dir = format!("{root}/userdata");
        if let Ok(entries) = std::fs::read_dir(&userdata_dir) {
            let mut accts: Vec<String> = entries
                .filter_map(Result::ok)
                .filter(|e| e.path().is_dir())
                .filter_map(|e| e.file_name().into_string().ok())
                .collect();
            accts.sort();
            for acct in accts {
                add_hosted_path_if_non_empty(
                    &format!("{userdata_dir}/{acct}/{}", req.hosted_app_id),
                    HostedPathCategory::Data,
                    false,
                    HostedNoteKind::SteamUserData,
                    home,
                    &mut resp.paths,
                );
            }
        }
    }

    if !found_compat {
        resolve_native_linux_game_saves(
            &req.name,
            &resp.hosted_install_dir,
            home,
            &mut resp.paths,
        );
    }
}

fn resolve_lutris(
    req: &HostedResolveReq,
    home: &str,
    default_wine: &str,
    resp: &mut HostedResolveResp,
) {
    let yaml_path = find_matching_lutris_yaml(&req.name, &req.desktop_id, home);
    if yaml_path.is_empty() {
        return;
    }
    add_hosted_path_if_non_empty(
        &yaml_path,
        HostedPathCategory::Config,
        false,
        HostedNoteKind::LutrisYaml,
        home,
        &mut resp.paths,
    );
    if let Ok(content) = std::fs::read_to_string(&yaml_path) {
        let capped = &content[..content.len().min(64 * 1024)];
        let meta = parse_lutris_game_yaml(capped, &yaml_path);
        if !meta.install_dir.is_empty() {
            if resp.hosted_install_dir.is_empty() && Path::new(&meta.install_dir).is_dir() {
                resp.hosted_install_dir = meta.install_dir.clone();
                resp.resolved_binary_path = meta.install_dir.clone();
            }
            add_hosted_path_if_non_empty(
                &meta.install_dir,
                HostedPathCategory::Data,
                false,
                HostedNoteKind::LutrisInstallDir,
                home,
                &mut resp.paths,
            );
        }
        if !meta.wine_prefix.is_empty() && clean_abs(&meta.wine_prefix) != default_wine {
            resp.hosted_wine_prefix = meta.wine_prefix.clone();
            scan_wine_prefix_user_data(&meta.wine_prefix, home, &mut resp.paths);
            add_hosted_path_if_non_empty(
                &meta.wine_prefix,
                HostedPathCategory::Data,
                false,
                HostedNoteKind::LutrisWinePrefix,
                home,
                &mut resp.paths,
            );
        }
    }
}

fn resolve_heroic(
    req: &HostedResolveReq,
    home: &str,
    default_wine: &str,
    resp: &mut HostedResolveResp,
) {
    if req.hosted_app_id.is_empty() {
        return;
    }
    let meta = find_heroic_game_meta(&req.hosted_app_id, home);
    if !meta.config_json_path.is_empty() {
        add_hosted_path_if_non_empty(
            &meta.config_json_path,
            HostedPathCategory::Config,
            false,
            HostedNoteKind::HeroicConfigJson,
            home,
            &mut resp.paths,
        );
    }
    if !meta.install_dir.is_empty() {
        if resp.hosted_install_dir.is_empty() && Path::new(&meta.install_dir).is_dir() {
            resp.hosted_install_dir = meta.install_dir.clone();
            resp.resolved_binary_path = meta.install_dir.clone();
        }
        add_hosted_path_if_non_empty(
            &meta.install_dir,
            HostedPathCategory::Data,
            false,
            HostedNoteKind::HeroicInstallDir,
            home,
            &mut resp.paths,
        );
    }
    if !meta.wine_prefix.is_empty() && clean_abs(&meta.wine_prefix) != default_wine {
        resp.hosted_wine_prefix = meta.wine_prefix.clone();
        scan_wine_prefix_user_data(&meta.wine_prefix, home, &mut resp.paths);
        add_hosted_path_if_non_empty(
            &meta.wine_prefix,
            HostedPathCategory::Data,
            false,
            HostedNoteKind::HeroicWinePrefix,
            home,
            &mut resp.paths,
        );
    }
}

fn resolve_bottles(req: &HostedResolveReq, home: &str, resp: &mut HostedResolveResp) {
    if req.hosted_app_id.is_empty() {
        return;
    }
    for dir in [
        format!("{home}/.local/share/bottles/bottles/{}", req.hosted_app_id),
        format!(
            "{home}/.var/app/com.usebottles.bottles/data/bottles/bottles/{}",
            req.hosted_app_id
        ),
    ] {
        if !Path::new(&dir).is_dir() {
            continue;
        }
        if resp.hosted_install_dir.is_empty() {
            resp.hosted_install_dir = clean_path(&dir);
            resp.resolved_binary_path = resp.hosted_install_dir.clone();
        }
        add_hosted_path_if_non_empty(
            &format!("{dir}/bottle.yml"),
            HostedPathCategory::Config,
            false,
            HostedNoteKind::BottlesManifest,
            home,
            &mut resp.paths,
        );
        scan_wine_prefix_user_data(&dir, home, &mut resp.paths);
        add_hosted_path_if_non_empty(
            &dir,
            HostedPathCategory::Data,
            false,
            HostedNoteKind::BottlesPrefix,
            home,
            &mut resp.paths,
        );
    }
}

fn resolve_prism(req: &HostedResolveReq, home: &str, resp: &mut HostedResolveResp) {
    if req.hosted_app_id.is_empty() {
        return;
    }
    for dir in [
        format!(
            "{home}/.local/share/PrismLauncher/instances/{}",
            req.hosted_app_id
        ),
        format!(
            "{home}/.var/app/org.prismlauncher.PrismLauncher/data/PrismLauncher/instances/{}",
            req.hosted_app_id
        ),
    ] {
        if !Path::new(&dir).is_dir() {
            continue;
        }
        if resp.hosted_install_dir.is_empty() {
            resp.hosted_install_dir = clean_path(&dir);
            resp.resolved_binary_path = resp.hosted_install_dir.clone();
        }
        add_hosted_path_if_non_empty(
            &format!("{dir}/instance.cfg"),
            HostedPathCategory::Config,
            false,
            HostedNoteKind::PrismConfig,
            home,
            &mut resp.paths,
        );
        add_hosted_path_if_non_empty(
            &format!("{dir}/.minecraft/logs"),
            HostedPathCategory::Cache,
            true,
            HostedNoteKind::PrismLogs,
            home,
            &mut resp.paths,
        );
        add_hosted_path_if_non_empty(
            &format!("{dir}/.minecraft/crash-reports"),
            HostedPathCategory::Cache,
            true,
            HostedNoteKind::PrismCrashReports,
            home,
            &mut resp.paths,
        );
        add_hosted_path_if_non_empty(
            &dir,
            HostedPathCategory::Data,
            false,
            HostedNoteKind::PrismInstanceDir,
            home,
            &mut resp.paths,
        );
    }
}

fn resolve_webapp(req: &HostedResolveReq, home: &str, resp: &mut HostedResolveResp) {
    let tokens = split_shell_tokens(&req.exec_raw);
    let mut profile_dir = "Default".to_string();
    let mut custom_user_data_dir = String::new();
    for (i, t) in tokens.iter().enumerate() {
        if let Some(val) = t.strip_prefix("--profile-directory=") {
            let v = val.trim();
            if !v.is_empty() && !v.contains('/') && !v.contains("..") {
                profile_dir = v.to_string();
            }
        } else if let Some(val) = t.strip_prefix("--user-data-dir=") {
            custom_user_data_dir = expand_home_prefix(val, home);
        } else if t == "--user-data-dir" && i + 1 < tokens.len() {
            custom_user_data_dir = expand_home_prefix(&tokens[i + 1], home);
        }
    }

    if !custom_user_data_dir.is_empty() {
        let clean_custom = clean_abs(&custom_user_data_dir);
        let main_browser_roots = [
            "/.config/chromium",
            "/.config/google-chrome",
            "/.config/BraveSoftware/Brave-Browser",
            "/.config/vivaldi",
            "/.config/microsoft-edge",
        ];
        let is_main_browser = main_browser_roots
            .iter()
            .any(|rel| clean_custom == clean_abs(&format!("{home}{rel}")));
        if !is_main_browser {
            add_hosted_path_if_non_empty(
                &clean_custom,
                HostedPathCategory::Data,
                false,
                HostedNoteKind::WebAppUserDataDir,
                home,
                &mut resp.paths,
            );
        }
    }

    if req.hosted_app_id.is_empty() || req.hosted_app_id.contains('/') {
        return;
    }

    add_hosted_path_if_non_empty(
        &format!("{home}/.local/share/firefoxpwa/profiles/{}", req.hosted_app_id),
        HostedPathCategory::Data,
        false,
        HostedNoteKind::FirefoxPwaProfile,
        home,
        &mut resp.paths,
    );

    let chromium_bases = [
        "/.config/chromium/",
        "/.config/google-chrome/",
        "/.config/BraveSoftware/Brave-Browser/",
        "/.config/vivaldi/",
        "/.config/microsoft-edge/",
        "/.var/app/org.chromium.Chromium/config/chromium/",
        "/.var/app/com.google.Chrome/config/google-chrome/",
        "/.var/app/com.brave.Browser/config/BraveSoftware/Brave-Browser/",
        "/.var/app/com.vivaldi.Vivaldi/config/vivaldi/",
        "/.var/app/com.microsoft.Edge/config/microsoft-edge/",
    ];
    let tail = format!("{profile_dir}/Web Applications/_crx_{}", req.hosted_app_id);
    for rel in chromium_bases {
        add_hosted_path_if_non_empty(
            &format!("{home}{rel}{tail}"),
            HostedPathCategory::Data,
            false,
            HostedNoteKind::ChromiumPwaDir,
            home,
            &mut resp.paths,
        );
    }
}
