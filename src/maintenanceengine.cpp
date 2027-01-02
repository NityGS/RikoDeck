#include "maintenanceengine.h"

#include "apppathresolver.h"
#include "kderefreshengine.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSysInfo>
#include <QThread>
#include <QVariant>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <future>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace
{
QString readTrimmedFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    return QString::fromUtf8(f.readAll()).trimmed();
}

QString kernelRelease()
{
    struct utsname un {};
    if (::uname(&un) == 0) {
        return QString::fromLocal8Bit(un.release);
    }
    return QSysInfo::kernelVersion();
}

QString vendorNameForPciId(const QString &vendorHex)
{
    const QString low = vendorHex.trimmed().toLower();
    if (low == QLatin1String("0x8086")) {
        return QStringLiteral("Intel");
    }
    if (low == QLatin1String("0x1002")) {
        return QStringLiteral("AMD");
    }
    if (low == QLatin1String("0x10de")) {
        return QStringLiteral("NVIDIA");
    }
    if (low == QLatin1String("0x1af4")) {
        return QStringLiteral("VirtIO");
    }
    if (low == QLatin1String("0x15ad")) {
        return QStringLiteral("VMware");
    }
    if (low == QLatin1String("0x1234")) {
        return QStringLiteral("QEMU");
    }
    return vendorHex.trimmed();
}

QString stripTerminalControls(const QString &raw)
{
    static const QRegularExpression ctrlRe(
        QStringLiteral("\\x1b(?:\\[[0-9;?]*[A-Za-z]|\\][^\\x07\\x1b]*(?:\\x07|\\x1b\\\\))"));
    QString s = raw;
    s.remove(ctrlRe);
    return s;
}

const QSet<QString> &safeFlatpakCacheSubdirs()
{
    static const QSet<QString> dirs = {
        QStringLiteral("Cache"),
        QStringLiteral("Code Cache"),
        QStringLiteral("GPUCache"),
        QStringLiteral("DawnGraphiteCache"),
        QStringLiteral("DawnWebGPUCache"),
        QStringLiteral("GrShaderCache"),
        QStringLiteral("ShaderCache"),
        QStringLiteral("fontconfig"),
        QStringLiteral("mesa_shader_cache"),
        QStringLiteral("mesa_shader_cache_db"),
        QStringLiteral("radv_builtin_shaders"),
        QStringLiteral("vulkan"),
        QStringLiteral("nvidia"),
        QStringLiteral("qmlcache"),
        QStringLiteral("gstreamer-1.0"),
        QStringLiteral("thumbnails"),
        QStringLiteral("http-cache"),
        QStringLiteral("media-cache"),
        QStringLiteral("cache2"),
        QStringLiteral("startupCache"),
        QStringLiteral("shader-cache"),
        QStringLiteral("crash_reports"),
        QStringLiteral("CrashPad"),
        QStringLiteral("tmp"),
    };
    return dirs;
}

bool isAppProcessRunning(const QSet<QString> &runningComms,
                         const QStringList &runningCmdlines,
                         const QStringList &exactComms,
                         const QStringList &argvTokens)
{
    for (const QString &comm : runningComms) {
        for (const QString &target : exactComms) {
            if (comm.compare(target, Qt::CaseInsensitive) == 0) {
                return true;
            }
        }
    }
    for (const QString &cmd : runningCmdlines) {
        const QString trimmed = cmd.trimmed();
        if (trimmed.isEmpty()) {
            continue;
        }
        const int sp = trimmed.indexOf(QLatin1Char(' '));
        const QString exe = (sp > 0 ? trimmed.left(sp) : trimmed);
        const QString base = QFileInfo(exe).fileName().toLower();
        const QString lowCmd = trimmed.toLower();
        for (const QString &tok : argvTokens) {
            const QString lt = tok.toLower();
            if (base == lt) {
                return true;
            }
            if (lowCmd.contains(QLatin1Char('/') + lt + QLatin1Char(' '))
                || lowCmd.endsWith(QLatin1Char('/') + lt)
                || lowCmd.contains(QLatin1Char('/') + lt + QLatin1Char('/'))
                || lowCmd.contains(QLatin1Char(' ') + lt + QLatin1Char(' '))
                || lowCmd.endsWith(QLatin1Char(' ') + lt)) {
                return true;
            }
        }
    }
    return false;
}

int compareKernelVersionStrings(const QString &a, const QString &b)
{
    int ia = 0;
    int ib = 0;
    const int na = a.size();
    const int nb = b.size();
    while (ia < na && ib < nb) {
        const bool da = a.at(ia).isDigit();
        const bool db = b.at(ib).isDigit();
        if (da && db) {
            int ja = ia;
            while (ja < na && a.at(ja).isDigit()) ++ja;
            int jb = ib;
            while (jb < nb && b.at(jb).isDigit()) ++jb;
            const qulonglong va = a.mid(ia, ja - ia).toULongLong();
            const qulonglong vb = b.mid(ib, jb - ib).toULongLong();
            if (va != vb) {
                return va < vb ? -1 : 1;
            }
            ia = ja;
            ib = jb;
        } else {
            const QChar ca = a.at(ia);
            const QChar cb = b.at(ib);
            if (ca != cb) {
                return ca < cb ? -1 : 1;
            }
            ++ia;
            ++ib;
        }
    }
    if (ia == na && ib == nb) return 0;
    return ia == na ? -1 : 1;
}

struct UserProcessSnapshot {
    QHash<QString, QVector<int>> pidsByComm;
    QStringList cmdlines;

    bool hasComm(const QString &comm) const { return !pidsByComm.value(comm).isEmpty(); }
    QSet<QString> runningFlatpakIds;
};

// Native zero-subprocess detection of running Flatpak app IDs from XDG_RUNTIME_DIR/.flatpak/*/info
QSet<QString> scanRunningFlatpakIds(uid_t uid)
{
    QSet<QString> ids;
    QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (runtimeDir.isEmpty()) {
        runtimeDir = QStringLiteral("/run/user/%1").arg(static_cast<qulonglong>(uid));
    }
    const QDir fpDir(runtimeDir + QStringLiteral("/.flatpak"));
    if (!fpDir.exists()) {
        return ids;
    }
    for (const QString &inst : fpDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString infoPath = fpDir.filePath(inst) + QStringLiteral("/info");
        QFile f(infoPath);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            continue;
        }
        bool inApplication = false;
        while (!f.atEnd()) {
            const QString line = QString::fromUtf8(f.readLine()).trimmed();
            if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
                inApplication = (line == QLatin1String("[Application]"));
                continue;
            }
            if (inApplication && line.startsWith(QLatin1String("name="))) {
                const QString appId = line.mid(5).trimmed();
                if (!appId.isEmpty()) {
                    ids.insert(appId);
                }
                break;
            }
        }
    }
    return ids;
}

// Native zero-subprocess /proc scanner for the current user, replacing 8+ pgrep/ps forks.
UserProcessSnapshot scanUserProcesses(uid_t uid)
{
    UserProcessSnapshot snap;
    const QDir procDir(QStringLiteral("/proc"));
    const QStringList entries = procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &name : entries) {
        bool okPid = false;
        const int pid = name.toInt(&okPid);
        if (!okPid || pid <= 0) {
            continue;
        }
        const QString base = QStringLiteral("/proc/") + name;
        struct stat st {};
        if (::stat(QFile::encodeName(base).constData(), &st) != 0 || st.st_uid != uid) {
            continue;
        }
        const QString comm = readTrimmedFile(base + QStringLiteral("/comm"));
        if (!comm.isEmpty()) {
            snap.pidsByComm[comm].append(pid);
        }
        QFile cf(base + QStringLiteral("/cmdline"));
        if (cf.open(QIODevice::ReadOnly)) {
            QByteArray raw = cf.readAll();
            if (!raw.isEmpty()) {
                raw.replace('\0', ' ');
                snap.cmdlines.append(QString::fromLocal8Bit(raw).trimmed());
            }
        }
    }
    snap.runningFlatpakIds = scanRunningFlatpakIds(uid);
    for (const QString &fpId : std::as_const(snap.runningFlatpakIds)) {
        snap.cmdlines.append(fpId);
    }
    return snap;
}

struct CmdResult {
    int exitCode = -1;
    QString stdOut;
    QString stdErr;
    bool timedOut = false;
    bool canceled = false;
    bool notFound = false;
};

struct RunContext {
    MaintenanceOptions opts;
    const MaintenanceDatabase &db;
    MaintenanceCallbacks cb;
    MaintenanceSummary summary;
    QString currentSection;
    bool sudoAvailable = false;
    QString sudoPath;
    QString stdbufPath;
    bool hasCachedUserProcs = false;
    UserProcessSnapshot cachedUserProcs = {};
    bool hasCachedXbpsList = false;
    CmdResult cachedXbpsList = {};
    QHash<QString, MaintenanceSectionDelta> trackedSections = {};

    void runTrackedSection(const QString &key, const std::function<void()> &fn)
    {
        const int beforeOk = summary.okCount;
        const int beforeWarn = summary.warnCount;
        const int beforeCrit = summary.critCount;
        const int beforeExclCheck = summary.excludedCheckCount;
        const int beforeExclLog = summary.excludedLogCount;
        const int beforeExclXbps = summary.excludedXbpsCount;
        const QHash<QString, int> beforeHits = summary.exclusionHits;

        fn();

        MaintenanceSectionDelta delta;
        delta.sectionTitle = currentSection;
        delta.okCount = summary.okCount - beforeOk;
        delta.warnCount = summary.warnCount - beforeWarn;
        delta.critCount = summary.critCount - beforeCrit;
        delta.excludedCheckCount = summary.excludedCheckCount - beforeExclCheck;
        delta.excludedLogCount = summary.excludedLogCount - beforeExclLog;
        delta.excludedXbpsCount = summary.excludedXbpsCount - beforeExclXbps;
        for (auto it = summary.exclusionHits.constBegin(); it != summary.exclusionHits.constEnd(); ++it) {
            const int diff = it.value() - beforeHits.value(it.key(), 0);
            if (diff > 0) {
                delta.exclusionHits.insert(it.key(), diff);
            }
        }
        trackedSections.insert(key, delta);
    }

    bool sectionHadIssue(const QString &key) const
    {
        const auto it = trackedSections.constFind(key);
        return it != trackedSections.constEnd() && (it->warnCount > 0 || it->critCount > 0);
    }

    void rescanTrackedSection(const QString &key, const std::function<void()> &fn)
    {
        const auto it = trackedSections.constFind(key);
        if (it == trackedSections.constEnd()) {
            runTrackedSection(key, fn);
            return;
        }
        const MaintenanceSectionDelta prev = it.value();
        MaintenanceEngine::rollbackSectionDelta(summary, prev);
        if (cb.onReplaceSection && !prev.sectionTitle.isEmpty()) {
            cb.onReplaceSection(prev.sectionTitle);
        }
        notifyProgress();
        if (!prev.sectionTitle.isEmpty()) {
            log(MaintenanceLogLevel::Info,
                QCoreApplication::translate("MaintenanceEngine", "Re-scanning %1 after cleanup…")
                    .arg(prev.sectionTitle));
        }
        runTrackedSection(key, fn);
    }

    const UserProcessSnapshot &userProcesses()
    {
        if (!hasCachedUserProcs) {
            cachedUserProcs = scanUserProcesses(::getuid());
            hasCachedUserProcs = true;
        }
        return cachedUserProcs;
    }

    const UserProcessSnapshot &refreshUserProcesses()
    {
        cachedUserProcs = scanUserProcesses(::getuid());
        hasCachedUserProcs = true;
        return cachedUserProcs;
    }

    const CmdResult &xbpsQueryList()
    {
        if (!hasCachedXbpsList) {
            cachedXbpsList = runCmd(QStringLiteral("xbps-query"), {QStringLiteral("-l")});
            if (!cachedXbpsList.canceled) {
                hasCachedXbpsList = true;
            }
        }
        return cachedXbpsList;
    }

    void invalidateXbpsListCache()
    {
        hasCachedXbpsList = false;
    }

    bool isCanceled() const
    {
        return cb.cancelFlag && cb.cancelFlag->load(std::memory_order_relaxed);
    }

    void log(MaintenanceLogLevel lvl, const QString &line)
    {
        if (cb.onConsoleLog && !line.isEmpty()) {
            cb.onConsoleLog(lvl, line);
        }
    }

    void notifyProgress()
    {
        if (cb.onProgressSummary) {
            cb.onProgressSummary(summary.progressCounts());
        }
    }

    void section(const QString &title)
    {
        currentSection = title;
        log(MaintenanceLogLevel::Info, QStringLiteral("◆ ") + title);
        if (cb.onSection) {
            cb.onSection(title);
        }
    }

    void ok(const QString &msg)
    {
        summary.okCount++;
        log(MaintenanceLogLevel::Success, msg);
        if (cb.onEntry) {
            MaintenanceResultEntry e;
            e.section = currentSection;
            e.level = MaintenanceLevel::Ok;
            e.text = msg;
            e.rawText = msg;
            e.exclusionScope = ExclusionScope::Check;
            e.excludable = false;
            cb.onEntry(e);
        }
        notifyProgress();
    }

    void info(const QString &msg, bool excludable = false)
    {
        log(MaintenanceLogLevel::Info, msg);
        if (cb.onEntry) {
            MaintenanceResultEntry e;
            e.section = currentSection;
            e.level = MaintenanceLevel::Info;
            e.text = msg;
            e.rawText = msg;
            e.exclusionScope = ExclusionScope::Check;
            e.excludable = excludable;
            cb.onEntry(e);
        }
    }

    void recordExcludedSample(const QString &id, const QString &line)
    {
        const QString clean = MaintenanceDatabase::cleanDisplayLine(line);
        if (id.isEmpty() || clean.isEmpty()) {
            return;
        }
        QStringList &list = summary.exclusionSampleLists[id];
        if (!list.contains(clean) && list.size() < 100) {
            list.append(clean);
        }
    }

    void emitCheckIssue(MaintenanceLevel level, const QString &msg, const QString &rawForMatch = QString())
    {
        const QString matchTarget = rawForMatch.isEmpty() ? msg : rawForMatch;
        if (const MaintenanceExclusion *excl =
                db.findMatchingExclusion(ExclusionScope::Check, matchTarget)) {
            summary.excludedCheckCount++;
            summary.exclusionHits[excl->id] = summary.exclusionHits.value(excl->id, 0) + 1;
            if (!summary.exclusionSamples.contains(excl->id)) {
                summary.exclusionSamples.insert(excl->id, matchTarget);
            }
            recordExcludedSample(excl->id, matchTarget);
            summary.suppressedFindings.append(
                {currentSection, level, msg, matchTarget, ExclusionScope::Check, excl->id});
            log(MaintenanceLogLevel::Detail,
                QStringLiteral("[EXCL] %1 (%2)").arg(msg, excl->label));
            if (opts.showExcluded) {
                if (cb.onEntry) {
                    MaintenanceResultEntry e;
                    e.section = currentSection;
                    e.level = MaintenanceLevel::Excluded;
                    e.text = QCoreApplication::translate("MaintenanceEngine", "%1 (excluded: %2)").arg(msg, excl->label);
                    e.rawText = matchTarget;
                    e.exclusionScope = ExclusionScope::Check;
                    e.matchedExclusionId = excl->id;
                    e.excludable = false;
                    cb.onEntry(e);
                }
            }
            notifyProgress();
            return;
        }

        if (level == MaintenanceLevel::Warn) {
            summary.warnCount++;
            log(MaintenanceLogLevel::Warning, msg);
        } else {
            summary.critCount++;
            log(MaintenanceLogLevel::Error, msg);
        }

        if (cb.onEntry) {
            MaintenanceResultEntry e;
            e.section = currentSection;
            e.level = level;
            e.text = msg;
            e.rawText = matchTarget;
            e.exclusionScope = ExclusionScope::Check;
            e.excludable = true;
            cb.onEntry(e);
        }
        notifyProgress();
    }

    void warn(const QString &msg, const QString &rawForMatch = QString())
    {
        emitCheckIssue(MaintenanceLevel::Warn, msg, rawForMatch);
    }

    void crit(const QString &msg, const QString &rawForMatch = QString())
    {
        emitCheckIssue(MaintenanceLevel::Crit, msg, rawForMatch);
    }

    void detail(const QString &text,
                const QString &rawText = QString(),
                ExclusionScope scope = ExclusionScope::Check,
                bool excludable = false,
                const QString &matchedExclusionId = QString())
    {
        log(MaintenanceLogLevel::Detail, QStringLiteral("• ") + text);
        if (cb.onDetail) {
            cb.onDetail(text, rawText.isEmpty() ? text : rawText, scope, excludable, matchedExclusionId);
        }
    }

    bool canUseSudo() const
    {
        if (::geteuid() == 0) {
            return true;
        }
        return !opts.noSudo && sudoAvailable;
    }

    bool confirm(const QString &question, bool defaultYes = false)
    {
        if (isCanceled()) {
            return false;
        }
        if (opts.dryRun) {
            return true;
        }
        if (opts.assumeYes) {
            log(MaintenanceLogLevel::Detail,
                QStringLiteral("? %1 -> Yes (--yes)").arg(question));
            return true;
        }
        if (!cb.onConfirm) {
            return defaultYes;
        }
        const bool answer = cb.onConfirm(question, defaultYes);
        log(MaintenanceLogLevel::Detail,
            QStringLiteral("? %1 -> %2").arg(question, answer ? QStringLiteral("Yes") : QStringLiteral("No")));
        return answer;
    }

    CmdResult runCmd(const QString &program,
                     const QStringList &args,
                     bool useSudo = false,
                     int timeoutMs = 30000,
                     const QProcessEnvironment *customEnv = nullptr)
    {
        CmdResult res;
        if (isCanceled()) {
            res.canceled = true;
            return res;
        }

        QString actualProg = program;
        QStringList actualArgs = args;
        bool writePassword = false;

        if (useSudo && ::geteuid() != 0) {
            if (!canUseSudo()) {
                res.exitCode = 126;
                res.stdErr = QStringLiteral("sudo unavailable");
                return res;
            }
            const QString resolvedSudo = !sudoPath.isEmpty()
                ? sudoPath
                : QStandardPaths::findExecutable(QStringLiteral("sudo"));
            if (resolvedSudo.isEmpty()) {
                res.exitCode = 127;
                res.notFound = true;
                res.stdErr = QStringLiteral("sudo not found");
                return res;
            }
            actualProg = resolvedSudo;
            if (!opts.sudoPassword.isEmpty()) {
                actualArgs = QStringList{QStringLiteral("-S"), QStringLiteral("-p"), QString(), QStringLiteral("--"), program} + args;
                writePassword = true;
            } else {
                actualArgs = QStringList{QStringLiteral("-n"), QStringLiteral("--"), program} + args;
            }
        } else if (!program.startsWith(QLatin1Char('/'))) {
            const QString resolved = QStandardPaths::findExecutable(program);
            if (resolved.isEmpty()) {
                res.exitCode = 127;
                res.notFound = true;
                res.stdErr = QStringLiteral("command not found: ") + program;
                return res;
            }
            actualProg = resolved;
        }

        QProcess proc;
        if (customEnv) {
            proc.setProcessEnvironment(*customEnv);
        }
        proc.start(actualProg, actualArgs);
        if (!proc.waitForStarted(5000)) {
            res.exitCode = 127;
            res.stdErr = proc.errorString();
            return res;
        }

        if (writePassword) {
            QByteArray pw = opts.sudoPassword.toUtf8();
            pw.append('\n');
            proc.write(pw);
            pw.fill('\0');
            proc.closeWriteChannel();
        } else {
            proc.closeWriteChannel();
        }

        QElapsedTimer elapsed;
        elapsed.start();
        while (proc.state() != QProcess::NotRunning) {
            if (isCanceled()) {
                proc.terminate();
                if (!proc.waitForFinished(1500)) {
                    proc.kill();
                    proc.waitForFinished(1000);
                }
                res.canceled = true;
                return res;
            }
            if (proc.waitForFinished(100)) {
                break;
            }
            if (timeoutMs > 0 && elapsed.elapsed() >= timeoutMs) {
                proc.terminate();
                if (!proc.waitForFinished(1500)) {
                    proc.kill();
                    proc.waitForFinished(1000);
                }
                res.timedOut = true;
                res.exitCode = 124;
                res.stdErr = QStringLiteral("timed out after %1s").arg(timeoutMs / 1000);
                return res;
            }
        }

        res.exitCode = (proc.exitStatus() == QProcess::NormalExit) ? proc.exitCode() : -1;
        res.stdOut = QString::fromUtf8(proc.readAllStandardOutput());
        res.stdErr = QString::fromUtf8(proc.readAllStandardError());
        return res;
    }

    CmdResult runStreamCmd(const QString &program,
                           const QStringList &args,
                           bool useSudo,
                           int timeoutMs,
                           const std::function<void(const QString &)> &onLine)
    {
        CmdResult res;
        if (isCanceled()) {
            res.canceled = true;
            return res;
        }

        QString actualProg = program;
        QStringList actualArgs = args;
        bool writePassword = false;

        const QString resolvedStdbuf = !stdbufPath.isEmpty()
            ? stdbufPath
            : QStandardPaths::findExecutable(QStringLiteral("stdbuf"));
        QStringList innerCmd;
        if (!resolvedStdbuf.isEmpty()) {
            innerCmd << resolvedStdbuf << QStringLiteral("-oL") << program << args;
        } else {
            innerCmd << program << args;
        }

        if (useSudo && ::geteuid() != 0) {
            if (!canUseSudo()) {
                res.exitCode = 126;
                res.stdErr = QStringLiteral("sudo unavailable");
                return res;
            }
            const QString resolvedSudo = !sudoPath.isEmpty()
                ? sudoPath
                : QStandardPaths::findExecutable(QStringLiteral("sudo"));
            if (resolvedSudo.isEmpty()) {
                res.exitCode = 127;
                res.notFound = true;
                res.stdErr = QStringLiteral("sudo not found");
                return res;
            }
            actualProg = resolvedSudo;
            if (!opts.sudoPassword.isEmpty()) {
                actualArgs = QStringList{QStringLiteral("-S"), QStringLiteral("-p"), QString(), QStringLiteral("--")} + innerCmd;
                writePassword = true;
            } else {
                actualArgs = QStringList{QStringLiteral("-n"), QStringLiteral("--")} + innerCmd;
            }
        } else {
            actualProg = innerCmd.first();
            actualArgs = innerCmd.mid(1);
            if (!actualProg.startsWith(QLatin1Char('/'))) {
                const QString resolved = QStandardPaths::findExecutable(actualProg);
                if (resolved.isEmpty()) {
                    res.exitCode = 127;
                    res.notFound = true;
                    res.stdErr = QStringLiteral("command not found: ") + program;
                    return res;
                }
                actualProg = resolved;
            }
        }

        QProcess proc;
        proc.setProcessChannelMode(QProcess::MergedChannels);
        proc.start(actualProg, actualArgs);
        if (!proc.waitForStarted(5000)) {
            res.exitCode = 127;
            res.stdErr = proc.errorString();
            return res;
        }

        if (writePassword) {
            QByteArray pw = opts.sudoPassword.toUtf8();
            pw.append('\n');
            proc.write(pw);
            pw.fill('\0');
            proc.closeWriteChannel();
        } else {
            proc.closeWriteChannel();
        }

        QByteArray buf;
        QStringList collected;

        constexpr int kMaxCollectedLines = 4000;
        auto emitRaw = [&](const QByteArray &rawBytes) {
            QString text = QString::fromUtf8(rawBytes);
            if (text.contains(QLatin1Char('\r'))) {
                const QStringList parts = text.split(QLatin1Char('\r'), Qt::SkipEmptyParts);
                text = parts.isEmpty() ? QString() : parts.last();
            }
            const QString clean = stripTerminalControls(text).trimmed();
            if (clean.isEmpty()) {
                return;
            }
            if (collected.size() < kMaxCollectedLines) {
                collected.append(clean);
            }
            if (onLine) {
                onLine(clean);
            }
        };

        auto drain = [&]() {
            const QByteArray chunk = proc.readAllStandardOutput();
            if (!chunk.isEmpty()) {
                buf.append(chunk);
                int offset = 0;
                int nl = -1;
                while ((nl = buf.indexOf('\n', offset)) >= 0) {
                    emitRaw(buf.mid(offset, nl - offset));
                    offset = nl + 1;
                }
                if (offset > 0) {
                    buf.remove(0, offset);
                }
            }
        };

        QElapsedTimer elapsed;
        elapsed.start();
        while (proc.state() != QProcess::NotRunning) {
            if (isCanceled()) {
                proc.terminate();
                if (!proc.waitForFinished(1500)) {
                    proc.kill();
                    proc.waitForFinished(1000);
                }
                res.canceled = true;
                return res;
            }
            proc.waitForReadyRead(100);
            drain();
            if (timeoutMs > 0 && elapsed.elapsed() >= timeoutMs) {
                proc.terminate();
                if (!proc.waitForFinished(1500)) {
                    proc.kill();
                    proc.waitForFinished(1000);
                }
                res.timedOut = true;
                res.exitCode = 124;
                res.stdOut = collected.join(QLatin1Char('\n'));
                res.stdErr = QStringLiteral("timed out after %1s").arg(timeoutMs / 1000);
                return res;
            }
        }
        drain();
        if (!buf.isEmpty()) {
            emitRaw(buf);
            buf.clear();
        }

        res.exitCode = (proc.exitStatus() == QProcess::NormalExit) ? proc.exitCode() : -1;
        res.stdOut = collected.join(QLatin1Char('\n'));
        return res;
    }
};

// ---------------------------------------------------------------------------
// Diagnostic Checks (Universal Void Linux + KDE Plasma 6)
// ---------------------------------------------------------------------------

void checkKernelAndHardware(RunContext &ctx)
{
    ctx.section(QCoreApplication::translate("MaintenanceEngine", "Kernel, Boot & Hardware"));

    const QString kver = kernelRelease();
    const QString arch = QSysInfo::currentCpuArchitecture();
    ctx.info(QCoreApplication::translate("MaintenanceEngine", "Running kernel: %1 (%2)").arg(kver, arch));

    // Verify initramfs exists for the currently running kernel (catches interrupted upgrades / full /boot)
    const QString initramfsPath = QStringLiteral("/boot/initramfs-%1.img").arg(kver);
    const QFileInfo initramfsFi(initramfsPath);
    if (initramfsFi.exists() && initramfsFi.size() > 0) {
        ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Initramfs image present for running kernel (%1, %2)")
                   .arg(initramfsFi.fileName(), MaintenanceEngine::formatBytes(initramfsFi.size())));
    } else if (QDir(QStringLiteral("/boot")).exists()) {
        ctx.crit(QCoreApplication::translate("MaintenanceEngine", "Missing or empty initramfs for running kernel (%1) — regenerate via Quick update or 'xbps-reconfigure -f'")
                     .arg(initramfsPath));
    }

    // Check if a newer kernel is installed on disk than what is currently booted (reboot recommended)
    const CmdResult &xbpsList = ctx.xbpsQueryList();
    QStringList modEntries;
    for (const QString &modRoot : {QStringLiteral("/lib/modules"), QStringLiteral("/usr/lib/modules")}) {
        const QDir d(modRoot);
        if (d.exists()) {
            modEntries.append(d.entryList(QDir::Dirs | QDir::NoDotAndDotDot));
        }
    }
    const QDir bootDirObj(QStringLiteral("/boot"));
    const QStringList bootFiles = bootDirObj.exists()
        ? bootDirObj.entryList({QStringLiteral("vmlinuz-*")}, QDir::Files)
        : QStringList();
    const bool hasReconf = !QStandardPaths::findExecutable(QStringLiteral("xbps-reconfigure")).isEmpty();
    const bool hasDracut = !QStandardPaths::findExecutable(QStringLiteral("dracut")).isEmpty();
    const QVector<InstalledKernelInfo> installedKernels = MaintenanceEngine::detectInstalledKernelsFromData(
        kver, modEntries, bootFiles, xbpsList.exitCode == 0 ? xbpsList.stdOut : QString(), hasReconf, hasDracut);
    if (installedKernels.size() >= 2 && installedKernels[0].isRunning) {
        const QString &newestOther = installedKernels[1].kver;
        // detectInstalledKernels() places running kernel at index 0 and remaining sorted newest-first
        auto parseTuple = [](const QString &v) {
            QVector<int> nums;
            static const QRegularExpression numRe(QStringLiteral("\\d+"));
            auto it = numRe.globalMatch(v);
            while (it.hasNext()) {
                nums.append(it.next().captured(0).toInt());
            }
            return nums;
        };
        const QVector<int> runTuple = parseTuple(kver);
        const QVector<int> newTuple = parseTuple(newestOther);
        bool newerAvailable = false;
        const int n = qMax(runTuple.size(), newTuple.size());
        for (int i = 0; i < n; ++i) {
            const int rv = i < runTuple.size() ? runTuple[i] : 0;
            const int nv = i < newTuple.size() ? newTuple[i] : 0;
            if (nv != rv) {
                newerAvailable = (nv > rv);
                break;
            }
        }
        if (newerAvailable) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Newer kernel installed (%1) than currently running (%2) — reboot recommended to activate it")
                         .arg(newestOther, kver));
        }
    }

    // CPU microcode check on bare metal (Void Handbook: intel-ucode / linux-firmware-amd)
    // Reuse cached xbps-query -l output instead of forking an extra subprocess.
    const QString cpuInfo = readTrimmedFile(QStringLiteral("/proc/cpuinfo"));
    const bool isHypervisor = cpuInfo.contains(QStringLiteral("hypervisor"));
    if (!isHypervisor && xbpsList.exitCode == 0) {
        auto hasXbpsPkg = [&](const QString &pkgName) {
            const QString prefix = QStringLiteral(" ") + pkgName + QLatin1Char('-');
            for (const QString &ln : xbpsList.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                if (ln.contains(prefix)) {
                    return true;
                }
            }
            return false;
        };
        if (cpuInfo.contains(QStringLiteral("GenuineIntel"))) {
            if (hasXbpsPkg(QStringLiteral("intel-ucode"))) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Intel CPU microcode package installed (intel-ucode)"));
            } else {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Intel CPU detected without 'intel-ucode' package (Void Handbook recommends installing from void-repo-nonfree)"));
            }
        } else if (cpuInfo.contains(QStringLiteral("AuthenticAMD"))) {
            if (hasXbpsPkg(QStringLiteral("linux-firmware-amd"))) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "AMD CPU/GPU firmware & microcode installed (linux-firmware-amd)"));
            } else {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "AMD CPU detected without 'linux-firmware-amd' package"));
            }
        }
    }

    // Adaptive NVIDIA DRM modeset check (only when nvidia_drm module is loaded)
    if (QFileInfo::exists(QStringLiteral("/sys/module/nvidia_drm"))) {
        const QString modesetParam = readTrimmedFile(QStringLiteral("/sys/module/nvidia_drm/parameters/modeset"));
        const QString cmdline = readTrimmedFile(QStringLiteral("/proc/cmdline"));
        if (modesetParam == QLatin1String("Y") || modesetParam == QLatin1String("1")
            || cmdline.contains(QStringLiteral("nvidia_drm.modeset=1"))) {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "NVIDIA DRM kernel modesetting active (nvidia_drm.modeset=1)"));
        } else {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "NVIDIA driver loaded without DRM modesetting (set nvidia_drm.modeset=1 for Wayland)"));
        }
    }

    if (!QStandardPaths::findExecutable(QStringLiteral("vkpurge")).isEmpty()) {
        const CmdResult vk = ctx.runCmd(QStringLiteral("vkpurge"), {QStringLiteral("list")});
        if (vk.canceled) {
            return;
        }
        if (vk.exitCode != 0) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "vkpurge list failed: %1")
                         .arg(vk.stdErr.trimmed().isEmpty() ? QString::number(vk.exitCode) : vk.stdErr.trimmed()));
        } else {
            QStringList oldKernels;
            for (const QString &ln : vk.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                const QString t = ln.trimmed();
                if (!t.isEmpty()) {
                    oldKernels.append(t);
                }
            }
            if (!oldKernels.isEmpty()) {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "%1 old kernel(s) pending cleanup: %2 (use Clean mode to remove)")
                             .arg(oldKernels.size())
                             .arg(oldKernels.join(QStringLiteral(", "))));
            } else {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "No old kernels pending in vkpurge"));
            }
        }
    }

    // Optional MSI EC sensors (if running on MSI laptop with msi_ec loaded)
    const QString msiEcDir = QStringLiteral("/sys/devices/platform/msi-ec");
    bool reportedCpuTemp = false;
    if (QFileInfo(msiEcDir).isDir()) {
        const QString shift = readTrimmedFile(msiEcDir + QStringLiteral("/shift_mode"));
        const QString fan = readTrimmedFile(msiEcDir + QStringLiteral("/fan_mode"));
        const QString cpuT = readTrimmedFile(msiEcDir + QStringLiteral("/cpu/realtime_temperature"));
        const QString gpuT = readTrimmedFile(msiEcDir + QStringLiteral("/gpu/realtime_temperature"));
        const QString cpuRpm = readTrimmedFile(msiEcDir + QStringLiteral("/cpu/realtime_fan_speed"));
        const QString gpuRpm = readTrimmedFile(msiEcDir + QStringLiteral("/gpu/realtime_fan_speed"));
        ctx.ok(QCoreApplication::translate("MaintenanceEngine", "msi_ec active: shift=%1, fan=%2 | CPU %3°C (%4 RPM) · GPU %5°C (%6 RPM)")
                   .arg(shift.isEmpty() ? QStringLiteral("?") : shift,
                        fan.isEmpty() ? QStringLiteral("?") : fan,
                        cpuT.isEmpty() ? QStringLiteral("?") : cpuT,
                        cpuRpm.isEmpty() ? QStringLiteral("?") : cpuRpm,
                        gpuT.isEmpty() ? QStringLiteral("?") : gpuT,
                        gpuRpm.isEmpty() ? QStringLiteral("?") : gpuRpm));
        reportedCpuTemp = true;
        bool okInt = false;
        if (const int v = cpuT.toInt(&okInt); okInt && v >= 88) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Elevated CPU temperature: %1°C").arg(v));
        }
        if (const int v = gpuT.toInt(&okInt); okInt && v >= 88) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Elevated GPU temperature: %1°C").arg(v));
        }
    }

    // Universal Linux hwmon thermal sensors (works on Intel/AMD desktops & laptops)
    if (!reportedCpuTemp) {
        QDir hwmonRoot(QStringLiteral("/sys/class/hwmon"));
        int maxCpuTempC = -1;
        QString maxCpuSource;
        for (const QString &entry : hwmonRoot.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            const QString dirPath = hwmonRoot.filePath(entry);
            const QString name = readTrimmedFile(dirPath + QStringLiteral("/name"));
            if (name != QLatin1String("coretemp") && name != QLatin1String("k10temp")
                && name != QLatin1String("zenpower") && name != QLatin1String("cpu_thermal")
                && name != QLatin1String("acpitz")) {
                continue;
            }
            const QDir d(dirPath);
            for (const QString &tf : d.entryList({QStringLiteral("temp*_input")}, QDir::Files)) {
                bool okNum = false;
                const int milliC = readTrimmedFile(d.filePath(tf)).toInt(&okNum);
                if (okNum && milliC > 0 && milliC < 150000) {
                    const int c = milliC / 1000;
                    if (c > maxCpuTempC) {
                        maxCpuTempC = c;
                        maxCpuSource = name;
                    }
                }
            }
        }
        if (maxCpuTempC >= 0) {
            if (maxCpuTempC >= 88) {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Elevated CPU thermal sensor (%1): %2°C").arg(maxCpuSource).arg(maxCpuTempC));
            } else {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "CPU thermal sensor (%1): %2°C").arg(maxCpuSource).arg(maxCpuTempC));
            }
        }
    }

    // Universal laptop battery inspection (auto-discovers BAT0, BAT1, etc.; skipped on desktops)
    QDir psDir(QStringLiteral("/sys/class/power_supply"));
    const QStringList batteries = psDir.entryList({QStringLiteral("BAT*")}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString &batName : batteries) {
        const QString batPath = psDir.filePath(batName);
        const QString cap = readTrimmedFile(batPath + QStringLiteral("/capacity"));
        const QString status = readTrimmedFile(batPath + QStringLiteral("/status"));
        QString fullStr = readTrimmedFile(batPath + QStringLiteral("/charge_full"));
        QString designStr = readTrimmedFile(batPath + QStringLiteral("/charge_full_design"));
        if (fullStr.isEmpty() || designStr.isEmpty()) {
            fullStr = readTrimmedFile(batPath + QStringLiteral("/energy_full"));
            designStr = readTrimmedFile(batPath + QStringLiteral("/energy_full_design"));
        }
        QString healthPart;
        double healthPct = -1.0;
        bool okF = false, okD = false;
        const double fullVal = fullStr.toDouble(&okF);
        const double designVal = designStr.toDouble(&okD);
        if (okF && okD && designVal > 0.0) {
            healthPct = (fullVal / designVal) * 100.0;
            healthPart = QCoreApplication::translate("MaintenanceEngine", ", health %1%").arg(QString::number(healthPct, 'f', 1));
        }

        const QString startTh = readTrimmedFile(batPath + QStringLiteral("/charge_control_start_threshold"));
        const QString endTh = readTrimmedFile(batPath + QStringLiteral("/charge_control_end_threshold"));
        QString threshPart;
        if (!startTh.isEmpty() && !endTh.isEmpty()) {
            threshPart = QCoreApplication::translate("MaintenanceEngine", ", charge threshold %1%–%2%").arg(startTh, endTh);
        }

        const QString msg = QCoreApplication::translate("MaintenanceEngine", "Battery %1: %2% (%3%4)%5")
                                .arg(batName,
                                     cap.isEmpty() ? QStringLiteral("?") : cap,
                                     status.isEmpty() ? QStringLiteral("?") : status,
                                     healthPart,
                                     threshPart);
        if (healthPct >= 0.0 && healthPct < 70.0) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Low battery health on %1 (%2%)").arg(batName, QString::number(healthPct, 'f', 1)));
        }
        ctx.ok(msg);
    }
}

