#include "selfupdateengine.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

#include <cstdio>

namespace
{
bool isValidSourceRepo(const QString &dirPath)
{
    if (dirPath.isEmpty()) {
        return false;
    }
    const QDir dir(dirPath);
    return dir.exists(QStringLiteral(".git"))
        && dir.exists(QStringLiteral("CMakeLists.txt"))
        && dir.exists(QStringLiteral("src/main.cpp"));
}

QString detectInstallPrefixFromBinary(const QString &exePath)
{
    const QFileInfo fi(exePath);
    const QDir binDir = fi.dir();
    if (binDir.dirName() == QLatin1String("bin")) {
        QDir prefixDir = binDir;
        if (prefixDir.cdUp()) {
            return QDir::cleanPath(prefixDir.absolutePath());
        }
    }
#ifdef NEXOID_INSTALL_PREFIX
    const QString compiledPrefix = QString::fromUtf8(NEXOID_INSTALL_PREFIX);
    if (!compiledPrefix.isEmpty()) {
        return QDir::cleanPath(compiledPrefix);
    }
#endif
    return QStringLiteral("/usr/local");
}

bool downloadBytesSync(const QString &urlStr,
                       const QString &acceptHeader,
                       const QString &userAgent,
                       QByteArray *dataOut,
                       QString *errorOut,
                       int timeoutMs = 20000)
{
    const QUrl url(urlStr);
    if (!url.isValid() || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SelfUpdateEngine", "Refusing non-HTTPS update URL: %1").arg(urlStr);
        }
        return false;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req{url};
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", userAgent.toUtf8());
    if (!acceptHeader.isEmpty()) {
        req.setRawHeader("Accept", acceptHeader.toUtf8());
    }

    QNetworkReply *reply = nam.get(req);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    bool timedOut = false;
    bool oversized = false;
    constexpr qint64 kMaxMemoryDownloadBytes = 8 * 1024 * 1024;
    QByteArray payload;

    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        const QByteArray chunk = reply->readAll();
        if (payload.size() + chunk.size() > kMaxMemoryDownloadBytes) {
            oversized = true;
            reply->abort();
            return;
        }
        payload.append(chunk);
    });
    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
        loop.quit();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    timer.start(timeoutMs);
    loop.exec();
    timer.stop();

    const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString errStr = reply->errorString();
    if (!oversized) {
        const QByteArray tail = reply->readAll();
        if (payload.size() + tail.size() > kMaxMemoryDownloadBytes) {
            oversized = true;
        } else {
            payload.append(tail);
        }
    }
    reply->deleteLater();

    if (oversized) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SelfUpdateEngine", "Remote response exceeded safety size limit.");
        }
        return false;
    }

    if (timedOut) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SelfUpdateEngine", "Network request timed out.");
        }
        return false;
    }
    if (netErr != QNetworkReply::NoError) {
        if (errorOut) {
            *errorOut = httpStatus > 0
                ? QStringLiteral("HTTP %1: %2").arg(httpStatus).arg(errStr)
                : errStr;
        }
        return false;
    }
    if (dataOut) {
        *dataOut = payload;
    }
    return true;
}

