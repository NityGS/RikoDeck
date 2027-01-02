#include "resetengine.h"

#include "appimagemanager.h"
#include "apppathresolver.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <unistd.h>

namespace
{
QString cleanAbs(const QString &path)
{
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

QString sanitizeFileComponent(const QString &value)
{
    static const QRegularExpression nonSafeRe(QStringLiteral("[^A-Za-z0-9._-]"));
    QString out = value;
    out.replace(nonSafeRe, QStringLiteral("_"));
    if (out.isEmpty()) {
        out = QStringLiteral("app");
    }
    return out;
}
} // namespace

ResetEngine::ResetEngine(const QString &homeDir, const QString &appImageRootDir)
    : m_homeDir(cleanAbs(homeDir.isEmpty() ? QDir::homePath() : homeDir))
    , m_appImageRootDir(cleanAbs(appImageRootDir.isEmpty() ? AppImageManager::defaultRootDir() : appImageRootDir))
{
    const QString canonical = QFileInfo(m_homeDir).canonicalFilePath();
    m_canonicalHome = canonical.isEmpty() ? m_homeDir : QDir::cleanPath(canonical);
}

QString ResetEngine::resolvedAppImageRoot() const
{
    const QString canonical = QFileInfo(m_appImageRootDir).canonicalFilePath();
    return canonical.isEmpty() ? m_appImageRootDir : QDir::cleanPath(canonical);
}

bool ResetEngine::validatePathForDeletion(const QString &path,
                                          QString *reasonOut,
                                          bool allowProtectedSystemFiles) const
{
    const auto fail = [&](const QString &msg) {
        if (reasonOut) {
            *reasonOut = msg;
        }
        return false;
    };

    if (path.trimmed().isEmpty()) {
        return fail(QCoreApplication::translate("ResetEngine", "Empty path."));
    }
    if (!QDir::isAbsolutePath(path)) {
        return fail(QCoreApplication::translate("ResetEngine", "Path must be absolute."));
    }

    const QString cleaned = QDir::cleanPath(path);
    const QFileInfo fi(cleaned);
    if (!fi.exists() && !fi.isSymLink()) {
        return fail(QCoreApplication::translate("ResetEngine", "Path does not exist."));
    }

    // Verify parent directory resolves strictly inside canonical $HOME OR inside an isolated
    // AppImage data folder (<appImageRoot>/<slug>/{config,cache,state,data}), with no symlink escape.
    const QString parentCanonical = QFileInfo(fi.absolutePath()).canonicalFilePath();
    if (parentCanonical.isEmpty()) {
        return fail(QCoreApplication::translate("ResetEngine", "Parent directory cannot be resolved."));
    }
    const QString homePrefix = m_canonicalHome + QLatin1Char('/');
    const bool inHome = (parentCanonical == m_canonicalHome || parentCanonical.startsWith(homePrefix));

    const QString canonicalAppRoot = resolvedAppImageRoot();
    const QString appRootPrefix = canonicalAppRoot + QLatin1Char('/');
    const bool inAppImageRoot = !canonicalAppRoot.isEmpty()
        && (parentCanonical == canonicalAppRoot || parentCanonical.startsWith(appRootPrefix));

    if (!inHome && !inAppImageRoot) {
        return fail(QCoreApplication::translate("ResetEngine", "Path is outside user home directory."));
    }

    const QString resolvedSelf = fi.isSymLink()
        ? QDir::cleanPath(parentCanonical + QLatin1Char('/') + fi.fileName())
        : QDir::cleanPath(fi.canonicalFilePath());

    if (inAppImageRoot && !inHome) {
        if (resolvedSelf.isEmpty() || !resolvedSelf.startsWith(appRootPrefix)) {
            return fail(QCoreApplication::translate("ResetEngine", "Resolved path escapes AppImage storage directory."));
        }
        const QString relFromRoot = resolvedSelf.mid(appRootPrefix.size());
        const QStringList parts = relFromRoot.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (parts.size() < 2) {
            return fail(QCoreApplication::translate("ResetEngine", "AppImage installation root cannot be deleted via Reset."));
        }
        const QString &sub = parts.at(1);
        if (sub != QLatin1String("config") && sub != QLatin1String("cache")
            && sub != QLatin1String("state") && sub != QLatin1String("data")) {
            return fail(QCoreApplication::translate("ResetEngine", "Protected AppImage file cannot be deleted via Reset: %1").arg(relFromRoot));
        }
        return true;
    }

    if (resolvedSelf.isEmpty() || !resolvedSelf.startsWith(homePrefix)) {
        return fail(QCoreApplication::translate("ResetEngine", "Resolved path escapes user home directory."));
    }

    // Structural XDG root directories are NEVER deletable, even in Danger Zone mode.
    static const QStringList alwaysForbiddenRel = {
        QStringLiteral(".config"),
        QStringLiteral(".cache"),
        QStringLiteral(".local"),
        QStringLiteral(".local/share"),
        QStringLiteral(".local/state"),
        QStringLiteral(".local/share/applications"),
        QStringLiteral(".local/share/icons"),
        QStringLiteral(".local/share/Trash"),
        QStringLiteral(".local/share/flatpak"),
        QStringLiteral(".local/share/flatpak/overrides"),
        QStringLiteral(".var"),
        QStringLiteral(".var/app"),
    };

    const QString relFromHome = resolvedSelf.mid(homePrefix.size());
    for (const QString &bad : alwaysForbiddenRel) {
        if (relFromHome == bad) {
            return fail(QCoreApplication::translate("ResetEngine", "Protected directory or system file cannot be deleted: ~/%1").arg(bad));
        }
    }

    // Core system/session dotfiles blocked by default, unlocked only when Danger Zone system mode is active.
    if (!allowProtectedSystemFiles) {
        static const QStringList protectedSystemRel = {
            QStringLiteral(".local/share/flatpak/overrides/global"),
            QStringLiteral(".gnupg"),
            QStringLiteral(".ssh"),
            QStringLiteral(".config/fish"),
            QStringLiteral(".config/autostart"),
            QStringLiteral(".config/plasmashellrc"),
            QStringLiteral(".config/kwinrc"),
            QStringLiteral(".config/kdeglobals"),
            QStringLiteral(".config/plasma-org.kde.plasma.desktop-appletsrc"),
        };
        for (const QString &bad : protectedSystemRel) {
            if (relFromHome == bad
                || ((bad == QLatin1String(".ssh") || bad == QLatin1String(".gnupg"))
                    && relFromHome.startsWith(bad + QLatin1Char('/')))) {
                return fail(QCoreApplication::translate("ResetEngine", "Protected directory or system file cannot be deleted: ~/%1").arg(bad));
            }
        }
    }

    return true;
}

bool ResetEngine::createBackupArchive(const DesktopAppInfo &app,
                                      const QVector<AppDataPath> &validItems,
                                      const QString &backupDir,
                                      QString *archivePathOut,
                                      QString *errorOut) const
{
    const QString tarBin = QStandardPaths::findExecutable(QStringLiteral("tar"));
    if (tarBin.isEmpty()) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("ResetEngine", "tar binary was not found in PATH.");
        }
        return false;
    }

    const QString targetDir = backupDir.isEmpty()
        ? (m_homeDir + QStringLiteral("/Documents/AppBackups"))
        : cleanAbs(backupDir);
    if (!QDir().mkpath(targetDir)) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("ResetEngine", "Could not create backup directory: %1").arg(targetDir);
        }
        return false;
    }

    const bool hasZstd = !QStandardPaths::findExecutable(QStringLiteral("zstd")).isEmpty();
    const QString ext = hasZstd ? QStringLiteral(".tar.zst") : QStringLiteral(".tar.gz");
    const QString appTag = sanitizeFileComponent(!app.flatpakId.isEmpty() ? app.flatpakId : app.desktopId);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss"));
    const QString archivePath = targetDir + QLatin1Char('/') + appTag + QLatin1Char('_') + stamp + ext;

    const QString homePrefix = m_canonicalHome + QLatin1Char('/');
    const QString canonicalAppRoot = resolvedAppImageRoot();
    const QString appRootPrefix = canonicalAppRoot + QLatin1Char('/');
    QStringList homeRelPaths;
    QStringList appImgRelPaths;
    for (const AppDataPath &item : validItems) {
        const QFileInfo fi(item.path);
        const QString parentCanonical = QFileInfo(fi.absolutePath()).canonicalFilePath();
        const QString fullResolved = QDir::cleanPath(parentCanonical + QLatin1Char('/') + fi.fileName());
        if (fullResolved.startsWith(homePrefix)) {
            homeRelPaths.append(QStringLiteral("./") + fullResolved.mid(homePrefix.size()));
        } else if (!canonicalAppRoot.isEmpty() && fullResolved.startsWith(appRootPrefix)) {
            appImgRelPaths.append(QStringLiteral("./") + fullResolved.mid(appRootPrefix.size()));
        }
    }

    if (homeRelPaths.isEmpty() && appImgRelPaths.isEmpty()) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("ResetEngine", "No valid paths to back up.");
        }
        return false;
    }

    QStringList args;
    if (hasZstd) {
        args << QStringLiteral("--zstd");
    } else {
        args << QStringLiteral("-z");
    }
    args << QStringLiteral("-cf") << archivePath;
    if (!homeRelPaths.isEmpty()) {
        args << QStringLiteral("-C") << m_canonicalHome;
        args << homeRelPaths;
    }
    if (!appImgRelPaths.isEmpty()) {
        args << QStringLiteral("-C") << canonicalAppRoot;
        args << appImgRelPaths;
    }

    QProcess proc;
    proc.start(tarBin, args);
    if (!proc.waitForFinished(120000) || proc.exitCode() != 0) {
        if (errorOut) {
            const QString stderrText = QString::fromUtf8(proc.readAllStandardError()).trimmed();
            *errorOut = stderrText.isEmpty()
                ? QCoreApplication::translate("ResetEngine", "tar failed with exit code %1.").arg(proc.exitCode())
                : stderrText;
        }
        QFile::remove(archivePath);
        return false;
    }

    if (archivePathOut) {
        *archivePathOut = archivePath;
    }
    return true;
}

