#include "appimagemanager.h"
#include "rustbridge.h"
#include "translationengine.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unistd.h>

namespace
{
constexpr qint64 kCopyChunkBytes = 256 * 1024;
constexpr qint64 kMaxIconBytes = 4 * 1024 * 1024;

QString cleanAbs(const QString &path)
{
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

QString sanitizeSingleLine(const QString &value)
{
    QString out = value;
    out.replace(QLatin1Char('\r'), QLatin1Char(' '));
    out.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return out.trimmed();
}

QString shellSingleQuote(const QString &value)
{
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

bool isValidPngBytes(const QByteArray &data)
{
    return nexoid_appimg_detect_icon(
               reinterpret_cast<const std::uint8_t *>(data.constData()),
               static_cast<std::size_t>(data.size()))
           == 1;
}

bool isValidSvgBytes(const QByteArray &data)
{
    return nexoid_appimg_detect_icon(
               reinterpret_cast<const std::uint8_t *>(data.constData()),
               static_cast<std::size_t>(data.size()))
           == 2;
}

QString extractFieldCodeFromExec(const QString &execLine)
{
    static const QStringList validCodes = {
        QStringLiteral("%U"),
        QStringLiteral("%F"),
        QStringLiteral("%u"),
        QStringLiteral("%f"),
    };
    static const QRegularExpression wsRe(QStringLiteral("\\s+"));
    const QStringList tokens = execLine.split(wsRe, Qt::SkipEmptyParts);
    for (const QString &tok : tokens) {
        if (validCodes.contains(tok)) {
            return tok;
        }
    }
    return {};
}

QString readRawSymlinkTarget(const QString &path)
{
    const QByteArray encoded = QFile::encodeName(path);
    char buf[4096];
    const ssize_t len = ::readlink(encoded.constData(), buf, sizeof(buf) - 1);
    if (len <= 0) {
        return {};
    }
    buf[len] = '\0';
    return QFile::decodeName(QByteArray(buf, static_cast<int>(len)));
}

QProcessEnvironment buildSafeExtractEnvironment()
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove(QStringLiteral("APPIMAGE"));
    env.remove(QStringLiteral("APPDIR"));
    env.remove(QStringLiteral("OWD"));
    env.remove(QStringLiteral("ARGV0"));
    env.remove(QStringLiteral("DISPLAY"));
    env.remove(QStringLiteral("WAYLAND_DISPLAY"));
    env.remove(QStringLiteral("XDG_ACTIVATION_TOKEN"));
    env.remove(QStringLiteral("DESKTOP_STARTUP_ID"));
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    env.insert(QStringLiteral("APPIMAGE_SILENT_INSTALL"), QStringLiteral("1"));
    return env;
}

bool runExtractPattern(const QString &execPath,
                       const QString &workDir,
                       const QString &pattern,
                       int timeoutMs = 15000)
{
    QProcess proc;
    proc.setWorkingDirectory(workDir);
    proc.setProcessEnvironment(buildSafeExtractEnvironment());
    proc.setStandardInputFile(QProcess::nullDevice());
    QStringList args = {QStringLiteral("--appimage-extract")};
    if (!pattern.isEmpty()) {
        args.append(pattern);
    }
    proc.start(execPath, args);
    if (!proc.waitForFinished(timeoutMs)) {
        proc.kill();
        proc.waitForFinished(1000);
        return false;
    }
    return proc.exitCode() == 0;
}

struct ParsedInnerDesktop {
    bool valid = false;
    QString name;
    QString genericName;
    QString genericNameEs;
    QString comment;
    QString commentEs;
    QString icon;
    QString categories;
    QString startupWMClass;
    QString mimeType;
    QString execLine;
    QString version;
    bool terminal = false;
};

ParsedInnerDesktop parseInnerDesktopFile(const QString &filePath)
{
    ParsedInnerDesktop out;
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return out;
    }
    QTextStream in(&f);
    bool inMain = false;
    bool seenMain = false;
    QString desktopVersionField;
    QString appImageVersionField;
    int commentEsPrio = 0;
    int genericEsPrio = 0;

    auto spanishKeyPriority = [](const QString &key, const QString &base) -> int {
        if (key == base + QStringLiteral("[es_ES]")) {
            return 3;
        }
        if (key == base + QStringLiteral("[es]")) {
            return 2;
        }
        if (key.startsWith(base + QStringLiteral("[es_")) && key.endsWith(QLatin1Char(']'))) {
            return 1;
        }
        return 0;
    };

    while (!in.atEnd()) {
        const QString line = in.readLine().trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
            if (seenMain) {
                break;
            }
            inMain = (line == QLatin1String("[Desktop Entry]"));
            if (inMain) {
                seenMain = true;
            }
            continue;
        }
        if (!inMain) {
            continue;
        }
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) {
            continue;
        }
        const QString key = line.left(eq).trimmed();
        const QString value = line.mid(eq + 1).trimmed();
        if (key.contains(QLatin1Char('['))) {
            if (const int p = spanishKeyPriority(key, QStringLiteral("Comment")); p > commentEsPrio) {
                commentEsPrio = p;
                out.commentEs = value;
            } else if (const int gp = spanishKeyPriority(key, QStringLiteral("GenericName")); gp > genericEsPrio) {
                genericEsPrio = gp;
                out.genericNameEs = value;
            }
            continue;
        }
        if (key == QLatin1String("Name")) {
            out.name = value;
        } else if (key == QLatin1String("GenericName")) {
            out.genericName = value;
        } else if (key == QLatin1String("Comment")) {
            out.comment = value;
        } else if (key == QLatin1String("Icon")) {
            out.icon = value;
        } else if (key == QLatin1String("Categories")) {
            out.categories = value;
        } else if (key == QLatin1String("StartupWMClass")) {
            out.startupWMClass = value;
        } else if (key == QLatin1String("MimeType")) {
            out.mimeType = value;
        } else if (key == QLatin1String("Exec")) {
            out.execLine = value;
        } else if (key == QLatin1String("Terminal")) {
            out.terminal = (value.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0);
        } else if (key == QLatin1String("X-AppImage-Version")) {
            appImageVersionField = value;
        } else if (key == QLatin1String("Version")) {
            desktopVersionField = value;
        }
    }

    if (!appImageVersionField.isEmpty()) {
        out.version = appImageVersionField;
    } else if (!desktopVersionField.isEmpty()
               && desktopVersionField != QLatin1String("1.0")
               && desktopVersionField != QLatin1String("1.1")
               && desktopVersionField != QLatin1String("1.5")) {
        // FreeDesktop Version= is usually spec version 1.0, only use if non-spec version string.
        out.version = desktopVersionField;
    }
    out.valid = seenMain && !out.name.isEmpty();
    return out;
}

bool tryLoadIconFile(const QString &filePath, QByteArray *bytesOut, QString *extOut)
{
    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile() || fi.size() <= 0 || fi.size() > kMaxIconBytes) {
        return false;
    }
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray data = f.read(kMaxIconBytes + 1);
    if (data.size() > kMaxIconBytes) {
        return false;
    }
    if (isValidPngBytes(data)) {
        if (bytesOut) {
            *bytesOut = data;
        }
        if (extOut) {
            *extOut = QStringLiteral("png");
        }
        return true;
    }
    if (isValidSvgBytes(data)) {
        if (bytesOut) {
            *bytesOut = data;
        }
        if (extOut) {
            *extOut = QStringLiteral("svg");
        }
        return true;
    }
    return false;
}

int scoreIconPath(const QString &path, const QString &iconName)
{
    const QString low = path.toLower();
    int score = 0;
    if (!iconName.isEmpty() && QFileInfo(path).completeBaseName().compare(iconName, Qt::CaseInsensitive) == 0) {
        score += 1000;
    }
    if (low.endsWith(QStringLiteral(".svg"))) {
        score += 500;
    } else if (low.endsWith(QStringLiteral(".png"))) {
        score += 300;
    }
    if (low.contains(QStringLiteral("512x512"))) {
        score += 260;
    } else if (low.contains(QStringLiteral("256x256"))) {
        score += 250;
    } else if (low.contains(QStringLiteral("128x128"))) {
        score += 200;
    } else if (low.contains(QStringLiteral("64x64"))) {
        score += 120;
    } else if (low.contains(QStringLiteral("48x48"))) {
        score += 80;
    } else if (low.contains(QStringLiteral("scalable"))) {
        score += 240;
    }
    if (QFileInfo(path).fileName() == QLatin1String(".DirIcon")) {
        score += 180;
    }
    return score;
}

bool pickBestExtractedIcon(const QString &squashRoot,
                           const QString &iconName,
                           QByteArray *bytesOut,
                           QString *extOut)
{
    // First check .DirIcon directly if it resolved to a real image file.
    const QString dirIcon = squashRoot + QStringLiteral("/.DirIcon");
    if (QFileInfo::exists(dirIcon)) {
        if (tryLoadIconFile(dirIcon, bytesOut, extOut)) {
            return true;
        }
    }

    QStringList candidates;
    QDirIterator it(squashRoot,
                    QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = it.next();
        const QString low = p.toLower();
        if (low.endsWith(QStringLiteral(".png")) || low.endsWith(QStringLiteral(".svg"))) {
            candidates.append(p);
        }
    }

    std::sort(candidates.begin(), candidates.end(), [&](const QString &a, const QString &b) {
        const int sa = scoreIconPath(a, iconName);
        const int sb = scoreIconPath(b, iconName);
        if (sa != sb) {
            return sa > sb;
        }
        return QFileInfo(a).size() > QFileInfo(b).size();
    });

    for (const QString &cand : candidates) {
        if (tryLoadIconFile(cand, bytesOut, extOut)) {
            return true;
        }
    }
    return false;
}

