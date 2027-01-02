#include "uninstallengine.h"

#include "appimagemanager.h"
#include "apppathresolver.h"
#include "kderefreshengine.h"
#include "resetengine.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>

#include <unistd.h>
#include <utility>

namespace
{
QString cleanAbs(const QString &path)
{
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

bool isSharedSystemBinary(const QString &name)
{
    static const QSet<QString> shared = {
        QStringLiteral("sh"),
        QStringLiteral("dash"),
        QStringLiteral("bash"),
        QStringLiteral("zsh"),
        QStringLiteral("fish"),
        QStringLiteral("env"),
        QStringLiteral("python"),
        QStringLiteral("python3"),
        QStringLiteral("perl"),
        QStringLiteral("ruby"),
        QStringLiteral("node"),
        QStringLiteral("java"),
        QStringLiteral("flatpak"),
        QStringLiteral("sudo"),
        QStringLiteral("su"),
        QStringLiteral("pkexec"),
        QStringLiteral("xdg-open"),
        QStringLiteral("kcmshell6"),
        QStringLiteral("kstart"),
    };
    return shared.contains(name.toLower());
}

bool isAppSpecificIconName(const QString &iconName, const DesktopAppInfo &app)
{
    if (iconName.isEmpty() || iconName.contains(QLatin1Char('/')) || iconName.contains(QStringLiteral(".."))) {
        return false;
    }
    const QString low = iconName.toLower();
    const QString idLow = app.desktopId.toLower();
    const QString binLow = app.binaryName.toLower();
    const QString nameLow = app.name.trimmed().toLower();
    return low == idLow || low == binLow || (!nameLow.isEmpty() && !nameLow.contains(QLatin1Char(' ')) && low == nameLow);
}

void collectMatchingIcons(const QString &hicolorDir, const QString &iconStem, QStringList &out)
{
    QDir root(hicolorDir);
    if (!root.exists() || iconStem.size() < 3) {
        return;
    }
    const QStringList sizeDirs = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &sz : sizeDirs) {
        QDir appsDir(root.filePath(sz + QStringLiteral("/apps")));
        if (!appsDir.exists()) {
            continue;
        }
        const QFileInfoList files = appsDir.entryInfoList(
            {iconStem + QStringLiteral(".*"), iconStem + QStringLiteral("-brand.*")},
            QDir::Files);
        for (const QFileInfo &fi : files) {
            const QString p = cleanAbs(fi.absoluteFilePath());
            if (!out.contains(p)) {
                out.append(p);
            }
        }
    }
}
} // namespace

UninstallEngine::UninstallEngine(const QString &homeDir, const QString &appImageRootDir)
    : m_homeDir(cleanAbs(homeDir.isEmpty() ? QDir::homePath() : homeDir))
    , m_appImageRootDir(cleanAbs(appImageRootDir.isEmpty() ? AppImageManager::defaultRootDir() : appImageRootDir))
{
}

namespace
{
const QSet<QString> &protectedDesktopIdSet()
{
    static const QSet<QString> ids = {
        QStringLiteral("systemsettings"),
        QStringLiteral("kdesystemsettings"),
        QStringLiteral("org.kde.kwalletmanager"),
        QStringLiteral("org.kde.kinfocenter"),
        QStringLiteral("org.kde.kmenuedit"),
        QStringLiteral("org.kde.khelpcenter"),
        QStringLiteral("org.kde.plasma.emojier"),
        QStringLiteral("nvidia-settings"),
        QStringLiteral("org.freedesktop.ibus.setup"),
    };
    return ids;
}

const QSet<QString> &protectedPackageSet()
{
    static const QSet<QString> pkgs = {
        QStringLiteral("plasma-desktop"),
        QStringLiteral("plasma-workspace"),
        QStringLiteral("kwin"),
        QStringLiteral("systemsettings"),
        QStringLiteral("kwalletmanager"),
        QStringLiteral("kf6-kwallet"),
        QStringLiteral("kinfocenter"),
        QStringLiteral("kmenuedit"),
        QStringLiteral("khelpcenter"),
        QStringLiteral("nvidia"),
        QStringLiteral("nvidia-dkms"),
        QStringLiteral("nvidia-libs"),
        QStringLiteral("mesa"),
        QStringLiteral("mesa-dri"),
        QStringLiteral("xorg-server-xwayland"),
        QStringLiteral("wayland"),
        QStringLiteral("ibus"),
        QStringLiteral("dbus"),
        QStringLiteral("elogind"),
        QStringLiteral("runit"),
        QStringLiteral("xbps"),
        QStringLiteral("base-system"),
        QStringLiteral("glibc"),
        QStringLiteral("musl"),
        QStringLiteral("pipewire"),
        QStringLiteral("wireplumber"),
        QStringLiteral("fish-shell"),
        QStringLiteral("bash"),
    };
    return pkgs;
}
} // namespace

bool UninstallEngine::isProtectedPackageName(const QString &pkgName, bool allowProtectedSystem)
{
    const QString low = pkgName.toLower();
    if (low == QLatin1String("nexoid")) {
        return true;
    }
    if (allowProtectedSystem) {
        return false;
    }
    return protectedDesktopIdSet().contains(low) || protectedPackageSet().contains(low);
}