void checkServicesAndSecurity(RunContext &ctx)
{
    ctx.section(QCoreApplication::translate("MaintenanceEngine", "runit Services, Firewall & Clock"));

    const QDir svcDir(QStringLiteral("/var/service"));
    if (!svcDir.exists()) {
        ctx.crit(QCoreApplication::translate("MaintenanceEngine", "/var/service does not exist (not a standard runit Void Linux host)"));
        return;
    }

    const QStringList allEntries = svcDir.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System, QDir::Name);
    QStringList entries;
    QStringList brokenLinks;
    QSet<QString> present;
    for (const QString &s : allEntries) {
        const QString full = svcDir.filePath(s);
        const QFileInfo fi(full);
        if (fi.isSymLink() && !QFileInfo::exists(fi.symLinkTarget())) {
            brokenLinks.append(s);
            continue;
        }
        if (fi.isDir()) {
            entries.append(s);
            present.insert(s);
        }
    }

    if (!brokenLinks.isEmpty()) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Broken symlink(s) in /var/service: %1")
                     .arg(brokenLinks.join(QStringLiteral(", "))));
    }

    // Void Linux Handbook allows elogind either D-Bus activated or enabled in /var/service
    if (present.contains(QStringLiteral("elogind"))) {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "elogind service is explicitly enabled in /var/service (sv status will verify it is running cleanly)"));
    } else if (QFileInfo::exists(QStringLiteral("/usr/libexec/elogind/elogind"))
               || !QStandardPaths::findExecutable(QStringLiteral("loginctl")).isEmpty()) {
        ctx.ok(QCoreApplication::translate("MaintenanceEngine", "elogind configured for on-demand activation via dbus"));
    }

    // Essential core services for Void Linux + KDE Plasma
    if (!present.contains(QStringLiteral("dbus"))) {
        ctx.crit(QCoreApplication::translate("MaintenanceEngine", "Core service 'dbus' is not enabled in /var/service"));
    }
    if (!present.contains(QStringLiteral("udevd"))) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Core service 'udevd' is not enabled in /var/service"));
    }
    const bool hasNetworkSvc = present.contains(QStringLiteral("NetworkManager"))
        || present.contains(QStringLiteral("dhcpcd"))
        || present.contains(QStringLiteral("iwd"))
        || present.contains(QStringLiteral("connmand"))
        || present.contains(QStringLiteral("wicd"));
    if (!hasNetworkSvc) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "No standard networking service (NetworkManager, dhcpcd, iwd, connmand) enabled in /var/service"));
    }

    // Void Handbook / r/voidlinux: detect conflicting network managers running simultaneously
    if (present.contains(QStringLiteral("NetworkManager"))) {
        QStringList netConflicts;
        for (const QString &conflict : {QStringLiteral("dhcpcd"), QStringLiteral("wpa_supplicant"),
                                        QStringLiteral("wicd"), QStringLiteral("connmand")}) {
            if (present.contains(conflict)) {
                netConflicts.append(conflict);
            }
        }
        if (!netConflicts.isEmpty()) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Conflicting networking service(s) enabled alongside NetworkManager: %1 (remove from /var/service to avoid dropped connections)")
                         .arg(netConflicts.join(QStringLiteral(", "))));
        }
    }

    // Void Handbook: verify socklog pairing (socklog-unix + nanoklogd) and detect multiple syslog daemons
    QStringList syslogs;
    for (const QString &sl : {QStringLiteral("socklog-unix"), QStringLiteral("rsyslogd"),
                              QStringLiteral("syslog-ng"), QStringLiteral("metalog")}) {
        if (present.contains(sl)) {
            syslogs.append(sl);
        }
    }
    if (syslogs.size() > 1) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Multiple syslog daemons enabled simultaneously in /var/service: %1")
                     .arg(syslogs.join(QStringLiteral(", "))));
    } else if (present.contains(QStringLiteral("socklog-unix")) && !present.contains(QStringLiteral("nanoklogd"))) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "socklog-unix is enabled without nanoklogd (kernel logs will not be captured into /var/log/socklog)"));
    } else if (syslogs.isEmpty()) {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "No syslog daemon enabled in /var/service (Void Handbook recommends installing 'socklog-void')"));
    }

    if (ctx.canUseSudo()) {
        if (entries.isEmpty()) {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "No enabled runit services found in /var/service"));
        } else {
            QStringList svArgs = {QStringLiteral("status")};
            for (const QString &s : entries) {
                svArgs.append(svcDir.filePath(s));
            }
            const CmdResult sv = ctx.runCmd(QStringLiteral("sv"), svArgs, true);
            if (sv.canceled) {
                return;
            }
            QStringList downSvcs;
            for (const QString &ln : sv.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                const QString t = ln.trimmed();
                if (!t.isEmpty() && !t.startsWith(QStringLiteral("run:"))) {
                    downSvcs.append(t);
                }
            }
            if (!downSvcs.isEmpty()) {
                for (const QString &d : downSvcs) {
                    ctx.crit(QCoreApplication::translate("MaintenanceEngine", "runit service not running: %1").arg(d));
                }
            } else if (sv.exitCode != 0 && sv.stdOut.trimmed().isEmpty()) {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Could not query runit service status via sv: %1")
                             .arg(sv.stdErr.trimmed().isEmpty() ? QString::number(sv.exitCode) : sv.stdErr.trimmed()));
            } else {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "All enabled runit services running (%1 active)").arg(present.size()));
            }
        }

        // Adaptive firewall check
        if (present.contains(QStringLiteral("ufw")) && !QStandardPaths::findExecutable(QStringLiteral("ufw")).isEmpty()) {
            const CmdResult ufw = ctx.runCmd(QStringLiteral("ufw"), {QStringLiteral("status")}, true);
            if (ufw.canceled) {
                return;
            }
            if (ufw.stdOut.contains(QStringLiteral("Status: active"))) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "UFW firewall active"));
            } else {
                const QString detail = ufw.stdOut.trimmed().isEmpty() ? ufw.stdErr.trimmed() : ufw.stdOut.trimmed();
                ctx.crit(QCoreApplication::translate("MaintenanceEngine", "UFW firewall inactive or errored: %1").arg(detail));
            }
        } else if (present.contains(QStringLiteral("firewalld")) || present.contains(QStringLiteral("nftables"))) {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Firewall service enabled (%1)")
                       .arg(present.contains(QStringLiteral("firewalld")) ? QStringLiteral("firewalld")
                                                                          : QStringLiteral("nftables")));
        } else {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "No managed firewall service enabled in /var/service (ufw/firewalld/nftables)"));
        }
    } else {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "No-sudo mode: %1 service(s) present in /var/service (enable sudo to verify sv/firewall status)")
                     .arg(present.size()));
    }

    // Adaptive time synchronization check
    if (!QStandardPaths::findExecutable(QStringLiteral("chronyc")).isEmpty() && present.contains(QStringLiteral("chronyd"))) {
        const CmdResult ch = ctx.runCmd(QStringLiteral("chronyc"), {QStringLiteral("tracking")});
        if (ch.exitCode == 0 && ch.stdOut.contains(QStringLiteral("Leap status     : Normal"))) {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "chronyd time synchronization healthy"));
        } else if (ch.exitCode == 0) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "chronyd active but not yet fully synchronized"));
        }
    } else if (present.contains(QStringLiteral("ntpd")) || present.contains(QStringLiteral("openntpd"))) {
        ctx.ok(QCoreApplication::translate("MaintenanceEngine", "NTP time synchronization service enabled"));
    }
}

void checkDkmsGpuAndSession(RunContext &ctx, bool verboseGpu)
{
    ctx.section(QCoreApplication::translate("MaintenanceEngine", "DKMS, GPU & Session"));

    const QString kver = kernelRelease();

    // Adaptive DKMS check: verifies every registered DKMS module for the running kernel
    if (!QStandardPaths::findExecutable(QStringLiteral("dkms")).isEmpty()) {
        const CmdResult dkms = ctx.runCmd(QStringLiteral("dkms"), {QStringLiteral("status")});
        if (dkms.canceled) {
            return;
        }
        const QStringList lines = dkms.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QHash<QString, QStringList> byModule;
        for (const QString &raw : lines) {
            const QString ln = raw.trimmed();
            if (ln.isEmpty()) {
                continue;
            }
            const QString mod = ln.section(QLatin1Char('/'), 0, 0).trimmed();
            if (!mod.isEmpty()) {
                byModule[mod].append(ln);
            }
        }
        if (byModule.isEmpty()) {
            if (verboseGpu) {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "DKMS installed with no registered out-of-tree modules"));
            }
        } else {
            QStringList mods = byModule.keys();
            mods.sort();
            for (const QString &mod : mods) {
                const QStringList &modLines = byModule[mod];
                QString matchedLine;
                for (const QString &ml : modLines) {
                    if (ml.contains(kver) && ml.contains(QStringLiteral("installed"), Qt::CaseInsensitive)) {
                        matchedLine = ml;
                        break;
                    }
                }
                if (!matchedLine.isEmpty()) {
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "DKMS %1: %2").arg(mod, matchedLine));
                } else {
                    ctx.crit(QCoreApplication::translate("MaintenanceEngine", "DKMS %1 not installed for kernel %2: %3")
                                 .arg(mod, kver, modLines.join(QStringLiteral("; "))));
                }
            }
        }
    }

    // Universal DRM GPU discovery (Intel, AMD, NVIDIA, hybrid Optimus/PRIME, VirtIO, etc.)
    struct DetectedGpu {
        QString card;
        QString cardPath;
        QString devPath;
        QString vendor;
        QString driver;
        bool bootVga = false;
    };
    QVector<DetectedGpu> detectedGpus;
    QDir drmDir(QStringLiteral("/sys/class/drm"));
    static const QRegularExpression cardRe(QStringLiteral("^card\\d+$"));
    for (const QString &entry : drmDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        if (!cardRe.match(entry).hasMatch()) {
            continue;
        }
        const QString cardPath = drmDir.filePath(entry);
        const QString devPath = cardPath + QStringLiteral("/device");
        const QString vendor = vendorNameForPciId(readTrimmedFile(devPath + QStringLiteral("/vendor")));
        const QFileInfo drvLink(devPath + QStringLiteral("/driver"));
        const QString driver = drvLink.isSymLink() ? QFileInfo(drvLink.symLinkTarget()).fileName() : QString();
        if (vendor.isEmpty() && driver.isEmpty()) {
            continue;
        }
        DetectedGpu gpu;
        gpu.card = entry;
        gpu.cardPath = cardPath;
        gpu.devPath = devPath;
        gpu.vendor = vendor;
        gpu.driver = driver;
        gpu.bootVga = (readTrimmedFile(devPath + QStringLiteral("/boot_vga")) == QLatin1String("1"));
        detectedGpus.append(gpu);

        const QString gpuLabel = driver.isEmpty()
            ? QStringLiteral("%1 (%2)").arg(vendor, entry)
            : QStringLiteral("%1 [%2] (%3)").arg(vendor.isEmpty() ? QStringLiteral("GPU") : vendor, driver, entry);
        ctx.ok(QCoreApplication::translate("MaintenanceEngine", "DRM GPU detected: %1").arg(gpuLabel));
    }

    QDir devDri(QStringLiteral("/dev/dri"));
    const QStringList renderNodes = devDri.entryList({QStringLiteral("renderD*")}, QDir::System, QDir::Name);
    if (!renderNodes.isEmpty()) {
        ctx.ok(QCoreApplication::translate("MaintenanceEngine", "DRI render nodes available: %1").arg(renderNodes.join(QStringLiteral(", "))));
    } else if (!detectedGpus.isEmpty()) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "No /dev/dri/renderD* nodes detected"));
    }

    // Native sysfs GPU telemetry for AMD (amdgpu) & Intel (i915/xe) — zero external dependencies
    for (const DetectedGpu &gpu : detectedGpus) {
        if (gpu.driver == QLatin1String("amdgpu")) {
            QStringList metrics;
            int edgeTempC = -1;
            int junctionTempC = -1;
            const QDir hmRoot(gpu.devPath + QStringLiteral("/hwmon"));
            for (const QString &hm : hmRoot.entryList({QStringLiteral("hwmon*")}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
                const QString hmPath = hmRoot.filePath(hm);
                bool okT1 = false, okT2 = false, okP = false;
                const int t1 = readTrimmedFile(hmPath + QStringLiteral("/temp1_input")).toInt(&okT1);
                if (okT1 && t1 > 0 && t1 < 150000) {
                    edgeTempC = t1 / 1000;
                }
                const int t2 = readTrimmedFile(hmPath + QStringLiteral("/temp2_input")).toInt(&okT2);
                if (okT2 && t2 > 0 && t2 < 150000) {
                    junctionTempC = t2 / 1000;
                }
                qint64 uWatts = readTrimmedFile(hmPath + QStringLiteral("/power1_average")).toLongLong(&okP);
                if (!okP || uWatts <= 0) {
                    uWatts = readTrimmedFile(hmPath + QStringLiteral("/power1_input")).toLongLong(&okP);
                }
                if (okP && uWatts > 0) {
                    metrics << QStringLiteral("%1 W").arg(QString::number(static_cast<double>(uWatts) / 1000000.0, 'f', 1));
                }
                break;
            }
            if (edgeTempC >= 0) {
                QString tStr = QStringLiteral("%1°C").arg(edgeTempC);
                if (junctionTempC >= 0) {
                    tStr += QStringLiteral(" (hotspot %1°C)").arg(junctionTempC);
                }
                metrics.prepend(tStr);
            }
            bool okVUsed = false, okVTot = false;
            const qint64 vramUsed = readTrimmedFile(gpu.devPath + QStringLiteral("/mem_info_vram_used")).toLongLong(&okVUsed);
            const qint64 vramTotal = readTrimmedFile(gpu.devPath + QStringLiteral("/mem_info_vram_total")).toLongLong(&okVTot);
            if (okVUsed && okVTot && vramTotal > 0) {
                metrics << QStringLiteral("VRAM %1 / %2")
                               .arg(MaintenanceEngine::formatBytes(vramUsed),
                                    MaintenanceEngine::formatBytes(vramTotal));
            }
            const QString busy = readTrimmedFile(gpu.devPath + QStringLiteral("/gpu_busy_percent"));
            if (!busy.isEmpty()) {
                metrics << QStringLiteral("util %1%").arg(busy);
            }
            if (!metrics.isEmpty()) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "AMD [amdgpu] (%1): %2")
                           .arg(gpu.card, metrics.join(QStringLiteral(", "))));
                if (edgeTempC >= 90) {
                    ctx.warn(QCoreApplication::translate("MaintenanceEngine", "AMD GPU (%1) running hot: edge %2°C")
                                 .arg(gpu.card)
                                 .arg(edgeTempC));
                } else if (junctionTempC >= 100) {
                    ctx.warn(QCoreApplication::translate("MaintenanceEngine", "AMD GPU (%1) running hot: hotspot %2°C")
                                 .arg(gpu.card)
                                 .arg(junctionTempC));
                }
            }
        } else if (gpu.driver == QLatin1String("i915") || gpu.driver == QLatin1String("xe")) {
            auto readFirstNonEmpty = [](const QStringList &paths) {
                for (const QString &p : paths) {
                    const QString v = readTrimmedFile(p);
                    if (!v.isEmpty()) {
                        return v;
                    }
                }
                return QString();
            };
            const QString curMhz = readFirstNonEmpty({
                gpu.cardPath + QStringLiteral("/gt_act_freq_mhz"),
                gpu.cardPath + QStringLiteral("/gt_cur_freq_mhz"),
                gpu.cardPath + QStringLiteral("/gt/gt0/rps_act_freq_mhz"),
                gpu.devPath + QStringLiteral("/tile0/gt0/freq0/act_freq"),
            });
            const QString minMhz = readFirstNonEmpty({
                gpu.cardPath + QStringLiteral("/gt_min_freq_mhz"),
                gpu.cardPath + QStringLiteral("/gt/gt0/rps_min_freq_mhz"),
                gpu.devPath + QStringLiteral("/tile0/gt0/freq0/min_freq"),
            });
            const QString maxMhz = readFirstNonEmpty({
                gpu.cardPath + QStringLiteral("/gt_max_freq_mhz"),
                gpu.cardPath + QStringLiteral("/gt_RP0_freq_mhz"),
                gpu.cardPath + QStringLiteral("/gt/gt0/rps_max_freq_mhz"),
                gpu.devPath + QStringLiteral("/tile0/gt0/freq0/max_freq"),
            });
            QStringList intelParts;
            if (!curMhz.isEmpty()) {
                if (!minMhz.isEmpty() && !maxMhz.isEmpty()) {
                    intelParts << QCoreApplication::translate("MaintenanceEngine", "clock %1 MHz (range %2–%3 MHz)")
                                      .arg(curMhz, minMhz, maxMhz);
                } else {
                    intelParts << QCoreApplication::translate("MaintenanceEngine", "clock %1 MHz").arg(curMhz);
                }
            }
            const QDir hmRoot(gpu.devPath + QStringLiteral("/hwmon"));
            for (const QString &hm : hmRoot.entryList({QStringLiteral("hwmon*")}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
                bool okT = false;
                const int t1 = readTrimmedFile(hmRoot.filePath(hm) + QStringLiteral("/temp1_input")).toInt(&okT);
                if (okT && t1 > 0 && t1 < 150000) {
                    intelParts << QStringLiteral("%1°C").arg(t1 / 1000);
                    break;
                }
            }
            if (!intelParts.isEmpty()) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Intel [%1] (%2): %3")
                           .arg(gpu.driver, gpu.card, intelParts.join(QStringLiteral(", "))));
            }
        }
    }

    // Hybrid GPU RTD3 runtime power management inspection (read BEFORE nvidia-smi so we don't wake a suspended dGPU!)
    bool nvidiaSuspendedInRtd3 = false;
    if (detectedGpus.size() >= 2) {
        for (const DetectedGpu &gpu : detectedGpus) {
            if (gpu.bootVga && gpu.driver != QLatin1String("nvidia")) {
                continue;
            }
            const QString rtStatus = readTrimmedFile(gpu.devPath + QStringLiteral("/power/runtime_status"));
            const QString pmCtrl = readTrimmedFile(gpu.devPath + QStringLiteral("/power/control"));
            const QString pciState = readTrimmedFile(gpu.devPath + QStringLiteral("/power_state"));
            if (rtStatus.isEmpty()) {
                continue;
            }
            const QString stateSuffix = pciState.isEmpty() ? QString() : (pciState + QStringLiteral(", "));
            if (rtStatus == QLatin1String("suspended")) {
                if (gpu.driver == QLatin1String("nvidia")) {
                    nvidiaSuspendedInRtd3 = true;
                }
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Hybrid dGPU %1 [%2] (%3): RTD3 suspended (%4control=%5 — saving power)")
                           .arg(gpu.vendor, gpu.driver, gpu.card, stateSuffix, pmCtrl.isEmpty() ? QStringLiteral("?") : pmCtrl));
            } else {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "Hybrid dGPU %1 [%2] (%3): runtime_status=%4 (%5control=%6)")
                             .arg(gpu.vendor,
                                  gpu.driver,
                                  gpu.card,
                                  rtStatus,
                                  stateSuffix,
                                  pmCtrl.isEmpty() ? QStringLiteral("?") : pmCtrl));
            }
        }
    }

    // NVIDIA Wayland fbdev parameter check (when exposed by nvidia_drm)
    if (QFileInfo::exists(QStringLiteral("/sys/module/nvidia_drm/parameters/fbdev"))) {
        const QString fbdev = readTrimmedFile(QStringLiteral("/sys/module/nvidia_drm/parameters/fbdev"));
        if (fbdev == QLatin1String("Y") || fbdev == QLatin1String("1")) {
            if (verboseGpu) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "NVIDIA DRM framebuffer active (nvidia_drm.fbdev=1)"));
            }
        } else if (verboseGpu) {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "NVIDIA DRM fbdev is disabled (nvidia_drm.fbdev=%1)").arg(fbdev));
        }
    }

    // Optional NVIDIA telemetry via nvidia-smi (skip waking a cleanly RTD3-suspended dGPU during routine Check)
    if (!QStandardPaths::findExecutable(QStringLiteral("nvidia-smi")).isEmpty()
        && QFileInfo::exists(QStringLiteral("/sys/module/nvidia"))) {
        if (nvidiaSuspendedInRtd3 && !verboseGpu) {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "NVIDIA dGPU is cleanly suspended in RTD3 — skipped nvidia-smi to avoid waking it (run GPU & Drivers mode for live telemetry)"));
        } else {
            const CmdResult q = ctx.runCmd(
                QStringLiteral("nvidia-smi"),
                {QStringLiteral("--query-gpu=name,driver_version,temperature.gpu,power.draw,enforced.power.limit,memory.used,memory.total,utilization.gpu"),
                 QStringLiteral("--format=csv,noheader,nounits")});
            if (q.canceled) {
                return;
            }
            if (q.exitCode == 0 && !q.stdOut.trimmed().isEmpty()) {
                const QStringList rows = q.stdOut.trimmed().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                for (const QString &row : rows) {
                    const QStringList parts = row.split(QLatin1Char(','));
                    if (parts.size() >= 8) {
                        const QString name = parts[0].trimmed();
                        const QString drv = parts[1].trimmed();
                        const QString temp = parts[2].trimmed();
                        const QString pwr = parts[3].trimmed();
                        const QString plim = parts[4].trimmed();
                        const QString mused = parts[5].trimmed();
                        const QString mtot = parts[6].trimmed();
                        const QString util = parts[7].trimmed();
                        const QString pwrStr = (!plim.isEmpty() && !plim.contains(QStringLiteral("N/A")))
                            ? QStringLiteral("%1/%2 W").arg(pwr, plim)
                            : QStringLiteral("%1 W").arg(pwr);
                        ctx.ok(QCoreApplication::translate("MaintenanceEngine", "%1 (NVIDIA %2): %3°C, %4, VRAM %5/%6 MiB, util %7%")
                                   .arg(name, drv, temp, pwrStr, mused, mtot, util));
                        bool okTemp = false;
                        if (const double t = temp.toDouble(&okTemp); okTemp && t >= 85.0) {
                            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "%1 running hot: %2°C").arg(name, temp));
                        }
                    }
                }

                const CmdResult pmon = ctx.runCmd(QStringLiteral("nvidia-smi"), {QStringLiteral("pmon"), QStringLiteral("-c"), QStringLiteral("1")});
                if (pmon.canceled) {
                    return;
                }
                QSet<int> pids;
                if (pmon.exitCode == 0) {
                    const QStringList pmonLines = pmon.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                    for (int i = 2; i < pmonLines.size(); ++i) {
                        const QStringList cols = pmonLines[i].simplified().split(QLatin1Char(' '));
                        bool okPid = false;
                        if (cols.size() >= 2) {
                            const int pid = cols[1].toInt(&okPid);
                            if (okPid && pid > 0) {
                                pids.insert(pid);
                            }
                        }
                    }
                }
                if (!pids.isEmpty()) {
                    QList<int> sortedPids = pids.values();
                    std::sort(sortedPids.begin(), sortedPids.end());
                    QStringList procList;
                    procList.reserve(sortedPids.size());
                    for (int pid : sortedPids) {
                        const QString comm = readTrimmedFile(QStringLiteral("/proc/%1/comm").arg(pid));
                        procList.append(QStringLiteral("%1(%2)").arg(comm.isEmpty() ? QStringLiteral("?") : comm).arg(pid));
                    }
                    ctx.info(QCoreApplication::translate("MaintenanceEngine", "Active processes on NVIDIA GPU: %1").arg(procList.join(QStringLiteral(", "))));
                } else if (verboseGpu) {
                    ctx.info(QCoreApplication::translate("MaintenanceEngine", "No active processes on NVIDIA GPU"));
                }
            } else {
                const QString err = q.stdErr.trimmed().isEmpty() ? q.stdOut.trimmed() : q.stdErr.trimmed();
                ctx.crit(QCoreApplication::translate("MaintenanceEngine", "nvidia-smi failed: %1").arg(err));
            }
        }
    }

    // Vulkan ICD & device verification (vulkaninfo --summary)
    if (!QStandardPaths::findExecutable(QStringLiteral("vulkaninfo")).isEmpty()) {
        if (nvidiaSuspendedInRtd3 && !verboseGpu) {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "Skipped vulkaninfo during routine Check to preserve dGPU RTD3 suspension (run GPU & Drivers mode to probe Vulkan)"));
        } else {
            const CmdResult vkRes = ctx.runCmd(QStringLiteral("vulkaninfo"), {QStringLiteral("--summary")}, false, 10000);
            if (vkRes.canceled) {
                return;
            }
            const MaintenanceEngine::VulkanSummaryInfo vk = MaintenanceEngine::parseVulkanInfoSummary(vkRes.stdOut);
            if (vk.valid && !vk.devices.isEmpty()) {
                int hwCount = 0;
                QStringList labels;
                for (const auto &d : vk.devices) {
                    if (!d.isSoftware) {
                        ++hwCount;
                    }
                    labels.append(d.driverInfo.isEmpty()
                                      ? d.name
                                      : QStringLiteral("%1 (%2)").arg(d.name, d.driverInfo));
                }
                const QString verPart = vk.instanceVersion.isEmpty() ? QString() : (QStringLiteral(" ") + vk.instanceVersion);
                if (hwCount == 0 && !detectedGpus.isEmpty()) {
                    ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Vulkan%1 fell back to software rendering (%2) — check Mesa/NVIDIA Vulkan ICD packages")
                                 .arg(verPart, labels.join(QStringLiteral(", "))));
                } else {
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Vulkan%1 active: %2")
                               .arg(verPart, labels.join(QStringLiteral(", "))));
                }
            } else if (verboseGpu && !detectedGpus.isEmpty()) {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "vulkaninfo --summary reported no usable Vulkan devices"));
            }
        }
    } else if (verboseGpu) {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Optional tip: install 'Vulkan-Tools' (vulkaninfo) to verify Vulkan ICD drivers"));
    }

    // VA-API hardware video decoding check (vainfo, with Wayland --display drm fallback)
    if (!QStandardPaths::findExecutable(QStringLiteral("vainfo")).isEmpty()) {
        CmdResult vaRes = ctx.runCmd(QStringLiteral("vainfo"), {}, false, 8000);
        if (vaRes.canceled) {
            return;
        }
        MaintenanceEngine::VaApiSummaryInfo va =
            MaintenanceEngine::parseVaInfoOutput(vaRes.stdOut + QLatin1Char('\n') + vaRes.stdErr);
        if (!va.valid || va.decodeProfileCount == 0) {
            const CmdResult vaDrm = ctx.runCmd(QStringLiteral("vainfo"), {QStringLiteral("--display"), QStringLiteral("drm")}, false, 8000);
            if (vaDrm.canceled) {
                return;
            }
            const MaintenanceEngine::VaApiSummaryInfo va2 =
                MaintenanceEngine::parseVaInfoOutput(vaDrm.stdOut + QLatin1Char('\n') + vaDrm.stdErr);
            if (va2.valid && va2.decodeProfileCount > va.decodeProfileCount) {
                va = va2;
            }
        }
        if (va.valid && va.decodeProfileCount > 0) {
            QStringList codecs;
            if (va.hasH264) codecs << QStringLiteral("H.264");
            if (va.hasHevc) codecs << QStringLiteral("HEVC");
            if (va.hasVp9) codecs << QStringLiteral("VP9");
            if (va.hasAv1) codecs << QStringLiteral("AV1");
            const QString codecPart = codecs.isEmpty()
                ? QCoreApplication::translate("MaintenanceEngine", "%1 decode profile(s)").arg(va.decodeProfileCount)
                : QCoreApplication::translate("MaintenanceEngine", "%1 profile(s): %2")
                      .arg(va.decodeProfileCount)
                      .arg(codecs.join(QStringLiteral(", ")));
            const QString drvPart = va.driverVersion.isEmpty()
                ? QString()
                : (va.driverVersion + QStringLiteral(" · "));
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "VA-API hardware video decode active (%1%2)")
                       .arg(drvPart, codecPart));
        } else if (verboseGpu && !detectedGpus.isEmpty()) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "VA-API failed to initialize hardware video decoding (check intel-media-driver / mesa-vaapi)"));
        }
    } else if (verboseGpu) {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Optional tip: install 'libva-utils' (vainfo) to verify hardware video decoding"));
    }

    // Audio & portal session daemons (cached single zero-subprocess /proc scan)
    const UserProcessSnapshot &userProcs = ctx.userProcesses();
    const bool hasPipewireBin = !QStandardPaths::findExecutable(QStringLiteral("pipewire")).isEmpty();
    const bool pwRunning = userProcs.hasComm(QStringLiteral("pipewire"));
    const bool paRunning = userProcs.hasComm(QStringLiteral("pulseaudio"));
    const bool wpRunning = userProcs.hasComm(QStringLiteral("wireplumber"));
    const bool oldMediaSession = userProcs.hasComm(QStringLiteral("pipewire-media-session"))
        || std::any_of(userProcs.cmdlines.cbegin(), userProcs.cmdlines.cend(), [](const QString &c) {
               return c.contains(QStringLiteral("pipewire-media-session"));
           });

    if (pwRunning && paRunning) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Both PipeWire and standalone PulseAudio are running concurrently — this can cause audio socket/D-Bus conflicts"));
    }
    if (wpRunning && oldMediaSession) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Deprecated pipewire-media-session is running alongside wireplumber — disable the stale session manager"));
    }

    if (hasPipewireBin) {
        if (pwRunning) {
            if (verboseGpu) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Session audio process active: %1").arg(QStringLiteral("pipewire")));
            }
        } else {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Session audio process not detected: %1").arg(QStringLiteral("pipewire")));
        }
        if (wpRunning) {
            if (verboseGpu) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Session audio process active: %1").arg(QStringLiteral("wireplumber")));
            }
        } else {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Session audio process not detected: %1").arg(QStringLiteral("wireplumber")));
        }
    } else if (!QStandardPaths::findExecutable(QStringLiteral("pulseaudio")).isEmpty()) {
        if (paRunning) {
            if (verboseGpu) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Session audio process active: pulseaudio"));
            }
        } else {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Session audio process not detected: pulseaudio"));
        }
    }

    // xdg-desktop-portal-kde (exceeds 15-char Linux comm limit; match via full cmdline)
    static const QRegularExpression portalCmdRe(QStringLiteral("(^|/)xdg-desktop-portal-kde(\\s|$)"));
    const bool portalRunning = std::any_of(
        userProcs.cmdlines.cbegin(),
        userProcs.cmdlines.cend(),
        [](const QString &c) { return portalCmdRe.match(c).hasMatch(); });
    if (portalRunning) {
        if (verboseGpu) {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Session process active: xdg-desktop-portal-kde"));
        }
    } else {
        const QString dbusSvc = QStringLiteral("/usr/share/dbus-1/services/org.freedesktop.impl.portal.desktop.kde.service");
        const QString portalBin = QStringLiteral("/usr/libexec/xdg-desktop-portal-kde");
        if (QFileInfo::exists(dbusSvc) && QFileInfo::exists(portalBin)) {
            const QString rawMsg = QStringLiteral("xdg-desktop-portal-kde not running yet (D-Bus on-demand activation intact)");
            if (const MaintenanceExclusion *excl =
                    ctx.db.findMatchingExclusion(ExclusionScope::Check, rawMsg)) {
                ctx.summary.excludedCheckCount++;
                ctx.summary.exclusionHits[excl->id] = ctx.summary.exclusionHits.value(excl->id, 0) + 1;
                ctx.summary.exclusionSamples.insert(excl->id, rawMsg);
                ctx.recordExcludedSample(excl->id, rawMsg);
                ctx.summary.suppressedFindings.append(
                    {ctx.currentSection, MaintenanceLevel::Info, rawMsg, rawMsg, ExclusionScope::Check, excl->id});
                ctx.log(MaintenanceLogLevel::Detail, QStringLiteral("[EXCL] %1").arg(rawMsg));
                if (ctx.opts.showExcluded) {
                    MaintenanceResultEntry e;
                    e.section = ctx.currentSection;
                    e.level = MaintenanceLevel::Excluded;
                    e.text = QCoreApplication::translate("MaintenanceEngine", "xdg-desktop-portal-kde idle (D-Bus on-demand activation intact)");
                    e.rawText = rawMsg;
                    e.exclusionScope = ExclusionScope::Check;
                    e.matchedExclusionId = excl->id;
                    if (ctx.cb.onEntry) {
                        ctx.cb.onEntry(e);
                    }
                }
                ctx.notifyProgress();
            } else {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "xdg-desktop-portal-kde idle (D-Bus service and binary intact)"));
            }
        } else if (QFileInfo::exists(QStringLiteral("/usr/bin/plasmashell"))) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "xdg-desktop-portal-kde not running and D-Bus service/binary missing"));
        }
    }
}

