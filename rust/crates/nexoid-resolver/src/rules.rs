//! Embedded `rules.json` parser and protected-path safety guards.

use std::path::Path;

use serde_json::Value;

use crate::model::{CuratedEntry, CuratedRule, ParsedRulesBundle, PathCategory};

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

/// Resolves a possibly relative path against CWD and normalizes it cleanly.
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

fn always_protected_paths(home_dir: &str, appimage_root_dir: &str) -> Vec<String> {
    vec![
        home_dir.to_string(),
        clean_abs(&format!("{home_dir}/.config")),
        clean_abs(&format!("{home_dir}/.cache")),
        clean_abs(&format!("{home_dir}/.local")),
        clean_abs(&format!("{home_dir}/.local/share")),
        clean_abs(&format!("{home_dir}/.local/state")),
        clean_abs(&format!("{home_dir}/.local/share/Trash")),
        clean_abs(&format!("{home_dir}/.local/share/applications")),
        clean_abs(&format!("{home_dir}/.local/share/icons")),
        clean_abs(&format!("{home_dir}/.var")),
        clean_abs(&format!("{home_dir}/.var/app")),
        clean_abs(&format!("{home_dir}/.local/share/flatpak")),
        clean_abs(&format!("{home_dir}/.local/share/flatpak/overrides")),
        appimage_root_dir.to_string(),
    ]
}

fn is_allowed_appimage_data_path(cleaned_path: &str, appimage_root_dir: &str) -> bool {
    if appimage_root_dir.is_empty() {
        return false;
    }
    let root_prefix = format!("{appimage_root_dir}/");
    let Some(rel) = cleaned_path.strip_prefix(&root_prefix) else {
        return false;
    };
    let parts: Vec<&str> = rel.split('/').filter(|s| !s.is_empty()).collect();
    if parts.len() < 2 {
        return false;
    }
    matches!(parts[1], "config" | "cache" | "state" | "data")
}

/// Checks whether `absolute_path` is protected from modification/reset.
#[must_use]
pub fn is_protected_path(
    absolute_path: &str,
    home_dir: &str,
    appimage_root_dir: &str,
    protected_paths: &[String],
    allow_protected_system_paths: bool,
) -> bool {
    let home = clean_abs(home_dir);
    let appimg_root = if appimage_root_dir.is_empty() {
        String::new()
    } else {
        clean_abs(appimage_root_dir)
    };
    let cleaned = clean_abs(absolute_path);

    if always_protected_paths(&home, &appimg_root)
        .iter()
        .any(|p| p == &cleaned)
    {
        return true;
    }

    if !allow_protected_system_paths && protected_paths.iter().any(|p| p == &cleaned) {
        return true;
    }

    if cleaned.len() > home.len()
        && cleaned.starts_with(&home)
        && cleaned.as_bytes().get(home.len()) == Some(&b'/')
    {
        return false;
    }
    if is_allowed_appimage_data_path(&cleaned, &appimg_root) {
        return false;
    }
    true
}

/// Parses `assets/rules/rules.json` content into protected paths and curated rules.
#[must_use]
pub fn parse_rules_json(rules_json: &str, home_dir: &str) -> ParsedRulesBundle {
    let mut bundle = ParsedRulesBundle::default();
    let Ok(Value::Object(root)) = serde_json::from_str::<Value>(rules_json) else {
        return bundle;
    };
    let home = clean_abs(home_dir);

    if let Some(arr) = root.get("protectedPaths").and_then(Value::as_array) {
        for v in arr {
            if let Some(rel) = v.as_str().map(str::trim).filter(|s| !s.is_empty()) {
                bundle
                    .protected_paths
                    .push(clean_abs(&format!("{home}/{rel}")));
            }
        }
    }

    if let Some(arr) = root.get("rules").and_then(Value::as_array) {
        for v in arr {
            let Some(obj) = v.as_object() else {
                continue;
            };
            let collect_lower = |key: &str| -> Vec<String> {
                obj.get(key)
                    .and_then(Value::as_array)
                    .map(|a| {
                        a.iter()
                            .filter_map(Value::as_str)
                            .map(str::to_lowercase)
                            .collect()
                    })
                    .unwrap_or_default()
            };

            let mut entries = Vec::new();
            if let Some(earr) = obj.get("entries").and_then(Value::as_array) {
                for ev in earr {
                    let Some(eo) = ev.as_object() else {
                        continue;
                    };
                    let rel = eo
                        .get("path")
                        .and_then(Value::as_str)
                        .map(str::trim)
                        .unwrap_or("");
                    if rel.is_empty() {
                        continue;
                    }
                    let cat_str = eo.get("category").and_then(Value::as_str).unwrap_or("");
                    entries.push(CuratedEntry {
                        relative_path: rel.to_string(),
                        category: PathCategory::from_rule_str(cat_str),
                        note: eo
                            .get("note")
                            .and_then(Value::as_str)
                            .unwrap_or("")
                            .to_string(),
                        note_es: eo
                            .get("note_es")
                            .and_then(Value::as_str)
                            .unwrap_or("")
                            .to_string(),
                    });
                }
            }

            bundle.rules.push(CuratedRule {
                desktop_ids: collect_lower("desktopIds"),
                binaries: collect_lower("binaries"),
                flatpak_ids: collect_lower("flatpakIds"),
                replace_generic_flatpak: obj
                    .get("replaceGenericFlatpak")
                    .and_then(Value::as_bool)
                    .unwrap_or(false),
                sensitive: obj
                    .get("sensitive")
                    .and_then(Value::as_bool)
                    .unwrap_or(false),
                sensitive_reason: obj
                    .get("sensitiveReason")
                    .and_then(Value::as_str)
                    .unwrap_or("")
                    .to_string(),
                sensitive_reason_es: obj
                    .get("sensitiveReason_es")
                    .and_then(Value::as_str)
                    .unwrap_or("")
                    .to_string(),
                entries,
            });
        }
    }

    bundle
}
