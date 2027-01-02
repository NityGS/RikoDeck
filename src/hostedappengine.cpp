#include "hostedappengine.h"

#include "rustbridge.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

namespace
{
QString hostedKindToKey(HostedAppKind kind)
{
    switch (kind) {
    case HostedAppKind::None:
        return QStringLiteral("none");
    case HostedAppKind::Steam:
        return QStringLiteral("steam");
    case HostedAppKind::Lutris:
        return QStringLiteral("lutris");
    case HostedAppKind::Heroic:
        return QStringLiteral("heroic");
    case HostedAppKind::Bottles:
        return QStringLiteral("bottles");
    case HostedAppKind::PrismLauncher:
        return QStringLiteral("prism_launcher");
    case HostedAppKind::Wine:
        return QStringLiteral("wine");
    case HostedAppKind::WebApp:
        return QStringLiteral("web_app");
    case HostedAppKind::LauncherShortcut:
        return QStringLiteral("launcher_shortcut");
    }
    return QStringLiteral("none");
}

HostedAppKind hostedKindFromKey(const QString &key)
{
    if (key == QLatin1String("steam")) return HostedAppKind::Steam;
    if (key == QLatin1String("lutris")) return HostedAppKind::Lutris;
    if (key == QLatin1String("heroic")) return HostedAppKind::Heroic;
    if (key == QLatin1String("bottles")) return HostedAppKind::Bottles;
    if (key == QLatin1String("prism_launcher")) return HostedAppKind::PrismLauncher;
    if (key == QLatin1String("wine")) return HostedAppKind::Wine;
    if (key == QLatin1String("web_app")) return HostedAppKind::WebApp;
    if (key == QLatin1String("launcher_shortcut")) return HostedAppKind::LauncherShortcut;
    return HostedAppKind::None;
}

QString platformLabelForKey(const QString &key)
{
    if (key == QLatin1String("steam")) return QStringLiteral("Steam");
    if (key == QLatin1String("lutris")) return QStringLiteral("Lutris");
    if (key == QLatin1String("heroic")) return QStringLiteral("Heroic");
    if (key == QLatin1String("bottles")) return QStringLiteral("Bottles");
    if (key == QLatin1String("prism")) return QStringLiteral("Prism");
    if (key == QLatin1String("wine")) return QStringLiteral("Wine");
    if (key == QLatin1String("web_app")) return QCoreApplication::translate("HostedAppEngine", "Web App");
    if (key == QLatin1String("shortcut")) return QCoreApplication::translate("HostedAppEngine", "Shortcut");
    return {};
}

EntryCategory categoryFromKey(const QString &key)
{
    if (key == QLatin1String("cache")) return EntryCategory::Cache;
    if (key == QLatin1String("state")) return EntryCategory::State;
    if (key == QLatin1String("data")) return EntryCategory::Data;
    if (key == QLatin1String("flatpak_override")) return EntryCategory::FlatpakOverride;
    return EntryCategory::Config;
}

QString localizedNoteForKey(const QString &key)
{
    if (key == QLatin1String("native_unity_save")) {
        return QCoreApplication::translate("HostedAppEngine", "Native Unity game configuration and save folder.");
    }
    if (key == QLatin1String("native_godot_save")) {
        return QCoreApplication::translate("HostedAppEngine", "Native Godot game configuration and save folder.");
    }
    if (key == QLatin1String("wine_dxvk_cache")) {
        return QCoreApplication::translate("HostedAppEngine", "DXVK shader state cache inside Wine/Proton prefix. Safe to clear.");
    }
    if (key == QLatin1String("wine_d3d_cache")) {
        return QCoreApplication::translate("HostedAppEngine", "Direct3D shader cache inside Wine/Proton prefix. Safe to clear.");
    }
    if (key == QLatin1String("wine_temp_cache")) {
        return QCoreApplication::translate("HostedAppEngine", "Temporary runtime and installer logs inside Wine/Proton prefix. Safe to clear.");
    }
    if (key == QLatin1String("wine_app_data")) {
        return QCoreApplication::translate(
            "HostedAppEngine",
            "Application settings, logs, and save data inside Wine/Proton AppData (unchecked by default to protect saves).");
    }
    if (key == QLatin1String("wine_doc_saves")) {
        return QCoreApplication::translate(
            "HostedAppEngine",
            "Game save and configuration folder inside Wine/Proton Documents/Saved Games (unchecked by default).");
    }
    if (key == QLatin1String("steam_install_dir")) {
        return QCoreApplication::translate(
            "HostedAppEngine",
            "Full Steam application installation folder (executables, libraries, and game assets).");
    }
    if (key == QLatin1String("steam_shader_cache")) {
        return QCoreApplication::translate(
            "HostedAppEngine",
            "Steam Fossilize/DXVK shader cache for this game. Safe to clear — automatically rebuilt on launch.");
    }
    if (key == QLatin1String("steam_compat_data")) {
        return QCoreApplication::translate(
            "HostedAppEngine",
            "Full Proton/Wine compatibility prefix for this game (virtual drive_c, registry, saves, and runtime).");
    }
    if (key == QLatin1String("steam_workshop")) {
        return QCoreApplication::translate(
            "HostedAppEngine",
            "Steam Workshop subscribed mods and content for this game.");
    }
    if (key == QLatin1String("steam_user_data")) {
        return QCoreApplication::translate(
            "HostedAppEngine",
            "Steam Cloud and local user save/settings folder for this game.");
    }
    if (key == QLatin1String("lutris_yaml")) {
        return QCoreApplication::translate("HostedAppEngine", "Lutris per-game YAML configuration file.");
    }
    if (key == QLatin1String("lutris_install_dir")) {
        return QCoreApplication::translate("HostedAppEngine", "Lutris game installation directory.");
    }
    if (key == QLatin1String("lutris_wine_prefix")) {
        return QCoreApplication::translate("HostedAppEngine", "Dedicated Lutris Wine prefix for this game.");
    }
    if (key == QLatin1String("heroic_config_json")) {
        return QCoreApplication::translate("HostedAppEngine", "Heroic per-game Wine/Proton configuration file.");
    }
    if (key == QLatin1String("heroic_install_dir")) {
        return QCoreApplication::translate("HostedAppEngine", "Heroic full game installation directory.");
    }
    if (key == QLatin1String("heroic_wine_prefix")) {
        return QCoreApplication::translate("HostedAppEngine", "Heroic Wine/Proton prefix for this game.");
    }
    if (key == QLatin1String("bottles_manifest")) {
        return QCoreApplication::translate("HostedAppEngine", "Bottles container manifest (runner, DLLs, and environment).");
    }
    if (key == QLatin1String("bottles_prefix")) {
        return QCoreApplication::translate("HostedAppEngine", "Bottles isolated Wine prefix for this application.");
    }
    if (key == QLatin1String("prism_config")) {
        return QCoreApplication::translate("HostedAppEngine", "Prism Launcher instance configuration file.");
    }
    if (key == QLatin1String("prism_logs")) {
        return QCoreApplication::translate("HostedAppEngine", "Minecraft instance runtime logs. Safe to clear.");
    }
    if (key == QLatin1String("prism_crash_reports")) {
        return QCoreApplication::translate("HostedAppEngine", "Minecraft instance crash reports. Safe to clear.");
    }
    if (key == QLatin1String("prism_instance_dir")) {
        return QCoreApplication::translate("HostedAppEngine", "Prism Launcher instance directory (worlds, mods, and settings).");
    }
    if (key == QLatin1String("wine_dedicated_prefix")) {
        return QCoreApplication::translate("HostedAppEngine", "Dedicated Wine prefix (WINEPREFIX) for this application.");
    }
    if (key == QLatin1String("web_app_user_data_dir")) {
        return QCoreApplication::translate("HostedAppEngine", "Isolated Web App browser profile directory (--user-data-dir).");
    }
    if (key == QLatin1String("firefox_pwa_profile")) {
        return QCoreApplication::translate("HostedAppEngine", "Firefox PWA (firefoxpwa) isolated profile directory.");
    }
    if (key == QLatin1String("chromium_pwa_dir")) {
        return QCoreApplication::translate("HostedAppEngine", "Browser Web App (PWA) icon and manifest directory.");
    }
    return {};
}

void appendHostedPathsFromJson(const QJsonArray &arr, QVector<AppDataPath> &out)
{
    for (const QJsonValue &v : arr) {
        if (!v.isObject()) {
            continue;
        }
        const QJsonObject o = v.toObject();
        const QString path = o.value(QStringLiteral("path")).toString();
        bool dup = false;
        for (const AppDataPath &existing : out) {
            if (existing.path == path) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        AppDataPath item;
        item.path = path;
        item.category = categoryFromKey(o.value(QStringLiteral("category")).toString());
        item.confidence = MatchConfidence::Exact;
        item.isDirectory = o.value(QStringLiteral("is_directory")).toBool(false);
        item.isSymlink = false;
        item.defaultSelected = o.value(QStringLiteral("default_selected")).toBool(false);
        item.note = localizedNoteForKey(o.value(QStringLiteral("note_kind")).toString());
        out.append(std::move(item));
    }
}

} // namespace

HostedAppEngine::LutrisGameMeta HostedAppEngine::parseLutrisGameYaml(const QString &yamlContent,
                                                                     const QString &yamlPath)
{
    QJsonObject req;
    req.insert(QStringLiteral("yaml_content"), yamlContent);
    req.insert(QStringLiteral("yaml_path"), yamlPath);
    const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_hosted_parse_lutris_yaml_json, req);
    LutrisGameMeta meta;
    meta.yamlPath = resp.value(QStringLiteral("yaml_path")).toString();
    meta.installDir = resp.value(QStringLiteral("install_dir")).toString();
    meta.winePrefix = resp.value(QStringLiteral("wine_prefix")).toString();
    return meta;
}