bool downloadFileSync(const QString &urlStr,
                      const QString &destPath,
                      const QString &userAgent,
                      const std::function<void(qint64, qint64)> &progressCb,
                      QString *errorOut,
                      QString *sha256Out = nullptr,
                      int timeoutMs = 300000)
{
    const QUrl url(urlStr);
    if (!url.isValid() || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SelfUpdateEngine", "Refusing non-HTTPS download URL: %1").arg(urlStr);
        }
        return false;
    }

    QFile outFile(destPath);
    if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SelfUpdateEngine", "Could not open temporary file for writing: %1").arg(destPath);
        }
        return false;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req{url};
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", userAgent.toUtf8());

    QNetworkReply *reply = nam.get(req);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    bool timedOut = false;
    bool writeFailed = false;
    QCryptographicHash hasher(QCryptographicHash::Sha256);

    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        timer.start(timeoutMs); // Reset inactivity timer on data arrival
        const QByteArray chunk = reply->readAll();
        if (!chunk.isEmpty()) {
            if (sha256Out) {
                hasher.addData(chunk);
            }
            if (outFile.write(chunk) != chunk.size()) {
                writeFailed = true;
                reply->abort();
            }
        }
    });
    QObject::connect(reply, &QNetworkReply::downloadProgress, &loop, [&](qint64 rec, qint64 total) {
        if (progressCb) {
            progressCb(rec, total);
        }
    });
    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
        loop.quit();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    timer.start(timeoutMs);
    loop.exec();
    timer.stop();

    if (!writeFailed) {
        const QByteArray tail = reply->readAll();
        if (!tail.isEmpty()) {
            if (sha256Out) {
                hasher.addData(tail);
            }
            if (outFile.write(tail) != tail.size()) {
                writeFailed = true;
            }
        }
    }
    if (!outFile.flush()) {
        writeFailed = true;
    }
    outFile.close();

    const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString errStr = reply->errorString();
    reply->deleteLater();

    if (writeFailed) {
        QFile::remove(destPath);
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SelfUpdateEngine", "Disk write error while downloading update.");
        }
        return false;
    }
    if (timedOut) {
        QFile::remove(destPath);
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SelfUpdateEngine", "Download timed out.");
        }
        return false;
    }
    if (netErr != QNetworkReply::NoError) {
        QFile::remove(destPath);
        if (errorOut) {
            *errorOut = httpStatus > 0
                ? QStringLiteral("HTTP %1: %2").arg(httpStatus).arg(errStr)
                : errStr;
        }
        return false;
    }
    if (sha256Out) {
        *sha256Out = QString::fromLatin1(hasher.result().toHex()).toLower();
    }
    return true;
}

bool runCommandCapture(const QString &program,
                       const QStringList &args,
                       const QString &workingDir,
                       QString *outputOut,
                       QString *errorOut,
                       int timeoutMs = 300000)
{
    QProcess proc;
    proc.setProcessChannelMode(QProcess::MergedChannels);
    if (!workingDir.isEmpty()) {
        proc.setWorkingDirectory(workingDir);
    }
    proc.start(program, args);
    if (!proc.waitForStarted(5000)) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SelfUpdateEngine", "Failed to start %1.").arg(program);
        }
        return false;
    }
    if (!proc.waitForFinished(timeoutMs)) {
        proc.kill();
        proc.waitForFinished(1000);
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SelfUpdateEngine", "Command timed out: %1").arg(program);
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
                ? QCoreApplication::translate("SelfUpdateEngine", "%1 exited with code %2.").arg(program).arg(proc.exitCode())
                : combined;
        }
        return false;
    }
    return true;
}

bool runSudoCommandCapture(const QString &program,
                           const QStringList &args,
                           const QString &sudoPassword,
                           QString *outputOut,
                           QString *errorOut,
                           int timeoutMs = 120000)
{
    const QString sudoBin = QStandardPaths::findExecutable(QStringLiteral("sudo"));
    if (sudoBin.isEmpty()) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SelfUpdateEngine", "sudo executable was not found in PATH.");
        }
        return false;
    }

    QProcess proc;
    proc.setProcessChannelMode(QProcess::MergedChannels);
    QStringList sudoArgs = {QStringLiteral("-S"), QStringLiteral("-p"), QString(), QStringLiteral("--"), program};
    sudoArgs.append(args);
    proc.start(sudoBin, sudoArgs);
    if (!proc.waitForStarted(5000)) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SelfUpdateEngine", "Failed to start sudo.");
        }
        return false;
    }

    QByteArray payload = sudoPassword.toUtf8();
    payload.append('\n');
    proc.write(payload);
    proc.closeWriteChannel();
    payload.fill('\0');

    if (!proc.waitForFinished(timeoutMs)) {
        proc.kill();
        proc.waitForFinished(1000);
        if (errorOut) {
            *errorOut = QCoreApplication::translate("SelfUpdateEngine", "Command timed out: sudo %1").arg(program);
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
                ? QCoreApplication::translate("SelfUpdateEngine", "sudo %1 exited with code %2.").arg(program).arg(proc.exitCode())
                : combined;
        }
        return false;
    }
    return true;
}
} // namespace

QString SelfUpdateEngine::normalizeVersion(const QString &raw)
{
    QString v = raw.trimmed();
    if (v.startsWith(QLatin1Char('v'), Qt::CaseInsensitive)) {
        v = v.mid(1);
    }
    return v.trimmed();
}