bool UninstallEngine::isProtectedFromUninstall(const DesktopAppInfo &app,
                                               QString *reasonOut,
                                               bool allowProtectedSystem)
{
    const auto block = [&](const QString &msg) {
        if (reasonOut) {
            *reasonOut = msg;
        }
        return true;
    };

    const QString idLow = app.desktopId.toLower();
    const QString binLow = app.binaryName.toLower();
    const QString pkgLow = app.xbpsPackage.toLower();

    if (idLow == QLatin1String("nexoid") || binLow == QLatin1String("nexoid")) {
        return block(QCoreApplication::translate(
            "UninstallEngine",
            "Nexoid cannot uninstall itself while running."));
    }

    // Hosted apps managed by external launchers (Steam, Lutris, Heroic, Bottles, Prism)
    // must NEVER be uninstalled via XBPS/Flatpak (that would remove the parent launcher!).
    if (app.origin == AppOrigin::Hosted) {
        if (app.hostedKind == HostedAppKind::Steam) {
            return block(
                app.hostedAppId.isEmpty()
                    ? QCoreApplication::translate(
                          "UninstallEngine",
                          "Managed by Steam — uninstall this game inside Steam so library manifests stay clean. You can still clean its shader cache or Proton data in Nexoid.")
                    : QCoreApplication::translate(
                          "UninstallEngine",
                          "Managed by Steam (App ID %1) — uninstall this game inside Steam so library manifests stay clean. You can still clean its shader cache or Proton data in Nexoid.")
                          .arg(app.hostedAppId));
        }
        if (app.hostedKind == HostedAppKind::Lutris
            || app.hostedKind == HostedAppKind::Heroic
            || app.hostedKind == HostedAppKind::Bottles
            || app.hostedKind == HostedAppKind::PrismLauncher) {
            const QString host = app.hostedPlatform.isEmpty() ? QStringLiteral("its launcher") : app.hostedPlatform;
            return block(QCoreApplication::translate(
                             "UninstallEngine",
                             "Managed by %1 — uninstall this app inside %1 so its library stays consistent. You can still inspect or clean its local files in Nexoid.")
                             .arg(host));
        }
    }

    if (allowProtectedSystem) {
        return false;
    }

    if (protectedDesktopIdSet().contains(idLow)) {
        return block(QCoreApplication::translate(
                         "UninstallEngine",
                         "Protected desktop or driver component (%1) cannot be uninstalled here.")
                         .arg(app.name));
    }

    if (!pkgLow.isEmpty() && protectedPackageSet().contains(pkgLow)) {
        return block(QCoreApplication::translate(
                         "UninstallEngine",
                         "Protected system/driver XBPS package (%1) cannot be uninstalled here.")
                         .arg(app.xbpsPackage));
    }

    return false;
}

bool UninstallEngine::isAllowedAppImageRootPath(const QString &path) const
{
    const QString cleaned = cleanAbs(path);
    if (cleaned.isEmpty() || cleaned.contains(QStringLiteral("..")) || m_appImageRootDir.isEmpty()) {
        return false;
    }
    const QString canonicalRoot = QFileInfo(m_appImageRootDir).canonicalFilePath();
    const QString effectiveRoot = canonicalRoot.isEmpty() ? m_appImageRootDir : QDir::cleanPath(canonicalRoot);
    const QString prefix = effectiveRoot + QLatin1Char('/');

    const QFileInfo fi(cleaned);
    const QString candidate = (fi.exists() && !fi.isSymLink() && !fi.canonicalFilePath().isEmpty())
        ? QDir::cleanPath(fi.canonicalFilePath())
        : cleaned;
    if (!candidate.startsWith(prefix)) {
        return false;
    }
    const QString rel = candidate.mid(prefix.size());
    // Must be a single direct child folder (<appImageRoot>/<slug>), never root itself or nested subpaths.
    return !rel.isEmpty() && !rel.contains(QLatin1Char('/'));
}

bool UninstallEngine::isAllowedLocalRootPath(const QString &path) const
{
    const QString cleaned = cleanAbs(path);
    if (cleaned.isEmpty() || cleaned.contains(QStringLiteral(".."))) {
        return false;
    }
    if (isAllowedAppImageRootPath(cleaned)) {
        return true;
    }
    static const QStringList allowedPrefixes = {
        QStringLiteral("/usr/local/bin/"),
        QStringLiteral("/usr/local/share/applications/"),
        QStringLiteral("/usr/local/share/icons/hicolor/"),
        QStringLiteral("/usr/local/share/knotifications6/"),
        QStringLiteral("/usr/bin/"),
        QStringLiteral("/usr/share/applications/"),
    };
    for (const QString &pref : allowedPrefixes) {
        if (cleaned.startsWith(pref) && cleaned.size() > pref.size()) {
            return true;
        }
    }
    return false;
}

