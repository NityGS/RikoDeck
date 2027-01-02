//! Linear-time `O(n)` log normalization, pattern suggestion, regex branch
//! splitting, and rule matching for Nexoid's Maintenance database.

use std::collections::{HashMap, HashSet};
use std::sync::{OnceLock, RwLock};

use regex::{Regex, RegexBuilder};

use crate::model::{ExclusionMatchType, ExclusionScope, MaintenanceExclusion};

struct NormRegexes {
    iso_ts: Regex,
    fac: Regex,
    syslog_ts: Regex,
    dmesg_ts: Regex,
    pid: Regex,
    float_ts: Regex,
    pair_ts: Regex,
    id: Regex,
    src_prefix: Regex,
    err_prefix: Regex,
    placeholder_tok: Regex,
}

fn norm_regexes() -> &'static NormRegexes {
    static RE: OnceLock<NormRegexes> = OnceLock::new();
    RE.get_or_init(|| NormRegexes {
        iso_ts: Regex::new(r"^\d{4}-\d{2}-\d{2}[T_ ]\d{2}:\d{2}:\d{2}(?:\.\d+)?Z?\s*").unwrap(),
        fac: Regex::new(r"^[a-z0-9_-]+\.(?:emerg|alert|crit|err|warn|notice|info|debug):\s*")
            .unwrap(),
        syslog_ts: Regex::new(r"^[A-Z][a-z]{2}\s+\d{1,2}\s+\d{2}:\d{2}:\d{2}\s+").unwrap(),
        dmesg_ts: Regex::new(r"^\[\s*[\d.]+\]\s*").unwrap(),
        pid: Regex::new(r"\b([a-zA-Z0-9_.-]+)\[\d+\]:").unwrap(),
        float_ts: Regex::new(r"\[\d+\.\d+\]").unwrap(),
        pair_ts: Regex::new(r"\[\s*\d+\]\[\s*[\d.]+\]").unwrap(),
        id: Regex::new(r"\bID=\d+\b").unwrap(),
        src_prefix: Regex::new(r"^\[[^\]]+\](?:\s*\(x\d+\))?\s*").unwrap(),
        err_prefix: Regex::new(r"^ERROR:\s*").unwrap(),
        placeholder_tok: Regex::new(r"\[<(?:pid|ts)>\]").unwrap(),
    })
}

/// Collapses runs of whitespace and removes padding inside `(...)` and `[...]`.
///
/// ```
/// use nexoid_maintdb::clean_display_line;
/// assert_eq!(
///     clean_display_line("[socklog/user]  org_kde_powerdevil: (ddca_get_display_refs        ) Called"),
///     "[socklog/user] org_kde_powerdevil: (ddca_get_display_refs) Called"
/// );
/// ```
#[must_use]
pub fn clean_display_line(line: &str) -> String {
    let mut s = line.split_whitespace().collect::<Vec<_>>().join(" ");
    if s.is_empty() {
        return s;
    }
    if s.contains(" )") {
        s = s.replace(" )", ")");
    }
    if s.contains("( ") {
        s = s.replace("( ", "(");
    }
    if s.contains("[ ") {
        s = s.replace("[ ", "[");
    }
    if s.contains(" ]") {
        s = s.replace(" ]", "]");
    }
    s
}

/// Strips volatile timestamps/PIDs/IDs from a log line for stable deduplication.
#[must_use]
pub fn normalize_log_line(line: &str) -> String {
    let mut norm = line.trim().to_string();
    if norm.is_empty() {
        return norm;
    }
    let re = norm_regexes();
    let bytes = norm.as_bytes();
    if bytes.len() >= 19 && bytes[0].is_ascii_digit() && bytes[4] == b'-' {
        norm = re.iso_ts.replace(&norm, "").into_owned();
    }
    if !norm.is_empty() && norm.contains(':') && norm.contains('.') {
        norm = re.fac.replace(&norm, "").into_owned();
    }
    {
        let mut chars = norm.chars();
        if let (Some(c0), Some(c1)) = (chars.next(), chars.next()) {
            if norm.len() >= 15 && c0.is_uppercase() && c1.is_lowercase() {
                norm = re.syslog_ts.replace(&norm, "").into_owned();
            }
        }
    }
    if norm.starts_with('[') {
        norm = re.dmesg_ts.replace(&norm, "").into_owned();
    }
    if norm.contains('[') {
        if norm.contains("]:") {
            norm = re.pid.replace_all(&norm, "${1}[<pid>]:").into_owned();
        }
        if norm.contains('.') {
            norm = re.float_ts.replace_all(&norm, "[<ts>]").into_owned();
        }
        if norm.contains("][") {
            norm = re.pair_ts.replace_all(&norm, "[<pid>][<ts>]").into_owned();
        }
    }
    if norm.contains("ID=") {
        norm = re.id.replace_all(&norm, "ID=<id>").into_owned();
    }
    norm = clean_display_line(&norm);
    if norm.chars().count() > 180 {
        norm = norm.chars().take(180).collect();
    }
    norm.trim().to_string()
}

