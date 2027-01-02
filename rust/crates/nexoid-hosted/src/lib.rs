//! Pure Safe Rust launcher-hosted app detection and storage resolver for Nexoid.
//!
//! Enforces `#![forbid(unsafe_code)]`, parses Steam `libraryfolders.vdf` /
//! `appmanifest_*.acf`, Lutris YAML, Heroic JSON, Bottles, Prism Launcher,
//! Web App / PWA descriptors, and scans Wine/Proton prefixes with strict
//! symlink-escape protection.
//!
//! # Quick Example
//!
//! ```
//! use nexoid_hosted::{parse_steam_manifest_install_dir, parse_lutris_game_yaml};
//!
//! let acf = "\"AppState\"\n{\n\t\"installdir\"\t\"Among Us\"\n}\n";
//! assert_eq!(parse_steam_manifest_install_dir(acf), "Among Us");
//! let lutris = parse_lutris_game_yaml("game:\n  exe: '/home/u/Games/Foo/foo.exe'\n", "/tmp/a.yml");
//! assert_eq!(lutris.install_dir, "/home/u/Games/Foo");
//! ```

#![forbid(unsafe_code)]

pub mod detect;
pub mod model;
pub mod parsers;
pub mod resolve;
pub mod wine;

pub use detect::detect_and_classify;
pub use resolve::resolve_paths;
pub use model::{
    HeroicGameMeta, HostedDetectReq, HostedDetectResp, HostedKind, HostedNoteKind,
    HostedPathCategory, HostedPathEntry, HostedPlatformKind, HostedResolveReq, HostedResolveResp,
    LutrisGameMeta,
};
pub use parsers::{
    discover_steam_libraries, discover_steam_roots, find_heroic_game_meta,
    find_steam_game_install_dir, parse_lutris_game_yaml, parse_steam_library_folders_vdf,
    parse_steam_manifest_install_dir,
};
pub use wine::scan_wine_prefix_user_data;