int SelfUpdateEngine::compareVersions(const QString &a, const QString &b)
{
    // Strip SemVer build metadata (+...) before comparing
    const QString na = normalizeVersion(a).section(QLatin1Char('+'), 0, 0);
    const QString nb = normalizeVersion(b).section(QLatin1Char('+'), 0, 0);

    const QString mainA = na.section(QLatin1Char('-'), 0, 0);
    const QString mainB = nb.section(QLatin1Char('-'), 0, 0);
    const QString preA = na.contains(QLatin1Char('-')) ? na.section(QLatin1Char('-'), 1) : QString();
    const QString preB = nb.contains(QLatin1Char('-')) ? nb.section(QLatin1Char('-'), 1) : QString();

    const QStringList partsA = mainA.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    const QStringList partsB = mainB.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    const int n = qMax(partsA.size(), partsB.size());

    for (int i = 0; i < n; ++i) {
        const int va = i < partsA.size() ? partsA.at(i).toInt() : 0;
        const int vb = i < partsB.size() ? partsB.at(i).toInt() : 0;
        if (va != vb) {
            return va < vb ? -1 : 1;
        }
    }

    // Final release (empty prerelease) is newer than any prerelease (e.g. 1.0.2 > 1.0.2-rc1).
    if (preA.isEmpty() && !preB.isEmpty()) {
        return 1;
    }
    if (!preA.isEmpty() && preB.isEmpty()) {
        return -1;
    }
    return QString::compare(preA, preB, Qt::CaseInsensitive);
}

QString SelfUpdateEngine::parseSha256Text(const QString &text)
{
    static const QRegularExpression hexRe(QStringLiteral(R"(^([0-9a-fA-F]{64})(?:\s+.*)?$)"));
    const QStringList lines = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &raw : lines) {
        const QRegularExpressionMatch m = hexRe.match(raw.trimmed());
        if (m.hasMatch()) {
            return m.captured(1).toLower();
        }
    }
    return {};
}

ReleaseUpdateInfo SelfUpdateEngine::parseGitHubReleaseJson(const QByteArray &jsonBytes,
                                                           const QString &currentVersion)
{
    ReleaseUpdateInfo info;
    info.currentVersion = normalizeVersion(currentVersion);

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        info.error = QCoreApplication::translate("SelfUpdateEngine", "Invalid GitHub release JSON: %1").arg(parseErr.errorString());
        return info;
    }

    const QJsonObject obj = doc.object();
    const QString tag = obj.value(QStringLiteral("tag_name")).toString().trimmed();
    if (tag.isEmpty()) {
        info.error = QCoreApplication::translate("SelfUpdateEngine", "GitHub release response did not contain tag_name.");
        return info;
    }

    info.latestTag = tag;
    info.latestVersion = normalizeVersion(tag);
    info.releaseTitle = obj.value(QStringLiteral("name")).toString().trimmed();
    if (info.releaseTitle.isEmpty()) {
        info.releaseTitle = QStringLiteral("Nexoid %1").arg(tag);
    }
    info.releaseNotes = obj.value(QStringLiteral("body")).toString().trimmed();
    info.htmlUrl = obj.value(QStringLiteral("html_url")).toString().trimmed();

    const QJsonArray assets = obj.value(QStringLiteral("assets")).toArray();
    for (const QJsonValue &val : assets) {
        const QJsonObject asset = val.toObject();
        const QString name = asset.value(QStringLiteral("name")).toString();
        const QString dlUrl = asset.value(QStringLiteral("browser_download_url")).toString();
        if (name.endsWith(QStringLiteral(".AppImage"), Qt::CaseInsensitive) && info.appImageUrl.isEmpty()) {
            info.appImageName = name;
            info.appImageUrl = dlUrl;
            info.appImageSize = static_cast<qint64>(asset.value(QStringLiteral("size")).toDouble(0));
        } else if (name.endsWith(QStringLiteral(".AppImage.sha256"), Qt::CaseInsensitive) && info.sha256Url.isEmpty()) {
            info.sha256Url = dlUrl;
        }
    }

    info.ok = true;
    info.updateAvailable = compareVersions(info.latestVersion, info.currentVersion) > 0;
    return info;
}

namespace
{
QString spanishAppImageInstructions(const QString &tag)
{
    QString ver = tag.trimmed();
    if (ver.startsWith(QLatin1Char('v'), Qt::CaseInsensitive)) {
        ver.remove(0, 1);
    }
    if (ver.isEmpty()) {
        return {};
    }
    const QString file = QStringLiteral("Nexoid-v%1-x86_64.AppImage").arg(ver);
    return QStringLiteral(
               "### Ejecutar el AppImage (`x86_64`, glibc)\n\n"
               "```sh\n"
               "chmod +x %1\n"
               "./%1\n"
               "```\n\n"
               "Verificar suma de comprobación:\n\n"
               "```sh\n"
               "sha256sum -c %1.sha256\n"
               "```")
        .arg(file);
}
} // namespace