/// Suggests a clean, reboot-resilient exclusion pattern from a formatted result line.
#[must_use]
pub fn suggest_pattern_from_result(scope: ExclusionScope, raw_text: &str) -> String {
    let mut text = raw_text.trim().to_string();
    if let Some(rest) = text.strip_prefix("• ") {
        text = rest.trim().to_string();
    } else if let Some(rest) = text.strip_prefix("· ") {
        text = rest.trim().to_string();
    }

    let re = norm_regexes();
    match scope {
        ExclusionScope::Log | ExclusionScope::Any => {
            let had_prefix = re.src_prefix.is_match(&text);
            text = re.src_prefix.replace(&text, "").into_owned();
            if scope == ExclusionScope::Any {
                text = re.err_prefix.replace(&text, "").into_owned();
            }
            if scope == ExclusionScope::Log || had_prefix {
                text = normalize_log_line(&text);
                if let Some(last_m) = re.placeholder_tok.find_iter(&text).last() {
                    let last_end = last_m.end();
                    if last_end > 0 && last_end < text.len() {
                        let tail = text[last_end..].trim_start_matches([':', ' ']);
                        if tail.chars().count() >= 16 {
                            text = tail.trim().to_string();
                        }
                    }
                }
            }
        }
        ExclusionScope::Xbps => {
            text = re.err_prefix.replace(&text, "").into_owned();
        }
        ExclusionScope::Check => {}
    }

    text.trim().to_string()
}

/// Combines multiple raw result lines into a single deduplicated `(?:a|b|c)` regex.
#[must_use]
pub fn build_merged_regex_pattern(scope: ExclusionScope, raw_items: &[String]) -> String {
    let mut unique: Vec<String> = Vec::new();
    let mut seen_lower: HashSet<String> = HashSet::new();
    for raw in raw_items {
        let pat = suggest_pattern_from_result(scope, raw);
        if pat.is_empty() {
            continue;
        }
        let key = pat.to_lowercase();
        if seen_lower.insert(key) {
            unique.push(pat);
        }
    }
    match unique.len() {
        0 => String::new(),
        1 => unique.pop().unwrap_or_default(),
        _ => {
            let escaped: Vec<String> = unique.iter().map(|p| regex::escape(p)).collect();
            format!("(?:{})", escaped.join("|"))
        }
    }
}

/// Splits a top-level alternation regex `(?:a|b|c)` into its individual branches.
#[must_use]
pub fn split_regex_branches(pattern: &str) -> Vec<String> {
    let mut s = pattern.trim().to_string();
    if s.is_empty() {
        return Vec::new();
    }

    // Unwrap outer balanced capturing or non-capturing group.
    while s.len() >= 3 && s.starts_with('(') && s.ends_with(')') {
        let mut depth: i32 = 0;
        let mut escaped = false;
        let mut in_class = false;
        let mut closes_at_end = true;
        let last_idx = s.len() - 1;
        for (idx, c) in s.char_indices() {
            if escaped {
                escaped = false;
                continue;
            }
            if c == '\\' {
                escaped = true;
                continue;
            }
            if c == '[' && !in_class {
                in_class = true;
            } else if c == ']' && in_class {
                in_class = false;
            } else if !in_class {
                if c == '(' {
                    depth += 1;
                } else if c == ')' {
                    depth -= 1;
                    if depth == 0 && idx < last_idx {
                        closes_at_end = false;
                        break;
                    }
                }
            }
        }
        if !closes_at_end || depth != 0 {
            break;
        }
        if let Some(inner) = s.strip_prefix("(?:").and_then(|r| r.strip_suffix(')')) {
            s = inner.to_string();
        } else if let Some(inner) = s.strip_prefix('(').and_then(|r| r.strip_suffix(')')) {
            s = inner.to_string();
        } else {
            break;
        }
    }

    let mut branches = Vec::new();
    let mut cur = String::new();
    let mut depth: i32 = 0;
    let mut escaped = false;
    let mut in_class = false;
    for c in s.chars() {
        if escaped {
            cur.push(c);
            escaped = false;
            continue;
        }
        if c == '\\' {
            cur.push(c);
            escaped = true;
            continue;
        }
        if c == '[' && !in_class {
            in_class = true;
            cur.push(c);
        } else if c == ']' && in_class {
            in_class = false;
            cur.push(c);
        } else if !in_class && c == '(' {
            depth += 1;
            cur.push(c);
        } else if !in_class && c == ')' {
            depth = depth.saturating_sub(1);
            cur.push(c);
        } else if !in_class && depth == 0 && c == '|' {
            let trimmed = cur.trim();
            if !trimmed.is_empty() {
                branches.push(trimmed.to_string());
            }
            cur.clear();
        } else {
            cur.push(c);
        }
    }
    let tail = cur.trim();
    if !tail.is_empty() {
        branches.push(tail.to_string());
    }
    branches
}

