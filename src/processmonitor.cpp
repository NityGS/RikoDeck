#include "processmonitor.h"
#include "rustbridge.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QProcess>
#include <QStandardPaths>

#include <cerrno>
#include <csignal>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace
{
bool isCriticalSessionBinary(const QString &name)
{
    if (name.isEmpty()) {
        return false;
    }
    QJsonObject req;
    req.insert(QStringLiteral("name"), name);
    return NexoidRust::callJsonObject(&nexoid_proc_is_critical_json, req)
        .value(QStringLiteral("value"))
        .toBool();
}

QString originToKey(AppOrigin origin)
{
    switch (origin) {
    case AppOrigin::Native:
        return QStringLiteral("native");
    case AppOrigin::Local:
        return QStringLiteral("local");
    case AppOrigin::Flatpak:
        return QStringLiteral("flatpak");
    case AppOrigin::AppImage:
        return QStringLiteral("app_image");
    case AppOrigin::Hosted:
        return QStringLiteral("hosted");
    }
    return QStringLiteral("native");
}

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

QJsonObject procToJson(const ProcessMonitor::ProcEntry &entry)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("pid"), entry.pid);
    obj.insert(QStringLiteral("comm_lower"), entry.commLower);
    obj.insert(QStringLiteral("exe_base_lower"), entry.exeBaseLower);
    obj.insert(QStringLiteral("exe_path_clean"), entry.exePathClean);
    obj.insert(QStringLiteral("cmdline"), entry.cmdline);
    obj.insert(QStringLiteral("app_image_env"), entry.appImageEnv);
    obj.insert(QStringLiteral("steam_app_id"), entry.steamAppId);
    obj.insert(QStringLiteral("wine_prefix_env"), entry.winePrefixEnv);
    return obj;
}

ProcessMonitor::ProcEntry procFromJson(const QJsonObject &obj)
{
    ProcessMonitor::ProcEntry entry;
    entry.pid = obj.value(QStringLiteral("pid")).toInteger();
    entry.commLower = obj.value(QStringLiteral("comm_lower")).toString();
    entry.exeBaseLower = obj.value(QStringLiteral("exe_base_lower")).toString();
    entry.exePathClean = obj.value(QStringLiteral("exe_path_clean")).toString();
    entry.cmdline = obj.value(QStringLiteral("cmdline")).toString();
    entry.appImageEnv = obj.value(QStringLiteral("app_image_env")).toString();
    entry.steamAppId = obj.value(QStringLiteral("steam_app_id")).toString();
    entry.winePrefixEnv = obj.value(QStringLiteral("wine_prefix_env")).toString();
    return entry;
}

QJsonObject appMatchToJson(const DesktopAppInfo &app)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("origin"), originToKey(app.origin));
    obj.insert(QStringLiteral("hosted_kind"), hostedKindToKey(app.hostedKind));
    obj.insert(QStringLiteral("binary_name"), app.binaryName);
    obj.insert(QStringLiteral("flatpak_id"), app.flatpakId);
    obj.insert(QStringLiteral("app_image_path"), app.appImagePath);
    obj.insert(QStringLiteral("app_image_root_dir"), app.appImageRootDir);
    obj.insert(QStringLiteral("hosted_app_id"), app.hostedAppId);
    obj.insert(QStringLiteral("hosted_install_dir"), app.hostedInstallDir);
    obj.insert(QStringLiteral("hosted_wine_prefix"), app.hostedWinePrefix);
    return obj;
}
} // namespace

void ProcessMonitor::setProcessesForTest(const QVector<ProcEntry> &procs)
{
    m_userProcs = procs;
    m_flatpakPids.clear();
    m_exeToPids.clear();
    m_commToPids.clear();
    m_statusCache.clear();
    for (const ProcEntry &entry : m_userProcs) {
        if (!entry.exeBaseLower.isEmpty()) {
            m_exeToPids[entry.exeBaseLower].append(entry.pid);
        }
        if (!entry.commLower.isEmpty()) {
            m_commToPids[entry.commLower].append(entry.pid);
        }
    }
}