void UninstallEngine::collectLocalArtifacts(const DesktopAppInfo &app, UninstallPlan &plan) const
{
    const QString homePrefix = m_homeDir + QLatin1Char('/');
    auto addArtifact = [&](const QString &path) {
        if (path.isEmpty()) {
            return;
        }
        const QString cleaned = cleanAbs(path);
        const QFileInfo fi(cleaned);
        if (!fi.exists() && !fi.isSymLink()) {
            return;
        }
        if (cleaned.startsWith(homePrefix)) {
            if (!plan.userPathsToRemove.contains(cleaned)) {
                plan.userPathsToRemove.append(cleaned);
            }
        } else if (isAllowedLocalRootPath(cleaned)) {
            if (!plan.rootPathsToRemove.contains(cleaned)) {
                plan.rootPathsToRemove.append(cleaned);
            }
        }
    };

    // 1. Desktop file
    addArtifact(app.desktopFilePath);

    // 2. Resolved binary (skip shared interpreters / shells)
    if (!app.resolvedBinaryPath.isEmpty() && !isSharedSystemBinary(app.binaryName)) {
        addArtifact(app.resolvedBinaryPath);
    }

    // 3. App-specific hicolor theme icons
    if (isAppSpecificIconName(app.iconName, app)) {
        QStringList userIcons;
        collectMatchingIcons(m_homeDir + QStringLiteral("/.local/share/icons/hicolor"), app.iconName, userIcons);
        for (const QString &p : userIcons) {
            addArtifact(p);
        }

        QStringList localSysIcons;
        collectMatchingIcons(QStringLiteral("/usr/local/share/icons/hicolor"), app.iconName, localSysIcons);
        for (const QString &p : localSysIcons) {
            addArtifact(p);
        }
    }

    // 4. Optional knotifications6 notifyrc under /usr/local
    if (!app.desktopId.isEmpty()) {
        const QString notifyPath = QStringLiteral("/usr/local/share/knotifications6/%1.notifyrc").arg(app.desktopId);
        if (QFileInfo::exists(notifyPath)) {
            addArtifact(notifyPath);
        }
    }
}

