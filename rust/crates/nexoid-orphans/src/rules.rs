//! System-owned XDG exclusions, stem normalization, `SoftwareIndex`, and stub checks.

use std::collections::HashSet;
use std::fs::File;
use std::io::Read;
use std::path::{Path, PathBuf};

use crate::model::{EnvSnapshotData, InstalledAppRef};

fn compact_alnum(s: &str) -> String {
    s.chars()
        .filter(|c| c.is_alphanumeric())
        .flat_map(char::to_lowercase)
        .collect()
}

fn strip_trailing_major_digit(s: &str) -> &str {
    if s.chars().count() > 4 && (s.ends_with('5') || s.ends_with('6')) {
        &s[..s.len() - 1]
    } else {
        s
    }
}

fn is_generic_flatpak_tail(tail: &str) -> bool {
    matches!(
        tail,
        "client"
            | "studio"
            | "desktop"
            | "app"
            | "gui"
            | "browser"
            | "player"
            | "editor"
            | "viewer"
            | "launcher"
            | "manager"
    )
}

/// Pre-indexed `O(1)` lookup table across installed apps, XBPS packages,
/// Flatpaks, `PATH` executables, desktop stems, and live user processes.
pub struct SoftwareIndex {
    exact_names: HashSet<String>,
    compact_names: HashSet<String>,
    dash_prefixes: HashSet<String>,
}

impl SoftwareIndex {
    fn add_token(&mut self, raw: &str) {
        let low = raw.trim().to_lowercase();
        if low.chars().count() < 2 {
            return;
        }
        let no_ver = strip_trailing_major_digit(&low).to_string();
        if no_ver != low {
            self.exact_names.insert(no_ver);
        }
        let compact = compact_alnum(&low);
        if compact.chars().count() >= 4 {
            let compact_no_ver = strip_trailing_major_digit(&compact).to_string();
            if compact_no_ver.chars().count() >= 4 {
                self.compact_names.insert(compact_no_ver);
            }
            self.compact_names.insert(compact);
        }
        self.exact_names.insert(low);
    }

    fn add_reverse_dns_id(&mut self, id: &str) {
        let low = id.trim().to_lowercase();
        if low.is_empty() {
            return;
        }
        self.add_token(&low);
        let parts: Vec<&str> = low.split('.').filter(|p| !p.is_empty()).collect();
        if parts.len() >= 2 {
            let last = parts[parts.len() - 1];
            if last.chars().count() >= 3 && !is_generic_flatpak_tail(last) {
                self.add_token(last);
            } else if parts.len() >= 3 {
                let parent = parts[parts.len() - 2];
                if parent.chars().count() >= 3 {
                    self.add_token(parent);
                }
            }
            if parts.len() >= 3 && last.chars().count() >= 3 {
                let parent = parts[parts.len() - 2];
                if parent.chars().count() >= 3 && parent != "github" && parent != "gitlab" {
                    self.add_token(parent);
                }
            }
        }
    }

    fn add_xbps_package(&mut self, pkg: &str) {
        let low = pkg.trim().to_lowercase();
        if low.is_empty() {
            return;
        }
        self.add_token(&low);
        const PKG_SUFFIXES: &[&str] = &[
            "-devel", "-libs", "-common", "-data", "-gui", "-gtk", "-qt6", "-qt5", "-qt", "-kde",
            "-cli", "-bin", "-shell", "-desktop",
        ];
        for suf in PKG_SUFFIXES {
            if low.len() > suf.len() + 2 && low.ends_with(suf) {
                self.add_token(&low[..low.len() - suf.len()]);
            }
        }
        if let Some(dash) = low.find('-') {
            if dash >= 4 {
                self.dash_prefixes.insert(low[..dash].to_string());
            }
        }
    }

    /// Builds an index from installed desktop apps and host environment metadata.
    #[must_use]
    pub fn build(installed_apps: &[InstalledAppRef], env: &EnvSnapshotData) -> Self {
        let mut idx = Self {
            exact_names: HashSet::new(),
            compact_names: HashSet::new(),
            dash_prefixes: HashSet::new(),
        };
        for exe in &env.installed_executables {
            idx.add_token(exe);
        }
        for pkg in &env.installed_xbps_packages {
            idx.add_xbps_package(pkg);
        }
        for stem in &env.all_desktop_stems {
            idx.add_reverse_dns_id(stem);
        }
        for fp in &env.installed_flatpak_ids {
            idx.add_reverse_dns_id(fp);
        }
        for proc_name in &env.running_process_names {
            idx.add_token(proc_name);
        }
        for app in installed_apps {
            idx.add_reverse_dns_id(&app.desktop_id);
            idx.add_token(&app.binary_name);
            idx.add_token(&app.name);
            idx.add_reverse_dns_id(&app.flatpak_id);
            idx.add_token(&app.appimage_slug);
            idx.add_xbps_package(&app.xbps_package);
            idx.add_token(&app.startup_wm_class);
        }
        idx
    }

