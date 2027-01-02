//! Pure Safe Rust `/proc` scanner and running-application process matcher.
//!
//! Enforces `#![forbid(unsafe_code)]`, reads `/proc/<pid>/{comm,exe,cmdline,environ}`
//! using `std::os::unix::fs::MetadataExt::uid()` with zero raw `libc` calls,
//! and filters out non-game helper processes (file managers, editors, Steam
//! client/webhelper, `fossilize_replay`, `wineserver`, etc.).
//!
//! # Quick Example
//!
//! ```
//! use nexoid_proc::{is_critical_session_binary, status_for_app, AppMatchReq, ProcEntry};
//! use std::collections::HashMap;
//!
//! assert!(is_critical_session_binary("plasmashell"));
//! let procs = vec![ProcEntry { pid: 42, comm_lower: "kate".into(), exe_base_lower: "kate".into(), ..Default::default() }];
//! let req = AppMatchReq { binary_name: "kate".into(), ..Default::default() };
//! let st = status_for_app(&procs, &HashMap::new(), &req);
//! assert!(st.running && st.pids == vec![42]);
//! ```

#![forbid(unsafe_code)]

pub mod matcher;
pub mod model;
pub mod scanner;

pub use matcher::{
    is_browser_process_name, is_critical_session_binary, is_non_game_helper_process,
    status_for_app,
};
pub use model::{AppMatchReq, AppOriginKind, HostedKind, ProcEntry, RunningStatusResp};
pub use scanner::{collect_user_running_process_names, scan_user_processes};