bool HostedAppEngine::detectAndClassify(DesktopAppInfo &app, const QString &homeDir)
{
    QJsonObject req;
    req.insert(QStringLiteral("is_app_image"), app.origin == AppOrigin::AppImage);
    req.insert(QStringLiteral("desktop_id"), app.desktopId);
    req.insert(QStringLiteral("name"), app.name);
    req.insert(QStringLiteral("icon_name"), app.iconName);
    req.insert(QStringLiteral("desktop_file_path"), app.desktopFilePath);
    req.insert(QStringLiteral("exec_raw"), app.execRaw);
    req.insert(QStringLiteral("binary_name"), app.binaryName);
    req.insert(QStringLiteral("flatpak_id"), app.flatpakId);
    req.insert(QStringLiteral("home_dir"), homeDir);

    const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_hosted_detect_json, req);
    if (!resp.value(QStringLiteral("matched")).toBool(false)) {
        return false;
    }

    app.origin = AppOrigin::Hosted;
    app.xbpsPackage.clear();
    app.xbpsPackageVersion.clear();
    app.flatpakId.clear();
    app.resolvedBinaryPath.clear();

    app.hostedKind = hostedKindFromKey(resp.value(QStringLiteral("hosted_kind")).toString());
    app.hostedPlatform = platformLabelForKey(resp.value(QStringLiteral("platform_kind")).toString());
    app.hostedAppId = resp.value(QStringLiteral("hosted_app_id")).toString();
    app.hostedInstallDir = resp.value(QStringLiteral("hosted_install_dir")).toString();
    app.hostedWinePrefix = resp.value(QStringLiteral("hosted_wine_prefix")).toString();
    const QString resolved = resp.value(QStringLiteral("resolved_binary_path")).toString();
    if (!resolved.isEmpty()) {
        app.resolvedBinaryPath = resolved;
    }
    return true;
}