QString cleanRelativeSquashTarget(QString target)
{
    target = target.trimmed();
    while (target.startsWith(QStringLiteral("./"))) {
        target = target.mid(2);
    }
    while (target.startsWith(QLatin1Char('/'))) {
        target = target.mid(1);
    }
    if (target.contains(QStringLiteral(".."))) {
        return {};
    }
    return target;
}
} // namespace

QString AppImageManager::defaultRootDir()
{
    return QStringLiteral("/nexoidappimg");
}

QString AppImageManager::desktopIdForSlug(const QString &slug)
{
    return QStringLiteral("nexoid-appimage-") + sanitizeSlug(slug);
}

QString AppImageManager::metadataFileName()
{
    return QStringLiteral("nexoid-appimage.json");
}

QString AppImageManager::launcherScriptFileName()
{
    return QStringLiteral("launch.sh");
}

AppImageManager::AppImageManager(const QString &rootDir, const QString &homeDir)
    : m_rootDir(cleanAbs(rootDir.isEmpty() ? defaultRootDir() : rootDir))
    , m_homeDir(cleanAbs(homeDir.isEmpty() ? QDir::homePath() : homeDir))
{
}

QString AppImageManager::desktopApplicationsDir() const
{
    return m_homeDir + QStringLiteral("/.local/share/applications");
}

bool AppImageManager::rootDirExists() const
{
    const QFileInfo fi(m_rootDir);
    return fi.exists() && fi.isDir();
}

bool AppImageManager::rootDirReady() const
{
    const QFileInfo fi(m_rootDir);
    if (!fi.exists() || !fi.isDir()) {
        return false;
    }
    return ::access(QFile::encodeName(m_rootDir).constData(), W_OK | X_OK | R_OK) == 0;
}

bool AppImageManager::runSudoCommand(const QString &program,
                                     const QStringList &args,
                                     const QString &sudoPassword,
                                     QString *errorOut)
{
    const QString sudoBin = QStandardPaths::findExecutable(QStringLiteral("sudo"));
    if (sudoBin.isEmpty()) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "sudo executable not found in PATH.");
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
            *errorOut = QCoreApplication::translate("AppImageManager", "Failed to start sudo.");
        }
        return false;
    }

    QByteArray payload = sudoPassword.toUtf8();
    payload.append('\n');
    proc.write(payload);
    proc.closeWriteChannel();
    payload.fill('\0');

    if (!proc.waitForFinished(30000)) {
        proc.kill();
        proc.waitForFinished(1000);
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Timed out running %1.").arg(program);
        }
        return false;
    }

    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        if (errorOut) {
            const QString combined = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
            *errorOut = combined.isEmpty()
                ? QCoreApplication::translate("AppImageManager", "%1 exited with code %2.")
                      .arg(program)
                      .arg(proc.exitCode())
                : combined;
        }
        return false;
    }
    return true;
}

bool AppImageManager::initializeRootDir(const QString &sudoPassword,
                                        QString *errorOut,
                                        QStringList *logLinesOut) const
{
    if (rootDirReady()) {
        return true;
    }

    // Try unprivileged creation first (works in tests or when parent is user-writable).
    if (!rootDirExists() && QDir().mkpath(m_rootDir) && rootDirReady()) {
        if (logLinesOut) {
            logLinesOut->append(
                QCoreApplication::translate("AppImageManager", "  Created AppImage root directory: %1")
                    .arg(m_rootDir));
        }
        return true;
    }

    if (sudoPassword.isEmpty()) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate(
                            "AppImageManager",
                            "Administrator permissions (sudo) are required to create or configure %1.")
                            .arg(m_rootDir);
        }
        return false;
    }

    const QString ownerSpec = QStringLiteral("%1:%2")
                                  .arg(static_cast<qulonglong>(::getuid()))
                                  .arg(static_cast<qulonglong>(::getgid()));

    const QString mkdirBin = QStandardPaths::findExecutable(QStringLiteral("mkdir"));
    const QString chownBin = QStandardPaths::findExecutable(QStringLiteral("chown"));
    const QString chmodBin = QStandardPaths::findExecutable(QStringLiteral("chmod"));

    if (!runSudoCommand(mkdirBin.isEmpty() ? QStringLiteral("/bin/mkdir") : mkdirBin,
                        {QStringLiteral("-p"), QStringLiteral("--"), m_rootDir},
                        sudoPassword,
                        errorOut)) {
        return false;
    }
    if (!runSudoCommand(chownBin.isEmpty() ? QStringLiteral("/bin/chown") : chownBin,
                        {ownerSpec, QStringLiteral("--"), m_rootDir},
                        sudoPassword,
                        errorOut)) {
        return false;
    }
    if (!runSudoCommand(chmodBin.isEmpty() ? QStringLiteral("/bin/chmod") : chmodBin,
                        {QStringLiteral("0755"), QStringLiteral("--"), m_rootDir},
                        sudoPassword,
                        errorOut)) {
        return false;
    }

    if (logLinesOut) {
        logLinesOut->append(
            QCoreApplication::translate("AppImageManager", "  Initialized %1 (owned by uid:gid %2, mode 0755).")
                .arg(m_rootDir, ownerSpec));
    }
    return rootDirReady();
}

bool AppImageManager::ensureDirectoryWritable(const QString &dirPath,
                                              const QString &sudoPassword,
                                              QString *errorOut) const
{
    const QString cleaned = cleanAbs(dirPath);
    if (QFileInfo::exists(cleaned)
        && ::access(QFile::encodeName(cleaned).constData(), W_OK | X_OK | R_OK) == 0) {
        return true;
    }
    if (sudoPassword.isEmpty()) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate(
                            "AppImageManager",
                            "Directory %1 is not writable by the current user.")
                            .arg(cleaned);
        }
        return false;
    }
    const QString ownerSpec = QStringLiteral("%1:%2")
                                  .arg(static_cast<qulonglong>(::getuid()))
                                  .arg(static_cast<qulonglong>(::getgid()));
    const QString chownBin = QStandardPaths::findExecutable(QStringLiteral("chown"));
    return runSudoCommand(chownBin.isEmpty() ? QStringLiteral("/bin/chown") : chownBin,
                          {QStringLiteral("-R"), ownerSpec, QStringLiteral("--"), cleaned},
                          sudoPassword,
                          errorOut);
}

bool AppImageManager::isValidAppImageFile(const QString &filePath,
                                          int *typeOut,
                                          QString *errorOut)
{
    if (typeOut) {
        *typeOut = 0;
    }

    QJsonObject req;
    req.insert(QStringLiteral("path"), filePath);
    const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_appimg_validate_json, req);
    if (resp.value(QStringLiteral("valid")).toBool()) {
        if (typeOut) {
            *typeOut = resp.value(QStringLiteral("appimage_type")).toInt();
        }
        return true;
    }

    if (errorOut) {
        const QString errKind = resp.value(QStringLiteral("error_kind")).toString();
        if (errKind == QLatin1String("not_regular_file")) {
            *errorOut = QCoreApplication::translate("AppImageManager", "File does not exist or is not a regular file.");
        } else if (errKind == QLatin1String("too_small")) {
            *errorOut = QCoreApplication::translate("AppImageManager", "File is too small to be a valid AppImage.");
        } else if (errKind == QLatin1String("open_failed")) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Could not open file for reading.");
        } else if (errKind == QLatin1String("missing_elf_header")) {
            *errorOut = QCoreApplication::translate(
                "AppImageManager",
                "Selected file is not a valid AppImage (missing ELF executable header).");
        } else {
            *errorOut = QCoreApplication::translate(
                "AppImageManager",
                "Selected ELF file does not contain a recognized AppImage signature or SquashFS payload.");
        }
    }
    return false;
}

QString AppImageManager::sanitizeSlug(const QString &raw)
{
    QString s = raw.trimmed().toLower();
    if (s.endsWith(QStringLiteral(".appimage"))) {
        s.chop(9);
    }
    QString out;
    out.reserve(s.size());
    bool lastDash = false;
    for (const QChar c : s) {
        if ((c >= QLatin1Char('a') && c <= QLatin1Char('z'))
            || (c >= QLatin1Char('0') && c <= QLatin1Char('9'))) {
            out.append(c);
            lastDash = false;
        } else if (c == QLatin1Char('-') || c == QLatin1Char('_') || c == QLatin1Char('.') || c.isSpace()) {
            if (!out.isEmpty() && !lastDash) {
                out.append(QLatin1Char('-'));
                lastDash = true;
            }
        }
    }
    while (out.endsWith(QLatin1Char('-'))) {
        out.chop(1);
    }
    if (out.size() > 48) {
        out.truncate(48);
        while (out.endsWith(QLatin1Char('-'))) {
            out.chop(1);
        }
    }
    if (out.isEmpty() || out == QLatin1String("config") || out == QLatin1String("data")
        || out == QLatin1String("cache") || out == QLatin1String("state")) {
        return QStringLiteral("appimage");
    }
    return out;
}

