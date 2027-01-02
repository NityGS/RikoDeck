//! Secret-redacting config file parsers (JSON, JSONC, XML, INI/rc, TOML, Flatpak overrides).

use std::collections::HashSet;
use std::fs::File;
use std::io::Read;
use std::path::Path;

use serde_json::Value;

use crate::model::{ConfigSummaryData, StorageCategory};

const MAX_INSPECT_FILE_BYTES: u64 = 256 * 1024;

/// Returns `true` if a config key name likely stores credentials or session secrets.
#[must_use]
pub fn is_sensitive_key_name(key: &str) -> bool {
    let low = key.to_ascii_lowercase();
    const NEEDLES: &[&str] = &[
        "password",
        "passwd",
        "secret",
        "token",
        "cookie",
        "apikey",
        "api_key",
        "api-key",
        "auth",
        "credential",
        "private_key",
        "privatekey",
        "passphrase",
        "access_key",
        "refresh",
        "bearer",
        "session_id",
        "sessionid",
    ];
    NEEDLES.iter().any(|n| low.contains(n))
}

/// Returns `true` if a filename denotes a credential, token, cookie, or keyring store.
#[must_use]
pub fn is_sensitive_file_name(name: &str) -> bool {
    let low = name.to_ascii_lowercase();
    low.contains("token")
        || low.contains("cookie")
        || low.contains("secret")
        || low.contains("credential")
        || low.contains("password")
        || low.contains("wallet")
        || low.contains("keyring")
        || low == "logins.json"
        || low == "login data"
        || low == ".netrc"
}

/// Returns `true` if a filename looks like a wallet or encrypted keyring file.
#[must_use]
pub fn is_wallet_or_keyring_file(name: &str) -> bool {
    let low = name.to_ascii_lowercase();
    low.ends_with(".kwl")
        || low.ends_with(".salt")
        || low.contains("keyring")
        || low.contains("wallet")
}

/// Returns `true` if a filename is a SQLite/database file.
#[must_use]
pub fn is_database_file(name: &str) -> bool {
    let low = name.to_ascii_lowercase();
    low.ends_with(".db") || low.ends_with(".sqlite") || low.ends_with(".sqlite3")
}

/// Returns `true` if a filename matches common structured text configuration formats.
#[must_use]
pub fn is_config_like_file(name: &str) -> bool {
    let low = name.to_ascii_lowercase();
    low.ends_with(".conf")
        || low.ends_with(".ini")
        || low.ends_with(".json")
        || low.ends_with(".jsonc")
        || low.ends_with(".toml")
        || low.ends_with(".yaml")
        || low.ends_with(".yml")
        || low.ends_with(".cfg")
        || low.ends_with(".xml")
        || low.ends_with("rc")
        || low == "prefs"
        || low == "keyfile"
}

/// Heuristic binary-payload check inspecting up to the first 4 KiB.
#[must_use]
pub fn looks_binary(data: &[u8]) -> bool {
    let slice = &data[..data.len().min(4096)];
    let mut non_printable = 0usize;
    for &c in slice {
        if c == 0 {
            return true;
        }
        if c < 0x09 || (c > 0x0d && c < 0x20) {
            non_printable += 1;
        }
    }
    !slice.is_empty() && (non_printable * 10 > slice.len())
}