QString SelfUpdateEngine::extractChangelogSection(const QString &changelogMarkdown, const QString &tag)
{
    if (changelogMarkdown.isEmpty() || tag.trimmed().isEmpty()) {
        return {};
    }

    QStringList candidates;
    const QString trimmedTag = tag.trimmed();
    candidates.append(trimmedTag);
    if (trimmedTag.startsWith(QLatin1Char('v'), Qt::CaseInsensitive)) {
        candidates.append(trimmedTag.mid(1));
    } else {
        candidates.prepend(QStringLiteral("v") + trimmedTag);
    }

    const QStringList lines = changelogMarkdown.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        const QString trimmed = lines.at(i).trimmed();
        if (!trimmed.startsWith(QStringLiteral("## ["))) {
            continue;
        }
        const int closeIdx = trimmed.indexOf(QLatin1Char(']'), 4);
        if (closeIdx < 0) {
            continue;
        }
        const QString headingTag = trimmed.mid(4, closeIdx - 4).trimmed();
        bool matches = false;
        for (const QString &candidate : candidates) {
            if (headingTag.compare(candidate, Qt::CaseInsensitive) == 0) {
                matches = true;
                break;
            }
        }
        if (!matches) {
            continue;
        }

        QStringList sectionLines;
        for (int j = i + 1; j < lines.size(); ++j) {
            if (lines.at(j).trimmed().startsWith(QStringLiteral("## ["))) {
                break;
            }
            sectionLines.append(lines.at(j));
        }
        return sectionLines.join(QLatin1Char('\n')).trimmed();
    }
    return {};
}

QString SelfUpdateEngine::localizedReleaseNotes(const QString &englishNotes,
                                                const QString &spanishChangelogMarkdown,
                                                const QString &tag,
                                                const QString &language)
{
    const QString trimmedEnglish = englishNotes.trimmed();
    const bool wantsSpanish = language.trimmed().toLower().startsWith(QStringLiteral("es"));
    if (!wantsSpanish) {
        return trimmedEnglish;
    }

    QString spanishSection = extractChangelogSection(spanishChangelogMarkdown, tag);
    if (spanishSection.isEmpty()) {
        return trimmedEnglish;
    }

    // Preserve the contextual AppImage instructions card shown outside source builds.
    if (trimmedEnglish.contains(QStringLiteral("Running the AppImage"), Qt::CaseInsensitive)
        && !spanishSection.contains(QStringLiteral("Ejecutar el AppImage"), Qt::CaseInsensitive)) {
        const QString appendix = spanishAppImageInstructions(tag);
        if (!appendix.isEmpty()) {
            spanishSection += QStringLiteral("\n\n") + appendix;
        }
    }
    return spanishSection;
}

UpdateEnvironment SelfUpdateEngine::detectEnvironment()
{
    UpdateEnvironment env;
    env.currentVersion = normalizeVersion(QCoreApplication::applicationVersion());
    env.executablePath = QCoreApplication::applicationFilePath();

    // 1. AppImage mode
    const QString appImage = qEnvironmentVariable("APPIMAGE");
    if (!appImage.isEmpty() && QFileInfo::exists(appImage)) {
        env.mode = UpdateInstallMode::AppImage;
        env.appImagePath = QFileInfo(appImage).absoluteFilePath();
        env.executablePath = env.appImagePath;
        const QFileInfo dirFi(QFileInfo(env.appImagePath).absolutePath());
        env.requiresSudo = !dirFi.isWritable();
        return env;
    }

    // 2. Compiled / Source-build mode
    QStringList candidateRepos;
    const QString envRepo = qEnvironmentVariable("NEXOID_SOURCE_DIR");
    if (!envRepo.isEmpty()) {
        candidateRepos.append(envRepo);
    }
#ifdef NEXOID_SOURCE_DIR
    candidateRepos.append(QString::fromUtf8(NEXOID_SOURCE_DIR));
#endif
    // Also check parent of executable (e.g. running directly from <repo>/build/nexoid)
    {
        QDir d(QCoreApplication::applicationDirPath());
        if (d.cdUp()) {
            candidateRepos.append(d.absolutePath());
        }
    }
    candidateRepos.append(QDir::homePath() + QStringLiteral("/Gits/Nexoid"));
    candidateRepos.append(QDir::homePath() + QStringLiteral("/Nexoid"));

    for (const QString &cand : candidateRepos) {
        if (isValidSourceRepo(cand)) {
            env.mode = UpdateInstallMode::SourceBuild;
            env.sourceRepoDir = QDir::cleanPath(cand);
            env.buildDir = env.sourceRepoDir + QStringLiteral("/build");
            env.installPrefix = detectInstallPrefixFromBinary(env.executablePath);
            // If running directly out of <repo>/build/nexoid, keep prefix from compiled default
            if (QDir::cleanPath(QCoreApplication::applicationDirPath()) == QDir::cleanPath(env.buildDir)) {
#ifdef NEXOID_INSTALL_PREFIX
                env.installPrefix = QDir::cleanPath(QString::fromUtf8(NEXOID_INSTALL_PREFIX));
#else
                env.installPrefix = QStringLiteral("/usr/local");
#endif
            }
            const QString binDir = env.installPrefix + QStringLiteral("/bin");
            const QFileInfo binFi(QFileInfo::exists(binDir) ? binDir : env.installPrefix);
            env.requiresSudo = !binFi.isWritable();
            return env;
        }
    }

    env.mode = UpdateInstallMode::UnknownBinary;
    return env;
}