ResetReport ResetEngine::execute(const DesktopAppInfo &app,
                                 const QVector<AppDataPath> &items,
                                 const Options &options) const
{
    ResetReport report;
    report.appName = app.name;
    report.appId = !app.flatpakId.isEmpty() ? app.flatpakId : app.desktopId;

    // Step 1: Validate every requested path up front.
    QVector<AppDataPath> validItems;
    for (const AppDataPath &item : items) {
        QString reason;
        if (!validatePathForDeletion(item.path, &reason, options.allowProtectedSystemFiles)) {
            ResetItemResult res;
            res.path = item.path;
            res.category = item.category;
            res.success = false;
            res.error = reason;
            report.items.append(res);
            ++report.failedCount;
            continue;
        }
        validItems.append(item);
    }

    if (validItems.isEmpty()) {
        return report;
    }

    // Deduplicate parent/child overlap within the same reset batch (e.g., if the user
    // checked both config/discord [Data] and config/discord/Cache [Cache], delete only
    // the parent so children aren't double-counted or reported as missing).
    QVector<AppDataPath> effectiveItems;
    QSet<QString> seenEffective;
    for (const AppDataPath &candidate : validItems) {
        const QString candClean = QDir::cleanPath(candidate.path);
        if (seenEffective.contains(candClean)) {
            continue;
        }
        bool coveredBySelectedParent = false;
        for (const AppDataPath &other : validItems) {
            const QString otherClean = QDir::cleanPath(other.path);
            if (otherClean != candClean
                && candClean.startsWith(otherClean + QLatin1Char('/'))) {
                coveredBySelectedParent = true;
                break;
            }
        }
        if (!coveredBySelectedParent) {
            seenEffective.insert(candClean);
            effectiveItems.append(candidate);
        }
    }
    validItems = effectiveItems;

    // Step 2: Optional backup before modifying anything on disk.
    if (options.createBackup) {
        QString archivePath;
        QString backupErr;
        if (!createBackupArchive(app, validItems, options.backupDirectory, &archivePath, &backupErr)) {
            report.abortedByBackupFailure = true;
            report.backupError = backupErr;
            return report;
        }
        report.backupCreated = true;
        report.backupPath = archivePath;
    }

    // Step 3: Delete or move to Trash.
    for (const AppDataPath &item : validItems) {
        ResetItemResult res;
        res.path = item.path;
        res.category = item.category;

        const qint64 bytes = item.sizeBytes > 0
            ? item.sizeBytes
            : AppPathResolver::computePathSize(item.path);

        if (options.moveToTrash) {
            QString trashPath;
            if (QFile::moveToTrash(item.path, &trashPath)) {
                res.success = true;
                res.movedToTrash = true;
                res.freedBytes = bytes;
            } else {
                res.success = false;
                const QString canonicalAppRoot = resolvedAppImageRoot();
                if (!canonicalAppRoot.isEmpty()
                    && QDir::cleanPath(item.path).startsWith(canonicalAppRoot + QLatin1Char('/'))) {
                    res.error = QCoreApplication::translate("ResetEngine", "Could not move to Trash (AppImage storage filesystem may not support user Trash — enable Delete permanently with backup).");
                } else {
                    res.error = QCoreApplication::translate("ResetEngine", "Could not move to Trash.");
                }
            }
        } else {
            const QFileInfo fi(item.path);
            bool ok = false;
            if (fi.isSymLink() || !fi.isDir()) {
                ok = QFile::remove(item.path);
            } else {
                ok = QDir(item.path).removeRecursively();
            }
            if (ok) {
                res.success = true;
                res.movedToTrash = false;
                res.freedBytes = bytes;
            } else {
                res.success = false;
                res.error = QCoreApplication::translate("ResetEngine", "Permanent deletion failed (check permissions).");
            }
        }

        if (res.success) {
            ++report.succeededCount;
            report.totalFreedBytes += res.freedBytes;
        } else {
            ++report.failedCount;
        }
        report.items.append(res);
    }

    return report;
}