/// Validates a rule pattern (non-empty, and valid linear-time regex if `Regex`).
pub fn validate_pattern(match_type: ExclusionMatchType, pattern: &str) -> Result<(), String> {
    let trimmed = pattern.trim();
    if trimmed.is_empty() {
        return Err("EMPTY".to_string());
    }
    if match_type == ExclusionMatchType::Regex {
        RegexBuilder::new(trimmed)
            .case_insensitive(true)
            .build()
            .map_err(|e| e.to_string())?;
    }
    Ok(())
}

fn cached_ci_regex(pattern: &str) -> Option<Regex> {
    const MAX_CACHED_REGEXES: usize = 512;
    static CACHE: OnceLock<RwLock<HashMap<String, Option<Regex>>>> = OnceLock::new();
    let lock = CACHE.get_or_init(|| RwLock::new(HashMap::new()));
    if let Ok(guard) = lock.read() {
        if let Some(entry) = guard.get(pattern) {
            return entry.clone();
        }
    }
    let compiled = RegexBuilder::new(pattern)
        .case_insensitive(true)
        .build()
        .ok();
    if let Ok(mut guard) = lock.write() {
        if guard.len() >= MAX_CACHED_REGEXES {
            guard.clear();
        }
        guard.insert(pattern.to_string(), compiled.clone());
    }
    compiled
}

/// Evaluates whether `rule` matches `text` for `query_scope` using O(n) Rust matching.
#[must_use]
pub fn matches_exclusion(
    rule: &MaintenanceExclusion,
    text: &str,
    query_scope: ExclusionScope,
) -> bool {
    if !rule.enabled || (rule.scope != ExclusionScope::Any && rule.scope != query_scope) {
        return false;
    }
    let pat = rule.pattern.trim();
    if pat.is_empty() || text.is_empty() {
        return false;
    }
    match rule.match_type {
        ExclusionMatchType::Contains => text.to_lowercase().contains(&pat.to_lowercase()),
        ExclusionMatchType::Exact => text.trim().to_lowercase() == pat.to_lowercase(),
        ExclusionMatchType::Regex => cached_ci_regex(pat).is_some_and(|re| re.is_match(text)),
    }
}

/// Returns the index of the first matching exclusion (user manual rules first, then built-ins).
#[must_use]
pub fn find_matching_exclusion_index(
    exclusions: &[MaintenanceExclusion],
    scope: ExclusionScope,
    text: &str,
) -> Option<usize> {
    for want_built_in in [false, true] {
        for (idx, rule) in exclusions.iter().enumerate() {
            if rule.built_in != want_built_in || !rule.enabled {
                continue;
            }
            if matches_exclusion(rule, text, scope) {
                return Some(idx);
            }
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::defaults::built_in_defaults;
    use proptest::prelude::*;

    #[test]
    fn built_ins_all_compile_with_rust_regex() {
        let defs = built_in_defaults();
        assert_eq!(defs.len(), 9);
        for d in &defs {
            assert!(
                validate_pattern(d.match_type, &d.pattern).is_ok(),
                "built-in {} failed validation",
                d.id
            );
        }
    }

    #[test]
    fn merges_and_splits_regex_branches_cleanly() {
        let raw = vec![
            "[socklog/errors] (x191) elogind[<pid>]: elogind is already running as PID 919"
                .to_string(),
            "[socklog/errors] uvcvideo 3-10:1.1: Failed to resubmit video URB (-1).".to_string(),
            "[socklog/daemon] (x2) NetworkManager[<pid>]: <warn> [<ts>] device (p2p-dev-wlo1): error setting IPv4 forwarding to '0'"
                .to_string(),
        ];
        let merged = build_merged_regex_pattern(ExclusionScope::Log, &raw);
        assert!(merged.starts_with("(?:"));
        assert!(merged.ends_with(')'));
        assert_eq!(split_regex_branches(&merged).len(), 3);
    }

    proptest! {
        #[test]
        fn normalize_and_split_never_panic(s in ".*") {
            let _ = normalize_log_line(&s);
            let _ = split_regex_branches(&s);
        }
    }
}