ReleaseUpdateInfo SelfUpdateEngine::fetchLatestRelease(const QString &currentVersion,
                                                       const QString &apiUrl,
                                                       bool fetchSpanishChangelog)
{
    const QString ua = QStringLiteral("Nexoid/%1").arg(normalizeVersion(currentVersion));
    QByteArray body;
    QString err;
    if (!downloadBytesSync(apiUrl, QStringLiteral("application/vnd.github+json"), ua, &body, &err, 15000)) {
        ReleaseUpdateInfo info;
        info.currentVersion = normalizeVersion(currentVersion);
        info.error = err;
        return info;
    }
    ReleaseUpdateInfo info = parseGitHubReleaseJson(body, currentVersion);
    if (info.ok && info.updateAvailable && fetchSpanishChangelog && !info.latestTag.isEmpty()) {
        // Only fetch CHANGELOG_ES.md when an update is actually available and Spanish is needed.
        const QString encodedTag = QString::fromUtf8(QUrl::toPercentEncoding(info.latestTag));
        const QString rawSpanishUrl =
            QStringLiteral("https://raw.githubusercontent.com/NityGS/Nexoid/%1/CHANGELOG_ES.md")
                .arg(encodedTag);
        QByteArray spanishBody;
        QString spanishErr;
        if (downloadBytesSync(rawSpanishUrl, QString(), ua, &spanishBody, &spanishErr, 8000)) {
            info.spanishChangelog = QString::fromUtf8(spanishBody);
        }
    }
    return info;
}