QVector<NexoidResetTarget> ResetEngine::collectNexoidFactoryResetTargets(
    const QString &configBase,
    const QString &dataBase,
    const QString &cacheBase,
    const QString &stateBase,
    const QString &homeDir,
    const QString &appImageRootDir,
    bool includeTranslationsDb)
{
    const QString home = cleanAbs(homeDir.isEmpty() ? QDir::homePath() : homeDir);
    const QString cfg = cleanAbs(
        configBase.isEmpty()
            ? QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
            : configBase);
    const QString data = cleanAbs(
        dataBase.isEmpty()
            ? QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
            : dataBase);
    const QString cache = cleanAbs(
        cacheBase.isEmpty()
            ? QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
            : cacheBase);
    const QString defaultState = QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation);
    const QString state = cleanAbs(
        !stateBase.isEmpty()
            ? stateBase
            : (!defaultState.isEmpty() ? defaultState : (home + QStringLiteral("/.local/state"))));
    const QString appImgRoot = cleanAbs(
        appImageRootDir.isEmpty() ? AppImageManager::defaultRootDir() : appImageRootDir);

    QVector<NexoidResetTarget> targets;
    QSet<QString> seen;

    auto addTarget = [&](const QString &rawPath,
                         const QString &label,
                         bool isDesktopEntry = false,
                         bool isAppImagesRoot = false) {
        const QString p = cleanAbs(rawPath);
        if (p.isEmpty() || p == QLatin1String("/") || p == home || seen.contains(p)) {
            return;
        }
        const QFileInfo fi(p);
        if (!fi.exists() && !fi.isSymLink()) {
            return;
        }
        seen.insert(p);

        NexoidResetTarget t;
        t.path = p;
        t.label = label;
        t.isDirectory = fi.isDir() && !fi.isSymLink();
        t.isDesktopEntry = isDesktopEntry;
        t.isAppImagesRoot = isAppImagesRoot;
        t.sizeBytes = AppPathResolver::computePathSize(p);
        if (isAppImagesRoot) {
            const QString parentDir = fi.absolutePath();
            t.requiresRoot = (::geteuid() != 0)
                && (::access(QFile::encodeName(parentDir).constData(), W_OK) != 0);
        }
        targets.append(t);
    };

    // 1. Nexoid config files (~/.config/nexoidrc + lock/temp siblings)
    if (!cfg.isEmpty() && QDir(cfg).exists()) {
        const QFileInfoList cfgFiles = QDir(cfg).entryInfoList(
            {QStringLiteral("nexoidrc"), QStringLiteral("nexoidrc.*")},
            QDir::Files | QDir::Hidden | QDir::System,
            QDir::Name);
        for (const QFileInfo &fi : cfgFiles) {
            addTarget(fi.absoluteFilePath(),
                      QCoreApplication::translate("ResetEngine", "Nexoid configuration & preferences"));
        }
    }

    // 2. Nexoid Qt/KDE window state (~/.local/state/nexoidstaterc*)
    if (!state.isEmpty() && QDir(state).exists()) {
        const QFileInfoList stateFiles = QDir(state).entryInfoList(
            {QStringLiteral("nexoidstaterc"), QStringLiteral("nexoidstaterc.*")},
            QDir::Files | QDir::Hidden | QDir::System,
            QDir::Name);
        for (const QFileInfo &fi : stateFiles) {
            addTarget(fi.absoluteFilePath(),
                      QCoreApplication::translate("ResetEngine", "Nexoid window & UI state"));
        }
    }

    // 3. Nexoid local databases (~/.local/share/nexoid: translations-db.json, maintenance-db.json, xbps-installed.json)
    if (!data.isEmpty()) {
        const QString nexoidDataDir = data + QStringLiteral("/nexoid");
        const QString transDbPath = nexoidDataDir + QStringLiteral("/translations-db.json");
        const bool transDbExists = QFileInfo::exists(transDbPath);

        if (includeTranslationsDb) {
            qint64 transDbBytes = 0;
            if (transDbExists) {
                transDbBytes = AppPathResolver::computePathSize(transDbPath);
                addTarget(transDbPath,
                          QCoreApplication::translate("ResetEngine", "Dynamic translation database (EN ↔ ES)"));
            }

            const int beforeCount = targets.size();
            addTarget(nexoidDataDir,
                      QCoreApplication::translate("ResetEngine", "Local databases (Maintenance & XBPS)"));
            if (targets.size() > beforeCount && transDbBytes > 0) {
                targets.last().sizeBytes = qMax<qint64>(0, targets.last().sizeBytes - transDbBytes);
            }
        } else if (transDbExists && QDir(nexoidDataDir).exists()) {
            // Preserve translations-db.json by removing sibling files/folders individually instead of the whole directory.
            const QFileInfoList entries = QDir(nexoidDataDir).entryInfoList(
                QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                QDir::Name);
            for (const QFileInfo &fi : entries) {
                const QString fn = fi.fileName();
                if (fn.compare(QStringLiteral("translations-db.json"), Qt::CaseInsensitive) == 0) {
                    continue;
                }
                QString lbl = QCoreApplication::translate("ResetEngine", "Local database (Nexoid)");
                if (fn.compare(QStringLiteral("maintenance-db.json"), Qt::CaseInsensitive) == 0) {
                    lbl = QCoreApplication::translate("ResetEngine", "Maintenance exclusions & history database");
                } else if (fn.compare(QStringLiteral("xbps-installed.json"), Qt::CaseInsensitive) == 0) {
                    lbl = QCoreApplication::translate("ResetEngine", "XBPS install history database");
                }
                addTarget(fi.absoluteFilePath(), lbl);
            }
        } else {
            addTarget(nexoidDataDir,
                      QCoreApplication::translate("ResetEngine", "Local databases (Maintenance & XBPS)"));
        }
    }

    // 4. Nexoid internal cache (~/.cache/nexoid: UI audio cue cache)
    if (!cache.isEmpty()) {
        addTarget(cache + QStringLiteral("/nexoid"),
                  QCoreApplication::translate("ResetEngine", "Nexoid internal cache"));
    }

    // 5. All Nexoid-managed AppImage .desktop entries in ~/.local/share/applications/
    if (!data.isEmpty()) {
        const QDir appsDir(data + QStringLiteral("/applications"));
        if (appsDir.exists()) {
            const QFileInfoList deskFiles = appsDir.entryInfoList(
                {QStringLiteral("*.desktop")},
                QDir::Files | QDir::System,
                QDir::Name);
            for (const QFileInfo &fi : deskFiles) {
                const QString fn = fi.fileName();
                bool isNexoidAppImage = fn.startsWith(QStringLiteral("nexoid-appimage-"), Qt::CaseInsensitive);
                if (!isNexoidAppImage && fi.size() > 0 && fi.size() <= 65536) {
                    QFile f(fi.absoluteFilePath());
                    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
                        const QString txt = QString::fromUtf8(f.readAll());
                        if (txt.contains(QStringLiteral("X-Nexoid-AppImage=true"), Qt::CaseInsensitive)) {
                            isNexoidAppImage = true;
                        }
                    }
                }
                if (isNexoidAppImage) {
                    addTarget(fi.absoluteFilePath(),
                              QCoreApplication::translate("ResetEngine", "Nexoid AppImage launcher"),
                              true,
                              false);
                }
            }
        }
    }

    // 6. All installed AppImages & isolated data under /nexoidappimg
    if (!appImgRoot.isEmpty() && appImgRoot != QLatin1String("/") && appImgRoot != home) {
        const QFileInfo rootFi(appImgRoot);
        if (rootFi.exists() && rootFi.isDir() && !rootFi.isSymLink()) {
            const int appCount = AppImageManager(appImgRoot, home).listInstalled().size();
            const QString label = appCount > 0
                ? QCoreApplication::translate("ResetEngine", "Installed AppImages & data (%1 app(s))").arg(appCount)
                : QCoreApplication::translate("ResetEngine", "Nexoid AppImages storage directory");
            addTarget(appImgRoot, label, false, true);
        }
    }

    // 7. Nexoid app reset backup archives (~/Documents/AppBackups)
    if (!home.isEmpty()) {
        addTarget(home + QStringLiteral("/Documents/AppBackups"),
                  QCoreApplication::translate("ResetEngine", "Nexoid app reset backup archives"));
    }

    return targets;
}

