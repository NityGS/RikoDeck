//! Schema-v1 JSON load, serialize, and backup inspection for MaintenanceDatabase.

use std::collections::{HashMap, HashSet};
use std::path::Path;

use serde_json::{Map, Value};

use crate::defaults::built_in_defaults;
use crate::model::{
    ExclusionMatchType, ExclusionScope, MaintenanceBackupInfo, MaintenanceChangeRecord,
    MaintenanceDbSnapshot, MaintenanceExclusion, MaintenanceHostProfile, MaintenanceRunRecord,
};
use crate::patterns::{clean_display_line, validate_pattern};

const SCHEMA_VERSION: i32 = 1;
const MAX_EXCLUDED_ITEMS_PER_RULE: usize = 100;

/// Appends unique, cleaned non-empty lines to `target`, capped at 100 items.
pub fn append_unique_excluded_items(target: &mut Vec<String>, incoming: &[String]) {
    for raw in incoming {
        let item = clean_display_line(raw);
        if item.is_empty() {
            continue;
        }
        if !target.contains(&item) {
            target.push(item);
            if target.len() >= MAX_EXCLUDED_ITEMS_PER_RULE {
                break;
            }
        }
    }
}

fn json_str(obj: &Map<String, Value>, key: &str) -> String {
    obj.get(key)
        .and_then(Value::as_str)
        .unwrap_or_default()
        .to_string()
}

fn json_bool(obj: &Map<String, Value>, key: &str, default: bool) -> bool {
    obj.get(key).and_then(Value::as_bool).unwrap_or(default)
}

fn json_i32(obj: &Map<String, Value>, key: &str, default: i32) -> i32 {
    obj.get(key)
        .and_then(|v| v.as_i64().or_else(|| v.as_f64().map(|f| f as i64)))
        .and_then(|n| i32::try_from(n).ok())
        .unwrap_or(default)
}

fn json_i64(obj: &Map<String, Value>, key: &str) -> i64 {
    obj.get(key)
        .and_then(|v| v.as_i64().or_else(|| v.as_f64().map(|f| f as i64)))
        .unwrap_or(0)
}

