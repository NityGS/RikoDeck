#include "kderefreshengine.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QThread>

#include <sys/stat.h>
#include <unistd.h>

namespace
{
bool isAnyProcessRunningForCurrentUser(const QString &nameA, const QString &nameB)
{
    const uid_t myUid = ::getuid();
    QDir procDir(QStringLiteral("/proc"));
    const QStringList entries = procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &name : entries) {
        bool ok = false;
        if (name.toLongLong(&ok) <= 1 || !ok) {
            continue;
        }
        const QString pidPath = QStringLiteral("/proc/") + name;
        struct stat st {};
        if (::stat(QFile::encodeName(pidPath).constData(), &st) != 0 || st.st_uid != myUid) {
            continue;
        }
        QFile commFile(pidPath + QStringLiteral("/comm"));
        if (commFile.open(QIODevice::ReadOnly)) {
            const QString comm = QString::fromUtf8(commFile.readAll()).trimmed();
            if (comm == nameA || comm == nameB) {
                return true;
            }
        }
    }
    return false;
}

bool launchDetachedClean(const QString &daemonName, const QProcessEnvironment &cleanEnv, const QString &workingDir)
{
    const QString daemonBin = QStandardPaths::findExecutable(daemonName);
    if (daemonBin.isEmpty()) {
        return false;
    }

    const QString setsidBin = QStandardPaths::findExecutable(QStringLiteral("setsid"));
    QProcess proc;
    proc.setProcessEnvironment(cleanEnv);
    if (!workingDir.isEmpty()) {
        proc.setWorkingDirectory(workingDir);
    }
    proc.setStandardInputFile(QProcess::nullDevice());
    proc.setStandardOutputFile(QProcess::nullDevice());
    proc.setStandardErrorFile(QProcess::nullDevice());

    if (!setsidBin.isEmpty()) {
        proc.setProgram(setsidBin);
        proc.setArguments({QStringLiteral("-f"), QStringLiteral("--"), daemonBin});
    } else {
        proc.setProgram(daemonBin);
        proc.setArguments({});
    }
    return proc.startDetached();
}
} // namespace

QProcessEnvironment KdeRefreshEngine::buildCleanPlasmaEnvironment(const QProcessEnvironment &base)
{
    static const QSet<QString> stripExact = {
        QStringLiteral("NO_COLOR"),
        QStringLiteral("CLICOLOR"),
        QStringLiteral("CLICOLOR_FORCE"),
        QStringLiteral("FORCE_COLOR"),
        QStringLiteral("TERM"),
        QStringLiteral("COLORTERM"),
        QStringLiteral("COLORFGBG"),
        QStringLiteral("AGENT"),
        QStringLiteral("AI_AGENT"),
        QStringLiteral("CI"),
        QStringLiteral("OPENCODE"),
        QStringLiteral("OPENCODE_SESSION_ID"),
        QStringLiteral("OPENCODE_TERMINAL"),
        QStringLiteral("CLAUDECODE"),
        QStringLiteral("GIT_TERMINAL_PROMPT"),
        QStringLiteral("GIT_PAGER"),
        QStringLiteral("GIT_EDITOR"),
        QStringLiteral("GIT_SEQUENCE_EDITOR"),
        QStringLiteral("GH_PAGER"),
        QStringLiteral("PAGER"),
        QStringLiteral("PIP_NO_INPUT"),
        QStringLiteral("PIP_PROGRESS_BAR"),
        QStringLiteral("CARGO_TERM_PROGRESS_WHEN"),
        QStringLiteral("FLATPAK_TTY_PROGRESS"),
        QStringLiteral("DEBIAN_FRONTEND"),
        QStringLiteral("KONSOLE_DBUS_ACTIVATION_COOKIE"),
        QStringLiteral("KONSOLE_DBUS_SERVICE"),
        QStringLiteral("KONSOLE_DBUS_SESSION"),
        QStringLiteral("KONSOLE_DBUS_WINDOW"),
        QStringLiteral("KONSOLE_VERSION"),
        QStringLiteral("SHELL_SESSION_ID"),
        QStringLiteral("WINDOWID"),
        QStringLiteral("SHLVL"),
        QStringLiteral("PWD"),
        QStringLiteral("OLDPWD"),
        QStringLiteral("XDG_ACTIVATION_TOKEN"),
        QStringLiteral("DESKTOP_STARTUP_ID"),
        QStringLiteral("APPIMAGE"),
        QStringLiteral("APPDIR"),
        QStringLiteral("OWD"),
        QStringLiteral("ARGV0"),
    };

    const QString appDir = base.value(QStringLiteral("APPDIR"));
    QProcessEnvironment cleaned = base;
    const QStringList keys = base.keys();
    for (const QString &key : keys) {
        if (stripExact.contains(key)
            || key.startsWith(QStringLiteral("OPENCODE_"))
            || key.startsWith(QStringLiteral("ANTIGRAVITY_"))
            || key.startsWith(QStringLiteral("CLAUDE_"))) {
            cleaned.remove(key);
        }
    }
    if (!appDir.isEmpty()) {
        const QString appDirNorm = QDir::cleanPath(appDir);
        const QString appDirPrefix = appDirNorm + QLatin1Char('/');
        static const QStringList pathVars = {
            QStringLiteral("LD_LIBRARY_PATH"),
            QStringLiteral("QT_PLUGIN_PATH"),
            QStringLiteral("QT_QPA_PLATFORM_PLUGIN_PATH"),
            QStringLiteral("QML2_IMPORT_PATH"),
            QStringLiteral("XDG_DATA_DIRS"),
        };
        for (const QString &var : pathVars) {
            if (!cleaned.contains(var)) {
                continue;
            }
            const QStringList parts = cleaned.value(var).split(QLatin1Char(':'), Qt::SkipEmptyParts);
            QStringList kept;
            kept.reserve(parts.size());
            for (const QString &seg : parts) {
                const QString c = QDir::cleanPath(seg);
                if (c != appDirNorm && !c.startsWith(appDirPrefix)) {
                    kept.append(seg);
                }
            }
            if (kept.isEmpty()) {
                cleaned.remove(var);
            } else {
                cleaned.insert(var, kept.join(QLatin1Char(':')));
            }
        }
    }
    return cleaned;
}

