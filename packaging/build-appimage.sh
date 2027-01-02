#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-/tmp/nexoid-appimage/build}"
if [ -z "${VERSION:-}" ]; then
    VERSION="$(sed -n 's/^project(Nexoid VERSION \([0-9.]*\).*/\1/p' "$ROOT_DIR/CMakeLists.txt")"
    VERSION="${VERSION:-1.2.0}"
fi
OUT_DIR="${OUT_DIR:-/tmp/nexoid-appimage/out}"
WORK_DIR="${WORK_DIR:-/tmp/nexoid-appimage/work}"
TOOLS_DIR="${TOOLS_DIR:-/tmp/linuxdeploy-cache}"

mkdir -p "$OUT_DIR" "$TOOLS_DIR"
rm -rf "$WORK_DIR"
mkdir -p "$WORK_DIR/AppDir"

echo "==> Building Release binary in $BUILD_DIR"
if [ ! -f "$BUILD_DIR/build.ninja" ]; then
    cmake -S "$ROOT_DIR" -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release
fi
cmake --build "$BUILD_DIR" --parallel
ctest --test-dir "$BUILD_DIR" --output-on-failure

echo "==> Installing into AppDir"
DESTDIR="$WORK_DIR/AppDir" cmake --install "$BUILD_DIR" --prefix /usr

# AppImage desktop entry must use plain Exec=nexoid (no absolute /usr/local/bin path)
cat > "$WORK_DIR/AppDir/usr/share/applications/nexoid.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Version=1.0
Name=Nexoid
GenericName=Void Linux & KDE Toolkit
GenericName[es]=Herramienta multi uso para Void Linux
Comment=Multi-purpose tool for Void Linux with KDE Plasma
Comment[es]=Herramienta multi uso para Void Linux con KDE Plasma
Exec=nexoid
Icon=nexoid
Terminal=false
Categories=Utility;Qt;KDE;
Keywords=apps;manager;uninstall;reset;clean;maintenance;diagnostics;initramfs;runit;services;config;cache;flatpak;xbps;appimage;kde;plasma;void;toolkit;
StartupNotify=false
EOF
desktop-file-validate "$WORK_DIR/AppDir/usr/share/applications/nexoid.desktop"

# Bundle essential Qt6 plugins skipped by linuxdeploy-plugin-qt on Qt 6.11:
# - iconengines/libqsvgicon.so (required for SVG theme icons)
# - styles/breeze6.so (native KDE Breeze style)
# - platforms/libqwayland.so + wayland-* (native Plasma 6 Wayland support)
# - platforms/libqoffscreen.so (headless smoke testing)
DEPLOY_DEPS_ARGS=()
copy_plugin() {
    local rel="$1"
    local src="/usr/lib/qt6/plugins/$rel"
    local dst="$WORK_DIR/AppDir/usr/plugins/$rel"
    if [ -f "$src" ]; then
        mkdir -p "$(dirname "$dst")"
        cp -L "$src" "$dst"
        DEPLOY_DEPS_ARGS+=(--deploy-deps-only="$dst")
    fi
}

copy_plugin "iconengines/libqsvgicon.so"
copy_plugin "styles/breeze6.so"
copy_plugin "tls/libqopensslbackend.so"
copy_plugin "tls/libqcertonlybackend.so"
copy_plugin "platforms/libqwayland.so"
copy_plugin "platforms/libqoffscreen.so"
copy_plugin "wayland-decoration-client/libbradient.so"
copy_plugin "wayland-decoration-client/libadwaita.so"
copy_plugin "wayland-graphics-integration-client/libqt-plugin-wayland-egl.so"
copy_plugin "wayland-graphics-integration-client/libshm-emulation-server.so"
copy_plugin "wayland-shell-integration/libxdg-shell.so"

