#include "runitserviceengine.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QThread>

#include <algorithm>
#include <unistd.h>
#include <utility>

namespace
{
constexpr qint64 kMaxLogTailReadBytes = 256 * 1024;

QString cleanDir(const QString &path)
{
    return QDir::cleanPath(path);
}

QString stripPkgVerName(const QString &pkgver)
{
    const int dash = pkgver.lastIndexOf(QLatin1Char('-'));
    if (dash > 0) {
        return pkgver.left(dash);
    }
    return pkgver;
}

double readSystemUptimeSeconds(const QString &procDir)
{
    QFile f(procDir + QStringLiteral("/uptime"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return -1.0;
    }
    const QByteArray raw = f.readAll();
    const int sp = raw.indexOf(' ');
    const QByteArray first = (sp > 0) ? raw.left(sp) : raw.trimmed();
    bool ok = false;
    const double val = first.toDouble(&ok);
    return ok ? val : -1.0;
}

struct ProcStatInfo {
    qint64 pid = 0;
    qint64 ppid = 0;
    qint64 startTicks = -1;
    QString comm;
    char state = '?';
    bool valid = false;
};

ProcStatInfo parseProcStatFile(const QString &statPath)
{
    ProcStatInfo info;
    QFile f(statPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return info;
    }
    const QByteArray raw = f.readAll();
    const int openParen = raw.indexOf('(');
    const int closeParen = raw.lastIndexOf(')');
    if (openParen <= 0 || closeParen <= openParen) {
        return info;
    }
    bool okPid = false;
    info.pid = raw.left(openParen).trimmed().toLongLong(&okPid);
    if (!okPid || info.pid <= 0) {
        return info;
    }
    info.comm = QString::fromUtf8(raw.mid(openParen + 1, closeParen - openParen - 1));

    // Zero-alloc scan of fields after ") ": 0=state, 1=ppid, ..., 19=starttime (field 22 in 1-based /proc/[pid]/stat)
    const char *p = raw.constData() + closeParen + 1;
    const char *end = raw.constData() + raw.size();
    int fieldIdx = 0;
    bool okPpid = false;
    while (p < end && fieldIdx <= 19) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
            ++p;
        }
        if (p >= end) {
            break;
        }
        const char *tokStart = p;
        while (p < end && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
            ++p;
        }
        if (fieldIdx == 0 && tokStart < p) {
            info.state = *tokStart;
        } else if (fieldIdx == 1 || fieldIdx == 19) {
            qint64 val = 0;
            bool neg = false;
            const char *q = tokStart;
            if (q < p && *q == '-') {
                neg = true;
                ++q;
            }
            bool anyDigit = false;
            bool validNum = true;
            for (; q < p; ++q) {
                if (*q < '0' || *q > '9') {
                    validNum = false;
                    break;
                }
                anyDigit = true;
                val = val * 10 + (*q - '0');
            }
            if (validNum && anyDigit) {
                if (neg) {
                    val = -val;
                }
                if (fieldIdx == 1) {
                    info.ppid = val;
                    okPpid = true;
                } else {
                    info.startTicks = val;
                }
            }
        }
        ++fieldIdx;
    }
    info.valid = okPpid;
    return info;
}

QStringList readProcCmdline(const QString &cmdlinePath)
{
    QFile f(cmdlinePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QByteArray raw = f.readAll();
    if (raw.isEmpty()) {
        return {};
    }
    QStringList out;
    int start = 0;
    while (start < raw.size()) {
        int end = raw.indexOf('\0', start);
        if (end < 0) {
            end = raw.size();
        }
        if (end > start) {
            out.append(QString::fromUtf8(raw.mid(start, end - start)));
        }
        start = end + 1;
    }
    return out;
}

qint64 readVmRssBytesFromProc(const QString &procDir, qint64 pid)
{
    if (pid <= 0) {
        return -1;
    }
    QFile f(QStringLiteral("%1/%2/status").arg(procDir).arg(pid));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return -1;
    }
    const QByteArray raw = f.readAll();
    const int idx = raw.indexOf("VmRSS:");
    if (idx < 0) {
        return -1;
    }
    int lineEnd = raw.indexOf('\n', idx);
    if (lineEnd < 0) {
        lineEnd = raw.size();
    }
    const QString line = QString::fromUtf8(raw.mid(idx + 6, lineEnd - idx - 6)).trimmed();
    const QStringList parts = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.isEmpty()) {
        return -1;
    }
    bool ok = false;
    const qint64 kib = parts.first().toLongLong(&ok);
    return (ok && kib >= 0) ? (kib * 1024ll) : -1;
}

struct SubprocessResult {
    int exitCode = -1;
    bool timedOut = false;
    bool notFound = false;
    QString stdOut;
    QString stdErr;
};

SubprocessResult runPrivilegedCommand(const QString &program,
                                      const QStringList &args,
                                      const QString &sudoPassword,
                                      int timeoutMs = 15000)
{
    SubprocessResult res;
    QString actualProg = program;
    QStringList actualArgs = args;
    bool writePassword = false;

    if (::geteuid() != 0) {
        const QString sudoPath = QStandardPaths::findExecutable(QStringLiteral("sudo"));
        if (sudoPath.isEmpty()) {
            res.notFound = true;
            res.stdErr = QCoreApplication::translate("RunitServiceEngine", "sudo executable was not found in PATH.");
            return res;
        }
        actualProg = sudoPath;
        if (!sudoPassword.isEmpty()) {
            actualArgs = QStringList{QStringLiteral("-S"), QStringLiteral("-p"), QString(), QStringLiteral("--"), program} + args;
            writePassword = true;
        } else {
            actualArgs = QStringList{QStringLiteral("-n"), QStringLiteral("--"), program} + args;
        }
    } else if (!actualProg.startsWith(QLatin1Char('/'))) {
        const QString resolved = QStandardPaths::findExecutable(actualProg);
        if (resolved.isEmpty()) {
            res.notFound = true;
            res.stdErr = QCoreApplication::translate("RunitServiceEngine", "Command not found: %1").arg(program);
            return res;
        }
        actualProg = resolved;
    }

    QProcess proc;
    proc.start(actualProg, actualArgs);
    if (!proc.waitForStarted(5000)) {
        res.notFound = true;
        res.stdErr = proc.errorString();
        return res;
    }

    if (writePassword) {
        QByteArray pw = sudoPassword.toUtf8();
        pw.append('\n');
        proc.write(pw);
        pw.fill('\0');
    }
    proc.closeWriteChannel();

    QElapsedTimer timer;
    timer.start();
    while (proc.state() != QProcess::NotRunning) {
        if (timer.elapsed() >= timeoutMs) {
            res.timedOut = true;
            proc.kill();
            proc.waitForFinished(1000);
            break;
        }
        proc.waitForFinished(100);
    }

    res.exitCode = (proc.exitStatus() == QProcess::NormalExit) ? proc.exitCode() : -1;
    res.stdOut = QString::fromUtf8(proc.readAllStandardOutput());
    res.stdErr = QString::fromUtf8(proc.readAllStandardError());
    return res;
}

RunitRunState parseSvStateToken(const QString &stateToken, const QString &tail)
{
    const QString low = stateToken.trimmed().toLower();
    if (low == QLatin1String("run")) {
        if (tail.contains(QLatin1String("paused"), Qt::CaseInsensitive)) {
            return RunitRunState::Paused;
        }
        if (tail.contains(QLatin1String("want down"), Qt::CaseInsensitive)) {
            return RunitRunState::WantDown;
        }
        return RunitRunState::Running;
    }
    if (low == QLatin1String("down")) {
        if (tail.contains(QLatin1String("want up"), Qt::CaseInsensitive)) {
            return RunitRunState::WantUp;
        }
        return RunitRunState::Down;
    }
    if (low == QLatin1String("finish")) {
        return RunitRunState::Finish;
    }
    return RunitRunState::Unknown;
}