void checkStorageAndMemory(RunContext &ctx)
{
    ctx.section(QCoreApplication::translate("MaintenanceEngine", "Storage & Memory"));

    const QString mountsText = readTrimmedFile(QStringLiteral("/proc/mounts"));
    QHash<QString, QPair<QString, QString>> mountInfo;
    for (const QString &ln : mountsText.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList parts = ln.split(QLatin1Char(' '));
        if (parts.size() >= 4) {
            mountInfo.insert(parts[1], qMakePair(parts[2], parts[3]));
        }
    }

    QStringList mountsToInspect = {QStringLiteral("/")};
    if (mountInfo.contains(QStringLiteral("/boot"))) {
        mountsToInspect.append(QStringLiteral("/boot"));
    }
    if (mountInfo.contains(QStringLiteral("/boot/efi"))) {
        mountsToInspect.append(QStringLiteral("/boot/efi"));
    }
    if (mountInfo.contains(QStringLiteral("/home"))) {
        mountsToInspect.append(QStringLiteral("/home"));
    }

    for (const QString &mnt : mountsToInspect) {
        struct statvfs st {};
        if (::statvfs(QFile::encodeName(mnt).constData(), &st) != 0 || st.f_blocks == 0) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Could not inspect disk usage for %1").arg(mnt));
            continue;
        }
        const qint64 total = static_cast<qint64>(st.f_blocks) * static_cast<qint64>(st.f_frsize);
        const qint64 avail = static_cast<qint64>(st.f_bavail) * static_cast<qint64>(st.f_frsize);
        const qint64 used = qMax<qint64>(0, total - avail);
        const double pct = total > 0 ? (static_cast<double>(used) / static_cast<double>(total)) * 100.0 : 0.0;
        const QString msg = QCoreApplication::translate("MaintenanceEngine", "%1: %2 / %3 (%4% used, %5 free)")
                                .arg(mnt,
                                     MaintenanceEngine::formatBytes(used),
                                     MaintenanceEngine::formatBytes(total),
                                     QString::number(pct, 'f', 1),
                                     MaintenanceEngine::formatBytes(avail));
        if (pct >= 90.0) {
            ctx.crit(msg);
        } else if (pct >= 80.0) {
            ctx.warn(msg);
        } else {
            ctx.ok(msg);
        }

        // Critical check: detect accidental read-only remount on '/' or '/home'
        if ((mnt == QLatin1String("/") || mnt == QLatin1String("/home")) && mountInfo.contains(mnt)) {
            const QStringList optList = mountInfo.value(mnt).second.split(QLatin1Char(','));
            if (optList.contains(QStringLiteral("ro"))) {
                ctx.crit(QCoreApplication::translate("MaintenanceEngine", "Filesystem %1 is mounted read-only (ro) — check dmesg/disk health immediately").arg(mnt));
            }
        }

        // Inode usage check (skipped automatically on filesystems with dynamic/no inodes like Btrfs/FAT where f_files == 0)
        if (st.f_files > 0) {
            const qint64 inodesTotal = static_cast<qint64>(st.f_files);
            const qint64 inodesAvail = static_cast<qint64>(st.f_favail);
            const qint64 inodesUsed = qMax<qint64>(0, inodesTotal - inodesAvail);
            const double inodePct = (static_cast<double>(inodesUsed) / static_cast<double>(inodesTotal)) * 100.0;
            if (inodePct >= 95.0) {
                ctx.crit(QCoreApplication::translate("MaintenanceEngine", "%1 inode usage critical: %2% used (%3 free)")
                             .arg(mnt, QString::number(inodePct, 'f', 1))
                             .arg(inodesAvail));
            } else if (inodePct >= 85.0) {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "%1 inode usage high: %2% used (%3 free)")
                             .arg(mnt, QString::number(inodePct, 'f', 1))
                             .arg(inodesAvail));
            } else if (ctx.opts.verbose) {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "%1 inodes: %2% used (%3 free)")
                             .arg(mnt, QString::number(inodePct, 'f', 1))
                             .arg(inodesAvail));
            }
        }
    }

    // Root filesystem inspection (universal across Btrfs, ext4, XFS, F2FS, etc.)
    if (mountInfo.contains(QStringLiteral("/"))) {
        const QString fsType = mountInfo.value(QStringLiteral("/")).first;
        const QString opts = mountInfo.value(QStringLiteral("/")).second;
        if (fsType == QLatin1String("btrfs")) {
            const QStringList optList = opts.split(QLatin1Char(','));
            const bool hasCompress = std::any_of(optList.cbegin(), optList.cend(), [](const QString &o) {
                return o.startsWith(QStringLiteral("compress"));
            });
            const bool hasNoatime = optList.contains(QStringLiteral("noatime"));
            if (hasCompress && hasNoatime) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Root filesystem (btrfs) mounted with compression & noatime"));
            } else {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "Root filesystem (btrfs) mount options: %1").arg(opts));
            }
            if (!QStandardPaths::findExecutable(QStringLiteral("btrfs")).isEmpty()) {
                if (ctx.canUseSudo()) {
                    const CmdResult st = ctx.runCmd(QStringLiteral("btrfs"), {QStringLiteral("device"), QStringLiteral("stats"), QStringLiteral("/")}, true);
                    if (st.canceled) {
                        return;
                    }
                    QStringList badStats;
                    for (const QString &ln : st.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                        const QStringList parts = ln.simplified().split(QLatin1Char(' '));
                        bool okNum = false;
                        if (parts.size() >= 2 && parts.last().toLongLong(&okNum) > 0 && okNum) {
                            badStats.append(ln.trimmed());
                        }
                    }
                    if (!badStats.isEmpty()) {
                        ctx.crit(QCoreApplication::translate("MaintenanceEngine", "Btrfs device errors detected: %1").arg(badStats.join(QStringLiteral("; "))));
                    } else if (st.exitCode == 0) {
                        ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Btrfs device stats: 0 read/write/flush/corruption errors"));
                    }
                } else {
                    ctx.info(QCoreApplication::translate("MaintenanceEngine", "Enable sudo to inspect 'btrfs device stats /'"));
                }
            }
        } else {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Root filesystem: %1 (%2)").arg(fsType, opts));
        }
    }

    if (mountInfo.contains(QStringLiteral("/boot/efi"))) {
        const QString efiOpts = mountInfo.value(QStringLiteral("/boot/efi")).second;
        if ((efiOpts.contains(QStringLiteral("fmask=0077")) && efiOpts.contains(QStringLiteral("dmask=0077")))
            || efiOpts.contains(QStringLiteral("umask=0077"))) {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Secure mount permissions on /boot/efi (0077)"));
        } else {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "/boot/efi permissions are broader than 0077 (%1)").arg(efiOpts));
        }
    }

    // /etc/fstab validation against active /dev/disk/by-* symlinks & block devices
    if (QDir(QStringLiteral("/dev/disk")).exists()) {
        const QString fstabText = readTrimmedFile(QStringLiteral("/etc/fstab"));
        if (!fstabText.isEmpty()) {
            auto dirEntrySet = [](const QString &dirPath) {
                QSet<QString> set;
                const QDir d(dirPath);
                if (d.exists()) {
                    const QStringList names = d.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System);
                    for (const QString &n : names) {
                        set.insert(n);
                    }
                }
                return set;
            };
            const MaintenanceEngine::FstabValidationResult fstabRes =
                MaintenanceEngine::validateFstabContent(
                    fstabText,
                    dirEntrySet(QStringLiteral("/dev/disk/by-uuid")),
                    dirEntrySet(QStringLiteral("/dev/disk/by-partuuid")),
                    dirEntrySet(QStringLiteral("/dev/disk/by-label")),
                    dirEntrySet(QStringLiteral("/dev/disk/by-partlabel")),
                    [](const QString &p) { return QFileInfo::exists(p); });

            int warnOrCrit = 0;
            for (const MaintenanceEngine::FstabCheckIssue &iss : fstabRes.issues) {
                if (iss.severity == MaintenanceEngine::FstabCheckIssue::Crit) {
                    ++warnOrCrit;
                    ctx.crit(iss.message);
                } else if (iss.severity == MaintenanceEngine::FstabCheckIssue::Warn) {
                    ++warnOrCrit;
                    ctx.warn(iss.message);
                } else if (ctx.opts.verbose) {
                    ctx.info(iss.message);
                }
            }
            if (warnOrCrit == 0 && fstabRes.totalEntries > 0) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "/etc/fstab valid (%1 block mount(s) verified against /dev/disk)")
                           .arg(fstabRes.verifiedDeviceEntries));
            }
        }
    }

    // RAM & ZRAM / Swap
    const QString meminfo = readTrimmedFile(QStringLiteral("/proc/meminfo"));
    qint64 memTotalKb = 0, memAvailKb = 0, swapTotalKb = 0, swapFreeKb = 0;
    for (const QString &ln : meminfo.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList parts = ln.simplified().split(QLatin1Char(' '));
        if (parts.size() >= 2) {
            if (parts[0] == QLatin1String("MemTotal:")) {
                memTotalKb = parts[1].toLongLong();
            } else if (parts[0] == QLatin1String("MemAvailable:")) {
                memAvailKb = parts[1].toLongLong();
            } else if (parts[0] == QLatin1String("SwapTotal:")) {
                swapTotalKb = parts[1].toLongLong();
            } else if (parts[0] == QLatin1String("SwapFree:")) {
                swapFreeKb = parts[1].toLongLong();
            }
        }
    }
    if (memTotalKb > 0) {
        const qint64 usedBytes = qMax<qint64>(0, memTotalKb - memAvailKb) * 1024;
        const qint64 totalBytes = memTotalKb * 1024;
        ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Memory: %1 used / %2 total (%3 available)")
                   .arg(MaintenanceEngine::formatBytes(usedBytes),
                        MaintenanceEngine::formatBytes(totalBytes),
                        MaintenanceEngine::formatBytes(memAvailKb * 1024)));
    }

    bool zramReported = false;
    if (!QStandardPaths::findExecutable(QStringLiteral("zramctl")).isEmpty()) {
        const CmdResult zr = ctx.runCmd(
            QStringLiteral("zramctl"),
            {QStringLiteral("--noheadings"), QStringLiteral("--output"), QStringLiteral("NAME,DISKSIZE,DATA,COMPR,TOTAL,ALGORITHM")});
        const QStringList zlines = zr.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        if (zr.exitCode == 0 && !zlines.isEmpty()) {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "ZRAM active: %1").arg(zlines.first().simplified()));
            zramReported = true;
        }
    }
    if (!zramReported) {
        if (swapTotalKb > 0) {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Swap active: %1 used / %2 total")
                       .arg(MaintenanceEngine::formatBytes((swapTotalKb - swapFreeKb) * 1024),
                            MaintenanceEngine::formatBytes(swapTotalKb * 1024)));
        } else {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "No active swap or ZRAM device detected"));
        }
    }

    // Kernel Pressure Stall Information (PSI: /proc/pressure/{cpu,memory,io}) — zero subprocesses
    {
        const MaintenanceEngine::PsiMetric cpuPsi =
            MaintenanceEngine::parsePsiMetrics(readTrimmedFile(QStringLiteral("/proc/pressure/cpu")));
        const MaintenanceEngine::PsiMetric memPsi =
            MaintenanceEngine::parsePsiMetrics(readTrimmedFile(QStringLiteral("/proc/pressure/memory")));
        const MaintenanceEngine::PsiMetric ioPsi =
            MaintenanceEngine::parsePsiMetrics(readTrimmedFile(QStringLiteral("/proc/pressure/io")));

        if (cpuPsi.valid || memPsi.valid || ioPsi.valid) {
            bool psiIssue = false;
            if (memPsi.valid) {
                if (memPsi.hasFull && (memPsi.fullAvg60 >= 10.0 || memPsi.fullAvg300 >= 5.0)) {
                    psiIssue = true;
                    ctx.crit(QCoreApplication::translate("MaintenanceEngine", "High memory pressure stall (PSI): full avg60=%1%, avg300=%2% (active RAM thrashing)")
                                 .arg(QString::number(memPsi.fullAvg60, 'f', 1),
                                      QString::number(memPsi.fullAvg300, 'f', 1)));
                } else if (memPsi.someAvg60 >= 15.0 || (memPsi.hasFull && memPsi.fullAvg10 >= 10.0)) {
                    psiIssue = true;
                    ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Elevated memory pressure stall (PSI): some avg60=%1%, full avg10=%2%")
                                 .arg(QString::number(memPsi.someAvg60, 'f', 1),
                                      QString::number(memPsi.fullAvg10, 'f', 1)));
                }
            }
            if (ioPsi.valid && ioPsi.hasFull && (ioPsi.fullAvg60 >= 25.0 || ioPsi.fullAvg300 >= 15.0)) {
                psiIssue = true;
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Elevated storage I/O pressure stall (PSI): full avg60=%1%, avg300=%2%")
                             .arg(QString::number(ioPsi.fullAvg60, 'f', 1),
                                  QString::number(ioPsi.fullAvg300, 'f', 1)));
            }
            if (cpuPsi.valid && cpuPsi.someAvg60 >= 40.0 && cpuPsi.someAvg300 >= 25.0) {
                psiIssue = true;
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Sustained CPU pressure stall (PSI): some avg60=%1%, avg300=%2%")
                             .arg(QString::number(cpuPsi.someAvg60, 'f', 1),
                                  QString::number(cpuPsi.someAvg300, 'f', 1)));
            }

            if (!psiIssue) {
                QStringList parts;
                if (cpuPsi.valid) {
                    parts << QStringLiteral("CPU %1%").arg(QString::number(cpuPsi.someAvg60, 'f', 1));
                }
                if (memPsi.valid) {
                    parts << QStringLiteral("Memory %1% (full %2%)")
                                 .arg(QString::number(memPsi.someAvg60, 'f', 1),
                                      QString::number(memPsi.fullAvg60, 'f', 1));
                }
                if (ioPsi.valid) {
                    parts << QStringLiteral("I/O %1% (full %2%)")
                                 .arg(QString::number(ioPsi.someAvg60, 'f', 1),
                                      QString::number(ioPsi.fullAvg60, 'f', 1));
                }
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Pressure Stall (PSI, 60s avg): %1")
                           .arg(parts.join(QStringLiteral(" · "))));
            }
        }
    }

    // Deep NVMe / SATA SMART health diagnostics (smartctl -j -a, nvme smart-log -o json, + zero-dependency sysfs NVMe fallback)
    const bool hasSmartctl = !QStandardPaths::findExecutable(QStringLiteral("smartctl")).isEmpty();
    const bool hasNvmeCli = !QStandardPaths::findExecutable(QStringLiteral("nvme")).isEmpty();
    QSet<QString> reportedNvmeCtrls;
    int legacyPassedSmart = 0;

    if (ctx.canUseSudo() && (hasSmartctl || hasNvmeCli)) {
        QDir devDir(QStringLiteral("/dev"));
        QStringList disks;
        for (const QString &nvme : devDir.entryList({QStringLiteral("nvme[0-9]n[0-9]"), QStringLiteral("nvme[0-9][0-9]n[0-9]")}, QDir::System, QDir::Name)) {
            disks.append(QStringLiteral("/dev/") + nvme);
        }
        for (const QString &sd : devDir.entryList({QStringLiteral("sd[a-z]")}, QDir::System, QDir::Name)) {
            disks.append(QStringLiteral("/dev/") + sd);
        }

        static const QRegularExpression nvmeCtrlRe(QStringLiteral("^/dev/(nvme\\d+)n\\d+$"));
        for (const QString &disk : disks) {
            if (ctx.isCanceled()) {
                return;
            }
            const QRegularExpressionMatch nm = nvmeCtrlRe.match(disk);
            const bool isNvme = nm.hasMatch();
            const QString ctrlName = isNvme ? nm.captured(1) : QString();

            MaintenanceEngine::DiskSmartReport report;
            if (hasSmartctl) {
                const CmdResult sm = ctx.runCmd(QStringLiteral("smartctl"), {QStringLiteral("-j"), QStringLiteral("-a"), disk}, true, 15000);
                if (sm.canceled) {
                    return;
                }
                if (!sm.stdOut.trimmed().isEmpty()) {
                    report = MaintenanceEngine::parseSmartctlJson(sm.stdOut, disk);
                }
            }
            if (!report.valid && isNvme && hasNvmeCli) {
                const CmdResult nv = ctx.runCmd(QStringLiteral("nvme"), {QStringLiteral("smart-log"), disk, QStringLiteral("-o"), QStringLiteral("json")}, true, 15000);
                if (nv.canceled) {
                    return;
                }
                if (nv.exitCode == 0 && !nv.stdOut.trimmed().isEmpty()) {
                    report = MaintenanceEngine::parseNvmeSmartLogJson(nv.stdOut, disk);
                    if (report.model.isEmpty() && !ctrlName.isEmpty()) {
                        report.model = readTrimmedFile(QStringLiteral("/sys/class/nvme/%1/model").arg(ctrlName));
                    }
                }
            }

            if (report.valid) {
                if (isNvme && !ctrlName.isEmpty()) {
                    reportedNvmeCtrls.insert(ctrlName);
                }
                const QString label = report.model.isEmpty()
                    ? disk
                    : QStringLiteral("%1 (%2)").arg(disk, report.model);
                const QString proto = report.protocol.isEmpty()
                    ? (isNvme ? QStringLiteral("NVMe") : QStringLiteral("SMART"))
                    : report.protocol;

                bool hadCrit = false;
                if (report.hasSmartStatus && !report.passed) {
                    hadCrit = true;
                    ctx.crit(QCoreApplication::translate("MaintenanceEngine", "%1 health check FAILED on %2 — back up data immediately").arg(proto, label));
                }
                if (report.criticalWarning > 0) {
                    hadCrit = true;
                    ctx.crit(QCoreApplication::translate("MaintenanceEngine", "NVMe critical warning flag (0x%1) on %2 — inspect drive health immediately")
                                 .arg(QString::number(report.criticalWarning, 16), label));
                }
                if (report.mediaErrors > 0) {
                    hadCrit = true;
                    ctx.crit(QCoreApplication::translate("MaintenanceEngine", "NVMe media/integrity errors detected on %1 (%2 error(s))")
                                 .arg(label)
                                 .arg(report.mediaErrors));
                }
                if (report.availableSpare >= 0 && report.availableSpareThreshold >= 0
                    && report.availableSpare <= report.availableSpareThreshold) {
                    hadCrit = true;
                    ctx.crit(QCoreApplication::translate("MaintenanceEngine", "NVMe available spare critically low on %1 (%2% ≤ threshold %3%)")
                                 .arg(label)
                                 .arg(report.availableSpare)
                                 .arg(report.availableSpareThreshold));
                }
                if (report.percentageUsed >= 98) {
                    hadCrit = true;
                    ctx.crit(QCoreApplication::translate("MaintenanceEngine", "SSD/NVMe rated endurance reached on %1 (wear %2%)")
                                 .arg(label)
                                 .arg(report.percentageUsed));
                } else if (report.percentageUsed >= 85) {
                    ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Elevated SSD/NVMe wear on %1 (%2% used)")
                                 .arg(label)
                                 .arg(report.percentageUsed));
                }
                if (report.reallocatedSectors > 0 || report.uncorrectableSectors > 0) {
                    hadCrit = true;
                    ctx.crit(QCoreApplication::translate("MaintenanceEngine", "SMART bad sectors on %1 (reallocated=%2, uncorrectable=%3)")
                                 .arg(label)
                                 .arg(report.reallocatedSectors)
                                 .arg(report.uncorrectableSectors));
                }
                if (report.pendingSectors > 0) {
                    ctx.warn(QCoreApplication::translate("MaintenanceEngine", "SMART pending sectors on %1 (%2)")
                                 .arg(label)
                                 .arg(report.pendingSectors));
                }
                const int tempWarn = (proto.compare(QStringLiteral("NVMe"), Qt::CaseInsensitive) == 0) ? 70 : 55;
                if (report.temperatureC >= tempWarn) {
                    ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Elevated drive temperature on %1: %2°C")
                                 .arg(label)
                                 .arg(report.temperatureC));
                }

                if (!hadCrit) {
                    QStringList metrics;
                    if (report.hasSmartStatus) {
                        metrics << QStringLiteral("PASSED");
                    }
                    if (report.temperatureC >= 0) {
                        metrics << QStringLiteral("%1°C").arg(report.temperatureC);
                    }
                    if (report.percentageUsed >= 0) {
                        metrics << QCoreApplication::translate("MaintenanceEngine", "wear %1%").arg(report.percentageUsed);
                    }
                    if (report.availableSpare >= 0) {
                        metrics << QCoreApplication::translate("MaintenanceEngine", "spare %1%").arg(report.availableSpare);
                    }
                    if (report.powerOnHours >= 0) {
                        metrics << QStringLiteral("%1 h").arg(report.powerOnHours);
                    }
                    if (metrics.isEmpty()) {
                        metrics << QStringLiteral("OK");
                    }
                    ctx.ok(QStringLiteral("%1 %2: %3").arg(proto, label, metrics.join(QStringLiteral(" · "))));
                }
            } else if (hasSmartctl) {
                // Fallback for older smartctl builds or USB bridges that do not emit full JSON
                const CmdResult sm = ctx.runCmd(QStringLiteral("smartctl"), {QStringLiteral("-H"), disk}, true, 15000);
                if (sm.canceled) {
                    return;
                }
                if (sm.stdOut.contains(QStringLiteral("PASSED"), Qt::CaseInsensitive)
                    || sm.stdOut.contains(QStringLiteral("OK"), Qt::CaseInsensitive)) {
                    ++legacyPassedSmart;
                } else if (sm.stdOut.contains(QStringLiteral("FAILED"), Qt::CaseInsensitive)) {
                    ctx.crit(QCoreApplication::translate("MaintenanceEngine", "SMART health check FAILED on %1 — back up data immediately").arg(disk));
                }
            }
        }
        if (legacyPassedSmart > 0) {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "SMART disk health PASSED on %1 drive(s)").arg(legacyPassedSmart));
        }
    }

    // Zero-dependency sysfs NVMe controller state & temperature fallback (works without sudo or smartmontools)
    const QDir nvmeClassDir(QStringLiteral("/sys/class/nvme"));
    if (nvmeClassDir.exists()) {
        for (const QString &ctrl : nvmeClassDir.entryList({QStringLiteral("nvme*")}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            if (reportedNvmeCtrls.contains(ctrl)) {
                continue;
            }
            const QString ctrlPath = nvmeClassDir.filePath(ctrl);
            const QString model = readTrimmedFile(ctrlPath + QStringLiteral("/model"));
            const QString state = readTrimmedFile(ctrlPath + QStringLiteral("/state"));
            int tempC = -1;
            bool tempAlarm = false;
            const QDir ctrlDir(ctrlPath);
            for (const QString &hm : ctrlDir.entryList({QStringLiteral("hwmon*")}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
                const QString hmPath = ctrlDir.filePath(hm);
                bool okTemp = false;
                const int milliC = readTrimmedFile(hmPath + QStringLiteral("/temp1_input")).toInt(&okTemp);
                if (okTemp && milliC > 0 && milliC < 150000) {
                    tempC = milliC / 1000;
                }
                if (readTrimmedFile(hmPath + QStringLiteral("/temp1_alarm")) == QLatin1String("1")) {
                    tempAlarm = true;
                }
                if (tempC >= 0) {
                    break;
                }
            }

            const QString label = model.isEmpty() ? ctrl : QStringLiteral("%1 (%2)").arg(ctrl, model);
            if (!state.isEmpty() && state != QLatin1String("live")) {
                ctx.crit(QCoreApplication::translate("MaintenanceEngine", "NVMe controller %1 state is '%2' (expected 'live')").arg(label, state));
            } else {
                QStringList parts;
                if (!state.isEmpty()) {
                    parts << QCoreApplication::translate("MaintenanceEngine", "state %1").arg(state);
                }
                if (tempC >= 0) {
                    parts << QStringLiteral("%1°C").arg(tempC);
                }
                if (!parts.isEmpty()) {
                    ctx.ok(QStringLiteral("NVMe %1: %2").arg(label, parts.join(QStringLiteral(" · "))));
                }
            }
            if (tempAlarm || tempC >= 70) {
                if (tempC >= 0) {
                    ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Elevated NVMe temperature on %1: %2°C")
                                 .arg(label)
                                 .arg(tempC));
                } else {
                    ctx.warn(QCoreApplication::translate("MaintenanceEngine", "NVMe temperature alarm active on %1")
                                 .arg(label));
                }
            }
        }
    }

    if (!hasSmartctl && !hasNvmeCli) {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Optional tip: install 'smartmontools' or 'nvme-cli' for deep SMART/NVMe wear and spare-block diagnostics"));
    }
}

void checkTuningAndPlasma(RunContext &ctx)
{
    ctx.section(QCoreApplication::translate("MaintenanceEngine", "System Tuning & KDE Plasma 6"));

    const QString watchesStr = readTrimmedFile(QStringLiteral("/proc/sys/fs/inotify/max_user_watches"));
    const QString instStr = readTrimmedFile(QStringLiteral("/proc/sys/fs/inotify/max_user_instances"));
    bool okW = false, okI = false;
    const int watches = watchesStr.toInt(&okW);
    const int instances = instStr.toInt(&okI);
    if (okW && okI) {
        if (watches < 65536 || instances < 256) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Low inotify limits (watches=%1, instances=%2) — KDE file watchers may run out of descriptors")
                         .arg(watches)
                         .arg(instances));
        } else {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "inotify limits healthy (max_user_watches=%1, max_user_instances=%2)")
                       .arg(watches)
                       .arg(instances));
        }
    }

    const QString swappiness = readTrimmedFile(QStringLiteral("/proc/sys/vm/swappiness"));
    const QString cc = readTrimmedFile(QStringLiteral("/proc/sys/net/ipv4/tcp_congestion_control"));
    if (!swappiness.isEmpty() || !cc.isEmpty()) {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Kernel tuning: vm.swappiness=%1 · tcp_congestion_control=%2")
                     .arg(swappiness.isEmpty() ? QStringLiteral("?") : swappiness,
                          cc.isEmpty() ? QStringLiteral("?") : cc));
    }

    // UTF-8 locale & XDG_RUNTIME_DIR health (Void Handbook KDE/Wayland/PipeWire prerequisites)
    const QString langEnv = !qEnvironmentVariable("LC_ALL").isEmpty()
        ? qEnvironmentVariable("LC_ALL")
        : qEnvironmentVariable("LANG");
    if (!langEnv.isEmpty() && !langEnv.contains(QStringLiteral("UTF-8"), Qt::CaseInsensitive)
        && !langEnv.contains(QStringLiteral("utf8"), Qt::CaseInsensitive)) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Non-UTF-8 session locale detected (%1) — Qt6/KDE apps expect a UTF-8 locale").arg(langEnv));
    }

    const QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (runtimeDir.isEmpty()) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "XDG_RUNTIME_DIR is not set (required by Wayland, PipeWire, and KDE Plasma)"));
    } else {
        struct stat st {};
        if (::stat(QFile::encodeName(runtimeDir).constData(), &st) == 0) {
            const mode_t perms = st.st_mode & 0777;
            if (st.st_uid != ::getuid() || perms != 0700) {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "XDG_RUNTIME_DIR (%1) has unexpected ownership or permissions (mode 0%2, expected 0700)")
                             .arg(runtimeDir, QString::number(perms, 8)));
            }
        }
    }

    if (!QStandardPaths::findExecutable(QStringLiteral("flatpak")).isEmpty()) {
        const QString fpExports = QDir::homePath() + QStringLiteral("/.local/share/flatpak/exports/share/applications");
        if (QFileInfo(fpExports).isDir()) {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "User Flatpak desktop export directory present for kded6"));
        } else {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "User Flatpak export directory not created yet (%1)").arg(fpExports));
        }
    }

    const UserProcessSnapshot &userProcs = ctx.userProcesses();
    const QVector<int> plasmaPids = userProcs.pidsByComm.value(QStringLiteral("plasmashell"));
    if (!plasmaPids.isEmpty()) {
        const QString pid = QString::number(plasmaPids.first());
        const QFileInfo fd1(QStringLiteral("/proc/%1/fd/1").arg(pid));
        const QString target = fd1.isSymLink() ? fd1.symLinkTarget() : QString();
        if (target.startsWith(QStringLiteral("/dev/pts/"))) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "plasmashell (%1) is attached to a terminal PTY (%2) — closing that terminal can crash apps. Use Quick Update or refresh KDE Plasma.")
                         .arg(pid, target));
        } else {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "plasmashell (%1) running and cleanly detached from terminal PTY").arg(pid));
        }

        if (userProcs.hasComm(QStringLiteral("kded6"))) {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "kded6 background daemon running"));
        } else {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "kded6 daemon not detected in current KDE Plasma session"));
        }
    } else if (!qEnvironmentVariableIsEmpty("KDE_FULL_SESSION")) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "KDE session detected but plasmashell is not running"));
    }
}

void checkXbps(RunContext &ctx)
{
    ctx.section(QCoreApplication::translate("MaintenanceEngine", "XBPS Integrity & Package Cache"));

    if (ctx.canUseSudo()) {
        const CmdResult res = ctx.runCmd(QStringLiteral("xbps-pkgdb"), {QStringLiteral("-a")}, true, 90000);
        if (res.canceled) {
            return;
        }
        const QStringList combined = (res.stdOut + QLatin1Char('\n') + res.stdErr)
                                         .split(QLatin1Char('\n'), Qt::SkipEmptyParts);

        QStringList realIssues;
        QStringList excludedLines;
        QStringList excludedIds;
        QSet<QString> excludedPkgs;
        QHash<QString, int> xbpsHits;
        QHash<QString, QString> xbpsSamples;
        MaintenanceEngine::classifyXbpsPkgdbOutput(
            combined, ctx.db, &realIssues, &excludedLines, &excludedPkgs, &xbpsHits, &xbpsSamples, &excludedIds);

        for (auto it = xbpsHits.constBegin(); it != xbpsHits.constEnd(); ++it) {
            ctx.summary.exclusionHits[it.key()] = ctx.summary.exclusionHits.value(it.key(), 0) + it.value();
        }
        for (auto it = xbpsSamples.constBegin(); it != xbpsSamples.constEnd(); ++it) {
            if (!ctx.summary.exclusionSamples.contains(it.key())) {
                ctx.summary.exclusionSamples.insert(it.key(), it.value());
            }
        }
        for (int i = 0; i < excludedLines.size(); ++i) {
            const QString eid = (i < excludedIds.size() && !excludedIds[i].isEmpty())
                ? excludedIds[i]
                : QStringLiteral("xbps-excluded");
            ctx.recordExcludedSample(eid, excludedLines[i]);
            ctx.summary.suppressedFindings.append(
                {ctx.currentSection, MaintenanceLevel::Crit, excludedLines[i], excludedLines[i], ExclusionScope::Xbps, eid});
        }

        if (!realIssues.isEmpty()) {
            ctx.crit(QCoreApplication::translate("MaintenanceEngine", "xbps-pkgdb -a reported %1 issue(s):").arg(realIssues.size()));
            const int cap = qMin(realIssues.size(), 25);
            for (int i = 0; i < cap; ++i) {
                ctx.detail(realIssues[i], realIssues[i], ExclusionScope::Xbps, true);
            }
            if (realIssues.size() > cap) {
                ctx.detail(QCoreApplication::translate("MaintenanceEngine", "... and %1 more issue(s)").arg(realIssues.size() - cap),
                           QString(),
                           ExclusionScope::Xbps,
                           false);
            }
        } else {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "XBPS package database integrity clean"));
        }

        if (!excludedLines.isEmpty()) {
            const int suppressedCount = excludedPkgs.isEmpty() ? excludedLines.size() : excludedPkgs.size();
            ctx.summary.excludedXbpsCount += suppressedCount;
            const QString exclSummary = QCoreApplication::translate(
                                            "MaintenanceEngine",
                                            "Excluded %1 known xbps-pkgdb item(s) via local database (%2 line(s))")
                                            .arg(suppressedCount)
                                            .arg(excludedLines.size());
            ctx.log(MaintenanceLogLevel::Detail, QStringLiteral("[EXCL] ") + exclSummary);
            if (ctx.opts.showExcluded) {
                const bool es = QCoreApplication::instance()
                    && QCoreApplication::instance()->property("uiLanguage").toString() == QLatin1String("es_ES");
                QStringList ruleOrder;
                QHash<QString, QStringList> linesByRule;
                for (int i = 0; i < excludedLines.size(); ++i) {
                    const QString eid = (i < excludedIds.size() && !excludedIds[i].isEmpty())
                        ? excludedIds[i]
                        : QStringLiteral("xbps-excluded");
                    if (!linesByRule.contains(eid)) {
                        ruleOrder.append(eid);
                    }
                    linesByRule[eid].append(excludedLines[i]);
                }
                for (const QString &eid : ruleOrder) {
                    const QStringList &ruleLines = linesByRule.value(eid);
                    const MaintenanceExclusion *rule = ctx.db.findById(eid);
                    const QString ruleLbl = rule ? rule->displayLabel(es) : exclSummary;
                    if (ctx.cb.onEntry) {
                        MaintenanceResultEntry e;
                        e.section = ctx.currentSection;
                        e.level = MaintenanceLevel::Excluded;
                        e.text = QCoreApplication::translate("MaintenanceEngine", "%1 (%2 excluded):")
                                     .arg(ruleLbl)
                                     .arg(ruleLines.size());
                        e.rawText = ruleLbl;
                        e.exclusionScope = ExclusionScope::Xbps;
                        e.matchedExclusionId = eid;
                        e.excludable = false;
                        ctx.cb.onEntry(e);
                    }
                    for (const QString &ign : ruleLines) {
                        ctx.detail(ign, ign, ExclusionScope::Xbps, false, eid);
                    }
                }
            }
            ctx.notifyProgress();
        }
    } else {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "No-sudo mode: skipping 'xbps-pkgdb -a' integrity audit"));
    }

    const CmdResult orphRes = ctx.runCmd(QStringLiteral("xbps-query"), {QStringLiteral("-O")});
    if (orphRes.canceled) {
        return;
    }
    if (orphRes.exitCode != 0) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "xbps-query -O failed: %1")
                     .arg(orphRes.stdErr.trimmed().isEmpty() ? QString::number(orphRes.exitCode) : orphRes.stdErr.trimmed()));
    } else {
        QStringList orphans;
        for (const QString &ln : orphRes.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            const QString t = ln.trimmed();
            if (!t.isEmpty()) {
                orphans.append(t);
            }
        }
        if (!orphans.isEmpty()) {
            QStringList preview = orphans.mid(0, 8);
            QString suffix = (orphans.size() > 8) ? QStringLiteral("…") : QString();
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "%1 XBPS orphan package(s): %2%3")
                         .arg(orphans.size())
                         .arg(preview.join(QStringLiteral(", ")), suffix));
        } else {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "No XBPS orphan packages"));
        }
    }

    // Void Handbook check: unconfigured / broken-state packages (non-'ii' in xbps-query -l)
    const CmdResult &listRes = ctx.xbpsQueryList();
    if (!listRes.canceled && listRes.exitCode == 0) {
        const QStringList unconfigured = MaintenanceEngine::parseUnconfiguredXbpsPackages(listRes.stdOut);
        if (!unconfigured.isEmpty()) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "%1 unconfigured/incomplete XBPS package(s): %2 (run 'sudo xbps-reconfigure -a' or Clean mode)")
                         .arg(unconfigured.size())
                         .arg(unconfigured.mid(0, 8).join(QStringLiteral(", "))));
        } else {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "All installed XBPS packages properly configured (state ii)"));
        }
    }

    // Void Handbook check: held packages (xbps-query -H)
    const CmdResult holdRes = ctx.runCmd(QStringLiteral("xbps-query"), {QStringLiteral("-H")});
    if (!holdRes.canceled && holdRes.exitCode == 0) {
        QStringList held;
        for (const QString &ln : holdRes.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            const QString t = ln.trimmed();
            if (!t.isEmpty()) {
                held.append(t);
            }
        }
        if (!held.isEmpty()) {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "%1 XBPS package(s) on hold: %2")
                         .arg(held.size())
                         .arg(held.mid(0, 10).join(QStringLiteral(", "))));
        }
    }

    // Void Handbook check: pending /etc/*.new-* XBPS config merge files
    const CmdResult newCfgRes = ctx.runCmd(
        QStringLiteral("find"),
        {QStringLiteral("/etc"), QStringLiteral("-maxdepth"), QStringLiteral("4"),
         QStringLiteral("-type"), QStringLiteral("f"), QStringLiteral("-name"), QStringLiteral("*.new-*")},
        ctx.canUseSudo(),
        15000);
    if (!newCfgRes.canceled) {
        QStringList newCfgs;
        for (const QString &ln : newCfgRes.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            const QString t = ln.trimmed();
            if (!t.isEmpty()) {
                newCfgs.append(t);
            }
        }
        if (!newCfgs.isEmpty()) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "%1 pending XBPS *.new-* config file(s) in /etc need review/merge:")
                         .arg(newCfgs.size()));
            for (const QString &p : newCfgs.mid(0, 15)) {
                ctx.detail(p, p, ExclusionScope::Xbps, true);
            }
        } else {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "No pending *.new-* XBPS config merges in /etc"));
        }
    }

    // Void Handbook check: xbps-alternatives symlink integrity (no sudo required)
    if (!QStandardPaths::findExecutable(QStringLiteral("xbps-alternatives")).isEmpty()) {
        const CmdResult altRes = ctx.runCmd(QStringLiteral("xbps-alternatives"), {QStringLiteral("-l")}, false, 15000);
        if (altRes.canceled) {
            return;
        }
        if (altRes.exitCode == 0) {
            const QVector<MaintenanceEngine::XbpsAlternativeGroup> groups =
                MaintenanceEngine::parseXbpsAlternatives(altRes.stdOut);
            int verifiedLinks = 0;
            QStringList altIssues;
            for (const MaintenanceEngine::XbpsAlternativeGroup &grp : groups) {
                if (grp.currentProvider.isEmpty()) {
                    altIssues.append(QCoreApplication::translate("MaintenanceEngine", "group '%1': no active (current) provider selected")
                                         .arg(grp.groupName));
                    continue;
                }
                for (const MaintenanceEngine::XbpsAlternativeLink &lnk : grp.links) {
                    if (lnk.linkPath.isEmpty()) {
                        continue;
                    }
                    ++verifiedLinks;
                    struct stat lst {};
                    const bool entryPresent = (::lstat(QFile::encodeName(lnk.linkPath).constData(), &lst) == 0);
                    const bool targetReachable = QFileInfo::exists(lnk.linkPath);
                    if (!entryPresent) {
                        altIssues.append(QCoreApplication::translate("MaintenanceEngine", "group '%1' (%2): missing symlink %3 → %4")
                                             .arg(grp.groupName, grp.currentProvider, lnk.linkPath, lnk.targetPath));
                    } else if (!targetReachable) {
                        altIssues.append(QCoreApplication::translate("MaintenanceEngine", "group '%1' (%2): broken symlink %3 → %4")
                                             .arg(grp.groupName, grp.currentProvider, lnk.linkPath, lnk.targetPath));
                    }
                }
            }
            if (!altIssues.isEmpty()) {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "xbps-alternatives: %1 broken or desynced alternative(s) (fix with 'sudo xbps-alternatives -s <group>' or 'xbps-reconfigure -f <pkg>'):")
                             .arg(altIssues.size()));
                for (const QString &iss : altIssues.mid(0, 15)) {
                    ctx.detail(iss, iss, ExclusionScope::Xbps, true);
                }
            } else if (!groups.isEmpty()) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "XBPS alternatives intact (%1 active group(s), %2 symlink(s) verified)")
                           .arg(groups.size())
                           .arg(verifiedLinks));
            }
        }
    }

    // Void community (xtools) check: running processes holding deleted/upgraded libraries
    if (!QStandardPaths::findExecutable(QStringLiteral("xcheckrestart")).isEmpty()) {
        if (ctx.canUseSudo()) {
            const CmdResult xcr = ctx.runCmd(QStringLiteral("xcheckrestart"), {}, true, 30000);
            if (!xcr.canceled && xcr.exitCode == 0) {
                QStringList stale;
                for (const QString &ln : xcr.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                    const QString t = ln.trimmed();
                    if (!t.isEmpty()) {
                        stale.append(t);
                    }
                }
                if (!stale.isEmpty()) {
                    ctx.warn(QCoreApplication::translate("MaintenanceEngine", "xcheckrestart: %1 running process(es) still using outdated libraries (restart services or reboot):")
                                 .arg(stale.size()));
                    for (const QString &s : stale.mid(0, 15)) {
                        ctx.detail(s, s, ExclusionScope::Check, true);
                    }
                } else {
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "xcheckrestart: no running processes using outdated libraries"));
                }
            }
        } else {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "No-sudo mode: skipping 'xcheckrestart' stale-library check"));
        }
    } else {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Optional tip: install 'xtools' to enable 'xcheckrestart' stale-library detection"));
    }

    // Pending XBPS updates check (read-only dry-run; syncs repodata with sudo if online, falls back to cached repodata offline/no-sudo)
    if (!QStandardPaths::findExecutable(QStringLiteral("xbps-install")).isEmpty()) {
        bool usedCacheOnly = false;
        bool offlineFallback = false;
        CmdResult updRes;
        if (ctx.canUseSudo()) {
            updRes = ctx.runCmd(QStringLiteral("xbps-install"), {QStringLiteral("-Sun")}, true, 20000);
            if (updRes.canceled) {
                return;
            }
            const QString combined = updRes.stdOut + QLatin1Char('\n') + updRes.stdErr;
            const bool netErr = updRes.timedOut
                || (updRes.exitCode != 0
                    && (combined.contains(QStringLiteral("Failed to update"), Qt::CaseInsensitive)
                        || combined.contains(QStringLiteral("Temporary failure"), Qt::CaseInsensitive)
                        || combined.contains(QStringLiteral("Could not resolve"), Qt::CaseInsensitive)
                        || combined.contains(QStringLiteral("Transient resolver"), Qt::CaseInsensitive)
                        || combined.contains(QStringLiteral("Network is unreachable"), Qt::CaseInsensitive)
                        || combined.contains(QStringLiteral("Connection refused"), Qt::CaseInsensitive)));
            if (netErr) {
                offlineFallback = true;
                usedCacheOnly = true;
                updRes = ctx.runCmd(QStringLiteral("xbps-install"), {QStringLiteral("-un")}, false, 15000);
                if (updRes.canceled) {
                    return;
                }
            }
        } else {
            usedCacheOnly = true;
            updRes = ctx.runCmd(QStringLiteral("xbps-install"), {QStringLiteral("-un")}, false, 15000);
            if (updRes.canceled) {
                return;
            }
        }

        const QString combinedUpd = updRes.stdOut + QLatin1Char('\n') + updRes.stdErr;
        if (combinedUpd.contains(QStringLiteral("xbps-install -u xbps"))
            || combinedUpd.contains(QStringLiteral("must be updated"), Qt::CaseInsensitive)) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "XBPS package manager itself has a pending update (run Quick Update to update xbps and system packages)"));
        } else if (updRes.exitCode == 0) {
            const QVector<MaintenanceEngine::XbpsPendingUpdate> pending =
                MaintenanceEngine::parseXbpsPendingUpdates(updRes.stdOut);
            if (pending.isEmpty()) {
                if (offlineFallback) {
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "XBPS packages up to date (offline — checked local repodata cache)"));
                } else if (usedCacheOnly) {
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "XBPS packages up to date (local repodata cache; enable sudo to sync remote repos)"));
                } else {
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "XBPS packages up to date (0 pending updates)"));
                }
            } else {
                qint64 totalDl = 0;
                for (const auto &item : pending) {
                    totalDl += qMax<qint64>(0, item.downloadBytes);
                }
                const QString dlPart = totalDl > 0
                    ? QCoreApplication::translate("MaintenanceEngine", ", %1 download").arg(MaintenanceEngine::formatBytes(totalDl))
                    : QString();
                const QString cacheSuffix = usedCacheOnly
                    ? QCoreApplication::translate("MaintenanceEngine", " [cached repodata]")
                    : QString();
                const QString msg = QCoreApplication::translate("MaintenanceEngine", "%1 XBPS package update(s) available%2%3 (run Quick Update to install):")
                                        .arg(pending.size())
                                        .arg(dlPart, cacheSuffix);
                if (pending.size() >= 50) {
                    ctx.warn(msg);
                } else {
                    ctx.info(msg);
                }
                const int cap = qMin(pending.size(), 15);
                for (int i = 0; i < cap; ++i) {
                    const auto &it = pending[i];
                    ctx.detail(QStringLiteral("%1 (%2)").arg(it.pkgver, it.action));
                }
                if (pending.size() > cap) {
                    ctx.detail(QCoreApplication::translate("MaintenanceEngine", "... and %1 more package(s)")
                                   .arg(pending.size() - cap));
                }
            }
        }
    }

    const QString cacheXbps = QStringLiteral("/var/cache/xbps");
    if (QFileInfo(cacheXbps).isDir()) {
        const qint64 sz = MaintenanceEngine::directorySize(cacheXbps);
        const QString msg = QCoreApplication::translate("MaintenanceEngine", "XBPS cache (/var/cache/xbps): %1").arg(MaintenanceEngine::formatBytes(sz));
        if (sz > 1500LL * 1024LL * 1024LL) {
            ctx.warn(msg + QCoreApplication::translate("MaintenanceEngine", " (consider running Clean mode)"));
        } else {
            ctx.info(msg);
        }
    }
}

