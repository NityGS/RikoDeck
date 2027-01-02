//! C-ABI FFI bindings for `nexoid-storage`.

use std::os::raw::c_char;
use std::path::Path;

use serde::Deserialize;

use crate::run_json_ffi;

#[derive(Deserialize)]
struct InspectReq {
    path: String,
    category: nexoid_storage::StorageCategory,
}

#[derive(Deserialize)]
struct FlatpakReq {
    flatpak_id: String,
    home_dir: String,
}

#[derive(Deserialize)]
struct AppImageReq {
    root_dir: String,
}

/// Inspects a single config file's keys/sections while redacting secrets.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_storage_inspect_config_json(
    req_json: *const c_char,
) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: InspectReq| {
            nexoid_storage::inspect_config_file_content(Path::new(&req.path), req.category)
        })
    }
}

/// Inspects a single file or directory (up to 2 levels deep).
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_storage_inspect_path_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: InspectReq| {
            nexoid_storage::inspect_path(Path::new(&req.path), req.category)
        })
    }
}

/// Deeply analyzes a Flatpak `~/.var/app/<id>` directory and override file.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_storage_analyze_flatpak_json(
    req_json: *const c_char,
) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: FlatpakReq| {
            nexoid_storage::analyze_flatpak_live(&req.flatpak_id, &req.home_dir)
        })
    }
}

/// Deeply analyzes an isolated AppImage storage directory.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_storage_analyze_appimage_json(
    req_json: *const c_char,
) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: AppImageReq| {
            nexoid_storage::analyze_appimage_live(&req.root_dir)
        })
    }
}
