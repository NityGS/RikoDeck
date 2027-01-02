<p align="center">
  <img src="assets/icons/hicolor/256x256/apps/nexoid.png" alt="Nexoid logo" width="104" />
</p>

<h1 align="center">Nexoid</h1>

<p align="center">
  <a href="https://github.com/NityGS/Nexoid/actions/workflows/ci-and-release.yml">
    <img src="https://github.com/NityGS/Nexoid/actions/workflows/ci-and-release.yml/badge.svg" alt="Build, Test &amp; Release" />
  </a>
  <a href="https://github.com/NityGS/Nexoid/releases/latest">
    <img src="https://img.shields.io/github/v/release/NityGS/Nexoid?color=f0a500&amp;label=release" alt="Latest Release" />
  </a>
  <a href="LICENSE">
    <img src="https://img.shields.io/badge/license-GPLv3-3daee9" alt="License: GPLv3" />
  </a>
</p>

<p align="center">
  <strong>Multi-purpose tool for Void Linux with KDE Plasma.</strong><br />
  Built natively with <strong>Qt 6 / KDE Frameworks 6 (Breeze)</strong> and a <strong>100% Safe Rust</strong> core
  (8 <code>#![forbid(unsafe_code)]</code> crates via Corrosion) to inspect and clean apps,
  manage <strong>XBPS</strong> packages, isolated <strong>AppImages</strong>, and <strong>runit</strong> services,
  remove orphan leftovers, and run full <strong>Void Linux + KDE</strong> system maintenance from one place.
</p>

---

## At a Glance

Navigate via **3 category tabs** (`Alt+1`–`Alt+3`) with a zero-delay floating section picker (`Ctrl+1`–`Ctrl+3`, click or optional hover):

| Category | Sections (`Ctrl+1`–`Ctrl+3`) | What it does |
| :--- | :--- | :--- |
| **Applications** (`Alt+1`) | **Installed** · **XBPS** · **AppImages** | Inspect installed apps (XBPS, Flatpak, Hosted games/PWAs, local, AppImage) with running-app lock & size sorting; browse host XBPS repos with 3-phase `libzstd` Safe Rust security audits; install/update isolated `/nexoidappimg/<app>/` AppImages |
| **Cleanup** (`Alt+2`) | **Maintenance** · **Orphan Leftovers** | Run parallel Void Linux + KDE audits, safe/deep cleanups, Quick Updates, and backup/restorable exclusions; scan `$HOME` for orphaned XDG/Flatpak/`kxmlgui` leftovers, broken launchers, and dangling symlinks |
| **System** (`Alt+3`) | **Services (runit)** · **Session Log** | Manage Void Linux `runit` services in `/etc/sv` & `/var/service` with live `/proc` telemetry, conflict detection, and service logs; review, filter, copy, and export the chronological session log |

---

## Features

### Installed Applications

- **Multi-origin & Hosted Apps discovery:** Lists KDE launcher applications across **XBPS**, **Flatpak**, **Hosted games/sub-apps** (Steam, Lutris, Heroic, Bottles, Prism Launcher, Wine prefixes, and Chromium/Firefox PWAs — optionally hidden via **Settings → General**), **local builds**, and **Nexoid-installed AppImages**, with optional **Terminal** app visibility and protected system-app visibility guarded in Danger Zone.
- **Live config & storage inspector (Safe Rust):** Resolves per-app `config`, `cache`, `state`, `data`, and Flatpak override locations using curated bilingual safety rules (`assets/rules/rules.json`), single-snapshot batched XDG heuristic discovery (`nexoid-resolver`), deep Steam/Proton/Wine/PWA inspection (`nexoid-hosted`, symlink-escape protected), and live content parsing (`nexoid-storage`: INI/rc/conf, JSON/JSONC, TOML, XML, and Flatpak overrides with automatic secret redaction).
- **Process awareness & running-app lock:** Detects running processes via `nexoid-proc` across `/proc`, Flatpak sandboxes, active AppImages (`APPIMAGE=`), and hosted games (ignoring non-game helpers like `dolphin`, `fossilize_replay`, and `wineserver`), showing a live **Running** banner with one-click graceful close while locking data modifications until closed.
- **Safe resets, size sorting, backups & uninstalls:** Features one-click disk-size sorting, a collapsible **Details** panel, zero-JSON Safe Rust recursive size scanning with priority sizing for the active app, unified `B / KB / MB / GB / TB` formatting, quick **Update AppImage…** access, resets to Trash or permanently (with optional `.tar.zst` backups in `~/Documents/AppBackups/`), bidirectional cached **EN ↔ ES** descriptions, and full uninstalls with user-trace cleanup.

### XBPS Manager

- **Full host-repo browser & live progress:** Queries every XBPS repository configured on your system (`xbps-query -L`) with dedicated **Available** and **Installed** sub-tabs, multi-select checkboxes, live asynchronous dependency previews (`xbps-install -n` / `xbps-remove -R -n`), a smoothly animated live download/install/sync/remove progress card (`XbpsInstallProgressTracker`), repository filtering, default-browser homepage launching, and optional hiding of `-devel`, `-dbg`, `-32bit`, `-doc`, and `lib*` packages.
- **3-Phase Pre-Install Security Verification** *(enabled by default)*:
  1. Downloads packages only (`xbps-install -Dy`) and verifies RSA signatures and SHA-256 checksums before unpacking anything.
  2. Streams and audits every `.xbps` archive natively in memory via `libzstd` (`./INSTALL`, `./REMOVE`, runit/cron/trigger scripts, tar headers, and POSIX modes).
  3. Automatically blocks critical threats (`rm --no-preserve-root`, root wipes, raw disk overwrites, `sudoers` `NOPASSWD` backdoors, `/etc/passwd`/`shadow` tampering, `/etc/ld.so.preload` hijacks, `curl | sh`, reverse shells, `..` path traversal, and world-writable system binaries).
- **Reverse-dependency conflict detection:** Batch-inspects installed `run_depends` and `provides` metadata to flag packages required by other installed software (`Dependency conflict` status, searchable, dependents tooltip, and `Required by:` Details pill).
- **Nexoid install history & clean removal:** Tracks packages installed through Nexoid (`~/.local/share/nexoid/xbps-installed.json`) with amber `Installed (Nexoid)` status, install-date tooltips, and an **Installed via Nexoid** filter; clean removal supports unused dependencies (`-R`), verified unused user configs/caches, and strictly empty unowned directories.

### AppImage Manager

- **Isolated `/nexoidappimg/<app>/` storage:** Installs `.AppImage` files via file picker or drag-and-drop into dedicated per-app directories (one-time `sudo` setup of `/nexoidappimg` owned by your user so all future installs, updates, and app writes need no `sudo`).
- **Per-app XDG isolation & KDE launchers:** Creates isolated `config/`, `data/`, `cache/`, and `state/` subdirectories exported via `launch.sh` (`XDG_CONFIG_HOME`, `XDG_DATA_HOME`, `XDG_CACHE_HOME`, `XDG_STATE_HOME`), plus Plasma launcher entries (`~/.local/share/applications/nexoid-appimage-<slug>.desktop`).
- **Metadata & atomic updates:** Validates ELF/AppImage signatures, extracts embedded `.desktop` metadata and icons (no `unsquashfs` required; custom icons supported), and provides **Launch**, **Open Folder**, **Uninstall** (keep or remove isolated data), and atomic **Update AppImage…** replacement with rollback protection that preserves isolated data, categories, and per-app preferences across consecutive updates.
- **Official 12-category KDE Plasma picker:** Removable tag chips (`[ Icon Label × ]`) paired with a collapsible checklist matching `/etc/xdg/menus/plasma-applications.menu`.
- **Automatic bilingual EN ↔ ES descriptions & source cleanup:** Auto-detects English or Spanish descriptions and populates both `Comment=` and `Comment[es]=` via the public MyMemory API (toggleable in **Settings → AppImages**), and deletes the original downloaded `.AppImage` after install/update by default (lockable in Settings).

### Orphan Leftovers

- **Deep Void Linux + KDE Plasma 6 scanner:** Scans `$HOME` for orphaned XDG configs/caches/state/data, uninstalled Flatpak sandboxes and per-app overrides, orphaned KDE `kxmlgui5`/`kxmlgui6` UI layout folders, uninstalled KDE `UserFeedback.org.kde.*` files, **broken user `.desktop` launchers & autostart entries** (supporting Wayland `sh -c` wrappers, `env`, `TryExec=`, and uninstalled `flatpak run` targets while respecting `Hidden=true` autostart masks), and **dangling XDG symlinks**.
- **High accuracy & low false positives:** Uses an `O(1)` pre-indexed software matcher across PATH executables, XBPS packages (including `-devel`/`-libs`/`-shell`/`-qt6` suffixes), Flatpak reverse-DNS IDs and runtimes, live `/proc` user processes, and curated `rules.json` metadata.
- Distinguishes safe leftovers from browser integration stubs, displays a dynamic-color status title pill (green clean / amber leftovers found), collapsible **Details**, exact numeric **Size** sorting, direct inspection in Dolphin or your default text editor, and safe bulk cleanup (Trash or permanent, with optional `.tar.zst` backup).

### Maintenance

- **Native Void Linux + KDE engine:** Pure C++ maintenance suite that adapts dynamically to any Void Linux + KDE Plasma machine (Intel, AMD, NVIDIA, hybrid Optimus, desktops, laptops, and VMs) with zero external shell scripts required.
- **Instant System summary card:** Zero-subprocess overview displaying Host, Kernel, Session, CPU, GPU, live Memory, Root filesystem, XBPS package & `runit` service counts, and Uptime.
- **Six focused modes** *(option flags auto-reset on mode switch to prevent accidental operations)*:
  - **Check:** Parallel 4-worker read-only audit covering running-kernel initramfs presence, reboot-recommended newer kernels, CPU microcode (`intel-ucode` / `linux-firmware-amd`), `runit` services & broken `/var/service` symlinks, conflicting network managers (`NetworkManager` vs `dhcpcd`/`wpa_supplicant`/`wicd`/`connmand`), `socklog`/`nanoklogd` & conflicting syslogs, firewall & `chrony`, DKMS/universal AMD+Intel+NVIDIA GPU telemetry (with dGPU RTD3 guard), Vulkan/VA-API, PipeWire vs PulseAudio/`pipewire-media-session` & portals health, storage/Btrfs/inodes/`/boot`/read-only mounts, `/etc/fstab` block validation, PSI (`/proc/pressure`), deep SMART/NVMe (`smartctl -j -a`, `nvme smart-log`, sysfs fallback), UTF-8 locale & `XDG_RUNTIME_DIR`, `xbps-pkgdb -a`, unconfigured/held XBPS packages, `xbps-alternatives`, pending `/etc/*.new-*` merges, pending XBPS & Flatpak updates, `xcheckrestart` stale libraries, Flatpak health, and smart `dmesg` + `socklog` log analysis.
  - **Clean:** Safe cleanup of XBPS caches/orphans, pending `xbps-reconfigure -a`, old kernels (`vkpurge` keeping the newest fallback kernel in standard Clean), rotated `socklog` & `/var/log` archives, stale `/var/tmp` & orphaned `flatpak-cache-*`, unused Flatpak runtimes, closed browser & Electron HTTP/GPU caches, KDE/`fontconfig`/crash caches, Trash, and optional **Deep clean** (active `socklog` `current` rotation via `sv alarm`, expanded Flatpak caches & opt-in `flatpak repair`, shader caches, opt-in Steam/Vulkan & dev caches, safe broken user symlinks, closed-browser SQLite `VACUUM`, shell histories, `lsblk`-guided multi-SSD/NVMe `fstrim`, plus automatic `fc-cache`/`kbuildsycoca6` rebuild and post-rotation `socklog` verification).
  - **Full maintenance:** Runs the complete audit followed by safe/deep cleanup, and **automatically re-scans and replaces** any section changed by cleanup (`socklog` rotation, `vkpurge`, XBPS reconfigure/orphans, Flatpak runtimes, or storage) so resolved issues leave a clean final report and exported log.
  - **System logs & GPU / Drivers:** Dedicated deduplicated log analysis (`dmesg` + `socklog`) and DKMS/DRM/NVIDIA/audio/portal diagnostics.
  - **Quick update:** Streams live XBPS (`-Suy`) and Flatpak (system + user) upgrades, runs Nexoid's built-in KDE Plasma 6 refresh, checks stale libraries via `xcheckrestart`, and opens a **dynamic multi-kernel selector** (discovered from `/lib/modules`, `/boot/vmlinuz-*`, and `xbps-query -l`) to regenerate initramfs (`xbps-reconfigure -f` or `dracut`) and update GRUB.
- **Dynamic status pills, Collapsible Results, Dedicated Logs & Backup/Restorable Exclusions DB:**
  - **Results:** Color-coded collapsible tree with mouse multi-select (`Ctrl+Click`, `Shift+Click`, drag), whole-section/group merged exclusions into a single rule & collapsed `[EXCL]` entry, severity-badged (`CRITICAL` / `WARNING`) single-field exclusion modal, and **instant live Results restoration** when removing, toggling, or resetting rules — no re-scan needed.
  - **Logs:** Dedicated chronological Maintenance log sub-tab with search, level filter, line-wrap toggle (off by default), Copy, Export, and Clear.
  - **Exclusions:** Backed by `~/.local/share/nexoid/maintenance-db.json` (9 locked universal Void + KDE built-in rules highlighted in red plus green removable manual rules) with full-width collapsible inline content inspection and one-click JSON **Backup…** and **Restore…** (replace or merge with regex/schema validation).

### Services (`runit`)

- **Zero-sudo live inspection:** Discovers every service definition in `/etc/sv` and active symlink in `/var/service`, reads live `runsv` + daemon PID, uptime, and memory directly from `/proc` (plus optional full `sv status` refresh), and batch-resolves owning XBPS packages (`xbps-query -o`).
- **Void Linux + KDE Plasma safety & conflict detection:** Automatically detects conflicting network managers (`NetworkManager` vs `dhcpcd`/`wpa_supplicant`/`wicd`/`connmand`), multiple syslog daemons, missing `nanoklogd` alongside `socklog-unix`, broken `/var/service` symlinks, and protects critical core services (`dbus`, `udevd`, active display manager, and last active `agetty` TTY) with a blue lock pill — unlockable only via **Settings → Danger Zone** (switching to a red `Unprotected core` warning badge).
- **Direct service actions & dynamic Service Logs:** Provides **Start**, **Restart**, **Stop**, **Enable**, **Disable**, plus **Open service folder**, **Reload (HUP)**, **Set Manual Start (`down`)**, and **Remove Broken Symlink** in the collapsible **Overview** panel, alongside a dynamically sized **Service Logs** viewer (`svlogd`/`socklog`) with live search and **Save Log…**.

### Session Activity Log

- Records every session action (scans, backups, resets, uninstalls, AppImage installs/updates, orphan cleanups, `runit` service actions, XBPS security audits, KDE refreshes, and update checks) in column-aligned, color-coded timestamped rows.
- Includes a dynamic severity title pill, dynamic `info` / `ok` / `warn` / `err` pills (only shown when non-zero), live search, severity and subsystem filters (`System`, `Apps`, `Orphans`, `XBPS`, `AppImage`, `Services`, `KDE Plasma`, `Updater`), bounded memory retention, line-wrap toggle (off by default with horizontal scroll), and **Export Log…**, **Copy** (`Ctrl+Shift+C`), and **Clear** actions.

---

## KDE Plasma 6 Integration, Notifications & Audio

- **Built-in KDE Plasma 6 Refresh:** Detects when XBPS package installs or removals affect `.desktop` launchers (and runs optionally in Maintenance Quick Update) to clear icon caches, rebuild `kbuildsycoca6 --noincremental`, and cleanly reload `kded6` and `plasmashell` detached from `$HOME` with a scrubbed environment.
- **In-App Updater:** Checks **GitHub Releases** automatically on startup (configurable in Settings), displays a 5-second auto-dismissing update banner, renders bilingual Markdown release notes (`English`/`Spanish`), and performs both SHA-256 verified atomic **AppImage** updates and **source-build** updates (`git`, `cmake`, `ctest`, `cmake --install`) with automatic relaunch.
- **Auto-Dismissing Plasma Notifications:** System notifications are revoked via D-Bus (`CloseNotification`) after 5.5 seconds so they clear cleanly from both desktop popups and Plasma's Notification History, alongside auto-hiding in-app banners.
- **KDE Ocean Sound Cues:** Plays Plasma's **Ocean** sound theme (with automatic `freedesktop` filename fallbacks) using `libsndfile`-padded WAV lead-in silence (`200 ms` preloaded via `pactl` for interactive cues; `260 ms` direct streaming via `paplay` → `pw-play` → `ffplay` → `canberra-gtk-play` for the first-launch login chime) so suspended PipeWire sinks wake cleanly without clipping or drops. Can be muted in Settings.

## Safety, UI & Localization

- **Native Breeze & Non-KDE Support:** Fixed Breeze blue accent controls paired with Nexoid's warm gold brand badge, `12 px` interactive scrollbar hitboxes (`6 px` rounded visual thumb), pixel-exact scroll views, and automatic bundled Breeze Dark/Light fallback on non-KDE desktops.
- **Wayland 3-Tier Icons:** Crisp premultiplied ARGB32 `xdg-toplevel-icon-v1` taskbar/titlebar icons, dedicated launcher icons, and in-app brand emblem.
- **Fixed-Chrome Dialogs & `ConfirmDialog`:** Every modal dialog hides maximize/minimize buttons and locks geometry on KWin Wayland; confirmation dialogs (`520–1160 px`) show full unwrapped absolute paths, single-line aligned notices, and pinned footer actions.
- **Lightweight & Hybrid Safe Rust Core:** Opens immediately with asynchronous non-blocking background app/orphan/process analysis, 8 `#![forbid(unsafe_code)]` Rust crates (`nexoid-audit`, `nexoid-maintdb`, `nexoid-hosted`, `nexoid-storage`, `nexoid-resolver`, `nexoid-appimg`, `nexoid-proc`, `nexoid-orphans`) bridged via a single Corrosion `staticlib` linking system `libzstd.so.1` (`0` unused `DT_NEEDED`), `O(1)` process-status caching, batched UI repaints, **35 Rust unit/`proptest`/doc-tests**, and **17 CTest suites** verified on both Void Linux `glibc` and `musl`.
- **Single-Instance, Close Guard, Localization & Danger Zone:** Duplicate launches show a Breeze **Already Running** modal with PID and **Focus Existing Window**; active operations block accidental window closure (overridable in Danger Zone); live-switchable **English (US)** and **Spanish (Spain)** UI (**2,114** entries, `0` unfinished) plus persistent bidirectional **EN ↔ ES** translation caching (`~/.local/share/nexoid/translations.json`); one-click **Reset Defaults…** in **Settings → General**; and 2-step **Factory Reset Nexoid** (with optional Nexoid XBPS uninstall and translation-cache wipe) inside **Settings → Danger Zone**.

---

## Installation

### Download AppImage

Prebuilt `x86_64` (`glibc`) AppImages are published on the [Releases](https://github.com/NityGS/Nexoid/releases) page:

```sh
chmod +x Nexoid-v1.2.0-x86_64.AppImage
./Nexoid-v1.2.0-x86_64.AppImage
```

Verify checksum:

```sh
sha256sum -c Nexoid-v1.2.0-x86_64.AppImage.sha256
```

> **Void Linux `musl` users:** The prebuilt AppImage targets `glibc` and will not run directly on `musl`. Nexoid is fully `musl`-compatible — build it from source below.

### Build from Source

**Requirements**

- **OS:** Void Linux (`glibc` or `musl`)
- **Desktop:** KDE Plasma 6 (Wayland or X11)
- **Runtime tools:** `xbps-install`, `xbps-query`, `xbps-remove`, `sudo`
- **Optional helpers:** `flatpak`, `fuse` / `fuse3` (for running AppImages), `kbuildsycoca6`, `kquitapp6`, `update-desktop-database`, `ocean-sound-theme`, `pactl` / `paplay` (`pulseaudio-utils`) or `pw-play` (`pipewire`), `dracut`, `vkpurge`, `dkms`, `xtools` (`xcheckrestart`), `smartmontools` (`smartctl`), and `git` + `cmake` + `ctest` for in-app source updates

**Build dependencies (Void Linux)**

```sh
sudo xbps-install -S base-devel cmake ninja extra-cmake-modules \
    qt6-base-devel qt6-tools-devel \
    kf6-kwidgetsaddons-devel kf6-kcoreaddons-devel \
    kf6-kcolorscheme-devel kf6-knotifications-devel \
    kf6-kconfig-devel libzstd-devel \
    rust cargo corrosion pkg-config
```

**Configure, build, test, and install**

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
sudo cmake --install build --prefix /usr/local
```

> Any install prefix is supported (for example `--prefix /usr`). `nexoid.desktop` is configured automatically with the chosen `bindir`.

### Build AppImage Yourself

```sh
./packaging/build-appimage.sh
```

---

## Safety Notes

- Privileged XBPS, `runit` Services, Maintenance, and `/nexoidappimg` operations request your `sudo` password inside Nexoid and never store it on disk.
- Dangerous options (disabling confirmation dialogs, exposing protected system apps/packages, disabling pre-install XBPS security verification, unlocking protected core `runit` services, and **Factory Reset Nexoid** to wipe all Nexoid configs, databases, caches, `/nexoidappimg` AppImages, launchers, and reset backups with typed `RESET` confirmation, native KDE refresh, and auto-close) are guarded inside **Settings → Danger Zone**.

---

## License & Third-Party Notices

- **Nexoid** is licensed under the **GNU General Public License v3.0** — see [LICENSE](LICENSE).
- Built with **Qt 6**, **KDE Frameworks 6**, **Rust (`Corrosion`)**, and **Zstandard (`libzstd`)**.
- Bundles the **Sora Bold** typeface (`assets/fonts/Sora-Bold.ttf`, SIL Open Font License 1.1).