void HostedAppEngine::resolvePaths(DesktopAppInfo &app,
                                   const QString &homeDir,
                                   QVector<AppDataPath> &out)
{
    if (app.origin != AppOrigin::Hosted) {
        return;
    }
    QJsonObject req;
    req.insert(QStringLiteral("is_hosted"), true);
    req.insert(QStringLiteral("hosted_kind"), hostedKindToKey(app.hostedKind));
    req.insert(QStringLiteral("desktop_id"), app.desktopId);
    req.insert(QStringLiteral("name"), app.name);
    req.insert(QStringLiteral("exec_raw"), app.execRaw);
    req.insert(QStringLiteral("hosted_app_id"), app.hostedAppId);
    req.insert(QStringLiteral("hosted_install_dir"), app.hostedInstallDir);
    req.insert(QStringLiteral("hosted_wine_prefix"), app.hostedWinePrefix);
    req.insert(QStringLiteral("home_dir"), homeDir);

    const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_hosted_resolve_json, req);
    const QString installDir = resp.value(QStringLiteral("hosted_install_dir")).toString();
    if (!installDir.isEmpty()) {
        app.hostedInstallDir = installDir;
    }
    const QString winePfx = resp.value(QStringLiteral("hosted_wine_prefix")).toString();
    if (!winePfx.isEmpty()) {
        app.hostedWinePrefix = winePfx;
    }
    const QString resolvedBin = resp.value(QStringLiteral("resolved_binary_path")).toString();
    if (!resolvedBin.isEmpty()) {
        app.resolvedBinaryPath = resolvedBin;
    }
    appendHostedPathsFromJson(resp.value(QStringLiteral("paths")).toArray(), out);
}
