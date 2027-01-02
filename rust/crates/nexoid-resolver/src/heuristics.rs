//! Heuristic token extraction, directory matching, and path deduplication.

use std::collections::{HashMap, HashSet};
use std::path::Path;

use crate::model::{
    HeuristicAppTarget, PathCandidate, PathCategory, PathConfidence, ResolveHeuristicsBatchReq,
    ResolveHeuristicsReq,
};
use crate::rules::{clean_abs, is_protected_path};

fn is_generic_token(token: &str) -> bool {
    if token.chars().count() < 3 {
        return true;
    }
    matches!(
        token.to_ascii_lowercase().as_str(),
        "app"
            | "bin"
            | "kde"
            | "org"
            | "com"
            | "net"
            | "gui"
            | "run"
            | "sh"
            | "env"
            | "xdg"
            | "qt"
            | "gtk"
            | "client"
            | "studio"
            | "setup"
            | "launcher"
            | "settings"
            | "system"
            | "desktop"
            | "plasma"
            | "kwin"
            | "fish"
            | "icons"
            | "trash"
    )
}

/// Builds deduplicated, safe heuristic probe tokens for an application.
#[must_use]
pub fn build_heuristic_tokens(
    desktop_id: &str,
    binary_name: &str,
    startup_wm_class: &str,
    appimage_slug: &str,
    display_name: &str,
) -> Vec<String> {
    let mut raw: Vec<String> = Vec::new();
    if !binary_name.is_empty() {
        raw.push(binary_name.to_string());
        raw.push(binary_name.to_lowercase());
    }
    if !desktop_id.is_empty() {
        raw.push(desktop_id.to_string());
        if let Some(last_seg) = desktop_id.rsplit('.').next() {
            if !last_seg.is_empty() {
                raw.push(last_seg.to_string());
                raw.push(last_seg.to_lowercase());
            }
        }
    }
    if !startup_wm_class.is_empty() {
        raw.push(startup_wm_class.to_string());
        raw.push(startup_wm_class.to_lowercase());
    }
    if !appimage_slug.is_empty() {
        raw.push(appimage_slug.to_string());
        raw.push(appimage_slug.to_lowercase());
    }
    let compact_name = display_name.trim();
    if !compact_name.is_empty() && !compact_name.contains(' ') {
        raw.push(compact_name.to_string());
        raw.push(compact_name.to_lowercase());
    }
    if binary_name.chars().count() > 4
        && binary_name
            .chars()
            .last()
            .is_some_and(|c| c.is_ascii_digit())
    {
        let stripped = binary_name.trim_end_matches(|c: char| c.is_ascii_digit());
        if !stripped.is_empty() {
            raw.push(stripped.to_string());
            raw.push(stripped.to_lowercase());
        }
    }

    let mut out = Vec::new();
    let mut seen = HashSet::new();
    for tok in raw {
        let trimmed = tok.trim();
        if is_generic_token(trimmed) || trimmed.contains('/') || trimmed.contains("..") {
            continue;
        }
        if seen.insert(trimmed.to_string()) {
            out.push(trimmed.to_string());
        }
    }
    out
}

fn index_dir(dir_path: &str, dot_prefix_only: bool) -> HashMap<String, Vec<String>> {
    let mut map: HashMap<String, Vec<String>> = HashMap::new();
    let Ok(entries) = std::fs::read_dir(dir_path) else {
        return map;
    };
    let mut names: Vec<String> = entries
        .filter_map(Result::ok)
        .map(|e| e.file_name().to_string_lossy().into_owned())
        .collect();
    names.sort();
    for name in names {
        if dot_prefix_only {
            let Some(rest) = name.strip_prefix('.') else {
                continue;
            };
            map.entry(rest.to_lowercase()).or_default().push(name);
        } else {
            map.entry(name.to_lowercase()).or_default().push(name);
        }
    }
    map
}

fn add_candidate_if_exists(
    absolute_path: &str,
    category: PathCategory,
    confidence: PathConfidence,
    req: &ResolveHeuristicsReq,
    out: &mut Vec<PathCandidate>,
) {
    let cleaned = clean_abs(absolute_path);
    if is_protected_path(
        &cleaned,
        &req.home_dir,
        &req.appimage_root_dir,
        &req.protected_paths,
        req.allow_protected_paths,
    ) {
        return;
    }

    let p = Path::new(&cleaned);
    let Ok(sym_meta) = std::fs::symlink_metadata(p) else {
        return;
    };
    let is_symlink = sym_meta.file_type().is_symlink();
    let is_dir = !is_symlink && sym_meta.file_type().is_dir();

    if is_dir
        && std::fs::read_dir(p)
            .ok()
            .and_then(|mut it| it.next())
            .is_none()
    {
        return;
    }

    let is_protected = req.protected_paths.iter().any(|pp| pp == &cleaned);
    let default_selected = if req.is_system_dangerous || is_protected {
        false
    } else {
        category.default_selected()
    };

    out.push(PathCandidate {
        path: cleaned,
        category,
        confidence,
        is_directory: is_dir,
        is_symlink,
        default_selected,
        note: String::new(),
        content_summary: String::new(),
    });
}

struct DirSnapshot {
    dir_path: String,
    category: PathCategory,
    suffixes: &'static [&'static str],
    index: HashMap<String, Vec<String>>,
}

struct HeuristicSnapshot {
    home: String,
    dirs: Vec<DirSnapshot>,
}