/// Strips `//` line comments and `/* ... */` block comments from JSONC bytes
/// while preserving string literals and backslash escapes intact.
#[must_use]
pub fn strip_json_comments(raw: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(raw.len());
    let mut in_string = false;
    let mut escape = false;
    let mut in_line_comment = false;
    let mut in_block_comment = false;
    let mut i = 0usize;

    while i < raw.len() {
        let c = raw[i];
        let next = raw.get(i + 1).copied().unwrap_or(0);

        if in_line_comment {
            if c == b'\n' {
                in_line_comment = false;
                out.push(c);
            }
            i += 1;
            continue;
        }
        if in_block_comment {
            if c == b'*' && next == b'/' {
                in_block_comment = false;
                i += 2;
            } else {
                i += 1;
            }
            continue;
        }
        if in_string {
            out.push(c);
            if escape {
                escape = false;
            } else if c == b'\\' {
                escape = true;
            } else if c == b'"' {
                in_string = false;
            }
            i += 1;
            continue;
        }
        if c == b'"' {
            in_string = true;
            out.push(c);
            i += 1;
            continue;
        }
        if c == b'/' && next == b'/' {
            in_line_comment = true;
            i += 2;
            continue;
        }
        if c == b'/' && next == b'*' {
            in_block_comment = true;
            i += 2;
            continue;
        }
        out.push(c);
        i += 1;
    }
    out
}

/// Extracts top-level non-sensitive keys from JSON or JSONC bytes.
#[must_use]
pub fn summarize_json_bytes(data: &[u8]) -> ConfigSummaryData {
    let parsed = serde_json::from_slice::<Value>(data)
        .or_else(|_| serde_json::from_slice::<Value>(&strip_json_comments(data)));
    let Ok(Value::Object(obj)) = parsed else {
        return ConfigSummaryData::Empty;
    };

    let mut keys = Vec::new();
    let mut redacted_count = 0usize;
    for k in obj.keys() {
        if is_sensitive_key_name(k) {
            redacted_count += 1;
        } else {
            keys.push(k.clone());
        }
    }
    keys.sort_by_key(|a| a.to_lowercase());
    if keys.is_empty() && redacted_count == 0 {
        return ConfigSummaryData::Empty;
    }
    ConfigSummaryData::JsonKeys {
        keys,
        redacted_count,
    }
}

fn extract_xml_name_attr(tag_body: &str) -> Option<String> {
    let bytes = tag_body.as_bytes();
    let mut i = 0usize;
    while i < bytes.len() {
        while i < bytes.len() && bytes[i].is_ascii_whitespace() {
            i += 1;
        }
        let key_start = i;
        while i < bytes.len()
            && !bytes[i].is_ascii_whitespace()
            && bytes[i] != b'='
            && bytes[i] != b'/'
        {
            i += 1;
        }
        let key = &tag_body[key_start..i];
        while i < bytes.len() && bytes[i].is_ascii_whitespace() {
            i += 1;
        }
        if i >= bytes.len() || bytes[i] != b'=' {
            while i < bytes.len() && !bytes[i].is_ascii_whitespace() {
                i += 1;
            }
            continue;
        }
        i += 1; // skip '='
        while i < bytes.len() && bytes[i].is_ascii_whitespace() {
            i += 1;
        }
        if i >= bytes.len() {
            break;
        }
        let val = if bytes[i] == b'"' || bytes[i] == b'\'' {
            let quote = bytes[i];
            i += 1;
            let val_start = i;
            while i < bytes.len() && bytes[i] != quote {
                i += 1;
            }
            let slice = &tag_body[val_start..i];
            if i < bytes.len() {
                i += 1;
            }
            slice
        } else {
            let val_start = i;
            while i < bytes.len() && !bytes[i].is_ascii_whitespace() && bytes[i] != b'/' {
                i += 1;
            }
            &tag_body[val_start..i]
        };
        if key == "name" {
            let trimmed = val.trim();
            if !trimmed.is_empty() {
                return Some(trimmed.to_string());
            }
        }
    }
    None
}