UninstallEngine::UninstallPlan UninstallEngine::buildPlan(const DesktopAppInfo &app,
                                                          bool runLiveXbpsDryRun,
                                                          bool allowProtectedSystem) const
{
    UninstallPlan plan;

    QString blockReason;
    if (isProtectedFromUninstall(app, &blockReason, allowProtectedSystem)) {
        plan.allowed = false;
        plan.blockReason = blockReason;
        return plan;
    }

    // Collect all user data/config/cache/state paths for full trace removal.
    plan.userDataPaths = app.paths;
    if (app.origin == AppOrigin::Flatpak && !app.flatpakId.isEmpty()) {
        const QString fpDir = cleanAbs(m_homeDir + QStringLiteral("/.var/app/") + app.flatpakId);
        if (QFileInfo::exists(fpDir)) {
            AppDataPath rootFp;
            rootFp.path = fpDir;
            rootFp.category = EntryCategory::Data;
            rootFp.isDirectory = true;
            rootFp.note = QCoreApplication::translate("UninstallEngine", "Entire Flatpak sandbox data directory (~/.var/app/%1).").arg(app.flatpakId);
            plan.userDataPaths.append(rootFp);
        }
        const QString ovPath = cleanAbs(m_homeDir + QStringLiteral("/.local/share/flatpak/overrides/") + app.flatpakId);
        if (QFileInfo::exists(ovPath)) {
            bool already = false;
            for (const AppDataPath &p : plan.userDataPaths) {
                if (cleanAbs(p.path) == ovPath) {
                    already = true;
                    break;
                }
            }
            if (!already) {
                AppDataPath ov;
                ov.path = ovPath;
                ov.category = EntryCategory::FlatpakOverride;
                ov.note = QCoreApplication::translate("UninstallEngine", "Per-app Flatpak sandbox override.");
                plan.userDataPaths.append(ov);
            }
        }
    }

    if (app.origin == AppOrigin::AppImage) {
        const QString appRoot = cleanAbs(app.appImageRootDir);
        const QString desktopPath = app.desktopFilePath.isEmpty() ? QString() : cleanAbs(app.desktopFilePath);
        const bool validAppRoot = !appRoot.isEmpty() && isAllowedAppImageRootPath(appRoot);
        const bool rootExists = validAppRoot && QFileInfo::exists(appRoot);
        const bool desktopExists = !desktopPath.isEmpty() && QFileInfo::exists(desktopPath);

        if (!rootExists && !desktopExists) {
            plan.allowed = false;
            plan.blockReason = QCoreApplication::translate(
                                   "UninstallEngine",
                                   "No removable AppImage folder or desktop entry was found for %1.")
                                   .arg(app.name);
            return plan;
        }

        // Ensure isolated data folders under /nexoidappimg/<slug>/{config,data,cache,state} are represented
        // in userDataPaths even if the caller didn't pre-run AppPathResolver.
        if (rootExists) {
            const QVector<QPair<QString, EntryCategory>> isolatedSubs = {
                {QStringLiteral("config"), EntryCategory::Config},
                {QStringLiteral("cache"), EntryCategory::Cache},
                {QStringLiteral("state"), EntryCategory::State},
                {QStringLiteral("data"), EntryCategory::Data},
            };
            for (const auto &[subName, cat] : isolatedSubs) {
                const QString subPath = cleanAbs(appRoot + QLatin1Char('/') + subName);
                const QFileInfo sfi(subPath);
                if (!sfi.exists() || !sfi.isDir()) {
                    continue;
                }
                QDirIterator subIt(subPath, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
                if (!subIt.hasNext()) {
                    continue;
                }
                bool covered = false;
                for (const AppDataPath &existing : plan.userDataPaths) {
                    const QString cleanExisting = cleanAbs(existing.path);
                    if (cleanExisting == subPath || cleanExisting.startsWith(subPath + QLatin1Char('/'))) {
                        covered = true;
                        break;
                    }
                }
                if (!covered) {
                    AppDataPath entry;
                    entry.path = subPath;
                    entry.category = cat;
                    entry.confidence = MatchConfidence::Exact;
                    entry.isDirectory = true;
                    plan.userDataPaths.append(entry);
                }
            }
        }

        const QString homePrefix = m_homeDir + QLatin1Char('/');
        if (desktopExists) {
            if (desktopPath.startsWith(homePrefix)) {
                plan.userPathsToRemove.append(desktopPath);
            } else if (isAllowedLocalRootPath(desktopPath)) {
                plan.rootPathsToRemove.append(desktopPath);
            }
        }

        if (rootExists) {
            const bool parentWritable =
                ::access(QFile::encodeName(m_appImageRootDir).constData(), W_OK | X_OK) == 0;
            const bool selfWritable =
                ::access(QFile::encodeName(appRoot).constData(), W_OK | X_OK) == 0;
            if (parentWritable && selfWritable) {
                plan.userPathsToRemove.append(appRoot);
            } else {
                plan.rootPathsToRemove.append(appRoot);
            }
        }

        plan.allowed = true;
        plan.requiresSudo = !plan.rootPathsToRemove.isEmpty();
        plan.commandDisplay = plan.requiresSudo
            ? QCoreApplication::translate("UninstallEngine", "Remove AppImage folder %1 (via sudo) and desktop entry").arg(appRoot)
            : QCoreApplication::translate("UninstallEngine", "Remove AppImage folder %1 and desktop entry (no sudo required)").arg(appRoot);
        return plan;
    }

    if (app.origin == AppOrigin::Flatpak) {
        if (app.flatpakId.isEmpty()) {
            plan.allowed = false;
            plan.blockReason = QCoreApplication::translate("UninstallEngine", "Could not determine Flatpak application ID.");
            return plan;
        }
        plan.allowed = true;
        // Flatpak handles --system authorization natively via Polkit (wheel group needs no sudo,
        // and running as the regular user ensures --delete-data targets the user's ~/.var/app).
        plan.requiresSudo = false;
        const QString scope = app.flatpakIsSystem ? QStringLiteral("--system") : QStringLiteral("--user");
        plan.commandDisplay = QStringLiteral("flatpak uninstall %1 --delete-data -y %2")
                                  .arg(scope, app.flatpakId);
        return plan;
    }

    if (app.origin == AppOrigin::Native) {
        if (app.xbpsPackage.isEmpty()) {
            plan.allowed = false;
            plan.blockReason = QCoreApplication::translate("UninstallEngine", "Could not determine the owning XBPS package for %1.").arg(app.name);
            return plan;
        }
        plan.allowed = true;
        plan.requiresSudo = true;
        plan.commandDisplay = QStringLiteral("sudo xbps-remove -R -y %1").arg(app.xbpsPackage);

        if (runLiveXbpsDryRun) {
            const QString xbpsRemove = QStandardPaths::findExecutable(QStringLiteral("xbps-remove"));
            if (!xbpsRemove.isEmpty()) {
                QProcess proc;
                proc.start(xbpsRemove, {QStringLiteral("-R"), QStringLiteral("-n"), app.xbpsPackage});
                if (proc.waitForFinished(5000)) {
                    const QString out = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
                    const QString err = QString::fromUtf8(proc.readAllStandardError()).trimmed();
                    const QString combined = (!out.isEmpty() && !err.isEmpty())
                        ? (out + QLatin1Char('\n') + err)
                        : (!out.isEmpty() ? out : err);
                    if (!combined.isEmpty()) {
                        plan.xbpsPreviewLines = combined.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                    }
                    if (proc.exitCode() != 0) {
                        plan.xbpsBlockedByDeps = true;
                    }
                }
            }
        }
        return plan;
    }

    if (app.origin == AppOrigin::Hosted) {
        // Only remove the user's desktop shortcut (and optional user icon) — never touch
        // the host browser, Wine, or launcher binary/package.
        const QString homePrefix = m_homeDir + QLatin1Char('/');
        if (!app.desktopFilePath.isEmpty()) {
            const QString cleanDesktop = cleanAbs(app.desktopFilePath);
            if (QFileInfo::exists(cleanDesktop) && cleanDesktop.startsWith(homePrefix)) {
                plan.userPathsToRemove.append(cleanDesktop);
            }
        }
        if (isAppSpecificIconName(app.iconName, app)) {
            QStringList userIcons;
            collectMatchingIcons(m_homeDir + QStringLiteral("/.local/share/icons/hicolor"), app.iconName, userIcons);
            for (const QString &p : userIcons) {
                if (p.startsWith(homePrefix) && !plan.userPathsToRemove.contains(p)) {
                    plan.userPathsToRemove.append(p);
                }
            }
        }
        if (plan.userPathsToRemove.isEmpty()) {
            plan.allowed = false;
            plan.blockReason = QCoreApplication::translate(
                                   "UninstallEngine",
                                   "No removable user shortcut was found for %1.")
                                   .arg(app.name);
            return plan;
        }
        plan.allowed = true;
        plan.requiresSudo = false;
        plan.commandDisplay = QCoreApplication::translate(
                                  "UninstallEngine",
                                  "Remove %1 shortcut file(s) without uninstalling the host launcher or browser")
                                  .arg(plan.userPathsToRemove.size());
        return plan;
    }

    // Local / user-installed app
    collectLocalArtifacts(app, plan);
    if (plan.rootPathsToRemove.isEmpty() && plan.userPathsToRemove.isEmpty()) {
        plan.allowed = false;
        plan.blockReason = QCoreApplication::translate("UninstallEngine", "No removable local binary or launcher files were found for %1.").arg(app.name);
        return plan;
    }

    plan.allowed = true;
    plan.requiresSudo = !plan.rootPathsToRemove.isEmpty();
    plan.commandDisplay = plan.requiresSudo
        ? QCoreApplication::translate("UninstallEngine", "Remove %1 local system files (via sudo) and %2 user files")
              .arg(plan.rootPathsToRemove.size())
              .arg(plan.userPathsToRemove.size())
        : QCoreApplication::translate("UninstallEngine", "Remove %1 local user files (no sudo required)")
              .arg(plan.userPathsToRemove.size());
    return plan;
}

bool UninstallEngine::verifySudoPassword(const QString &password, QString *errorOut)
{
    const QString sudoBin = QStandardPaths::findExecutable(QStringLiteral("sudo"));
    if (sudoBin.isEmpty()) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("UninstallEngine", "sudo executable was not found in PATH.");
        }
        return false;
    }

    QProcess proc;
    proc.start(sudoBin, {QStringLiteral("-k"), QStringLiteral("-S"), QStringLiteral("-p"), QString(), QStringLiteral("-v")});
    if (!proc.waitForStarted(3000)) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("UninstallEngine", "Could not start sudo.");
        }
        return false;
    }

    QByteArray payload = password.toUtf8();
    payload.append('\n');
    proc.write(payload);
    proc.closeWriteChannel();
    payload.fill('\0');

    if (!proc.waitForFinished(10000)) {
        proc.kill();
        if (errorOut) {
            *errorOut = QCoreApplication::translate("UninstallEngine", "Timed out waiting for sudo authentication.");
        }
        return false;
    }

    if (proc.exitCode() != 0) {
        if (errorOut) {
            const QString err = QString::fromUtf8(proc.readAllStandardError()).trimmed();
            *errorOut = err.isEmpty()
                ? QCoreApplication::translate("UninstallEngine", "Authentication failed (incorrect password).")
                : err;
        }
        return false;
    }
    return true;
}