impl HeuristicSnapshot {
    fn build(home_dir: &str) -> Self {
        let home = clean_abs(home_dir);
        let dirs_spec: &[(&str, bool, PathCategory, &[&str])] = &[
            (
                "/.config",
                false,
                PathCategory::Config,
                &["rc", ".conf", ".cfg", ".ini", ".json", ".toml"],
            ),
            ("/.cache", false, PathCategory::Cache, &[]),
            (
                "/.local/state",
                false,
                PathCategory::State,
                &["staterc", ".log"],
            ),
            ("/.local/share", false, PathCategory::Data, &[]),
            ("/.local/share/kxmlgui5", false, PathCategory::Config, &[]),
            ("", true, PathCategory::Config, &["rc", "-rc"]),
        ];
        let mut dirs = Vec::with_capacity(dirs_spec.len());
        for &(rel, dot_only, category, suffixes) in dirs_spec {
            let dir_path = if rel.is_empty() {
                home.clone()
            } else {
                format!("{home}{rel}")
            };
            let index = index_dir(&dir_path, dot_only);
            dirs.push(DirSnapshot {
                dir_path,
                category,
                suffixes,
                index,
            });
        }
        Self { home, dirs }
    }

    fn resolve_for_app(
        &self,
        app: &HeuristicAppTarget,
        home_dir: &str,
        appimage_root_dir: &str,
        protected_paths: &[String],
        allow_protected_paths: bool,
    ) -> Vec<PathCandidate> {
        let req = ResolveHeuristicsReq {
            home_dir: home_dir.to_string(),
            appimage_root_dir: appimage_root_dir.to_string(),
            protected_paths: protected_paths.to_vec(),
            allow_protected_paths,
            is_system_dangerous: app.is_system_dangerous,
            desktop_id: app.desktop_id.clone(),
            binary_name: app.binary_name.clone(),
            startup_wm_class: app.startup_wm_class.clone(),
            appimage_slug: app.appimage_slug.clone(),
            name: app.name.clone(),
        };
        let tokens = build_heuristic_tokens(
            &app.desktop_id,
            &app.binary_name,
            &app.startup_wm_class,
            &app.appimage_slug,
            &app.name,
        );
        let mut lower_tokens: Vec<String> = Vec::new();
        let mut seen_tok = HashSet::new();
        for tok in &tokens {
            let low = tok.to_lowercase();
            if seen_tok.insert(low.clone()) {
                lower_tokens.push(low);
            }
        }

        let mut out = Vec::new();
        for snap_dir in &self.dirs {
            if snap_dir.index.is_empty() {
                continue;
            }
            let mut matched_names = HashSet::new();
            let mut probe = |key: &str| {
                if let Some(entries) = snap_dir.index.get(key) {
                    for entry_name in entries {
                        if matched_names.insert(entry_name.clone()) {
                            add_candidate_if_exists(
                                &format!("{}/{entry_name}", snap_dir.dir_path),
                                snap_dir.category,
                                PathConfidence::Heuristic,
                                &req,
                                &mut out,
                            );
                        }
                    }
                }
            };
            for tok in &lower_tokens {
                probe(tok);
                for suf in snap_dir.suffixes {
                    probe(&format!("{tok}{suf}"));
                }
            }
        }

        if !app.desktop_id.is_empty() {
            add_candidate_if_exists(
                &format!("{}/.local/state/UserFeedback.{}", self.home, app.desktop_id),
                PathCategory::State,
                PathConfidence::Heuristic,
                &req,
                &mut out,
            );
        }
        out
    }
}

/// Resolves heuristic XDG/KDE/dotfile paths for a single application.
#[must_use]
pub fn resolve_heuristics_paths(req: &ResolveHeuristicsReq) -> Vec<PathCandidate> {
    let snap = HeuristicSnapshot::build(&req.home_dir);
    let target = HeuristicAppTarget {
        is_system_dangerous: req.is_system_dangerous,
        desktop_id: req.desktop_id.clone(),
        binary_name: req.binary_name.clone(),
        startup_wm_class: req.startup_wm_class.clone(),
        appimage_slug: req.appimage_slug.clone(),
        name: req.name.clone(),
    };
    snap.resolve_for_app(
        &target,
        &req.home_dir,
        &req.appimage_root_dir,
        &req.protected_paths,
        req.allow_protected_paths,
    )
}

/// Resolves heuristic paths for many apps in a single XDG directory snapshot pass.
#[must_use]
pub fn resolve_heuristics_batch(req: &ResolveHeuristicsBatchReq) -> Vec<Vec<PathCandidate>> {
    let snap = HeuristicSnapshot::build(&req.home_dir);
    req.apps
        .iter()
        .map(|app| {
            snap.resolve_for_app(
                app,
                &req.home_dir,
                &req.appimage_root_dir,
                &req.protected_paths,
                req.allow_protected_paths,
            )
        })
        .collect()
}

/// Deduplicates overlapping paths (preferring Exact > Curated > Heuristic and
/// parent directories within the same category) and sorts by category then path.
#[must_use]
pub fn deduplicate_and_sort_paths(mut paths: Vec<PathCandidate>) -> Vec<PathCandidate> {
    paths.sort_by(|a, b| {
        a.confidence
            .cmp(&b.confidence)
            .then_with(|| a.path.len().cmp(&b.path.len()))
    });

    let mut unique: Vec<PathCandidate> = Vec::with_capacity(paths.len());
    let mut seen: HashSet<String> = HashSet::new();
    for item in paths {
        if seen.contains(&item.path) {
            continue;
        }
        let covered_by_parent = unique.iter().any(|existing| {
            existing.is_directory
                && existing.category == item.category
                && item.path.starts_with(&format!("{}/", existing.path))
        });
        if covered_by_parent {
            continue;
        }
        seen.insert(item.path.clone());
        unique.push(item);
    }

    unique.sort_by(|a, b| a.category.cmp(&b.category).then_with(|| a.path.cmp(&b.path)));
    unique
}
