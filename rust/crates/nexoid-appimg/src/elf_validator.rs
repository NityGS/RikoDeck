//! Safe ELF / AppImage Type 1 & 2 / SquashFS binary validation and PNG/SVG checks.

use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;

use serde::{Deserialize, Serialize};

const MAX_SQUASHFS_SCAN_BYTES: usize = 2 * 1024 * 1024;

/// Recognized embedded/custom icon format.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum IconFormat {
    None,
    Png,
    Svg,
}

/// Typed validation error kind localized in C++ `AppImageManager`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AppImageErrorKind {
    None,
    NotRegularFile,
    TooSmall,
    OpenFailed,
    MissingElfHeader,
    MissingAppImageSignature,
}

/// Outcome of validating an `.AppImage` binary on disk.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct AppImageValidationResult {
    pub valid: bool,
    pub appimage_type: i32,
    pub error_kind: AppImageErrorKind,
}

/// Checks whether `data` starts with a valid 8-byte PNG signature and minimum IHDR length.
#[must_use]
pub fn is_valid_png_bytes(data: &[u8]) -> bool {
    const PNG_SIG: &[u8; 8] = b"\x89PNG\r\n\x1a\n";
    data.len() >= 24 && data.starts_with(PNG_SIG)
}

/// Checks whether `data` looks like an SVG document (contains `<svg` case-insensitively in first 4 KiB).
#[must_use]
pub fn is_valid_svg_bytes(data: &[u8]) -> bool {
    if data.len() < 16 {
        return false;
    }
    let head = &data[..data.len().min(4096)];
    head.windows(4).any(|w| w.eq_ignore_ascii_case(b"<svg"))
}

/// Detects whether raw icon bytes represent a PNG, SVG, or unrecognized payload.
#[must_use]
pub fn detect_icon_format(data: &[u8]) -> IconFormat {
    if is_valid_png_bytes(data) {
        IconFormat::Png
    } else if is_valid_svg_bytes(data) {
        IconFormat::Svg
    } else {
        IconFormat::None
    }
}

fn contains_squashfs_magic(buf: &[u8]) -> bool {
    buf.windows(4).any(|w| w == b"hsqs" || w == b"sqsh")
}