bool UninstallEngine::runProcessWithOptionalSudo(const QString &program,
                                                 const QStringList &args,
                                                 bool useSudo,
                                                 const QString &sudoPassword,
                                                 QString *outputOut,
                                                 QString *errorOut,
                                                 int timeoutMs)
{
    QProcess proc;
    proc.setProcessChannelMode(QProcess::MergedChannels);

    if (useSudo) {
        const QString sudoBin = QStandardPaths::findExecutable(QStringLiteral("sudo"));
        if (sudoBin.isEmpty()) {
            if (errorOut) {
                *errorOut = QCoreApplication::translate("UninstallEngine", "sudo executable not found.");
            }
            return false;
        }
        QStringList sudoArgs = {QStringLiteral("-S"), QStringLiteral("-p"), QString(), QStringLiteral("--"), program};
        sudoArgs.append(args);
        proc.start(sudoBin, sudoArgs);
    } else {
        proc.start(program, args);
    }

    if (!proc.waitForStarted(5000)) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("UninstallEngine", "Failed to launch %1.").arg(program);
        }
        return false;
    }

    if (useSudo) {
        QByteArray payload = sudoPassword.toUtf8();
        payload.append('\n');
        proc.write(payload);
        proc.closeWriteChannel();
        payload.fill('\0');
    } else {
        proc.closeWriteChannel();
    }

    if (!proc.waitForFinished(timeoutMs)) {
        proc.kill();
        if (errorOut) {
            *errorOut = QCoreApplication::translate("UninstallEngine", "Command timed out: %1").arg(program);
        }
        return false;
    }

    const QString combined = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    if (outputOut) {
        *outputOut = combined;
    }

    if (proc.exitCode() != 0) {
        if (errorOut) {
            *errorOut = combined.isEmpty()
                ? QCoreApplication::translate("UninstallEngine", "%1 exited with code %2.").arg(program).arg(proc.exitCode())
                : combined;
        }
        return false;
    }
    return true;
}

