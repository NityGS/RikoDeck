//! Single thin C-ABI static library bridging Nexoid's `#![forbid(unsafe_code)]`
//! Rust domain crates into `nexoid_core` (C++20 / Qt6) via Corrosion.
//!
//! All raw C pointer conversions are confined strictly to [`cstr_to_str`] and
//! [`nexoid_ffi_free_string`] in this module, following the `avoiding-unsafe-rust`
//! and `unsafe-rust-review` proof-obligation discipline.

use std::ffi::{CStr, CString};
use std::os::raw::c_char;

use serde::{Deserialize, Serialize};

mod appimg_ffi;
mod audit_ffi;
mod hosted_ffi;
mod maintdb_ffi;
mod orphans_ffi;
mod proc_ffi;
mod resolver_ffi;
mod storage_ffi;

pub use appimg_ffi::*;
pub use audit_ffi::*;
pub use hosted_ffi::*;
pub use maintdb_ffi::*;
pub use orphans_ffi::*;
pub use proc_ffi::*;
pub use resolver_ffi::*;
pub use storage_ffi::*;

/// Converts a borrowed, NUL-terminated UTF-8 C string pointer into `&str`.
///
/// # Safety
///
/// If `ptr` is non-null:
/// - `ptr` must point to a valid NUL-terminated byte sequence allocated as a
///   single object and readable for its entire length (including the NUL byte).
/// - The memory referenced by `ptr` must not be mutated for the duration of `'a`.
pub(crate) unsafe fn cstr_to_str<'a>(ptr: *const c_char) -> Option<&'a str> {
    if ptr.is_null() {
        return None;
    }
    // SAFETY: Caller guarantees `ptr` is non-null, valid for reads up to and
    // including the terminating NUL byte, and immutable for `'a`.
    let cstr = unsafe { CStr::from_ptr(ptr) };
    cstr.to_str().ok()
}

/// Transfers an owned UTF-8 string across FFI as a heap-allocated `CString`.
fn string_to_c_ptr(s: String) -> *mut c_char {
    let sanitized = if s.as_bytes().contains(&0) {
        s.replace('\0', "\u{FFFD}")
    } else {
        s
    };
    match CString::new(sanitized) {
        Ok(cs) => cs.into_raw(),
        Err(_) => std::ptr::null_mut(),
    }
}

/// Runs a JSON-in / JSON-out FFI handler while preventing panics from unwinding
/// across the `extern "C"` boundary.
///
/// # Safety
///
/// `req_json` must be null or a valid NUL-terminated UTF-8 C string readable
/// and immutable for the duration of this synchronous call.
pub(crate) unsafe fn run_json_ffi<Req, Resp, F>(req_json: *const c_char, handler: F) -> *mut c_char
where
    Req: for<'de> Deserialize<'de>,
    Resp: Serialize,
    F: FnOnce(Req) -> Resp + std::panic::UnwindSafe,
{
    let result = std::panic::catch_unwind(move || {
        // SAFETY: Propagated from caller's `# Safety` contract on `req_json`.
        let raw = unsafe { cstr_to_str(req_json) }?;
        let req: Req = serde_json::from_str(raw).ok()?;
        let resp = handler(req);
        serde_json::to_string(&resp).ok()
    });
    match result {
        Ok(Some(json)) => string_to_c_ptr(json),
        _ => std::ptr::null_mut(),
    }
}

/// Frees a UTF-8 C string previously returned by any `nexoid_*_json` function.
///
/// # Safety
///
/// `ptr` must either be null or a pointer returned by `string_to_c_ptr` from
/// this library that has not already been freed.
#[no_mangle]
pub unsafe extern "C" fn nexoid_ffi_free_string(ptr: *mut c_char) {
    if ptr.is_null() {
        return;
    }
    // SAFETY: Caller contract guarantees `ptr` came from `CString::into_raw`
    // inside this library and is freed at most once.
    drop(unsafe { CString::from_raw(ptr) });
}