void checkFlatpak(RunContext &ctx)
{
    ctx.section(QCoreApplication::translate("MaintenanceEngine", "Flatpak Health & Overrides"));

    if (QStandardPaths::findExecutable(QStringLiteral("flatpak")).isEmpty()) {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Flatpak not installed"));
        return;
    }

    const QDir ovDir(QDir::homePath() + QStringLiteral("/.local/share/flatpak/overrides"));
    int dangerousOverrides = 0;
    if (ovDir.exists()) {
        for (const QString &fileName : ovDir.entryList(QDir::Files, QDir::Name)) {
            const QString txt = readTrimmedFile(ovDir.filePath(fileName));
            if (txt.contains(QStringLiteral("unset-environment=XDG_SESSION_TYPE"))) {
                ++dangerousOverrides;
                ctx.crit(QCoreApplication::translate("MaintenanceEngine", "Flatpak override '%1' sets 'unset-environment=XDG_SESSION_TYPE' (breaks native Wayland; reset with 'flatpak override --user --reset %1')")
                             .arg(fileName));
            }
        }
    }
    if (dangerousOverrides == 0) {
        ctx.ok(QCoreApplication::translate("MaintenanceEngine", "No conflicting Wayland/XDG_SESSION_TYPE Flatpak overrides detected"));
    }

    static const QRegularExpression numRowRe(QStringLiteral("^\\s*\\d+\\.\\s+\\S+"));
    for (const QString &scope : {QStringLiteral("--system"), QStringLiteral("--user")}) {
        const CmdResult unused = ctx.runCmd(
            QStringLiteral("flatpak"),
            {QStringLiteral("uninstall"), scope, QStringLiteral("--unused"), QStringLiteral("--assumeno")});
        if (unused.canceled) {
            return;
        }
        int count = 0;
        for (const QString &ln : unused.stdOut.split(QLatin1Char('\n'))) {
            if (numRowRe.match(ln).hasMatch()) {
                ++count;
            }
        }
        const QString scopeName = scope.mid(2);
        if (count > 0) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Flatpak (%1): %2 unused runtime(s)/extension(s) pending cleanup")
                         .arg(scopeName)
                         .arg(count));
        } else {
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Flatpak (%1): no unused runtimes").arg(scopeName));
        }

        // Check pending Flatpak updates (read-only; handles offline environments gracefully)
        const CmdResult upd = ctx.runCmd(
            QStringLiteral("flatpak"),
            {QStringLiteral("remote-ls"), scope, QStringLiteral("--updates"),
             QStringLiteral("--columns=application,branch")},
            false,
            12000);
        if (upd.canceled) {
            return;
        }
        const QString updErr = upd.stdErr.trimmed();
        if (upd.timedOut
            || (upd.exitCode != 0
                && (updErr.contains(QStringLiteral("Could not resolve"), Qt::CaseInsensitive)
                    || updErr.contains(QStringLiteral("Unable to load summary"), Qt::CaseInsensitive)
                    || updErr.contains(QStringLiteral("Network is unreachable"), Qt::CaseInsensitive)
                    || updErr.contains(QStringLiteral("Temporary failure"), Qt::CaseInsensitive)))) {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "Flatpak (%1): skipped remote update check (offline or remote unreachable)")
                         .arg(scopeName));
        } else if (upd.exitCode == 0) {
            const QStringList pendingFp = MaintenanceEngine::parseFlatpakPendingUpdates(upd.stdOut);
            if (!pendingFp.isEmpty()) {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "Flatpak (%1): %2 update(s) available (run Quick Update to install):")
                             .arg(scopeName)
                             .arg(pendingFp.size()));
                const int cap = qMin(pendingFp.size(), 15);
                for (int i = 0; i < cap; ++i) {
                    ctx.detail(pendingFp[i]);
                }
                if (pendingFp.size() > cap) {
                    ctx.detail(QCoreApplication::translate("MaintenanceEngine", "... and %1 more Flatpak update(s)")
                                   .arg(pendingFp.size() - cap));
                }
            } else {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Flatpak (%1): all apps and runtimes up to date").arg(scopeName));
            }
        }
    }
}

void checkLogs(RunContext &ctx, int maxItems, bool includeDmesg = true)
{
    ctx.section(includeDmesg
                    ? QCoreApplication::translate("MaintenanceEngine", "Smart Log Analysis (dmesg + socklog)")
                    : QCoreApplication::translate("MaintenanceEngine", "Post-Rotation Log Check (socklog)"));

    QHash<QString, QPair<QString, int>> realErrs;
    QStringList realErrOrder;
    QHash<QString, QPair<QString, int>> realWarns;
    QStringList realWarnOrder;
    int suppressedTotal = 0;
    QHash<QString, int> hitsById;
    QHash<QString, QString> samplesById;
    QVector<MaintenanceEngine::ExcludedLogItem> excludedItems;

    int sourcesRead = 0;
    bool dmesgUsedSudo = false;
    bool dmesgOk = false;

    if (includeDmesg) {
        CmdResult dmesgErr = ctx.canUseSudo()
            ? ctx.runCmd(QStringLiteral("dmesg"), {QStringLiteral("--level=emerg,alert,crit,err"), QStringLiteral("--color=never")}, true)
            : CmdResult();
        if (dmesgErr.canceled) {
            return;
        }
        if (ctx.canUseSudo() && dmesgErr.exitCode == 0) {
            dmesgUsedSudo = true;
            dmesgOk = true;
            sourcesRead++;
            MaintenanceEngine::analyzeLogBatch(
                QStringLiteral("dmesg"),
                dmesgErr.stdOut.split(QLatin1Char('\n')),
                QStringLiteral("err"),
                ctx.db,
                realErrs,
                realErrOrder,
                realWarns,
                realWarnOrder,
                suppressedTotal,
                hitsById,
                samplesById,
                &excludedItems);
        } else {
            const CmdResult dmesgPlain = ctx.runCmd(
                QStringLiteral("dmesg"),
                {QStringLiteral("--level=emerg,alert,crit,err"), QStringLiteral("--color=never")},
                false);
            if (dmesgPlain.canceled) {
                return;
            }
            if (dmesgPlain.exitCode == 0) {
                dmesgOk = true;
                sourcesRead++;
                MaintenanceEngine::analyzeLogBatch(
                    QStringLiteral("dmesg"),
                    dmesgPlain.stdOut.split(QLatin1Char('\n')),
                    QStringLiteral("err"),
                    ctx.db,
                    realErrs,
                    realErrOrder,
                    realWarns,
                    realWarnOrder,
                    suppressedTotal,
                    hitsById,
                    samplesById,
                    &excludedItems);
            } else {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "Could not read dmesg (requires sudo)"));
            }
        }

        if (dmesgOk) {
            const CmdResult dmesgWarn = ctx.runCmd(
                QStringLiteral("dmesg"),
                {QStringLiteral("--level=warn"), QStringLiteral("--color=never")},
                dmesgUsedSudo);
            if (dmesgWarn.canceled) {
                return;
            }
            if (dmesgWarn.exitCode == 0) {
                MaintenanceEngine::analyzeLogBatch(
                    QStringLiteral("dmesg"),
                    dmesgWarn.stdOut.split(QLatin1Char('\n')),
                    QStringLiteral("warn"),
                    ctx.db,
                    realErrs,
                    realErrOrder,
                    realWarns,
                    realWarnOrder,
                    suppressedTotal,
                    hitsById,
                    samplesById,
                    &excludedItems);
            }
        }
    }

    struct SocklogTarget {
        const char *source;
        const char *path;
        const char *forceLevel;
    };
    const SocklogTarget socklogs[] = {
        {"socklog/errors", "/var/log/socklog/errors/current", "err"},
        {"socklog/kernel", "/var/log/socklog/kernel/current", ""},
        {"socklog/daemon", "/var/log/socklog/daemon/current", ""},
        {"socklog/user", "/var/log/socklog/user/current", ""},
    };
    if (ctx.canUseSudo()) {
        for (const SocklogTarget &t : socklogs) {
            if (ctx.isCanceled()) {
                return;
            }
            const CmdResult tail = ctx.runCmd(
                QStringLiteral("tail"),
                {QStringLiteral("-n"), QStringLiteral("250"), QString::fromLatin1(t.path)},
                true);
            if (tail.canceled) {
                return;
            }
            if (tail.exitCode == 0) {
                sourcesRead++;
                QStringList filtered;
                const QString forceLvl = QString::fromLatin1(t.forceLevel);
                for (const QString &ln : tail.stdOut.split(QLatin1Char('\n'))) {
                    if (forceLvl.isEmpty()
                        && (ln.contains(QStringLiteral(".info:"))
                            || ln.contains(QStringLiteral(".notice:"))
                            || ln.contains(QStringLiteral(".debug:")))) {
                        if (!MaintenanceEngine::isErrorLogLine(ln)) {
                            continue;
                        }
                    }
                    filtered.append(ln);
                }
                MaintenanceEngine::analyzeLogBatch(
                    QString::fromLatin1(t.source),
                    filtered,
                    forceLvl,
                    ctx.db,
                    realErrs,
                    realErrOrder,
                    realWarns,
                    realWarnOrder,
                    suppressedTotal,
                    hitsById,
                    samplesById,
                    &excludedItems);
            }
        }
    } else {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "No-sudo mode: skipping /var/log/socklog/*/current"));
    }

    ctx.summary.excludedLogCount += suppressedTotal;
    for (auto it = hitsById.constBegin(); it != hitsById.constEnd(); ++it) {
        ctx.summary.exclusionHits[it.key()] = ctx.summary.exclusionHits.value(it.key(), 0) + it.value();
    }
    for (auto it = samplesById.constBegin(); it != samplesById.constEnd(); ++it) {
        if (!ctx.summary.exclusionSamples.contains(it.key())) {
            ctx.summary.exclusionSamples.insert(it.key(), it.value());
        }
    }
    for (const auto &item : excludedItems) {
        const QString mult = item.count > 1 ? QStringLiteral(" (x%1)").arg(item.count) : QString();
        const QString disp = QStringLiteral("[%1]%2 %3").arg(item.source, mult, item.normLine);
        ctx.recordExcludedSample(item.exclusionId, disp);
        ctx.summary.suppressedFindings.append(
            {ctx.currentSection, item.originalLevel, disp, item.normLine, ExclusionScope::Log, item.exclusionId, qMax(1, item.count)});
    }

    if (sourcesRead == 0) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "No log sources could be read (enable sudo to analyze dmesg and socklog)"));
        return;
    }

    if (!realErrOrder.isEmpty()) {
        ctx.crit(QCoreApplication::translate("MaintenanceEngine", "Found %1 distinct error type(s) in logs:").arg(realErrOrder.size()));
        const int cap = qMin(realErrOrder.size(), maxItems);
        for (int i = 0; i < cap; ++i) {
            const QString &msg = realErrOrder[i];
            const auto pair = realErrs.value(msg);
            const QString mult = pair.second > 1 ? QStringLiteral(" (x%1)").arg(pair.second) : QString();
            const QString display = QStringLiteral("[%1]%2 %3").arg(pair.first, mult, msg);
            ctx.detail(display, msg, ExclusionScope::Log, true);
        }
        if (realErrOrder.size() > maxItems) {
            ctx.detail(QCoreApplication::translate("MaintenanceEngine", "... and %1 more (run System logs mode to view up to 50)").arg(realErrOrder.size() - maxItems),
                       QString(),
                       ExclusionScope::Log,
                       false);
        }
    } else {
        ctx.ok(includeDmesg
                   ? QCoreApplication::translate("MaintenanceEngine", "No real critical errors found in dmesg or socklog")
                   : QCoreApplication::translate("MaintenanceEngine", "No real critical errors found in rotated socklog files"));
    }

    if (!realWarnOrder.isEmpty()) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Found %1 distinct warning type(s) in logs:").arg(realWarnOrder.size()));
        const int cap = qMin(realWarnOrder.size(), maxItems);
        for (int i = 0; i < cap; ++i) {
            const QString &msg = realWarnOrder[i];
            const auto pair = realWarns.value(msg);
            const QString mult = pair.second > 1 ? QStringLiteral(" (x%1)").arg(pair.second) : QString();
            const QString display = QStringLiteral("[%1]%2 %3").arg(pair.first, mult, msg);
            ctx.detail(display, msg, ExclusionScope::Log, true);
        }
        if (realWarnOrder.size() > maxItems) {
            ctx.detail(QCoreApplication::translate("MaintenanceEngine", "... and %1 more (run System logs mode to view up to 50)").arg(realWarnOrder.size() - maxItems),
                       QString(),
                       ExclusionScope::Log,
                       false);
        }
    } else {
        ctx.ok(includeDmesg
                   ? QCoreApplication::translate("MaintenanceEngine", "No relevant warnings found in logs")
                   : QCoreApplication::translate("MaintenanceEngine", "No relevant warnings found in rotated socklog files"));
    }

    if (suppressedTotal > 0) {
        const QString summaryLine = QCoreApplication::translate(
                                        "MaintenanceEngine",
                                        "Excluded %1 known log line(s) across %2 active exclusion rule(s)")
                                        .arg(suppressedTotal)
                                        .arg(hitsById.size());
        ctx.log(MaintenanceLogLevel::Info, summaryLine);
        if (ctx.opts.showExcluded) {
            std::sort(excludedItems.begin(), excludedItems.end(), [](const auto &a, const auto &b) {
                return a.count > b.count;
            });
            const bool es = QCoreApplication::instance()
                && QCoreApplication::instance()->property("uiLanguage").toString() == QLatin1String("es_ES");

            // Group suppressed items by exclusion rule so every rule renders as one
            // clean collapsible [EXCL] result containing all of its matched log lines.
            QHash<QString, QVector<MaintenanceEngine::ExcludedLogItem>> groupedByRule;
            QHash<QString, int> totalHitsPerRule;
            QStringList ruleOrder;
            for (const auto &item : excludedItems) {
                if (!groupedByRule.contains(item.exclusionId)) {
                    ruleOrder.append(item.exclusionId);
                }
                groupedByRule[item.exclusionId].append(item);
                totalHitsPerRule[item.exclusionId] = totalHitsPerRule.value(item.exclusionId, 0) + item.count;
            }
            std::sort(ruleOrder.begin(), ruleOrder.end(), [&](const QString &a, const QString &b) {
                return totalHitsPerRule.value(a) > totalHitsPerRule.value(b);
            });

            for (const QString &ruleId : ruleOrder) {
                const auto &ruleItems = groupedByRule.value(ruleId);
                const MaintenanceExclusion *rule = ctx.db.findById(ruleId);
                const QString ruleLbl = rule ? rule->displayLabel(es) : ruleId;
                const int ruleHits = totalHitsPerRule.value(ruleId, ruleItems.size());

                if (ctx.cb.onEntry) {
                    MaintenanceResultEntry e;
                    e.section = ctx.currentSection;
                    e.level = MaintenanceLevel::Excluded;
                    e.text = (ruleItems.size() > 1)
                        ? QCoreApplication::translate("MaintenanceEngine", "%1 (%2 excluded · %3 distinct):")
                              .arg(ruleLbl)
                              .arg(ruleHits)
                              .arg(ruleItems.size())
                        : QCoreApplication::translate("MaintenanceEngine", "%1 (%2 excluded):")
                              .arg(ruleLbl)
                              .arg(ruleHits);
                    e.rawText = ruleLbl;
                    e.exclusionScope = ExclusionScope::Log;
                    e.matchedExclusionId = ruleId;
                    e.excludable = false;
                    ctx.cb.onEntry(e);
                }

                const int cap = qMin(ruleItems.size(), maxItems);
                for (int i = 0; i < cap; ++i) {
                    const auto &item = ruleItems[i];
                    const QString mult = item.count > 1 ? QStringLiteral(" (x%1)").arg(item.count) : QString();
                    const QString display = QStringLiteral("[%1]%2 %3").arg(item.source, mult, item.normLine);
                    ctx.detail(display, item.normLine, ExclusionScope::Log, false, item.exclusionId);
                }
                if (ruleItems.size() > cap) {
                    ctx.detail(QCoreApplication::translate("MaintenanceEngine", "... and %1 more excluded log pattern(s)")
                                   .arg(ruleItems.size() - cap),
                               QString(),
                               ExclusionScope::Log,
                               false,
                               ruleId);
                }
            }
        }
        ctx.notifyProgress();
    }
}

// ---------------------------------------------------------------------------
// Safe & Deep Cleanup
// ---------------------------------------------------------------------------

struct CleanupChanges {
    bool kernelsPurged = false;
    bool xbpsReconfigured = false;
    bool xbpsOrphansRemoved = false;
    bool socklogRotated = false;
    bool flatpakRemoved = false;
    bool storageChanged = false;
};

bool rotateActiveSocklog(RunContext &ctx)
{
    const QString socklogLogSvc = QStringLiteral("/var/service/socklog-unix/log");
    if (!QFileInfo::exists(socklogLogSvc)) {
        ctx.info(QCoreApplication::translate(
            "MaintenanceEngine",
            "socklog-unix log service is not enabled in /var/service — skipping active socklog rotation"));
        return false;
    }
    if (QStandardPaths::findExecutable(QStringLiteral("sv")).isEmpty()) {
        ctx.warn(QCoreApplication::translate(
            "MaintenanceEngine",
            "sv command not found — skipping active socklog rotation"));
        return false;
    }
    if (!ctx.canUseSudo()) {
        ctx.info(QCoreApplication::translate(
            "MaintenanceEngine",
            "No-sudo mode: skipping active socklog rotation (requires sudo)"));
        return false;
    }
    if (!ctx.confirm(QCoreApplication::translate(
                         "MaintenanceEngine",
                         "Rotate active socklog logs ('current' → archived) via sudo sv alarm /var/service/socklog-unix/log?"),
                     true)) {
        return false;
    }
    if (ctx.opts.dryRun) {
        ctx.info(QCoreApplication::translate(
            "MaintenanceEngine",
            "[dry-run] Would rotate active socklog logs: sudo sv alarm /var/service/socklog-unix/log"));
        return false;
    }
    const CmdResult rotRes = ctx.runCmd(QStringLiteral("sv"), {QStringLiteral("alarm"), socklogLogSvc}, true, 15000);
    if (rotRes.canceled) {
        return false;
    }
    if (rotRes.exitCode == 0) {
        QThread::msleep(250);
        ctx.ok(QCoreApplication::translate(
            "MaintenanceEngine",
            "Active socklog logs rotated cleanly (fresh 'current' files started)"));
        return true;
    } else {
        const QString err = rotRes.stdErr.trimmed().isEmpty() ? rotRes.stdOut.trimmed() : rotRes.stdErr.trimmed();
        ctx.warn(QCoreApplication::translate(
                     "MaintenanceEngine",
                     "Failed to rotate active socklog logs: %1")
                     .arg(err.isEmpty() ? QString::number(rotRes.exitCode) : err));
        return false;
    }
}