/// Parses a maintenance database JSON string, merging overrides onto the 9
/// locked built-in defaults and discarding retired built-in rules.
pub fn load_from_json_str(json_str_input: &str) -> Result<MaintenanceDbSnapshot, String> {
    let root_val: Value = serde_json::from_str(json_str_input).map_err(|e| e.to_string())?;
    let Some(root) = root_val.as_object() else {
        return Err("Root JSON value is not an object.".to_string());
    };

    let mut db = MaintenanceDbSnapshot {
        schema_version: SCHEMA_VERSION,
        host_profile: MaintenanceHostProfile::default(),
        exclusions: built_in_defaults(),
        change_log: Vec::new(),
        recent_runs: Vec::new(),
    };

    if let Some(hp) = root.get("hostProfile").and_then(Value::as_object) {
        db.host_profile.hostname = json_str(hp, "hostname");
        db.host_profile.kernel = json_str(hp, "kernel");
        db.host_profile.root_fs = json_str(hp, "rootFs");
        db.host_profile.has_battery = json_bool(hp, "hasBattery", false);
        db.host_profile.has_flatpak = json_bool(hp, "hasFlatpak", false);
        db.host_profile.updated_at_iso = json_str(hp, "updatedAt");
        if let Some(arr) = hp.get("gpus").and_then(Value::as_array) {
            for v in arr {
                if let Some(g) = v.as_str().map(str::trim).filter(|s| !s.is_empty()) {
                    db.host_profile.gpus.push(g.to_string());
                }
            }
        }
    }

    let built_in_index: HashMap<String, usize> = db
        .exclusions
        .iter()
        .enumerate()
        .map(|(i, e)| (e.id.clone(), i))
        .collect();

    if let Some(excl_arr) = root.get("exclusions").and_then(Value::as_array) {
        for val in excl_arr {
            let Some(obj) = val.as_object() else {
                continue;
            };
            let id = json_str(obj, "id").trim().to_string();
            if id.is_empty() {
                continue;
            }

            let loaded_items: Vec<String> = obj
                .get("excludedItems")
                .and_then(Value::as_array)
                .map(|arr| {
                    arr.iter()
                        .filter_map(Value::as_str)
                        .map(str::trim)
                        .filter(|s| !s.is_empty())
                        .map(str::to_string)
                        .collect()
                })
                .unwrap_or_default();

            if let Some(&idx) = built_in_index.get(&id) {
                let target = &mut db.exclusions[idx];
                target.enabled = json_bool(obj, "enabled", true);
                target.match_count = json_i32(obj, "matchCount", 0).max(0);
                target.last_matched_at_iso = json_str(obj, "lastMatchedAt");
                let saved_sample = json_str(obj, "sampleLine");
                if !saved_sample.is_empty() {
                    target.sample_line = saved_sample;
                }
                if !loaded_items.is_empty() {
                    append_unique_excluded_items(&mut target.excluded_items, &loaded_items);
                } else if !target.sample_line.is_empty() {
                    let s = target.sample_line.clone();
                    append_unique_excluded_items(&mut target.excluded_items, &[s]);
                }
                continue;
            }

            if json_bool(obj, "builtIn", false) {
                // Retired built-in from an older version — skip cleanly.
                continue;
            }

            let pattern = json_str(obj, "pattern");
            if pattern.trim().is_empty() {
                continue;
            }

            let sample_line = json_str(obj, "sampleLine");
            let mut excluded_items = Vec::new();
            if !loaded_items.is_empty() {
                append_unique_excluded_items(&mut excluded_items, &loaded_items);
            } else if !sample_line.trim().is_empty() {
                append_unique_excluded_items(&mut excluded_items, std::slice::from_ref(&sample_line));
            }

            db.exclusions.push(MaintenanceExclusion {
                id,
                scope: ExclusionScope::from_key(&json_str(obj, "scope")),
                match_type: ExclusionMatchType::from_key(&json_str(obj, "matchType")),
                pattern,
                label: json_str(obj, "label"),
                label_es: json_str(obj, "labelEs"),
                reason: json_str(obj, "reason"),
                reason_es: json_str(obj, "reasonEs"),
                section_hint: json_str(obj, "sectionHint"),
                sample_line,
                excluded_items,
                built_in: false,
                enabled: json_bool(obj, "enabled", true),
                created_at_iso: json_str(obj, "createdAt"),
                last_matched_at_iso: json_str(obj, "lastMatchedAt"),
                match_count: json_i32(obj, "matchCount", 0).max(0),
                host_origin: json_str(obj, "hostOrigin"),
            });
        }
    }

    if let Some(change_arr) = root.get("changeLog").and_then(Value::as_array) {
        for val in change_arr {
            let Some(obj) = val.as_object() else {
                continue;
            };
            let action = json_str(obj, "action");
            if action.is_empty() {
                continue;
            }
            db.change_log.push(MaintenanceChangeRecord {
                timestamp_iso: json_str(obj, "timestamp"),
                action,
                exclusion_id: json_str(obj, "exclusionId"),
                summary: json_str(obj, "summary"),
                host: json_str(obj, "host"),
            });
        }
    }

    if let Some(runs_arr) = root.get("recentRuns").and_then(Value::as_array) {
        for val in runs_arr {
            let Some(obj) = val.as_object() else {
                continue;
            };
            let mode = json_str(obj, "mode");
            if mode.is_empty() {
                continue;
            }
            db.recent_runs.push(MaintenanceRunRecord {
                timestamp_iso: json_str(obj, "timestamp"),
                mode,
                status: json_str(obj, "status"),
                ok_count: json_i32(obj, "okCount", 0),
                warn_count: json_i32(obj, "warnCount", 0),
                crit_count: json_i32(obj, "critCount", 0),
                excluded_count: json_i32(obj, "excludedCount", 0),
                freed_bytes: json_i64(obj, "freedBytes"),
            });
        }
    }

    Ok(db)
}