bool KdeRefreshEngine::canRefreshInCurrentSession()
{
    if (qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")
        && qEnvironmentVariableIsEmpty("DISPLAY")) {
        return false;
    }
    const QString desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP").toLower();
    return desktop.contains(QStringLiteral("kde"))
           || !qEnvironmentVariableIsEmpty("KDE_FULL_SESSION");
}

KdeRefreshEngine::RefreshResult KdeRefreshEngine::refreshKdeDesktop(const QString &homeDir)
{
    RefreshResult result;
    if (!canRefreshInCurrentSession()) {
        return result;
    }

    const QString home = QDir::cleanPath(homeDir.isEmpty() ? QDir::homePath() : homeDir);

    // 1. Remove stale KDE icon caches.
    const QString iconCache = home + QStringLiteral("/.cache/icon-cache.kcache");
    const QString hicolorCache = home + QStringLiteral("/.local/share/icons/hicolor/icon-theme.cache");
    if (QFileInfo::exists(iconCache)) {
        QFile::remove(iconCache);
    }
    if (QFileInfo::exists(hicolorCache)) {
        QFile::remove(hicolorCache);
    }

    const QProcessEnvironment cleanEnv = buildCleanPlasmaEnvironment(QProcessEnvironment::systemEnvironment());

    // 2. Refresh user desktop database if present.
    const QString updateDb = QStandardPaths::findExecutable(QStringLiteral("update-desktop-database"));
    const QString userAppsDir = home + QStringLiteral("/.local/share/applications");
    if (!updateDb.isEmpty() && QFileInfo::exists(userAppsDir)) {
        QProcess proc;
        proc.setProcessEnvironment(cleanEnv);
        proc.start(updateDb, {userAppsDir});
        if (!proc.waitForFinished(5000)) {
            proc.kill();
            proc.waitForFinished(1000);
        }
    }

    // 3. Rebuild KSycoca6 non-incrementally with XDG_MENU_PREFIX=plasma- and clean env.
    const QString kbuildBin = QStandardPaths::findExecutable(QStringLiteral("kbuildsycoca6"));
    if (!kbuildBin.isEmpty()) {
        QProcess proc;
        QProcessEnvironment env = cleanEnv;
        env.insert(QStringLiteral("XDG_MENU_PREFIX"), QStringLiteral("plasma-"));
        proc.setProcessEnvironment(env);
        proc.start(kbuildBin, {QStringLiteral("--noincremental")});
        if (!proc.waitForFinished(15000)) {
            proc.kill();
            proc.waitForFinished(1000);
        }
    }

    // 4. Gracefully stop kded6 and plasmashell and wait up to 3 s for clean exit.
    const QString kquitBin = QStandardPaths::findExecutable(QStringLiteral("kquitapp6"));
    if (!kquitBin.isEmpty()) {
        for (const QString &svc : {QStringLiteral("kded6"), QStringLiteral("plasmashell")}) {
            QProcess proc;
            proc.setProcessEnvironment(cleanEnv);
            proc.start(kquitBin, {svc});
            if (!proc.waitForFinished(3000)) {
                proc.kill();
                proc.waitForFinished(1000);
            }
        }

        for (int i = 0; i < 15; ++i) {
            if (!isAnyProcessRunningForCurrentUser(QStringLiteral("plasmashell"), QStringLiteral("kded6"))) {
                break;
            }
            QThread::msleep(200);
        }
    }

    // 5. Relaunch kded6 and plasmashell detached from $HOME with scrubbed environment.
    result.kdedRelaunched = launchDetachedClean(QStringLiteral("kded6"), cleanEnv, home);
    result.plasmaRelaunched = launchDetachedClean(QStringLiteral("plasmashell"), cleanEnv, home);
    result.executed = true;

    if (result.kdedRelaunched || result.plasmaRelaunched) {
        result.logLines.append(
            QCoreApplication::translate(
                "KdeRefreshEngine",
                "  Built-in KDE refresh completed: icon caches cleared, ksycoca6 rebuilt, kded6 & plasmashell reloaded."));
    } else {
        result.logLines.append(
            QCoreApplication::translate(
                "KdeRefreshEngine",
                "  Built-in KDE refresh completed: icon caches cleared and ksycoca6 rebuilt."));
    }
    return result;
}