QString AppImageManager::inferVersionFromFileName(const QString &fileName)
{
    QString base = QFileInfo(fileName).fileName();
    if (base.endsWith(QStringLiteral(".appimage"), Qt::CaseInsensitive)) {
        base.chop(9);
    }
    // Strip known architecture/OS tokens before matching version strings so `-x86_64` isn't misread as prerelease.
    static const QRegularExpression archStrip(
        QStringLiteral("[-_\\s.](?:x86_64|x86-64|x64|amd64|aarch64|arm64|armv7l|i386|i686|linux|glibc|musl)(?=$|[-_\\s.])"),
        QRegularExpression::CaseInsensitiveOption);
    base.remove(archStrip);

    static const QRegularExpression re(
        QStringLiteral("(?:^|[-_\\s])v?(\\d+\\.\\d+(?:\\.\\d+){0,2}(?:-(?:alpha|beta|rc|pre|dev|nightly)[A-Za-z0-9.]*)?)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(base);
    return m.hasMatch() ? m.captured(1) : QString();
}

QString AppImageManager::inferNameFromFileName(const QString &fileName)
{
    QString base = QFileInfo(fileName).fileName();
    if (base.endsWith(QStringLiteral(".appimage"), Qt::CaseInsensitive)) {
        base.chop(9);
    }

    // Strip common architecture/platform and version suffixes from the right.
    static const QRegularExpression stripRe(
        QStringLiteral("[-_\\s]+(?:v?\\d+\\.\\d+[A-Za-z0-9._+-]*|x86_64|x64|amd64|aarch64|arm64|i386|i686|linux|glibc|musl|appimage).*$"),
        QRegularExpression::CaseInsensitiveOption);
    QString cleaned = base;
    cleaned.remove(stripRe);
    cleaned.replace(QLatin1Char('_'), QLatin1Char(' '));
    cleaned.replace(QLatin1Char('-'), QLatin1Char(' '));
    cleaned = cleaned.simplified();

    if (cleaned.isEmpty()) {
        cleaned = base.simplified();
    }
    if (!cleaned.isEmpty() && cleaned.at(0).isLower()) {
        cleaned[0] = cleaned.at(0).toUpper();
    }
    return cleaned.isEmpty() ? QStringLiteral("AppImage Application") : cleaned;
}

QStringList AppImageManager::normalizeKdeCategories(const QString &raw)
{
    // Exact top-level categories rendered by KDE Plasma (/etc/xdg/menus/plasma-applications.menu).
    static const QSet<QString> kdeTopCategories = {
        QStringLiteral("Development"),
        QStringLiteral("Education"),
        QStringLiteral("Game"),
        QStringLiteral("Graphics"),
        QStringLiteral("Documentation"), // Help in KDE Plasma
        QStringLiteral("Network"),       // Internet in KDE Plasma
        QStringLiteral("AudioVideo"),    // Multimedia in KDE Plasma
        QStringLiteral("Office"),
        QStringLiteral("Science"),
        QStringLiteral("Settings"),
        QStringLiteral("System"),
        QStringLiteral("Utility"),       // Utilities in KDE Plasma
    };

    static const QHash<QString, QString> aliasToKde = {
        {QStringLiteral("Audio"), QStringLiteral("AudioVideo")},
        {QStringLiteral("Video"), QStringLiteral("AudioVideo")},
        {QStringLiteral("Player"), QStringLiteral("AudioVideo")},
        {QStringLiteral("Recorder"), QStringLiteral("AudioVideo")},
        {QStringLiteral("Music"), QStringLiteral("AudioVideo")},
        {QStringLiteral("Midi"), QStringLiteral("AudioVideo")},
        {QStringLiteral("Mixer"), QStringLiteral("AudioVideo")},
        {QStringLiteral("AudioVideoEditing"), QStringLiteral("AudioVideo")},
        {QStringLiteral("Building"), QStringLiteral("Development")},
        {QStringLiteral("Debugger"), QStringLiteral("Development")},
        {QStringLiteral("IDE"), QStringLiteral("Development")},
        {QStringLiteral("GUIDesigner"), QStringLiteral("Development")},
        {QStringLiteral("Profiling"), QStringLiteral("Development")},
        {QStringLiteral("RevisionControl"), QStringLiteral("Development")},
        {QStringLiteral("Translation"), QStringLiteral("Development")},
        {QStringLiteral("WebDevelopment"), QStringLiteral("Development")},
        {QStringLiteral("ActionGame"), QStringLiteral("Game")},
        {QStringLiteral("AdventureGame"), QStringLiteral("Game")},
        {QStringLiteral("ArcadeGame"), QStringLiteral("Game")},
        {QStringLiteral("BoardGame"), QStringLiteral("Game")},
        {QStringLiteral("BlocksGame"), QStringLiteral("Game")},
        {QStringLiteral("CardGame"), QStringLiteral("Game")},
        {QStringLiteral("KidsGame"), QStringLiteral("Game")},
        {QStringLiteral("LogicGame"), QStringLiteral("Game")},
        {QStringLiteral("RolePlaying"), QStringLiteral("Game")},
        {QStringLiteral("Shooter"), QStringLiteral("Game")},
        {QStringLiteral("Simulation"), QStringLiteral("Game")},
        {QStringLiteral("SportsGame"), QStringLiteral("Game")},
        {QStringLiteral("StrategyGame"), QStringLiteral("Game")},
        {QStringLiteral("Emulator"), QStringLiteral("Game")},
        {QStringLiteral("2DGraphics"), QStringLiteral("Graphics")},
        {QStringLiteral("3DGraphics"), QStringLiteral("Graphics")},
        {QStringLiteral("VectorGraphics"), QStringLiteral("Graphics")},
        {QStringLiteral("RasterGraphics"), QStringLiteral("Graphics")},
        {QStringLiteral("Photography"), QStringLiteral("Graphics")},
        {QStringLiteral("Scanning"), QStringLiteral("Graphics")},
        {QStringLiteral("Viewer"), QStringLiteral("Graphics")},
        {QStringLiteral("WebBrowser"), QStringLiteral("Network")},
        {QStringLiteral("InstantMessaging"), QStringLiteral("Network")},
        {QStringLiteral("Chat"), QStringLiteral("Network")},
        {QStringLiteral("IRCClient"), QStringLiteral("Network")},
        {QStringLiteral("Email"), QStringLiteral("Network")},
        {QStringLiteral("FileTransfer"), QStringLiteral("Network")},
        {QStringLiteral("P2P"), QStringLiteral("Network")},
        {QStringLiteral("RemoteAccess"), QStringLiteral("Network")},
        {QStringLiteral("Feed"), QStringLiteral("Network")},
        {QStringLiteral("News"), QStringLiteral("Network")},
        {QStringLiteral("VideoConference"), QStringLiteral("Network")},
        {QStringLiteral("Calendar"), QStringLiteral("Office")},
        {QStringLiteral("ContactManagement"), QStringLiteral("Office")},
        {QStringLiteral("Database"), QStringLiteral("Office")},
        {QStringLiteral("Dictionary"), QStringLiteral("Office")},
        {QStringLiteral("Finance"), QStringLiteral("Office")},
        {QStringLiteral("Presentation"), QStringLiteral("Office")},
        {QStringLiteral("ProjectManagement"), QStringLiteral("Office")},
        {QStringLiteral("Spreadsheet"), QStringLiteral("Office")},
        {QStringLiteral("WordProcessor"), QStringLiteral("Office")},
        {QStringLiteral("Publishing"), QStringLiteral("Office")},
        {QStringLiteral("Astronomy"), QStringLiteral("Science")},
        {QStringLiteral("Biology"), QStringLiteral("Science")},
        {QStringLiteral("Chemistry"), QStringLiteral("Science")},
        {QStringLiteral("Geology"), QStringLiteral("Science")},
        {QStringLiteral("Math"), QStringLiteral("Science")},
        {QStringLiteral("MedicalSoftware"), QStringLiteral("Science")},
        {QStringLiteral("Physics"), QStringLiteral("Science")},
        {QStringLiteral("Engineering"), QStringLiteral("Science")},
        {QStringLiteral("Electronics"), QStringLiteral("Science")},
        {QStringLiteral("DesktopSettings"), QStringLiteral("Settings")},
        {QStringLiteral("HardwareSettings"), QStringLiteral("Settings")},
        {QStringLiteral("TerminalEmulator"), QStringLiteral("System")},
        {QStringLiteral("FileManager"), QStringLiteral("System")},
        {QStringLiteral("Filesystem"), QStringLiteral("System")},
        {QStringLiteral("Monitor"), QStringLiteral("System")},
        {QStringLiteral("PackageManager"), QStringLiteral("System")},
        {QStringLiteral("Security"), QStringLiteral("System")},
        {QStringLiteral("Accessibility"), QStringLiteral("Utility")},
        {QStringLiteral("Archiving"), QStringLiteral("Utility")},
        {QStringLiteral("Compression"), QStringLiteral("Utility")},
        {QStringLiteral("Calculator"), QStringLiteral("Utility")},
        {QStringLiteral("Clock"), QStringLiteral("Utility")},
        {QStringLiteral("FileTools"), QStringLiteral("Utility")},
        {QStringLiteral("TextEditor"), QStringLiteral("Utility")},
        {QStringLiteral("TextTools"), QStringLiteral("Utility")},
    };

    const QStringList tokens = raw.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    QStringList kept;
    for (const QString &tokRaw : tokens) {
        const QString tok = sanitizeSingleLine(tokRaw);
        if (tok.isEmpty()) {
            continue;
        }
        QString mapped;
        if (kdeTopCategories.contains(tok)) {
            mapped = tok;
        } else if (aliasToKde.contains(tok)) {
            mapped = aliasToKde.value(tok);
        }
        if (!mapped.isEmpty() && !kept.contains(mapped)) {
            kept.append(mapped);
        }
    }
    return kept;
}

QString AppImageManager::sanitizeCategories(const QString &raw)
{
    QStringList kept = normalizeKdeCategories(raw);
    if (kept.isEmpty()) {
        kept.append(QStringLiteral("Utility"));
    }
    return kept.join(QLatin1Char(';')) + QLatin1Char(';');
}

QString AppImageManager::detectDescriptionLanguage(const QString &text, const QString &fallbackLang)
{
    return TranslationEngine::detectLanguage(text, fallbackLang);
}

AppImageManager::TranslationResult AppImageManager::parseTranslateApiResponse(const QByteArray &json)
{
    TranslationResult res;
    TranslationOutcome parsed = TranslationEngine::parseMyMemoryResponse(json, QString(), QString());
    if (!parsed.ok) {
        parsed = TranslationEngine::parseGoogleTranslateResponse(json, QString(), QString());
    }
    res.ok = parsed.ok;
    res.text = parsed.text;
    res.detectedLang = parsed.sourceLang;
    return res;
}

void AppImageManager::populateBilingualComments(QString &commentEn,
                                                QString &commentEs,
                                                const QString &authorLang,
                                                bool allowNetwork)
{
    TranslationEngine::populateBilingual(commentEn, commentEs, authorLang, allowNetwork);
}

QString AppImageManager::localizedComment(const InstalledAppImage &info, const QString &languageCode)
{
    if (languageCode == QLatin1String("es_ES")) {
        return !info.commentEs.isEmpty() ? info.commentEs : info.comment;
    }
    return !info.comment.isEmpty() ? info.comment : info.commentEs;
}

QString AppImageManager::computeSha256(const QString &filePath, QString *errorOut)
{
    QJsonObject req;
    req.insert(QStringLiteral("path"), filePath);
    const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_appimg_sha256_file_json, req);
    if (resp.value(QStringLiteral("ok")).toBool()) {
        return resp.value(QStringLiteral("sha256")).toString();
    }

    if (errorOut) {
        const QString errKind = resp.value(QStringLiteral("error")).toString();
        if (errKind == QLatin1String("open_failed")) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Could not open file to compute SHA-256.");
        } else {
            *errorOut = QCoreApplication::translate("AppImageManager", "Read error while computing SHA-256.");
        }
    }
    return {};
}

