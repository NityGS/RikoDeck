//! Pure Safe Rust binary validator (ELF / AppImage Type 1 & 2 / SquashFS),
//! icon format detector (PNG / SVG), and streaming FIPS 180-4 SHA-256 hasher.
//!
//! Enforces `#![forbid(unsafe_code)]` with zero external crypto/ELF dependencies.
//!
//! # Quick Example
//!
//! ```
//! use nexoid_appimg::{sha256_bytes_hex, detect_icon_format, IconFormat};
//!
//! assert_eq!(
//!     sha256_bytes_hex(b"abc"),
//!     "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
//! );
//! assert_eq!(detect_icon_format(b"<svg xmlns='http://www.w3.org/2000/svg'></svg>"), IconFormat::Svg);
//! ```

#![forbid(unsafe_code)]

pub mod elf_validator;
pub mod sha256;

pub use elf_validator::{
    detect_icon_format, is_valid_png_bytes, is_valid_svg_bytes, validate_appimage_file,
    AppImageErrorKind, AppImageValidationResult, IconFormat,
};
pub use sha256::{compute_file_sha256, sha256_bytes_hex, Sha256, Sha256FileError};
