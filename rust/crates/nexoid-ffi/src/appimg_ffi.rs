//! C-ABI FFI bindings for `nexoid-appimg`.

use std::os::raw::c_char;
use std::path::Path;

use serde::{Deserialize, Serialize};

use crate::run_json_ffi;

#[derive(Deserialize)]
struct PathReq {
    path: String,
}

#[derive(Serialize)]
struct Sha256Resp {
    ok: bool,
    sha256: String,
    error: Option<nexoid_appimg::Sha256FileError>,
}

/// Validates an AppImage binary (ELF header, Type 1/2 magic, or SquashFS payload).
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_appimg_validate_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: PathReq| {
            nexoid_appimg::validate_appimage_file(Path::new(&req.path))
        })
    }
}

/// Computes the streaming FIPS 180-4 SHA-256 hex digest of a file on disk.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_appimg_sha256_file_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: PathReq| {
            match nexoid_appimg::compute_file_sha256(Path::new(&req.path)) {
                Ok(sha256) => Sha256Resp {
                    ok: true,
                    sha256,
                    error: None,
                },
                Err(err) => Sha256Resp {
                    ok: false,
                    sha256: String::new(),
                    error: Some(err),
                },
            }
        })
    }
}

/// Detects icon format from raw bytes without JSON encoding (`0` = None, `1` = PNG, `2` = SVG).
///
/// # Safety
///
/// If `len > 0`, `data` must be non-null and valid for reading `len` contiguous
/// bytes for the duration of this synchronous call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_appimg_detect_icon(data: *const u8, len: usize) -> u8 {
    if data.is_null() || len == 0 {
        return 0;
    }
    // SAFETY: Caller guarantees `data` is non-null and readable for `len` bytes.
    let slice = unsafe { std::slice::from_raw_parts(data, len) };
    match nexoid_appimg::detect_icon_format(slice) {
        nexoid_appimg::IconFormat::None => 0,
        nexoid_appimg::IconFormat::Png => 1,
        nexoid_appimg::IconFormat::Svg => 2,
    }
}