CleanupChanges runCleanup(RunContext &ctx)
{
    CleanupChanges changes;
    const bool deep = ctx.opts.deep;
    const QString modeLbl = deep ? QCoreApplication::translate("MaintenanceEngine", "DEEP SAFE") : QCoreApplication::translate("MaintenanceEngine", "STANDARD SAFE");
    const QString dryLbl = ctx.opts.dryRun ? QStringLiteral(" [DRY-RUN]") : QString();
    ctx.section(QCoreApplication::translate("MaintenanceEngine", "Cleanup: %1%2").arg(modeLbl, dryLbl));

    ctx.summary.hasFreed = true;
    ctx.summary.dryRunFreed = ctx.opts.dryRun;

    bool kdeCachesTouched = false;
    bool fontconfigTouched = false;
    const QString verb = ctx.opts.dryRun ? QCoreApplication::translate("MaintenanceEngine", "would free") : QCoreApplication::translate("MaintenanceEngine", "freed");
    const std::atomic_bool *cancelPtr = ctx.cb.cancelFlag.get();

    // Refresh process & Flatpak snapshot lazily right before live-app cleanups so apps launched mid-run are respected.
    UserProcessSnapshot userProcs = ctx.refreshUserProcesses();
    QSet<QString> runningComms;
    auto syncRunningProcs = [&]() {
        userProcs = ctx.refreshUserProcesses();
        runningComms.clear();
        for (auto it = userProcs.pidsByComm.constBegin(); it != userProcs.pidsByComm.constEnd(); ++it) {
            runningComms.insert(it.key());
        }
    };
    syncRunningProcs();

    // 1. Privileged system cleanup (XBPS, orphans, vkpurge, rotated socklog)
    if (ctx.canUseSudo()) {
        const QString xbpsCache = QStringLiteral("/var/cache/xbps");
        const qint64 beforeXbps = MaintenanceEngine::directorySize(xbpsCache, cancelPtr);
        qint64 currentXbpsSize = beforeXbps;
        const QString flag = deep ? QStringLiteral("-OO") : QStringLiteral("-O");
        const QString desc = deep
            ? QCoreApplication::translate("MaintenanceEngine", "outdated & uninstalled XBPS cache packages (-OO)")
            : QCoreApplication::translate("MaintenanceEngine", "outdated XBPS cache packages (-O)");
        if (beforeXbps > 0) {
            if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Clean %1 (current size: %2)?")
                                .arg(desc, MaintenanceEngine::formatBytes(beforeXbps)),
                            true)) {
                if (ctx.opts.dryRun) {
                    ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would run: sudo xbps-remove %1y").arg(flag));
                } else {
                    const CmdResult res = ctx.runCmd(QStringLiteral("xbps-remove"), {flag + QStringLiteral("y")}, true, 120000);
                    if (res.canceled) {
                        return changes;
                    }
                    const qint64 afterXbps = MaintenanceEngine::directorySize(xbpsCache, cancelPtr);
                    currentXbpsSize = afterXbps;
                    const qint64 freed = qMax<qint64>(0, beforeXbps - afterXbps);
                    ctx.summary.freedBytes += freed;
                    if (freed > 0) {
                        changes.storageChanged = true;
                    }
                    if (res.exitCode == 0) {
                        ctx.ok(QCoreApplication::translate("MaintenanceEngine", "XBPS cache cleaned (%1): freed %2").arg(flag, MaintenanceEngine::formatBytes(freed)));
                    } else {
                        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "xbps-remove %1 finished with warning: %2").arg(flag, res.stdErr.trimmed()));
                    }
                }
            }
            if (deep && !ctx.isCanceled()) {
                const qint64 remXbps = currentXbpsSize;
                if (remXbps > 500LL * 1024LL * 1024LL) {
                    if (ctx.confirm(
                            QCoreApplication::translate("MaintenanceEngine", "%1 of installed packages remain in /var/cache/xbps. Clear *.xbps/*.sig archives (keeping *-repodata)?")
                                .arg(MaintenanceEngine::formatBytes(remXbps)),
                            false)) {
                        if (ctx.opts.dryRun) {
                            ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would remove /var/cache/xbps/*.xbps* (preserving *-repodata)"));
                        } else {
                            const CmdResult res = ctx.runCmd(
                                QStringLiteral("find"),
                                {xbpsCache, QStringLiteral("-maxdepth"), QStringLiteral("1"),
                                 QStringLiteral("-type"), QStringLiteral("f"),
                                 QStringLiteral("("), QStringLiteral("-name"), QStringLiteral("*.xbps"),
                                 QStringLiteral("-o"), QStringLiteral("-name"), QStringLiteral("*.xbps.sig*"),
                                 QStringLiteral(")"), QStringLiteral("-delete")},
                                true,
                                60000);
                            if (res.canceled) {
                                return changes;
                            }
                            const qint64 afterAll = MaintenanceEngine::directorySize(xbpsCache, cancelPtr);
                            const qint64 freed2 = qMax<qint64>(0, remXbps - afterAll);
                            ctx.summary.freedBytes += freed2;
                            if (freed2 > 0) {
                                changes.storageChanged = true;
                            }
                            if (res.exitCode == 0) {
                                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Cached .xbps archives purged (repodata kept): freed %1")
                                           .arg(MaintenanceEngine::formatBytes(freed2)));
                            } else {
                                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Failed to purge cached .xbps archives: %1")
                                             .arg(res.stdErr.trimmed()));
                            }
                        }
                    }
                }
            }
        }

        if (ctx.isCanceled()) {
            return changes;
        }

        // 1b. Pending unconfigured XBPS packages (xbps-reconfigure -a)
        const CmdResult &listRes = ctx.xbpsQueryList();
        if (!listRes.canceled && listRes.exitCode == 0) {
            const QStringList unconf = MaintenanceEngine::parseUnconfiguredXbpsPackages(listRes.stdOut);
            if (!unconf.isEmpty()) {
                if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Reconfigure %1 pending XBPS package(s) via 'xbps-reconfigure -a'?\nDetected: %2")
                                    .arg(unconf.size())
                                    .arg(unconf.mid(0, 10).join(QStringLiteral(", "))),
                                true)) {
                    if (ctx.opts.dryRun) {
                        ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would run: sudo xbps-reconfigure -a"));
                    } else {
                        const CmdResult rec = ctx.runCmd(QStringLiteral("xbps-reconfigure"), {QStringLiteral("-a")}, true, 180000);
                        ctx.invalidateXbpsListCache();
                        if (rec.canceled) {
                            return changes;
                        }
                        if (rec.exitCode == 0) {
                            changes.xbpsReconfigured = true;
                            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Reconfigured %1 pending XBPS package(s)").arg(unconf.size()));
                        } else {
                            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "xbps-reconfigure -a finished with warning: %1").arg(rec.stdErr.trimmed()));
                        }
                    }
                }
            }
        }

        if (ctx.isCanceled()) {
            return changes;
        }

        // 1c. XBPS orphans
        const CmdResult orphProbe = ctx.runCmd(QStringLiteral("xbps-query"), {QStringLiteral("-O")});
        if (orphProbe.canceled) {
            return changes;
        }
        if (orphProbe.exitCode != 0) {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Could not query XBPS orphan packages: %1")
                         .arg(orphProbe.stdErr.trimmed().isEmpty() ? QString::number(orphProbe.exitCode) : orphProbe.stdErr.trimmed()));
        } else {
            QStringList orphans;
            for (const QString &ln : orphProbe.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                const QString t = ln.trimmed();
                if (!t.isEmpty()) {
                    orphans.append(t);
                }
            }
            if (!orphans.isEmpty()) {
                const QString preview = orphans.mid(0, 12).join(QStringLiteral(", "))
                    + (orphans.size() > 12 ? QStringLiteral("…") : QString());
                if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Remove %1 XBPS orphan package(s) via 'xbps-remove -o'?\nDetected: %2")
                                    .arg(orphans.size())
                                    .arg(preview),
                                true)) {
                    if (ctx.opts.dryRun) {
                        ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would run: sudo xbps-remove -oy"));
                    } else {
                        const CmdResult res = ctx.runCmd(QStringLiteral("xbps-remove"), {QStringLiteral("-oy")}, true, 120000);
                        ctx.invalidateXbpsListCache();
                        if (res.canceled) {
                            return changes;
                        }
                        if (res.exitCode == 0) {
                            changes.xbpsOrphansRemoved = true;
                            changes.storageChanged = true;
                            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Removed %1 XBPS orphan package(s)").arg(orphans.size()));
                        } else {
                            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Failed to remove orphans: %1").arg(res.stdErr.trimmed()));
                        }
                    }
                }
            } else {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "XBPS: no orphan packages to remove"));
            }
        }

        if (ctx.isCanceled()) {
            return changes;
        }

        // 1c. Old kernels (vkpurge) — keep newest fallback kernel in standard Clean; purge all in Deep clean
        if (!QStandardPaths::findExecutable(QStringLiteral("vkpurge")).isEmpty()) {
            const CmdResult vk = ctx.runCmd(QStringLiteral("vkpurge"), {QStringLiteral("list")});
            if (vk.canceled) {
                return changes;
            }
            if (vk.exitCode != 0) {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "vkpurge list failed: %1")
                             .arg(vk.stdErr.trimmed().isEmpty() ? QString::number(vk.exitCode) : vk.stdErr.trimmed()));
            } else {
                QStringList oldK;
                for (const QString &ln : vk.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                    const QString t = ln.trimmed();
                    if (!t.isEmpty()) {
                        oldK.append(t);
                    }
                }
                if (!oldK.isEmpty()) {
                    const QStringList toPurge = MaintenanceEngine::selectOldKernelsToPurge(oldK, !deep);
                    if (toPurge.isEmpty()) {
                        ctx.ok(QCoreApplication::translate(
                                   "MaintenanceEngine",
                                   "vkpurge: keeping 1 fallback kernel (%1) for safety — enable Deep clean to purge all")
                                   .arg(oldK.first()));
                    } else if (deep) {
                        if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Purge all old kernel(s) (%1) with 'vkpurge rm all'?")
                                            .arg(toPurge.join(QStringLiteral(", "))),
                                        true)) {
                            if (ctx.opts.dryRun) {
                                ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would run: sudo vkpurge rm all (%1)")
                                             .arg(toPurge.join(QStringLiteral(", "))));
                            } else {
                                const CmdResult res = ctx.runCmd(QStringLiteral("vkpurge"), {QStringLiteral("rm"), QStringLiteral("all")}, true, 120000);
                                ctx.invalidateXbpsListCache();
                                if (res.canceled) {
                                    return changes;
                                }
                                if (res.exitCode == 0) {
                                    changes.kernelsPurged = true;
                                    changes.storageChanged = true;
                                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Purged old kernel(s): %1").arg(toPurge.join(QStringLiteral(", "))));
                                } else {
                                    ctx.warn(QCoreApplication::translate("MaintenanceEngine", "vkpurge failed: %1").arg(res.stdErr.trimmed()));
                                }
                            }
                        }
                    } else {
                        const QStringList sortedAll = MaintenanceEngine::selectOldKernelsToPurge(oldK, false);
                        const QString keptFallback = sortedAll.isEmpty() ? QString() : sortedAll.last();
                        if (ctx.confirm(QCoreApplication::translate(
                                            "MaintenanceEngine",
                                            "Purge %1 older kernel(s) (%2) with vkpurge (keeping newest fallback %3)?")
                                            .arg(toPurge.size())
                                            .arg(toPurge.join(QStringLiteral(", ")), keptFallback),
                                        true)) {
                            if (ctx.opts.dryRun) {
                                ctx.info(QCoreApplication::translate(
                                             "MaintenanceEngine",
                                             "[dry-run] Would run: sudo vkpurge rm %1 (keeping fallback %2)")
                                             .arg(toPurge.join(QLatin1Char(' ')), keptFallback));
                            } else {
                                QStringList purgedList;
                                for (const QString &kver : toPurge) {
                                    if (ctx.isCanceled()) {
                                        return changes;
                                    }
                                    const CmdResult res = ctx.runCmd(QStringLiteral("vkpurge"), {QStringLiteral("rm"), kver}, true, 120000);
                                    if (res.canceled) {
                                        return changes;
                                    }
                                    if (res.exitCode == 0) {
                                        purgedList.append(kver);
                                    } else {
                                        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "vkpurge rm %1 failed: %2")
                                                     .arg(kver, res.stdErr.trimmed()));
                                    }
                                }
                                if (!purgedList.isEmpty()) {
                                    ctx.invalidateXbpsListCache();
                                    changes.kernelsPurged = true;
                                    changes.storageChanged = true;
                                    ctx.ok(QCoreApplication::translate(
                                               "MaintenanceEngine",
                                               "Purged older kernel(s): %1 (kept fallback %2)")
                                               .arg(purgedList.join(QStringLiteral(", ")), keptFallback));
                                }
                            }
                        }
                    }
                } else {
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "vkpurge: no old kernels to purge"));
                }
            }
        }

        if (ctx.isCanceled()) {
            return changes;
        }

        // 1d. Deep clean: rotate active socklog ('current' -> archived) + clean rotated archives older than 14 days
        if (ctx.opts.deep) {
            if (rotateActiveSocklog(ctx)) {
                changes.socklogRotated = true;
            }
            if (ctx.isCanceled()) {
                return changes;
            }
        }

        const QString socklogRoot = QStringLiteral("/var/log/socklog");
        if (QFileInfo(socklogRoot).isDir()) {
            const CmdResult oldRot = ctx.runCmd(
                QStringLiteral("find"),
                {socklogRoot, QStringLiteral("-type"), QStringLiteral("f"),
                 QStringLiteral("-name"), QStringLiteral("@*"),
                 QStringLiteral("-mtime"), QStringLiteral("+14")},
                true);
            QStringList rotFiles;
            for (const QString &ln : oldRot.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                const QString t = ln.trimmed();
                if (!t.isEmpty()) {
                    rotFiles.append(t);
                }
            }
            if (!rotFiles.isEmpty()) {
                if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Remove %1 rotated socklog archive(s) older than 14 days ('current' untouched)?")
                                    .arg(rotFiles.size()),
                                true)) {
                    if (ctx.opts.dryRun) {
                        ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would remove %1 rotated log archive(s) in /var/log/socklog")
                                     .arg(rotFiles.size()));
                    } else {
                        const CmdResult rotDel = ctx.runCmd(
                            QStringLiteral("find"),
                            {socklogRoot, QStringLiteral("-type"), QStringLiteral("f"),
                             QStringLiteral("-name"), QStringLiteral("@*"),
                             QStringLiteral("-mtime"), QStringLiteral("+14"), QStringLiteral("-delete")},
                            true);
                        if (rotDel.canceled) {
                            return changes;
                        }
                        if (rotDel.exitCode == 0) {
                            changes.storageChanged = true;
                            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Cleaned %1 rotated socklog archive(s)").arg(rotFiles.size()));
                        } else {
                            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Failed to clean rotated socklog archives: %1")
                                         .arg(rotDel.stdErr.trimmed()));
                        }
                    }
                }
            }
        }

        // 1e. Extra rotated archives in /var/log outside socklog (>14 days; never touches active logs or wtmp/btmp/lastlog)
        if (!ctx.isCanceled() && QFileInfo(QStringLiteral("/var/log")).isDir()) {
            const CmdResult extraLogs = ctx.runCmd(
                QStringLiteral("find"),
                {QStringLiteral("/var/log"),
                 QStringLiteral("-maxdepth"), QStringLiteral("3"),
                 QStringLiteral("-path"), QStringLiteral("/var/log/socklog"), QStringLiteral("-prune"),
                 QStringLiteral("-o"),
                 QStringLiteral("-type"), QStringLiteral("f"),
                 QStringLiteral("("),
                 QStringLiteral("-name"), QStringLiteral("*.old"),
                 QStringLiteral("-o"), QStringLiteral("-name"), QStringLiteral("*.gz"),
                 QStringLiteral("-o"), QStringLiteral("-name"), QStringLiteral("*.bz2"),
                 QStringLiteral("-o"), QStringLiteral("-name"), QStringLiteral("*.xz"),
                 QStringLiteral("-o"), QStringLiteral("-name"), QStringLiteral("*.zst"),
                 QStringLiteral("-o"), QStringLiteral("-name"), QStringLiteral("*.[1-9]"),
                 QStringLiteral("-o"), QStringLiteral("-name"), QStringLiteral("*.[1-9][0-9]"),
                 QStringLiteral(")"),
                 QStringLiteral("!"), QStringLiteral("-name"), QStringLiteral("wtmp*"),
                 QStringLiteral("!"), QStringLiteral("-name"), QStringLiteral("btmp*"),
                 QStringLiteral("!"), QStringLiteral("-name"), QStringLiteral("lastlog*"),
                 QStringLiteral("!"), QStringLiteral("-name"), QStringLiteral("faillog*"),
                 QStringLiteral("-mtime"), QStringLiteral("+14"),
                 QStringLiteral("-printf"), QStringLiteral("%s\t%p\n")},
                true,
                20000);
            QStringList extraPaths;
            qint64 extraBytes = 0;
            for (const QString &ln : extraLogs.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                const int tab = ln.indexOf(QLatin1Char('\t'));
                if (tab > 0) {
                    const qint64 sz = ln.left(tab).trimmed().toLongLong();
                    QString p = ln.mid(tab + 1);
                    while (p.endsWith(QLatin1Char('\r')) || p.endsWith(QLatin1Char('\n'))) {
                        p.chop(1);
                    }
                    if (!p.isEmpty()) {
                        extraBytes += qMax<qint64>(0, sz);
                        extraPaths.append(p);
                    }
                }
            }
            if (!extraPaths.isEmpty()) {
                if (ctx.confirm(QCoreApplication::translate(
                                    "MaintenanceEngine",
                                    "Remove %1 rotated log archive(s) in /var/log older than 14 days (%2; active logs untouched)?")
                                    .arg(extraPaths.size())
                                    .arg(MaintenanceEngine::formatBytes(extraBytes)),
                                true)) {
                    if (ctx.opts.dryRun) {
                        ctx.summary.freedBytes += extraBytes;
                        ctx.info(QCoreApplication::translate(
                                     "MaintenanceEngine",
                                     "[dry-run] Would remove %1 rotated /var/log archive(s) (%2)")
                                     .arg(extraPaths.size())
                                     .arg(MaintenanceEngine::formatBytes(extraBytes)));
                    } else {
                        constexpr int kRmChunkSize = 200;
                        bool allOk = true;
                        QString lastErr;
                        for (int off = 0; off < extraPaths.size(); off += kRmChunkSize) {
                            QStringList rmArgs = {QStringLiteral("-f"), QStringLiteral("--")};
                            rmArgs.append(extraPaths.mid(off, kRmChunkSize));
                            const CmdResult delRes = ctx.runCmd(QStringLiteral("rm"), rmArgs, true, 30000);
                            if (delRes.canceled) {
                                return changes;
                            }
                            if (delRes.exitCode != 0) {
                                allOk = false;
                                lastErr = delRes.stdErr.trimmed();
                            }
                        }
                        if (allOk) {
                            ctx.summary.freedBytes += extraBytes;
                            changes.storageChanged = true;
                            ctx.ok(QCoreApplication::translate(
                                       "MaintenanceEngine",
                                       "Rotated /var/log archives: freed %1 (%2 file(s))")
                                       .arg(MaintenanceEngine::formatBytes(extraBytes))
                                       .arg(extraPaths.size()));
                        } else {
                            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Failed to remove rotated /var/log archives: %1")
                                         .arg(lastErr));
                        }
                    }
                }
            }
        }
    } else {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "No-sudo mode: skipping XBPS, vkpurge, and socklog cleanup"));
    }

    if (ctx.isCanceled()) {
        return changes;
    }

    // 2. Flatpak unused runtimes & safe caches
    const QString home = QDir::homePath();
    if (!QStandardPaths::findExecutable(QStringLiteral("flatpak")).isEmpty()) {
        static const QRegularExpression numRowRe(QStringLiteral("^\\s*\\d+\\.\\s+\\S+"));
        const QList<QPair<QString, bool>> scopes = {
            {QStringLiteral("--system"), true},
            {QStringLiteral("--user"), false},
        };
        for (const auto &sc : scopes) {
            if (ctx.isCanceled()) {
                return changes;
            }
            if (sc.second && !ctx.canUseSudo()) {
                continue;
            }
            const CmdResult probe = ctx.runCmd(
                QStringLiteral("flatpak"),
                {QStringLiteral("uninstall"), sc.first, QStringLiteral("--unused"), QStringLiteral("--assumeno")});
            int itemCount = 0;
            for (const QString &ln : probe.stdOut.split(QLatin1Char('\n'))) {
                if (numRowRe.match(ln).hasMatch()) {
                    ++itemCount;
                }
            }
            const QString scopeName = sc.first.mid(2);
            if (itemCount > 0) {
                if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Remove %1 unused Flatpak runtime(s) (%2)?").arg(itemCount).arg(scopeName), true)) {
                    if (ctx.opts.dryRun) {
                        ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would run: flatpak uninstall %1 --unused -y").arg(sc.first));
                    } else {
                        const CmdResult res = ctx.runCmd(
                            QStringLiteral("flatpak"),
                            {QStringLiteral("uninstall"), sc.first, QStringLiteral("--unused"), QStringLiteral("-y")},
                            sc.second,
                            180000);
                        if (res.canceled) {
                            return changes;
                        }
                        if (res.exitCode == 0) {
                            changes.flatpakRemoved = true;
                            changes.storageChanged = true;
                            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Flatpak (%1): removed %2 unused runtime(s)").arg(scopeName).arg(itemCount));
                        } else {
                            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Flatpak uninstall %1: %2").arg(sc.first, res.stdErr.trimmed()));
                        }
                    }
                }
            } else {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Flatpak (%1): no unused runtimes").arg(scopeName));
            }
        }

        const QString fpCache = home + QStringLiteral("/.cache/flatpak");
        if (QFileInfo(fpCache).isDir() && MaintenanceEngine::directorySize(fpCache, cancelPtr) > 1024 * 1024) {
            const auto [freed, cnt] = MaintenanceEngine::removePathContents(fpCache, 0, ctx.opts.dryRun, cancelPtr);
            if (freed > 0 || cnt > 0) {
                ctx.summary.freedBytes += freed;
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "~/.cache/flatpak: %1 %2 (%3 files)")
                           .arg(verb, MaintenanceEngine::formatBytes(freed))
                           .arg(cnt));
            }
        }

        if (deep) {
            syncRunningProcs();
            const QDir varApp(home + QStringLiteral("/.var/app"));
            if (varApp.exists()) {
                qint64 fpFreed = 0;
                int fpCnt = 0;
                int fpSkippedRunning = 0;
                const QSet<QString> &safeSubs = safeFlatpakCacheSubdirs();
                for (const QString &appDir : varApp.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
                    if (ctx.isCanceled()) {
                        return changes;
                    }
                    const QDir cacheRoot(varApp.filePath(appDir) + QStringLiteral("/cache"));
                    if (!cacheRoot.exists()) {
                        continue;
                    }
                    // Skip Flatpak apps that are currently running (checked via .flatpak/*/info + /proc cmdlines)
                    bool fpAppRunning = userProcs.runningFlatpakIds.contains(appDir);
                    if (!fpAppRunning) {
                        for (const QString &cmd : userProcs.cmdlines) {
                            if (cmd.contains(appDir, Qt::CaseInsensitive)) {
                                fpAppRunning = true;
                                break;
                            }
                        }
                    }
                    if (fpAppRunning) {
                        ++fpSkippedRunning;
                        continue;
                    }
                    for (const QString &sub : cacheRoot.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                        if (safeSubs.contains(sub) || sub.startsWith(QStringLiteral("qtshadercache"))) {
                            const auto [fb, fc] =
                                MaintenanceEngine::removePathContents(cacheRoot.filePath(sub), 0, ctx.opts.dryRun, cancelPtr);
                            fpFreed += fb;
                            fpCnt += fc;
                        }
                    }
                }
                if (fpFreed > 0) {
                    ctx.summary.freedBytes += fpFreed;
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Safe Flatpak app caches (~/.var/app/*/cache): %1 %2 (%3 files)")
                               .arg(verb, MaintenanceEngine::formatBytes(fpFreed))
                               .arg(fpCnt));
                }
                if (fpSkippedRunning > 0) {
                    ctx.info(QCoreApplication::translate("MaintenanceEngine", "Skipped Flatpak app cache cleanup for %1 currently running app(s)")
                                 .arg(fpSkippedRunning));
                }
            }

            // Optional Flatpak OSTree repo integrity check & orphan object prune (opt-in, default No)
            if (!ctx.isCanceled()) {
                const QString repairScopes = ctx.canUseSudo()
                    ? QCoreApplication::translate("MaintenanceEngine", "user & system")
                    : QCoreApplication::translate("MaintenanceEngine", "user");
                if (ctx.confirm(QCoreApplication::translate(
                                    "MaintenanceEngine",
                                    "Run 'flatpak repair' (%1) to verify OSTree integrity and prune orphaned objects?")
                                    .arg(repairScopes),
                                false)) {
                    for (const auto &sc : scopes) {
                        if (ctx.isCanceled()) {
                            return changes;
                        }
                        if (sc.second && !ctx.canUseSudo()) {
                            continue;
                        }
                        const QString scopeName = sc.first.mid(2);
                        if (ctx.opts.dryRun) {
                            ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would run: flatpak repair %1").arg(sc.first));
                        } else {
                            const CmdResult rep = ctx.runCmd(
                                QStringLiteral("flatpak"),
                                {QStringLiteral("repair"), sc.first},
                                sc.second,
                                180000);
                            if (rep.canceled) {
                                return changes;
                            }
                            if (rep.exitCode == 0) {
                                changes.flatpakRemoved = true;
                                changes.storageChanged = true;
                                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Flatpak (%1): OSTree repository verified and pruned").arg(scopeName));
                            } else {
                                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "flatpak repair %1 warning: %2")
                                             .arg(sc.first, rep.stdErr.trimmed().isEmpty() ? rep.stdOut.trimmed() : rep.stdErr.trimmed()));
                            }
                        }
                    }
                }
            }
        }
    }

    if (ctx.isCanceled()) {
        return changes;
    }

    // 3. Safe user caches (including KDE KIO residuals, fontconfig & crash reports)
    struct CacheTarget {
        QString label;
        QString path;
        int minAgeDays;
        bool isFontconfig = false;
    };
    QVector<CacheTarget> targets = {
        {deep ? QCoreApplication::translate("MaintenanceEngine", "All thumbnails") : QCoreApplication::translate("MaintenanceEngine", "Old thumbnails (>30d)"),
         home + QStringLiteral("/.cache/thumbnails"),
         deep ? 0 : 30},
        {QCoreApplication::translate("MaintenanceEngine", "Fish XBPS completion cache"), home + QStringLiteral("/.cache/fish/xbps-repo-pkgs"), 0},
        {QCoreApplication::translate("MaintenanceEngine", "AppStream cache"), home + QStringLiteral("/.cache/appstream"), deep ? 0 : 30},
        {deep ? QCoreApplication::translate("MaintenanceEngine", "KDE KIO temporary files") : QCoreApplication::translate("MaintenanceEngine", "Old KDE KIO temporary files (>7d)"),
         home + QStringLiteral("/.cache/kioexec/krun"),
         deep ? 0 : 7},
        {QCoreApplication::translate("MaintenanceEngine", "Fontconfig cache"), home + QStringLiteral("/.cache/fontconfig"), 0, true},
        {deep ? QCoreApplication::translate("MaintenanceEngine", "KDE DrKonqi crash reports") : QCoreApplication::translate("MaintenanceEngine", "Old KDE DrKonqi crash reports (>7d)"),
         home + QStringLiteral("/.local/share/drkonqi"),
         deep ? 0 : 7},
    };
    if (deep) {
        targets.append({QCoreApplication::translate("MaintenanceEngine", "Mesa shader cache"), home + QStringLiteral("/.cache/mesa_shader_cache"), 0});
        targets.append({QCoreApplication::translate("MaintenanceEngine", "Mesa shader cache DB"), home + QStringLiteral("/.cache/mesa_shader_cache_db"), 0});
        targets.append({QCoreApplication::translate("MaintenanceEngine", "NVIDIA shader cache"), home + QStringLiteral("/.cache/nvidia/GLCache"), 0});
        targets.append({QCoreApplication::translate("MaintenanceEngine", "KDE/Qt QML cache"), home + QStringLiteral("/.cache/qmlcache"), 0});
        targets.append({QCoreApplication::translate("MaintenanceEngine", "GStreamer registry cache"), home + QStringLiteral("/.cache/gstreamer-1.0"), 0});
        targets.append({QCoreApplication::translate("MaintenanceEngine", "KDE DrKonqi crash cache"), home + QStringLiteral("/.cache/drkonqi"), 0});
        const QDir cacheDir(home + QStringLiteral("/.cache"));
        for (const QString &qtSc : cacheDir.entryList({QStringLiteral("qtshadercache*")}, QDir::Dirs | QDir::NoDotAndDotDot)) {
            targets.append({QCoreApplication::translate("MaintenanceEngine", "Qt shader cache (%1)").arg(qtSc), cacheDir.filePath(qtSc), 0});
        }
    }

    for (const CacheTarget &t : targets) {
        if (ctx.isCanceled()) {
            return changes;
        }
        const QFileInfo fi(t.path);
        if (!fi.exists() || fi.isSymLink()) {
            continue;
        }
        if (fi.isFile()) {
            const qint64 sz = fi.size();
            if (ctx.opts.dryRun || QFile::remove(t.path)) {
                ctx.summary.freedBytes += sz;
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "%1: %2 %3").arg(t.label, verb, MaintenanceEngine::formatBytes(sz)));
            }
        } else if (fi.isDir()) {
            const auto [freed, cnt] = MaintenanceEngine::removePathContents(t.path, t.minAgeDays, ctx.opts.dryRun, cancelPtr);
            if (freed > 0 || cnt > 0) {
                ctx.summary.freedBytes += freed;
                if (t.isFontconfig) {
                    fontconfigTouched = true;
                }
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "%1: %2 %3 (%4 files)")
                           .arg(t.label, verb, MaintenanceEngine::formatBytes(freed))
                           .arg(cnt));
            }
        }
    }

    // 3b. Closed desktop app crash reports (>7d in Clean, all in Deep)
    syncRunningProcs();
    {
        struct CrashSpec {
            QString baseRel;
            QStringList comms;
            QStringList tokens;
        };
        const QVector<CrashSpec> crashSpecs = {
            {QStringLiteral("/.config/google-chrome/Crash Reports"), {QStringLiteral("chrome")}, {QStringLiteral("google-chrome"), QStringLiteral("chrome")}},
            {QStringLiteral("/.config/chromium/Crash Reports"), {QStringLiteral("chromium")}, {QStringLiteral("chromium")}},
            {QStringLiteral("/.config/discord/Crash Reports"), {QStringLiteral("Discord"), QStringLiteral("discord")}, {QStringLiteral("discord")}},
            {QStringLiteral("/.config/vesktop/Crash Reports"), {QStringLiteral("vesktop")}, {QStringLiteral("vesktop")}},
            {QStringLiteral("/.config/Code/Crash Reports"), {QStringLiteral("code")}, {QStringLiteral("code"), QStringLiteral("vscode")}},
            {QStringLiteral("/.config/Code - OSS/Crash Reports"), {QStringLiteral("code-oss")}, {QStringLiteral("code-oss")}},
            {QStringLiteral("/.config/obsidian/Crash Reports"), {QStringLiteral("obsidian")}, {QStringLiteral("obsidian")}},
            {QStringLiteral("/.config/Slack/Crash Reports"), {QStringLiteral("slack")}, {QStringLiteral("slack")}},
            {QStringLiteral("/.config/Element/Crash Reports"), {QStringLiteral("element-desktop")}, {QStringLiteral("element-desktop")}},
        };
        qint64 crashFreed = 0;
        int crashCnt = 0;
        const int crashAge = deep ? 0 : 7;
        for (const CrashSpec &cs : crashSpecs) {
            if (isAppProcessRunning(runningComms, userProcs.cmdlines, cs.comms, cs.tokens)) {
                continue;
            }
            for (const QString &sub : {QStringLiteral("completed"), QStringLiteral("pending")}) {
                const QString p = home + cs.baseRel + QLatin1Char('/') + sub;
                const QFileInfo fi(p);
                if (!fi.isDir() || fi.isSymLink()) {
                    continue;
                }
                const auto [fb, fc] = MaintenanceEngine::removePathContents(p, crashAge, ctx.opts.dryRun);
                crashFreed += fb;
                crashCnt += fc;
            }
        }
        if (crashFreed > 0 || crashCnt > 0) {
            ctx.summary.freedBytes += crashFreed;
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Closed app crash reports: %1 %2 (%3 files)")
                       .arg(verb, MaintenanceEngine::formatBytes(crashFreed))
                       .arg(crashCnt));
        }
    }

    // 3c. Safe browser & Electron HTTP/GPU caches (ONLY when the app is NOT running; never touches cookies/sessions)
    if (!ctx.isCanceled()) {
        syncRunningProcs();
        QStringList skippedRunningApps;
        const QVector<MaintenanceEngine::SafeAppCacheTarget> appCaches =
            MaintenanceEngine::collectSafeDesktopAppCaches(home, runningComms, userProcs.cmdlines, &skippedRunningApps);
        if (!skippedRunningApps.isEmpty()) {
            ctx.info(QCoreApplication::translate(
                         "MaintenanceEngine",
                         "Skipped browser/Electron caches for running app(s): %1 (close them to clean)")
                         .arg(skippedRunningApps.join(QStringLiteral(", "))));
        }
        if (!appCaches.isEmpty()) {
            qint64 appCacheTotal = 0;
            QStringList appPreviewParts;
            for (const auto &t : appCaches) {
                appCacheTotal += t.totalBytes;
                appPreviewParts << QStringLiteral("%1 (%2)").arg(t.appName, MaintenanceEngine::formatBytes(t.totalBytes));
            }
            QString preview = appPreviewParts.mid(0, 5).join(QStringLiteral(", "));
            if (appPreviewParts.size() > 5) {
                preview += QCoreApplication::translate("MaintenanceEngine", ", +%1 more").arg(appPreviewParts.size() - 5);
            }
            if (ctx.confirm(QCoreApplication::translate(
                                "MaintenanceEngine",
                                "Clean safe caches for closed browsers & desktop apps (%1 total: %2)?\n(Cookies, logins, history, and sessions are never touched)")
                                .arg(MaintenanceEngine::formatBytes(appCacheTotal), preview),
                            true)) {
                qint64 freedTotal = 0;
                int filesTotal = 0;
                QStringList cleanedDetails;
                for (const auto &t : appCaches) {
                    if (ctx.isCanceled()) {
                        return changes;
                    }
                    qint64 appFreed = 0;
                    int appFiles = 0;
                    for (const QString &d : t.cacheDirs) {
                        const auto [fb, fc] = MaintenanceEngine::removePathContents(d, 0, ctx.opts.dryRun);
                        appFreed += fb;
                        appFiles += fc;
                    }
                    freedTotal += appFreed;
                    filesTotal += appFiles;
                    if (appFreed > 0 || appFiles > 0) {
                        cleanedDetails.append(QStringLiteral("%1: %2 (%3 files)")
                                                  .arg(t.appName, MaintenanceEngine::formatBytes(appFreed))
                                                  .arg(appFiles));
                    }
                }
                if (freedTotal > 0 || filesTotal > 0) {
                    ctx.summary.freedBytes += freedTotal;
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Browser & Electron safe caches: %1 %2 (%3 files)")
                               .arg(verb, MaintenanceEngine::formatBytes(freedTotal))
                               .arg(filesTotal));
                    for (const QString &d : cleanedDetails) {
                        ctx.detail(d);
                    }
                }
            } else {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "Kept browser & Electron caches (%1)")
                             .arg(MaintenanceEngine::formatBytes(appCacheTotal)));
            }
        }
    }

    // 4. KDE icon & Plasma 6 theme/SVG caches in deep mode
    if (deep) {
        QStringList kdeCacheFiles = {
            home + QStringLiteral("/.cache/icon-cache.kcache"),
            home + QStringLiteral("/.local/share/icons/hicolor/icon-theme.cache"),
        };
        const QDir cacheDir(home + QStringLiteral("/.cache"));
        for (const QString &plasmaCache : cacheDir.entryList(
                 {QStringLiteral("plasma_theme_*.kcache"),
                  QStringLiteral("plasma-svgelements-*"),
                  QStringLiteral("ksvg-elements-*")},
                 QDir::Files | QDir::NoDotAndDotDot)) {
            kdeCacheFiles.append(cacheDir.filePath(plasmaCache));
        }
        for (const QString &iconCache : kdeCacheFiles) {
            const QFileInfo fi(iconCache);
            if (fi.isFile() && !fi.isSymLink()) {
                const qint64 sz = fi.size();
                if (ctx.opts.dryRun || QFile::remove(iconCache)) {
                    ctx.summary.freedBytes += sz;
                    kdeCachesTouched = true;
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "KDE Plasma cache (%1): %2 %3")
                               .arg(fi.fileName(), verb, MaintenanceEngine::formatBytes(sz)));
                }
            }
        }
    }

    // 5. Stale user temp files in /tmp (>3 days)
    {
        const uid_t myUid = ::getuid();
        const qint64 cutoffSecs = QDateTime::currentSecsSinceEpoch() - (3LL * 86400LL);
        qint64 tmpFreed = 0;
        int tmpCnt = 0;
        const QStringList skipPrefixes = {
            QStringLiteral("ssh-"), QStringLiteral("dbus-"), QStringLiteral("plasma"),
            QStringLiteral("xauth"), QStringLiteral("wayland"), QStringLiteral("pulse"),
            QStringLiteral("pipewire"),
        };
        QDir tmpDir(QStringLiteral("/tmp"));
        for (const QString &name : tmpDir.entryList(QDir::Files | QDir::Hidden | QDir::System)) {
            bool skip = false;
            for (const QString &pref : skipPrefixes) {
                if (name.startsWith(pref)) {
                    skip = true;
                    break;
                }
            }
            if (skip) {
                continue;
            }
            const QString fp = tmpDir.filePath(name);
            struct stat st {};
            if (::lstat(QFile::encodeName(fp).constData(), &st) != 0) {
                continue;
            }
            if (st.st_uid != myUid || !S_ISREG(st.st_mode)) {
                continue;
            }
            if (st.st_mtime < cutoffSecs) {
                if (ctx.opts.dryRun || QFile::remove(fp)) {
                    tmpFreed += st.st_size;
                    tmpCnt++;
                }
            }
        }
        if (tmpCnt > 0) {
            ctx.summary.freedBytes += tmpFreed;
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Stale user temp files in /tmp: %1 %2 (%3 files)")
                       .arg(verb, MaintenanceEngine::formatBytes(tmpFreed))
                       .arg(tmpCnt));
        }

        // 5b. Stale user temp files in /var/tmp (>7 days) & orphaned /var/tmp/flatpak-cache-* (>3 days when flatpak is idle)
        const qint64 varTmpCutoff = QDateTime::currentSecsSinceEpoch() - (7LL * 86400LL);
        const qint64 fpCacheCutoff = QDateTime::currentSecsSinceEpoch() - (3LL * 86400LL);
        const bool flatpakRunning = isAppProcessRunning(
            runningComms, userProcs.cmdlines, {QStringLiteral("flatpak")}, {QStringLiteral("flatpak")});
        static const QRegularExpression fpCacheNameRe(QStringLiteral("^flatpak-cache-[A-Za-z0-9._-]+$"));

        qint64 varTmpFreed = 0;
        int varTmpCnt = 0;
        QStringList rootFpCaches;
        qint64 rootFpBytes = 0;
        QDir varTmpDir(QStringLiteral("/var/tmp"));
        if (varTmpDir.exists()) {
            for (const QString &name : varTmpDir.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)) {
                const QString fp = varTmpDir.filePath(name);
                struct stat st {};
                if (::lstat(QFile::encodeName(fp).constData(), &st) != 0) {
                    continue;
                }
                if (fpCacheNameRe.match(name).hasMatch() && S_ISDIR(st.st_mode)) {
                    if (!flatpakRunning && st.st_mtime < fpCacheCutoff) {
                        if (st.st_uid == myUid) {
                            const auto [fb, fc] = MaintenanceEngine::removePathContents(fp, 0, ctx.opts.dryRun, cancelPtr);
                            if (!ctx.opts.dryRun) {
                                QDir().rmdir(fp);
                            }
                            varTmpFreed += fb;
                            varTmpCnt += qMax(1, fc);
                        } else if (st.st_uid == 0 && ctx.canUseSudo()) {
                            rootFpCaches.append(fp);
                            rootFpBytes += MaintenanceEngine::directorySize(fp, cancelPtr);
                        }
                    }
                    continue;
                }
                if (name.startsWith(QStringLiteral("systemd-private-"))) {
                    continue;
                }
                bool skip = false;
                for (const QString &pref : skipPrefixes) {
                    if (name.startsWith(pref)) {
                        skip = true;
                        break;
                    }
                }
                if (skip) {
                    continue;
                }
                if (st.st_uid == myUid && S_ISREG(st.st_mode) && st.st_mtime < varTmpCutoff) {
                    if (ctx.opts.dryRun || QFile::remove(fp)) {
                        varTmpFreed += st.st_size;
                        varTmpCnt++;
                    }
                }
            }
        }
        if (varTmpCnt > 0) {
            ctx.summary.freedBytes += varTmpFreed;
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Stale user temp files in /var/tmp: %1 %2 (%3 item(s))")
                       .arg(verb, MaintenanceEngine::formatBytes(varTmpFreed))
                       .arg(varTmpCnt));
        }
        if (!rootFpCaches.isEmpty() && !ctx.isCanceled()) {
            if (ctx.confirm(QCoreApplication::translate(
                                "MaintenanceEngine",
                                "Remove %1 orphaned Flatpak cache folder(s) in /var/tmp older than 3 days (%2)?")
                                .arg(rootFpCaches.size())
                                .arg(MaintenanceEngine::formatBytes(rootFpBytes)),
                            true)) {
                if (ctx.opts.dryRun) {
                    ctx.summary.freedBytes += rootFpBytes;
                    ctx.info(QCoreApplication::translate(
                                 "MaintenanceEngine",
                                 "[dry-run] Would remove %1 orphaned /var/tmp/flatpak-cache-* folder(s) (%2)")
                                 .arg(rootFpCaches.size())
                                 .arg(MaintenanceEngine::formatBytes(rootFpBytes)));
                } else {
                    QStringList rmArgs = {QStringLiteral("-rf"), QStringLiteral("--")};
                    rmArgs.append(rootFpCaches);
                    const CmdResult res = ctx.runCmd(QStringLiteral("rm"), rmArgs, true, 30000);
                    if (res.canceled) {
                        return changes;
                    }
                    if (res.exitCode == 0) {
                        ctx.summary.freedBytes += rootFpBytes;
                        changes.storageChanged = true;
                        ctx.ok(QCoreApplication::translate(
                                   "MaintenanceEngine",
                                   "Orphaned /var/tmp/flatpak-cache-* folders: freed %1 (%2 folder(s))")
                                   .arg(MaintenanceEngine::formatBytes(rootFpBytes))
                                   .arg(rootFpCaches.size()));
                    } else {
                        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Failed to clean /var/tmp/flatpak-cache-*: %1")
                                     .arg(res.stdErr.trimmed()));
                    }
                }
            }
        }
    }

    if (ctx.isCanceled()) {
        return changes;
    }

    // 6. User Trash (with confirmation)
    const QString trashFiles = home + QStringLiteral("/.local/share/Trash/files");
    const QString trashInfo = home + QStringLiteral("/.local/share/Trash/info");
    const qint64 trashSz = MaintenanceEngine::directorySize(trashFiles, cancelPtr);
    if (trashSz > 0) {
        if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Empty user Trash (%1)?").arg(MaintenanceEngine::formatBytes(trashSz)), deep)) {
            const auto [f1, c1] = MaintenanceEngine::removePathContents(trashFiles, 0, ctx.opts.dryRun, cancelPtr);
            if (ctx.opts.dryRun || QDir(trashFiles).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty()) {
                MaintenanceEngine::removePathContents(trashInfo, 0, ctx.opts.dryRun, cancelPtr);
            }
            ctx.summary.freedBytes += f1;
            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "User Trash emptied: %1 %2 (%3 items)")
                       .arg(verb, MaintenanceEngine::formatBytes(f1))
                       .arg(c1));
        }
    }

    if (ctx.isCanceled()) {
        return changes;
    }

    // 7. Shell & terminal command histories in deep mode (opt-in confirmation, default No)
    if (deep) {
        const QStringList userHistCandidates = {
            home + QStringLiteral("/.local/share/fish/fish_history"),
            home + QStringLiteral("/.bash_history"),
            home + QStringLiteral("/.local/state/bash/history"),
            home + QStringLiteral("/.zsh_history"),
            home + QStringLiteral("/.local/state/zsh/history"),
            home + QStringLiteral("/.histfile"),
            home + QStringLiteral("/.sh_history"),
            home + QStringLiteral("/.python_history"),
            home + QStringLiteral("/.local/state/python_history"),
            home + QStringLiteral("/.lesshst"),
            home + QStringLiteral("/.sqlite_history"),
            home + QStringLiteral("/.node_repl_history"),
            home + QStringLiteral("/.gdb_history"),
        };
        QVector<QPair<QString, qint64>> foundUserHist;
        for (const QString &hp : userHistCandidates) {
            const QFileInfo fi(hp);
            if (fi.isFile() && !fi.isSymLink() && fi.size() > 0) {
                foundUserHist.append(qMakePair(hp, fi.size()));
            }
        }

        QVector<QPair<QString, qint64>> foundRootHist;
        if (ctx.canUseSudo()) {
            const QStringList rootHistCandidates = {
                QStringLiteral("/root/.bash_history"),
                QStringLiteral("/root/.local/share/fish/fish_history"),
                QStringLiteral("/root/.zsh_history"),
                QStringLiteral("/root/.sh_history"),
                QStringLiteral("/root/.python_history"),
                QStringLiteral("/root/.lesshst"),
            };
            QStringList shArgs = {
                QStringLiteral("-c"),
                QStringLiteral("for f in \"$@\"; do [ ! -L \"$f\" ] && [ -f \"$f\" ] && [ -s \"$f\" ] && printf \"%s\\t%s\\n\" \"$(stat -c %s \"$f\" 2>/dev/null || echo 0)\" \"$f\"; done"),
                QStringLiteral("_"),
            };
            shArgs.append(rootHistCandidates);
            const CmdResult probe = ctx.runCmd(QStringLiteral("sh"), shArgs, true, 15000);
            if (probe.exitCode == 0) {
                for (const QString &ln : probe.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                    const int tab = ln.indexOf(QLatin1Char('\t'));
                    if (tab > 0) {
                        const qint64 sz = ln.left(tab).trimmed().toLongLong();
                        const QString rp = ln.mid(tab + 1).trimmed();
                        if (sz > 0 && !rp.isEmpty()) {
                            foundRootHist.append(qMakePair(rp, sz));
                        }
                    }
                }
            }
        }

        const int totalFiles = foundUserHist.size() + foundRootHist.size();
        qint64 totalBytes = 0;
        QStringList names;
        for (const auto &p : foundUserHist) {
            totalBytes += p.second;
            names.append(QFileInfo(p.first).fileName());
        }
        for (const auto &p : foundRootHist) {
            totalBytes += p.second;
            names.append(QStringLiteral("root:") + QFileInfo(p.first).fileName());
        }
        if (totalFiles > 0) {
            QString preview = names.mid(0, 4).join(QStringLiteral(", "));
            if (names.size() > 4) {
                preview += QCoreApplication::translate("MaintenanceEngine", ", +%1 more").arg(names.size() - 4);
            }
            if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Clear all shell & terminal command histories (%1 file(s), %2: %3)?")
                                .arg(totalFiles)
                                .arg(MaintenanceEngine::formatBytes(totalBytes), preview),
                            false)) {
                int clearedCnt = 0;
                qint64 clearedBytes = 0;
                QStringList clearedDetails;
                for (const auto &p : foundUserHist) {
                    if (ctx.opts.dryRun) {
                        clearedCnt++;
                        clearedBytes += p.second;
                        clearedDetails.append(QStringLiteral("%1 (%2)").arg(p.first, MaintenanceEngine::formatBytes(p.second)));
                    } else {
                        if (QFileInfo(p.first).fileName() == QLatin1String("fish_history")
                            && !QStandardPaths::findExecutable(QStringLiteral("fish")).isEmpty()) {
                            ctx.runCmd(QStringLiteral("fish"), {QStringLiteral("-c"), QStringLiteral("history clear")}, false, 15000);
                        }
                        QFile f(p.first);
                        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                            f.close();
                            clearedCnt++;
                            clearedBytes += p.second;
                            clearedDetails.append(QStringLiteral("%1 (%2)").arg(p.first, MaintenanceEngine::formatBytes(p.second)));
                        } else {
                            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Could not clear %1: %2").arg(p.first, f.errorString()));
                        }
                    }
                }
                for (const auto &p : foundRootHist) {
                    if (ctx.opts.dryRun) {
                        clearedCnt++;
                        clearedBytes += p.second;
                        clearedDetails.append(QStringLiteral("%1 (%2)").arg(p.first, MaintenanceEngine::formatBytes(p.second)));
                    } else {
                        const CmdResult trRes = ctx.runCmd(QStringLiteral("truncate"), {QStringLiteral("-s"), QStringLiteral("0"), p.first}, true, 15000);
                        if (trRes.exitCode == 0) {
                            clearedCnt++;
                            clearedBytes += p.second;
                            clearedDetails.append(QStringLiteral("%1 (%2)").arg(p.first, MaintenanceEngine::formatBytes(p.second)));
                        } else {
                            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Could not clear %1: %2").arg(p.first, trRes.stdErr.trimmed()));
                        }
                    }
                }
                if (clearedCnt > 0) {
                    ctx.summary.freedBytes += clearedBytes;
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Shell & terminal command histories: %1 %2 (%3 file(s))")
                               .arg(verb, MaintenanceEngine::formatBytes(clearedBytes))
                               .arg(clearedCnt));
                    for (const QString &d : clearedDetails) {
                        ctx.detail(d);
                    }
                }
            } else {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "Kept shell & terminal command histories"));
            }
        } else {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "Shell & terminal command histories already empty"));
        }
    }

    if (ctx.isCanceled()) {
        return changes;
    }

    // 7b. Opt-in Developer & Container Caches in deep mode (explicit confirmation, default No)
    if (deep) {
        struct DevCacheCandidate {
            QString name;
            QString path;
            qint64 bytes = 0;
        };
        const QVector<QPair<QString, QString>> devCacheSpecs = {
            {QStringLiteral("pip"), home + QStringLiteral("/.cache/pip")},
            {QStringLiteral("uv"), home + QStringLiteral("/.cache/uv")},
            {QStringLiteral("npm"), home + QStringLiteral("/.npm/_cacache")},
            {QStringLiteral("yarn"), home + QStringLiteral("/.cache/yarn")},
            {QStringLiteral("pnpm"), home + QStringLiteral("/.cache/pnpm")},
            {QStringLiteral("bun"), home + QStringLiteral("/.bun/install/cache")},
            {QStringLiteral("deno"), home + QStringLiteral("/.cache/deno")},
            {QStringLiteral("cargo-cache"), home + QStringLiteral("/.cargo/registry/cache")},
            {QStringLiteral("cargo-src"), home + QStringLiteral("/.cargo/registry/src")},
            {QStringLiteral("go-build"), home + QStringLiteral("/.cache/go-build")},
            {QStringLiteral("gradle"), home + QStringLiteral("/.gradle/caches")},
            {QStringLiteral("zig"), home + QStringLiteral("/.cache/zig")},
            {QStringLiteral("ccache"), home + QStringLiteral("/.cache/ccache")},
            {QStringLiteral("sccache"), home + QStringLiteral("/.cache/sccache")},
            {QStringLiteral("electron"), home + QStringLiteral("/.cache/electron")},
            {QStringLiteral("composer"), home + QStringLiteral("/.cache/composer")},
            {QStringLiteral("gem-bundler"), home + QStringLiteral("/.bundle/cache")},
        };
        QVector<DevCacheCandidate> foundDevCaches;
        qint64 devTotalBytes = 0;
        for (const auto &spec : devCacheSpecs) {
            if (ctx.isCanceled()) {
                return changes;
            }
            const QFileInfo fi(spec.second);
            if (!fi.isDir() || fi.isSymLink()) {
                continue;
            }
            const qint64 sz = MaintenanceEngine::directorySize(spec.second);
            if (sz >= 1024LL * 1024LL) {
                foundDevCaches.append({spec.first, spec.second, sz});
                devTotalBytes += sz;
            }
        }

        if (!foundDevCaches.isEmpty()) {
            QStringList previewParts;
            for (const auto &c : foundDevCaches) {
                previewParts << QStringLiteral("%1 (%2)").arg(c.name, MaintenanceEngine::formatBytes(c.bytes));
            }
            QString preview = previewParts.mid(0, 5).join(QStringLiteral(", "));
            if (previewParts.size() > 5) {
                preview += QCoreApplication::translate("MaintenanceEngine", ", +%1 more").arg(previewParts.size() - 5);
            }
            if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Clear developer build & package caches (%1 total: %2)?")
                                .arg(MaintenanceEngine::formatBytes(devTotalBytes), preview),
                            false)) {
                qint64 devFreed = 0;
                int devFiles = 0;
                QStringList cleanedDetails;
                for (const auto &c : foundDevCaches) {
                    if (ctx.isCanceled()) {
                        return changes;
                    }
                    const auto [fb, fc] = MaintenanceEngine::removePathContents(c.path, 0, ctx.opts.dryRun);
                    devFreed += fb;
                    devFiles += fc;
                    if (fb > 0 || fc > 0) {
                        cleanedDetails.append(QStringLiteral("%1: %2 (%3 files)")
                                                  .arg(c.name, MaintenanceEngine::formatBytes(fb))
                                                  .arg(fc));
                    }
                }
                if (devFreed > 0 || devFiles > 0) {
                    ctx.summary.freedBytes += devFreed;
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Developer caches: %1 %2 (%3 files)")
                               .arg(verb, MaintenanceEngine::formatBytes(devFreed))
                               .arg(devFiles));
                    for (const QString &d : cleanedDetails) {
                        ctx.detail(d);
                    }
                }
            } else {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "Kept developer build & package caches (%1)").arg(MaintenanceEngine::formatBytes(devTotalBytes)));
            }
        }

        // Optional container build/image cache prune (podman / docker, preserving named volumes)
        const QStringList containerTools = {QStringLiteral("podman"), QStringLiteral("docker")};
        for (const QString &tool : containerTools) {
            if (ctx.isCanceled()) {
                return changes;
            }
            if (QStandardPaths::findExecutable(tool).isEmpty()) {
                continue;
            }
            if (tool == QLatin1String("docker") && !QFileInfo::exists(QStringLiteral("/var/run/docker.sock"))) {
                continue;
            }
            const bool useSudoForTool = (tool == QLatin1String("docker")) && ctx.canUseSudo()
                && !QFileInfo(QStringLiteral("/var/run/docker.sock")).isWritable();
            const CmdResult dfRes = ctx.runCmd(tool, {QStringLiteral("system"), QStringLiteral("df")}, useSudoForTool, 6000);
            if (dfRes.canceled || dfRes.exitCode != 0 || dfRes.stdOut.trimmed().isEmpty()) {
                continue;
            }
            // Detect whether any non-zero reclaimable space exists (ignore rows that are purely "0B")
            static const QRegularExpression nonZeroReclaimRe(QStringLiteral("[1-9][\\d.]*\\s*(?:kB|KB|KiB|MB|MiB|GB|GiB|TB|TiB|B)\\s*\\("));
            if (!nonZeroReclaimRe.match(dfRes.stdOut).hasMatch()) {
                continue;
            }
            if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Prune unused %1 containers, dangling images & build cache (volumes preserved)?").arg(tool), false)) {
                if (ctx.opts.dryRun) {
                    ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would run: %1 system prune -f").arg(tool));
                } else {
                    const CmdResult prRes = ctx.runCmd(tool, {QStringLiteral("system"), QStringLiteral("prune"), QStringLiteral("-f")}, useSudoForTool, 120000);
                    if (prRes.canceled) {
                        return changes;
                    }
                    if (prRes.exitCode == 0) {
                        changes.storageChanged = true;
                        QString tail;
                        for (const QString &ln : prRes.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                            if (ln.contains(QStringLiteral("reclaimed"), Qt::CaseInsensitive)) {
                                tail = ln.trimmed();
                            }
                        }
                        ctx.ok(tail.isEmpty()
                                   ? QCoreApplication::translate("MaintenanceEngine", "%1 unused cache pruned cleanly").arg(tool)
                                   : QStringLiteral("%1: %2").arg(tool, tail));
                    } else {
                        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "%1 system prune failed: %2").arg(tool, prRes.stdErr.trimmed()));
                    }
                }
            } else {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "Kept %1 container cache").arg(tool));
            }
        }

        // 7c. Opt-in Steam / Proton / Vulkan Gaming Caches (NEVER touches compatdata, userdata, or installed games)
        if (!ctx.isCanceled()) {
            const bool steamRunning = isAppProcessRunning(
                runningComms,
                userProcs.cmdlines,
                {QStringLiteral("steam"), QStringLiteral("steamwebhelper")},
                {QStringLiteral("steam"), QStringLiteral("steamwebhelper"), QStringLiteral("com.valvesoftware.Steam")});
            if (steamRunning) {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "Skipped Steam web & shader caches (Steam is currently running)"));
            }

            // Steam web & HTTP caches (zero stutter impact; only when Steam is closed)
            if (!steamRunning) {
                const QStringList steamWebPaths = {
                    home + QStringLiteral("/.local/share/Steam/config/htmlcache"),
                    home + QStringLiteral("/.local/share/Steam/appcache/httpcache"),
                    home + QStringLiteral("/.cache/Steam"),
                    home + QStringLiteral("/.var/app/com.valvesoftware.Steam/.local/share/Steam/config/htmlcache"),
                    home + QStringLiteral("/.var/app/com.valvesoftware.Steam/.local/share/Steam/appcache/httpcache"),
                };
                QStringList existingWeb;
                qint64 steamWebBytes = 0;
                for (const QString &p : steamWebPaths) {
                    const QFileInfo fi(p);
                    if (fi.isDir() && !fi.isSymLink()) {
                        const qint64 sz = MaintenanceEngine::directorySize(p);
                        if (sz > 0) {
                            existingWeb.append(p);
                            steamWebBytes += sz;
                        }
                    }
                }
                if (steamWebBytes >= 1024LL * 1024LL) {
                    if (ctx.confirm(QCoreApplication::translate(
                                        "MaintenanceEngine",
                                        "Clear Steam web & HTTP caches (%1)?\n(Game saves, Proton prefixes, and installed games are never touched)")
                                        .arg(MaintenanceEngine::formatBytes(steamWebBytes)),
                                    false)) {
                        qint64 freed = 0;
                        int cnt = 0;
                        for (const QString &p : existingWeb) {
                            const auto [fb, fc] = MaintenanceEngine::removePathContents(p, 0, ctx.opts.dryRun);
                            freed += fb;
                            cnt += fc;
                        }
                        if (freed > 0 || cnt > 0) {
                            ctx.summary.freedBytes += freed;
                            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Steam web & HTTP caches: %1 %2 (%3 files)")
                                       .arg(verb, MaintenanceEngine::formatBytes(freed))
                                       .arg(cnt));
                        }
                    } else {
                        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Kept Steam web & HTTP caches (%1)")
                                     .arg(MaintenanceEngine::formatBytes(steamWebBytes)));
                    }
                }
            }

            // Steam & Vulkan shader caches (opt-in with clear shader-recompilation note)
            if (!ctx.isCanceled()) {
                QVector<QPair<QString, QString>> shaderSpecs = {
                    {QStringLiteral("radv-shaders"), home + QStringLiteral("/.cache/radv_builtin_shaders")},
                    {QStringLiteral("vulkan-cache"), home + QStringLiteral("/.cache/vulkan")},
                    {QStringLiteral("amd-shaders"), home + QStringLiteral("/.cache/AMD")},
                };
                if (!steamRunning) {
                    shaderSpecs.prepend({QStringLiteral("steam-shaders"), home + QStringLiteral("/.local/share/Steam/steamapps/shadercache")});
                    shaderSpecs.prepend({QStringLiteral("steam-flatpak-shaders"),
                                         home + QStringLiteral("/.var/app/com.valvesoftware.Steam/.local/share/Steam/steamapps/shadercache")});
                }
                QVector<QPair<QString, QString>> foundShaders;
                QStringList shaderPreviewParts;
                qint64 shaderTotalBytes = 0;
                for (const auto &sp : shaderSpecs) {
                    const QFileInfo fi(sp.second);
                    if (fi.isDir() && !fi.isSymLink()) {
                        const qint64 sz = MaintenanceEngine::directorySize(sp.second);
                        if (sz >= 1024LL * 1024LL) {
                            foundShaders.append(sp);
                            shaderTotalBytes += sz;
                            shaderPreviewParts << QStringLiteral("%1 (%2)").arg(sp.first, MaintenanceEngine::formatBytes(sz));
                        }
                    }
                }
                if (!foundShaders.isEmpty()) {
                    if (ctx.confirm(QCoreApplication::translate(
                                        "MaintenanceEngine",
                                        "Clear Steam & Vulkan shader caches (%1 total: %2)?\n(Safe, but games will recompile shaders on next launch; compatdata/saves are untouched)")
                                        .arg(MaintenanceEngine::formatBytes(shaderTotalBytes),
                                             shaderPreviewParts.join(QStringLiteral(", "))),
                                    false)) {
                        qint64 shFreed = 0;
                        int shFiles = 0;
                        for (const auto &sp : foundShaders) {
                            if (ctx.isCanceled()) {
                                return changes;
                            }
                            const auto [fb, fc] = MaintenanceEngine::removePathContents(sp.second, 0, ctx.opts.dryRun);
                            shFreed += fb;
                            shFiles += fc;
                        }
                        if (shFreed > 0 || shFiles > 0) {
                            ctx.summary.freedBytes += shFreed;
                            ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Steam & Vulkan shader caches: %1 %2 (%3 files)")
                                       .arg(verb, MaintenanceEngine::formatBytes(shFreed))
                                       .arg(shFiles));
                        }
                    } else {
                        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Kept Steam & Vulkan shader caches (%1)")
                                     .arg(MaintenanceEngine::formatBytes(shaderTotalBytes)));
                    }
                }
            }
        }

        // 7d. Opt-in broken symlinks in safe user launcher / autostart / bin folders
        if (!ctx.isCanceled()) {
            const QStringList brokenLinks = MaintenanceEngine::findSafeBrokenSymlinks(home);
            if (!brokenLinks.isEmpty()) {
                QStringList shortNames;
                for (const QString &p : brokenLinks) {
                    shortNames.append(p.startsWith(home + QLatin1Char('/'))
                                          ? (QStringLiteral("~") + p.mid(home.size()))
                                          : p);
                }
                QString preview = shortNames.mid(0, 5).join(QStringLiteral(", "));
                if (shortNames.size() > 5) {
                    preview += QCoreApplication::translate("MaintenanceEngine", ", +%1 more").arg(shortNames.size() - 5);
                }
                if (ctx.confirm(QCoreApplication::translate(
                                    "MaintenanceEngine",
                                    "Remove %1 broken symlink(s) in ~/.local/share/applications, ~/.config/autostart, and ~/.local/bin?\nDetected: %2")
                                    .arg(brokenLinks.size())
                                    .arg(preview),
                                false)) {
                    int removedLinks = 0;
                    for (const QString &linkPath : brokenLinks) {
                        if (ctx.opts.dryRun) {
                            ++removedLinks;
                        } else if (QFile::remove(linkPath)) {
                            ++removedLinks;
                        } else {
                            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Could not remove broken symlink: %1").arg(linkPath));
                        }
                    }
                    if (removedLinks > 0) {
                        const QString linkMsg = ctx.opts.dryRun
                            ? QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would remove %1 broken user symlink(s)").arg(removedLinks)
                            : QCoreApplication::translate("MaintenanceEngine", "Removed %1 broken user symlink(s)").arg(removedLinks);
                        ctx.ok(linkMsg);
                        for (const QString &sn : shortNames) {
                            ctx.detail(sn);
                        }
                    }
                } else {
                    ctx.info(QCoreApplication::translate("MaintenanceEngine", "Kept %1 broken user symlink(s)").arg(brokenLinks.size()));
                }
            }
        }

        // 7e. Opt-in safe SQLite VACUUM for closed Mozilla-family browser profiles (zero data loss)
        if (!ctx.isCanceled() && !QStandardPaths::findExecutable(QStringLiteral("sqlite3")).isEmpty()) {
            syncRunningProcs();
            QStringList skippedSqliteApps;
            const QStringList sqliteDbs = MaintenanceEngine::collectFirefoxFamilySqliteDbs(
                home, runningComms, userProcs.cmdlines, &skippedSqliteApps);
            if (!skippedSqliteApps.isEmpty()) {
                ctx.info(QCoreApplication::translate(
                             "MaintenanceEngine",
                             "Skipped SQLite VACUUM for running browser(s): %1")
                             .arg(skippedSqliteApps.join(QStringLiteral(", "))));
            }
            if (!sqliteDbs.isEmpty()) {
                if (ctx.confirm(QCoreApplication::translate(
                                    "MaintenanceEngine",
                                    "Compact %1 closed browser SQLite database(s) via VACUUM (preserves all history & bookmarks)?")
                                    .arg(sqliteDbs.size()),
                                false)) {
                    if (ctx.opts.dryRun) {
                        ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would compact %1 SQLite database(s) with VACUUM")
                                     .arg(sqliteDbs.size()));
                    } else {
                        // Re-verify running browsers & lock/WAL sidecars right after user confirmation
                        syncRunningProcs();
                        const QStringList liveSafeList = MaintenanceEngine::collectFirefoxFamilySqliteDbs(
                            home, runningComms, userProcs.cmdlines, nullptr);
                        const QSet<QString> liveSafeSet(liveSafeList.begin(), liveSafeList.end());
                        qint64 vacuumSaved = 0;
                        int vacuumedCount = 0;
                        for (const QString &dbPath : sqliteDbs) {
                            if (ctx.isCanceled()) {
                                return changes;
                            }
                            if (!liveSafeSet.contains(dbPath)
                                || QFileInfo::exists(dbPath + QStringLiteral("-wal"))
                                || QFileInfo::exists(dbPath + QStringLiteral("-shm"))) {
                                continue;
                            }
                            const qint64 beforeSz = QFileInfo(dbPath).size();
                            const CmdResult vRes = ctx.runCmd(
                                QStringLiteral("sqlite3"), {dbPath, QStringLiteral("VACUUM;")}, false, 120000);
                            if (vRes.canceled) {
                                return changes;
                            }
                            if (vRes.exitCode == 0) {
                                ++vacuumedCount;
                                const qint64 afterSz = QFileInfo(dbPath).size();
                                const qint64 saved = qMax<qint64>(0, beforeSz - afterSz);
                                vacuumSaved += saved;
                                if (saved > 0) {
                                    ctx.detail(QStringLiteral("%1: -%2")
                                                   .arg(dbPath.startsWith(home + QLatin1Char('/'))
                                                            ? (QStringLiteral("~") + dbPath.mid(home.size()))
                                                            : dbPath,
                                                        MaintenanceEngine::formatBytes(saved)));
                                }
                            } else {
                                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "SQLite VACUUM warning for %1: %2")
                                             .arg(QFileInfo(dbPath).fileName(), vRes.stdErr.trimmed()));
                            }
                        }
                        if (vacuumedCount > 0) {
                            ctx.summary.freedBytes += vacuumSaved;
                            ctx.ok(QCoreApplication::translate(
                                       "MaintenanceEngine",
                                       "Browser SQLite databases compacted (%1 DB(s)): freed %2")
                                       .arg(vacuumedCount)
                                       .arg(MaintenanceEngine::formatBytes(vacuumSaved)));
                        }
                    }
                } else {
                    ctx.info(QCoreApplication::translate("MaintenanceEngine", "Skipped browser SQLite VACUUM (%1 DB(s))").arg(sqliteDbs.size()));
                }
            }
        }
    }

    if (ctx.isCanceled()) {
        return changes;
    }

    // 8. Smart multi-SSD/NVMe TRIM in deep mode (discovers all TRIM-capable mounts via lsblk, skips HDDs)
    if (deep && !QStandardPaths::findExecutable(QStringLiteral("fstrim")).isEmpty() && ctx.canUseSudo()) {
        QStringList trimTargets;
        bool lsblkSucceeded = false;
        if (!QStandardPaths::findExecutable(QStringLiteral("lsblk")).isEmpty()) {
            CmdResult blk = ctx.runCmd(
                QStringLiteral("lsblk"),
                {QStringLiteral("-J"), QStringLiteral("-b"), QStringLiteral("-o"), QStringLiteral("NAME,MOUNTPOINTS,FSTYPE,DISC-MAX,RO")},
                true,
                8000);
            if (blk.canceled) {
                return changes;
            }
            if (blk.exitCode != 0) {
                blk = ctx.runCmd(
                    QStringLiteral("lsblk"),
                    {QStringLiteral("-J"), QStringLiteral("-b"), QStringLiteral("-o"), QStringLiteral("NAME,MOUNTPOINT,FSTYPE,DISC-MAX,RO")},
                    true,
                    8000);
                if (blk.canceled) {
                    return changes;
                }
            }
            if (blk.exitCode == 0 && !blk.stdOut.trimmed().isEmpty()) {
                lsblkSucceeded = true;
                trimTargets = MaintenanceEngine::parseTrimCapableMounts(blk.stdOut);
            }
        }
        if (!lsblkSucceeded && trimTargets.isEmpty()) {
            trimTargets = {QStringLiteral("/")};
            const QString mounts = readTrimmedFile(QStringLiteral("/proc/mounts"));
            if (mounts.contains(QStringLiteral(" /boot/efi "))) {
                trimTargets.append(QStringLiteral("/boot/efi"));
            }
        }
        if (trimTargets.isEmpty()) {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "No TRIM-capable SSD/NVMe mounts detected — skipping fstrim"));
        } else if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Run fstrim on TRIM-capable mount(s): %1?").arg(trimTargets.join(QStringLiteral(", "))), true)) {
            for (const QString &mnt : trimTargets) {
                if (ctx.isCanceled()) {
                    return changes;
                }
                if (ctx.opts.dryRun) {
                    ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would run: sudo fstrim -v %1").arg(mnt));
                } else {
                    const CmdResult trRes = ctx.runCmd(QStringLiteral("fstrim"), {QStringLiteral("-v"), mnt}, true, 60000);
                    if (trRes.canceled) {
                        return changes;
                    }
                    if (trRes.exitCode == 0) {
                        changes.storageChanged = true;
                        ctx.ok(QCoreApplication::translate("MaintenanceEngine", "fstrim: %1").arg(trRes.stdOut.trimmed()));
                    } else {
                        const QString err = trRes.stdErr.trimmed().isEmpty() ? trRes.stdOut.trimmed() : trRes.stdErr.trimmed();
                        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "fstrim %1 failed: %2").arg(mnt, err));
                    }
                }
            }
        }
    }

    if (!ctx.opts.dryRun && ctx.summary.freedBytes > 0) {
        changes.storageChanged = true;
    }

    // 9. Automatic safe post-cleanup cache rebuilds (fontconfig + KDE Plasma 6 kbuildsycoca6)
    if (fontconfigTouched && !ctx.opts.dryRun && !ctx.isCanceled()) {
        if (!QStandardPaths::findExecutable(QStringLiteral("fc-cache")).isEmpty()) {
            const CmdResult fcRes = ctx.runCmd(QStringLiteral("fc-cache"), {}, false, 30000);
            if (!fcRes.canceled && fcRes.exitCode == 0) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Fontconfig cache rebuilt (fc-cache)"));
            }
        }
    }
    if (kdeCachesTouched && !ctx.opts.dryRun && !ctx.isCanceled()) {
        const QString sycocaBin = QStandardPaths::findExecutable(QStringLiteral("kbuildsycoca6"));
        if (!sycocaBin.isEmpty()) {
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert(QStringLiteral("XDG_MENU_PREFIX"), QStringLiteral("plasma-"));
            const CmdResult sycocaRes = ctx.runCmd(sycocaBin, {QStringLiteral("--noincremental")}, false, 20000, &env);
            if (!sycocaRes.canceled && sycocaRes.exitCode == 0) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "KDE Plasma application & icon cache rebuilt (kbuildsycoca6)"));
            } else if (!sycocaRes.canceled) {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "KDE icon caches cleared — if any launcher icons look stale, refresh KDE Plasma via Quick Update."));
            }
        } else {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "KDE icon caches cleared — if any launcher icons look stale, refresh KDE Plasma via Quick Update."));
        }
    }
    ctx.notifyProgress();
    return changes;
}

// ---------------------------------------------------------------------------
// Quick Update (XBPS + Flatpak + Native KDE Plasma Refresh + Initramfs & GRUB)
// ---------------------------------------------------------------------------

void runQuickUpdate(RunContext &ctx)
{
    ctx.section(QCoreApplication::translate("MaintenanceEngine", "System & Flatpak Updates"));

    // 1a. Void Linux XBPS system update
    if (QStandardPaths::findExecutable(QStringLiteral("xbps-install")).isEmpty()) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "xbps-install not found — skipping system package update"));
    } else if (ctx.opts.dryRun) {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would update system packages: sudo xbps-install -Suy"));
    } else if (ctx.opts.noSudo && ::geteuid() != 0) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Skipping XBPS system update (No sudo enabled: root privileges required)"));
    } else if (!ctx.canUseSudo()) {
        ctx.crit(QCoreApplication::translate("MaintenanceEngine", "Could not obtain sudo privileges — skipping XBPS system update"));
    } else if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Update Void Linux system packages (sudo xbps-install -Suy)?"), true)) {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Running sudo xbps-install -Suy (this may take a moment)…"));
        QSet<QString> seenDl, seenPlanned;
        QStringList plannedPkgs;
        int shownCount = 0;

        auto streamHandler = [&](const QString &ln) {
            const QStringList msgs = MaintenanceEngine::parseXbpsStreamLine(
                ln, seenDl, seenPlanned, plannedPkgs, ctx.opts.verbose);
            for (const QString &m : msgs) {
                ++shownCount;
                ctx.detail(m);
            }
        };

        CmdResult res = ctx.runStreamCmd(
            QStringLiteral("xbps-install"), {QStringLiteral("-Suy")}, true, 600000, streamHandler);
        if (res.canceled) {
            return;
        }

        if (res.exitCode != 0
            && (res.stdOut.contains(QStringLiteral("xbps-install -u xbps"))
                || res.stdOut.contains(QStringLiteral("must be updated"), Qt::CaseInsensitive))) {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "Updating xbps package manager first (sudo xbps-install -Suy xbps)…"));
            QSet<QString> selfDl, selfPlanned;
            QStringList selfPkgs;
            const CmdResult selfRes = ctx.runStreamCmd(
                QStringLiteral("xbps-install"),
                {QStringLiteral("-Suy"), QStringLiteral("xbps")},
                true,
                300000,
                [&](const QString &ln) {
                    const QStringList msgs = MaintenanceEngine::parseXbpsStreamLine(
                        ln, selfDl, selfPlanned, selfPkgs, ctx.opts.verbose);
                    for (const QString &m : msgs) {
                        ++shownCount;
                        ctx.detail(m);
                    }
                });
            if (selfRes.canceled) {
                return;
            }
            if (selfRes.exitCode == 0) {
                ctx.info(QCoreApplication::translate("MaintenanceEngine", "Resuming full system update (sudo xbps-install -Suy)…"));
                res = ctx.runStreamCmd(
                    QStringLiteral("xbps-install"), {QStringLiteral("-Suy")}, true, 600000, streamHandler);
                if (res.canceled) {
                    return;
                }
            } else {
                res = selfRes;
            }
        }

        ctx.invalidateXbpsListCache();
        if (res.exitCode == 0) {
            const QString low = res.stdOut.toLower();
            const bool hasTx = !plannedPkgs.isEmpty()
                || low.contains(QStringLiteral("updated successfully"))
                || low.contains(QStringLiteral("installed successfully"))
                || low.contains(QStringLiteral("removed successfully"))
                || low.contains(QStringLiteral("downloaded,"));
            if (!hasTx || low.contains(QStringLiteral("up to date"))) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "System packages already up to date (xbps-install -Suy)"));
            } else if (!plannedPkgs.isEmpty()) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "System packages updated cleanly (xbps-install -Suy · %1 package(s))")
                           .arg(plannedPkgs.size()));
            } else {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "System packages updated cleanly (xbps-install -Suy)"));
            }
        } else {
            const QStringList lines = res.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            const QString tail = lines.isEmpty() ? QCoreApplication::translate("MaintenanceEngine", "exit code %1").arg(res.exitCode) : lines.last();
            ctx.crit(QCoreApplication::translate("MaintenanceEngine", "XBPS system update failed: %1").arg(tail));
            if (shownCount == 0) {
                const int start = qMax(0, lines.size() - 8);
                for (int i = start; i < lines.size(); ++i) {
                    ctx.detail(lines[i]);
                }
            }
        }
    } else {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Skipped XBPS system update"));
    }

    if (ctx.isCanceled()) {
        return;
    }

    // 1b. Flatpak updates
    if (QStandardPaths::findExecutable(QStringLiteral("flatpak")).isEmpty()) {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Flatpak not installed — skipping Flatpak update"));
    } else if (ctx.opts.dryRun) {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would update Flatpak apps and runtimes: flatpak update"));
    } else if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Update Flatpak applications and runtimes (flatpak update)?"), true)) {
        QList<QPair<QString, bool>> scopes;
        if (!ctx.opts.noSudo || ::geteuid() == 0) {
            if (ctx.canUseSudo()) {
                scopes.append({QStringLiteral("--system"), true});
            } else {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Skipping system Flatpak update (sudo unavailable)"));
            }
        } else {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "No-sudo mode: skipping system Flatpak update (checking user scope only)"));
        }
        scopes.append({QStringLiteral("--user"), false});

        for (const auto &sc : scopes) {
            if (ctx.isCanceled()) {
                return;
            }
            const QString scopeName = sc.first.mid(2);
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "Checking Flatpak updates (%1)…").arg(scopeName));
            QHash<QString, QPair<QString, QString>> opsMap;
            QSet<QString> emittedPlan, emittedProg, emittedDone;
            int shownCount = 0;
            const CmdResult res = ctx.runStreamCmd(
                QStringLiteral("flatpak"),
                {QStringLiteral("update"), sc.first, QStringLiteral("-y")},
                sc.second,
                600000,
                [&](const QString &ln) {
                    const QStringList msgs = MaintenanceEngine::parseFlatpakStreamLine(
                        ln, opsMap, emittedPlan, emittedProg, emittedDone, ctx.opts.verbose);
                    for (const QString &m : msgs) {
                        ++shownCount;
                        ctx.detail(m);
                    }
                });
            if (res.canceled) {
                return;
            }
            const QStringList lines = res.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            if (res.exitCode == 0) {
                if (res.stdOut.contains(QStringLiteral("nothing to do"), Qt::CaseInsensitive) && opsMap.isEmpty()) {
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Flatpak (%1): already up to date").arg(scopeName));
                } else if (!opsMap.isEmpty()) {
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Flatpak (%1): updated cleanly (%2 package(s))")
                               .arg(scopeName)
                               .arg(opsMap.size()));
                } else {
                    ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Flatpak (%1): updated cleanly").arg(scopeName));
                }
            } else {
                const QString tail = lines.isEmpty() ? QCoreApplication::translate("MaintenanceEngine", "exit code %1").arg(res.exitCode) : lines.last();
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Flatpak update (%1) failed: %2").arg(scopeName, tail));
                if (shownCount == 0) {
                    const int start = qMax(0, lines.size() - 6);
                    for (int i = start; i < lines.size(); ++i) {
                        ctx.detail(lines[i]);
                    }
                }
            }
        }
    } else {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Skipped Flatpak update"));
    }

    if (ctx.isCanceled()) {
        return;
    }

    // 1c. Built-in native KDE Plasma 6 refresh (universal — no external Fish script required!)
    if (KdeRefreshEngine::canRefreshInCurrentSession()) {
        if (ctx.opts.dryRun) {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would run built-in KDE Plasma refresh (ksycoca6, icon caches, kded6 & plasmashell)"));
        } else if (::geteuid() == 0) {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "Skipping KDE Plasma refresh: must run in regular user session, not as root"));
        } else if (ctx.confirm(
                       QCoreApplication::translate("MaintenanceEngine", "Refresh KDE Plasma desktop (rebuilds ksycoca6/icon caches and restarts kded6 + plasmashell)?"),
                       true)) {
            const KdeRefreshEngine::RefreshResult refresh = KdeRefreshEngine::refreshKdeDesktop();
            for (const QString &ln : refresh.logLines) {
                ctx.detail(ln.trimmed());
            }
            if (refresh.executed) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "KDE Plasma refreshed (ksycoca6, kded6, and plasmashell reloaded)"));
            } else {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "KDE Plasma refresh could not complete in this session"));
            }
        } else {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "Skipped KDE Plasma refresh"));
        }
    }

    if (ctx.isCanceled()) {
        return;
    }

    // 1d. Post-update stale library check via xcheckrestart (xtools)
    if (!ctx.opts.dryRun && ctx.canUseSudo()
        && !QStandardPaths::findExecutable(QStringLiteral("xcheckrestart")).isEmpty()) {
        const CmdResult xcr = ctx.runCmd(QStringLiteral("xcheckrestart"), {}, true, 30000);
        if (!xcr.canceled && xcr.exitCode == 0) {
            QStringList stale;
            for (const QString &ln : xcr.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                const QString t = ln.trimmed();
                if (!t.isEmpty()) {
                    stale.append(t);
                }
            }
            if (!stale.isEmpty()) {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "xcheckrestart: %1 running process(es) need a restart after package updates:")
                             .arg(stale.size()));
                for (const QString &s : stale.mid(0, 15)) {
                    ctx.detail(s, s, ExclusionScope::Check, true);
                }
            } else {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "xcheckrestart: no running processes using outdated libraries"));
            }
        }
    }

    if (ctx.isCanceled()) {
        return;
    }

    // 2. Boot maintenance: Initramfs & GRUB (dynamic multi-kernel detection)
    ctx.section(QCoreApplication::translate("MaintenanceEngine", "Boot Maintenance (Initramfs & GRUB)"));

    const QVector<InstalledKernelInfo> installedKernels = MaintenanceEngine::detectInstalledKernels();
    const QString kver = kernelRelease();
    QStringList kernelLabels;
    for (const InstalledKernelInfo &k : installedKernels) {
        kernelLabels.append(k.isRunning
                                ? (k.kver + QStringLiteral(" (running)"))
                                : k.kver);
    }
    ctx.info(QCoreApplication::translate("MaintenanceEngine", "Running kernel: %1 · Detected installed kernel(s): %2")
                 .arg(kver, kernelLabels.isEmpty() ? kver : kernelLabels.join(QStringLiteral(", "))));

    QString grubProg;
    QStringList grubArgs;
    QString grubDesc;
    if (!QStandardPaths::findExecutable(QStringLiteral("update-grub")).isEmpty()) {
        grubProg = QStringLiteral("update-grub");
        grubDesc = QStringLiteral("update-grub");
    } else if (!QStandardPaths::findExecutable(QStringLiteral("grub-mkconfig")).isEmpty()
               && QFileInfo(QStringLiteral("/boot/grub")).isDir()) {
        grubProg = QStringLiteral("grub-mkconfig");
        grubArgs = {QStringLiteral("-o"), QStringLiteral("/boot/grub/grub.cfg")};
        grubDesc = QStringLiteral("grub-mkconfig -o /boot/grub/grub.cfg");
    }

    if (ctx.opts.dryRun) {
        if (!installedKernels.isEmpty()) {
            for (const InstalledKernelInfo &k : installedKernels) {
                if (!k.commandDisplay.isEmpty()) {
                    ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Available initramfs target (%1): sudo %2")
                                 .arg(k.kver, k.commandDisplay));
                }
            }
        } else {
            ctx.warn(QCoreApplication::translate("MaintenanceEngine", "No installed Linux kernels with xbps-reconfigure or dracut were detected"));
        }
        if (!grubProg.isEmpty()) {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "[dry-run] Would update GRUB: sudo %1").arg(grubDesc));
        } else {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "GRUB not installed — skipping GRUB update"));
        }
        return;
    }

    if (ctx.opts.noSudo && ::geteuid() != 0) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "Cannot regenerate initramfs or update GRUB with No sudo enabled"));
        return;
    }
    if (!ctx.canUseSudo()) {
        ctx.crit(QCoreApplication::translate("MaintenanceEngine", "Could not obtain sudo privileges — skipping boot maintenance"));
        return;
    }

    // Choose which installed kernel(s) to regenerate initramfs for
    QVector<InstalledKernelInfo> targets;
    if (installedKernels.isEmpty()) {
        ctx.warn(QCoreApplication::translate("MaintenanceEngine", "No installed Linux kernels with xbps-reconfigure or dracut were detected"));
    } else if (ctx.opts.assumeYes || !ctx.cb.onSelectKernels) {
        // Auto-confirm mode: select the running kernel (or first detected)
        for (const InstalledKernelInfo &k : installedKernels) {
            if (k.isRunning && !k.program.isEmpty()) {
                targets.append(k);
                break;
            }
        }
        if (targets.isEmpty() && !installedKernels.first().program.isEmpty()) {
            targets.append(installedKernels.first());
        }
    } else {
        targets = ctx.cb.onSelectKernels(installedKernels);
    }

    if (!targets.isEmpty()) {
        for (const InstalledKernelInfo &k : targets) {
            if (ctx.isCanceled()) {
                return;
            }
            if (k.program.isEmpty()) {
                ctx.warn(QCoreApplication::translate("MaintenanceEngine", "No initramfs generator (xbps-reconfigure or dracut) available for kernel %1").arg(k.kver));
                continue;
            }
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "Regenerating initramfs for kernel %1 (sudo %2)…")
                         .arg(k.kver, k.commandDisplay));
            const CmdResult res = ctx.runCmd(k.program, k.args, true, 300000);
            if (res.canceled) {
                return;
            }
            if (res.exitCode == 0) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "Initramfs regenerated cleanly for %1 (%2)")
                           .arg(k.kver, k.commandDisplay));
                if (ctx.opts.verbose) {
                    for (const QString &ln : (res.stdOut + QLatin1Char('\n') + res.stdErr).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                        ctx.detail(ln.trimmed());
                    }
                }
            } else {
                const QStringList lines = (res.stdErr + QLatin1Char('\n') + res.stdOut).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                const QString tail = lines.isEmpty() ? QCoreApplication::translate("MaintenanceEngine", "exit code %1").arg(res.exitCode) : lines.last().trimmed();
                ctx.crit(QCoreApplication::translate("MaintenanceEngine", "Failed to regenerate initramfs for %1 (%2): %3")
                             .arg(k.kver, k.commandDisplay, tail));
            }
        }
    } else if (!installedKernels.isEmpty()) {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "Skipped initramfs regeneration"));
    }

    if (ctx.isCanceled()) {
        return;
    }

    if (!grubProg.isEmpty()) {
        if (ctx.confirm(QCoreApplication::translate("MaintenanceEngine", "Update GRUB configuration using '%1'?").arg(grubDesc), true)) {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "Running sudo %1…").arg(grubDesc));
            const CmdResult res = ctx.runCmd(grubProg, grubArgs, true, 120000);
            if (res.canceled) {
                return;
            }
            if (res.exitCode == 0) {
                ctx.ok(QCoreApplication::translate("MaintenanceEngine", "GRUB configuration updated cleanly (%1)").arg(grubDesc));
                for (const QString &raw : (res.stdOut + QLatin1Char('\n') + res.stdErr).split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                    const QString ln = raw.trimmed();
                    if (ctx.opts.verbose || ln.startsWith(QStringLiteral("Found "))
                        || ln.startsWith(QStringLiteral("Generating"), Qt::CaseInsensitive)
                        || ln.startsWith(QStringLiteral("done"), Qt::CaseInsensitive)) {
                        ctx.detail(ln);
                    }
                }
            } else {
                const QStringList lines = (res.stdErr + QLatin1Char('\n') + res.stdOut).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                const QString tail = lines.isEmpty() ? QCoreApplication::translate("MaintenanceEngine", "exit code %1").arg(res.exitCode) : lines.last().trimmed();
                ctx.crit(QCoreApplication::translate("MaintenanceEngine", "Failed to update GRUB (%1): %2").arg(grubDesc, tail));
            }
        } else {
            ctx.info(QCoreApplication::translate("MaintenanceEngine", "Skipped GRUB update"));
        }
    } else {
        ctx.info(QCoreApplication::translate("MaintenanceEngine", "GRUB not installed — skipping GRUB update"));
    }
}

QList<int> kernelVersionKey(const QString &kver)
{
    QList<int> nums;
    static const QRegularExpression numRe(QStringLiteral("(\\d+)"));
    QRegularExpressionMatchIterator it = numRe.globalMatch(kver);
    while (it.hasNext() && nums.size() < 5) {
        nums.append(it.next().captured(1).toInt());
    }
    return nums;
}
} // namespace

// ---------------------------------------------------------------------------
// Public Static Helpers & Entry Point
// ---------------------------------------------------------------------------

QString MaintenanceEngine::modeKey(MaintenanceMode mode)
{
    switch (mode) {
    case MaintenanceMode::Check:
        return QStringLiteral("check");
    case MaintenanceMode::Clean:
        return QStringLiteral("clean");
    case MaintenanceMode::Full:
        return QStringLiteral("full");
    case MaintenanceMode::Logs:
        return QStringLiteral("logs");
    case MaintenanceMode::Gpu:
        return QStringLiteral("gpu");
    case MaintenanceMode::QuickUpdate:
        return QStringLiteral("update");
    }
    return QStringLiteral("check");
}

bool MaintenanceEngine::modeSupportsDeep(MaintenanceMode mode)
{
    return mode == MaintenanceMode::Clean || mode == MaintenanceMode::Full;
}

bool MaintenanceEngine::modeSupportsDryRunAndYes(MaintenanceMode mode)
{
    return mode == MaintenanceMode::Clean || mode == MaintenanceMode::Full
        || mode == MaintenanceMode::QuickUpdate;
}

bool MaintenanceEngine::modeSupportsShowExcluded(MaintenanceMode mode)
{
    return mode == MaintenanceMode::Check || mode == MaintenanceMode::Full
        || mode == MaintenanceMode::Logs;
}

bool MaintenanceEngine::modeBenefitsFromSudo(MaintenanceMode mode, bool dryRun)
{
    if (mode == MaintenanceMode::Gpu) {
        return false;
    }
    if ((mode == MaintenanceMode::Clean || mode == MaintenanceMode::QuickUpdate) && dryRun) {
        return false;
    }
    return true;
}

QStringList MaintenanceEngine::parseUnconfiguredXbpsPackages(const QString &xbpsQueryListOutput)
{
    QStringList out;
    for (const QString &raw : xbpsQueryListOutput.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList cols = raw.simplified().split(QLatin1Char(' '));
        if (cols.size() >= 2 && cols[0] != QLatin1String("ii")) {
            out.append(QStringLiteral("%1 (%2)").arg(cols[1], cols[0]));
        }
    }
    return out;
}

QVector<InstalledKernelInfo> MaintenanceEngine::detectInstalledKernelsFromData(
    const QString &runningKver,
    const QStringList &moduleDirEntries,
    const QStringList &bootVmlinuzFiles,
    const QString &xbpsQueryListOutput,
    bool hasXbpsReconfigure,
    bool hasDracut)
{
    static const QRegularExpression kverRe(QStringLiteral("^\\d+\\.\\d+(?:\\.\\d+)?(?:[-_+.~][A-Za-z0-9._-]+)?$"));
    static const QRegularExpression xbpsKernelPkgRe(
        QStringLiteral("^linux(?:\\d+\\.\\d+(?:-(?:rt|zen|cachyos|tkg|hardened|asahi|rpi))?|-(?:lts|mainline|zen|rt|tkg|cachyos|hardened))$"));

    // Parse installed Void kernel packages from `xbps-query -l` -> pkgVer -> pkgName
    QHash<QString, QString> pkgByExactVer;
    QHash<QString, QPair<QString, QString>> pkgBySeries; // "6.18" -> (pkgName, pkgVer)
    QSet<QString> discoveredKvers;

    for (const QString &raw : xbpsQueryListOutput.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList cols = raw.simplified().split(QLatin1Char(' '));
        if (cols.size() < 2 || cols[0] != QLatin1String("ii")) {
            continue;
        }
        const QString pkgver = cols[1];
        const int lastDash = pkgver.lastIndexOf(QLatin1Char('-'));
        if (lastDash <= 0 || lastDash + 1 >= pkgver.size()) {
            continue;
        }
        const QString pkgName = pkgver.left(lastDash);
        const QString ver = pkgver.mid(lastDash + 1);
        if (!xbpsKernelPkgRe.match(pkgName).hasMatch()) {
            continue;
        }
        pkgByExactVer.insert(ver, pkgName);
        static const QRegularExpression seriesRe(QStringLiteral("^(\\d+\\.\\d+)"));
        const QRegularExpressionMatch sm = seriesRe.match(ver);
        if (sm.hasMatch()) {
            pkgBySeries.insert(sm.captured(1), qMakePair(pkgName, ver));
        }
        if (kverRe.match(ver).hasMatch()) {
            discoveredKvers.insert(ver);
        }
    }

    for (const QString &entry : moduleDirEntries) {
        const QString t = entry.trimmed();
        if (kverRe.match(t).hasMatch()) {
            discoveredKvers.insert(t);
        }
    }

    for (const QString &fn : bootVmlinuzFiles) {
        const QString base = QFileInfo(fn.trimmed()).fileName();
        if (base.startsWith(QStringLiteral("vmlinuz-"))) {
            const QString v = base.mid(8).trimmed();
            if (kverRe.match(v).hasMatch()) {
                discoveredKvers.insert(v);
            }
        }
    }

    if (!runningKver.trimmed().isEmpty()) {
        discoveredKvers.insert(runningKver.trimmed());
    }

    QVector<InstalledKernelInfo> result;
    result.reserve(discoveredKvers.size());

    static const QRegularExpression seriesRe(QStringLiteral("^(\\d+\\.\\d+)"));
    for (const QString &kv : discoveredKvers) {
        InstalledKernelInfo info;
        info.kver = kv;
        info.isRunning = (!runningKver.isEmpty() && kv == runningKver.trimmed());

        if (pkgByExactVer.contains(kv)) {
            info.xbpsPackage = pkgByExactVer.value(kv);
        } else {
            const QRegularExpressionMatch sm = seriesRe.match(kv);
            if (sm.hasMatch() && pkgBySeries.contains(sm.captured(1))) {
                const auto pair = pkgBySeries.value(sm.captured(1));
                // Only bind XBPS package if this kver matches its installed version
                // (older leftover revisions in /lib/modules use dracut --kver instead!)
                if (pair.second == kv) {
                    info.xbpsPackage = pair.first;
                }
            }
        }

        if (hasXbpsReconfigure && !info.xbpsPackage.isEmpty()) {
            info.program = QStringLiteral("xbps-reconfigure");
            info.args = {QStringLiteral("-f"), info.xbpsPackage};
            info.commandDisplay = QStringLiteral("xbps-reconfigure -f ") + info.xbpsPackage;
        } else if (hasDracut) {
            info.program = QStringLiteral("dracut");
            info.args = {QStringLiteral("--force"), QStringLiteral("--kver"), info.kver};
            info.commandDisplay = QStringLiteral("dracut --force --kver ") + info.kver;
        }
        result.append(info);
    }

    // Sort: running kernel first, then newest kernel version first
    std::sort(result.begin(), result.end(), [](const InstalledKernelInfo &a, const InstalledKernelInfo &b) {
        if (a.isRunning != b.isRunning) {
            return a.isRunning;
        }
        const QList<int> ka = kernelVersionKey(a.kver);
        const QList<int> kb = kernelVersionKey(b.kver);
        const int n = qMax(ka.size(), kb.size());
        for (int i = 0; i < n; ++i) {
            const int va = i < ka.size() ? ka[i] : 0;
            const int vb = i < kb.size() ? kb[i] : 0;
            if (va != vb) {
                return va > vb;
            }
        }
        return a.kver > b.kver;
    });

    return result;
}

QVector<InstalledKernelInfo> MaintenanceEngine::detectInstalledKernels()
{
    const QString running = kernelRelease();

    QStringList moduleEntries;
    for (const QString &modRoot : {QStringLiteral("/lib/modules"), QStringLiteral("/usr/lib/modules")}) {
        const QDir d(modRoot);
        if (d.exists()) {
            moduleEntries.append(d.entryList(QDir::Dirs | QDir::NoDotAndDotDot));
        }
    }

    QStringList bootFiles;
    const QDir bootDir(QStringLiteral("/boot"));
    if (bootDir.exists()) {
        bootFiles = bootDir.entryList({QStringLiteral("vmlinuz-*")}, QDir::Files);
    }

    QString xbpsListOut;
    const QString xbpsQuery = QStandardPaths::findExecutable(QStringLiteral("xbps-query"));
    if (!xbpsQuery.isEmpty()) {
        QProcess proc;
        proc.start(xbpsQuery, {QStringLiteral("-l")});
        if (proc.waitForFinished(8000) && proc.exitCode() == 0) {
            xbpsListOut = QString::fromUtf8(proc.readAllStandardOutput());
        }
    }

    const bool hasReconf = !QStandardPaths::findExecutable(QStringLiteral("xbps-reconfigure")).isEmpty();
    const bool hasDracut = !QStandardPaths::findExecutable(QStringLiteral("dracut")).isEmpty();

    return detectInstalledKernelsFromData(running, moduleEntries, bootFiles, xbpsListOut, hasReconf, hasDracut);
}

QString MaintenanceEngine::formatBytes(qint64 bytes)
{
    double val = static_cast<double>(qMax<qint64>(0, bytes));
    const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    int idx = 0;
    while (val >= 1024.0 && idx < 4) {
        val /= 1024.0;
        ++idx;
    }
    if (idx == 0) {
        return QStringLiteral("%1 B").arg(static_cast<qint64>(val));
    }
    return QStringLiteral("%1 %2").arg(QString::number(val, 'f', 1), QString::fromLatin1(units[idx]));
}

bool MaintenanceEngine::isErrorLogLine(const QString &normLine)
{
    static const QRegularExpression errRe(
        QStringLiteral("\\b(emerg|alert|crit|critical|err|error|fail|failed|segfault|oom-killer|"
                       "out of memory|call trace|kernel panic|bug:|i/o error|corrupt|btrfs.*error|"
                       "nvrm:.*xid\\b|nvrm:.*error|gpu has fallen off|read-only file system|bad magic|"
                       "dbus.*failed|crash)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return errRe.match(normLine).hasMatch();
}

bool MaintenanceEngine::isWarnLogLine(const QString &normLine)
{
    static const QRegularExpression warnRe(
        QStringLiteral("\\b(warn|warning|throttl|overheat|timeout|timed out|hung_task|"
                       "watchdog|resetting|firmware.*fail|inotify|too many open files)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return warnRe.match(normLine).hasMatch();
}

QString MaintenanceEngine::detectRootFsType(const QString &procMountsContent)
{
    QString fallback;
    QString resolved;
    for (const QString &ln : procMountsContent.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList parts = ln.split(QLatin1Char(' '));
        if (parts.size() >= 3 && parts[1] == QLatin1String("/")) {
            if (parts[2] == QLatin1String("rootfs")) {
                if (fallback.isEmpty()) {
                    fallback = parts[2];
                }
            } else {
                resolved = parts[2];
            }
        }
    }
    return resolved.isEmpty() ? fallback : resolved;
}

MaintenanceHostProfile MaintenanceEngine::probeHostProfile()
{
    MaintenanceHostProfile p;
    p.hostname = MaintenanceDatabase::currentHostName();
    p.kernel = kernelRelease();
    p.rootFs = detectRootFsType(readTrimmedFile(QStringLiteral("/proc/mounts")));
    p.hasFlatpak = !QStandardPaths::findExecutable(QStringLiteral("flatpak")).isEmpty();

    const QDir psDir(QStringLiteral("/sys/class/power_supply"));
    p.hasBattery = !psDir.entryList({QStringLiteral("BAT*")}, QDir::Dirs | QDir::NoDotAndDotDot).isEmpty();

    const QDir drmDir(QStringLiteral("/sys/class/drm"));
    static const QRegularExpression cardRe(QStringLiteral("^card\\d+$"));
    for (const QString &entry : drmDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        if (!cardRe.match(entry).hasMatch()) {
            continue;
        }
        const QString devPath = drmDir.filePath(entry) + QStringLiteral("/device");
        const QString vendor = vendorNameForPciId(readTrimmedFile(devPath + QStringLiteral("/vendor")));
        const QFileInfo drvLink(devPath + QStringLiteral("/driver"));
        const QString driver = drvLink.isSymLink() ? QFileInfo(drvLink.symLinkTarget()).fileName() : QString();
        if (!vendor.isEmpty() || !driver.isEmpty()) {
            p.gpus.append(driver.isEmpty() ? vendor : QStringLiteral("%1 (%2)").arg(vendor, driver));
        }
    }
    return p;
}

qint64 MaintenanceEngine::directorySize(const QString &path, const std::atomic_bool *cancelFlag)
{
    return AppPathResolver::computePathSize(path, nullptr, cancelFlag);
}

QPair<qint64, int> MaintenanceEngine::removePathContents(const QString &dirPath,
                                                         int minAgeDays,
                                                         bool dryRun,
                                                         const std::atomic_bool *cancelFlag)
{
    const QFileInfo rootInfo(dirPath);
    if (!rootInfo.exists() || !rootInfo.isDir() || rootInfo.isSymLink()) {
        return {0, 0};
    }

    const bool useCutoff = minAgeDays > 0;
    const qint64 cutoffSecs = useCutoff ? (QDateTime::currentSecsSinceEpoch() - static_cast<qint64>(minAgeDays) * 86400LL) : 0;

    qint64 freed = 0;
    int removed = 0;
    QStringList subdirs;

    QDirIterator it(dirPath,
                    QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            break;
        }
        const QString fp = it.next();
        struct stat st {};
        if (::lstat(QFile::encodeName(fp).constData(), &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            subdirs.append(fp);
            continue;
        }
        if (useCutoff && st.st_mtime > cutoffSecs) {
            continue;
        }
        const qint64 sz = S_ISLNK(st.st_mode) ? 0 : static_cast<qint64>(st.st_size);
        if (dryRun || QFile::remove(fp)) {
            freed += sz;
            removed++;
        }
    }

    // Remove emptied subdirectories deepest-first
    std::sort(subdirs.begin(), subdirs.end(), [](const QString &a, const QString &b) {
        return a.size() > b.size();
    });
    for (const QString &sd : subdirs) {
        if (!dryRun) {
            QDir().rmdir(sd);
        }
    }

    return {freed, removed};
}

void MaintenanceEngine::rollbackSectionDelta(MaintenanceSummary &summary, const MaintenanceSectionDelta &delta)
{
    summary.okCount = qMax(0, summary.okCount - delta.okCount);
    summary.warnCount = qMax(0, summary.warnCount - delta.warnCount);
    summary.critCount = qMax(0, summary.critCount - delta.critCount);
    summary.excludedCheckCount = qMax(0, summary.excludedCheckCount - delta.excludedCheckCount);
    summary.excludedLogCount = qMax(0, summary.excludedLogCount - delta.excludedLogCount);
    summary.excludedXbpsCount = qMax(0, summary.excludedXbpsCount - delta.excludedXbpsCount);

    for (auto it = delta.exclusionHits.constBegin(); it != delta.exclusionHits.constEnd(); ++it) {
        const int remaining = summary.exclusionHits.value(it.key(), 0) - it.value();
        if (remaining <= 0) {
            summary.exclusionHits.remove(it.key());
        } else {
            summary.exclusionHits[it.key()] = remaining;
        }
    }

    if (!delta.sectionTitle.isEmpty()) {
        QVector<MaintenanceSuppressedFinding> kept;
        kept.reserve(summary.suppressedFindings.size());
        for (const MaintenanceSuppressedFinding &sf : summary.suppressedFindings) {
            if (sf.section != delta.sectionTitle) {
                kept.append(sf);
            }
        }
        summary.suppressedFindings = std::move(kept);
    }

    summary.exclusionSampleLists.clear();
    for (const MaintenanceSuppressedFinding &sf : summary.suppressedFindings) {
        if (sf.exclusionId.isEmpty()) {
            continue;
        }
        const QString sample = MaintenanceDatabase::cleanDisplayLine(
            sf.scope == ExclusionScope::Check ? sf.rawText : sf.text);
        if (sample.isEmpty()) {
            continue;
        }
        QStringList &list = summary.exclusionSampleLists[sf.exclusionId];
        if (!list.contains(sample) && list.size() < 100) {
            list.append(sample);
        }
    }

    for (auto it = summary.exclusionSamples.begin(); it != summary.exclusionSamples.end();) {
        if (!summary.exclusionHits.contains(it.key())) {
            it = summary.exclusionSamples.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = summary.exclusionHits.constBegin(); it != summary.exclusionHits.constEnd(); ++it) {
        if (!summary.exclusionSamples.contains(it.key())) {
            const QStringList samples = summary.exclusionSampleLists.value(it.key());
            if (!samples.isEmpty()) {
                summary.exclusionSamples.insert(it.key(), samples.first());
            }
        }
    }
}

void MaintenanceEngine::classifyXbpsPkgdbOutput(const QStringList &lines,
                                                const MaintenanceDatabase &db,
                                                QStringList *realIssuesOut,
                                                QStringList *excludedLinesOut,
                                                QSet<QString> *excludedPkgsOut,
                                                QHash<QString, int> *hitsOut,
                                                QHash<QString, QString> *samplesOut,
                                                QStringList *excludedIdsOut)
{
    static const QRegularExpression summaryRe(QStringLiteral("^ERROR:\\s+([^:\\s]+):\\s+files check FAILED\\.?$"));
    static const QRegularExpression pkgErrRe(QStringLiteral("^ERROR:\\s+([^:\\s]+):"));

    QStringList realIssues;
    QStringList excludedLines;
    QStringList excludedIds;
    QSet<QString> excludedPkgs;
    QHash<QString, QString> pkgToExclId;
    QSet<QString> realIssuePkgs;
    QVector<QPair<QString, QString>> deferredSummaries;

    for (const QString &raw : lines) {
        const QString ln = raw.trimmed();
        if (ln.isEmpty()) {
            continue;
        }

        const QRegularExpressionMatch sumMatch = summaryRe.match(ln);
        if (sumMatch.hasMatch()) {
            deferredSummaries.append(qMakePair(sumMatch.captured(1), ln));
            continue;
        }

        if (const MaintenanceExclusion *excl = db.findMatchingExclusion(ExclusionScope::Xbps, ln)) {
            excludedLines.append(ln);
            excludedIds.append(excl->id);
            const QRegularExpressionMatch pm = pkgErrRe.match(ln);
            if (pm.hasMatch()) {
                excludedPkgs.insert(pm.captured(1));
                pkgToExclId.insert(pm.captured(1), excl->id);
            }
            if (hitsOut) {
                (*hitsOut)[excl->id] = hitsOut->value(excl->id, 0) + 1;
            }
            if (samplesOut && !samplesOut->contains(excl->id)) {
                samplesOut->insert(excl->id, ln);
            }
        } else {
            realIssues.append(ln);
            const QRegularExpressionMatch pm = pkgErrRe.match(ln);
            if (pm.hasMatch()) {
                realIssuePkgs.insert(pm.captured(1));
            }
        }
    }

    for (const auto &pair : deferredSummaries) {
        if (excludedPkgs.contains(pair.first) && !realIssuePkgs.contains(pair.first)) {
            excludedLines.append(pair.second);
            excludedIds.append(pkgToExclId.value(pair.first));
        } else {
            realIssues.append(pair.second);
        }
    }

    if (realIssuesOut) {
        *realIssuesOut = realIssues;
    }
    if (excludedLinesOut) {
        *excludedLinesOut = excludedLines;
    }
    if (excludedPkgsOut) {
        *excludedPkgsOut = excludedPkgs;
    }
    if (excludedIdsOut) {
        *excludedIdsOut = excludedIds;
    }
}

void MaintenanceEngine::analyzeLogBatch(const QString &source,
                                        const QStringList &lines,
                                        const QString &forceLevel,
                                        const MaintenanceDatabase &db,
                                        QHash<QString, QPair<QString, int>> &realErrs,
                                        QStringList &realErrOrder,
                                        QHash<QString, QPair<QString, int>> &realWarns,
                                        QStringList &realWarnOrder,
                                        int &suppressedTotal,
                                        QHash<QString, int> &hitsById,
                                        QHash<QString, QString> &samplesById,
                                        QVector<ExcludedLogItem> *excludedItemsOut)
{
    QHash<QString, int> excludedIndexByKey;
    if (excludedItemsOut) {
        for (int i = 0; i < excludedItemsOut->size(); ++i) {
            const auto &it = (*excludedItemsOut)[i];
            excludedIndexByKey.insert(it.exclusionId + QLatin1Char('|') + it.normLine, i);
        }
    }

    for (const QString &raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty()) {
            continue;
        }
        const QString norm = MaintenanceDatabase::normalizeLogLine(line);
        if (norm.isEmpty()) {
            continue;
        }

        // Only evaluate and count exclusions for lines that would actually be reported as WARN or CRIT.
        const bool isErr = (forceLevel == QLatin1String("err"))
            || line.contains(QStringLiteral(".err:"))
            || line.contains(QStringLiteral(".crit:"))
            || line.contains(QStringLiteral(".emerg:"))
            || line.contains(QStringLiteral(".alert:"))
            || (forceLevel.isEmpty() && isErrorLogLine(norm));
        const bool isWarn = !isErr
            && ((forceLevel == QLatin1String("warn"))
                || line.contains(QStringLiteral(".warn:"))
                || (forceLevel.isEmpty() && isWarnLogLine(norm)));

        if (!isErr && !isWarn) {
            continue;
        }

        const MaintenanceExclusion *excl = db.findMatchingExclusion(ExclusionScope::Log, line);
        if (!excl && norm != line) {
            excl = db.findMatchingExclusion(ExclusionScope::Log, norm);
        }
        if (excl) {
            suppressedTotal++;
            hitsById[excl->id] = hitsById.value(excl->id, 0) + 1;
            if (!samplesById.contains(excl->id)) {
                samplesById.insert(excl->id, QStringLiteral("[%1] %2").arg(source, line));
            }
            if (excludedItemsOut) {
                const QString key = excl->id + QLatin1Char('|') + norm;
                const int existingIdx = excludedIndexByKey.value(key, -1);
                if (existingIdx >= 0) {
                    (*excludedItemsOut)[existingIdx].count += 1;
                    if (isErr) {
                        (*excludedItemsOut)[existingIdx].originalLevel = MaintenanceLevel::Crit;
                    }
                } else {
                    ExcludedLogItem item;
                    item.source = source;
                    item.normLine = norm;
                    item.exclusionId = excl->id;
                    item.originalLevel = isErr ? MaintenanceLevel::Crit : MaintenanceLevel::Warn;
                    item.count = 1;
                    excludedIndexByKey.insert(key, excludedItemsOut->size());
                    excludedItemsOut->append(item);
                }
            }
            continue;
        }

        if (isErr) {
            if (!realErrs.contains(norm)) {
                realErrOrder.append(norm);
                realErrs.insert(norm, qMakePair(source, 1));
            } else {
                realErrs[norm].second += 1;
            }
        } else {
            if (!realWarns.contains(norm)) {
                realWarnOrder.append(norm);
                realWarns.insert(norm, qMakePair(source, 1));
            } else {
                realWarns[norm].second += 1;
            }
        }
    }
}

QStringList MaintenanceEngine::parseXbpsStreamLine(const QString &ln,
                                                   QSet<QString> &seenDownloads,
                                                   QSet<QString> &seenPlanned,
                                                   QStringList &plannedPkgs,
                                                   bool verbose)
{
    static const QRegularExpression tableRe(
        QStringLiteral("^(\\S+)\\s+(update|install|reinstall|remove|downgrade|configure|unpack|hold)\\s+(\\S+)\\s+(\\S+)(?:\\s+(\\S.*))?$"));
    static const QRegularExpression dlPkgRe(QStringLiteral("^([^\\s:]+\\.xbps):\\s*(.+)$"));
    static const QRegularExpression pkgPhaseRe(
        QStringLiteral("^([^\\s:]+):\\s+(updating to .+|installing .+|reinstalling .+|removing .+|unpacking .+|configuring .+|updated successfully\\.|installed successfully\\.|removed successfully\\.|reinstalled successfully\\.|configured successfully\\.)$"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression summaryRe(QStringLiteral("^\\d+\\s+downloaded,\\s+\\d+\\s+installed,\\s+\\d+\\s+updated\\b"));
    static const QRegularExpression repodataNoiseRe(QStringLiteral("repodata:|\\[avg rate:"));

    QStringList out;
    const QRegularExpressionMatch m = tableRe.match(ln);
    if (m.hasMatch()) {
        const QString name = m.captured(1);
        const QString action = m.captured(2);
        const QString curVer = m.captured(3);
        const QString newVer = m.captured(4);
        const QString sizeClean = m.captured(5).trimmed();
        const QString sizePart = (!sizeClean.isEmpty() && sizeClean != QLatin1String("-"))
            ? (QStringLiteral(", ") + sizeClean)
            : QString();
        QString msg;
        if (action == QLatin1String("update") || action == QLatin1String("downgrade")) {
            msg = QStringLiteral("%1: %2 → %3 (%4%5)").arg(name, curVer, newVer, action, sizePart);
        } else if (action == QLatin1String("install") || action == QLatin1String("reinstall")) {
            const QString ver = (newVer != QLatin1String("-")) ? newVer : curVer;
            msg = QStringLiteral("%1: %2 (%3%4)").arg(name, ver, action, sizePart);
        } else if (action == QLatin1String("remove")) {
            msg = QStringLiteral("%1: %2 (remove)").arg(name, curVer);
        } else {
            msg = QStringLiteral("%1: %2 (%3 → %4%5)").arg(name, action, curVer, newVer, sizePart);
        }
        if (!seenPlanned.contains(name)) {
            seenPlanned.insert(name);
            plannedPkgs.append(name);
        }
        out.append(msg);
        return out;
    }

    if (ln.startsWith(QStringLiteral("Size to download:"))) {
        out.append(ln.simplified());
        return out;
    }

    const QRegularExpressionMatch dm = dlPkgRe.match(ln);
    if (dm.hasMatch()) {
        const QString pkgFile = dm.captured(1);
        const QString rest = dm.captured(2);
        if (!seenDownloads.contains(pkgFile)) {
            seenDownloads.insert(pkgFile);
            const QString stem = pkgFile.left(pkgFile.size() - 5);
            const QStringList tokens = rest.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
            const QString suffix = tokens.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(tokens.first());
            out.append(QStringLiteral("Downloading %1%2").arg(stem, suffix));
        }
        return out;
    }

    if (pkgPhaseRe.match(ln).hasMatch() || summaryRe.match(ln).hasMatch()
        || ln.startsWith(QStringLiteral("ERROR:")) || ln.startsWith(QStringLiteral("WARNING:"))
        || ln.contains(QStringLiteral("must be updated"), Qt::CaseInsensitive)) {
        out.append(ln);
        return out;
    }

    if (verbose && !repodataNoiseRe.match(ln).hasMatch()) {
        out.append(ln);
    }
    return out;
}

QStringList MaintenanceEngine::parseFlatpakStreamLine(const QString &ln,
                                                      QHash<QString, QPair<QString, QString>> &opsMap,
                                                      QSet<QString> &emittedPlan,
                                                      QSet<QString> &emittedProgress,
                                                      QSet<QString> &emittedDone,
                                                      bool verbose)
{
    static const QRegularExpression tableRowRe(
        QStringLiteral("^(\\d+)\\.\\s+(?:\\[([^\\]]*)\\]\\s+)?(\\S+)\\s+(\\S+)\\s+([iurd])\\s+(\\S+)(?:\\s+(.*))?$"));
    static const QRegularExpression progressRe(
        QStringLiteral("^(Updating|Installing|Uninstalling|Removing|Downgrading)\\s+(\\d+)/(\\d+)(?:…|\\.\\.\\.)?(?:\\s+(\\d+%))?"));
    static const QRegularExpression headerRe(QStringLiteral("^ID\\s+Branch\\s+Op\\b"));
    static const QRegularExpression spinnerRe(QStringLiteral("^[⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏█▓▒░─━\\s\\d%/.KMGB]+$"));

    QStringList out;
    const QString low = ln.toLower();
    if (low.startsWith(QStringLiteral("looking for updates")) || low == QLatin1String("nothing to do.")
        || headerRe.match(ln).hasMatch()) {
        return out;
    }

    const QRegularExpressionMatch rm = tableRowRe.match(ln);
    if (rm.hasMatch()) {
        const QString idx = rm.captured(1);
        const QString mark = rm.captured(2).trimmed();
        const QString appId = rm.captured(3);
        const QString branch = rm.captured(4);
        const QString opCode = rm.captured(5);
        const QString dlClean = rm.captured(7).simplified();
        QString opWord = opCode;
        if (opCode == QLatin1String("u")) opWord = QStringLiteral("update");
        else if (opCode == QLatin1String("i")) opWord = QStringLiteral("install");
        else if (opCode == QLatin1String("r")) opWord = QStringLiteral("remove");
        else if (opCode == QLatin1String("d")) opWord = QStringLiteral("downgrade");

        opsMap.insert(idx, qMakePair(appId, branch));
        const QString dlPart = dlClean.isEmpty() ? QString() : (QStringLiteral(", ") + dlClean);
        if (!mark.isEmpty()) {
            if (!emittedDone.contains(idx)) {
                emittedDone.insert(idx);
                out.append(QStringLiteral("[%1] %2 (%3, %4%5)").arg(mark, appId, branch, opWord, dlPart));
            }
        } else if (!emittedPlan.contains(idx)) {
            emittedPlan.insert(idx);
            out.append(QStringLiteral("[%1] %2 (%3, %4%5)").arg(idx, appId, branch, opWord, dlPart));
        }
        return out;
    }

    const QRegularExpressionMatch pm = progressRe.match(ln);
    if (pm.hasMatch()) {
        const QString verb = pm.captured(1);
        const QString idx = pm.captured(2);
        const QString total = pm.captured(3);
        const QString key = QStringLiteral("%1:%2/%3").arg(verb, idx, total);
        if (!emittedProgress.contains(key)) {
            emittedProgress.insert(key);
            if (opsMap.contains(idx)) {
                const auto pair = opsMap.value(idx);
                out.append(QStringLiteral("%1 %2/%3: %4 (%5)…").arg(verb, idx, total, pair.first, pair.second));
            } else {
                out.append(QStringLiteral("%1 %2/%3…").arg(verb, idx, total));
            }
        }
        return out;
    }

    if (ln == QLatin1String("Updates complete.") || ln == QLatin1String("Changes complete.")
        || ln.startsWith(QStringLiteral("Info:")) || ln.startsWith(QStringLiteral("Warning:"))
        || ln.startsWith(QStringLiteral("Error:")) || ln.startsWith(QStringLiteral("error:"))
        || ln.startsWith(QStringLiteral("warning:"))) {
        out.append(ln);
        return out;
    }

    if (verbose && !spinnerRe.match(ln).hasMatch()) {
        out.append(ln);
    }
    return out;
}

MaintenanceEngine::PsiMetric MaintenanceEngine::parsePsiMetrics(const QString &content)
{
    PsiMetric m;
    if (content.trimmed().isEmpty()) {
        return m;
    }
    static const QRegularExpression avgRe(
        QStringLiteral("avg10=([\\d.]+)\\s+avg60=([\\d.]+)\\s+avg300=([\\d.]+)"));
    for (const QString &raw : content.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString ln = raw.trimmed();
        const QRegularExpressionMatch match = avgRe.match(ln);
        if (!match.hasMatch()) {
            continue;
        }
        bool ok10 = false, ok60 = false, ok300 = false;
        const double a10 = match.captured(1).toDouble(&ok10);
        const double a60 = match.captured(2).toDouble(&ok60);
        const double a300 = match.captured(3).toDouble(&ok300);
        if (!ok10 || !ok60 || !ok300) {
            continue;
        }
        if (ln.startsWith(QStringLiteral("some "))) {
            m.someAvg10 = a10;
            m.someAvg60 = a60;
            m.someAvg300 = a300;
            m.valid = true;
        } else if (ln.startsWith(QStringLiteral("full "))) {
            m.fullAvg10 = a10;
            m.fullAvg60 = a60;
            m.fullAvg300 = a300;
            m.hasFull = true;
            m.valid = true;
        }
    }
    return m;
}

MaintenanceEngine::DiskSmartReport MaintenanceEngine::parseSmartctlJson(const QString &jsonText,
                                                                        const QString &diskPath)
{
    DiskSmartReport r;
    r.diskPath = diskPath;

    QJsonParseError err {};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return r;
    }
    const QJsonObject root = doc.object();

    r.model = root.value(QStringLiteral("model_name")).toString().trimmed();
    if (root.value(QStringLiteral("device")).isObject()) {
        r.protocol = root.value(QStringLiteral("device")).toObject().value(QStringLiteral("protocol")).toString().trimmed();
    }

    bool sawUsefulData = false;
    if (root.value(QStringLiteral("smart_status")).isObject()) {
        const QJsonObject ss = root.value(QStringLiteral("smart_status")).toObject();
        if (ss.contains(QStringLiteral("passed"))) {
            r.hasSmartStatus = true;
            r.passed = ss.value(QStringLiteral("passed")).toBool(true);
            sawUsefulData = true;
        }
    }

    if (root.value(QStringLiteral("temperature")).isObject()) {
        const QJsonObject tObj = root.value(QStringLiteral("temperature")).toObject();
        if (tObj.contains(QStringLiteral("current"))) {
            r.temperatureC = tObj.value(QStringLiteral("current")).toInt(-1);
            if (r.temperatureC >= 0) {
                sawUsefulData = true;
            }
        }
    }

    if (root.value(QStringLiteral("power_on_time")).isObject()) {
        const QJsonObject po = root.value(QStringLiteral("power_on_time")).toObject();
        if (po.contains(QStringLiteral("hours"))) {
            r.powerOnHours = static_cast<qint64>(po.value(QStringLiteral("hours")).toDouble(-1.0));
        }
    }

    if (root.value(QStringLiteral("nvme_smart_health_information_log")).isObject()) {
        const QJsonObject nv = root.value(QStringLiteral("nvme_smart_health_information_log")).toObject();
        if (r.protocol.isEmpty()) {
            r.protocol = QStringLiteral("NVMe");
        }
        if (nv.contains(QStringLiteral("critical_warning"))) {
            r.criticalWarning = nv.value(QStringLiteral("critical_warning")).toInt(0);
            sawUsefulData = true;
        }
        if (r.temperatureC < 0 && nv.contains(QStringLiteral("temperature"))) {
            const int t = nv.value(QStringLiteral("temperature")).toInt(-1);
            r.temperatureC = (t > 200) ? (t - 273) : t;
            sawUsefulData = true;
        }
        if (nv.contains(QStringLiteral("available_spare"))) {
            r.availableSpare = nv.value(QStringLiteral("available_spare")).toInt(-1);
            sawUsefulData = true;
        }
        if (nv.contains(QStringLiteral("available_spare_threshold"))) {
            r.availableSpareThreshold = nv.value(QStringLiteral("available_spare_threshold")).toInt(-1);
        }
        if (nv.contains(QStringLiteral("percentage_used"))) {
            r.percentageUsed = nv.value(QStringLiteral("percentage_used")).toInt(-1);
            sawUsefulData = true;
        }
        if (nv.contains(QStringLiteral("media_errors"))) {
            r.mediaErrors = static_cast<qint64>(nv.value(QStringLiteral("media_errors")).toDouble(0.0));
            sawUsefulData = true;
        }
        if (r.powerOnHours < 0 && nv.contains(QStringLiteral("power_on_hours"))) {
            r.powerOnHours = static_cast<qint64>(nv.value(QStringLiteral("power_on_hours")).toDouble(-1.0));
        }
    }

    if (root.value(QStringLiteral("ata_smart_attributes")).isObject()) {
        const QJsonArray table = root.value(QStringLiteral("ata_smart_attributes")).toObject().value(QStringLiteral("table")).toArray();
        if (!table.isEmpty()) {
            sawUsefulData = true;
        }
        for (const QJsonValue &v : table) {
            const QJsonObject attr = v.toObject();
            const int id = attr.value(QStringLiteral("id")).toInt(-1);
            const QString name = attr.value(QStringLiteral("name")).toString();
            const int normVal = attr.value(QStringLiteral("value")).toInt(-1);
            const qint64 rawVal = static_cast<qint64>(attr.value(QStringLiteral("raw")).toObject().value(QStringLiteral("value")).toDouble(0.0));
            if (id == 5) {
                r.reallocatedSectors = rawVal;
            } else if (id == 197) {
                r.pendingSectors = rawVal;
            } else if (id == 198) {
                r.uncorrectableSectors = rawVal;
            } else if (r.percentageUsed < 0 && (id == 177 || id == 231 || id == 233)) {
                if (name.contains(QStringLiteral("Used"), Qt::CaseInsensitive) && rawVal >= 0 && rawVal <= 255) {
                    r.percentageUsed = static_cast<int>(rawVal);
                } else if (normVal >= 0 && normVal <= 100
                           && (name.contains(QStringLiteral("Life"), Qt::CaseInsensitive)
                               || name.contains(QStringLiteral("Wear"), Qt::CaseInsensitive))) {
                    r.percentageUsed = 100 - normVal;
                }
            }
        }
    }

    r.valid = sawUsefulData;
    return r;
}

MaintenanceEngine::DiskSmartReport MaintenanceEngine::parseNvmeSmartLogJson(const QString &jsonText,
                                                                            const QString &diskPath)
{
    DiskSmartReport r;
    r.diskPath = diskPath;
    r.protocol = QStringLiteral("NVMe");

    QJsonParseError err {};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return r;
    }
    const QJsonObject root = doc.object();
    if (!root.contains(QStringLiteral("percent_used"))
        && !root.contains(QStringLiteral("avail_spare"))
        && !root.contains(QStringLiteral("temperature"))
        && !root.contains(QStringLiteral("critical_warning"))) {
        return r;
    }

    r.criticalWarning = root.value(QStringLiteral("critical_warning")).toInt(0);
    if (root.contains(QStringLiteral("temperature"))) {
        const int t = root.value(QStringLiteral("temperature")).toInt(-1);
        r.temperatureC = (t > 200) ? (t - 273) : t;
    }
    if (root.contains(QStringLiteral("avail_spare"))) {
        r.availableSpare = root.value(QStringLiteral("avail_spare")).toInt(-1);
    }
    if (root.contains(QStringLiteral("spare_thresh"))) {
        r.availableSpareThreshold = root.value(QStringLiteral("spare_thresh")).toInt(-1);
    }
    if (root.contains(QStringLiteral("percent_used"))) {
        r.percentageUsed = root.value(QStringLiteral("percent_used")).toInt(-1);
    }
    if (root.contains(QStringLiteral("media_errors"))) {
        r.mediaErrors = static_cast<qint64>(root.value(QStringLiteral("media_errors")).toDouble(0.0));
    }
    if (root.contains(QStringLiteral("power_on_hours"))) {
        r.powerOnHours = static_cast<qint64>(root.value(QStringLiteral("power_on_hours")).toDouble(-1.0));
    }
    r.hasSmartStatus = true;
    r.passed = (r.criticalWarning == 0 && r.mediaErrors == 0
                && (r.availableSpare < 0 || r.availableSpareThreshold < 0 || r.availableSpare > r.availableSpareThreshold));
    r.valid = true;
    return r;
}

MaintenanceEngine::FstabValidationResult MaintenanceEngine::validateFstabContent(
    const QString &fstabContent,
    const QSet<QString> &existingUuids,
    const QSet<QString> &existingPartUuids,
    const QSet<QString> &existingLabels,
    const QSet<QString> &existingPartLabels,
    const std::function<bool(const QString &)> &pathExistsFn)
{
    FstabValidationResult res;
    static const QSet<QString> virtualFs = {
        QStringLiteral("tmpfs"), QStringLiteral("proc"), QStringLiteral("sysfs"),
        QStringLiteral("devpts"), QStringLiteral("devtmpfs"), QStringLiteral("cgroup"),
        QStringLiteral("cgroup2"), QStringLiteral("debugfs"), QStringLiteral("tracefs"),
        QStringLiteral("securityfs"), QStringLiteral("pstore"), QStringLiteral("efivarfs"),
        QStringLiteral("hugetlbfs"), QStringLiteral("mqueue"), QStringLiteral("ramfs"),
        QStringLiteral("overlay"), QStringLiteral("nfs"), QStringLiteral("nfs4"),
        QStringLiteral("cifs"), QStringLiteral("smb3"), QStringLiteral("sshfs"),
        QStringLiteral("virtiofs"), QStringLiteral("9p"), QStringLiteral("autofs"),
        QStringLiteral("binfmt_misc"), QStringLiteral("configfs"), QStringLiteral("fusectl"),
        QStringLiteral("none"), QStringLiteral("ignore"),
    };
    static const QRegularExpression wsRe(QStringLiteral("\\s+"));

    auto unquote = [](QString v) {
        v = v.trimmed();
        if (v.size() >= 2
            && ((v.startsWith(QLatin1Char('"')) && v.endsWith(QLatin1Char('"')))
                || (v.startsWith(QLatin1Char('\'')) && v.endsWith(QLatin1Char('\''))))) {
            return v.mid(1, v.size() - 2);
        }
        return v;
    };

    QSet<QString> seenMounts;
    const QStringList lines = fstabContent.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        const int lineNo = i + 1;
        QString ln = lines[i].trimmed();
        if (ln.isEmpty() || ln.startsWith(QLatin1Char('#'))) {
            continue;
        }
        const int hashIdx = ln.indexOf(QLatin1Char('#'));
        if (hashIdx >= 0) {
            ln = ln.left(hashIdx).trimmed();
            if (ln.isEmpty()) {
                continue;
            }
        }
        ++res.totalEntries;

        const QStringList cols = ln.split(wsRe, Qt::SkipEmptyParts);
        if (cols.size() < 4 || cols.size() > 6) {
            res.issues.append({
                FstabCheckIssue::Warn,
                lineNo,
                cols.size() >= 2 ? cols[1] : QString(),
                cols.isEmpty() ? QString() : cols[0],
                QCoreApplication::translate("MaintenanceEngine", "/etc/fstab line %1 has unexpected column count (%2): %3")
                    .arg(lineNo)
                    .arg(cols.size())
                    .arg(ln),
            });
            continue;
        }

        const QString &devSpec = cols[0];
        const QString &mountPt = cols[1];
        const QString fsType = cols[2].toLower();
        const QStringList optList = cols[3].split(QLatin1Char(','), Qt::SkipEmptyParts);

        const bool isNoAuto = optList.contains(QStringLiteral("noauto"));
        const bool isNoFail = optList.contains(QStringLiteral("nofail"));
        const bool isBind = optList.contains(QStringLiteral("bind")) || optList.contains(QStringLiteral("rbind"));

        if (mountPt != QLatin1String("none") && mountPt != QLatin1String("swap")) {
            if (seenMounts.contains(mountPt)) {
                res.issues.append({
                    FstabCheckIssue::Warn,
                    lineNo,
                    mountPt,
                    devSpec,
                    QCoreApplication::translate("MaintenanceEngine", "/etc/fstab line %1 defines duplicate mount point '%2'")
                        .arg(lineNo)
                        .arg(mountPt),
                });
            } else {
                seenMounts.insert(mountPt);
            }
        }

        if (isNoAuto) {
            continue;
        }
        if (!isBind && (virtualFs.contains(fsType) || fsType.startsWith(QStringLiteral("fuse."))
                        || devSpec.startsWith(QStringLiteral("//")) || devSpec.contains(QStringLiteral(":/")))) {
            continue;
        }

        bool checked = false;
        bool exists = true;
        if (devSpec.startsWith(QStringLiteral("UUID="), Qt::CaseInsensitive)) {
            checked = true;
            const QString val = unquote(devSpec.mid(5));
            exists = existingUuids.contains(val);
        } else if (devSpec.startsWith(QStringLiteral("PARTUUID="), Qt::CaseInsensitive)) {
            checked = true;
            const QString val = unquote(devSpec.mid(9));
            exists = existingPartUuids.contains(val);
        } else if (devSpec.startsWith(QStringLiteral("LABEL="), Qt::CaseInsensitive)) {
            checked = true;
            const QString val = unquote(devSpec.mid(6));
            QString escaped = val;
            escaped.replace(QStringLiteral("\\040"), QStringLiteral("\\x20"));
            escaped.replace(QLatin1Char(' '), QStringLiteral("\\x20"));
            exists = existingLabels.contains(val) || existingLabels.contains(escaped);
        } else if (devSpec.startsWith(QStringLiteral("PARTLABEL="), Qt::CaseInsensitive)) {
            checked = true;
            const QString val = unquote(devSpec.mid(10));
            QString escaped = val;
            escaped.replace(QStringLiteral("\\040"), QStringLiteral("\\x20"));
            escaped.replace(QLatin1Char(' '), QStringLiteral("\\x20"));
            exists = existingPartLabels.contains(val) || existingPartLabels.contains(escaped);
        } else if (devSpec.startsWith(QStringLiteral("/dev/")) || (isBind && devSpec.startsWith(QLatin1Char('/')))) {
            checked = true;
            exists = pathExistsFn ? pathExistsFn(devSpec) : true;
        }

        if (!checked) {
            continue;
        }
        if (exists) {
            ++res.verifiedDeviceEntries;
        } else if (isNoFail) {
            res.issues.append({
                FstabCheckIssue::Info,
                lineNo,
                mountPt,
                devSpec,
                QCoreApplication::translate("MaintenanceEngine", "/etc/fstab line %1 (%2): optional 'nofail' device %3 not currently attached")
                    .arg(lineNo)
                    .arg(mountPt, devSpec),
            });
        } else {
            res.issues.append({
                FstabCheckIssue::Crit,
                lineNo,
                mountPt,
                devSpec,
                QCoreApplication::translate("MaintenanceEngine", "/etc/fstab line %1 (%2) references missing device %3 — may fail to boot into emergency shell")
                    .arg(lineNo)
                    .arg(mountPt, devSpec),
            });
        }
    }
    return res;
}

QVector<MaintenanceEngine::XbpsAlternativeGroup> MaintenanceEngine::parseXbpsAlternatives(const QString &output)
{
    QVector<XbpsAlternativeGroup> groups;
    int currentIdx = -1;
    bool inCurrentProvider = false;

    for (const QString &raw : output.split(QLatin1Char('\n'))) {
        if (raw.trimmed().isEmpty()) {
            continue;
        }
        if (!raw.startsWith(QLatin1Char(' ')) && !raw.startsWith(QLatin1Char('\t'))) {
            XbpsAlternativeGroup g;
            g.groupName = raw.trimmed();
            groups.append(g);
            currentIdx = groups.size() - 1;
            inCurrentProvider = false;
        } else if (currentIdx >= 0 && raw.startsWith(QStringLiteral(" - ")) && !raw.startsWith(QStringLiteral("  - "))) {
            const QString prov = raw.mid(3).trimmed();
            if (prov.endsWith(QStringLiteral("(current)"))) {
                groups[currentIdx].currentProvider = prov.left(prov.size() - 9).trimmed();
                inCurrentProvider = true;
            } else {
                inCurrentProvider = false;
            }
        } else if (currentIdx >= 0 && inCurrentProvider && raw.startsWith(QStringLiteral("  - "))) {
            const QString spec = raw.mid(4).trimmed();
            const int colon = spec.indexOf(QLatin1Char(':'));
            if (colon > 0 && colon + 1 < spec.size()) {
                const QString linkSpec = spec.left(colon).trimmed();
                const QString targetPath = spec.mid(colon + 1).trimmed();
                const QString resolvedLink = linkSpec.startsWith(QLatin1Char('/'))
                    ? linkSpec
                    : QFileInfo(targetPath).dir().filePath(linkSpec);
                groups[currentIdx].links.append({resolvedLink, targetPath});
            }
        }
    }
    return groups;
}

QVector<MaintenanceEngine::XbpsPendingUpdate> MaintenanceEngine::parseXbpsPendingUpdates(const QString &output)
{
    QVector<XbpsPendingUpdate> out;
    static const QSet<QString> validActions = {
        QStringLiteral("update"),
        QStringLiteral("install"),
        QStringLiteral("reinstall"),
        QStringLiteral("downgrade"),
        QStringLiteral("remove"),
    };
    for (const QString &raw : output.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString ln = raw.trimmed();
        if (ln.isEmpty() || ln.startsWith(QStringLiteral("[*]"))) {
            continue;
        }
        const QStringList cols = ln.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (cols.size() >= 4 && validActions.contains(cols[1]) && cols[0].contains(QLatin1Char('-'))) {
            XbpsPendingUpdate item;
            item.pkgver = cols[0];
            item.action = cols[1];
            if (cols.size() >= 6) {
                bool okDl = false;
                const qint64 dl = cols[5].toLongLong(&okDl);
                if (okDl && dl >= 0) {
                    item.downloadBytes = dl;
                }
            }
            out.append(item);
        }
    }
    return out;
}

QStringList MaintenanceEngine::parseFlatpakPendingUpdates(const QString &output)
{
    static const QRegularExpression wsRe(QStringLiteral("\\s+"));
    QStringList out;
    for (const QString &raw : output.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString ln = raw.trimmed();
        if (ln.isEmpty()) {
            continue;
        }
        const QStringList cols = ln.split(wsRe, Qt::SkipEmptyParts);
        if (cols.isEmpty()) {
            continue;
        }
        const QString appId = cols[0];
        if (appId.compare(QStringLiteral("Application"), Qt::CaseInsensitive) == 0
            || appId.compare(QStringLiteral("ID"), Qt::CaseInsensitive) == 0) {
            continue;
        }
        if (cols.size() >= 2 && !cols[1].isEmpty()) {
            out.append(QStringLiteral("%1 (%2)").arg(appId, cols[1]));
        } else {
            out.append(appId);
        }
    }
    return out;
}

MaintenanceEngine::VulkanSummaryInfo MaintenanceEngine::parseVulkanInfoSummary(const QString &output)
{
    VulkanSummaryInfo info;
    static const QRegularExpression instVerRe(QStringLiteral("^Vulkan Instance Version:\\s*(\\S+)"));
    static const QRegularExpression gpuHeaderRe(QStringLiteral("^GPU\\d+:"));
    static const QRegularExpression kvRe(QStringLiteral("^\\s*([A-Za-z0-9_]+)\\s*=\\s*(.+)$"));

    int curIdx = -1;
    for (const QString &raw : output.split(QLatin1Char('\n'))) {
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty()) {
            continue;
        }
        const QRegularExpressionMatch ivm = instVerRe.match(trimmed);
        if (ivm.hasMatch()) {
            info.instanceVersion = ivm.captured(1);
            info.valid = true;
            continue;
        }
        if (gpuHeaderRe.match(trimmed).hasMatch()) {
            info.devices.append(VulkanDeviceInfo{});
            curIdx = info.devices.size() - 1;
            continue;
        }
        if (curIdx >= 0) {
            const QRegularExpressionMatch kvm = kvRe.match(raw);
            if (kvm.hasMatch()) {
                const QString key = kvm.captured(1);
                const QString val = kvm.captured(2).trimmed();
                VulkanDeviceInfo &dev = info.devices[curIdx];
                if (key == QLatin1String("deviceName")) {
                    dev.name = val;
                    info.valid = true;
                } else if (key == QLatin1String("driverInfo")) {
                    dev.driverInfo = val;
                } else if (key == QLatin1String("deviceType")) {
                    dev.deviceType = val;
                }
            }
        }
    }

    QVector<VulkanDeviceInfo> cleaned;
    cleaned.reserve(info.devices.size());
    for (VulkanDeviceInfo &d : info.devices) {
        if (d.name.isEmpty()) {
            continue;
        }
        d.isSoftware = d.deviceType.contains(QStringLiteral("CPU"), Qt::CaseInsensitive)
            || d.name.contains(QStringLiteral("llvmpipe"), Qt::CaseInsensitive)
            || d.name.contains(QStringLiteral("lavapipe"), Qt::CaseInsensitive)
            || d.name.contains(QStringLiteral("swiftshader"), Qt::CaseInsensitive);
        cleaned.append(d);
    }
    info.devices = std::move(cleaned);
    return info;
}

MaintenanceEngine::VaApiSummaryInfo MaintenanceEngine::parseVaInfoOutput(const QString &output)
{
    VaApiSummaryInfo info;
    static const QRegularExpression drvRe(QStringLiteral("Driver version:\\s*(.+)$"),
                                          QRegularExpression::CaseInsensitiveOption);
    for (const QString &raw : output.split(QLatin1Char('\n'))) {
        const QString ln = raw.trimmed();
        if (ln.isEmpty()) {
            continue;
        }
        const QRegularExpressionMatch dm = drvRe.match(ln);
        if (dm.hasMatch()) {
            info.driverVersion = dm.captured(1).trimmed();
            info.valid = true;
            continue;
        }
        if (ln.contains(QStringLiteral("VAProfile")) && ln.contains(QStringLiteral("VAEntrypointVLD"))) {
            info.valid = true;
            ++info.decodeProfileCount;
            if (ln.contains(QStringLiteral("VAProfileH264"), Qt::CaseInsensitive)) {
                info.hasH264 = true;
            } else if (ln.contains(QStringLiteral("VAProfileHEVC"), Qt::CaseInsensitive)) {
                info.hasHevc = true;
            } else if (ln.contains(QStringLiteral("VAProfileVP9"), Qt::CaseInsensitive)) {
                info.hasVp9 = true;
            } else if (ln.contains(QStringLiteral("VAProfileAV1"), Qt::CaseInsensitive)) {
                info.hasAv1 = true;
            }
        }
    }
    return info;
}

QStringList MaintenanceEngine::selectOldKernelsToPurge(const QStringList &vkpurgeKernels,
                                                       bool keepNewestFallback)
{
    QStringList sorted;
    QSet<QString> seen;
    for (const QString &raw : vkpurgeKernels) {
        const QString k = raw.trimmed();
        if (!k.isEmpty() && !seen.contains(k)) {
            seen.insert(k);
            sorted.append(k);
        }
    }
    std::sort(sorted.begin(), sorted.end(), [](const QString &a, const QString &b) {
        return compareKernelVersionStrings(a, b) < 0;
    });
    if (!keepNewestFallback) {
        return sorted;
    }
    if (sorted.size() <= 1) {
        return {};
    }
    return sorted.mid(0, sorted.size() - 1);
}

QVector<MaintenanceEngine::SafeAppCacheTarget> MaintenanceEngine::collectSafeDesktopAppCaches(
    const QString &homeDir,
    const QSet<QString> &runningComms,
    const QStringList &runningCmdlines,
    QStringList *skippedRunningOut)
{
    QVector<SafeAppCacheTarget> results;
    const QString home = QDir::cleanPath(homeDir);
    if (home.isEmpty()) {
        return results;
    }

    auto appendIfCleanable = [&](const QString &appName,
                                 const QStringList &exactComms,
                                 const QStringList &argvTokens,
                                 const QStringList &candidateDirs) {
        QStringList existingDirs;
        qint64 totalBytes = 0;
        for (const QString &dirPath : candidateDirs) {
            const QFileInfo fi(dirPath);
            if (!fi.exists() || fi.isSymLink() || !fi.isDir()) {
                continue;
            }
            const qint64 sz = directorySize(dirPath);
            if (sz > 0) {
                existingDirs.append(dirPath);
                totalBytes += sz;
            }
        }
        if (existingDirs.isEmpty() || totalBytes < 1024LL * 1024LL) {
            return;
        }
        if (isAppProcessRunning(runningComms, runningCmdlines, exactComms, argvTokens)) {
            if (skippedRunningOut && !skippedRunningOut->contains(appName)) {
                skippedRunningOut->append(appName);
            }
            return;
        }
        results.append({appName, existingDirs, totalBytes});
    };

    // 1. Mozilla-family browsers (profile-scoped strictly regenerable caches only)
    struct MozillaSpec {
        QString name;
        QString cacheRootRel;
        QStringList comms;
        QStringList tokens;
    };
    const QVector<MozillaSpec> mozillaSpecs = {
        {QStringLiteral("Firefox"),
         QStringLiteral("/.cache/mozilla/firefox"),
         {QStringLiteral("firefox"), QStringLiteral("firefox-bin"), QStringLiteral("firefox-esr")},
         {QStringLiteral("firefox"), QStringLiteral("firefox-bin"), QStringLiteral("firefox-esr"), QStringLiteral("org.mozilla.firefox")}},
        {QStringLiteral("LibreWolf"),
         QStringLiteral("/.cache/librewolf"),
         {QStringLiteral("librewolf"), QStringLiteral("librewolf-bin")},
         {QStringLiteral("librewolf"), QStringLiteral("librewolf-bin"), QStringLiteral("io.gitlab.librewolf-community")}},
        {QStringLiteral("Waterfox"),
         QStringLiteral("/.cache/waterfox"),
         {QStringLiteral("waterfox"), QStringLiteral("waterfox-bin")},
         {QStringLiteral("waterfox"), QStringLiteral("waterfox-bin")}},
        {QStringLiteral("Zen Browser"),
         QStringLiteral("/.cache/zen"),
         {QStringLiteral("zen-bin"), QStringLiteral("zen")},
         {QStringLiteral("zen-bin"), QStringLiteral("zen-browser"), QStringLiteral("app.zen_browser.zen")}},
    };
    static const QStringList mozillaCacheSubs = {
        QStringLiteral("cache2"),
        QStringLiteral("startupCache"),
        QStringLiteral("thumbnails"),
        QStringLiteral("shader-cache"),
    };
    for (const MozillaSpec &spec : mozillaSpecs) {
        const QDir root(home + spec.cacheRootRel);
        if (!root.exists()) {
            continue;
        }
        QStringList dirs;
        for (const QString &prof : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            const QString profPath = root.filePath(prof);
            for (const QString &sub : mozillaCacheSubs) {
                dirs.append(profPath + QLatin1Char('/') + sub);
            }
        }
        appendIfCleanable(spec.name, spec.comms, spec.tokens, dirs);
    }

    // 2. Chromium-family browsers (strictly ~/.cache/* regenerable caches only)
    struct ChromiumSpec {
        QString name;
        QString cacheRootRel;
        QStringList comms;
        QStringList tokens;
    };
    const QVector<ChromiumSpec> chromiumSpecs = {
        {QStringLiteral("Google Chrome"),
         QStringLiteral("/.cache/google-chrome"),
         {QStringLiteral("chrome")},
         {QStringLiteral("google-chrome"), QStringLiteral("google-chrome-stable"), QStringLiteral("chrome")}},
        {QStringLiteral("Chromium"),
         QStringLiteral("/.cache/chromium"),
         {QStringLiteral("chromium"), QStringLiteral("chromium-browser")},
         {QStringLiteral("chromium"), QStringLiteral("chromium-browser")}},
        {QStringLiteral("Brave"),
         QStringLiteral("/.cache/BraveSoftware/Brave-Browser"),
         {QStringLiteral("brave")},
         {QStringLiteral("brave"), QStringLiteral("brave-browser")}},
        {QStringLiteral("Vivaldi"),
         QStringLiteral("/.cache/vivaldi"),
         {QStringLiteral("vivaldi-bin"), QStringLiteral("vivaldi")},
         {QStringLiteral("vivaldi-bin"), QStringLiteral("vivaldi")}},
    };
    static const QStringList chromiumRootSubs = {
        QStringLiteral("GrShaderCache"),
        QStringLiteral("GraphiteDawnCache"),
        QStringLiteral("ShaderCache"),
    };
    static const QStringList chromiumProfSubs = {
        QStringLiteral("Cache"),
        QStringLiteral("Code Cache"),
    };
    for (const ChromiumSpec &spec : chromiumSpecs) {
        const QDir root(home + spec.cacheRootRel);
        if (!root.exists()) {
            continue;
        }
        QStringList dirs;
        for (const QString &rSub : chromiumRootSubs) {
            dirs.append(root.filePath(rSub));
        }
        for (const QString &entry : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            if (chromiumRootSubs.contains(entry)) {
                continue;
            }
            const QString profPath = root.filePath(entry);
            for (const QString &pSub : chromiumProfSubs) {
                dirs.append(profPath + QLatin1Char('/') + pSub);
            }
        }
        appendIfCleanable(spec.name, spec.comms, spec.tokens, dirs);
    }

    // 3. Native Electron & Desktop apps (strictly cache-only folders, never Local Storage/Cookies/IndexedDB)
    struct ElectronSpec {
        QString name;
        QString baseRel;
        QStringList subdirs;
        QStringList comms;
        QStringList tokens;
    };
    static const QStringList standardElectronSubs = {
        QStringLiteral("Cache"),
        QStringLiteral("Code Cache"),
        QStringLiteral("GPUCache"),
        QStringLiteral("DawnGraphiteCache"),
        QStringLiteral("DawnWebGPUCache"),
    };
    static const QStringList vscodeElectronSubs = {
        QStringLiteral("Cache"),
        QStringLiteral("CachedData"),
        QStringLiteral("CachedExtensionVSIXs"),
        QStringLiteral("Code Cache"),
        QStringLiteral("GPUCache"),
        QStringLiteral("DawnGraphiteCache"),
        QStringLiteral("DawnWebGPUCache"),
    };
    const QVector<ElectronSpec> electronSpecs = {
        {QStringLiteral("Discord"), QStringLiteral("/.config/discord"), standardElectronSubs,
         {QStringLiteral("Discord"), QStringLiteral("discord")}, {QStringLiteral("discord"), QStringLiteral("com.discordapp.Discord")}},
        {QStringLiteral("Vesktop"), QStringLiteral("/.config/vesktop"), standardElectronSubs,
         {QStringLiteral("vesktop")}, {QStringLiteral("vesktop"), QStringLiteral("dev.vencord.Vesktop")}},
        {QStringLiteral("VS Code"), QStringLiteral("/.config/Code"), vscodeElectronSubs,
         {QStringLiteral("code")}, {QStringLiteral("code"), QStringLiteral("vscode")}},
        {QStringLiteral("Code - OSS"), QStringLiteral("/.config/Code - OSS"), vscodeElectronSubs,
         {QStringLiteral("code-oss")}, {QStringLiteral("code-oss")}},
        {QStringLiteral("Obsidian"), QStringLiteral("/.config/obsidian"), standardElectronSubs,
         {QStringLiteral("obsidian")}, {QStringLiteral("obsidian"), QStringLiteral("md.obsidian.Obsidian")}},
        {QStringLiteral("Slack"), QStringLiteral("/.config/Slack"), standardElectronSubs,
         {QStringLiteral("slack")}, {QStringLiteral("slack"), QStringLiteral("com.slack.Slack")}},
        {QStringLiteral("Element"), QStringLiteral("/.config/Element"), standardElectronSubs,
         {QStringLiteral("element-desktop")}, {QStringLiteral("element-desktop"), QStringLiteral("im.riot.Riot")}},
        {QStringLiteral("Spotify"), QStringLiteral("/.cache/spotify"), {QStringLiteral("Data")},
         {QStringLiteral("spotify")}, {QStringLiteral("spotify"), QStringLiteral("com.spotify.Client")}},
    };
    for (const ElectronSpec &spec : electronSpecs) {
        QStringList dirs;
        for (const QString &sub : spec.subdirs) {
            dirs.append(home + spec.baseRel + QLatin1Char('/') + sub);
        }
        appendIfCleanable(spec.name, spec.comms, spec.tokens, dirs);
    }

    return results;
}

QStringList MaintenanceEngine::findSafeBrokenSymlinks(const QString &homeDir)
{
    QStringList broken;
    const QString home = QDir::cleanPath(homeDir);
    if (home.isEmpty()) {
        return broken;
    }

    // Strictly scoped to user desktop launcher / autostart / local binary folders (depth 1).
    // Never scans ~ root, projects, /etc, or /usr so symlinks to unmounted disks are untouched.
    const QStringList safeDirs = {
        home + QStringLiteral("/.local/share/applications"),
        home + QStringLiteral("/.config/autostart"),
        home + QStringLiteral("/.local/bin"),
    };
    for (const QString &dirPath : safeDirs) {
        const QDir d(dirPath);
        if (!d.exists()) {
            continue;
        }
        const QStringList entries = d.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                                                QDir::Name);
        for (const QString &name : entries) {
            const QString fullPath = d.filePath(name);
            const QByteArray enc = QFile::encodeName(fullPath);
            struct stat lst {};
            if (::lstat(enc.constData(), &lst) != 0 || !S_ISLNK(lst.st_mode)) {
                continue;
            }
            struct stat tgt {};
            if (::stat(enc.constData(), &tgt) != 0 && (errno == ENOENT || errno == ENOTDIR)) {
                broken.append(fullPath);
            }
        }
    }
    broken.sort(Qt::CaseInsensitive);
    return broken;
}

QStringList MaintenanceEngine::parseTrimCapableMounts(const QString &lsblkJsonText)
{
    QStringList mounts;
    const QJsonDocument doc = QJsonDocument::fromJson(lsblkJsonText.toUtf8());
    if (!doc.isObject()) {
        return mounts;
    }
    static const QSet<QString> trimFsTypes = {
        QStringLiteral("ext4"),
        QStringLiteral("ext3"),
        QStringLiteral("btrfs"),
        QStringLiteral("xfs"),
        QStringLiteral("f2fs"),
        QStringLiteral("vfat"),
        QStringLiteral("ntfs3"),
        QStringLiteral("jfs"),
    };
    static const QStringList skipMountPrefixes = {
        QStringLiteral("/proc"),
        QStringLiteral("/sys"),
        QStringLiteral("/dev"),
        QStringLiteral("/run"),
        QStringLiteral("/snap"),
        QStringLiteral("/var/lib/docker"),
        QStringLiteral("/var/lib/containers"),
    };

    QSet<QString> seenMount;
    std::function<void(const QJsonArray &)> walk = [&](const QJsonArray &arr) {
        for (const QJsonValue &val : arr) {
            if (!val.isObject()) {
                continue;
            }
            const QJsonObject obj = val.toObject();
            if (obj.contains(QStringLiteral("children")) && obj.value(QStringLiteral("children")).isArray()) {
                walk(obj.value(QStringLiteral("children")).toArray());
            }

            const bool isRo = obj.value(QStringLiteral("ro")).toVariant().toBool();
            if (isRo) {
                continue;
            }
            const qint64 discMax = obj.value(QStringLiteral("disc-max")).toVariant().toLongLong();
            if (discMax <= 0) {
                continue;
            }
            const QString fsType = obj.value(QStringLiteral("fstype")).toString().trimmed().toLower();
            if (!trimFsTypes.contains(fsType)) {
                continue;
            }

            QStringList devMounts;
            if (obj.contains(QStringLiteral("mountpoints")) && obj.value(QStringLiteral("mountpoints")).isArray()) {
                for (const QJsonValue &mv : obj.value(QStringLiteral("mountpoints")).toArray()) {
                    const QString mp = mv.toString().trimmed();
                    if (!mp.isEmpty()) {
                        devMounts.append(mp);
                    }
                }
            } else {
                const QString mp = obj.value(QStringLiteral("mountpoint")).toString().trimmed();
                if (!mp.isEmpty()) {
                    devMounts.append(mp);
                }
            }

            // Pick the shortest valid canonical mountpoint for this block device
            // (avoids redundant TRIM calls on bind mounts or multiple btrfs subvolumes on one disk).
            QString bestMount;
            for (const QString &mp : devMounts) {
                if (!mp.startsWith(QLatin1Char('/'))) {
                    continue;
                }
                bool skipped = false;
                for (const QString &pref : skipMountPrefixes) {
                    if (mp == pref || mp.startsWith(pref + QLatin1Char('/'))) {
                        skipped = true;
                        break;
                    }
                }
                if (skipped) {
                    continue;
                }
                if (bestMount.isEmpty() || mp.size() < bestMount.size()
                    || (mp.size() == bestMount.size() && mp < bestMount)) {
                    bestMount = mp;
                }
            }
            if (!bestMount.isEmpty() && !seenMount.contains(bestMount)) {
                seenMount.insert(bestMount);
                mounts.append(bestMount);
            }
        }
    };

    walk(doc.object().value(QStringLiteral("blockdevices")).toArray());
    // Sort with "/" first, then lexicographically
    std::sort(mounts.begin(), mounts.end(), [](const QString &a, const QString &b) {
        if (a == QLatin1String("/")) return true;
        if (b == QLatin1String("/")) return false;
        return a < b;
    });
    return mounts;
}

QStringList MaintenanceEngine::collectFirefoxFamilySqliteDbs(
    const QString &homeDir,
    const QSet<QString> &runningComms,
    const QStringList &runningCmdlines,
    QStringList *skippedRunningOut)
{
    QStringList dbs;
    const QString home = QDir::cleanPath(homeDir);
    if (home.isEmpty()) {
        return dbs;
    }

    struct ProfileFamilySpec {
        QString name;
        QStringList rootsRel;
        QStringList comms;
        QStringList tokens;
    };
    const QVector<ProfileFamilySpec> specs = {
        {QStringLiteral("Firefox"),
         {QStringLiteral("/.mozilla/firefox"),
          QStringLiteral("/.var/app/org.mozilla.firefox/.mozilla/firefox")},
         {QStringLiteral("firefox"), QStringLiteral("firefox-bin"), QStringLiteral("firefox-esr")},
         {QStringLiteral("firefox"), QStringLiteral("firefox-bin"), QStringLiteral("firefox-esr"), QStringLiteral("org.mozilla.firefox")}},
        {QStringLiteral("LibreWolf"),
         {QStringLiteral("/.librewolf"),
          QStringLiteral("/.var/app/io.gitlab.librewolf-community/.librewolf")},
         {QStringLiteral("librewolf"), QStringLiteral("librewolf-bin")},
         {QStringLiteral("librewolf"), QStringLiteral("librewolf-bin"), QStringLiteral("io.gitlab.librewolf-community")}},
        {QStringLiteral("Waterfox"),
         {QStringLiteral("/.waterfox")},
         {QStringLiteral("waterfox"), QStringLiteral("waterfox-bin")},
         {QStringLiteral("waterfox"), QStringLiteral("waterfox-bin")}},
        {QStringLiteral("Zen Browser"),
         {QStringLiteral("/.zen"),
          QStringLiteral("/.var/app/app.zen_browser.zen/.zen")},
         {QStringLiteral("zen-bin"), QStringLiteral("zen")},
         {QStringLiteral("zen-bin"), QStringLiteral("zen-browser"), QStringLiteral("app.zen_browser.zen")}},
    };
    static const QStringList dbNames = {
        QStringLiteral("places.sqlite"),
        QStringLiteral("favicons.sqlite"),
    };

    for (const ProfileFamilySpec &spec : specs) {
        QStringList candidates;
        for (const QString &rel : spec.rootsRel) {
            const QDir root(home + rel);
            if (!root.exists()) {
                continue;
            }
            for (const QString &prof : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
                const QString profPath = root.filePath(prof);
                // Skip locked profiles (Mozilla creates 'lock' symlink or '.parentlock' when open)
                if (QFileInfo::exists(profPath + QStringLiteral("/lock"))
                    || QFileInfo(profPath + QStringLiteral("/lock")).isSymLink()) {
                    continue;
                }
                for (const QString &dbName : dbNames) {
                    const QString dbPath = profPath + QLatin1Char('/') + dbName;
                    const QFileInfo fi(dbPath);
                    if (!fi.isFile() || fi.isSymLink() || fi.size() < 256LL * 1024LL) {
                        continue;
                    }
                    // Skip if active WAL/SHM journal sidecars exist (DB may still be open)
                    if (QFileInfo::exists(dbPath + QStringLiteral("-wal"))
                        || QFileInfo::exists(dbPath + QStringLiteral("-shm"))) {
                        continue;
                    }
                    candidates.append(dbPath);
                }
            }
        }
        if (candidates.isEmpty()) {
            continue;
        }
        if (isAppProcessRunning(runningComms, runningCmdlines, spec.comms, spec.tokens)) {
            if (skippedRunningOut && !skippedRunningOut->contains(spec.name)) {
                skippedRunningOut->append(spec.name);
            }
            continue;
        }
        dbs.append(candidates);
    }

    dbs.sort(Qt::CaseInsensitive);
    return dbs;
}

namespace
{
struct RecordedSectionEvent {
    enum Kind { Section = 0, Entry, Detail, ConsoleLog };
    Kind kind = ConsoleLog;
    QString text;
    QString rawText;
    MaintenanceResultEntry entry;
    ExclusionScope scope = ExclusionScope::Check;
    bool excludable = false;
    QString matchedExclusionId;
    MaintenanceLogLevel logLevel = MaintenanceLogLevel::Info;
};

struct ParallelSectionResult {
    QString trackedKey;
    MaintenanceSummary summary;
    QVector<RecordedSectionEvent> events;
};

void replaySectionResult(RunContext &ctx, const ParallelSectionResult &res, bool recordTracked)
{
    const int beforeOk = ctx.summary.okCount;
    const int beforeWarn = ctx.summary.warnCount;
    const int beforeCrit = ctx.summary.critCount;
    const int beforeExclCheck = ctx.summary.excludedCheckCount;
    const int beforeExclLog = ctx.summary.excludedLogCount;
    const int beforeExclXbps = ctx.summary.excludedXbpsCount;
    const QHash<QString, int> beforeHits = recordTracked ? ctx.summary.exclusionHits : QHash<QString, int>();

    ctx.summary.okCount += res.summary.okCount;
    ctx.summary.warnCount += res.summary.warnCount;
    ctx.summary.critCount += res.summary.critCount;
    ctx.summary.excludedCheckCount += res.summary.excludedCheckCount;
    ctx.summary.excludedLogCount += res.summary.excludedLogCount;
    ctx.summary.excludedXbpsCount += res.summary.excludedXbpsCount;
    for (auto it = res.summary.exclusionHits.constBegin(); it != res.summary.exclusionHits.constEnd(); ++it) {
        ctx.summary.exclusionHits[it.key()] = ctx.summary.exclusionHits.value(it.key(), 0) + it.value();
    }
    for (auto it = res.summary.exclusionSamples.constBegin(); it != res.summary.exclusionSamples.constEnd(); ++it) {
        if (!ctx.summary.exclusionSamples.contains(it.key())) {
            ctx.summary.exclusionSamples.insert(it.key(), it.value());
        }
    }
    for (auto it = res.summary.exclusionSampleLists.constBegin(); it != res.summary.exclusionSampleLists.constEnd(); ++it) {
        for (const QString &line : it.value()) {
            ctx.recordExcludedSample(it.key(), line);
        }
    }
    for (const MaintenanceSuppressedFinding &sf : res.summary.suppressedFindings) {
        ctx.summary.suppressedFindings.append(sf);
    }

    for (const RecordedSectionEvent &ev : res.events) {
        switch (ev.kind) {
        case RecordedSectionEvent::Section:
            ctx.currentSection = ev.text;
            if (ctx.cb.onSection) {
                ctx.cb.onSection(ev.text);
            }
            break;
        case RecordedSectionEvent::Entry:
            if (ctx.cb.onEntry) {
                ctx.cb.onEntry(ev.entry);
            }
            break;
        case RecordedSectionEvent::Detail:
            if (ctx.cb.onDetail) {
                ctx.cb.onDetail(ev.text, ev.rawText, ev.scope, ev.excludable, ev.matchedExclusionId);
            }
            break;
        case RecordedSectionEvent::ConsoleLog:
            if (ctx.cb.onConsoleLog && !ev.text.isEmpty()) {
                ctx.cb.onConsoleLog(ev.logLevel, ev.text);
            }
            break;
        }
    }
    ctx.notifyProgress();

    if (recordTracked && !res.trackedKey.isEmpty()) {
        MaintenanceSectionDelta delta;
        delta.sectionTitle = ctx.currentSection;
        delta.okCount = ctx.summary.okCount - beforeOk;
        delta.warnCount = ctx.summary.warnCount - beforeWarn;
        delta.critCount = ctx.summary.critCount - beforeCrit;
        delta.excludedCheckCount = ctx.summary.excludedCheckCount - beforeExclCheck;
        delta.excludedLogCount = ctx.summary.excludedLogCount - beforeExclLog;
        delta.excludedXbpsCount = ctx.summary.excludedXbpsCount - beforeExclXbps;
        for (auto it = ctx.summary.exclusionHits.constBegin(); it != ctx.summary.exclusionHits.constEnd(); ++it) {
            const int diff = it.value() - beforeHits.value(it.key(), 0);
            if (diff > 0) {
                delta.exclusionHits.insert(it.key(), diff);
            }
        }
        ctx.trackedSections.insert(res.trackedKey, delta);
    }
}

void runParallelDiagnosticSections(RunContext &ctx, bool recordTracked)
{
    if (ctx.isCanceled()) {
        return;
    }

    // Pre-warm immutable shared read-only snapshots once on the coordinating worker thread
    const UserProcessSnapshot sharedProcs = ctx.userProcesses();
    const CmdResult sharedXbpsList = ctx.xbpsQueryList();
    if (ctx.isCanceled()) {
        return;
    }

    struct DiagnosticTask {
        QString trackedKey;
        std::function<void(RunContext &)> fn;
    };
    const QVector<DiagnosticTask> tasks = {
        {QStringLiteral("kernel"), [](RunContext &s) { checkKernelAndHardware(s); }},
        {QString(), [](RunContext &s) { checkServicesAndSecurity(s); }},
        {QString(), [](RunContext &s) { checkDkmsGpuAndSession(s, false); }},
        {QStringLiteral("storage"), [](RunContext &s) { checkStorageAndMemory(s); }},
        {QString(), [](RunContext &s) { checkTuningAndPlasma(s); }},
        {QStringLiteral("xbps"), [](RunContext &s) { checkXbps(s); }},
        {QStringLiteral("flatpak"), [](RunContext &s) { checkFlatpak(s); }},
        {QStringLiteral("logs"), [](RunContext &s) { checkLogs(s, 20, true); }},
    };

    // Start fast section 0 (instant UI streaming) alongside the heaviest sections (XBPS, Flatpak, Storage, Logs)
    constexpr int kTaskCount = 8;
    const int scheduleOrder[kTaskCount] = {0, 5, 6, 3, 7, 2, 1, 4};

    const unsigned int hw = std::thread::hardware_concurrency();
    const unsigned int workerCount = std::min<unsigned int>(4U, std::max<unsigned int>(2U, hw == 0U ? 2U : hw));
    ctx.log(MaintenanceLogLevel::Info,
            QCoreApplication::translate("MaintenanceEngine", "Running %1 diagnostic sections in parallel (%2 workers)…")
                .arg(kTaskCount)
                .arg(workerCount));

    std::vector<std::promise<ParallelSectionResult>> promises(kTaskCount);
    std::vector<std::future<ParallelSectionResult>> futures;
    futures.reserve(kTaskCount);
    for (int i = 0; i < kTaskCount; ++i) {
        futures.push_back(promises[static_cast<size_t>(i)].get_future());
    }

    std::atomic<int> nextSlot{0};
    const MaintenanceOptions optsCopy = ctx.opts;
    MaintenanceDatabase dbTemplate = ctx.db;
    // Detach CoW storage and precompile all regexes once before spawning threads so
    // concurrent matches() calls are 100% read-only with zero shared mutable state.
    dbTemplate.detachAndPrecompile();
    const bool sudoAvail = ctx.sudoAvailable;
    const QString sudoPathCopy = ctx.sudoPath;
    const QString stdbufPathCopy = ctx.stdbufPath;
    const auto cancelFlag = ctx.cb.cancelFlag;

    std::vector<std::thread> workers;
    workers.reserve(workerCount);
    for (unsigned int w = 0; w < workerCount; ++w) {
        workers.emplace_back([&]() {
            while (true) {
                const int slot = nextSlot.fetch_add(1, std::memory_order_relaxed);
                if (slot >= kTaskCount) {
                    break;
                }
                const int idx = scheduleOrder[slot];
                ParallelSectionResult out;
                out.trackedKey = tasks[idx].trackedKey;

                try {
                    if (!cancelFlag || !cancelFlag->load(std::memory_order_relaxed)) {
                        MaintenanceCallbacks subCb;
                        subCb.cancelFlag = cancelFlag;
                        subCb.onSection = [&out](const QString &title) {
                            RecordedSectionEvent ev;
                            ev.kind = RecordedSectionEvent::Section;
                            ev.text = title;
                            out.events.append(std::move(ev));
                        };
                        subCb.onEntry = [&out](const MaintenanceResultEntry &entry) {
                            RecordedSectionEvent ev;
                            ev.kind = RecordedSectionEvent::Entry;
                            ev.entry = entry;
                            out.events.append(std::move(ev));
                        };
                        subCb.onDetail = [&out](const QString &text,
                                                const QString &rawText,
                                                ExclusionScope scope,
                                                bool excludable,
                                                const QString &matchedExclId) {
                            RecordedSectionEvent ev;
                            ev.kind = RecordedSectionEvent::Detail;
                            ev.text = text;
                            ev.rawText = rawText;
                            ev.scope = scope;
                            ev.excludable = excludable;
                            ev.matchedExclusionId = matchedExclId;
                            out.events.append(std::move(ev));
                        };
                        subCb.onConsoleLog = [&out](MaintenanceLogLevel lvl, const QString &line) {
                            RecordedSectionEvent ev;
                            ev.kind = RecordedSectionEvent::ConsoleLog;
                            ev.logLevel = lvl;
                            ev.text = line;
                            out.events.append(std::move(ev));
                        };

                        RunContext subCtx{optsCopy, dbTemplate, subCb, MaintenanceSummary(), QString(), sudoAvail, sudoPathCopy, stdbufPathCopy};
                        subCtx.hasCachedUserProcs = true;
                        subCtx.cachedUserProcs = sharedProcs;
                        if (!sharedXbpsList.canceled) {
                            subCtx.hasCachedXbpsList = true;
                            subCtx.cachedXbpsList = sharedXbpsList;
                        }

                        tasks[idx].fn(subCtx);
                        out.summary = std::move(subCtx.summary);
                    }
                } catch (const std::exception &ex) {
                    RecordedSectionEvent ev;
                    ev.kind = RecordedSectionEvent::ConsoleLog;
                    ev.logLevel = MaintenanceLogLevel::Error;
                    ev.text = QCoreApplication::translate("MaintenanceEngine", "Diagnostic worker error: %1")
                                  .arg(QString::fromUtf8(ex.what()));
                    out.events.append(std::move(ev));
                } catch (...) {
                    RecordedSectionEvent ev;
                    ev.kind = RecordedSectionEvent::ConsoleLog;
                    ev.logLevel = MaintenanceLogLevel::Error;
                    ev.text = QCoreApplication::translate("MaintenanceEngine", "Diagnostic worker encountered an unexpected error.");
                    out.events.append(std::move(ev));
                }

                promises[static_cast<size_t>(idx)].set_value(std::move(out));
            }
        });
    }

    // Stream completed sections to UI in exact canonical order (0..7) as soon as each becomes ready
    for (int i = 0; i < kTaskCount; ++i) {
        ParallelSectionResult res = futures[static_cast<size_t>(i)].get();
        if (!ctx.isCanceled() && !res.events.isEmpty()) {
            replaySectionResult(ctx, res, recordTracked);
        }
    }

    for (std::thread &t : workers) {
        if (t.joinable()) {
            t.join();
        }
    }
}
} // namespace

MaintenanceSummary MaintenanceEngine::run(const MaintenanceOptions &options,
                                          const MaintenanceDatabase &db,
                                          const MaintenanceCallbacks &callbacks)
{
    MaintenanceDatabase detachedDb = db;
    detachedDb.detachAndPrecompile();
    RunContext ctx{options,
                   detachedDb,
                   callbacks,
                   MaintenanceSummary(),
                   QString(),
                   false,
                   QStandardPaths::findExecutable(QStringLiteral("sudo")),
                   QStandardPaths::findExecutable(QStringLiteral("stdbuf"))};
    if (ctx.isCanceled()) {
        ctx.summary.canceled = true;
        ctx.summary.statusKey = QStringLiteral("CANCELLED");
        return ctx.summary;
    }
    ctx.summary.detectedProfile = probeHostProfile();

    // Determine sudo availability once
    if (::geteuid() == 0) {
        ctx.sudoAvailable = true;
    } else if (!options.noSudo) {
        if (!options.sudoPassword.isEmpty()) {
            ctx.sudoAvailable = true;
        } else if (!ctx.sudoPath.isEmpty()) {
            QProcess probe;
            probe.start(ctx.sudoPath, {QStringLiteral("-n"), QStringLiteral("true")});
            ctx.sudoAvailable = probe.waitForFinished(3000) && probe.exitStatus() == QProcess::NormalExit && probe.exitCode() == 0;
        }
    }

    QStringList flagsSummary;
    if (modeSupportsDeep(options.mode) && options.deep) flagsSummary << QStringLiteral("--deep");
    if (modeSupportsDryRunAndYes(options.mode) && options.dryRun) flagsSummary << QStringLiteral("--dry-run");
    if (modeSupportsDryRunAndYes(options.mode) && options.assumeYes) flagsSummary << QStringLiteral("--yes");
    if (options.noSudo) flagsSummary << QStringLiteral("--no-sudo");
    if (modeSupportsShowExcluded(options.mode) && options.showExcluded) flagsSummary << QStringLiteral("--show-excluded");
    if (options.verbose) flagsSummary << QStringLiteral("--verbose");

    ctx.log(MaintenanceLogLevel::Info,
            QCoreApplication::translate("MaintenanceEngine", "Starting Maintenance (%1%2) on %3 · Kernel %4")
                .arg(modeKey(options.mode),
                     flagsSummary.isEmpty() ? QString() : (QStringLiteral(" ") + flagsSummary.join(QLatin1Char(' '))),
                     ctx.summary.detectedProfile.hostname,
                     ctx.summary.detectedProfile.kernel));

    switch (options.mode) {
    case MaintenanceMode::Gpu:
        checkDkmsGpuAndSession(ctx, true);
        if (!ctx.isCanceled()) checkFlatpak(ctx);
        break;
    case MaintenanceMode::QuickUpdate:
        runQuickUpdate(ctx);
        break;
    case MaintenanceMode::Logs:
        checkLogs(ctx, 50);
        break;
    case MaintenanceMode::Check:
        runParallelDiagnosticSections(ctx, false);
        break;
    case MaintenanceMode::Clean: {
        const CleanupChanges changes = runCleanup(ctx);
        if (!ctx.isCanceled() && !options.dryRun && changes.socklogRotated) {
            ctx.log(MaintenanceLogLevel::Info,
                    QCoreApplication::translate("MaintenanceEngine", "Re-scanning active socklog files after rotation…"));
            checkLogs(ctx, 20, false);
        }
        break;
    }
    case MaintenanceMode::Full:
        runParallelDiagnosticSections(ctx, true);
        if (!ctx.isCanceled()) {
            const CleanupChanges changes = runCleanup(ctx);
            if (!ctx.isCanceled() && !options.dryRun) {
                if (changes.kernelsPurged) {
                    ctx.rescanTrackedSection(QStringLiteral("kernel"), [&]() { checkKernelAndHardware(ctx); });
                }
                if (!ctx.isCanceled() && changes.storageChanged
                    && (ctx.sectionHadIssue(QStringLiteral("storage"))
                        || ctx.summary.freedBytes >= 100LL * 1024LL * 1024LL)) {
                    ctx.rescanTrackedSection(QStringLiteral("storage"), [&]() { checkStorageAndMemory(ctx); });
                }
                if (!ctx.isCanceled() && (changes.xbpsReconfigured || changes.xbpsOrphansRemoved)) {
                    ctx.rescanTrackedSection(QStringLiteral("xbps"), [&]() { checkXbps(ctx); });
                }
                if (!ctx.isCanceled() && changes.flatpakRemoved) {
                    ctx.rescanTrackedSection(QStringLiteral("flatpak"), [&]() { checkFlatpak(ctx); });
                }
                if (!ctx.isCanceled() && changes.socklogRotated) {
                    ctx.rescanTrackedSection(QStringLiteral("logs"), [&]() { checkLogs(ctx, 20, true); });
                }
            }
        }
        break;
    }

    if (ctx.isCanceled()) {
        ctx.summary.canceled = true;
        ctx.summary.statusKey = QStringLiteral("CANCELLED");
        ctx.log(MaintenanceLogLevel::Warning, QCoreApplication::translate("MaintenanceEngine", "Maintenance job cancelled by user."));
        ctx.notifyProgress();
        return ctx.summary;
    }

    ctx.summary.completed = true;
    QString displayStatus;
    if (ctx.summary.critCount > 0) {
        ctx.summary.statusKey = QStringLiteral("NEEDS ATTENTION");
        displayStatus = QCoreApplication::translate("MaintenanceEngine", "NEEDS ATTENTION");
    } else if (ctx.summary.warnCount > 0) {
        ctx.summary.statusKey = QStringLiteral("WARNINGS FOUND");
        displayStatus = QCoreApplication::translate("MaintenanceEngine", "WARNINGS FOUND");
    } else {
        ctx.summary.statusKey = QStringLiteral("SYSTEM HEALTHY");
        displayStatus = QCoreApplication::translate("MaintenanceEngine", "SYSTEM HEALTHY");
    }

    QString summaryLine = QCoreApplication::translate("MaintenanceEngine", "Summary: %1 · %2 OK · %3 WARN · %4 CRIT")
                              .arg(displayStatus)
                              .arg(ctx.summary.okCount)
                              .arg(ctx.summary.warnCount)
                              .arg(ctx.summary.critCount);
    if (ctx.summary.totalExcludedCount() > 0) {
        summaryLine += QCoreApplication::translate("MaintenanceEngine", " · %1 excluded")
                           .arg(ctx.summary.totalExcludedCount());
    }
    if (ctx.summary.hasFreed) {
        summaryLine += QCoreApplication::translate("MaintenanceEngine", " · %1: %2")
                           .arg(ctx.summary.dryRunFreed
                                    ? QCoreApplication::translate("MaintenanceEngine", "Would free")
                                    : QCoreApplication::translate("MaintenanceEngine", "Space freed"),
                                formatBytes(ctx.summary.freedBytes));
    }
    ctx.log(ctx.summary.critCount > 0
                ? MaintenanceLogLevel::Error
                : (ctx.summary.warnCount > 0 ? MaintenanceLogLevel::Warning : MaintenanceLogLevel::Success),
            summaryLine);
    ctx.notifyProgress();
    return ctx.summary;
}