AppImageInspection AppImageManager::inspectAppImage(const QString &filePath,
                                                    bool extractEmbeddedMetadata,
                                                    bool autoTranslateComment)
{
    AppImageInspection res;
    res.sourcePath = cleanAbs(filePath);

    QString validErr;
    int type = 0;
    if (!isValidAppImageFile(res.sourcePath, &type, &validErr)) {
        res.error = validErr;
        return res;
    }

    const QFileInfo fi(res.sourcePath);
    res.valid = true;
    res.appImageType = type;
    res.fileName = fi.fileName();
    res.fileSizeBytes = fi.size();
    res.sha256 = computeSha256(res.sourcePath);
    res.name = inferNameFromFileName(res.fileName);
    res.version = inferVersionFromFileName(res.fileName);
    res.suggestedSlug = sanitizeSlug(res.name);
    res.categories = QStringLiteral("Utility;");

    if (!extractEmbeddedMetadata) {
        return res;
    }

    QTemporaryDir tmpDir(QDir::tempPath() + QStringLiteral("/nexoid-appimg-inspect-XXXXXX"));
    if (!tmpDir.isValid()) {
        return res;
    }

    QString execPath = res.sourcePath;
    if (!fi.isExecutable()) {
        const QString staged = tmpDir.filePath(QStringLiteral("stage.AppImage"));
        QString copyErr;
        if (!copyFileWithPerms(res.sourcePath, staged, true, &copyErr)) {
            return res;
        }
        execPath = staged;
    }

    const QString extractWork = tmpDir.filePath(QStringLiteral("work"));
    QDir().mkpath(extractWork);

    // Extract .desktop files and .DirIcon cleanly without unpacking the full payload.
    runExtractPattern(execPath, extractWork, QStringLiteral("*.desktop"));
    runExtractPattern(execPath, extractWork, QStringLiteral(".DirIcon"));

    const QString squashRoot = extractWork + QStringLiteral("/squashfs-root");
    if (!QDir(squashRoot).exists()) {
        return res;
    }

    // Locate best .desktop file (prefer top-level first, then usr/share/applications/).
    QString desktopFile;
    {
        const QFileInfoList topDesktops = QDir(squashRoot).entryInfoList(
            {QStringLiteral("*.desktop")}, QDir::Files | QDir::Readable, QDir::Name);
        if (!topDesktops.isEmpty()) {
            desktopFile = topDesktops.first().absoluteFilePath();
        }
    }
    if (desktopFile.isEmpty()) {
        runExtractPattern(execPath, extractWork, QStringLiteral("usr/share/applications/*.desktop"));
        QDirIterator it(squashRoot, {QStringLiteral("*.desktop")}, QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
        if (it.hasNext()) {
            desktopFile = it.next();
        }
    }

    QString iconName;
    if (!desktopFile.isEmpty()) {
        const ParsedInnerDesktop parsed = parseInnerDesktopFile(desktopFile);
        if (parsed.valid) {
            res.name = sanitizeSingleLine(parsed.name);
            res.genericName = sanitizeSingleLine(parsed.genericName);
            res.genericNameEs = sanitizeSingleLine(parsed.genericNameEs);
            res.comment = sanitizeSingleLine(!parsed.comment.isEmpty() ? parsed.comment : parsed.genericName);
            res.commentEs = sanitizeSingleLine(!parsed.commentEs.isEmpty() ? parsed.commentEs : parsed.genericNameEs);
            res.categories = sanitizeCategories(parsed.categories);
            res.startupWMClass = sanitizeSingleLine(parsed.startupWMClass);
            res.mimeType = sanitizeSingleLine(parsed.mimeType);
            res.execFieldCode = extractFieldCodeFromExec(parsed.execLine);
            res.terminal = parsed.terminal;
            if (!parsed.version.isEmpty()) {
                res.version = sanitizeSingleLine(parsed.version);
            }
            res.suggestedSlug = sanitizeSlug(res.name);
            iconName = sanitizeSingleLine(parsed.icon);
            if (autoTranslateComment && (!res.comment.isEmpty() || !res.commentEs.isEmpty())) {
                populateBilingualComments(res.comment, res.commentEs, QString(), true);
            }
        }
    }

    // Follow .DirIcon symlink target if needed so we extract only that icon.
    const QString dirIconPath = squashRoot + QStringLiteral("/.DirIcon");
    const QFileInfo dirIconFi(dirIconPath);
    if (dirIconFi.isSymLink()) {
        const QString relTarget = cleanRelativeSquashTarget(readRawSymlinkTarget(dirIconPath));
        if (!relTarget.isEmpty() && !QFileInfo::exists(squashRoot + QLatin1Char('/') + relTarget)) {
            runExtractPattern(execPath, extractWork, relTarget);
        }
    }

    // Also try extracting matching PNG/SVG icons by desktop Icon= name if .DirIcon wasn't enough.
    if (!pickBestExtractedIcon(squashRoot, iconName, &res.iconBytes, &res.iconExtension) && !iconName.isEmpty()) {
        const QString cleanIcon = QFileInfo(iconName).completeBaseName();
        if (!cleanIcon.isEmpty() && !cleanIcon.contains(QLatin1Char('*'))) {
            runExtractPattern(execPath, extractWork, QStringLiteral("*%1.png").arg(cleanIcon));
            runExtractPattern(execPath, extractWork, QStringLiteral("*%1.svg").arg(cleanIcon));
            pickBestExtractedIcon(squashRoot, cleanIcon, &res.iconBytes, &res.iconExtension);
        }
    }

    return res;
}

QString AppImageManager::generateLauncherScript(const QString &appRootDir,
                                                const QString &appImageFileName,
                                                bool isolateData)
{
    const QString cleanedRoot = cleanAbs(appRootDir);
    const QString quotedRoot = shellSingleQuote(cleanedRoot);
    const QString quotedBin = shellSingleQuote(cleanedRoot + QLatin1Char('/') + appImageFileName);

    QString script;
    script += QStringLiteral("#!/bin/sh\n");
    script += QStringLiteral("# Generated by Nexoid AppImage Manager\n");
    script += QStringLiteral("set -eu\n");
    script += QStringLiteral("APP_ROOT=%1\n").arg(quotedRoot);
    if (isolateData) {
        script += QStringLiteral("export XDG_CONFIG_HOME=\"$APP_ROOT/config\"\n");
        script += QStringLiteral("export XDG_DATA_HOME=\"$APP_ROOT/data\"\n");
        script += QStringLiteral("export XDG_CACHE_HOME=\"$APP_ROOT/cache\"\n");
        script += QStringLiteral("export XDG_STATE_HOME=\"$APP_ROOT/state\"\n");
        script += QStringLiteral("mkdir -p \"$XDG_CONFIG_HOME\" \"$XDG_DATA_HOME\" \"$XDG_CACHE_HOME\" \"$XDG_STATE_HOME\"\n");
    }
    script += QStringLiteral("unset APPIMAGE APPDIR OWD ARGV0 XDG_ACTIVATION_TOKEN DESKTOP_STARTUP_ID\n");
    script += QStringLiteral("exec %1 \"$@\"\n").arg(quotedBin);
    return script;
}

QString AppImageManager::generateDesktopEntry(const InstalledAppImage &info)
{
    const QString name = sanitizeSingleLine(info.name.isEmpty() ? info.slug : info.name);
    const QString commentEn = sanitizeSingleLine(!info.comment.isEmpty() ? info.comment : info.commentEs);
    const QString commentEs = sanitizeSingleLine(info.commentEs);
    const QString categories = sanitizeCategories(info.categories);
    const QString iconValue = (!info.iconPath.isEmpty() && QFileInfo::exists(info.iconPath))
        ? cleanAbs(info.iconPath)
        : QStringLiteral("application-x-executable");

    QString execLine = cleanAbs(info.launcherScriptPath);
    if (info.execFieldCode == QLatin1String("%U") || info.execFieldCode == QLatin1String("%F")
        || info.execFieldCode == QLatin1String("%u") || info.execFieldCode == QLatin1String("%f")) {
        execLine += QLatin1Char(' ') + info.execFieldCode;
    }

    QString out;
    out += QStringLiteral("[Desktop Entry]\n");
    out += QStringLiteral("Type=Application\n");
    out += QStringLiteral("Version=1.0\n");
    out += QStringLiteral("Name=%1\n").arg(name);
    if (!commentEn.isEmpty()) {
        out += QStringLiteral("Comment=%1\n").arg(commentEn);
    }
    if (!commentEs.isEmpty()) {
        out += QStringLiteral("Comment[es]=%1\n").arg(commentEs);
    }
    out += QStringLiteral("Exec=%1\n").arg(execLine);
    out += QStringLiteral("TryExec=%1\n").arg(cleanAbs(info.appImagePath));
    out += QStringLiteral("Icon=%1\n").arg(iconValue);
    out += QStringLiteral("Terminal=%1\n").arg(info.terminal ? QStringLiteral("true") : QStringLiteral("false"));
    out += QStringLiteral("Categories=%1\n").arg(categories);
    const QString wmClass = sanitizeSingleLine(info.startupWMClass);
    if (!wmClass.isEmpty()) {
        out += QStringLiteral("StartupWMClass=%1\n").arg(wmClass);
    }
    QString mime = sanitizeSingleLine(info.mimeType);
    if (!mime.isEmpty()) {
        if (!mime.endsWith(QLatin1Char(';'))) {
            mime.append(QLatin1Char(';'));
        }
        out += QStringLiteral("MimeType=%1\n").arg(mime);
    }
    out += QStringLiteral("X-Nexoid-AppImage=true\n");
    out += QStringLiteral("X-Nexoid-AppImage-Slug=%1\n").arg(sanitizeSlug(info.slug));
    out += QStringLiteral("X-Nexoid-AppImage-Path=%1\n").arg(cleanAbs(info.appImagePath));
    out += QStringLiteral("X-Nexoid-AppImage-Root=%1\n").arg(cleanAbs(info.rootDir));
    return out;
}

bool AppImageManager::launchInstalled(const InstalledAppImage &info,
                                      const QString &homeDir,
                                      QString *errorOut)
{
    const QString launcher = cleanAbs(info.launcherScriptPath);
    const QString target = QFileInfo(launcher).isExecutable() ? launcher : cleanAbs(info.appImagePath);
    if (target.isEmpty() || !QFileInfo::exists(target)) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "AppImage executable not found: %1").arg(target);
        }
        return false;
    }

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove(QStringLiteral("APPIMAGE"));
    env.remove(QStringLiteral("APPDIR"));
    env.remove(QStringLiteral("OWD"));
    env.remove(QStringLiteral("ARGV0"));
    env.remove(QStringLiteral("XDG_ACTIVATION_TOKEN"));
    env.remove(QStringLiteral("DESKTOP_STARTUP_ID"));

    const QString workDir = cleanAbs(homeDir.isEmpty() ? QDir::homePath() : homeDir);
    const QString setsidBin = QStandardPaths::findExecutable(QStringLiteral("setsid"));

    QProcess proc;
    proc.setProcessEnvironment(env);
    proc.setWorkingDirectory(workDir);
    proc.setStandardInputFile(QProcess::nullDevice());
    proc.setStandardOutputFile(QProcess::nullDevice());
    proc.setStandardErrorFile(QProcess::nullDevice());

    if (!setsidBin.isEmpty()) {
        proc.setProgram(setsidBin);
        proc.setArguments({QStringLiteral("-f"), QStringLiteral("--"), target});
    } else {
        proc.setProgram(target);
        proc.setArguments({});
    }
    if (!proc.startDetached()) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Failed to launch %1.").arg(info.name);
        }
        return false;
    }
    return true;
}

