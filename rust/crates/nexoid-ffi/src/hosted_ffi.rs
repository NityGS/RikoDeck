//! C-ABI FFI bindings for `nexoid-hosted`.

use std::os::raw::c_char;

use serde::Deserialize;

use crate::run_json_ffi;

#[derive(Deserialize)]
struct LutrisYamlReq {
    yaml_content: String,
    yaml_path: String,
}

/// Classifies a desktop entry as a hosted app if applicable.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_hosted_detect_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: nexoid_hosted::HostedDetectReq| {
            nexoid_hosted::detect_and_classify(&req)
        })
    }
}

/// Resolves per-app storage paths for a hosted app.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_hosted_resolve_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: nexoid_hosted::HostedResolveReq| {
            nexoid_hosted::resolve_paths(&req)
        })
    }
}

/// Parses a Lutris per-game YAML file.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_hosted_parse_lutris_yaml_json(
    req_json: *const c_char,
) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: LutrisYamlReq| {
            nexoid_hosted::parse_lutris_game_yaml(&req.yaml_content, &req.yaml_path)
        })
    }
}