UpdateApplyResult SelfUpdateEngine::applyAppImageUpdate(const UpdateEnvironment &env,
                                                        const ReleaseUpdateInfo &info,
                                                        const ProgressCallback &progressCb)
{
    UpdateApplyResult res;
    if (env.mode != UpdateInstallMode::AppImage || env.appImagePath.isEmpty()) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Not running from an AppImage.");
        return res;
    }
    if (info.appImageUrl.isEmpty() || info.sha256Url.isEmpty()) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Release %1 does not provide both an AppImage and a .sha256 checksum.").arg(info.latestTag);
        return res;
    }

    const QFileInfo targetFi(env.appImagePath);
    const QString targetDir = targetFi.absolutePath();
    if (!QFileInfo(targetDir).isWritable()) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "AppImage directory is not writable: %1").arg(targetDir);
        return res;
    }

    const QString ua = QStringLiteral("Nexoid/%1").arg(env.currentVersion);

    if (progressCb) {
        progressCb(5, QCoreApplication::translate("SelfUpdateEngine", "Fetching SHA-256 checksum…"));
    }
    res.logLines.append(
        QCoreApplication::translate("SelfUpdateEngine", "  [1/4] Fetching checksum: %1")
            .arg(info.sha256Url));

    QByteArray shaBytes;
    QString err;
    if (!downloadBytesSync(info.sha256Url, QString(), ua, &shaBytes, &err, 20000)) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Failed to download SHA-256 checksum: %1").arg(err);
        return res;
    }

    const QString expectedSha = parseSha256Text(QString::fromUtf8(shaBytes));
    if (expectedSha.isEmpty()) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Could not parse a valid SHA-256 digest from %1.").arg(info.sha256Url);
        return res;
    }
    res.logLines.append(
        QCoreApplication::translate("SelfUpdateEngine", "    Expected SHA-256: %1")
            .arg(expectedSha));

    static const QRegularExpression unsafeVerRe(QStringLiteral("[^A-Za-z0-9._-]"));
    QString safeVer = info.latestVersion;
    safeVer.replace(unsafeVerRe, QStringLiteral("_"));
    if (safeVer.isEmpty()) {
        safeVer = QStringLiteral("latest");
    }
    const QString tmpPath = targetDir + QStringLiteral("/.Nexoid-update-%1.tmp").arg(safeVer);
    if (progressCb) {
        progressCb(10, QCoreApplication::translate("SelfUpdateEngine", "Downloading %1…").arg(info.appImageName));
    }
    res.logLines.append(
        QCoreApplication::translate("SelfUpdateEngine", "  [2/4] Downloading %1…")
            .arg(info.appImageUrl));

    QString actualSha;
    if (!downloadFileSync(
            info.appImageUrl,
            tmpPath,
            ua,
            [&](qint64 rec, qint64 total) {
                if (!progressCb) {
                    return;
                }
                const qint64 denom = total > 0 ? total : info.appImageSize;
                int pct = 10;
                if (denom > 0) {
                    pct = 10 + static_cast<int>((rec * 75) / denom);
                    pct = qBound(10, pct, 85);
                }
                progressCb(pct, QCoreApplication::translate("SelfUpdateEngine", "Downloading %1 (%2%)…").arg(info.appImageName).arg(pct));
            },
            &err,
            &actualSha)) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Failed to download AppImage: %1").arg(err);
        return res;
    }

    if (progressCb) {
        progressCb(90, QCoreApplication::translate("SelfUpdateEngine", "Verifying SHA-256 integrity…"));
    }
    res.logLines.append(
        QCoreApplication::translate("SelfUpdateEngine", "  [3/4] Verifying SHA-256 checksum…"));

    if (actualSha.isEmpty() || actualSha != expectedSha) {
        QFile::remove(tmpPath);
        res.error = QCoreApplication::translate("SelfUpdateEngine", "SHA-256 checksum mismatch! Expected %1, got %2. Update aborted.")
                        .arg(expectedSha, actualSha);
        return res;
    }
    res.logLines.append(
        QCoreApplication::translate("SelfUpdateEngine", "    [OK] SHA-256 verified."));

    if (!QFile::setPermissions(tmpPath,
                               QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                                   | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                                   | QFileDevice::ReadOther | QFileDevice::ExeOther)) {
        QFile::remove(tmpPath);
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Failed to mark downloaded AppImage executable.");
        return res;
    }

    if (progressCb) {
        progressCb(96, QCoreApplication::translate("SelfUpdateEngine", "Installing updated AppImage…"));
    }
    res.logLines.append(
        QCoreApplication::translate("SelfUpdateEngine", "  [4/4] Atomically replacing %1")
            .arg(env.appImagePath));

    if (std::rename(tmpPath.toLocal8Bit().constData(), env.appImagePath.toLocal8Bit().constData()) != 0) {
        QFile::remove(tmpPath);
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Failed to replace AppImage file atomically at %1.").arg(env.appImagePath);
        return res;
    }

    if (progressCb) {
        progressCb(100, QCoreApplication::translate("SelfUpdateEngine", "Update installed."));
    }
    res.success = true;
    res.restartReady = true;
    res.relaunchExecutable = env.appImagePath;
    res.summary = QCoreApplication::translate("SelfUpdateEngine", "Updated Nexoid AppImage to %1 (SHA-256 verified)").arg(info.latestTag);
    return res;
}