void ProcessMonitor::refresh(bool scanAppImageEnv, bool queryFlatpak)
{
    m_userProcs.clear();
    m_flatpakPids.clear();
    m_exeToPids.clear();
    m_commToPids.clear();
    m_statusCache.clear();

    const uid_t myUid = ::getuid();
    const qint64 selfPid = static_cast<qint64>(::getpid());

    // 1. Query running Flatpaks cleanly (single fast call, optional when caller knows none exist).
    if (queryFlatpak) {
        const QString flatpakBin = QStandardPaths::findExecutable(QStringLiteral("flatpak"));
        if (!flatpakBin.isEmpty()) {
            QProcess proc;
            proc.start(flatpakBin, {QStringLiteral("ps"), QStringLiteral("--columns=application,pid")});
            if (!proc.waitForFinished(1500)) {
                proc.kill();
                proc.waitForFinished(500);
            } else if (proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0) {
                const QString output = QString::fromUtf8(proc.readAllStandardOutput());
                const QStringList lines = output.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                for (const QString &line : lines) {
                    const QStringList cols = line.trimmed().split(QLatin1Char('\t'), Qt::SkipEmptyParts);
                    if (cols.size() >= 2) {
                        bool ok = false;
                        const qint64 pid = cols.at(1).trimmed().toLongLong(&ok);
                        if (ok && pid > 1) {
                            m_flatpakPids[cols.at(0).trimmed()].append(pid);
                        }
                    }
                }
            }
        }
    }

    // 2. Scan /proc for current user's processes via Safe Rust (`nexoid-proc`).
    QJsonObject req;
    req.insert(QStringLiteral("uid"), static_cast<qint64>(myUid));
    req.insert(QStringLiteral("self_pid"), selfPid);
    req.insert(QStringLiteral("scan_appimage_env"), scanAppImageEnv);

    const QJsonArray arr = NexoidRust::callJsonArray(&nexoid_proc_scan_user_json, req);
    m_userProcs.reserve(arr.size());
    for (const QJsonValue &val : arr) {
        ProcEntry entry = procFromJson(val.toObject());
        if (!entry.exeBaseLower.isEmpty()) {
            m_exeToPids[entry.exeBaseLower].append(entry.pid);
        }
        if (!entry.commLower.isEmpty()) {
            m_commToPids[entry.commLower].append(entry.pid);
        }
        m_userProcs.append(std::move(entry));
    }
}

QSet<QString> ProcessMonitor::runningProcessNames() const
{
    QSet<QString> names;
    names.reserve(m_userProcs.size() * 2);
    for (const ProcEntry &proc : m_userProcs) {
        if (!proc.commLower.isEmpty()) {
            names.insert(proc.commLower);
        }
        if (!proc.exeBaseLower.isEmpty()) {
            names.insert(proc.exeBaseLower);
        }
    }
    return names;
}

ProcessMonitor::RunningStatus ProcessMonitor::statusForApp(const DesktopAppInfo &app) const
{
    RunningStatus status;

    if (app.origin == AppOrigin::Flatpak && !app.flatpakId.isEmpty()) {
        const auto it = m_flatpakPids.constFind(app.flatpakId);
        if (it != m_flatpakPids.constEnd() && !it.value().isEmpty()) {
            status.running = true;
            status.pids = it.value();
        }
        return status;
    }

    if (app.origin == AppOrigin::AppImage || app.origin == AppOrigin::Hosted) {
        const QString cacheKey = (app.origin == AppOrigin::AppImage)
            ? (QStringLiteral("A|") + app.appImagePath + QLatin1Char('|') + app.appImageRootDir)
            : (QStringLiteral("H|") + QString::number(static_cast<int>(app.hostedKind))
               + QLatin1Char('|') + app.hostedAppId
               + QLatin1Char('|') + app.hostedInstallDir
               + QLatin1Char('|') + app.hostedWinePrefix);
        if (const auto cached = m_statusCache.constFind(cacheKey); cached != m_statusCache.constEnd()) {
            return cached.value();
        }

        QJsonArray procsArr;
        for (const ProcEntry &entry : m_userProcs) {
            procsArr.append(procToJson(entry));
        }
        QJsonObject req;
        req.insert(QStringLiteral("procs"), procsArr);
        req.insert(QStringLiteral("flatpak_pids"), QJsonObject());
        req.insert(QStringLiteral("app"), appMatchToJson(app));

        const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_proc_status_for_app_json, req);
        status.running = resp.value(QStringLiteral("running")).toBool();
        for (const QJsonValue &v : resp.value(QStringLiteral("pids")).toArray()) {
            status.pids.append(v.toInteger());
        }
        m_statusCache.insert(cacheKey, status);
        return status;
    }

    // O(1) fast path for Native / Local apps indexed from the Rust /proc snapshot,
    // consulting Rust's `is_critical_session_binary` only on actual process hits (cached per snapshot).
    const QString binLow = app.binaryName.toLower();
    if (binLow.isEmpty()) {
        return status;
    }

    const auto exeIt = m_exeToPids.constFind(binLow);
    const auto commIt = (binLow.size() <= 15) ? m_commToPids.constFind(binLow) : m_commToPids.constEnd();
    if (exeIt == m_exeToPids.constEnd() && commIt == m_commToPids.constEnd()) {
        return status;
    }

    const QString cacheKey = QStringLiteral("N|") + binLow;
    if (const auto cached = m_statusCache.constFind(cacheKey); cached != m_statusCache.constEnd()) {
        return cached.value();
    }

    if (isCriticalSessionBinary(binLow)) {
        m_statusCache.insert(cacheKey, status);
        return status;
    }

    if (exeIt != m_exeToPids.constEnd()) {
        status.pids = exeIt.value();
    }
    if (commIt != m_commToPids.constEnd()) {
        for (qint64 pid : commIt.value()) {
            if (!status.pids.contains(pid)) {
                status.pids.append(pid);
            }
        }
    }

    status.running = !status.pids.isEmpty();
    m_statusCache.insert(cacheKey, status);
    return status;
}

