//! C-ABI FFI bindings for `nexoid-audit`.

use std::os::raw::c_char;
use std::path::Path;

use serde::{Deserialize, Serialize};

use crate::run_json_ffi;

#[derive(Deserialize)]
struct AuditScriptReq {
    pkgver: String,
    script_path: String,
    script_content: String,
}

/// Audits a shell script and returns a JSON array of findings.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for
/// the duration of this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_audit_script_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: AuditScriptReq| {
            nexoid_audit::audit_script(&req.pkgver, &req.script_path, &req.script_content)
        })
    }
}

#[derive(Deserialize)]
struct AuditEntryReq {
    pkgver: String,
    pkg_name: String,
    entry_path: String,
    mode: u32,
    type_flag: u8,
    link_target: Option<String>,
}

/// Audits a single TAR archive entry and returns a JSON array of findings.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for
/// the duration of this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_audit_entry_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: AuditEntryReq| {
            nexoid_audit::audit_archive_entry_with_link(
                &req.pkgver,
                &req.pkg_name,
                &req.entry_path,
                req.mode,
                req.type_flag,
                req.link_target.as_deref(),
            )
        })
    }
}

#[derive(Deserialize)]
struct AuditArchiveReq {
    archive_path: String,
    pkgver: String,
    repo_url: String,
    repo_rsa_signed: bool,
    require_sig2: bool,
}

/// Streams and audits a `.xbps` Zstd-TAR archive and returns a JSON report.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for
/// the duration of this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_audit_archive_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: AuditArchiveReq| {
            nexoid_audit::audit_archive_file(
                Path::new(&req.archive_path),
                &req.pkgver,
                &req.repo_url,
                req.repo_rsa_signed,
                req.require_sig2,
            )
        })
    }
}

#[derive(Deserialize)]
struct LocateArchiveReq {
    pkgver: String,
    arch: String,
    repo_url: String,
    cache_dir: String,
}

#[derive(Serialize)]
struct LocateArchiveResp {
    path: Option<String>,
}

/// Locates a `.xbps` package archive on disk, returning `{"path": "..."}`.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string alive for
/// the duration of this call.
#[no_mangle]
pub unsafe extern "C" fn nexoid_locate_archive_json(req_json: *const c_char) -> *mut c_char {
    // SAFETY: Precondition delegated to caller.
    unsafe {
        run_json_ffi(req_json, |req: LocateArchiveReq| LocateArchiveResp {
            path: nexoid_audit::locate_package_archive(
                &req.pkgver,
                &req.arch,
                &req.repo_url,
                &req.cache_dir,
            )
            .map(|p| p.to_string_lossy().into_owned()),
        })
    }
}