bool isNetworkManagerConflictPeer(const QString &name)
{
    return name == QLatin1String("dhcpcd")
           || name.startsWith(QLatin1String("dhcpcd-"))
           || name == QLatin1String("wpa_supplicant")
           || name == QLatin1String("iwd")
           || name == QLatin1String("connmand")
           || name == QLatin1String("wicd");
}

bool isSyslogService(const QString &name)
{
    return name == QLatin1String("socklog-unix")
           || name == QLatin1String("rsyslogd")
           || name == QLatin1String("syslog-ng")
           || name == QLatin1String("metalog");
}

bool isFirewallService(const QString &name)
{
    return name == QLatin1String("ufw")
           || name == QLatin1String("firewalld")
           || name == QLatin1String("nftables");
}

bool isDisplayManagerService(const QString &name)
{
    return name == QLatin1String("sddm")
           || name == QLatin1String("gdm")
           || name == QLatin1String("lightdm")
           || name == QLatin1String("lxdm")
           || name == QLatin1String("ly");
}

bool isNtpService(const QString &name)
{
    return name == QLatin1String("chronyd")
           || name == QLatin1String("ntpd")
           || name == QLatin1String("openntpd");
}

QStringList readTailLinesFromFile(const QString &filePath,
                                  qint64 maxTailBytes,
                                  bool *permissionDeniedOut)
{
    if (permissionDeniedOut) {
        *permissionDeniedOut = false;
    }
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (permissionDeniedOut && f.error() == QFileDevice::PermissionsError) {
            *permissionDeniedOut = true;
        }
        return {};
    }
    const qint64 sz = f.size();
    bool skippedPrefix = false;
    if (sz > maxTailBytes) {
        f.seek(sz - maxTailBytes);
        skippedPrefix = true;
    }
    const QByteArray raw = f.readAll();
    QString text = QString::fromUtf8(raw);
    if (skippedPrefix) {
        const int nl = text.indexOf(QLatin1Char('\n'));
        if (nl >= 0) {
            text = text.mid(nl + 1);
        }
    }
    return text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

QStringList buildLogMatchTokens(const RunitServiceInfo &service)
{
    QStringList tokens;
    auto addTok = [&](const QString &t) {
        const QString clean = t.trimmed().toLower();
        if (clean.size() >= 3 && !tokens.contains(clean)) {
            tokens.append(clean);
        }
    };

    addTok(service.name);
    if (service.name.endsWith(QLatin1Char('d')) && service.name.size() >= 5) {
        addTok(service.name.left(service.name.size() - 1));
    }
    if (!service.execCommand.isEmpty()) {
        const QStringList parts = service.execCommand.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (!parts.isEmpty()) {
            const QString bin = QFileInfo(parts.first()).fileName();
            if (bin != QLatin1String("chpst") && bin != QLatin1String("env") && bin != QLatin1String("sh")) {
                addTok(bin);
            }
        }
    }
    if (service.name == QLatin1String("dbus")) {
        addTok(QStringLiteral("dbus-daemon"));
    } else if (service.name == QLatin1String("bluetoothd")) {
        addTok(QStringLiteral("bluetooth"));
    } else if (service.name == QLatin1String("rtkit")) {
        addTok(QStringLiteral("rtkit-daemon"));
    } else if (service.name == QLatin1String("udevd")) {
        addTok(QStringLiteral("udevd"));
        addTok(QStringLiteral("eudev"));
    } else if (service.name == QLatin1String("polkitd")) {
        addTok(QStringLiteral("polkit"));
    } else if (service.name == QLatin1String("chronyd")) {
        addTok(QStringLiteral("chrony"));
    } else if (service.name == QLatin1String("socklog-unix")) {
        addTok(QStringLiteral("socklog"));
    }
    return tokens;
}

bool isSafeLogDirectoryPath(const QString &dirPath)
{
    const QString cleaned = QDir::cleanPath(dirPath);
    if (cleaned.isEmpty() || !cleaned.startsWith(QLatin1String("/var/log/"))
        || cleaned.contains(QLatin1String(".."))) {
        return false;
    }
    return true;
}
} // namespace

RunitServiceEngine::RunitServiceEngine(const QString &svDir,
                                       const QString &serviceDir,
                                       const QString &procDir,
                                       const QString &socklogDir)
    : m_svDir(cleanDir(svDir))
    , m_serviceDir(cleanDir(serviceDir))
    , m_procDir(cleanDir(procDir))
    , m_socklogDir(cleanDir(socklogDir))
{
}

bool RunitServiceEngine::isValidServiceName(const QString &name)
{
    if (name.isEmpty() || name.size() > 128 || name == QLatin1String(".") || name == QLatin1String("..")) {
        return false;
    }
    if (name.startsWith(QLatin1Char('-')) || name.startsWith(QLatin1Char('.'))) {
        return false;
    }
    for (const QChar c : name) {
        if (!c.isLetterOrNumber() && c != QLatin1Char('_') && c != QLatin1Char('-')
            && c != QLatin1Char('.') && c != QLatin1Char('@') && c != QLatin1Char('+')) {
            return false;
        }
    }
    return true;
}

bool RunitServiceEngine::isValidServiceFile(const QString &relativeFile)
{
    return relativeFile == QLatin1String("run")
           || relativeFile == QLatin1String("finish")
           || relativeFile == QLatin1String("check")
           || relativeFile == QLatin1String("conf")
           || relativeFile == QLatin1String("log/run")
           || relativeFile == QLatin1String("down");
}

bool RunitServiceEngine::parseSvStatusLine(const QString &line, RunitSvStatusEntry *out)
{
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty()) {
        return false;
    }

    // Standard runit formats:
    //   run: /var/service/dbus: (pid 612) 4820s
    //   run: /var/service/dbus: (pid 612) 4820s; run: log: (pid 611) 4820s
    //   down: /var/service/foo: 120s, normally up
    //   down: /var/service/foo: 45s, want up
    //   run: /var/service/foo: (pid 901) 12s, paused
    //   finish: /var/service/foo: (pid 902) 3s
    //   fail: /var/service/foo: unable to change to service directory: ...
    //   warning: /var/service/foo: unable to open supervise/ok: ...
    static const QRegularExpression mainRe(
        QStringLiteral("^(run|down|finish|fail|warning):\\s+([^:]+):\\s*(.+)$"),
        QRegularExpression::CaseInsensitiveOption);

    const QRegularExpressionMatch m = mainRe.match(trimmed);
    if (!m.hasMatch()) {
        return false;
    }

    RunitSvStatusEntry entry;
    entry.rawLine = trimmed;

    const QString stateWord = m.captured(1).toLower();
    QString svcToken = m.captured(2).trimmed();
    while (svcToken.endsWith(QLatin1Char('/'))) {
        svcToken.chop(1);
    }
    const int slash = svcToken.lastIndexOf(QLatin1Char('/'));
    entry.serviceName = (slash >= 0) ? svcToken.mid(slash + 1) : svcToken;
    if (entry.serviceName.isEmpty()) {
        return false;
    }

    const QString rest = m.captured(3).trimmed();
    const int semi = rest.indexOf(QLatin1Char(';'));
    const QString primaryPart = (semi >= 0) ? rest.left(semi).trimmed() : rest;
    const QString logPart = (semi >= 0) ? rest.mid(semi + 1).trimmed() : QString();

    entry.state = parseSvStateToken(stateWord, primaryPart);

    static const QRegularExpression pidRe(QStringLiteral("\\(pid\\s+(\\d+)\\)"));
    static const QRegularExpression secRe(QStringLiteral("\\b(\\d+)s\\b"));

    if (const QRegularExpressionMatch pm = pidRe.match(primaryPart); pm.hasMatch()) {
        entry.pid = pm.captured(1).toLongLong();
    }
    if (const QRegularExpressionMatch sm = secRe.match(primaryPart); sm.hasMatch()) {
        entry.uptimeSeconds = sm.captured(1).toLongLong();
    }

    if (!logPart.isEmpty()) {
        static const QRegularExpression logRe(
            QStringLiteral("^(run|down|finish):\\s+log:\\s*(.+)$"),
            QRegularExpression::CaseInsensitiveOption);
        if (const QRegularExpressionMatch lm = logRe.match(logPart); lm.hasMatch()) {
            entry.hasLogStatus = true;
            const QString logRest = lm.captured(2).trimmed();
            entry.logState = parseSvStateToken(lm.captured(1), logRest);
            if (const QRegularExpressionMatch lpm = pidRe.match(logRest); lpm.hasMatch()) {
                entry.logPid = lpm.captured(1).toLongLong();
            }
            if (const QRegularExpressionMatch lsm = secRe.match(logRest); lsm.hasMatch()) {
                entry.logUptimeSeconds = lsm.captured(1).toLongLong();
            }
        }
    }

    if (out) {
        *out = entry;
    }
    return true;
}