NexoidFactoryResetReport ResetEngine::executeNexoidFactoryReset(
    const QVector<NexoidResetTarget> &targets,
    const QString &sudoPassword)
{
    NexoidFactoryResetReport report;

    auto isDangerousTopLevel = [](const QString &p) {
        static const QSet<QString> forbidden = {
            QStringLiteral("/"),
            QStringLiteral("/home"),
            QStringLiteral("/root"),
            QStringLiteral("/usr"),
            QStringLiteral("/etc"),
            QStringLiteral("/var"),
            QStringLiteral("/bin"),
            QStringLiteral("/lib"),
            QStringLiteral("/opt"),
            QStringLiteral("/boot"),
            QStringLiteral("/dev"),
            QStringLiteral("/proc"),
            QStringLiteral("/sys"),
        };
        const QString c = QDir::cleanPath(p);
        const QString canon = QFileInfo(c).canonicalFilePath();
        const QString canonHome = QFileInfo(QDir::homePath()).canonicalFilePath();
        return c.isEmpty() || forbidden.contains(c) || (!canon.isEmpty() && forbidden.contains(canon))
            || c == QDir::cleanPath(QDir::homePath())
            || (!canon.isEmpty() && !canonHome.isEmpty() && canon == QDir::cleanPath(canonHome));
    };

    for (const NexoidResetTarget &t : targets) {
        const QString cleaned = cleanAbs(t.path);
        if (isDangerousTopLevel(cleaned)) {
            report.failedCount++;
            report.errors.append(QCoreApplication::translate("ResetEngine", "Refused unsafe path: %1").arg(cleaned));
            continue;
        }

        const QFileInfo fi(cleaned);
        if (!fi.exists() && !fi.isSymLink()) {
            continue;
        }

        bool ok = false;
        QString errMsg;

        if (t.isAppImagesRoot && t.requiresRoot && ::geteuid() != 0) {
            const QString sudoPath = QStandardPaths::findExecutable(QStringLiteral("sudo"));
            if (sudoPath.isEmpty()) {
                errMsg = QCoreApplication::translate("ResetEngine", "sudo binary not found to remove %1").arg(cleaned);
            } else {
                QProcess proc;
                QStringList args;
                if (!sudoPassword.isEmpty()) {
                    args << QStringLiteral("-S") << QStringLiteral("-k") << QStringLiteral("-p") << QString();
                } else {
                    args << QStringLiteral("-n");
                }
                args << QStringLiteral("--") << QStringLiteral("/bin/rm") << QStringLiteral("-rf") << QStringLiteral("--") << cleaned;
                proc.start(sudoPath, args);
                if (!proc.waitForStarted(5000)) {
                    errMsg = QCoreApplication::translate("ResetEngine", "Could not launch sudo to remove %1").arg(cleaned);
                } else {
                    if (!sudoPassword.isEmpty()) {
                        QByteArray pw = (sudoPassword + QLatin1Char('\n')).toUtf8();
                        proc.write(pw);
                        pw.fill('\0');
                        proc.closeWriteChannel();
                    }
                    if (!proc.waitForFinished(120000)) {
                        proc.kill();
                        proc.waitForFinished(2000);
                        errMsg = QCoreApplication::translate("ResetEngine", "Timed out removing %1").arg(cleaned);
                    } else if (proc.exitCode() == 0 && !QFileInfo::exists(cleaned)) {
                        ok = true;
                        report.appImagesRootRemoved = true;
                    } else {
                        const QString se = QString::fromUtf8(proc.readAllStandardError()).trimmed();
                        errMsg = se.isEmpty()
                            ? QCoreApplication::translate("ResetEngine", "sudo rm -rf failed for %1 (exit %2)").arg(cleaned).arg(proc.exitCode())
                            : se;
                    }
                }
            }
        } else if (t.isDirectory && !fi.isSymLink()) {
            ok = QDir(cleaned).removeRecursively();
            if (ok && t.isAppImagesRoot) {
                report.appImagesRootRemoved = true;
            }
            if (!ok) {
                errMsg = QCoreApplication::translate("ResetEngine", "Could not delete directory %1").arg(cleaned);
            }
        } else {
            ok = QFile::remove(cleaned);
            if (!ok) {
                errMsg = QCoreApplication::translate("ResetEngine", "Could not delete file %1").arg(cleaned);
            }
        }

        if (ok) {
            report.removedCount++;
            report.freedBytes += t.sizeBytes;
            report.removedPaths.append(cleaned);
            if (t.isDesktopEntry) {
                report.desktopFilesRemoved = true;
            }
        } else {
            report.failedCount++;
            report.errors.append(errMsg);
        }
    }

    return report;
}