/// Validates an AppImage binary using safe slice/endian parsing (zero raw pointers).
#[must_use]
pub fn validate_appimage_file(file_path: &Path) -> AppImageValidationResult {
    let Ok(meta) = std::fs::metadata(file_path) else {
        return AppImageValidationResult {
            valid: false,
            appimage_type: 0,
            error_kind: AppImageErrorKind::NotRegularFile,
        };
    };
    if !meta.is_file() {
        return AppImageValidationResult {
            valid: false,
            appimage_type: 0,
            error_kind: AppImageErrorKind::NotRegularFile,
        };
    }
    let file_bytes = meta.len();
    if file_bytes < 64 {
        return AppImageValidationResult {
            valid: false,
            appimage_type: 0,
            error_kind: AppImageErrorKind::TooSmall,
        };
    }

    let Ok(mut file) = File::open(file_path) else {
        return AppImageValidationResult {
            valid: false,
            appimage_type: 0,
            error_kind: AppImageErrorKind::OpenFailed,
        };
    };

    let mut header = [0u8; 64];
    if file.read_exact(&mut header).is_err() || &header[0..4] != b"\x7fELF" {
        return AppImageValidationResult {
            valid: false,
            appimage_type: 0,
            error_kind: AppImageErrorKind::MissingElfHeader,
        };
    }

    // Standard AppImage Type 2 magic at offset 8: "AI\x02"
    if &header[8..11] == b"AI\x02" {
        return AppImageValidationResult {
            valid: true,
            appimage_type: 2,
            error_kind: AppImageErrorKind::None,
        };
    }
    // Legacy AppImage Type 1 magic at offset 8: "AI\x01"
    if &header[8..11] == b"AI\x01" {
        return AppImageValidationResult {
            valid: true,
            appimage_type: 1,
            error_kind: AppImageErrorKind::None,
        };
    }

    // Fallback for custom Type 2 AppImage runtimes (e.g. go-appimage) that omit AI\x02:
    // verify SquashFS superblock ("hsqs" / "sqsh") right after ELF64 LE section headers.
    if header[4] == 2 && header[5] == 1 {
        let shoff = u64::from_le_bytes(header[40..48].try_into().unwrap());
        let shentsize = u16::from_le_bytes(header[58..60].try_into().unwrap());
        let shnum = u16::from_le_bytes(header[60..62].try_into().unwrap());
        let table_bytes = u64::from(shentsize).saturating_mul(u64::from(shnum));
        if let Some(elf_end) = shoff.checked_add(table_bytes) {
            if elf_end >= 64
                && file_bytes >= 4
                && elf_end <= file_bytes - 4
                && file.seek(SeekFrom::Start(elf_end)).is_ok()
            {
                let mut sq_magic = [0u8; 4];
                if file.read_exact(&mut sq_magic).is_ok()
                    && (&sq_magic == b"hsqs" || &sq_magic == b"sqsh")
                {
                    return AppImageValidationResult {
                        valid: true,
                        appimage_type: 2,
                        error_kind: AppImageErrorKind::None,
                    };
                }
            }
        }
    }

    // Last-resort scan for `.AppImage` files with embedded SquashFS superblock near header.
    let ends_with_appimage = file_path
        .file_name()
        .and_then(|n| n.to_str())
        .is_some_and(|n| n.to_ascii_lowercase().ends_with(".appimage"));
    if ends_with_appimage && file.seek(SeekFrom::Start(0)).is_ok() {
        let scan_len = usize::try_from(file_bytes.min(MAX_SQUASHFS_SCAN_BYTES as u64))
            .unwrap_or(MAX_SQUASHFS_SCAN_BYTES);
        let mut head_buf = vec![0u8; scan_len];
        if let Ok(n) = file.read(&mut head_buf) {
            if contains_squashfs_magic(&head_buf[..n]) {
                return AppImageValidationResult {
                    valid: true,
                    appimage_type: 2,
                    error_kind: AppImageErrorKind::None,
                };
            }
        }
    }

    AppImageValidationResult {
        valid: false,
        appimage_type: 0,
        error_kind: AppImageErrorKind::MissingAppImageSignature,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use proptest::prelude::*;

    #[test]
    fn validates_type1_type2_and_go_appimage_elf() {
        let dir = std::env::temp_dir().join(format!("nexoid_appimg_test_{}", std::process::id()));
        let _ = std::fs::create_dir_all(&dir);

        let mut t2 = vec![0u8; 64];
        t2[0..4].copy_from_slice(b"\x7fELF");
        t2[4] = 2;
        t2[5] = 1;
        t2[8..11].copy_from_slice(b"AI\x02");
        let p2 = dir.join("ok.AppImage");
        std::fs::write(&p2, &t2).unwrap();
        let r2 = validate_appimage_file(&p2);
        assert!(r2.valid && r2.appimage_type == 2);

        let mut go = vec![0u8; 68];
        go[0..4].copy_from_slice(b"\x7fELF");
        go[4] = 2;
        go[5] = 1;
        go[40..48].copy_from_slice(&64u64.to_le_bytes());
        go[64..68].copy_from_slice(b"hsqs");
        let p_go = dir.join("go.bin");
        std::fs::write(&p_go, &go).unwrap();
        let r_go = validate_appimage_file(&p_go);
        assert!(r_go.valid && r_go.appimage_type == 2);

        let p_bad = dir.join("bad.AppImage");
        std::fs::write(&p_bad, vec![b'A'; 128]).unwrap();
        let r_bad = validate_appimage_file(&p_bad);
        assert!(!r_bad.valid && r_bad.error_kind == AppImageErrorKind::MissingElfHeader);

        let _ = std::fs::remove_dir_all(&dir);
    }

    proptest! {
        #[test]
        fn icon_detectors_never_panic(data in proptest::collection::vec(any::<u8>(), 0..512)) {
            let _ = detect_icon_format(&data);
        }
    }
}
