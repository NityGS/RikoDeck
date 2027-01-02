//! C-ABI FFI bindings for `nexoid-orphans`.

use std::os::raw::c_char;

use crate::run_json_ffi;

/// Captures host Flatpak, `PATH`, `.desktop` stem, and `/proc` metadata.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_orphans_capture_env_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: nexoid_orphans::EnvCaptureReq| {
            nexoid_orphans::capture_environment_fs(&req)
        })
    }
}

/// Runs the 5-stage orphan leftover, dangling symlink, and broken launcher scan.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_orphans_scan_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: nexoid_orphans::OrphanScanReq| {
            nexoid_orphans::scan_orphans(&req)
        })
    }
}