bool AppImageManager::writeTextFileAtomic(const QString &path,
                                          const QString &content,
                                          bool executable,
                                          QString *errorOut)
{
    const QFileInfo fi(path);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Could not create directory: %1")
                            .arg(fi.absolutePath());
        }
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Could not open %1 for writing: %2")
                            .arg(path, file.errorString());
        }
        return false;
    }
    const QByteArray bytes = content.toUtf8();
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Failed to save %1: %2")
                            .arg(path, file.errorString());
        }
        return false;
    }
    if (executable) {
        QFile::setPermissions(
            path,
            QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                | QFileDevice::ReadOther | QFileDevice::ExeOther);
    }
    return true;
}

bool AppImageManager::writeBytesFileAtomic(const QString &path,
                                           const QByteArray &data,
                                           QString *errorOut)
{
    const QFileInfo fi(path);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Could not create directory: %1")
                            .arg(fi.absolutePath());
        }
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Could not open %1 for writing: %2")
                            .arg(path, file.errorString());
        }
        return false;
    }
    if (file.write(data) != data.size() || !file.commit()) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Failed to save %1: %2")
                            .arg(path, file.errorString());
        }
        return false;
    }
    return true;
}

bool AppImageManager::copyFileWithPerms(const QString &srcPath,
                                        const QString &dstPath,
                                        bool executable,
                                        QString *errorOut,
                                        QString *sha256Out)
{
    QFile src(srcPath);
    if (!src.open(QIODevice::ReadOnly)) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Could not read source file %1: %2")
                            .arg(srcPath, src.errorString());
        }
        return false;
    }

    QFile dst(dstPath);
    if (!dst.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Could not create destination file %1: %2")
                            .arg(dstPath, dst.errorString());
        }
        return false;
    }

    QCryptographicHash hasher(QCryptographicHash::Sha256);
    QByteArray buf(kCopyChunkBytes, Qt::Uninitialized);
    while (!src.atEnd()) {
        const qint64 n = src.read(buf.data(), buf.size());
        if (n < 0) {
            dst.close();
            QFile::remove(dstPath);
            if (errorOut) {
                *errorOut = QCoreApplication::translate("AppImageManager", "Error reading %1: %2")
                                .arg(srcPath, src.errorString());
            }
            return false;
        }
        if (n > 0) {
            if (sha256Out) {
                hasher.addData(QByteArrayView(buf.constData(), n));
            }
            if (dst.write(buf.constData(), n) != n) {
                dst.close();
                QFile::remove(dstPath);
                if (errorOut) {
                    *errorOut = QCoreApplication::translate("AppImageManager", "Error writing %1: %2")
                                    .arg(dstPath, dst.errorString());
                }
                return false;
            }
        }
    }
    if (!dst.flush()) {
        dst.close();
        QFile::remove(dstPath);
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Failed to flush %1: %2")
                            .arg(dstPath, dst.errorString());
        }
        return false;
    }
    if (sha256Out) {
        *sha256Out = QString::fromLatin1(hasher.result().toHex());
    }
    dst.close();

    const QFileDevice::Permissions perms = executable
        ? (QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
           | QFileDevice::ReadGroup | QFileDevice::ExeGroup
           | QFileDevice::ReadOther | QFileDevice::ExeOther)
        : (QFileDevice::ReadOwner | QFileDevice::WriteOwner
           | QFileDevice::ReadGroup | QFileDevice::ReadOther);
    if (!QFile::setPermissions(dstPath, perms)) {
        QFile::remove(dstPath);
        if (errorOut) {
            *errorOut = QCoreApplication::translate("AppImageManager", "Failed to set permissions on %1.").arg(dstPath);
        }
        return false;
    }
    return true;
}