# Bundle fallback Breeze Dark & Breeze Light SVG icons so the AppImage looks crisp
# on both dark and light themes across KDE, XFCE, GNOME, and standalone WMs.
ICONS=(
    application-x-executable applications-development applications-education
    applications-games applications-graphics applications-internet
    applications-multimedia applications-office applications-science
    applications-system applications-utilities arrow-down arrow-right configure
    dialog-cancel dialog-close dialog-error dialog-information dialog-ok-apply
    dialog-password dialog-question dialog-warning
    document-open document-save edit-clear edit-copy edit-delete edit-find
    edit-select-all edit-select-none edit-undo folder folder-open help-about
    help-about-symbolic info-symbolic internet-web-browser list-add
    media-playback-pause media-playback-start media-playback-stop
    object-locked object-locked-symbolic object-unlocked package-x-generic
    preferences-desktop-locale preferences-system preferences-system-services process-stop search
    text-x-generic user-trash view-list-details view-list-tree view-refresh
    view-sort view-sort-descending window-close window-duplicate
)
for theme in breeze-dark breeze; do
    if [ -f "/usr/share/icons/$theme/index.theme" ]; then
        mkdir -p "$WORK_DIR/AppDir/usr/share/icons/$theme/actions/22" \
                 "$WORK_DIR/AppDir/usr/share/icons/$theme/apps/22" \
                 "$WORK_DIR/AppDir/usr/share/icons/$theme/places/22" \
                 "$WORK_DIR/AppDir/usr/share/icons/$theme/mimetypes/22" \
                 "$WORK_DIR/AppDir/usr/share/icons/$theme/status/22" \
                 "$WORK_DIR/AppDir/usr/share/icons/$theme/status/64" \
                 "$WORK_DIR/AppDir/usr/share/icons/$theme/categories/22" \
                 "$WORK_DIR/AppDir/usr/share/icons/$theme/preferences/22"
        cp -L "/usr/share/icons/$theme/index.theme" "$WORK_DIR/AppDir/usr/share/icons/$theme/"
        for status_icon in dialog-question.svg dialog-warning.svg dialog-information.svg dialog-error.svg dialog-password.svg; do
            if [ -f "/usr/share/icons/$theme/status/64/$status_icon" ]; then
                cp -L "/usr/share/icons/$theme/status/64/$status_icon" \
                      "$WORK_DIR/AppDir/usr/share/icons/$theme/status/64/"
            fi
        done
        for name in "${ICONS[@]}"; do
            for sub in actions apps places mimetypes status categories preferences; do
                for sz in 22 16 24 32 48; do
                    src="/usr/share/icons/$theme/$sub/$sz/$name.svg"
                    if [ -f "$src" ]; then
                        cp -L "$src" "$WORK_DIR/AppDir/usr/share/icons/$theme/$sub/22/$name.svg"
                        break 2
                    fi
                done
            done
        done
    fi
done

LINUXDEPLOY="$TOOLS_DIR/linuxdeploy-x86_64.AppImage"
LINUXDEPLOY_QT="$TOOLS_DIR/linuxdeploy-plugin-qt-x86_64.AppImage"
APPIMAGE_RUNTIME="$TOOLS_DIR/runtime-x86_64"

if [ ! -x "$LINUXDEPLOY" ]; then
    echo "==> Downloading linuxdeploy-x86_64.AppImage"
    curl -fsSL -o "$LINUXDEPLOY" \
        "https://github.com/linuxdeploy/linuxdeploy/releases/download/continuous/linuxdeploy-x86_64.AppImage"
    chmod +x "$LINUXDEPLOY"
fi
if [ ! -x "$LINUXDEPLOY_QT" ]; then
    echo "==> Downloading linuxdeploy-plugin-qt-x86_64.AppImage"
    curl -fsSL -o "$LINUXDEPLOY_QT" \
        "https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/continuous/linuxdeploy-plugin-qt-x86_64.AppImage"
    chmod +x "$LINUXDEPLOY_QT"
fi
if [ ! -f "$APPIMAGE_RUNTIME" ]; then
    echo "==> Downloading AppImage type2 runtime-x86_64"
    curl -fsSL -o "$APPIMAGE_RUNTIME" \
        "https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-x86_64"
fi

QMAKE_BIN="$(command -v qmake6 || echo /usr/lib/qt6/bin/qmake)"
export PATH="$TOOLS_DIR:$PATH"
export QMAKE="$QMAKE_BIN"
export NO_STRIP=true
export APPIMAGE_EXTRACT_AND_RUN=1
export EXTRA_QT_PLUGINS="imageformats/libqsvg.so;imageformats/libqico.so;wayland-decoration-client;wayland-graphics-integration-client;wayland-shell-integration"
export LDAI_OUTPUT="$OUT_DIR/Nexoid-v${VERSION}-x86_64.AppImage"
export LDAI_RUNTIME_FILE="$APPIMAGE_RUNTIME"

echo "==> Packaging AppImage: $LDAI_OUTPUT"
cd "$WORK_DIR"
"$LINUXDEPLOY" \
    --appdir "$WORK_DIR/AppDir" \
    --desktop-file "$WORK_DIR/AppDir/usr/share/applications/nexoid.desktop" \
    --icon-file "$ROOT_DIR/assets/icons/hicolor/256x256/apps/nexoid.png" \
    "${DEPLOY_DEPS_ARGS[@]}" \
    --plugin qt \
    --output appimage

chmod +x "$LDAI_OUTPUT"
(cd "$OUT_DIR" && sha256sum "$(basename "$LDAI_OUTPUT")" > "$(basename "$LDAI_OUTPUT").sha256")
echo "==> Done: $LDAI_OUTPUT"
ls -lh "$LDAI_OUTPUT" "$LDAI_OUTPUT.sha256"
