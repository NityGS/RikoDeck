//! C-ABI FFI bindings for `nexoid-resolver`.

use std::os::raw::c_char;
use std::path::Path;
use std::sync::atomic::{AtomicU8, Ordering};

use serde::{Deserialize, Serialize};

use crate::{cstr_to_str, run_json_ffi};

#[derive(Deserialize)]
struct ParseRulesReq {
    rules_json: String,
    home_dir: String,
}

/// Parses `assets/rules/rules.json` content into protected paths and curated rules.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_resolver_parse_rules_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: ParseRulesReq| {
            nexoid_resolver::parse_rules_json(&req.rules_json, &req.home_dir)
        })
    }
}

#[derive(Deserialize)]
struct IsProtectedReq {
    absolute_path: String,
    home_dir: String,
    appimage_root_dir: String,
    protected_paths: Vec<String>,
    allow_protected_system_paths: bool,
}

#[derive(Serialize)]
struct BoolResp {
    value: bool,
}

/// Checks whether a path is protected from modification/reset.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_resolver_is_protected_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: IsProtectedReq| BoolResp {
            value: nexoid_resolver::is_protected_path(
                &req.absolute_path,
                &req.home_dir,
                &req.appimage_root_dir,
                &req.protected_paths,
                req.allow_protected_system_paths,
            ),
        })
    }
}

/// Resolves heuristic XDG/KDE/dotfile paths for an application.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_resolver_heuristics_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: nexoid_resolver::ResolveHeuristicsReq| {
            nexoid_resolver::resolve_heuristics_paths(&req)
        })
    }
}

/// Resolves heuristic paths for a batch of applications using a single XDG snapshot.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_resolver_heuristics_batch_json(
    req_json: *const c_char,
) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(
            req_json,
            |req: nexoid_resolver::ResolveHeuristicsBatchReq| {
                nexoid_resolver::resolve_heuristics_batch(&req)
            },
        )
    }
}

#[derive(Deserialize)]
struct DedupReq {
    paths: Vec<nexoid_resolver::PathCandidate>,
}

/// Deduplicates and sorts resolved path candidates.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_resolver_dedup_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: DedupReq| {
            nexoid_resolver::deduplicate_and_sort_paths(req.paths)
        })
    }
}

/// Computes total byte size and item count under `path` without following symlinks.
///
/// # Safety
///
/// - `path` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
/// - `item_count`, if `Some`, must point to a valid, exclusively owned, aligned `i32`.
/// - `cancel_flag`, if `Some`, must point to a valid `uint8_t` / lock-free 1-byte
///   `std::atomic_bool` readable atomically for the duration of this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_compute_path_size(
    path: *const c_char,
    item_count: Option<&mut i32>,
    cancel_flag: Option<&AtomicU8>,
) -> i64 {
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(move || {
        // SAFETY: Caller guarantees `path` is null or valid NUL-terminated UTF-8.
        let Some(path_str) = (unsafe { cstr_to_str(path) }) else {
            if let Some(out) = item_count {
                *out = 0;
            }
            return 0;
        };

        let (bytes, count) = match cancel_flag {
            Some(flag) => nexoid_resolver::compute_path_size_with_flag(Path::new(path_str), || {
                flag.load(Ordering::Relaxed) != 0
            }),
            None => nexoid_resolver::compute_path_size(Path::new(path_str), None),
        };

        if let Some(out) = item_count {
            *out = count;
        }
        bytes
    }));
    result.unwrap_or(0)
}