bool AppImageManager::saveIconForApp(const QString &appRootDir,
                                     const QString &customIconPath,
                                     const QByteArray &extractedBytes,
                                     const QString &extractedExt,
                                     QString *savedIconPathOut,
                                     QString *errorOut)
{
    QByteArray iconData;
    QString ext;

    if (!customIconPath.trimmed().isEmpty()) {
        if (!tryLoadIconFile(customIconPath.trimmed(), &iconData, &ext)) {
            if (errorOut) {
                *errorOut = QCoreApplication::translate(
                    "AppImageManager",
                    "Selected custom icon must be a valid PNG or SVG image (max 4 MB).");
            }
            return false;
        }
    } else if (!extractedBytes.isEmpty()) {
        if (extractedExt == QLatin1String("svg") && isValidSvgBytes(extractedBytes)) {
            iconData = extractedBytes;
            ext = QStringLiteral("svg");
        } else if (isValidPngBytes(extractedBytes)) {
            iconData = extractedBytes;
            ext = QStringLiteral("png");
        } else if (isValidSvgBytes(extractedBytes)) {
            iconData = extractedBytes;
            ext = QStringLiteral("svg");
        }
    }

    if (iconData.isEmpty() || ext.isEmpty()) {
        if (savedIconPathOut) {
            savedIconPathOut->clear();
        }
        return true;
    }

    // Remove previous icon extension if switching between png and svg.
    const QString oldPng = appRootDir + QStringLiteral("/icon.png");
    const QString oldSvg = appRootDir + QStringLiteral("/icon.svg");
    const QString dstPath = appRootDir + QStringLiteral("/icon.") + ext;
    if (!writeBytesFileAtomic(dstPath, iconData, errorOut)) {
        return false;
    }
    if (dstPath != oldPng && QFileInfo::exists(oldPng)) {
        QFile::remove(oldPng);
    }
    if (dstPath != oldSvg && QFileInfo::exists(oldSvg)) {
        QFile::remove(oldSvg);
    }
    if (savedIconPathOut) {
        *savedIconPathOut = dstPath;
    }
    return true;
}

bool AppImageManager::saveMetadata(const InstalledAppImage &info, QString *errorOut)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("schemaVersion"), 1);
    obj.insert(QStringLiteral("slug"), info.slug);
    obj.insert(QStringLiteral("name"), info.name);
    obj.insert(QStringLiteral("comment"), info.comment);
    obj.insert(QStringLiteral("commentEs"), info.commentEs);
    obj.insert(QStringLiteral("version"), info.version);
    obj.insert(QStringLiteral("categories"), info.categories);
    obj.insert(QStringLiteral("startupWMClass"), info.startupWMClass);
    obj.insert(QStringLiteral("mimeType"), info.mimeType);
    obj.insert(QStringLiteral("execFieldCode"), info.execFieldCode);
    obj.insert(QStringLiteral("terminal"), info.terminal);
    obj.insert(QStringLiteral("isolateData"), info.isolateData);
    obj.insert(QStringLiteral("hasCustomIcon"), info.hasCustomIcon);
    obj.insert(QStringLiteral("updateDesktopEntryPref"), info.updateDesktopEntryPref);
    obj.insert(QStringLiteral("updateIconPref"), info.updateIconPref);
    obj.insert(QStringLiteral("removeSourcePref"), info.removeSourcePref);
    obj.insert(QStringLiteral("desktopId"), info.desktopId);
    obj.insert(QStringLiteral("desktopFilePath"), info.desktopFilePath);
    obj.insert(QStringLiteral("appImageFileName"), QFileInfo(info.appImagePath).fileName());
    obj.insert(QStringLiteral("iconFileName"), info.iconPath.isEmpty() ? QString() : QFileInfo(info.iconPath).fileName());
    obj.insert(QStringLiteral("originalFileName"), info.originalFileName);
    obj.insert(QStringLiteral("sourceDir"), info.sourceDir);
    obj.insert(QStringLiteral("sha256"), info.sha256);
    obj.insert(QStringLiteral("appImageSizeBytes"), static_cast<qint64>(info.appImageSizeBytes));
    obj.insert(QStringLiteral("installedAt"), info.installedAtIso);
    obj.insert(QStringLiteral("updatedAt"), info.updatedAtIso);
    obj.insert(QStringLiteral("commentBilingualChecked"), info.commentBilingualChecked);

    const QByteArray json = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    return writeBytesFileAtomic(info.metadataPath, json, errorOut);
}

void AppImageManager::refreshDesktopDatabase(const QString &desktopDir)
{
    const QString updateDb = QStandardPaths::findExecutable(QStringLiteral("update-desktop-database"));
    if (!updateDb.isEmpty() && QFileInfo::exists(desktopDir)) {
        QProcess proc;
        proc.start(updateDb, {desktopDir});
        if (!proc.waitForFinished(5000)) {
            proc.kill();
            proc.waitForFinished(500);
        }
    }
}

void AppImageManager::rebuildKsycocaQuiet()
{
    const QString kbuild = QStandardPaths::findExecutable(QStringLiteral("kbuildsycoca6"));
    if (kbuild.isEmpty()) {
        return;
    }
    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("XDG_MENU_PREFIX"), QStringLiteral("plasma-"));
    proc.setProcessEnvironment(env);
    proc.start(kbuild, {});
    if (!proc.waitForFinished(10000)) {
        proc.kill();
        proc.waitForFinished(500);
    }
}

std::optional<InstalledAppImage> AppImageManager::loadFromAppRootDir(const QString &appRootDir,
                                                                     const QString &homeDir)
{
    const QString cleanedRoot = cleanAbs(appRootDir);
    const QString metaPath = cleanedRoot + QLatin1Char('/') + metadataFileName();
    QFile f(metaPath);
    if (!f.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) {
        return std::nullopt;
    }
    const QJsonObject obj = doc.object();

    InstalledAppImage info;
    info.slug = sanitizeSlug(obj.value(QStringLiteral("slug")).toString(QFileInfo(cleanedRoot).fileName()));
    info.rootDir = cleanedRoot;
    info.metadataPath = metaPath;
    info.launcherScriptPath = cleanedRoot + QLatin1Char('/') + launcherScriptFileName();

    const QString appImgFile = obj.value(QStringLiteral("appImageFileName")).toString(info.slug + QStringLiteral(".AppImage"));
    info.appImagePath = cleanedRoot + QLatin1Char('/') + appImgFile;

    const QString iconFile = obj.value(QStringLiteral("iconFileName")).toString();
    if (!iconFile.isEmpty()) {
        const QString cand = cleanedRoot + QLatin1Char('/') + iconFile;
        if (QFileInfo::exists(cand)) {
            info.iconPath = cand;
        }
    }
    if (info.iconPath.isEmpty()) {
        for (const QString &fallback : {QStringLiteral("icon.svg"), QStringLiteral("icon.png")}) {
            const QString cand = cleanedRoot + QLatin1Char('/') + fallback;
            if (QFileInfo::exists(cand)) {
                info.iconPath = cand;
                break;
            }
        }
    }

    const QString home = cleanAbs(homeDir.isEmpty() ? QDir::homePath() : homeDir);
    info.desktopId = obj.value(QStringLiteral("desktopId")).toString(desktopIdForSlug(info.slug));
    info.desktopFilePath = obj.value(QStringLiteral("desktopFilePath"))
                               .toString(home + QStringLiteral("/.local/share/applications/") + info.desktopId + QStringLiteral(".desktop"));

    info.name = obj.value(QStringLiteral("name")).toString(info.slug);
    info.comment = obj.value(QStringLiteral("comment")).toString();
    info.commentEs = obj.value(QStringLiteral("commentEs")).toString();
    info.version = obj.value(QStringLiteral("version")).toString();
    info.categories = sanitizeCategories(obj.value(QStringLiteral("categories")).toString());
    info.startupWMClass = obj.value(QStringLiteral("startupWMClass")).toString();
    info.mimeType = obj.value(QStringLiteral("mimeType")).toString();
    info.execFieldCode = obj.value(QStringLiteral("execFieldCode")).toString();
    info.terminal = obj.value(QStringLiteral("terminal")).toBool(false);
    info.isolateData = obj.value(QStringLiteral("isolateData")).toBool(true);
    info.hasCustomIcon = obj.value(QStringLiteral("hasCustomIcon")).toBool(false);
    info.updateDesktopEntryPref = obj.value(QStringLiteral("updateDesktopEntryPref")).toBool(true);
    info.updateIconPref = obj.value(QStringLiteral("updateIconPref")).toBool(!info.hasCustomIcon);
    info.removeSourcePref = obj.value(QStringLiteral("removeSourcePref")).toBool(false);
    info.originalFileName = obj.value(QStringLiteral("originalFileName")).toString();
    info.sourceDir = obj.value(QStringLiteral("sourceDir")).toString();
    info.sha256 = obj.value(QStringLiteral("sha256")).toString();
    info.installedAtIso = obj.value(QStringLiteral("installedAt")).toString();
    info.updatedAtIso = obj.value(QStringLiteral("updatedAt")).toString();
    info.commentBilingualChecked = obj.value(QStringLiteral("commentBilingualChecked")).toBool(false);

    const QFileInfo binFi(info.appImagePath);
    info.binaryExists = binFi.exists() && binFi.isFile();
    info.appImageSizeBytes = info.binaryExists
        ? binFi.size()
        : static_cast<qint64>(obj.value(QStringLiteral("appImageSizeBytes")).toDouble(0));
    info.desktopEntryExists = QFileInfo::exists(info.desktopFilePath);
    return info;
}