/// Scans an XML settings document for its root element and non-sensitive setting names.
#[must_use]
pub fn summarize_xml_bytes(data: &[u8]) -> ConfigSummaryData {
    let text = String::from_utf8_lossy(data);
    let bytes = text.as_bytes();
    let mut i = 0usize;
    let mut root_name = String::new();
    let mut setting_names = Vec::new();
    let mut seen = HashSet::new();
    let mut elements = 0usize;

    while i < bytes.len() && elements < 800 {
        let Some(rel_lt) = bytes[i..].iter().position(|&b| b == b'<') else {
            break;
        };
        i += rel_lt + 1;
        if i >= bytes.len() {
            break;
        }
        if bytes[i..].starts_with(b"!--") {
            if let Some(end) = text[i..].find("-->") {
                i += end + 3;
                continue;
            }
            break;
        }
        if bytes[i] == b'?' || bytes[i] == b'!' || bytes[i] == b'/' {
            if let Some(rel_gt) = bytes[i..].iter().position(|&b| b == b'>') {
                i += rel_gt + 1;
                continue;
            }
            break;
        }

        // Find matching '>' respecting quoted attribute values.
        let tag_start = i;
        let mut quote: Option<u8> = None;
        while i < bytes.len() {
            let b = bytes[i];
            if let Some(q) = quote {
                if b == q {
                    quote = None;
                }
            } else if b == b'"' || b == b'\'' {
                quote = Some(b);
            } else if b == b'>' {
                break;
            }
            i += 1;
        }
        if i >= bytes.len() {
            break;
        }
        let tag_content = &text[tag_start..i];
        i += 1;

        let tag_end = tag_content
            .find(|c: char| c.is_whitespace() || c == '/')
            .unwrap_or(tag_content.len());
        let tag = &tag_content[..tag_end];
        if tag.is_empty() {
            continue;
        }
        elements += 1;

        if root_name.is_empty() {
            root_name = tag.to_string();
            continue;
        }

        let attr_part = &tag_content[tag_end..];
        if let Some(attr_name) = extract_xml_name_attr(attr_part) {
            if !is_sensitive_key_name(&attr_name) && seen.insert(attr_name.clone()) {
                setting_names.push(attr_name);
            }
        } else if setting_names.len() < 6
            && tag.len() >= 3
            && tag != "Properties"
            && tag != "Item"
            && !is_sensitive_key_name(tag)
            && seen.insert(tag.to_string())
        {
            setting_names.push(tag.to_string());
        }
    }

    if root_name.is_empty() {
        return ConfigSummaryData::Empty;
    }
    ConfigSummaryData::Xml {
        root: root_name,
        settings: setting_names,
    }
}

fn truncate_directive_val(val: &str) -> String {
    let mut chars = val.chars();
    let head: String = chars.by_ref().take(57).collect();
    if chars.count() > 3 {
        format!("{head}…")
    } else {
        val.to_string()
    }
}

/// Summarizes INI, KDE `*rc`, `.conf`, TOML, or Flatpak override text bytes.
#[must_use]
pub fn summarize_ini_or_toml_bytes(data: &[u8], is_flatpak_override: bool) -> ConfigSummaryData {
    let text = String::from_utf8_lossy(data);
    let mut sections = Vec::new();
    let mut keys = Vec::new();
    let mut safe_overrides = Vec::new();
    let mut seen_sections = HashSet::new();
    let mut seen_keys = HashSet::new();
    let mut redacted_count = 0usize;

    for raw_line in text.split('\n') {
        let line = raw_line.trim();
        if line.is_empty() || line.starts_with('#') || line.starts_with(';') {
            continue;
        }
        if line.starts_with('[') && line.ends_with(']') && line.len() >= 2 {
            let sec = line[1..line.len() - 1].trim();
            if !sec.is_empty() && seen_sections.insert(sec.to_string()) {
                sections.push(format!("[{sec}]"));
            }
            continue;
        }
        let Some((k_raw, v_raw)) = line.split_once('=') else {
            continue;
        };
        let mut key = k_raw.trim();
        if key.is_empty() {
            continue;
        }
        if let Some(bracket) = key.find('[') {
            if bracket > 0 {
                key = &key[..bracket];
            }
        }
        if key.is_empty() {
            continue;
        }
        if is_sensitive_key_name(key) {
            redacted_count += 1;
            continue;
        }
        if is_flatpak_override
            && matches!(
                key,
                "filesystems" | "sockets" | "devices" | "shared" | "talk-name" | "own-name"
            )
        {
            let val = truncate_directive_val(v_raw.trim());
            safe_overrides.push(format!("{key}={val}"));
        }
        if seen_keys.insert(key.to_string()) {
            keys.push(key.to_string());
        }
    }

    if is_flatpak_override && !safe_overrides.is_empty() {
        return ConfigSummaryData::FlatpakPermissions {
            directives: safe_overrides,
        };
    }
    if sections.is_empty() && keys.is_empty() && redacted_count == 0 {
        return ConfigSummaryData::Empty;
    }
    ConfigSummaryData::IniToml {
        sections,
        keys,
        redacted_count,
    }
}