QHash<QString, RunitSvStatusEntry> RunitServiceEngine::parseSvStatusOutput(const QString &output)
{
    QHash<QString, RunitSvStatusEntry> result;
    for (const QString &line : output.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        RunitSvStatusEntry entry;
        if (parseSvStatusLine(line, &entry)) {
            result.insert(entry.serviceName, entry);
        }
    }
    return result;
}

QHash<QString, QString> RunitServiceEngine::parseXbpsOwnerOutput(const QString &output)
{
    QHash<QString, QString> owners;
    // Format: "NetworkManager-1.58.1_2: /etc/sv/NetworkManager/run (regular file)"
    for (const QString &rawLine : output.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const int colon = rawLine.indexOf(QLatin1String(": "));
        if (colon <= 0) {
            continue;
        }
        const QString pkgver = rawLine.left(colon).trimmed();
        const QString rest = rawLine.mid(colon + 2).trimmed();
        const int svIdx = rest.indexOf(QLatin1String("/etc/sv/"));
        if (svIdx < 0) {
            continue;
        }
        const QString afterSv = rest.mid(svIdx + 8);
        const int slash = afterSv.indexOf(QLatin1Char('/'));
        if (slash <= 0) {
            continue;
        }
        const QString svcName = afterSv.left(slash);
        if (!svcName.isEmpty() && !owners.contains(svcName)) {
            owners.insert(svcName, stripPkgVerName(pkgver));
        }
    }
    return owners;
}

QString RunitServiceEngine::extractExecSummary(const QString &runScript)
{
    if (runScript.isEmpty()) {
        return {};
    }
    QString lastExec;
    for (const QString &raw : runScript.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        if (line.startsWith(QLatin1String("exec "))) {
            const QString cmd = line.mid(5).trimmed();
            if (cmd == QLatin1String("2>&1") || cmd == QLatin1String("1>&2")) {
                continue;
            }
            lastExec = cmd;
        }
    }
    return lastExec;
}