/// Loads a maintenance database from `path`, returning defaults when absent.
pub fn load_from_file(path: &Path) -> Result<MaintenanceDbSnapshot, String> {
    if !path.exists() {
        return Ok(MaintenanceDbSnapshot {
            schema_version: SCHEMA_VERSION,
            host_profile: MaintenanceHostProfile::default(),
            exclusions: built_in_defaults(),
            change_log: Vec::new(),
            recent_runs: Vec::new(),
        });
    }
    let text = std::fs::read_to_string(path).map_err(|e| e.to_string())?;
    load_from_json_str(&text)
}

/// Serializes a database snapshot to pretty-printed schema-v1 JSON.
pub fn serialize_to_json(db: &MaintenanceDbSnapshot) -> Result<String, String> {
    let mut hp = Map::new();
    hp.insert("hostname".into(), Value::String(db.host_profile.hostname.clone()));
    hp.insert("kernel".into(), Value::String(db.host_profile.kernel.clone()));
    hp.insert("rootFs".into(), Value::String(db.host_profile.root_fs.clone()));
    hp.insert("hasBattery".into(), Value::Bool(db.host_profile.has_battery));
    hp.insert("hasFlatpak".into(), Value::Bool(db.host_profile.has_flatpak));
    hp.insert("updatedAt".into(), Value::String(db.host_profile.updated_at_iso.clone()));
    hp.insert(
        "gpus".into(),
        Value::Array(db.host_profile.gpus.iter().cloned().map(Value::String).collect()),
    );

    let mut excl_arr = Vec::with_capacity(db.exclusions.len());
    for e in &db.exclusions {
        let mut obj = Map::new();
        obj.insert("id".into(), Value::String(e.id.clone()));
        obj.insert("scope".into(), Value::String(e.scope.as_key().into()));
        obj.insert("matchType".into(), Value::String(e.match_type.as_key().into()));
        obj.insert("pattern".into(), Value::String(e.pattern.clone()));
        obj.insert("label".into(), Value::String(e.label.clone()));
        if !e.label_es.is_empty() {
            obj.insert("labelEs".into(), Value::String(e.label_es.clone()));
        }
        obj.insert("reason".into(), Value::String(e.reason.clone()));
        if !e.reason_es.is_empty() {
            obj.insert("reasonEs".into(), Value::String(e.reason_es.clone()));
        }
        obj.insert("sectionHint".into(), Value::String(e.section_hint.clone()));
        obj.insert("sampleLine".into(), Value::String(e.sample_line.clone()));
        if !e.excluded_items.is_empty() {
            obj.insert(
                "excludedItems".into(),
                Value::Array(e.excluded_items.iter().cloned().map(Value::String).collect()),
            );
        }
        obj.insert("builtIn".into(), Value::Bool(e.built_in));
        obj.insert("enabled".into(), Value::Bool(e.enabled));
        obj.insert("createdAt".into(), Value::String(e.created_at_iso.clone()));
        obj.insert("lastMatchedAt".into(), Value::String(e.last_matched_at_iso.clone()));
        obj.insert("matchCount".into(), Value::Number(e.match_count.into()));
        obj.insert("hostOrigin".into(), Value::String(e.host_origin.clone()));
        excl_arr.push(Value::Object(obj));
    }

    let change_arr: Vec<Value> = db
        .change_log
        .iter()
        .map(|c| {
            let mut obj = Map::new();
            obj.insert("timestamp".into(), Value::String(c.timestamp_iso.clone()));
            obj.insert("action".into(), Value::String(c.action.clone()));
            obj.insert("exclusionId".into(), Value::String(c.exclusion_id.clone()));
            obj.insert("summary".into(), Value::String(c.summary.clone()));
            obj.insert("host".into(), Value::String(c.host.clone()));
            Value::Object(obj)
        })
        .collect();

    let runs_arr: Vec<Value> = db
        .recent_runs
        .iter()
        .map(|r| {
            let mut obj = Map::new();
            obj.insert("timestamp".into(), Value::String(r.timestamp_iso.clone()));
            obj.insert("mode".into(), Value::String(r.mode.clone()));
            obj.insert("status".into(), Value::String(r.status.clone()));
            obj.insert("okCount".into(), Value::Number(r.ok_count.into()));
            obj.insert("warnCount".into(), Value::Number(r.warn_count.into()));
            obj.insert("critCount".into(), Value::Number(r.crit_count.into()));
            obj.insert("excludedCount".into(), Value::Number(r.excluded_count.into()));
            obj.insert("freedBytes".into(), Value::Number(r.freed_bytes.into()));
            Value::Object(obj)
        })
        .collect();

    let mut root = Map::new();
    root.insert("schemaVersion".into(), Value::Number(SCHEMA_VERSION.into()));
    root.insert("hostProfile".into(), Value::Object(hp));
    root.insert("exclusions".into(), Value::Array(excl_arr));
    root.insert("changeLog".into(), Value::Array(change_arr));
    root.insert("recentRuns".into(), Value::Array(runs_arr));

    serde_json::to_string_pretty(&Value::Object(root)).map_err(|e| e.to_string())
}