UninstallEngine::UninstallResult UninstallEngine::execute(const DesktopAppInfo &app,
                                                          const UninstallPlan &plan,
                                                          bool removeUserTraces,
                                                          bool createBackupBeforeTraceRemoval,
                                                          const QString &sudoPassword,
                                                          bool triggerRefreshApps) const
{
    UninstallResult result;
    if (!plan.allowed) {
        result.error = plan.blockReason.isEmpty()
            ? QCoreApplication::translate("UninstallEngine", "Uninstall is not allowed for this app.")
            : plan.blockReason;
        return result;
    }

    // Step 1: Uninstall the application itself according to its origin.
    bool tracesHandledByAppImageStep = false;
    if (app.origin == AppOrigin::AppImage) {
        const QString appRoot = cleanAbs(app.appImageRootDir);
        const QString desktopPath = app.desktopFilePath.isEmpty() ? QString() : cleanAbs(app.desktopFilePath);

        // If removing traces, run ResetEngine FIRST so optional .tar.zst backup captures
        // /nexoidappimg/<slug>/{config,data,cache,state} and any $HOME traces before deleting appRoot.
        if (removeUserTraces && !plan.userDataPaths.isEmpty()) {
            QVector<AppDataPath> existingTraces;
            for (const AppDataPath &p : plan.userDataPaths) {
                const QFileInfo fi(p.path);
                if (fi.exists() || fi.isSymLink()) {
                    existingTraces.append(p);
                }
            }
            if (!existingTraces.isEmpty()) {
                ResetEngine engine(m_homeDir, m_appImageRootDir);
                ResetEngine::Options opts;
                opts.moveToTrash = false;
                opts.createBackup = createBackupBeforeTraceRemoval;
                opts.allowProtectedSystemFiles = app.isSystemDangerous;

                const ResetReport traceReport = engine.execute(app, existingTraces, opts);
                if (traceReport.abortedByBackupFailure) {
                    result.error = QCoreApplication::translate("UninstallEngine", "Backup failed before uninstall: %1").arg(traceReport.backupError);
                    return result;
                }
                if (traceReport.backupCreated) {
                    result.logLines.append(QCoreApplication::translate("UninstallEngine", "  Backup saved: %1").arg(traceReport.backupPath));
                }
                result.tracesRemoved = traceReport.succeededCount;
                result.tracesFailed = traceReport.failedCount;
                result.tracesFreedBytes = traceReport.totalFreedBytes;
                for (const ResetItemResult &ir : traceReport.items) {
                    result.logLines.append(
                        ir.success
                            ? QCoreApplication::translate("UninstallEngine", "    [OK] Removed trace %1").arg(ir.path)
                            : QCoreApplication::translate("UninstallEngine", "    [WARN] Could not remove trace %1: %2").arg(ir.path, ir.error));
                }
            }
        }
        tracesHandledByAppImageStep = true;

        // Remove desktop entry first.
        if (!desktopPath.isEmpty() && (QFileInfo::exists(desktopPath) || QFileInfo(desktopPath).isSymLink())) {
            bool ok = false;
            if (desktopPath.startsWith(m_homeDir + QLatin1Char('/'))) {
                ok = QFile::remove(desktopPath);
            } else if (isAllowedLocalRootPath(desktopPath)) {
                QString out;
                QString err;
                ok = runProcessWithOptionalSudo(QStringLiteral("/bin/rm"),
                                                {QStringLiteral("-f"), QStringLiteral("--"), desktopPath},
                                                true,
                                                sudoPassword,
                                                &out,
                                                &err,
                                                30000);
                if (!ok) {
                    result.error = err;
                    return result;
                }
            }
            if (ok) {
                result.logLines.append(QCoreApplication::translate("UninstallEngine", "    [OK] Removed desktop entry %1").arg(desktopPath));
            } else {
                result.error = QCoreApplication::translate("UninstallEngine", "Failed to remove desktop entry %1").arg(desktopPath);
                return result;
            }
        }

        // Remove AppImage directory (full removal when removeUserTraces == true; keep config/data/cache/state otherwise).
        if (!appRoot.isEmpty() && isAllowedAppImageRootPath(appRoot) && QFileInfo::exists(appRoot)) {
            if (removeUserTraces) {
                if (plan.rootPathsToRemove.contains(appRoot)) {
                    QString out;
                    QString err;
                    result.logLines.append(QCoreApplication::translate("UninstallEngine", "  Removing AppImage folder via sudo: %1").arg(appRoot));
                    if (!runProcessWithOptionalSudo(QStringLiteral("/bin/rm"),
                                                    {QStringLiteral("-rf"), QStringLiteral("--"), appRoot},
                                                    true,
                                                    sudoPassword,
                                                    &out,
                                                    &err,
                                                    30000)) {
                        result.error = err;
                        return result;
                    }
                    result.logLines.append(QCoreApplication::translate("UninstallEngine", "    [OK] Removed %1").arg(appRoot));
                } else {
                    if (!QDir(appRoot).removeRecursively()) {
                        result.error = QCoreApplication::translate("UninstallEngine", "Failed to remove AppImage folder %1").arg(appRoot);
                        return result;
                    }
                    result.logLines.append(QCoreApplication::translate("UninstallEngine", "    [OK] Removed %1").arg(appRoot));
                }
            } else {
                // Keep config/data/cache/state intact; remove executable, launcher, icon, metadata, and temp files.
                static const QSet<QString> preservedDirs = {
                    QStringLiteral("config"),
                    QStringLiteral("data"),
                    QStringLiteral("cache"),
                    QStringLiteral("state"),
                };
                QDir d(appRoot);
                const QFileInfoList entries = d.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
                QStringList rootTargets;
                for (const QFileInfo &fi : entries) {
                    if (fi.isDir() && !fi.isSymLink() && preservedDirs.contains(fi.fileName())) {
                        continue;
                    }
                    const QString p = cleanAbs(fi.absoluteFilePath());
                    if (plan.rootPathsToRemove.contains(appRoot)) {
                        rootTargets.append(p);
                    } else {
                        const bool ok = (fi.isDir() && !fi.isSymLink())
                            ? QDir(p).removeRecursively()
                            : QFile::remove(p);
                        if (!ok) {
                            result.error = QCoreApplication::translate("UninstallEngine", "Failed to remove %1").arg(p);
                            return result;
                        }
                        result.logLines.append(
                            QCoreApplication::translate("UninstallEngine", "    [OK] Removed %1").arg(p));
                    }
                }
                if (!rootTargets.isEmpty()) {
                    QStringList rmArgs = {QStringLiteral("-rf"), QStringLiteral("--")};
                    rmArgs.append(rootTargets);
                    QString out;
                    QString err;
                    if (!runProcessWithOptionalSudo(QStringLiteral("/bin/rm"), rmArgs, true, sudoPassword, &out, &err, 30000)) {
                        result.error = err;
                        return result;
                    }
                    for (const QString &p : rootTargets) {
                        result.logLines.append(
                            QCoreApplication::translate("UninstallEngine", "    [OK] Removed %1").arg(p));
                    }
                }

                // If only empty storage dirs remain, clean up the empty folder cleanly.
                bool hasAnyPreservedData = false;
                for (const QString &sub : preservedDirs) {
                    const QString sp = appRoot + QLatin1Char('/') + sub;
                    if (QDir(sp).exists()
                        && QDirIterator(sp, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).hasNext()) {
                        hasAnyPreservedData = true;
                        break;
                    }
                }
                if (!hasAnyPreservedData) {
                    bool removedEmpty = false;
                    if (plan.rootPathsToRemove.contains(appRoot)) {
                        QString out;
                        QString err;
                        removedEmpty = runProcessWithOptionalSudo(QStringLiteral("/bin/rm"),
                                                                  {QStringLiteral("-rf"), QStringLiteral("--"), appRoot},
                                                                  true,
                                                                  sudoPassword,
                                                                  &out,
                                                                  &err,
                                                                  30000);
                    } else {
                        removedEmpty = QDir(appRoot).removeRecursively();
                    }
                    if (removedEmpty) {
                        result.logLines.append(QCoreApplication::translate("UninstallEngine", "    [OK] Removed empty folder %1").arg(appRoot));
                    } else {
                        result.logLines.append(QCoreApplication::translate("UninstallEngine", "    [WARN] Could not remove empty folder %1").arg(appRoot));
                    }
                } else {
                    result.logLines.append(
                        QCoreApplication::translate("UninstallEngine", "  Preserved user data folders inside %1 (config/data/cache/state).").arg(appRoot));
                }
            }
        }
    } else if (app.origin == AppOrigin::Native) {
        const QString xbpsRemove = QStandardPaths::findExecutable(QStringLiteral("xbps-remove"));
        if (xbpsRemove.isEmpty()) {
            result.error = QCoreApplication::translate("UninstallEngine", "xbps-remove not found in PATH.");
            return result;
        }
        QString out;
        QString err;
        result.logLines.append(
            QCoreApplication::translate("UninstallEngine", "  Running: %1").arg(plan.commandDisplay));
        if (!runProcessWithOptionalSudo(xbpsRemove,
                                        {QStringLiteral("-R"), QStringLiteral("-y"), app.xbpsPackage},
                                        true,
                                        sudoPassword,
                                        &out,
                                        &err)) {
            result.error = err;
            if (!out.isEmpty()) {
                result.logLines.append(out);
            }
            return result;
        }
        for (const QString &line : out.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            result.logLines.append(QStringLiteral("    ") + line);
        }
    } else if (app.origin == AppOrigin::Flatpak) {
        const QString flatpakBin = QStandardPaths::findExecutable(QStringLiteral("flatpak"));
        if (flatpakBin.isEmpty()) {
            result.error = QCoreApplication::translate("UninstallEngine", "flatpak not found in PATH.");
            return result;
        }
        const QString scope = app.flatpakIsSystem ? QStringLiteral("--system") : QStringLiteral("--user");
        // Only pass --delete-data to Flatpak when user requested trace removal AND no backup is needed;
        // otherwise let Step 2's ResetEngine back up ~/.var/app/<id> first before deleting it.
        const bool passDeleteData = removeUserTraces && !createBackupBeforeTraceRemoval;
        QStringList fpArgs = {QStringLiteral("uninstall"), scope};
        if (passDeleteData) {
            fpArgs << QStringLiteral("--delete-data");
        }
        fpArgs << QStringLiteral("-y") << app.flatpakId;
        QString out;
        QString err;
        result.logLines.append(
            QCoreApplication::translate("UninstallEngine", "  Running: flatpak %1").arg(fpArgs.join(QLatin1Char(' '))));
        if (!runProcessWithOptionalSudo(flatpakBin,
                                        fpArgs,
                                        plan.requiresSudo,
                                        sudoPassword,
                                        &out,
                                        &err)) {
            result.error = err;
            if (!out.isEmpty()) {
                result.logLines.append(out);
            }
            return result;
        }
        for (const QString &line : out.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            result.logLines.append(QStringLiteral("    ") + line);
        }
    } else {
        // Local app: remove validated root paths via sudo rm -rf --, and user paths directly.
        if (!plan.rootPathsToRemove.isEmpty()) {
            QStringList safeRootPaths;
            for (const QString &p : plan.rootPathsToRemove) {
                if (isAllowedLocalRootPath(p)) {
                    safeRootPaths.append(p);
                }
            }
            if (!safeRootPaths.isEmpty()) {
                QStringList rmArgs = {QStringLiteral("-rf"), QStringLiteral("--")};
                rmArgs.append(safeRootPaths);
                QString out;
                QString err;
                result.logLines.append(QCoreApplication::translate("UninstallEngine", "  Removing %1 root-owned local files via sudo…").arg(safeRootPaths.size()));
                if (!runProcessWithOptionalSudo(QStringLiteral("/bin/rm"),
                                                rmArgs,
                                                true,
                                                sudoPassword,
                                                &out,
                                                &err,
                                                30000)) {
                    result.error = err;
                    return result;
                }
                for (const QString &p : safeRootPaths) {
                    result.logLines.append(QCoreApplication::translate("UninstallEngine", "    [OK] Removed %1").arg(p));
                }
            }
        }

        for (const QString &p : plan.userPathsToRemove) {
            const QFileInfo fi(p);
            bool ok = true;
            if (fi.exists() || fi.isSymLink()) {
                ok = (fi.isDir() && !fi.isSymLink()) ? QDir(p).removeRecursively() : QFile::remove(p);
            }
            if (ok) {
                result.logLines.append(QCoreApplication::translate("UninstallEngine", "    [OK] Removed %1").arg(p));
            } else {
                result.logLines.append(QCoreApplication::translate("UninstallEngine", "    [FAIL] Could not remove %1").arg(p));
                result.error = QCoreApplication::translate("UninstallEngine", "Failed to remove %1").arg(p);
                return result;
            }
        }
    }

    // Step 2: Remove all remaining user traces (configs, caches, state, data, overrides).
    if (!tracesHandledByAppImageStep && removeUserTraces && !plan.userDataPaths.isEmpty()) {
        QVector<AppDataPath> existingTraces;
        for (const AppDataPath &p : plan.userDataPaths) {
            const QFileInfo fi(p.path);
            if (fi.exists() || fi.isSymLink()) {
                existingTraces.append(p);
            }
        }
        if (!existingTraces.isEmpty()) {
            ResetEngine engine(m_homeDir, m_appImageRootDir);
            ResetEngine::Options opts;
            opts.moveToTrash = false; // Full uninstall: leave no traces
            opts.createBackup = createBackupBeforeTraceRemoval;
            opts.allowProtectedSystemFiles = app.isSystemDangerous;

            const ResetReport traceReport = engine.execute(app, existingTraces, opts);
            if (traceReport.abortedByBackupFailure) {
                result.logLines.append(
                    QCoreApplication::translate("UninstallEngine", "  [WARN] Trace cleanup skipped because backup failed: %1").arg(traceReport.backupError));
                result.tracesFailed += existingTraces.size();
            } else {
                if (traceReport.backupCreated) {
                    result.logLines.append(QCoreApplication::translate("UninstallEngine", "  Backup saved: %1").arg(traceReport.backupPath));
                }
                result.tracesRemoved = traceReport.succeededCount;
                result.tracesFailed = traceReport.failedCount;
                result.tracesFreedBytes = traceReport.totalFreedBytes;
                for (const ResetItemResult &ir : traceReport.items) {
                    result.logLines.append(
                        ir.success
                            ? QCoreApplication::translate("UninstallEngine", "    [OK] Removed trace %1").arg(ir.path)
                            : QCoreApplication::translate("UninstallEngine", "    [WARN] Could not remove trace %1: %2").arg(ir.path, ir.error));
                }
            }
        }
    }

    // Step 3: Record affected desktop entry and optionally run built-in KDE desktop refresh.
    if (!app.desktopFilePath.isEmpty()) {
        result.detectedDesktopFiles.append(app.desktopFilePath);
    }
    result.desktopRefreshRecommended = true;

    if (triggerRefreshApps) {
        const KdeRefreshEngine::RefreshResult refresh = KdeRefreshEngine::refreshKdeDesktop(m_homeDir);
        result.logLines.append(refresh.logLines);
    } else {
        const QString updateDb = QStandardPaths::findExecutable(QStringLiteral("update-desktop-database"));
        const QString userAppsDir = m_homeDir + QStringLiteral("/.local/share/applications");
        if (!updateDb.isEmpty() && QFileInfo::exists(userAppsDir)) {
            QProcess::execute(updateDb, {userAppsDir});
        }
    }

    result.success = true;
    result.summary = QCoreApplication::translate("UninstallEngine", "%1 was uninstalled cleanly").arg(app.name);
    if (result.tracesRemoved > 0) {
        result.summary += QCoreApplication::translate("UninstallEngine", " (%1 user trace locations removed)").arg(result.tracesRemoved);
    }
    return result;
}
