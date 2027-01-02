//! C-ABI FFI bindings for `nexoid-maintdb`.

use std::os::raw::c_char;
use std::path::Path;

use serde::{Deserialize, Serialize};

use crate::run_json_ffi;

#[derive(Deserialize)]
struct EmptyReq {}

#[derive(Deserialize)]
struct TextReq {
    text: String,
}

#[derive(Serialize)]
struct TextResp {
    result: String,
}

/// Returns the 9 built-in universal maintenance exclusions as a JSON array.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_maintdb_defaults_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe { run_json_ffi(req_json, |_: EmptyReq| nexoid_maintdb::built_in_defaults()) }
}

/// Cleans a formatted log display line.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_maintdb_clean_display_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: TextReq| TextResp {
            result: nexoid_maintdb::clean_display_line(&req.text),
        })
    }
}

/// Normalizes volatile timestamps/PIDs/IDs in a log line.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_maintdb_normalize_log_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: TextReq| TextResp {
            result: nexoid_maintdb::normalize_log_line(&req.text),
        })
    }
}

#[derive(Deserialize)]
struct SuggestPatternReq {
    scope: String,
    raw_text: String,
}

/// Suggests an exclusion pattern from a formatted maintenance result line.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_maintdb_suggest_pattern_json(
    req_json: *const c_char,
) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: SuggestPatternReq| TextResp {
            result: nexoid_maintdb::suggest_pattern_from_result(
                nexoid_maintdb::ExclusionScope::from_key(&req.scope),
                &req.raw_text,
            ),
        })
    }
}

#[derive(Deserialize)]
struct BuildMergedRegexReq {
    scope: String,
    raw_items: Vec<String>,
}

/// Combines multiple raw result items into a single deduplicated alternation regex.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_maintdb_build_merged_regex_json(
    req_json: *const c_char,
) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: BuildMergedRegexReq| TextResp {
            result: nexoid_maintdb::build_merged_regex_pattern(
                nexoid_maintdb::ExclusionScope::from_key(&req.scope),
                &req.raw_items,
            ),
        })
    }
}

#[derive(Serialize)]
struct BranchesResp {
    branches: Vec<String>,
}

/// Splits top-level alternation branches from a regex pattern.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_maintdb_split_branches_json(
    req_json: *const c_char,
) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: TextReq| BranchesResp {
            branches: nexoid_maintdb::split_regex_branches(&req.text),
        })
    }
}

#[derive(Deserialize)]
struct ValidatePatternReq {
    match_type: String,
    pattern: String,
}

#[derive(Serialize)]
struct ValidatePatternResp {
    valid: bool,
    error: String,
}

/// Validates an exclusion pattern (non-empty and valid linear-time Rust regex).
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_maintdb_validate_pattern_json(
    req_json: *const c_char,
) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: ValidatePatternReq| {
            let mt = nexoid_maintdb::ExclusionMatchType::from_key(&req.match_type);
            match nexoid_maintdb::validate_pattern(mt, &req.pattern) {
                Ok(()) => ValidatePatternResp {
                    valid: true,
                    error: String::new(),
                },
                Err(e) => ValidatePatternResp {
                    valid: false,
                    error: e,
                },
            }
        })
    }
}

#[derive(Deserialize)]
struct MatchRuleReq {
    scope: String,
    match_type: String,
    pattern: String,
    enabled: bool,
    text: String,
    query_scope: String,
}

#[derive(Serialize)]
struct MatchRuleResp {
    matched: bool,
}

/// Evaluates an exclusion rule against `text` using O(n) Rust matching.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_maintdb_matches_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: MatchRuleReq| {
            let rule = nexoid_maintdb::MaintenanceExclusion {
                scope: nexoid_maintdb::ExclusionScope::from_key(&req.scope),
                match_type: nexoid_maintdb::ExclusionMatchType::from_key(&req.match_type),
                pattern: req.pattern,
                enabled: req.enabled,
                ..Default::default()
            };
            MatchRuleResp {
                matched: nexoid_maintdb::matches_exclusion(
                    &rule,
                    &req.text,
                    nexoid_maintdb::ExclusionScope::from_key(&req.query_scope),
                ),
            }
        })
    }
}

#[derive(Deserialize)]
struct PathReq {
    path: String,
}

#[derive(Serialize)]
struct LoadDbResp {
    ok: bool,
    db: Option<nexoid_maintdb::MaintenanceDbSnapshot>,
}

/// Loads a maintenance database JSON file merged with built-in defaults.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_maintdb_load_file_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: PathReq| {
            match nexoid_maintdb::load_from_file(Path::new(&req.path)) {
                Ok(db) => LoadDbResp {
                    ok: true,
                    db: Some(db),
                },
                Err(_) => LoadDbResp { ok: false, db: None },
            }
        })
    }
}

#[derive(Deserialize)]
struct SerializeDbReq {
    db: nexoid_maintdb::MaintenanceDbSnapshot,
}

#[derive(Serialize)]
struct SerializeDbResp {
    ok: bool,
    json: String,
}

/// Serializes a maintenance database snapshot to schema-v1 pretty JSON.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_maintdb_serialize_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: SerializeDbReq| {
            match nexoid_maintdb::serialize_to_json(&req.db) {
                Ok(json) => SerializeDbResp { ok: true, json },
                Err(_) => SerializeDbResp {
                    ok: false,
                    json: String::new(),
                },
            }
        })
    }
}

/// Validates and summarizes a Nexoid Maintenance JSON backup file.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_maintdb_inspect_backup_json(
    req_json: *const c_char,
) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: PathReq| {
            nexoid_maintdb::inspect_backup_file(Path::new(&req.path))
        })
    }
}