QString RunitServiceEngine::inferServiceDescription(const QString &name, const QString &execCommand)
{
    static const QHash<QString, const char *> kCurated = {
        {QStringLiteral("dbus"), QT_TRANSLATE_NOOP("RunitServiceEngine", "System message bus (required by KDE Plasma, Polkit, NetworkManager, and Flatpak)")},
        {QStringLiteral("udevd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Dynamic device manager (eudev) for hardware hotplug and /dev nodes")},
        {QStringLiteral("NetworkManager"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Dynamic network connection manager (Ethernet, Wi-Fi, VPN, Plasma applet)")},
        {QStringLiteral("dhcpcd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Standalone DHCP client daemon")},
        {QStringLiteral("wpa_supplicant"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Standalone Wi-Fi WPA/WPA2/WPA3 supplicant")},
        {QStringLiteral("iwd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Intel iNet Wireless Daemon for Wi-Fi management")},
        {QStringLiteral("elogind"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Standalone logind session & seat manager (D-Bus activated by default on Plasma)")},
        {QStringLiteral("polkitd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "PolicyKit privilege authorization daemon")},
        {QStringLiteral("sddm"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Simple Desktop Display Manager (KDE Plasma login screen)")},
        {QStringLiteral("bluetoothd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "BlueZ Bluetooth protocol stack daemon")},
        {QStringLiteral("chronyd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Chrony NTP network time synchronization daemon")},
        {QStringLiteral("ntpd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Network Time Protocol synchronization daemon")},
        {QStringLiteral("socklog-unix"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Void Linux system logger (writes to /var/log/socklog)")},
        {QStringLiteral("nanoklogd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Kernel ring-buffer logger feeding dmesg into socklog")},
        {QStringLiteral("rtkit"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Realtime scheduling policy daemon (used by PipeWire audio)")},
        {QStringLiteral("power-profiles-daemon"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Power profile selector (Power Saver / Balanced / Performance) for Plasma")},
        {QStringLiteral("nvidia-powerd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "NVIDIA Dynamic Boost power management daemon for laptop GPUs")},
        {QStringLiteral("acpid"), QT_TRANSLATE_NOOP("RunitServiceEngine", "ACPI hardware event daemon (lid, power button, sleep keys)")},
        {QStringLiteral("boltd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Thunderbolt device authorization daemon")},
        {QStringLiteral("cupsd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "CUPS printing system daemon")},
        {QStringLiteral("sshd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "OpenSSH secure remote shell server")},
        {QStringLiteral("ufw"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Uncomplicated Firewall boot rules service")},
        {QStringLiteral("firewalld"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Dynamic firewall daemon with D-Bus interface")},
        {QStringLiteral("nftables"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Netfilter nftables firewall rules service")},
        {QStringLiteral("docker"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Docker container engine daemon")},
        {QStringLiteral("libvirtd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Libvirt virtualization management daemon (KVM/QEMU)")},
        {QStringLiteral("cronie"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Scheduled background task daemon (cron)")},
        {QStringLiteral("snooze-daily"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Daily periodic job scheduler (snooze)")},
        {QStringLiteral("alsa"), QT_TRANSLATE_NOOP("RunitServiceEngine", "ALSA mixer state restore service")},
        {QStringLiteral("adb"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Android Debug Bridge background server")},
        {QStringLiteral("dmeventd"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Device-mapper event monitoring daemon (LVM/RAID)")},
        {QStringLiteral("fancontrol"), QT_TRANSLATE_NOOP("RunitServiceEngine", "Automated PWM fan speed controller (lm-sensors)")},
        {QStringLiteral("iptables"), QT_TRANSLATE_NOOP("RunitServiceEngine", "IPv4 iptables firewall rules service")},
        {QStringLiteral("ip6tables"), QT_TRANSLATE_NOOP("RunitServiceEngine", "IPv6 ip6tables firewall rules service")},
    };

    if (const auto it = kCurated.constFind(name); it != kCurated.constEnd()) {
        return QCoreApplication::translate("RunitServiceEngine", it.value());
    }
    if (name.startsWith(QLatin1String("agetty-"))) {
        return QCoreApplication::translate("RunitServiceEngine", "Virtual console / serial TTY login prompt (%1)")
            .arg(name.mid(7));
    }
    if (!execCommand.isEmpty()) {
        return execCommand;
    }
    return QCoreApplication::translate("RunitServiceEngine", "runit system service");
}

QString RunitServiceEngine::detectSvlogdDirFromLogRun(const QString &logRunContent)
{
    if (logRunContent.isEmpty()) {
        return {};
    }
    static const QRegularExpression svlogdRe(QStringLiteral("\\bsvlogd\\b([^\\n]+)"));
    const QRegularExpressionMatch m = svlogdRe.match(logRunContent);
    if (!m.hasMatch()) {
        return {};
    }
    const QStringList tokens = m.captured(1).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    for (int i = tokens.size() - 1; i >= 0; --i) {
        QString tok = tokens.at(i).trimmed();
        tok.remove(QLatin1Char('"'));
        tok.remove(QLatin1Char('\''));
        if (tok.startsWith(QLatin1String("/var/log/")) && isSafeLogDirectoryPath(tok)) {
            return QDir::cleanPath(tok);
        }
    }
    return {};
}

QString RunitServiceEngine::readServiceFile(const QString &svPath,
                                            const QString &relativeFile,
                                            int maxBytes)
{
    if (svPath.isEmpty() || !isValidServiceFile(relativeFile)) {
        return {};
    }
    const QString fullPath = QDir(svPath).filePath(relativeFile);
    QFile f(fullPath);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QByteArray data = f.read(qMax(1024, maxBytes));
    return QString::fromUtf8(data);
}

QHash<QString, RunitServiceEngine::ProcRunsvSnapshot> RunitServiceEngine::scanProcRunsv() const
{
    QHash<QString, ProcRunsvSnapshot> out;
    QDir proc(m_procDir);
    if (!proc.exists()) {
        return out;
    }

    const double sysUptime = readSystemUptimeSeconds(m_procDir);
    const long ticksPerSec = ::sysconf(_SC_CLK_TCK);
    const double hz = (ticksPerSec > 0) ? static_cast<double>(ticksPerSec) : 100.0;

    QHash<qint64, QString> runsvPidToService;
    QVector<ProcStatInfo> allStats;

    const QStringList pidEntries = proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    allStats.reserve(pidEntries.size());

    for (const QString &entry : pidEntries) {
        if (entry.isEmpty() || !entry.at(0).isDigit()) {
            continue;
        }
        bool ok = false;
        const qint64 pid = entry.toLongLong(&ok);
        if (!ok || pid <= 0) {
            continue;
        }
        const QString base = m_procDir + QLatin1Char('/') + entry;
        const ProcStatInfo st = parseProcStatFile(base + QStringLiteral("/stat"));
        if (!st.valid) {
            continue;
        }
        allStats.append(st);

        if (st.comm == QLatin1String("runsv")) {
            const QStringList cmd = readProcCmdline(base + QStringLiteral("/cmdline"));
            if (cmd.size() >= 2) {
                QString svcName = cmd.at(1).trimmed();
                while (svcName.endsWith(QLatin1Char('/'))) {
                    svcName.chop(1);
                }
                const int slash = svcName.lastIndexOf(QLatin1Char('/'));
                if (slash >= 0) {
                    svcName = svcName.mid(slash + 1);
                }
                if (!svcName.isEmpty()) {
                    runsvPidToService.insert(st.pid, svcName);
                    ProcRunsvSnapshot snap;
                    snap.runsvPid = st.pid;
                    out.insert(svcName, snap);
                }
            }
        }
    }

    if (runsvPidToService.isEmpty()) {
        return out;
    }

    // Match direct children of each runsv process (main supervised daemon + optional logger child).
    for (const ProcStatInfo &st : allStats) {
        if (st.state == 'Z') {
            continue;
        }
        const auto it = runsvPidToService.constFind(st.ppid);
        if (it == runsvPidToService.constEnd()) {
            continue;
        }
        ProcRunsvSnapshot &snap = out[it.value()];
        const bool looksLogger = (st.comm == QLatin1String("svlogd")
                                  || st.comm == QLatin1String("vlogger")
                                  || st.comm == QLatin1String("logger")
                                  || st.comm == QLatin1String("multilog"));
        if (looksLogger) {
            if (snap.logPid == 0) {
                snap.logPid = st.pid;
            }
            continue;
        }

        if (snap.childPid == 0) {
            snap.childPid = st.pid;
            if (sysUptime >= 0.0 && st.startTicks >= 0) {
                const double startSec = static_cast<double>(st.startTicks) / hz;
                const double elapsed = sysUptime - startSec;
                snap.childUptimeSeconds = (elapsed >= 0.0) ? static_cast<qint64>(elapsed) : 0;
            }
            snap.childMemoryBytes = readVmRssBytesFromProc(m_procDir, st.pid);
        }
    }

    return out;
}

qint64 RunitServiceEngine::readPidMemoryBytes(qint64 pid) const
{
    return readVmRssBytesFromProc(m_procDir, pid);
}

QHash<QString, QString> RunitServiceEngine::queryXbpsServiceOwners() const
{
    if (m_svDir != QLatin1String("/etc/sv")) {
        return {};
    }
    const QString xbpsQuery = QStandardPaths::findExecutable(QStringLiteral("xbps-query"));
    if (xbpsQuery.isEmpty()) {
        return {};
    }
    QProcess proc;
    proc.start(xbpsQuery, {QStringLiteral("-o"), QStringLiteral("/etc/sv/*/run")});
    if (!proc.waitForFinished(5000)) {
        proc.kill();
        proc.waitForFinished(500);
        return {};
    }
    if (proc.exitCode() != 0) {
        return {};
    }
    return parseXbpsOwnerOutput(QString::fromUtf8(proc.readAllStandardOutput()));
}

QVector<RunitServiceInfo> RunitServiceEngine::scanServices(bool resolveXbpsOwners,
                                                           const QHash<QString, RunitSvStatusEntry> &svCache) const
{
    QHash<QString, RunitServiceInfo> byName;

    // 1. Discover available service definitions under /etc/sv
    QDir svDirObj(m_svDir);
    if (svDirObj.exists()) {
        const QFileInfoList svEntries = svDirObj.entryInfoList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System, QDir::Name);
        for (const QFileInfo &fi : svEntries) {
            const QString name = fi.fileName();
            if (!isValidServiceName(name)) {
                continue;
            }
            if (!fi.isDir() && !fi.isSymLink()) {
                continue;
            }

            RunitServiceInfo info;
            info.name = name;
            info.svPath = fi.absoluteFilePath();

            if (fi.isSymLink()) {
                info.isAlias = true;
                info.symlinkTarget = fi.symLinkTarget();
                info.aliasTarget = QFileInfo(info.symlinkTarget).fileName();
            }

            const QString inspectPath = info.isAlias && !info.symlinkTarget.isEmpty()
                ? info.symlinkTarget
                : info.svPath;
            const QDir d(inspectPath);
            info.hasRunScript = QFileInfo::exists(d.filePath(QStringLiteral("run")));
            info.hasFinishScript = QFileInfo::exists(d.filePath(QStringLiteral("finish")));
            info.hasCheckScript = QFileInfo::exists(d.filePath(QStringLiteral("check")));
            info.hasConfFile = QFileInfo::exists(d.filePath(QStringLiteral("conf")));
            info.hasLogService = QFileInfo::exists(d.filePath(QStringLiteral("log/run")));
            info.hasDownFile = QFileInfo::exists(d.filePath(QStringLiteral("down")));

            const bool hasSupervise = QFileInfo(d.filePath(QStringLiteral("supervise"))).exists()
                || QFileInfo(d.filePath(QStringLiteral("supervise"))).isSymLink();
            info.isTemplateOrTty = name.startsWith(QLatin1String("agetty-"))
                || name.endsWith(QLatin1String("-generic"))
                || (!info.isAlias && !hasSupervise && !info.hasRunScript);

            if (info.hasRunScript) {
                const QString runText = readServiceFile(inspectPath, QStringLiteral("run"), 8192);
                info.execCommand = extractExecSummary(runText);
            }
            info.description = inferServiceDescription(info.name, info.execCommand);

            byName.insert(name, info);
        }
    }

    // 2. Discover enabled services & broken symlinks under /var/service
    QDir svcDirObj(m_serviceDir);
    if (svcDirObj.exists()) {
        const QFileInfoList enabledEntries = svcDirObj.entryInfoList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System, QDir::Name);
        for (const QFileInfo &fi : enabledEntries) {
            const QString name = fi.fileName();
            if (!isValidServiceName(name)) {
                continue;
            }
            const bool isLink = fi.isSymLink();
            const QString target = isLink ? fi.symLinkTarget() : fi.absoluteFilePath();
            const bool targetExists = isLink ? QFileInfo::exists(target) : fi.exists();

            auto it = byName.find(name);
            if (it == byName.end()) {
                RunitServiceInfo custom;
                custom.name = name;
                custom.svPath = isLink ? target : fi.absoluteFilePath();
                custom.servicePath = fi.absoluteFilePath();
                custom.symlinkTarget = target;
                custom.isTemplateOrTty = name.startsWith(QLatin1String("agetty-"));
                if (targetExists && QFileInfo(target).isDir()) {
                    const QDir d(target);
                    custom.hasRunScript = QFileInfo::exists(d.filePath(QStringLiteral("run")));
                    custom.hasFinishScript = QFileInfo::exists(d.filePath(QStringLiteral("finish")));
                    custom.hasCheckScript = QFileInfo::exists(d.filePath(QStringLiteral("check")));
                    custom.hasConfFile = QFileInfo::exists(d.filePath(QStringLiteral("conf")));
                    custom.hasLogService = QFileInfo::exists(d.filePath(QStringLiteral("log/run")));
                    custom.hasDownFile = QFileInfo::exists(d.filePath(QStringLiteral("down")));
                    if (custom.hasRunScript) {
                        custom.execCommand = extractExecSummary(
                            readServiceFile(target, QStringLiteral("run"), 8192));
                    }
                }
                custom.description = inferServiceDescription(custom.name, custom.execCommand);
                it = byName.insert(name, custom);
            } else {
                it->servicePath = fi.absoluteFilePath();
                if (isLink) {
                    it->symlinkTarget = target;
                }
                if (targetExists && QFileInfo::exists(QDir(target).filePath(QStringLiteral("down")))) {
                    it->hasDownFile = true;
                }
            }

            if (isLink && !targetExists) {
                it->startup = RunitStartupState::BrokenSymlink;
            } else if (it->hasDownFile) {
                it->startup = RunitStartupState::EnabledDown;
            } else {
                it->startup = RunitStartupState::Enabled;
            }
        }
    }

    // 3. Enrich with zero-sudo /proc runsv telemetry & optional authoritative sv status cache
    const QHash<QString, ProcRunsvSnapshot> procSnaps = scanProcRunsv();
    const QHash<QString, QString> xbpsOwners = resolveXbpsOwners ? queryXbpsServiceOwners() : QHash<QString, QString>{};

    QVector<RunitServiceInfo> services;
    services.reserve(byName.size());
    for (auto it = byName.begin(); it != byName.end(); ++it) {
        RunitServiceInfo &info = it.value();

        if (const auto ownIt = xbpsOwners.constFind(info.name); ownIt != xbpsOwners.constEnd()) {
            info.ownerPackage = ownIt.value();
        } else if (info.isAlias && !info.aliasTarget.isEmpty()) {
            if (const auto aliasOwn = xbpsOwners.constFind(info.aliasTarget); aliasOwn != xbpsOwners.constEnd()) {
                info.ownerPackage = aliasOwn.value();
            }
        }

        if (const auto pIt = procSnaps.constFind(info.name); pIt != procSnaps.constEnd()) {
            const ProcRunsvSnapshot &snap = pIt.value();
            info.runsvPid = snap.runsvPid;
            if (snap.childPid > 0) {
                info.runState = RunitRunState::Running;
                info.pid = snap.childPid;
                info.uptimeSeconds = snap.childUptimeSeconds;
                info.memoryBytes = snap.childMemoryBytes;
            } else if (info.isEnabled()) {
                info.runState = RunitRunState::Down;
            }
            if (snap.logPid > 0) {
                info.hasLogStatus = true;
                info.logRunState = RunitRunState::Running;
                info.logPid = snap.logPid;
            }
        } else if (!info.isEnabled()) {
            info.runState = RunitRunState::Down;
        }

        if (const auto svIt = svCache.constFind(info.name); svIt != svCache.constEnd()) {
            const RunitSvStatusEntry &sv = svIt.value();
            info.verifiedBySv = true;
            info.runState = sv.state;
            info.pid = sv.pid;
            info.uptimeSeconds = sv.uptimeSeconds;
            info.hasLogStatus = sv.hasLogStatus;
            info.logRunState = sv.logState;
            info.logPid = sv.logPid;
            info.logUptimeSeconds = sv.logUptimeSeconds;
            info.statusDetail = sv.rawLine;
            if (info.pid > 0 && info.memoryBytes < 0) {
                info.memoryBytes = readPidMemoryBytes(info.pid);
            }
        }

        services.append(std::move(info));
    }

    std::sort(services.begin(), services.end(), [](const RunitServiceInfo &a, const RunitServiceInfo &b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });

    evaluateDiagnostics(services);
    return services;
}

void RunitServiceEngine::evaluateDiagnostics(QVector<RunitServiceInfo> &services)
{
    QSet<QString> enabledNames;
    QStringList enabledNetPeers;
    QStringList enabledSyslogs;
    QStringList enabledFirewalls;
    QStringList enabledDms;
    QStringList enabledNtps;
    QStringList enabledAgettys;

    for (RunitServiceInfo &s : services) {
        s.issues.clear();
        s.isProtected = false;
        s.protectionReason.clear();

        if (s.startup == RunitStartupState::BrokenSymlink) {
            RunitServiceIssue issue;
            issue.severity = RunitIssueSeverity::Critical;
            issue.code = QStringLiteral("broken-symlink");
            issue.title = QCoreApplication::translate("RunitServiceEngine", "Broken symlink in /var/service");
            issue.detail = QCoreApplication::translate(
                               "RunitServiceEngine",
                               "Symlink target '%1' no longer exists. Remove the stale symlink to keep runsvdir clean.")
                               .arg(s.symlinkTarget);
            s.issues.append(issue);
            continue;
        }

        if (!s.isEnabled()) {
            continue;
        }

        enabledNames.insert(s.name);
        if (isNetworkManagerConflictPeer(s.name)) {
            enabledNetPeers.append(s.name);
        }
        if (isSyslogService(s.name)) {
            enabledSyslogs.append(s.name);
        }
        if (isFirewallService(s.name)) {
            enabledFirewalls.append(s.name);
        }
        if (isDisplayManagerService(s.name)) {
            enabledDms.append(s.name);
        }
        if (isNtpService(s.name)) {
            enabledNtps.append(s.name);
        }
        if (s.name.startsWith(QLatin1String("agetty-tty"))) {
            enabledAgettys.append(s.name);
        }
    }

    const bool hasDbus = enabledNames.contains(QStringLiteral("dbus"));
    const bool hasNm = enabledNames.contains(QStringLiteral("NetworkManager"));
    const bool hasSocklog = enabledNames.contains(QStringLiteral("socklog-unix"));
    const bool hasNanoklogd = enabledNames.contains(QStringLiteral("nanoklogd"));

    for (RunitServiceInfo &s : services) {
        // Core system protection rules
        if (s.name == QLatin1String("dbus")) {
            s.isProtected = true;
            s.protectionReason = QCoreApplication::translate(
                "RunitServiceEngine",
                "Core system bus required by KDE Plasma, Polkit, elogind, NetworkManager, and Flatpak.");
        } else if (s.name == QLatin1String("udevd")) {
            s.isProtected = true;
            s.protectionReason = QCoreApplication::translate(
                "RunitServiceEngine",
                "Core device manager (eudev). Stopping or disabling it breaks hardware hotplug and input devices.");
        } else if (isDisplayManagerService(s.name) && s.isEnabled()) {
            s.isProtected = true;
            s.protectionReason = QCoreApplication::translate(
                "RunitServiceEngine",
                "Active graphical display manager. Stopping it terminates your current KDE Plasma session.");
        } else if (s.name.startsWith(QLatin1String("agetty-tty")) && s.isEnabled() && enabledAgettys.size() == 1) {
            s.isProtected = true;
            s.protectionReason = QCoreApplication::translate(
                "RunitServiceEngine",
                "Last enabled virtual console TTY. Disabling it removes local emergency console login.");
        }

        if (!s.isEnabled()) {
            continue;
        }

        // Enabled (normal auto-start) but currently down
        if (s.startup == RunitStartupState::Enabled && s.verifiedBySv && s.runState == RunitRunState::Down) {
            RunitServiceIssue issue;
            issue.severity = RunitIssueSeverity::Critical;
            issue.code = QStringLiteral("enabled-but-down");
            issue.title = QCoreApplication::translate("RunitServiceEngine", "Service is enabled but currently down");
            issue.detail = QCoreApplication::translate(
                "RunitServiceEngine",
                "This service is linked in /var/service without a 'down' file, yet sv reports it as down. Inspect its logs or restart it.");
            s.issues.append(issue);
        }

        // elogind enabled alongside dbus on Plasma 6
        if (s.name == QLatin1String("elogind") && hasDbus) {
            RunitServiceIssue issue;
            issue.severity = RunitIssueSeverity::Warning;
            issue.code = QStringLiteral("elogind-with-dbus");
            issue.title = QCoreApplication::translate("RunitServiceEngine", "elogind explicitly enabled alongside dbus");
            issue.detail = QCoreApplication::translate(
                "RunitServiceEngine",
                "On Void Linux + KDE Plasma, dbus activates elogind automatically on demand. Keeping elogind enabled in /var/service can cause duplicate session/seat conflicts.");
            s.issues.append(issue);
        }

        // Conflicting network managers
        if (hasNm && !enabledNetPeers.isEmpty()
            && (s.name == QLatin1String("NetworkManager") || isNetworkManagerConflictPeer(s.name))) {
            RunitServiceIssue issue;
            issue.severity = RunitIssueSeverity::Warning;
            issue.code = QStringLiteral("network-conflict");
            issue.title = QCoreApplication::translate("RunitServiceEngine", "Conflicting network manager enabled");
            issue.detail = QCoreApplication::translate(
                               "RunitServiceEngine",
                               "NetworkManager is enabled alongside: %1. Running multiple network managers causes dropped connections and DNS conflicts.")
                               .arg(enabledNetPeers.join(QStringLiteral(", ")));
            s.issues.append(issue);
        }

        // Multiple syslogs
        if (enabledSyslogs.size() > 1 && isSyslogService(s.name)) {
            RunitServiceIssue issue;
            issue.severity = RunitIssueSeverity::Warning;
            issue.code = QStringLiteral("syslog-conflict");
            issue.title = QCoreApplication::translate("RunitServiceEngine", "Multiple syslog daemons enabled");
            issue.detail = QCoreApplication::translate(
                               "RunitServiceEngine",
                               "Conflicting syslog services enabled simultaneously: %1. Keep only one syslog daemon enabled.")
                               .arg(enabledSyslogs.join(QStringLiteral(", ")));
            s.issues.append(issue);
        }

        // socklog-unix without nanoklogd
        if (s.name == QLatin1String("socklog-unix") && hasSocklog && !hasNanoklogd) {
            RunitServiceIssue issue;
            issue.severity = RunitIssueSeverity::Warning;
            issue.code = QStringLiteral("socklog-missing-nanoklogd");
            issue.title = QCoreApplication::translate("RunitServiceEngine", "socklog-unix enabled without nanoklogd");
            issue.detail = QCoreApplication::translate(
                "RunitServiceEngine",
                "Enable 'nanoklogd' alongside 'socklog-unix' so kernel ring-buffer messages are captured in /var/log/socklog.");
            s.issues.append(issue);
        }

        // Multiple firewalls
        if (enabledFirewalls.size() > 1 && isFirewallService(s.name)) {
            RunitServiceIssue issue;
            issue.severity = RunitIssueSeverity::Warning;
            issue.code = QStringLiteral("firewall-conflict");
            issue.title = QCoreApplication::translate("RunitServiceEngine", "Multiple firewall services enabled");
            issue.detail = QCoreApplication::translate(
                               "RunitServiceEngine",
                               "Multiple firewall services are enabled simultaneously: %1.")
                               .arg(enabledFirewalls.join(QStringLiteral(", ")));
            s.issues.append(issue);
        }

        // Multiple display managers
        if (enabledDms.size() > 1 && isDisplayManagerService(s.name)) {
            RunitServiceIssue issue;
            issue.severity = RunitIssueSeverity::Warning;
            issue.code = QStringLiteral("dm-conflict");
            issue.title = QCoreApplication::translate("RunitServiceEngine", "Multiple display managers enabled");
            issue.detail = QCoreApplication::translate(
                               "RunitServiceEngine",
                               "Multiple display managers are enabled simultaneously: %1. Enable only one display manager.")
                               .arg(enabledDms.join(QStringLiteral(", ")));
            s.issues.append(issue);
        }

        // Multiple NTP daemons
        if (enabledNtps.size() > 1 && isNtpService(s.name)) {
            RunitServiceIssue issue;
            issue.severity = RunitIssueSeverity::Warning;
            issue.code = QStringLiteral("ntp-conflict");
            issue.title = QCoreApplication::translate("RunitServiceEngine", "Multiple NTP time daemons enabled");
            issue.detail = QCoreApplication::translate(
                               "RunitServiceEngine",
                               "Multiple NTP services are enabled simultaneously: %1.")
                               .arg(enabledNtps.join(QStringLiteral(", ")));
            s.issues.append(issue);
        }
    }
}

QVector<RunitServiceIssue> RunitServiceEngine::previewEnableConflicts(
    const QString &serviceName,
    const QVector<RunitServiceInfo> &currentServices)
{
    QVector<RunitServiceInfo> simulated = currentServices;
    bool found = false;
    for (RunitServiceInfo &s : simulated) {
        if (s.name == serviceName) {
            s.startup = s.hasDownFile ? RunitStartupState::EnabledDown : RunitStartupState::Enabled;
            found = true;
            break;
        }
    }
    if (!found) {
        RunitServiceInfo added;
        added.name = serviceName;
        added.startup = RunitStartupState::Enabled;
        simulated.append(added);
    }

    evaluateDiagnostics(simulated);

    for (const RunitServiceInfo &s : simulated) {
        if (s.name == serviceName) {
            return s.issues;
        }
    }
    return {};
}

RunitActionResult RunitServiceEngine::queryLiveSvStatus(const QStringList &serviceNames,
                                                        const QString &sudoPassword) const
{
    RunitActionResult res;
    QStringList targets;
    targets.reserve(serviceNames.size());
    for (const QString &name : serviceNames) {
        if (isValidServiceName(name)) {
            targets.append(QDir(m_serviceDir).filePath(name));
        }
    }
    if (targets.isEmpty()) {
        res.success = true;
        res.exitCode = 0;
        res.summary = QCoreApplication::translate("RunitServiceEngine", "No enabled services to query.");
        return res;
    }

    QStringList args = {QStringLiteral("status")};
    args.append(targets);

    const SubprocessResult pr = runPrivilegedCommand(QStringLiteral("sv"), args, sudoPassword, 15000);
    res.exitCode = pr.exitCode;
    res.stdOut = pr.stdOut;
    res.stdErr = pr.stdErr;
    res.refreshedStatuses = parseSvStatusOutput(pr.stdOut);

    // Note: `sv status` returns non-zero if any service in the batch is down or warning,
    // even though stdout still contains valid status lines for every queried service!
    if (pr.notFound) {
        res.success = false;
        res.summary = QCoreApplication::translate("RunitServiceEngine", "sv command was not found: %1").arg(pr.stdErr.trimmed());
    } else if (pr.timedOut) {
        res.success = false;
        res.summary = QCoreApplication::translate("RunitServiceEngine", "Timed out while querying sv status.");
    } else if (!res.refreshedStatuses.isEmpty() || pr.exitCode == 0) {
        res.success = true;
        res.summary = QCoreApplication::translate("RunitServiceEngine", "Verified live status for %1 runit service(s).")
                          .arg(res.refreshedStatuses.size());
    } else {
        res.success = false;
        const QString err = pr.stdErr.trimmed().isEmpty() ? pr.stdOut.trimmed() : pr.stdErr.trimmed();
        res.summary = QCoreApplication::translate("RunitServiceEngine", "Failed to query sv status: %1").arg(err);
    }
    return res;
}

RunitActionResult RunitServiceEngine::executeAction(RunitAction action,
                                                    const QString &serviceName,
                                                    const QString &sudoPassword,
                                                    const QStringList &refreshNames) const
{
    RunitActionResult res;
    if (!isValidServiceName(serviceName)) {
        res.summary = QCoreApplication::translate("RunitServiceEngine", "Invalid runit service name: %1").arg(serviceName);
        return res;
    }

    const QString svTarget = QDir(m_svDir).filePath(serviceName);
    const QString svcLink = QDir(m_serviceDir).filePath(serviceName);
    QString effectiveSvDir = svTarget;
    if (!QFileInfo::exists(effectiveSvDir)) {
        const QFileInfo linkFi(svcLink);
        if (linkFi.isSymLink()) {
            const QString symTarget = linkFi.symLinkTarget();
            if (!symTarget.isEmpty() && QFileInfo::exists(symTarget)) {
                effectiveSvDir = symTarget;
            }
        }
    }
    const QString downFile = QDir(effectiveSvDir).filePath(QStringLiteral("down"));

    QString prog;
    QStringList args;

    switch (action) {
    case RunitAction::Start:
        prog = QStringLiteral("sv");
        args = {QStringLiteral("up"), svcLink};
        break;
    case RunitAction::Stop:
        prog = QStringLiteral("sv");
        args = {QStringLiteral("down"), svcLink};
        break;
    case RunitAction::Restart:
        prog = QStringLiteral("sv");
        args = {QStringLiteral("restart"), svcLink};
        break;
    case RunitAction::Reload:
        prog = QStringLiteral("sv");
        args = {QStringLiteral("reload"), svcLink};
        break;
    case RunitAction::Enable:
        if (!QFileInfo::exists(svTarget)) {
            res.summary = QCoreApplication::translate("RunitServiceEngine", "Service directory does not exist: %1").arg(svTarget);
            return res;
        }
        prog = QStringLiteral("ln");
        args = {QStringLiteral("-s"), svTarget, svcLink};
        break;
    case RunitAction::Disable:
    case RunitAction::RemoveBrokenSymlink:
        prog = QStringLiteral("rm");
        args = {QStringLiteral("-f"), svcLink};
        break;
    case RunitAction::SetDownFlag:
        if (!QFileInfo::exists(effectiveSvDir)) {
            res.summary = QCoreApplication::translate("RunitServiceEngine", "Service directory does not exist: %1").arg(effectiveSvDir);
            return res;
        }
        prog = QStringLiteral("touch");
        args = {downFile};
        break;
    case RunitAction::ClearDownFlag:
        prog = QStringLiteral("rm");
        args = {QStringLiteral("-f"), downFile};
        break;
    }

    const SubprocessResult pr = runPrivilegedCommand(prog, args, sudoPassword, 25000);
    res.exitCode = pr.exitCode;
    res.stdOut = pr.stdOut;
    res.stdErr = pr.stdErr;
    res.success = (!pr.notFound && !pr.timedOut && pr.exitCode == 0);

    if (!res.success) {
        const QString err = pr.stdErr.trimmed().isEmpty() ? pr.stdOut.trimmed() : pr.stdErr.trimmed();
        res.summary = QCoreApplication::translate("RunitServiceEngine", "%1 failed for '%2': %3")
                          .arg(actionDisplayName(action), serviceName, err.isEmpty() ? QString::number(pr.exitCode) : err);
        return res;
    }

    res.summary = QCoreApplication::translate("RunitServiceEngine", "%1 succeeded for '%2'.")
                      .arg(actionDisplayName(action), serviceName);

    // Give runsv / runsvdir a brief moment to settle, then collect live sv status in the same operation.
    QStringList namesToQuery = refreshNames;
    if (action == RunitAction::Enable && !namesToQuery.contains(serviceName)) {
        namesToQuery.append(serviceName);
    } else if (action == RunitAction::Disable || action == RunitAction::RemoveBrokenSymlink) {
        namesToQuery.removeAll(serviceName);
    }
    if (!namesToQuery.isEmpty()) {
        QThread::msleep(action == RunitAction::Enable ? 350 : 180);
        const RunitActionResult statusRes = queryLiveSvStatus(namesToQuery, sudoPassword);
        if (statusRes.success) {
            res.refreshedStatuses = statusRes.refreshedStatuses;
        }
    }

    return res;
}

RunitLogResult RunitServiceEngine::readServiceLogs(const RunitServiceInfo &service,
                                                   int maxLines,
                                                   const QString &sudoPassword) const
{
    RunitLogResult res;
    const int limit = qBound(20, maxLines, 2000);

    // 1. Dedicated svlogd directory declared in <svPath>/log/run (e.g. /var/log/<svc>/current)
    QString dedicatedCurrent;
    if (service.hasLogService) {
        const QString inspectPath = (service.isAlias && !service.symlinkTarget.isEmpty())
            ? service.symlinkTarget
            : service.svPath;
        const QString logRun = readServiceFile(inspectPath, QStringLiteral("log/run"), 4096);
        const QString logDir = detectSvlogdDirFromLogRun(logRun);
        if (!logDir.isEmpty()) {
            const QString candidate = QDir(logDir).filePath(QStringLiteral("current"));
            if (QFileInfo::exists(candidate)) {
                dedicatedCurrent = candidate;
            }
        }
    }

    if (!dedicatedCurrent.isEmpty()) {
        bool permDenied = false;
        QStringList lines = readTailLinesFromFile(dedicatedCurrent, kMaxLogTailReadBytes, &permDenied);
        if (!permDenied && !lines.isEmpty()) {
            if (lines.size() > limit) {
                lines = lines.mid(lines.size() - limit);
            }
            res.success = true;
            res.sourcePath = dedicatedCurrent;
            res.lines = lines;
            return res;
        }
        if (permDenied && !sudoPassword.isEmpty()) {
            const SubprocessResult pr = runPrivilegedCommand(
                QStringLiteral("tail"),
                {QStringLiteral("-n"), QString::number(limit), dedicatedCurrent},
                sudoPassword,
                10000);
            if (!pr.notFound && !pr.timedOut && pr.exitCode == 0) {
                res.success = true;
                res.sourcePath = dedicatedCurrent;
                res.lines = pr.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                return res;
            }
            const QString errTxt = pr.stdErr.trimmed().isEmpty() ? pr.stdOut.trimmed() : pr.stdErr.trimmed();
            res.permissionDenied = true;
            res.sourcePath = dedicatedCurrent;
            res.error = errTxt.isEmpty()
                ? QCoreApplication::translate("RunitServiceEngine", "Failed to read %1 with sudo (exit %2).").arg(dedicatedCurrent).arg(pr.exitCode)
                : errTxt;
            return res;
        }
        if (permDenied) {
            res.permissionDenied = true;
            res.sourcePath = dedicatedCurrent;
            res.error = QCoreApplication::translate(
                            "RunitServiceEngine",
                            "Permission denied reading %1. Add your user to the 'socklog' group or click 'Load Logs (sudo)'.")
                            .arg(dedicatedCurrent);
            return res;
        }
    }

    // 2. Fallback: search Void Linux socklog channels (/var/log/socklog/{daemon,everything,auth,kernel,cron}/current)
    const QStringList channels = {
        QStringLiteral("daemon/current"),
        QStringLiteral("everything/current"),
        QStringLiteral("auth/current"),
        QStringLiteral("kernel/current"),
        QStringLiteral("cron/current"),
    };
    const QStringList matchTokens = buildLogMatchTokens(service);

    bool anyPermDenied = false;
    QString deniedPath;
    QString firstReadablePath;

    for (const QString &rel : channels) {
        const QString fullPath = QDir(m_socklogDir).filePath(rel);
        if (!QFileInfo::exists(fullPath)) {
            continue;
        }
        bool permDenied = false;
        QStringList rawLines = readTailLinesFromFile(fullPath, kMaxLogTailReadBytes, &permDenied);
        if (permDenied) {
            if (!sudoPassword.isEmpty()) {
                const SubprocessResult pr = runPrivilegedCommand(
                    QStringLiteral("tail"),
                    {QStringLiteral("-n"), QStringLiteral("1500"), fullPath},
                    sudoPassword,
                    10000);
                if (!pr.notFound && !pr.timedOut && pr.exitCode == 0) {
                    rawLines = pr.stdOut.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                    permDenied = false;
                } else {
                    // Abort immediately on sudo authentication/command failure instead of retrying across all channels
                    const QString errTxt = pr.stdErr.trimmed().isEmpty() ? pr.stdOut.trimmed() : pr.stdErr.trimmed();
                    res.permissionDenied = true;
                    res.sourcePath = fullPath;
                    res.error = errTxt.isEmpty()
                        ? QCoreApplication::translate("RunitServiceEngine", "Failed to read %1 with sudo (exit %2).").arg(fullPath).arg(pr.exitCode)
                        : errTxt;
                    return res;
                }
            }
            if (permDenied) {
                anyPermDenied = true;
                if (deniedPath.isEmpty()) {
                    deniedPath = fullPath;
                }
                continue;
            }
        }

        if (firstReadablePath.isEmpty()) {
            firstReadablePath = fullPath;
        }

        QStringList matched;
        for (const QString &ln : rawLines) {
            const QString low = ln.toLower();
            for (const QString &tok : matchTokens) {
                if (low.contains(tok)) {
                    matched.append(ln);
                    break;
                }
            }
        }
        if (!matched.isEmpty()) {
            if (matched.size() > limit) {
                matched = matched.mid(matched.size() - limit);
            }
            res.success = true;
            res.sourcePath = fullPath;
            res.lines = matched;
            return res;
        }
    }

    if (anyPermDenied) {
        res.permissionDenied = true;
        res.sourcePath = deniedPath;
        res.error = QCoreApplication::translate(
                        "RunitServiceEngine",
                        "Permission denied reading %1. Add your user to the 'socklog' group or click 'Load Logs (sudo)'.")
                        .arg(deniedPath);
        return res;
    }

    res.success = true;
    res.sourcePath = firstReadablePath;
    if (firstReadablePath.isEmpty()) {
        res.error = QCoreApplication::translate(
            "RunitServiceEngine",
            "No socklog or dedicated svlogd log files were found for '%1'.").arg(service.name);
    } else {
        res.error = QCoreApplication::translate(
            "RunitServiceEngine",
            "No recent log lines matching '%1' were found in %2.").arg(service.name, firstReadablePath);
    }
    return res;
}

QString RunitServiceEngine::formatUptime(qint64 seconds)
{
    if (seconds < 0) {
        return QStringLiteral("—");
    }
    if (seconds < 60) {
        return QStringLiteral("%1s").arg(seconds);
    }
    const qint64 mins = seconds / 60;
    const qint64 secs = seconds % 60;
    if (mins < 60) {
        return QStringLiteral("%1m %2s").arg(mins).arg(secs);
    }
    const qint64 hours = mins / 60;
    const qint64 remMins = mins % 60;
    if (hours < 24) {
        return QStringLiteral("%1h %2m").arg(hours).arg(remMins);
    }
    const qint64 days = hours / 24;
    const qint64 remHours = hours % 24;
    return QStringLiteral("%1d %2h").arg(days).arg(remHours);
}

QString RunitServiceEngine::formatMemoryBytes(qint64 bytes)
{
    if (bytes < 0) {
        return QStringLiteral("—");
    }
    const QLocale loc = QLocale::c();
    if (bytes < 1024ll) {
        return QStringLiteral("%1 B").arg(bytes);
    }
    if (bytes < 1024ll * 1024ll) {
        return QStringLiteral("%1 KB").arg(loc.toString(static_cast<double>(bytes) / 1024.0, 'f', 1));
    }
    if (bytes < 1024ll * 1024ll * 1024ll) {
        return QStringLiteral("%1 MB").arg(loc.toString(static_cast<double>(bytes) / (1024.0 * 1024.0), 'f', 1));
    }
    return QStringLiteral("%1 GB").arg(loc.toString(static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0), 'f', 2));
}

QString RunitServiceEngine::actionDisplayName(RunitAction action)
{
    switch (action) {
    case RunitAction::Start:
        return QCoreApplication::translate("RunitServiceEngine", "Start");
    case RunitAction::Stop:
        return QCoreApplication::translate("RunitServiceEngine", "Stop");
    case RunitAction::Restart:
        return QCoreApplication::translate("RunitServiceEngine", "Restart");
    case RunitAction::Reload:
        return QCoreApplication::translate("RunitServiceEngine", "Reload");
    case RunitAction::Enable:
        return QCoreApplication::translate("RunitServiceEngine", "Enable");
    case RunitAction::Disable:
        return QCoreApplication::translate("RunitServiceEngine", "Disable");
    case RunitAction::SetDownFlag:
        return QCoreApplication::translate("RunitServiceEngine", "Set Manual Start (down)");
    case RunitAction::ClearDownFlag:
        return QCoreApplication::translate("RunitServiceEngine", "Restore Auto-Start");
    case RunitAction::RemoveBrokenSymlink:
        return QCoreApplication::translate("RunitServiceEngine", "Remove Broken Symlink");
    }
    return {};
}

QString RunitServiceEngine::runStateDisplayName(RunitRunState state)
{
    switch (state) {
    case RunitRunState::Running:
        return QCoreApplication::translate("RunitServiceEngine", "Running");
    case RunitRunState::Down:
        return QCoreApplication::translate("RunitServiceEngine", "Down");
    case RunitRunState::Finish:
        return QCoreApplication::translate("RunitServiceEngine", "Finishing");
    case RunitRunState::Paused:
        return QCoreApplication::translate("RunitServiceEngine", "Paused");
    case RunitRunState::WantUp:
        return QCoreApplication::translate("RunitServiceEngine", "Starting");
    case RunitRunState::WantDown:
        return QCoreApplication::translate("RunitServiceEngine", "Stopping");
    case RunitRunState::Unknown:
        return QCoreApplication::translate("RunitServiceEngine", "Unknown");
    }
    return {};
}

QString RunitServiceEngine::startupStateDisplayName(RunitStartupState state)
{
    switch (state) {
    case RunitStartupState::Enabled:
        return QCoreApplication::translate("RunitServiceEngine", "Enabled");
    case RunitStartupState::EnabledDown:
        return QCoreApplication::translate("RunitServiceEngine", "Enabled (manual)");
    case RunitStartupState::Disabled:
        return QCoreApplication::translate("RunitServiceEngine", "Disabled");
    case RunitStartupState::BrokenSymlink:
        return QCoreApplication::translate("RunitServiceEngine", "Broken symlink");
    }
    return {};
}

QString RunitServiceEngine::buildCliPreview(RunitAction action,
                                            const QString &serviceName,
                                            const QString &svDir,
                                            const QString &serviceDir)
{
    const QString svTarget = QDir(svDir).filePath(serviceName);
    const QString svcLink = QDir(serviceDir).filePath(serviceName);
    const QString downFile = QDir(svTarget).filePath(QStringLiteral("down"));

    switch (action) {
    case RunitAction::Start:
        return QStringLiteral("sudo sv up %1").arg(svcLink);
    case RunitAction::Stop:
        return QStringLiteral("sudo sv down %1").arg(svcLink);
    case RunitAction::Restart:
        return QStringLiteral("sudo sv restart %1").arg(svcLink);
    case RunitAction::Reload:
        return QStringLiteral("sudo sv reload %1").arg(svcLink);
    case RunitAction::Enable:
        return QStringLiteral("sudo ln -s %1 %2").arg(svTarget, svcLink);
    case RunitAction::Disable:
    case RunitAction::RemoveBrokenSymlink:
        return QStringLiteral("sudo rm -f %1").arg(svcLink);
    case RunitAction::SetDownFlag:
        return QStringLiteral("sudo touch %1").arg(downFile);
    case RunitAction::ClearDownFlag:
        return QStringLiteral("sudo rm -f %1").arg(downFile);
    }
    return {};
}