    /// Returns `true` if `stem` matches any installed package, app, binary, or process.
    #[must_use]
    pub fn matches(&self, stem: &str) -> bool {
        if stem.chars().count() < 2 {
            return true;
        }
        let low = stem.to_lowercase();
        if self.exact_names.contains(&low) {
            return true;
        }
        let no_ver = strip_trailing_major_digit(&low);
        if no_ver != low && self.exact_names.contains(no_ver) {
            return true;
        }
        let compact = compact_alnum(&low);
        if compact.chars().count() >= 4 && self.compact_names.contains(&compact) {
            return true;
        }
        let compact_no_ver = strip_trailing_major_digit(&compact);
        if compact_no_ver.chars().count() >= 4 && self.compact_names.contains(compact_no_ver) {
            return true;
        }
        if low.chars().count() >= 4 && self.dash_prefixes.contains(&low) {
            return true;
        }
        if let Some(tail) = low.rsplit('.').next() {
            if low.contains('.')
                && tail.chars().count() >= 3
                && !is_generic_flatpak_tail(tail)
                && self.exact_names.contains(tail)
            {
                return true;
            }
        }
        false
    }
}

/// Returns `true` if `entry_name` is a known core KDE/Plasma/Void/XDG system entry.
#[must_use]
pub fn is_system_owned_entry(entry_name: &str) -> bool {
    let low = entry_name.to_lowercase();
    let exact = matches!(
        low.as_str(),
        "kde"
            | "kdedefaults"
            | "kdeglobals"
            | "kglobalshortcutsrc"
            | "kglobalshortcutsstaterc"
            | "kconf_update"
            | "kconf_updaterc"
            | "kio"
            | "kiorc"
            | "kiostaterc"
            | "kioexec"
            | "kioworker"
            | "kcookiejar"
            | "knewstuff3"
            | "kpackage"
            | "kservices5"
            | "kservices6"
            | "knotifications5"
            | "knotifications6"
            | "ktimezonedrc"
            | "ktrashrc"
            | "krunner"
            | "krunnerrc"
            | "klipper"
            | "kickerstaterc"
            | "ksmserverrc"
            | "ksmserver-logout-greeter"
            | "ksplash"
            | "ksplashrc"
            | "ksvg-elements"
            | "kcmshell6"
            | "kcminputrc"
            | "khotkeysrc"
            | "klaunchrc"
            | "kservicemenurc"
            | "kuriikwsfilterrc"
            | "kfontinst"
            | "kxkb"
            | "kxkbrc"
            | "breeze"
            | "breezerc"
            | "oxygen"
            | "aurorae"
            | "color-schemes"
            | "cursors"
            | "drkonqi"
            | "baloo"
            | "baloofilerc"
            | "baloofileinformationrc"
            | "bluedevilglobalrc"
            | "powerdevilrc"
            | "powermanagementprofilesrc"
            | "session"
            | "autostart"
            | "autostart-scripts"
            | "environment.d"
            | "menus"
            | "applications"
            | "icons"
            | "icon-cache.kcache"
            | "trash"
            | "flatpak"
            | "thumbnails"
            | "appstream"
            | "libaccounts-glib"
            | "libkunitconversion"
            | "org.kde.unitconversion"
            | "kxmlgui5"
            | "kxmlgui6"
            | "mime"
            | "mimeapps.list"
            | "xdg-user-dirs"
            | "wallpaper"
            | "wallpapers"
            | "fonts"
            | "themes"
            | "sounds"
            | "color"
            | "icc"
            | "locale"
            | "man"
            | "info"
            | "doc"
            | "emaildefaults"
            | "emailidentities"
            | "pki"
            | "nssdb"
            | "keyrings"
            | "ca-certificates"
            | "gvfs-metadata"
            | "dbus-1"
            | "systemd"
            | "runit"
            | "sddm"
            | "pipewire"
            | "wireplumber"
            | "pulse"
            | "alsa"
            | "asound.state"
            | "nvidia"
            | "vulkan"
            | "wayland"
            | "xorg"
            | "dconf"
            | "glib-2.0"
            | "gio"
            | "gstreamer-1.0"
            | "ibus"
            | "fcitx"
            | "fcitx5"
            | "xsettingsd"
            | "fontconfig"
            | "qtproject.conf"
            | "trolltech.conf"
            | "qtlocation"
            | "gtk-3.0"
            | "gtk-4.0"
            | "gtk-2.0"
            | "gtkrc"
            | "gtkrc-2.0"
            | "fish"
            | "bash"
            | "bash-completion"
            | "zsh"
            | "bash_history"
            | "zsh_history"
            | "sh_history"
            | "lesshst"
            | "python_history"
            | "node_repl_history"
            | "sqlite_history"
            | "gdb_history"
            | "user-dirs.dirs"
            | "user-dirs.locale"
            | "recently-used.xbel"
            | "plasma-autostart-boot-id"
            | "antigravity"
            | "nix"
            | "log"
    );
    if exact {
        return true;
    }

    const PREFIXES: &[&str] = &[
        "plasma",
        "kwin",
        "kded",
        "kscreen",
        "kactivitymanagerd",
        "kwallet",
        "ksycoca",
        "kcm_",
        "org.kde.",
        "polkit-kde",
        "xdg-desktop-portal",
        "mesa_shader_cache",
        "qtshadercache",
        "qt_compose_cache",
        "event-sound-cache",
        "user-places.xbel",
        "recently-used.xbel",
        "startupconfig",
        "gtk-",
    ];
    PREFIXES.iter().any(|p| low.starts_with(p))
}