UpdateApplyResult SelfUpdateEngine::applySourceBuildUpdate(const UpdateEnvironment &env,
                                                           const ReleaseUpdateInfo &info,
                                                           const QString &sudoPassword,
                                                           const ProgressCallback &progressCb)
{
    UpdateApplyResult res;
    if (env.mode != UpdateInstallMode::SourceBuild || !isValidSourceRepo(env.sourceRepoDir)) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Local Nexoid source repository was not found.");
        return res;
    }

    const QString gitBin = QStandardPaths::findExecutable(QStringLiteral("git"));
    const QString cmakeBin = QStandardPaths::findExecutable(QStringLiteral("cmake"));
    const QString ctestBin = QStandardPaths::findExecutable(QStringLiteral("ctest"));
    if (gitBin.isEmpty() || cmakeBin.isEmpty() || ctestBin.isEmpty()) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "git, cmake, and ctest are required to update a source build.");
        return res;
    }

    QString out;
    QString err;

    // 1. Ensure working tree is clean before pulling
    if (progressCb) {
        progressCb(8, QCoreApplication::translate("SelfUpdateEngine", "Checking local repository status…"));
    }
    if (!runCommandCapture(gitBin, {QStringLiteral("-C"), env.sourceRepoDir, QStringLiteral("status"), QStringLiteral("--porcelain")},
                           env.sourceRepoDir, &out, &err, 15000)) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Failed to check git status: %1").arg(err);
        return res;
    }
    if (!out.isEmpty()) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Local uncommitted changes detected in %1. Commit or stash them before auto-updating.")
                        .arg(env.sourceRepoDir);
        return res;
    }

    // 2. Fetch & fast-forward pull from origin/main
    if (progressCb) {
        progressCb(18, QCoreApplication::translate("SelfUpdateEngine", "Fetching updates from GitHub…"));
    }
    res.logLines.append(
        QCoreApplication::translate("SelfUpdateEngine", "  [1/5] Fetching tags & commits from origin…"));
    if (!runCommandCapture(gitBin, {QStringLiteral("-C"), env.sourceRepoDir, QStringLiteral("fetch"), QStringLiteral("--tags"), QStringLiteral("origin")},
                           env.sourceRepoDir, &out, &err, 60000)) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "git fetch failed: %1").arg(err);
        return res;
    }

    if (progressCb) {
        progressCb(30, QCoreApplication::translate("SelfUpdateEngine", "Pulling %1…").arg(info.latestTag));
    }
    res.logLines.append(
        QCoreApplication::translate("SelfUpdateEngine", "  [2/5] Pulling origin/main (fast-forward)…"));
    if (!runCommandCapture(gitBin, {QStringLiteral("-C"), env.sourceRepoDir, QStringLiteral("pull"), QStringLiteral("--ff-only"), QStringLiteral("origin"), QStringLiteral("main")},
                           env.sourceRepoDir, &out, &err, 60000)) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "git pull --ff-only failed: %1").arg(err);
        return res;
    }
    for (const QString &line : out.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        res.logLines.append(QStringLiteral("    ") + line);
    }

    // 3. Configure (if build/ missing) & compile Release
    if (!QFileInfo::exists(env.buildDir + QStringLiteral("/CMakeCache.txt"))) {
        const bool hasNinja = !QStandardPaths::findExecutable(QStringLiteral("ninja")).isEmpty();
        if (progressCb) {
            progressCb(40, QCoreApplication::translate("SelfUpdateEngine", "Configuring CMake (Release)…"));
        }
        res.logLines.append(
            QCoreApplication::translate("SelfUpdateEngine", "  [3/5] Configuring CMake in %1…")
                .arg(env.buildDir));
        QStringList cfgArgs = {QStringLiteral("-S"), env.sourceRepoDir, QStringLiteral("-B"), env.buildDir};
        if (hasNinja) {
            cfgArgs << QStringLiteral("-G") << QStringLiteral("Ninja");
        }
        cfgArgs << QStringLiteral("-DCMAKE_BUILD_TYPE=Release");
        if (!runCommandCapture(cmakeBin, cfgArgs, env.sourceRepoDir, &out, &err, 120000)) {
            res.error = QCoreApplication::translate("SelfUpdateEngine", "CMake configure failed: %1").arg(err);
            return res;
        }
    }

    if (progressCb) {
        progressCb(55, QCoreApplication::translate("SelfUpdateEngine", "Compiling Nexoid %1…").arg(info.latestTag));
    }
    res.logLines.append(
        QCoreApplication::translate("SelfUpdateEngine", "  [3/5] Compiling Nexoid…"));
    if (!runCommandCapture(cmakeBin, {QStringLiteral("--build"), env.buildDir, QStringLiteral("--parallel")},
                           env.sourceRepoDir, &out, &err, 600000)) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Build failed: %1").arg(err);
        for (const QString &line : out.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            res.logLines.append(QStringLiteral("    ") + line);
        }
        return res;
    }

    // 4. Run CTest suite before installing
    if (progressCb) {
        progressCb(78, QCoreApplication::translate("SelfUpdateEngine", "Running unit tests (CTest)…"));
    }
    res.logLines.append(
        QCoreApplication::translate("SelfUpdateEngine", "  [4/5] Running CTest verification…"));
    if (!runCommandCapture(ctestBin, {QStringLiteral("--test-dir"), env.buildDir, QStringLiteral("--output-on-failure")},
                           env.sourceRepoDir, &out, &err, 120000)) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Unit tests failed — installation aborted:\n%1").arg(err);
        for (const QString &line : out.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            res.logLines.append(QStringLiteral("    ") + line);
        }
        return res;
    }
    res.logLines.append(
        QCoreApplication::translate("SelfUpdateEngine", "    [OK] All unit tests passed."));

    // 5. Install to env.installPrefix
    if (progressCb) {
        progressCb(90, QCoreApplication::translate("SelfUpdateEngine", "Installing to %1…").arg(env.installPrefix));
    }
    const QStringList installArgs = {QStringLiteral("--install"), env.buildDir, QStringLiteral("--prefix"), env.installPrefix};
    res.logLines.append(
        QCoreApplication::translate("SelfUpdateEngine", "  [5/5] Installing to %1…")
            .arg(env.installPrefix));

    const bool installed = env.requiresSudo
        ? runSudoCommandCapture(cmakeBin, installArgs, sudoPassword, &out, &err, 120000)
        : runCommandCapture(cmakeBin, installArgs, env.sourceRepoDir, &out, &err, 120000);
    if (!installed) {
        res.error = QCoreApplication::translate("SelfUpdateEngine", "Install failed: %1").arg(err);
        return res;
    }
    for (const QString &line : out.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        res.logLines.append(QStringLiteral("    ") + line);
    }

    if (progressCb) {
        progressCb(100, QCoreApplication::translate("SelfUpdateEngine", "Update installed."));
    }
    res.success = true;
    res.restartReady = true;
    res.relaunchExecutable = env.installPrefix + QStringLiteral("/bin/nexoid");
    if (!QFileInfo::exists(res.relaunchExecutable)) {
        res.relaunchExecutable = env.executablePath;
    }
    res.summary = QCoreApplication::translate("SelfUpdateEngine", "Rebuilt and installed Nexoid %1 to %2").arg(info.latestTag, env.installPrefix);
    return res;
}

