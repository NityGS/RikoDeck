//! Pure parsers and metadata discovery for Steam, Lutris, Heroic, and shell exec lines.

use std::collections::HashSet;
use std::fs::File;
use std::io::Read;
use std::path::{Component, Path, PathBuf};
use std::sync::OnceLock;

use regex::{Regex, RegexBuilder};
use serde_json::Value;

use crate::model::{HeroicGameMeta, LutrisGameMeta};

/// Lexically normalizes a POSIX path like `QDir::cleanPath`.
#[must_use]
pub fn clean_path(raw: &str) -> String {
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

/// Resolves a possibly relative path against the current working directory and cleans it.
#[must_use]
pub fn clean_abs(raw: &str) -> String {
    let p = Path::new(raw);
    if p.is_absolute() {
        clean_path(raw)
    } else if let Ok(cwd) = std::env::current_dir() {
        clean_path(&cwd.join(p).to_string_lossy())
    } else {
        clean_path(raw)
    }
}

/// Resolves `home_dir` cleanly, falling back to `$HOME` when empty.
#[must_use]
pub fn clean_home(home_dir: &str) -> String {
    if home_dir.trim().is_empty() {
        let env_home = std::env::var("HOME").unwrap_or_default();
        clean_abs(&env_home)
    } else {
        clean_abs(home_dir)
    }
}

/// Returns `true` if `path` strictly resides inside `home_dir`.
#[must_use]
pub fn is_inside_home(path: &str, home_dir: &str) -> bool {
    let cleaned = clean_abs(path);
    let prefix = format!("{home_dir}/");
    cleaned.starts_with(&prefix) && cleaned.len() > prefix.len()
}

/// Expands leading `~/`, `$HOME/`, or `${HOME}/` prefixes.
#[must_use]
pub fn expand_home_prefix(raw: &str, home_dir: &str) -> String {
    let val = raw.trim();
    if let Some(rest) = val.strip_prefix("~/") {
        return clean_path(&format!("{home_dir}/{rest}"));
    }
    if val == "~" {
        return home_dir.to_string();
    }
    if let Some(rest) = val.strip_prefix("$HOME/") {
        return clean_path(&format!("{home_dir}/{rest}"));
    }
    if let Some(rest) = val.strip_prefix("${HOME}/") {
        return clean_path(&format!("{home_dir}/{rest}"));
    }
    clean_path(val)
}

/// Unescapes `\\` and `\"` sequences inside Valve VDF/ACF quoted values.
#[must_use]
pub fn unescape_vdf_value(raw: &str) -> String {
    let mut out = String::with_capacity(raw.len());
    let mut chars = raw.chars().peekable();
    while let Some(c) = chars.next() {
        if c == '\\' {
            if let Some(&next) = chars.peek() {
                if next == '\\' || next == '"' {
                    out.push(next);
                    chars.next();
                    continue;
                }
            }
        }
        out.push(c);
    }
    out
}

/// Retains lowercased alphanumeric characters for fuzzy name/folder matching.
#[must_use]
pub fn normalize_alnum(text: &str) -> String {
    text.chars()
        .filter(|c| c.is_alphanumeric())
        .flat_map(char::to_lowercase)
        .collect()
}

/// Splits a `.desktop` `Exec=` command line respecting single/double quotes and escapes.
#[must_use]
pub fn split_shell_tokens(command: &str) -> Vec<String> {
    let mut tokens = Vec::new();
    let mut current = String::new();
    let mut in_single = false;
    let mut in_double = false;
    let mut escaped = false;
    let mut has_token = false;

    for c in command.chars() {
        if escaped {
            current.push(c);
            escaped = false;
            has_token = true;
            continue;
        }
        if c == '\\' && !in_single {
            escaped = true;
            has_token = true;
            continue;
        }
        if c == '\'' && !in_double {
            in_single = !in_single;
            has_token = true;
            continue;
        }
        if c == '"' && !in_single {
            in_double = !in_double;
            has_token = true;
            continue;
        }
        if c.is_whitespace() && !in_single && !in_double {
            if has_token {
                tokens.push(std::mem::take(&mut current));
                has_token = false;
            }
            continue;
        }
        current.push(c);
        has_token = true;
    }
    if has_token {
        tokens.push(current);
    }
    tokens
}

/// Extracts the host portion of a `scheme://host[:port]/...` URI when present.
#[must_use]
pub fn extract_uri_host(uri: &str) -> Option<String> {
    let (_, rest) = uri.split_once("://")?;
    let authority = rest.split(['/', '?', '#']).next().unwrap_or("");
    let host_port = authority.rsplit('@').next().unwrap_or(authority);
    let host = host_port.split(':').next().unwrap_or("").trim();
    if host.is_empty() {
        None
    } else {
        Some(host.to_string())
    }
}

fn read_capped_utf8(path: &Path, max_bytes: usize) -> Option<String> {
    let f = File::open(path).ok()?;
    let mut buf = Vec::new();
    f.take(max_bytes as u64).read_to_end(&mut buf).ok()?;
    Some(String::from_utf8_lossy(&buf).into_owned())
}

fn canonical_or_clean(path: &Path) -> String {
    match std::fs::canonicalize(path) {
        Ok(c) => clean_path(&c.to_string_lossy()),
        Err(_) => clean_path(&path.to_string_lossy()),
    }
}

/// Extracts library directory paths from Steam's `libraryfolders.vdf`.
#[must_use]
pub fn parse_steam_library_folders_vdf(vdf_content: &str) -> Vec<String> {
    static PATH_RX: OnceLock<Regex> = OnceLock::new();
    let rx = PATH_RX.get_or_init(|| {
        RegexBuilder::new(r#""path"\s+"((?:\\.|[^"\\])*)""#)
            .case_insensitive(true)
            .build()
            .unwrap()
    });
    let mut dirs = Vec::new();
    let mut seen = HashSet::new();
    for cap in rx.captures_iter(vdf_content) {
        let raw = unescape_vdf_value(&cap[1]);
        let trimmed = raw.trim();
        if trimmed.is_empty() {
            continue;
        }
        let cleaned = clean_path(trimmed);
        if seen.insert(cleaned.clone()) {
            dirs.push(cleaned);
        }
    }
    dirs
}

/// Extracts the `"installdir"` folder name from a Steam `appmanifest_<id>.acf`.
#[must_use]
pub fn parse_steam_manifest_install_dir(acf_content: &str) -> String {
    static DIR_RX: OnceLock<Regex> = OnceLock::new();
    let rx = DIR_RX.get_or_init(|| {
        RegexBuilder::new(r#""installdir"\s+"((?:\\.|[^"\\])*)""#)
            .case_insensitive(true)
            .build()
            .unwrap()
    });
    let Some(cap) = rx.captures(acf_content) else {
        return String::new();
    };
    let val = unescape_vdf_value(&cap[1]).trim().to_string();
    if val.is_empty() || val.contains('/') || val.contains("..") {
        return String::new();
    }
    val
}

/// Discovers deduplicated Steam root directories under `home_dir`.
#[must_use]
pub fn discover_steam_roots(home_dir: &str) -> Vec<String> {
    let home = clean_home(home_dir);
    let candidates = [
        format!("{home}/.local/share/Steam"),
        format!("{home}/.steam/steam"),
        format!("{home}/.steam/debian-installation"),
        format!("{home}/.var/app/com.valvesoftware.Steam/.local/share/Steam"),
        format!("{home}/.var/app/com.valvesoftware.Steam/.steam/steam"),
    ];
    let mut roots = Vec::new();
    let mut seen = HashSet::new();
    for cand in &candidates {
        let p = Path::new(cand);
        if !p.is_dir() {
            continue;
        }
        let key = canonical_or_clean(p);
        if seen.insert(key.clone()) {
            roots.push(key);
        }
    }
    roots
}

/// Discovers all Steam library directories including secondary `libraryfolders.vdf` paths.
#[must_use]
pub fn discover_steam_libraries(home_dir: &str) -> Vec<String> {
    let roots = discover_steam_roots(home_dir);
    let mut libs = Vec::new();
    let mut seen = HashSet::new();

    let mut add_lib = |lib_path: &str| {
        let p = Path::new(lib_path);
        if !p.is_dir() {
            return;
        }
        let key = canonical_or_clean(p);
        if seen.insert(key.clone()) {
            libs.push(key);
        }
    };

    for root in &roots {
        add_lib(root);
        let vdf_path = PathBuf::from(format!("{root}/steamapps/libraryfolders.vdf"));
        if let Some(content) = read_capped_utf8(&vdf_path, 256 * 1024) {
            for extra in parse_steam_library_folders_vdf(&content) {
                add_lib(&extra);
            }
        }
    }
    libs
}

/// Locates the full installation directory (`steamapps/common/<installdir>`) for `app_id`.
#[must_use]
pub fn find_steam_game_install_dir(app_id: &str, home_dir: &str) -> String {
    if app_id.is_empty() {
        return String::new();
    }
    for lib in discover_steam_libraries(home_dir) {
        let mf_path = PathBuf::from(format!("{lib}/steamapps/appmanifest_{app_id}.acf"));
        let Some(content) = read_capped_utf8(&mf_path, 64 * 1024) else {
            continue;
        };
        let install_name = parse_steam_manifest_install_dir(&content);
        if install_name.is_empty() {
            continue;
        }
        let full_dir = clean_path(&format!("{lib}/steamapps/common/{install_name}"));
        if Path::new(&full_dir).is_dir() {
            return full_dir;
        }
    }
    String::new()
}

fn strip_yaml_quotes(raw: &str) -> String {
    let mut s = raw.trim();
    if s.len() >= 2
        && ((s.starts_with('\'') && s.ends_with('\''))
            || (s.starts_with('"') && s.ends_with('"')))
    {
        s = &s[1..s.len() - 1];
    }
    s.trim().to_string()
}

/// Extracts `install_dir` and `wine_prefix` from a Lutris per-game YAML file.
#[must_use]
pub fn parse_lutris_game_yaml(yaml_content: &str, yaml_path: &str) -> LutrisGameMeta {
    let mut meta = LutrisGameMeta {
        yaml_path: yaml_path.to_string(),
        install_dir: String::new(),
        wine_prefix: String::new(),
    };
    let mut in_game_section = false;
    let mut exe_path = String::new();
    let mut working_dir = String::new();

    for raw_line in yaml_content.split('\n') {
        let raw_line = raw_line.strip_suffix('\r').unwrap_or(raw_line);
        let trimmed = raw_line.trim();
        if trimmed.is_empty() || trimmed.starts_with('#') {
            continue;
        }
        let is_top_level = raw_line.chars().next().is_some_and(|c| !c.is_whitespace());
        if is_top_level {
            in_game_section = trimmed == "game:";
            continue;
        }
        if !in_game_section {
            continue;
        }
        let Some((k_raw, v_raw)) = trimmed.split_once(':') else {
            continue;
        };
        let key = k_raw.trim().to_ascii_lowercase();
        let val = strip_yaml_quotes(v_raw);
        if val.is_empty() {
            continue;
        }
        match key.as_str() {
            "prefix" => meta.wine_prefix = clean_path(&val),
            "working_dir" => working_dir = clean_path(&val),
            "exe" => exe_path = clean_path(&val),
            _ => {}
        }
    }

    if !working_dir.is_empty() {
        meta.install_dir = working_dir;
    } else if !exe_path.is_empty() {
        if let Some(parent) = Path::new(&exe_path).parent() {
            let p_str = parent.to_string_lossy();
            meta.install_dir = if parent.is_absolute() {
                clean_path(&p_str)
            } else {
                clean_abs(&p_str)
            };
        }
    }
    meta
}

/// Finds a matching Lutris game YAML file for `app_name` / `desktop_id`.
#[must_use]
pub fn find_matching_lutris_yaml(app_name: &str, desktop_id: &str, home: &str) -> String {
    let yaml_dirs = [
        format!("{home}/.config/lutris/games"),
        format!("{home}/.var/app/net.lutris.Lutris/config/lutris/games"),
    ];
    let want_name = normalize_alnum(app_name);
    let want_id = normalize_alnum(desktop_id);

    for dir_path in &yaml_dirs {
        let Ok(entries) = std::fs::read_dir(dir_path) else {
            continue;
        };
        let mut files: Vec<PathBuf> = entries
            .filter_map(Result::ok)
            .map(|e| e.path())
            .filter(|p| {
                p.is_file()
                    && p.extension()
                        .and_then(|e| e.to_str())
                        .is_some_and(|ext| ext.eq_ignore_ascii_case("yml") || ext.eq_ignore_ascii_case("yaml"))
            })
            .collect();
        files.sort();
        for p in files {
            let stem = p
                .file_name()
                .and_then(|n| n.to_str())
                .and_then(|n| n.rsplit_once('.'))
                .map(|(s, _)| s)
                .unwrap_or("");
            let stem_norm = normalize_alnum(stem);
            if (!want_name.is_empty() && stem_norm.contains(&want_name))
                || (!want_id.is_empty() && stem_norm.contains(&want_id))
            {
                return clean_abs(&p.to_string_lossy());
            }
        }
    }
    String::new()
}

/// Resolves Heroic Games Launcher per-game config JSON, install dir, and Wine prefix.
#[must_use]
pub fn find_heroic_game_meta(app_id: &str, home_dir: &str) -> HeroicGameMeta {
    let mut meta = HeroicGameMeta::default();
    if app_id.is_empty() {
        return meta;
    }
    let home = clean_home(home_dir);
    let heroic_roots = [
        format!("{home}/.config/heroic"),
        format!("{home}/.var/app/com.heroicgameslauncher.hgl/config/heroic"),
    ];

    for root in &heroic_roots {
        if !Path::new(root).is_dir() {
            continue;
        }

        let cfg_path = format!("{root}/GamesConfig/{app_id}.json");
        if let Some(text) = read_capped_utf8(Path::new(&cfg_path), 256 * 1024) {
            meta.config_json_path = cfg_path;
            if let Ok(Value::Object(top)) = serde_json::from_str::<Value>(&text) {
                let game_obj = top
                    .get(app_id)
                    .and_then(Value::as_object)
                    .unwrap_or(&top);
                if let Some(pfx) = game_obj
                    .get("winePrefix")
                    .and_then(Value::as_str)
                    .map(str::trim)
                    .filter(|s| !s.is_empty())
                {
                    meta.wine_prefix = expand_home_prefix(pfx, &home);
                }
            }
        }

        let manifest_files = [
            format!("{root}/legendaryConfig/legendary/installed.json"),
            format!("{root}/gog_store/installed.json"),
            format!("{root}/nile_config/nile/installed.json"),
            format!("{root}/sideload_apps/library.json"),
        ];
        for mf_path in &manifest_files {
            let Some(text) = read_capped_utf8(Path::new(mf_path), 2 * 1024 * 1024) else {
                continue;
            };
            let Ok(Value::Object(obj)) = serde_json::from_str::<Value>(&text) else {
                continue;
            };
            if let Some(p) = obj
                .get(app_id)
                .and_then(Value::as_object)
                .and_then(|o| o.get("install_path"))
                .and_then(Value::as_str)
                .map(str::trim)
                .filter(|s| !s.is_empty())
            {
                meta.install_dir = expand_home_prefix(p, &home);
                break;
            }
            for arr_key in ["installed", "games"] {
                if let Some(arr) = obj.get(arr_key).and_then(Value::as_array) {
                    for v in arr {
                        let Some(item) = v.as_object() else {
                            continue;
                        };
                        let id = item.get("appName").and_then(Value::as_str).unwrap_or("");
                        let id_alt = item.get("app_name").and_then(Value::as_str).unwrap_or("");
                        if id == app_id || id_alt == app_id {
                            if let Some(p) = item
                                .get("install_path")
                                .and_then(Value::as_str)
                                .map(str::trim)
                                .filter(|s| !s.is_empty())
                            {
                                meta.install_dir = expand_home_prefix(p, &home);
                                break;
                            }
                            if let Some(folder) = item
                                .get("folder_name")
                                .and_then(Value::as_str)
                                .map(str::trim)
                                .filter(|s| !s.is_empty())
                            {
                                if Path::new(folder).components().next() == Some(Component::RootDir)
                                {
                                    meta.install_dir = expand_home_prefix(folder, &home);
                                    break;
                                }
                            }
                        }
                    }
                }
                if !meta.install_dir.is_empty() {
                    break;
                }
            }
            if !meta.install_dir.is_empty() {
                break;
            }
        }

        if !meta.config_json_path.is_empty() || !meta.install_dir.is_empty() {
            break;
        }
    }
    meta
}
