#include "orphanscanner.h"

#include "apppathresolver.h"
#include "livestorageanalyzer.h"
#include "rustbridge.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QProcess>
#include <QStandardPaths>

#include <unistd.h>
#include <utility>

namespace
{
QString cleanAbs(const QString &path)
{
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

QJsonArray setToJsonArray(const QSet<QString> &set)
{
    QJsonArray arr;
    for (const QString &s : set) {
        arr.append(s);
    }
    return arr;
}

QJsonArray listToJsonArray(const QStringList &list)
{
    QJsonArray arr;
    for (const QString &s : list) {
        arr.append(s);
    }
    return arr;
}

QSet<QString> jsonArrayToSet(const QJsonArray &arr)
{
    QSet<QString> out;
    out.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        out.insert(v.toString());
    }
    return out;
}

EntryCategory categoryFromKey(const QString &key)
{
    if (key == QLatin1String("cache")) return EntryCategory::Cache;
    if (key == QLatin1String("state")) return EntryCategory::State;
    if (key == QLatin1String("data")) return EntryCategory::Data;
    if (key == QLatin1String("flatpak_override")) return EntryCategory::FlatpakOverride;
    return EntryCategory::Config;
}

QString localizeReason(const QString &kind, const QString &arg)
{
    if (kind == QLatin1String("flatpak_browser_stub")) {
        return QCoreApplication::translate(
            "OrphanScanner",
            "Uninstalled Flatpak browser stub (auto-created by KDE plasma-browser-integration)");
    }
    if (kind == QLatin1String("flatpak_not_installed")) {
        return QCoreApplication::translate(
            "OrphanScanner",
            "Flatpak app '%1' is not installed")
            .arg(arg);
    }
    if (kind == QLatin1String("plasma_override_uninstalled_browser")) {
        return QCoreApplication::translate(
            "OrphanScanner",
            "KDE plasma-browser-integration override for uninstalled browser '%1'")
            .arg(arg);
    }
    if (kind == QLatin1String("flatpak_override_uninstalled_app")) {
        return QCoreApplication::translate(
            "OrphanScanner",
            "Flatpak override for uninstalled app '%1'")
            .arg(arg);
    }
    if (kind == QLatin1String("broken_symlink")) {
        return QCoreApplication::translate(
            "OrphanScanner",
            "Broken symlink pointing to missing target '%1'")
            .arg(arg);
    }
    if (kind == QLatin1String("curated_leftover")) {
        return QCoreApplication::translate(
            "OrphanScanner",
            "Leftover from uninstalled app '%1' (matched curated app rule)")
            .arg(arg);
    }
    if (kind == QLatin1String("orphan_kxmlgui")) {
        return QCoreApplication::translate(
            "OrphanScanner",
            "Orphaned KDE UI layout folder for uninstalled app '%1'")
            .arg(arg);
    }
    if (kind == QLatin1String("broken_launcher_symlink")) {
        return QCoreApplication::translate(
            "OrphanScanner",
            "Broken desktop launcher symlink pointing to missing target '%1'")
            .arg(arg);
    }
    if (kind == QLatin1String("broken_autostart_flatpak")) {
        return QCoreApplication::translate(
            "OrphanScanner",
            "Broken autostart entry referencing uninstalled Flatpak '%1'")
            .arg(arg);
    }
    if (kind == QLatin1String("broken_launcher_flatpak")) {
        return QCoreApplication::translate(
            "OrphanScanner",
            "Broken user launcher referencing uninstalled Flatpak '%1'")
            .arg(arg);
    }
    if (kind == QLatin1String("broken_autostart_missing_exec")) {
        return QCoreApplication::translate(
            "OrphanScanner",
            "Broken autostart entry pointing to missing executable '%1'")
            .arg(arg);
    }
    if (kind == QLatin1String("broken_launcher_missing_exec")) {
        return QCoreApplication::translate(
            "OrphanScanner",
            "Broken user launcher pointing to missing executable '%1'")
            .arg(arg);
    }
    return QCoreApplication::translate(
        "OrphanScanner",
        "No matching installed app, XBPS package, or binary found for '%1'")
        .arg(arg);
}
} // namespace

