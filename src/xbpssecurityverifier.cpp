#include "xbpssecurityverifier.h"

#include "rustbridge.h"
#include "xbpsrepoengine.h"

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

namespace
{
QString localizedTitleForKind(const QString &kind)
{
    if (kind == QLatin1String("destructive-rm-no-preserve-root")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Destructive rm --no-preserve-root command");
    }
    if (kind == QLatin1String("destructive-rm-root-fs")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Destructive recursive removal of critical OS directory");
    }
    if (kind == QLatin1String("destructive-disk-wipe")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Raw disk or block-device wipe command");
    }
    if (kind == QLatin1String("fork-bomb")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Fork bomb denial-of-service payload");
    }
    if (kind == QLatin1String("sudoers-backdoor")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Suspicious sudoers NOPASSWD privilege escalation");
    }
    if (kind == QLatin1String("auth-file-tampering")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Direct tampering with /etc/passwd, /etc/shadow, or root credentials");
    }
    if (kind == QLatin1String("ssh-backdoor")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Suspicious SSH backdoor (authorized_keys or root login modification)");
    }
    if (kind == QLatin1String("dangerous-system-chmod")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Dangerous world-writable or SUID chmod on critical system path");
    }
    if (kind == QLatin1String("remote-code-exec-pipe")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Remote script download piped directly into shell execution");
    }
    if (kind == QLatin1String("reverse-shell")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Reverse shell or unauthorized remote shell execution pattern");
    }
    if (kind == QLatin1String("obfuscated-shell-exec")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Obfuscated (base64/hex) payload piped into shell execution");
    }
    if (kind == QLatin1String("ld-preload-hijack")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Suspicious write to /etc/ld.so.preload (dynamic linker hijack)");
    }
    if (kind == QLatin1String("firewall-disable")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Disabling host firewall rules inside package script");
    }
    if (kind == QLatin1String("script-uses-sudo")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Install script invokes sudo (XBPS scripts already run as root)");
    }
    if (kind == QLatin1String("script-network-download")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Install script performs network download (curl/wget)");
    }
    if (kind == QLatin1String("archive-path-traversal")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Archive contains path traversal ('..') entry");
    }
    if (kind == QLatin1String("sensitive-auth-file-payload")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Package ships sensitive system privilege/authentication file");
    }
    if (kind == QLatin1String("world-writable-system-file")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Package ships world-writable system binary or config");
    }
    if (kind == QLatin1String("unexpected-suid-sgid")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Package contains SUID/SGID binary");
    }
    if (kind == QLatin1String("unsigned-repository")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Package comes from an unsigned repository");
    }
    if (kind == QLatin1String("plaintext-http-repo")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Package repository uses unencrypted HTTP");
    }
    if (kind == QLatin1String("missing-sig2-file")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Missing .sig2 RSA signature file alongside cached archive");
    }
    if (kind == QLatin1String("archive-unreadable")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Could not open package archive for security verification");
    }
    if (kind == QLatin1String("zstd-init-failed")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Failed to initialize Zstandard decoder");
    }
    if (kind == QLatin1String("archive-oversized-tar-entry")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Package archive contains invalid oversized tar entry");
    }
    if (kind == QLatin1String("archive-corrupted-stream") || kind == QLatin1String("archive-empty")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Package archive failed decompression integrity check");
    }
    if (kind == QLatin1String("archive-missing-from-cache")) {
        return QCoreApplication::translate("XbpsSecurityVerifier", "Downloaded .xbps archive was not found for pre-install verification");
    }
    return kind;
}

XbpsSecurityFinding findingFromJson(const QJsonObject &obj)
{
    XbpsSecurityFinding f;
    f.severity = obj.value(QStringLiteral("severity")).toString() == QLatin1String("warning")
        ? XbpsSecuritySeverity::Warning
        : XbpsSecuritySeverity::Critical;
    f.pkgver = obj.value(QStringLiteral("pkgver")).toString();
    f.sourceFile = obj.value(QStringLiteral("source_file")).toString();
    f.lineNumber = obj.value(QStringLiteral("line_number")).toInt(0);
    f.ruleId = obj.value(QStringLiteral("rule_id")).toString();

    const QString kind = obj.value(QStringLiteral("kind")).toString();
    f.title = localizedTitleForKind(kind);

    const QString rawDetail = obj.value(QStringLiteral("detail")).toString();
    const QJsonValue modeVal = obj.value(QStringLiteral("mode_octal"));
    if (modeVal.isDouble()) {
        const quint32 modeOctal = static_cast<quint32>(modeVal.toInt(0));
        f.detail = QCoreApplication::translate("XbpsSecurityVerifier", "%1 (mode %2)")
                       .arg(rawDetail, QString::number(modeOctal & 07777u, 8));
    } else if (kind == QLatin1String("archive-empty")) {
        f.detail = QCoreApplication::translate("XbpsSecurityVerifier", "Archive contained no readable tar entries.");
    } else if (kind == QLatin1String("archive-corrupted-stream")) {
        if (rawDetail == QLatin1String("Truncated or empty Zstandard archive stream.")) {
            f.detail = QCoreApplication::translate("XbpsSecurityVerifier", "Truncated or empty Zstandard archive stream.");
        } else {
            f.detail = QCoreApplication::translate("XbpsSecurityVerifier", "Zstandard decompression error: %1").arg(rawDetail);
        }
    } else {
        f.detail = rawDetail;
    }
    return f;
}

QVector<XbpsSecurityFinding> findingsFromJsonArray(const QJsonArray &arr)
{
    QVector<XbpsSecurityFinding> out;
    out.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        if (v.isObject()) {
            out.append(findingFromJson(v.toObject()));
        }
    }
    return out;
}