/// Safely reads and summarizes a structured config file without exposing secrets.
#[must_use]
pub fn inspect_config_file_content(
    file_path: &Path,
    category: StorageCategory,
) -> ConfigSummaryData {
    let Ok(meta) = std::fs::symlink_metadata(file_path) else {
        return ConfigSummaryData::Empty;
    };
    if !meta.file_type().is_file()
        || meta.file_type().is_symlink()
        || meta.len() == 0
        || meta.len() > MAX_INSPECT_FILE_BYTES
    {
        return ConfigSummaryData::Empty;
    }

    let Some(name) = file_path.file_name().and_then(|n| n.to_str()) else {
        return ConfigSummaryData::Empty;
    };
    if is_sensitive_file_name(name) || is_wallet_or_keyring_file(name) || is_database_file(name) {
        return ConfigSummaryData::Empty;
    }

    let is_override = category == StorageCategory::FlatpakOverride;
    if !is_override && !is_config_like_file(name) {
        return ConfigSummaryData::Empty;
    }

    let Ok(f) = File::open(file_path) else {
        return ConfigSummaryData::Empty;
    };
    let mut data = Vec::new();
    if f.take(MAX_INSPECT_FILE_BYTES).read_to_end(&mut data).is_err() {
        return ConfigSummaryData::Empty;
    }
    if data.is_empty() || looks_binary(&data) {
        return ConfigSummaryData::Empty;
    }

    let low = name.to_ascii_lowercase();
    if low.ends_with(".json") || low.ends_with(".jsonc") {
        summarize_json_bytes(&data)
    } else if low.ends_with(".xml") {
        summarize_xml_bytes(&data)
    } else {
        summarize_ini_or_toml_bytes(&data, is_override)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use proptest::prelude::*;

    #[test]
    fn redacts_ini_jsonc_and_parses_xml() {
        let ini = b"[MainWindow]\nMode=check\nApiToken=secret\nPassword=hunter2\n";
        assert_eq!(
            summarize_ini_or_toml_bytes(ini, false),
            ConfigSummaryData::IniToml {
                sections: vec!["[MainWindow]".into()],
                keys: vec!["Mode".into()],
                redacted_count: 2,
            }
        );

        let xml = b"<roblox version=\"4\"><Item class=\"UserGameSettings\"><Properties><int name=\"FramerateCap\">144</int><float name=\"MasterVolume\">0.8</float></Properties></Item></roblox>";
        assert_eq!(
            summarize_xml_bytes(xml),
            ConfigSummaryData::Xml {
                root: "roblox".into(),
                settings: vec!["FramerateCap".into(), "MasterVolume".into()],
            }
        );
    }

    proptest! {
        #[test]
        fn parsers_never_panic_on_arbitrary_bytes(bytes in proptest::collection::vec(any::<u8>(), 0..512)) {
            let _ = summarize_json_bytes(&bytes);
            let _ = summarize_xml_bytes(&bytes);
            let _ = summarize_ini_or_toml_bytes(&bytes, false);
        }
    }
}
