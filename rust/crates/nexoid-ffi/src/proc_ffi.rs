//! C-ABI FFI bindings for `nexoid-proc`.

use std::collections::HashMap;
use std::os::raw::c_char;

use serde::{Deserialize, Serialize};

use crate::run_json_ffi;

#[derive(Deserialize)]
struct ScanUserProcsReq {
    uid: u32,
    self_pid: i64,
    scan_appimage_env: bool,
}

#[derive(Deserialize)]
struct StatusForAppReq {
    procs: Vec<nexoid_proc::ProcEntry>,
    flatpak_pids: HashMap<String, Vec<i64>>,
    app: nexoid_proc::AppMatchReq,
}

#[derive(Deserialize)]
struct NameReq {
    name: String,
}

#[derive(Serialize)]
struct BoolResp {
    value: bool,
}

/// Scans `/proc` for all processes owned by `uid` (excluding `self_pid`).
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_proc_scan_user_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: ScanUserProcsReq| {
            nexoid_proc::scan_user_processes(req.uid, req.self_pid, req.scan_appimage_env)
        })
    }
}

/// Evaluates whether an application is currently running against a snapshot.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_proc_status_for_app_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: StatusForAppReq| {
            nexoid_proc::status_for_app(&req.procs, &req.flatpak_pids, &req.app)
        })
    }
}

/// Checks whether a process name is a protected KDE Plasma / desktop session binary.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_proc_is_critical_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: NameReq| BoolResp {
            value: nexoid_proc::is_critical_session_binary(&req.name),
        })
    }
}