QString locatePackageArchive(const XbpsInstallPreviewItem &item, const QString &cacheDir)
{
    QJsonObject req;
    req.insert(QStringLiteral("pkgver"), item.pkgver);
    req.insert(QStringLiteral("arch"), item.arch);
    req.insert(QStringLiteral("repo_url"), item.repoUrl);
    req.insert(QStringLiteral("cache_dir"), cacheDir);

    const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_locate_archive_json, req);
    return resp.value(QStringLiteral("path")).toString();
}
} // namespace

int XbpsSecurityReport::criticalCount() const
{
    int count = 0;
    for (const XbpsSecurityFinding &f : findings) {
        if (f.severity == XbpsSecuritySeverity::Critical) {
            ++count;
        }
    }
    return count;
}

int XbpsSecurityReport::warningCount() const
{
    int count = 0;
    for (const XbpsSecurityFinding &f : findings) {
        if (f.severity == XbpsSecuritySeverity::Warning) {
            ++count;
        }
    }
    return count;
}

QVector<XbpsSecurityFinding> XbpsSecurityVerifier::auditScript(const QString &pkgver,
                                                               const QString &scriptPath,
                                                               const QString &scriptContent)
{
    if (scriptContent.trimmed().isEmpty()) {
        return {};
    }
    QJsonObject req;
    req.insert(QStringLiteral("pkgver"), pkgver);
    req.insert(QStringLiteral("script_path"), scriptPath);
    req.insert(QStringLiteral("script_content"), scriptContent);
    return findingsFromJsonArray(NexoidRust::callJsonArray(&nexoid_audit_script_json, req));
}

QVector<XbpsSecurityFinding> XbpsSecurityVerifier::auditArchiveEntry(const QString &pkgver,
                                                                     const QString &pkgName,
                                                                     const QString &entryPath,
                                                                     quint32 mode,
                                                                     char typeFlag)
{
    if (entryPath.isEmpty()) {
        return {};
    }
    QJsonObject req;
    req.insert(QStringLiteral("pkgver"), pkgver);
    req.insert(QStringLiteral("pkg_name"), pkgName);
    req.insert(QStringLiteral("entry_path"), entryPath);
    req.insert(QStringLiteral("mode"), static_cast<qint64>(mode));
    req.insert(QStringLiteral("type_flag"), static_cast<int>(static_cast<unsigned char>(typeFlag)));
    return findingsFromJsonArray(NexoidRust::callJsonArray(&nexoid_audit_entry_json, req));
}

XbpsSecurityReport XbpsSecurityVerifier::auditArchiveFile(const QString &archivePath,
                                                          const QString &pkgver,
                                                          const QString &repoUrl,
                                                          bool repoRsaSigned,
                                                          bool requireSig2)
{
    QJsonObject req;
    req.insert(QStringLiteral("archive_path"), archivePath);
    req.insert(QStringLiteral("pkgver"), pkgver);
    req.insert(QStringLiteral("repo_url"), repoUrl);
    req.insert(QStringLiteral("repo_rsa_signed"), repoRsaSigned);
    req.insert(QStringLiteral("require_sig2"), requireSig2);

    const QJsonObject obj = NexoidRust::callJsonObject(&nexoid_audit_archive_json, req);
    XbpsSecurityReport report;
    report.passed = obj.value(QStringLiteral("passed")).toBool(false);
    report.packagesScanned = obj.value(QStringLiteral("packages_scanned")).toInt(0);
    report.scriptsInspected = obj.value(QStringLiteral("scripts_inspected")).toInt(0);
    report.archivesMissing = obj.value(QStringLiteral("archives_missing")).toInt(0);
    report.findings = findingsFromJsonArray(obj.value(QStringLiteral("findings")).toArray());
    return report;
}