std::optional<InstalledAppImage> AppImageManager::loadInstalled(const QString &slug) const
{
    const QString cleanSlug = sanitizeSlug(slug);
    const QString appRoot = m_rootDir + QLatin1Char('/') + cleanSlug;
    return loadFromAppRootDir(appRoot, m_homeDir);
}

QVector<InstalledAppImage> AppImageManager::listInstalled() const
{
    QVector<InstalledAppImage> results;
    QDir root(m_rootDir);
    if (!root.exists()) {
        return results;
    }

    const QFileInfoList subdirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &fi : subdirs) {
        if (auto rec = loadFromAppRootDir(fi.absoluteFilePath(), m_homeDir)) {
            results.append(*rec);
        }
    }

    std::sort(results.begin(), results.end(), [](const InstalledAppImage &a, const InstalledAppImage &b) {
        return QString::localeAwareCompare(a.name, b.name) < 0;
    });
    return results;
}

AppImageOperationResult AppImageManager::install(const AppImageInstallRequest &req,
                                                 const QString &sudoPassword) const
{
    AppImageOperationResult res;
    const QString srcPath = cleanAbs(req.sourceAppImagePath);

    QString validErr;
    if (!isValidAppImageFile(srcPath, nullptr, &validErr)) {
        res.error = validErr;
        return res;
    }

    const QString slug = sanitizeSlug(req.slug.isEmpty() ? req.name : req.slug);
    const QString appName = sanitizeSingleLine(req.name.isEmpty() ? inferNameFromFileName(srcPath) : req.name);
    if (appName.isEmpty()) {
        res.error = QCoreApplication::translate("AppImageManager", "Application name cannot be empty.");
        return res;
    }

    if (!rootDirReady()) {
        QString initErr;
        if (!initializeRootDir(sudoPassword, &initErr, &res.logLines)) {
            res.error = initErr;
            return res;
        }
    }

    const QString appRoot = m_rootDir + QLatin1Char('/') + slug;
    if (QFileInfo::exists(appRoot + QLatin1Char('/') + metadataFileName())) {
        res.error = QCoreApplication::translate(
                        "AppImageManager",
                        "An AppImage with folder '%1' is already installed in %2. Use Update AppImage or choose a different folder name.")
                        .arg(slug, m_rootDir);
        return res;
    }

    if (!QDir().mkpath(appRoot)) {
        res.error = QCoreApplication::translate("AppImageManager", "Could not create app folder: %1").arg(appRoot);
        return res;
    }

    if (req.isolateData) {
        for (const QString &sub : {QStringLiteral("config"),
                                   QStringLiteral("data"),
                                   QStringLiteral("cache"),
                                   QStringLiteral("state")}) {
            if (!QDir().mkpath(appRoot + QLatin1Char('/') + sub)) {
                res.error = QCoreApplication::translate(
                                "AppImageManager",
                                "Could not create isolated subdirectory: %1/%2")
                                .arg(appRoot, sub);
                return res;
            }
        }
        res.logLines.append(
            QCoreApplication::translate("AppImageManager", "  Prepared isolated storage folders: %1/{config,data,cache,state}")
                .arg(appRoot));
    }

    auto cleanupPartialInstall = [&](const QString &desktopFile = QString()) {
        if (!desktopFile.isEmpty() && QFileInfo::exists(desktopFile)) {
            QFile::remove(desktopFile);
        }
        QDir(appRoot).removeRecursively();
    };

    const QString appImageFileName = slug + QStringLiteral(".AppImage");
    const QString finalAppImagePath = appRoot + QLatin1Char('/') + appImageFileName;
    const QString stagingPath = appRoot + QStringLiteral("/.install-") + appImageFileName + QStringLiteral(".tmp");

    QString ioErr;
    QString sha256;
    if (!copyFileWithPerms(srcPath, stagingPath, true, &ioErr, &sha256) || sha256.isEmpty()) {
        QFile::remove(stagingPath);
        cleanupPartialInstall();
        res.error = ioErr;
        return res;
    }

    const QByteArray oldEnc = QFile::encodeName(stagingPath);
    const QByteArray newEnc = QFile::encodeName(finalAppImagePath);
    if (std::rename(oldEnc.constData(), newEnc.constData()) != 0) {
        const QString errStr = QString::fromLocal8Bit(std::strerror(errno));
        QFile::remove(stagingPath);
        cleanupPartialInstall();
        res.error = QCoreApplication::translate("AppImageManager", "Failed to move AppImage into place: %1").arg(errStr);
        return res;
    }
    res.logLines.append(
        QCoreApplication::translate("AppImageManager", "  Installed executable AppImage: %1")
            .arg(finalAppImagePath));

    QString savedIconPath;
    if (!saveIconForApp(appRoot, req.customIconPath, req.extractedIconBytes, req.extractedIconExt, &savedIconPath, &ioErr)) {
        cleanupPartialInstall();
        res.error = ioErr;
        return res;
    }
    if (!savedIconPath.isEmpty()) {
        res.logLines.append(
            QCoreApplication::translate("AppImageManager", "  Saved application icon: %1")
                .arg(savedIconPath));
    }

    const QString launcherPath = appRoot + QLatin1Char('/') + launcherScriptFileName();
    const QString launcherContent = generateLauncherScript(appRoot, appImageFileName, req.isolateData);
    if (!writeTextFileAtomic(launcherPath, launcherContent, true, &ioErr)) {
        cleanupPartialInstall();
        res.error = ioErr;
        return res;
    }
    res.logLines.append(
        QCoreApplication::translate("AppImageManager", "  Created launcher wrapper: %1")
            .arg(launcherPath));

    const QString nowIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    const QFileInfo srcFi(srcPath);
    const QFileInfo finalFi(finalAppImagePath);

    InstalledAppImage info;
    info.slug = slug;
    info.rootDir = appRoot;
    info.appImagePath = finalAppImagePath;
    info.launcherScriptPath = launcherPath;
    info.metadataPath = appRoot + QLatin1Char('/') + metadataFileName();
    info.iconPath = savedIconPath;
    info.desktopId = desktopIdForSlug(slug);
    info.desktopFilePath = desktopApplicationsDir() + QLatin1Char('/') + info.desktopId + QStringLiteral(".desktop");
    info.name = appName;
    info.comment = sanitizeSingleLine(req.comment);
    info.commentEs = sanitizeSingleLine(req.commentEs);
    info.version = sanitizeSingleLine(req.version);
    info.categories = sanitizeCategories(req.categories);
    info.startupWMClass = sanitizeSingleLine(req.startupWMClass);
    info.mimeType = sanitizeSingleLine(req.mimeType);
    info.execFieldCode = req.execFieldCode;
    info.terminal = req.terminal;
    info.isolateData = req.isolateData;
    info.hasCustomIcon = !req.customIconPath.trimmed().isEmpty();
    info.updateDesktopEntryPref = true;
    info.updateIconPref = !info.hasCustomIcon;
    info.removeSourcePref = req.removeSourceAfterInstall;
    info.originalFileName = srcFi.fileName();
    info.sourceDir = cleanAbs(srcFi.absolutePath());
    info.sha256 = sha256;
    info.appImageSizeBytes = finalFi.size();
    info.installedAtIso = nowIso;
    info.updatedAtIso = nowIso;
    info.commentBilingualChecked = (!info.comment.isEmpty() && !info.commentEs.isEmpty()
                                    && info.comment.compare(info.commentEs, Qt::CaseInsensitive) != 0);
    info.binaryExists = true;

    const QString desktopContent = generateDesktopEntry(info);
    if (!writeTextFileAtomic(info.desktopFilePath, desktopContent, false, &ioErr)) {
        cleanupPartialInstall();
        res.error = ioErr;
        return res;
    }
    info.desktopEntryExists = true;
    res.logLines.append(
        QCoreApplication::translate("AppImageManager", "  Created desktop entry: %1")
            .arg(info.desktopFilePath));

    if (!saveMetadata(info, &ioErr)) {
        cleanupPartialInstall(info.desktopFilePath);
        res.error = ioErr;
        return res;
    }
    res.logLines.append(
        QCoreApplication::translate("AppImageManager", "  Saved metadata manifest: %1")
            .arg(info.metadataPath));

    if (req.removeSourceAfterInstall && srcPath != finalAppImagePath) {
        if (QFile::remove(srcPath)) {
            res.logLines.append(
                QCoreApplication::translate("AppImageManager", "  Removed source AppImage: %1")
                    .arg(srcPath));
        } else {
            res.logLines.append(
                QCoreApplication::translate("AppImageManager", "  [WARN] Could not remove source AppImage: %1")
                    .arg(srcPath));
        }
    }

    refreshDesktopDatabase(desktopApplicationsDir());

    res.success = true;
    res.record = info;
    res.desktopRefreshRecommended = true;
    res.detectedDesktopFiles = {info.desktopFilePath};
    res.summary = QCoreApplication::translate(
                      "AppImageManager",
                      "%1 was installed into %2")
                      .arg(info.name, info.rootDir);
    return res;
}