/// Validates and summarizes a Nexoid Maintenance JSON exclusions backup file.
#[must_use]
pub fn inspect_backup_file(path: &Path) -> MaintenanceBackupInfo {
    let mut info = MaintenanceBackupInfo::default();
    let path_str = path.to_string_lossy();
    if path_str.trim().is_empty() {
        info.error = "Backup file path is empty.".to_string();
        return info;
    }
    if !path.exists() {
        info.error = "Backup file does not exist.".to_string();
        return info;
    }
    let text = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) => {
            info.error = format!("Could not open backup file: {e}");
            return info;
        }
    };
    let root_val: Value = match serde_json::from_str(&text) {
        Ok(v) => v,
        Err(e) => {
            info.error = format!("Invalid JSON file: {e}");
            return info;
        }
    };
    let Some(root) = root_val.as_object() else {
        info.error = "Invalid JSON file: root must be an object.".to_string();
        return info;
    };
    let Some(arr) = root.get("exclusions").and_then(Value::as_array) else {
        info.error = "File is not a Nexoid Maintenance exclusions backup (missing 'exclusions' array)."
            .to_string();
        return info;
    };

    info.schema_version = json_i32(root, "schemaVersion", 1);
    if let Some(hp) = root.get("hostProfile").and_then(Value::as_object) {
        info.host_origin = json_str(hp, "hostname").trim().to_string();
    }

    let known_built_ins: HashSet<String> = built_in_defaults().into_iter().map(|b| b.id).collect();
    for val in arr {
        let Some(obj) = val.as_object() else {
            continue;
        };
        let id = json_str(obj, "id").trim().to_string();
        if id.is_empty() {
            continue;
        }
        if known_built_ins.contains(&id) {
            info.built_in_count += 1;
            if !json_bool(obj, "enabled", true) {
                info.disabled_built_in_count += 1;
            }
            continue;
        }
        if json_bool(obj, "builtIn", false) {
            continue;
        }

        let match_type = ExclusionMatchType::from_key(&json_str(obj, "matchType"));
        let pattern = json_str(obj, "pattern");
        if validate_pattern(match_type, &pattern).is_err() {
            info.invalid_pattern_count += 1;
            continue;
        }
        info.manual_count += 1;
        if info.host_origin.is_empty() {
            info.host_origin = json_str(obj, "hostOrigin").trim().to_string();
        }
    }

    info.valid = true;
    info
}