OrphanScanner::OrphanScanner(const QString &homeDir)
    : m_homeDir(cleanAbs(homeDir.isEmpty() ? QDir::homePath() : homeDir))
{
}

OrphanScanner::EnvironmentSnapshot OrphanScanner::captureEnvironment(
    const QString &homeDir,
    const QSet<QString> *preloadedXbpsPackages,
    const QSet<QString> *preloadedRunningProcesses)
{
    const QString home = cleanAbs(homeDir.isEmpty() ? QDir::homePath() : homeDir);

    // Installed XBPS packages on Void Linux (reused from caller when available, else xbps-query -l).
    QSet<QString> xbpsPackages;
    if (preloadedXbpsPackages) {
        xbpsPackages = *preloadedXbpsPackages;
    } else {
        const QString xbpsQuery = QStandardPaths::findExecutable(QStringLiteral("xbps-query"));
        if (!xbpsQuery.isEmpty()) {
            QProcess proc;
            proc.start(xbpsQuery, {QStringLiteral("-l")});
            if (!proc.waitForFinished(10000)) {
                proc.kill();
                proc.waitForFinished(1000);
            } else if (proc.exitCode() == 0) {
                const QString output = QString::fromUtf8(proc.readAllStandardOutput());
                const QStringList lines = output.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                for (const QString &line : lines) {
                    const QStringList cols = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                    if (cols.size() >= 2) {
                        const QString pkgVer = cols.at(1);
                        const int lastDash = pkgVer.lastIndexOf(QLatin1Char('-'));
                        const QString pkgName = (lastDash > 0 ? pkgVer.left(lastDash) : pkgVer).toLower();
                        xbpsPackages.insert(pkgName);
                    }
                }
            }
        }
    }

    QJsonObject req;
    req.insert(QStringLiteral("home_dir"), home);
    req.insert(QStringLiteral("uid"), static_cast<qint64>(::getuid()));
    req.insert(QStringLiteral("path_env"), qEnvironmentVariable("PATH"));
    req.insert(QStringLiteral("preloaded_xbps_packages"), setToJsonArray(xbpsPackages));
    if (preloadedRunningProcesses) {
        req.insert(QStringLiteral("preloaded_running_processes"), setToJsonArray(*preloadedRunningProcesses));
    }

    const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_orphans_capture_env_json, req);

    EnvironmentSnapshot env;
    env.populated = resp.value(QStringLiteral("populated")).toBool(true);
    env.installedFlatpakIds = jsonArrayToSet(resp.value(QStringLiteral("installed_flatpak_ids")).toArray());
    env.installedFlatpakRuntimes = jsonArrayToSet(resp.value(QStringLiteral("installed_flatpak_runtimes")).toArray());
    env.installedXbpsPackages = jsonArrayToSet(resp.value(QStringLiteral("installed_xbps_packages")).toArray());
    env.installedExecutables = jsonArrayToSet(resp.value(QStringLiteral("installed_executables")).toArray());
    env.allDesktopStems = jsonArrayToSet(resp.value(QStringLiteral("all_desktop_stems")).toArray());
    env.runningProcessNames = jsonArrayToSet(resp.value(QStringLiteral("running_process_names")).toArray());
    return env;
}