bool SelfUpdateEngine::relaunchApplication(const QString &executablePath, bool isAppImage)
{
    if (executablePath.isEmpty() || !QFileInfo::exists(executablePath)) {
        return false;
    }

    QProcessEnvironment cleanEnv = QProcessEnvironment::systemEnvironment();
    const QString appDir = cleanEnv.value(QStringLiteral("APPDIR"));
    cleanEnv.remove(QStringLiteral("XDG_ACTIVATION_TOKEN"));
    cleanEnv.remove(QStringLiteral("DESKTOP_STARTUP_ID"));
    if (isAppImage || !appDir.isEmpty()) {
        cleanEnv.remove(QStringLiteral("APPIMAGE"));
        cleanEnv.remove(QStringLiteral("APPDIR"));
        cleanEnv.remove(QStringLiteral("OWD"));
        cleanEnv.remove(QStringLiteral("ARGV0"));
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
                if (!cleanEnv.contains(var)) {
                    continue;
                }
                const QStringList parts = cleanEnv.value(var).split(QLatin1Char(':'), Qt::SkipEmptyParts);
                QStringList kept;
                kept.reserve(parts.size());
                for (const QString &seg : parts) {
                    const QString c = QDir::cleanPath(seg);
                    if (c != appDirNorm && !c.startsWith(appDirPrefix)) {
                        kept.append(seg);
                    }
                }
                if (kept.isEmpty()) {
                    cleanEnv.remove(var);
                } else {
                    cleanEnv.insert(var, kept.join(QLatin1Char(':')));
                }
            }
        }
    }

    const QString setsidBin = QStandardPaths::findExecutable(QStringLiteral("setsid"));
    QProcess proc;
    proc.setProcessEnvironment(cleanEnv);
    proc.setStandardInputFile(QProcess::nullDevice());
    proc.setStandardOutputFile(QProcess::nullDevice());
    proc.setStandardErrorFile(QProcess::nullDevice());

    if (!setsidBin.isEmpty()) {
        proc.setProgram(setsidBin);
        proc.setArguments({QStringLiteral("-f"), QStringLiteral("--"), executablePath});
    } else {
        proc.setProgram(executablePath);
        proc.setArguments({});
    }
    return proc.startDetached();
}