bool ProcessMonitor::closeApplication(const DesktopAppInfo &app,
                                      const QVector<qint64> &pids,
                                      QString *errorMessage)
{
    if (app.origin == AppOrigin::Flatpak && !app.flatpakId.isEmpty()) {
        const QString flatpakBin = QStandardPaths::findExecutable(QStringLiteral("flatpak"));
        if (flatpakBin.isEmpty()) {
            if (errorMessage) {
                *errorMessage = QCoreApplication::translate("ProcessMonitor", "flatpak executable not found.");
            }
            return false;
        }
        QProcess proc;
        proc.start(flatpakBin, {QStringLiteral("kill"), app.flatpakId});
        if (!proc.waitForFinished(5000)) {
            proc.kill();
            proc.waitForFinished(500);
            if (errorMessage) {
                *errorMessage = QCoreApplication::translate("ProcessMonitor", "Timed out stopping Flatpak %1.")
                                    .arg(app.flatpakId);
            }
            return false;
        }
        if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
            if (errorMessage) {
                const QString err = QString::fromUtf8(proc.readAllStandardError()).trimmed();
                *errorMessage = err.isEmpty()
                    ? QCoreApplication::translate("ProcessMonitor", "Failed to stop Flatpak %1.").arg(app.flatpakId)
                    : err;
            }
            return false;
        }
        return true;
    }

    if (isCriticalSessionBinary(app.binaryName)) {
        if (errorMessage) {
            *errorMessage = QCoreApplication::translate("ProcessMonitor", "Refusing to terminate protected desktop process %1.")
                                .arg(app.binaryName);
        }
        return false;
    }

    const qint64 selfPid = static_cast<qint64>(::getpid());
    const uid_t myUid = ::getuid();
    int sent = 0;
    QString lastErr;

    for (qint64 pid : pids) {
        if (pid <= 1 || pid == selfPid) {
            continue;
        }
        const QString pidPath = QStringLiteral("/proc/%1").arg(pid);
        struct stat st {};
        if (::stat(QFile::encodeName(pidPath).constData(), &st) != 0 || st.st_uid != myUid) {
            continue;
        }
        // Re-verify live /proc/<pid>/comm right before kill to protect against PID reuse of session binaries
        QFile commFile(pidPath + QStringLiteral("/comm"));
        if (commFile.open(QIODevice::ReadOnly)) {
            const QString liveComm = QString::fromUtf8(commFile.readAll()).trimmed().toLower();
            if (isCriticalSessionBinary(liveComm)) {
                continue;
            }
        }
        if (::kill(static_cast<pid_t>(pid), SIGTERM) == 0) {
            ++sent;
        } else if (errno != ESRCH) {
            lastErr = QString::fromLocal8Bit(std::strerror(errno));
        }
    }

    if (sent == 0 && !lastErr.isEmpty()) {
        if (errorMessage) {
            *errorMessage = lastErr;
        }
        return false;
    }
    return true;
}