/// Normalizes an XDG filename into a canonical app stem for matching.
#[must_use]
pub fn normalize_stem(entry_name: &str) -> String {
    let mut s = entry_name.trim().to_lowercase();
    if let Some(rest) = s.strip_prefix("userfeedback.") {
        s = rest.to_string();
    }
    while s.ends_with('~') && s.len() > 3 {
        s.pop();
    }
    const TEMP_SUFFIXES: &[&str] = &[
        ".tbcache", ".kcache", ".orig", ".lock", ".bak", ".old", ".tmp", ".new",
    ];
    for suf in TEMP_SUFFIXES {
        if s.len() > suf.len() + 2 && s.ends_with(suf) {
            s.truncate(s.len() - suf.len());
            break;
        }
    }
    const SUFFIXES: &[&str] = &[
        "staterc", ".sqlite3", ".sqlite", ".jsonc", ".plist", ".conf", ".json", ".toml", ".yaml",
        ".xbel", ".yml", ".ini", ".cfg", ".log", ".xml", ".db", "rc",
    ];
    for suf in SUFFIXES {
        if s.len() > suf.len() + 2 && s.ends_with(suf) {
            s.truncate(s.len() - suf.len());
            break;
        }
    }
    s.trim().to_string()
}

/// Returns `true` if a Flatpak override file was auto-created by `plasma-browser-integration`.
#[must_use]
pub fn is_plasma_override_file(override_path: &Path) -> bool {
    let Ok(meta) = std::fs::metadata(override_path) else {
        return false;
    };
    if meta.len() == 0 || meta.len() > 512 {
        return false;
    }
    let Ok(mut f) = File::open(override_path) else {
        return false;
    };
    let mut buf = Vec::new();
    if f.read_to_end(&mut buf).is_err() {
        return false;
    }
    let text = String::from_utf8_lossy(&buf).to_ascii_lowercase();
    text.contains("plasma-browser-integration") || text.contains("native-messaging-hosts")
}

/// Returns `true` if `~/.var/app/<id>` holds only `plasma-browser-integration` stub files.
#[must_use]
pub fn is_flatpak_browser_stub_dir(app_dir: &Path) -> bool {
    let app_dir_str = app_dir.to_string_lossy();
    let mut stack: Vec<PathBuf> = vec![app_dir.to_path_buf()];
    let mut total_files = 0usize;
    let mut total_bytes = 0u64;

    while let Some(dir) = stack.pop() {
        let Ok(entries) = std::fs::read_dir(&dir) else {
            continue;
        };
        for entry in entries.filter_map(Result::ok) {
            let p = entry.path();
            let Ok(meta) = std::fs::symlink_metadata(&p) else {
                continue;
            };
            if meta.file_type().is_dir() && !meta.file_type().is_symlink() {
                stack.push(p);
                continue;
            }
            if !meta.file_type().is_file() {
                continue;
            }
            total_files += 1;
            total_bytes = total_bytes.saturating_add(meta.len());
            let full = p.to_string_lossy();
            let rel = full.strip_prefix(app_dir_str.as_ref()).unwrap_or(&full);
            let rel_low = rel.to_ascii_lowercase();
            if !rel_low.contains("native-messaging-hosts")
                && !rel_low.contains("plasma_browser_integration")
            {
                return false;
            }
            if total_files > 8 || total_bytes > 16384 {
                return false;
            }
        }
    }
    true
}
