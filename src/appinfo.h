#pragma once

#include <QCoreApplication>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

enum class AppOrigin {
    Native,
    Local,
    Flatpak,
    AppImage,
    Hosted
};

enum class HostedAppKind {
    None,
    Steam,
    Lutris,
    Heroic,
    Bottles,
    PrismLauncher,
    Wine,
    WebApp,
    LauncherShortcut
};

enum class EntryCategory {
    Config,
    Cache,
    State,
    Data,
    FlatpakOverride
};

enum class MatchConfidence {
    Exact,
    Curated,
    Heuristic
};

struct AppDataPath {
    QString path;
    EntryCategory category = EntryCategory::Config;
    MatchConfidence confidence = MatchConfidence::Heuristic;
    qint64 sizeBytes = 0;
    int itemCount = 0;
    bool isDirectory = false;
    bool isSymlink = false;
    bool defaultSelected = false;
    QString note;
    QString contentSummary; // Live parsed sections/keys from inside config files (secrets redacted)
};

struct OrphanItem {
    QString path;
    QString appHint;          // Best-effort app name/ID inferred from the leftover
    EntryCategory category = EntryCategory::Config;
    bool isFlatpak = false;
    bool isBrowserIntegrationStub = false;
    bool isBrokenLauncher = false;
    bool isBrokenSymlink = false;
    bool isDirectory = false;
    qint64 sizeBytes = 0;
    int itemCount = 0;
    bool sizeComputed = false;
    QString reason;
    QString note;
    QString contentSummary;
};

struct DesktopAppInfo {
    QString desktopId;        // Stem without .desktop (e.g., "org.kde.dolphin", "com.google.Chrome")
    QString name;             // Display name (e.g., "Dolphin")
    QString comment;          // Comment / GenericName (English / base)
    QString commentEs;        // Localized Spanish Comment / GenericName (Comment[es])
    QString iconName;         // Icon= value from .desktop
    QString desktopFilePath;     // Full path to winning .desktop file
    QString execRaw;             // Raw Exec= value
    QString binaryName;          // Normalized binary basename (e.g., "dolphin", "naaflash")
    QString resolvedBinaryPath;  // Resolved executable path on disk (e.g., "/usr/local/bin/naaflash")
    QString xbpsPackage;         // XBPS package name if owned by XBPS (e.g., "dolphin")
    QString xbpsPackageVersion;  // Full XBPS pkgver (e.g., "dolphin-26.12.0_1")
    QString flatpakId;           // Non-empty when origin == Flatpak
    bool flatpakIsSystem = true; // True for /var/lib/flatpak, false for ~/.local/share/flatpak
    QString appImageSlug;        // Non-empty when origin == AppImage (folder name under /nexoidappimg)
    QString appImageRootDir;     // Full directory path (e.g., "/nexoidappimg/obsidian")
    QString appImagePath;        // Full executable AppImage path (e.g., "/nexoidappimg/obsidian/obsidian.AppImage")
    QString appImageVersion;     // Detected AppImage version (if available)
    bool appImageIsolateData = true; // True when XDG config/data/cache/state live under appImageRootDir
    HostedAppKind hostedKind = HostedAppKind::None;
    QString hostedPlatform;      // Launcher/runtime host display label (e.g., "Steam", "Lutris", "Web App")
    QString hostedAppId;         // Per-app identifier inside the host (e.g., Steam AppID "945360", PWA ID, bottle name)
    QString hostedInstallDir;    // Per-app install directory inside the host (e.g., steamapps/common/Among Us)
    QString hostedWinePrefix;    // Custom non-default WINEPREFIX if detected on a Wine launcher
    QString startupWMClass;   // StartupWMClass= value if present
    QStringList categories;   // Categories= tokens
    AppOrigin origin = AppOrigin::Native;
    bool isTerminal = false;
    bool isSystemDangerous = false;
    bool requirePathsToShow = false; // True for hidden/synthetic system items (shown only if analyzable files exist)
    bool isSensitive = false;
    QString sensitiveReason;
    QVector<AppDataPath> paths;
    qint64 totalSizeBytes = 0;
    bool sizesComputed = false;
};

struct ResetItemResult {
    QString path;
    EntryCategory category = EntryCategory::Config;
    qint64 freedBytes = 0;
    bool success = false;
    bool movedToTrash = false;
    QString error;
};

struct ResetReport {
    QString appName;
    QString appId;
    QString backupPath;
    bool backupCreated = false;
    bool abortedByBackupFailure = false;
    QString backupError;
    QVector<ResetItemResult> items;
    qint64 totalFreedBytes = 0;
    int succeededCount = 0;
    int failedCount = 0;
};

inline QString localizedDesktopComment(const DesktopAppInfo &app, const QString &languageCode)
{
    if (languageCode == QLatin1String("es_ES")) {
        return !app.commentEs.isEmpty() ? app.commentEs : app.comment;
    }
    return !app.comment.isEmpty() ? app.comment : app.commentEs;
}

inline QString originLabel(AppOrigin origin)
{
    switch (origin) {
    case AppOrigin::Flatpak:
        return QStringLiteral("Flatpak");
    case AppOrigin::AppImage:
        return QStringLiteral("AppImage");
    case AppOrigin::Local:
        return QStringLiteral("Local");
    case AppOrigin::Hosted:
        return QCoreApplication::translate("AppInfo", "Hosted");
    case AppOrigin::Native:
        return QStringLiteral("XBPS");
    }
    return QStringLiteral("XBPS");
}

inline QString appOriginBadge(const DesktopAppInfo &app)
{
    if (app.origin == AppOrigin::Hosted && !app.hostedPlatform.isEmpty()) {
        return app.hostedPlatform;
    }
    return originLabel(app.origin);
}

inline QString categoryLabel(EntryCategory category)
{
    switch (category) {
    case EntryCategory::Config:
        return QCoreApplication::translate("AppInfo", "Config");
    case EntryCategory::Cache:
        return QCoreApplication::translate("AppInfo", "Cache");
    case EntryCategory::State:
        return QCoreApplication::translate("AppInfo", "State");
    case EntryCategory::Data:
        return QCoreApplication::translate("AppInfo", "Data");
    case EntryCategory::FlatpakOverride:
        return QCoreApplication::translate("AppInfo", "Flatpak Override");
    }
    return QCoreApplication::translate("AppInfo", "Config");
}

inline QString confidenceLabel(MatchConfidence confidence)
{
    switch (confidence) {
    case MatchConfidence::Exact:
        return QCoreApplication::translate("AppInfo", "Exact");
    case MatchConfidence::Curated:
        return QCoreApplication::translate("AppInfo", "Curated");
    case MatchConfidence::Heuristic:
        return QCoreApplication::translate("AppInfo", "Auto");
    }
    return QCoreApplication::translate("AppInfo", "Auto");
}

Q_DECLARE_METATYPE(AppDataPath)
Q_DECLARE_METATYPE(DesktopAppInfo)
Q_DECLARE_METATYPE(ResetReport)