XbpsSecurityReport XbpsSecurityVerifier::verifyInstallTransaction(
    const XbpsInstallPlan &plan,
    const QVector<XbpsRepoInfo> &repos,
    const QString &cacheDir,
    const std::function<void(int current, int total, const QString &pkgver)> &onProgress)
{
    XbpsSecurityReport combined;

    auto normalizeRepoUrl = [](QString u) {
        while (u.endsWith(QLatin1Char('/'))) {
            u.chop(1);
        }
        return u;
    };
    QHash<QString, bool> repoSignedByUrl;
    for (const XbpsRepoInfo &r : repos) {
        repoSignedByUrl.insert(normalizeRepoUrl(r.url), r.rsaSigned);
    }

    QVector<const XbpsInstallPreviewItem *> targets;
    targets.reserve(plan.items.size());
    for (const XbpsInstallPreviewItem &item : plan.items) {
        const QString act = item.action.toLower();
        if (act == QLatin1String("install")
            || act == QLatin1String("update")
            || act == QLatin1String("reinstall")) {
            targets.append(&item);
        }
    }

    const int totalTargets = targets.size();
    for (int idx = 0; idx < totalTargets; ++idx) {
        const XbpsInstallPreviewItem &item = *targets.at(idx);
        if (onProgress) {
            onProgress(idx + 1, totalTargets, item.pkgver);
        }

        const QString archivePath = locatePackageArchive(item, cacheDir);
        if (archivePath.isEmpty()) {
            ++combined.archivesMissing;
            XbpsSecurityFinding f;
            f.severity = XbpsSecuritySeverity::Critical;
            f.pkgver = item.pkgver;
            f.sourceFile = QStringLiteral("archive");
            f.ruleId = QStringLiteral("archive-missing-from-cache");
            f.title = localizedTitleForKind(QStringLiteral("archive-missing-from-cache"));
            f.detail = QStringLiteral("%1 (%2)").arg(item.pkgver, item.arch);
            combined.findings.append(f);
            continue;
        }

        const bool isRemote = item.repoUrl.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)
            || item.repoUrl.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive);
        const bool rsaSigned = repoSignedByUrl.value(normalizeRepoUrl(item.repoUrl), true);

        const XbpsSecurityReport single = auditArchiveFile(
            archivePath, item.pkgver, item.repoUrl, rsaSigned, isRemote);

        combined.packagesScanned += single.packagesScanned;
        combined.scriptsInspected += single.scriptsInspected;
        combined.archivesMissing += single.archivesMissing;
        combined.findings.append(single.findings);
    }

    const int crit = combined.criticalCount();
    const int warn = combined.warningCount();
    combined.passed = (crit == 0);

    if (crit > 0) {
        combined.logLines.append(
            QCoreApplication::translate("XbpsSecurityVerifier",
                                        "  [SECURITY BLOCKED] Audited %1 package(s) and %2 script(s): %3 critical threat(s), %4 warning(s).")
                .arg(combined.packagesScanned)
                .arg(combined.scriptsInspected)
                .arg(crit)
                .arg(warn));
    } else {
        combined.logLines.append(
            QCoreApplication::translate("XbpsSecurityVerifier",
                                        "  [SECURITY OK] Audited %1 package(s) and %2 script(s): 0 critical threats, %3 warning(s).")
                .arg(combined.packagesScanned)
                .arg(combined.scriptsInspected)
                .arg(warn));
    }

    for (const XbpsSecurityFinding &f : combined.findings) {
        const QString sev = f.severity == XbpsSecuritySeverity::Critical
            ? QStringLiteral("BLOCKED")
            : QStringLiteral("WARN");
        const QString loc = f.lineNumber > 0
            ? QStringLiteral("%1:%2").arg(f.sourceFile).arg(f.lineNumber)
            : f.sourceFile;
        combined.logLines.append(
            QStringLiteral("    [%1] %2 (%3) — %4: %5")
                .arg(sev, f.pkgver, loc, f.title, f.detail));
    }

    return combined;
}