QVector<OrphanItem> OrphanScanner::scan(const QVector<DesktopAppInfo> &installedApps,
                                        const AppPathResolver &resolver,
                                        const EnvironmentSnapshot *overrideEnv) const
{
    const bool usingOverrideEnv = (overrideEnv && overrideEnv->populated);
    const EnvironmentSnapshot env = usingOverrideEnv
        ? *overrideEnv
        : captureEnvironment(m_homeDir);

    QJsonObject envObj;
    envObj.insert(QStringLiteral("populated"), env.populated);
    envObj.insert(QStringLiteral("installed_flatpak_ids"), setToJsonArray(env.installedFlatpakIds));
    envObj.insert(QStringLiteral("installed_flatpak_runtimes"), setToJsonArray(env.installedFlatpakRuntimes));
    envObj.insert(QStringLiteral("installed_xbps_packages"), setToJsonArray(env.installedXbpsPackages));
    envObj.insert(QStringLiteral("installed_executables"), setToJsonArray(env.installedExecutables));
    envObj.insert(QStringLiteral("all_desktop_stems"), setToJsonArray(env.allDesktopStems));
    envObj.insert(QStringLiteral("running_process_names"), setToJsonArray(env.runningProcessNames));

    QJsonArray appsArr;
    for (const DesktopAppInfo &app : installedApps) {
        QJsonObject obj;
        obj.insert(QStringLiteral("desktop_id"), app.desktopId);
        obj.insert(QStringLiteral("binary_name"), app.binaryName);
        obj.insert(QStringLiteral("name"), app.name);
        obj.insert(QStringLiteral("flatpak_id"), app.flatpakId);
        obj.insert(QStringLiteral("appimage_slug"), app.appImageSlug);
        obj.insert(QStringLiteral("xbps_package"), app.xbpsPackage);
        obj.insert(QStringLiteral("startup_wm_class"), app.startupWMClass);
        QJsonArray pathsArr;
        for (const AppDataPath &p : app.paths) {
            pathsArr.append(p.path);
        }
        obj.insert(QStringLiteral("claimed_paths"), pathsArr);
        appsArr.append(obj);
    }

    QJsonArray rulesArr;
    for (const AppPathResolver::CuratedRule &rule : resolver.rules()) {
        QJsonObject obj;
        obj.insert(QStringLiteral("desktop_ids"), listToJsonArray(rule.desktopIds));
        obj.insert(QStringLiteral("binaries"), listToJsonArray(rule.binaries));
        obj.insert(QStringLiteral("flatpak_ids"), listToJsonArray(rule.flatpakIds));
        QJsonArray relPaths;
        for (const AppPathResolver::CuratedEntry &e : rule.entries) {
            relPaths.append(e.relativePath);
        }
        obj.insert(QStringLiteral("entry_relative_paths"), relPaths);
        rulesArr.append(obj);
    }

    QJsonObject req;
    req.insert(QStringLiteral("home_dir"), m_homeDir);
    req.insert(QStringLiteral("appimage_root_dir"), resolver.appImageRootDir());
    req.insert(QStringLiteral("protected_paths"), setToJsonArray(resolver.protectedPaths()));
    req.insert(QStringLiteral("using_override_env"), usingOverrideEnv);
    req.insert(QStringLiteral("path_env"), qEnvironmentVariable("PATH"));
    req.insert(QStringLiteral("env"), envObj);
    req.insert(QStringLiteral("installed_apps"), appsArr);
    req.insert(QStringLiteral("curated_rules"), rulesArr);

    const QJsonArray arr = NexoidRust::callJsonArray(&nexoid_orphans_scan_json, req);

    QVector<OrphanItem> orphans;
    orphans.reserve(arr.size());
    for (const QJsonValue &val : arr) {
        const QJsonObject obj = val.toObject();
        OrphanItem item;
        item.path = obj.value(QStringLiteral("path")).toString();
        item.appHint = obj.value(QStringLiteral("app_hint")).toString();
        item.category = categoryFromKey(obj.value(QStringLiteral("category")).toString());
        item.isFlatpak = obj.value(QStringLiteral("is_flatpak")).toBool();
        item.isBrowserIntegrationStub = obj.value(QStringLiteral("is_browser_integration_stub")).toBool();
        item.isBrokenLauncher = obj.value(QStringLiteral("is_broken_launcher")).toBool();
        item.isBrokenSymlink = obj.value(QStringLiteral("is_broken_symlink")).toBool();
        item.isDirectory = obj.value(QStringLiteral("is_directory")).toBool();
        item.reason = localizeReason(
            obj.value(QStringLiteral("reason_kind")).toString(),
            obj.value(QStringLiteral("reason_arg")).toString());

        if (!item.isBrokenSymlink) {
            const auto insp = LiveStorageAnalyzer::inspectPath(item.path, item.category);
            item.note = insp.summary;
            if (!item.isBrokenLauncher) {
                item.contentSummary = insp.fileContentSummary;
            }
        }
        orphans.append(std::move(item));
    }

    return orphans;
}