AppImageOperationResult AppImageManager::update(const AppImageUpdateRequest &req,
                                                const QString &sudoPassword) const
{
    AppImageOperationResult res;
    const QString slug = sanitizeSlug(req.slug);
    auto existingOpt = loadInstalled(slug);
    if (!existingOpt.has_value()) {
        res.error = QCoreApplication::translate(
                        "AppImageManager",
                        "Installed AppImage '%1' was not found in %2.")
                        .arg(slug, m_rootDir);
        return res;
    }

    const QString newSrcPath = cleanAbs(req.newAppImagePath);
    QString validErr;
    if (!isValidAppImageFile(newSrcPath, nullptr, &validErr)) {
        res.error = validErr;
        return res;
    }

    InstalledAppImage info = *existingOpt;
    QString ioErr;
    if (!ensureDirectoryWritable(info.rootDir, sudoPassword, &ioErr)) {
        res.error = ioErr;
        return res;
    }

    const QString appImageFileName = QFileInfo(info.appImagePath).fileName();
    const QString stagingPath = info.rootDir + QStringLiteral("/.update-") + appImageFileName + QStringLiteral(".tmp");
    const QString backupPath = info.rootDir + QStringLiteral("/.prev-") + appImageFileName;

    QString newSha256;
    if (!copyFileWithPerms(newSrcPath, stagingPath, true, &ioErr, &newSha256) || newSha256.isEmpty()) {
        QFile::remove(stagingPath);
        res.error = ioErr;
        return res;
    }

    // Atomic replacement with rollback safety: never touches config/data/cache/state!
    const bool hadExistingBin = QFileInfo::exists(info.appImagePath);
    if (QFileInfo::exists(backupPath)) {
        QFile::remove(backupPath);
    }
    if (hadExistingBin) {
        if (std::rename(QFile::encodeName(info.appImagePath).constData(),
                        QFile::encodeName(backupPath).constData()) != 0) {
            const QString errStr = QString::fromLocal8Bit(std::strerror(errno));
            QFile::remove(stagingPath);
            res.error = QCoreApplication::translate(
                            "AppImageManager",
                            "Could not back up previous AppImage before replacing: %1")
                            .arg(errStr);
            return res;
        }
    }

    auto rollbackBinary = [&]() {
        if (hadExistingBin && QFileInfo::exists(backupPath)) {
            std::rename(QFile::encodeName(backupPath).constData(),
                        QFile::encodeName(info.appImagePath).constData());
        }
    };

    if (std::rename(QFile::encodeName(stagingPath).constData(),
                    QFile::encodeName(info.appImagePath).constData()) != 0) {
        const QString errStr = QString::fromLocal8Bit(std::strerror(errno));
        QFile::remove(stagingPath);
        rollbackBinary();
        res.error = QCoreApplication::translate(
                        "AppImageManager",
                        "Failed to replace AppImage binary (previous version restored): %1")
                        .arg(errStr);
        return res;
    }
    res.logLines.append(
        QCoreApplication::translate("AppImageManager", "  Replaced AppImage binary atomically: %1")
            .arg(info.appImagePath));
    res.logLines.append(
        QCoreApplication::translate("AppImageManager", "  Preserved existing user storage folders under %1")
            .arg(info.rootDir));

    if (req.hasIsolateDataOverride) {
        info.isolateData = req.overrideIsolateData;
    }
    if (info.isolateData) {
        for (const QString &sub : {QStringLiteral("config"),
                                   QStringLiteral("data"),
                                   QStringLiteral("cache"),
                                   QStringLiteral("state")}) {
            QDir().mkpath(info.rootDir + QLatin1Char('/') + sub);
        }
    }

    if (!req.overrideName.trimmed().isEmpty()) {
        info.name = sanitizeSingleLine(req.overrideName);
    }
    if (!req.overrideComment.isNull()) {
        info.comment = sanitizeSingleLine(req.overrideComment);
    }
    if (!req.overrideCommentEs.isNull()) {
        info.commentEs = sanitizeSingleLine(req.overrideCommentEs);
    }
    if (!req.overrideVersion.isNull()) {
        info.version = sanitizeSingleLine(req.overrideVersion);
    }
    if (!req.overrideCategories.trimmed().isEmpty()) {
        info.categories = sanitizeCategories(req.overrideCategories);
    }
    if (!req.overrideStartupWMClass.isNull()) {
        info.startupWMClass = sanitizeSingleLine(req.overrideStartupWMClass);
    }
    if (!req.overrideMimeType.isNull()) {
        info.mimeType = sanitizeSingleLine(req.overrideMimeType);
    }
    if (!req.overrideExecFieldCode.isNull()) {
        info.execFieldCode = req.overrideExecFieldCode;
    }
    if (req.updateDesktopEntry) {
        info.terminal = req.overrideTerminal;
    }

    if (req.persistUpdatePrefs) {
        info.updateDesktopEntryPref = req.updateDesktopEntry;
        info.updateIconPref = req.updateIcon;
        info.removeSourcePref = req.removeSourceAfterUpdate;
    }

    if (req.updateIcon && (!req.customIconPath.trimmed().isEmpty() || !req.extractedIconBytes.isEmpty())) {
        QString updatedIconPath;
        if (!saveIconForApp(info.rootDir,
                            req.customIconPath,
                            req.extractedIconBytes,
                            req.extractedIconExt,
                            &updatedIconPath,
                            &ioErr)) {
            rollbackBinary();
            res.error = ioErr;
            return res;
        }
        if (!updatedIconPath.isEmpty()) {
            info.iconPath = updatedIconPath;
            if (!req.customIconPath.trimmed().isEmpty()) {
                info.hasCustomIcon = true;
            }
            res.logLines.append(
                QCoreApplication::translate("AppImageManager", "  Updated application icon: %1")
                    .arg(updatedIconPath));
        }
    }

    const QString launcherContent = generateLauncherScript(info.rootDir, appImageFileName, info.isolateData);
    if (!writeTextFileAtomic(info.launcherScriptPath, launcherContent, true, &ioErr)) {
        rollbackBinary();
        res.error = ioErr;
        return res;
    }
    res.logLines.append(
        QCoreApplication::translate("AppImageManager", "  Updated launcher wrapper: %1")
            .arg(info.launcherScriptPath));

    const QFileInfo srcFi(newSrcPath);
    const QFileInfo finalFi(info.appImagePath);
    info.originalFileName = srcFi.fileName();
    info.sourceDir = cleanAbs(srcFi.absolutePath());
    info.sha256 = newSha256;
    info.appImageSizeBytes = finalFi.size();
    info.updatedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    info.commentBilingualChecked = (!info.comment.isEmpty() && !info.commentEs.isEmpty()
                                    && info.comment.compare(info.commentEs, Qt::CaseInsensitive) != 0);
    info.binaryExists = true;

    if (req.updateDesktopEntry || !QFileInfo::exists(info.desktopFilePath)) {
        const QString desktopContent = generateDesktopEntry(info);
        if (!writeTextFileAtomic(info.desktopFilePath, desktopContent, false, &ioErr)) {
            rollbackBinary();
            res.error = ioErr;
            return res;
        }
        info.desktopEntryExists = true;
        res.logLines.append(
            QCoreApplication::translate("AppImageManager", "  Updated desktop entry: %1")
                .arg(info.desktopFilePath));
        res.detectedDesktopFiles = {info.desktopFilePath};
        res.desktopRefreshRecommended = true;
    }

    if (!saveMetadata(info, &ioErr)) {
        rollbackBinary();
        res.error = ioErr;
        return res;
    }
    if (QFileInfo::exists(backupPath)) {
        QFile::remove(backupPath);
    }
    res.logLines.append(
        QCoreApplication::translate("AppImageManager", "  Updated metadata manifest: %1")
            .arg(info.metadataPath));

    if (req.removeSourceAfterUpdate && newSrcPath != info.appImagePath) {
        if (QFile::remove(newSrcPath)) {
            res.logLines.append(
                QCoreApplication::translate("AppImageManager", "  Removed source AppImage: %1")
                    .arg(newSrcPath));
        } else {
            res.logLines.append(
                QCoreApplication::translate("AppImageManager", "  [WARN] Could not remove source AppImage: %1")
                    .arg(newSrcPath));
        }
    }

    refreshDesktopDatabase(desktopApplicationsDir());

    res.success = true;
    res.record = info;
    res.summary = info.version.isEmpty()
        ? QCoreApplication::translate("AppImageManager", "%1 was updated cleanly").arg(info.name)
        : QCoreApplication::translate("AppImageManager", "%1 was updated to %2").arg(info.name, info.version);
    return res;
}

bool AppImageManager::updateBilingualComments(const QString &slug,
                                              const QString &commentEn,
                                              const QString &commentEs) const
{
    auto existingOpt = loadInstalled(slug);
    if (!existingOpt.has_value()) {
        return false;
    }
    InstalledAppImage info = *existingOpt;
    const QString cleanEn = sanitizeSingleLine(commentEn);
    const QString cleanEs = sanitizeSingleLine(commentEs);
    const bool textChanged = (info.comment != cleanEn || info.commentEs != cleanEs);
    info.comment = cleanEn;
    info.commentEs = cleanEs;
    info.commentBilingualChecked = true;

    QString ioErr;
    if (!saveMetadata(info, &ioErr)) {
        return false;
    }
    if (textChanged && QFileInfo::exists(info.desktopFilePath)) {
        const QString desktopContent = generateDesktopEntry(info);
        writeTextFileAtomic(info.desktopFilePath, desktopContent, false, &ioErr);
        refreshDesktopDatabase(desktopApplicationsDir());
        rebuildKsycocaQuiet();
    }
    return true;
}
