#include "desktopappscanner.h"

#include "appimagemanager.h"
#include "hostedappengine.h"
#include "uninstallengine.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTextStream>
#include <algorithm>

namespace
{
bool isEnvAssignment(const QString &token)
{
    const int eq = token.indexOf(QLatin1Char('='));
    if (eq <= 0) {
        return false;
    }
    for (int i = 0; i < eq; ++i) {
        const QChar c = token.at(i);
        if (!(c.isLetterOrNumber() || c == QLatin1Char('_'))) {
            return false;
        }
    }
    return true;
}

bool isFieldCode(const QString &token)
{
    return token.size() == 2 && token.startsWith(QLatin1Char('%'));
}

bool isShellBinary(const QString &base)
{
    return base == QLatin1String("sh") || base == QLatin1String("dash")
           || base == QLatin1String("bash") || base == QLatin1String("zsh")
           || base == QLatin1String("fish");
}

bool isWrapperBinary(const QString &base)
{
    return base == QLatin1String("env") || base == QLatin1String("setsid")
           || base == QLatin1String("nohup") || base == QLatin1String("dbus-launch")
           || base == QLatin1String("gamemoderun") || base == QLatin1String("prime-run");
}

bool isShellBuiltinOrRedirect(const QString &token)
{
    if (token.isEmpty()) {
        return true;
    }
    if (token == QLatin1String("unset") || token == QLatin1String("export")
        || token == QLatin1String("cd") || token == QLatin1String("exec")
        || token == QLatin1String("eval") || token == QLatin1String("true")
        || token == QLatin1String("false") || token == QLatin1String(";")
        || token == QLatin1String("&&") || token == QLatin1String("||")
        || token == QLatin1String("&")) {
        return true;
    }
    if (token.startsWith(QLatin1Char('<')) || token.startsWith(QLatin1Char('>'))
        || token.contains(QStringLiteral(">/")) || token.contains(QStringLiteral("2>&1"))) {
        return true;
    }
    return false;
}

QString extractCommandFromShellSnippet(const QString &snippet)
{
    // Split on ';' and '&&' outside quotes, scanning statements from left to right.
    QStringList statements;
    QString current;
    QChar quote;
    bool escape = false;
    for (int i = 0; i < snippet.size(); ++i) {
        const QChar c = snippet.at(i);
        if (escape) {
            current.append(c);
            escape = false;
            continue;
        }
        if (c == QLatin1Char('\\') && quote != QLatin1Char('\'')) {
            escape = true;
            current.append(c);
            continue;
        }
        if (!quote.isNull()) {
            if (c == quote) {
                quote = QChar();
            }
            current.append(c);
            continue;
        }
        if (c == QLatin1Char('\'') || c == QLatin1Char('"')) {
            quote = c;
            current.append(c);
            continue;
        }
        if (c == QLatin1Char(';')) {
            statements.append(current.trimmed());
            current.clear();
            continue;
        }
        if (c == QLatin1Char('&') && i + 1 < snippet.size() && snippet.at(i + 1) == QLatin1Char('&')) {
            statements.append(current.trimmed());
            current.clear();
            ++i;
            continue;
        }
        current.append(c);
    }
    if (!current.trimmed().isEmpty()) {
        statements.append(current.trimmed());
    }

    // Prefer the last statement that looks like an actual executable invocation
    // (skipping setup statements like `unset ...`, `export ...`, `cd ...`).
    for (int idx = statements.size() - 1; idx >= 0; --idx) {
        const QString &stmt = statements.at(idx);
        const QStringList tokens = DesktopAppScanner::splitShellTokens(stmt);
        for (const QString &tok : tokens) {
            if (isEnvAssignment(tok) || isShellBuiltinOrRedirect(tok)) {
                if (tok == QLatin1String("unset") || tok == QLatin1String("export")
                    || tok == QLatin1String("cd")) {
                    break;
                }
                continue;
            }
            if (tok.startsWith(QLatin1Char('-'))) {
                continue;
            }
            return stmt;
        }
    }
    return {};
}

bool looksLikeFlatpakId(const QString &token)
{
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9_-]+\\.[A-Za-z0-9_-]+(\\.[A-Za-z0-9_-]+)+$"));
    return re.match(token).hasMatch();
}
} // namespace

QHash<QString, QString> DesktopAppScanner::queryXbpsDesktopOwners()
{
    QHash<QString, QString> owners;
    const QString xbpsQuery = QStandardPaths::findExecutable(QStringLiteral("xbps-query"));
    if (xbpsQuery.isEmpty()) {
        return owners;
    }

    QProcess proc;
    proc.start(xbpsQuery, {QStringLiteral("-o"), QStringLiteral("/usr/share/applications/*.desktop")});
    if (!proc.waitForFinished(10000)) {
        proc.kill();
        proc.waitForFinished(1000);
        return owners;
    }
    if (proc.exitCode() != 0) {
        return owners;
    }

    return DesktopAppScanner::parseXbpsOwnerOutput(QString::fromUtf8(proc.readAllStandardOutput()));
}

namespace
{
QString queryXbpsSinglePathOwner(const QString &xbpsQuery, const QString &filePath)
{
    QProcess proc;
    proc.start(xbpsQuery, {QStringLiteral("-o"), filePath});
    if (!proc.waitForFinished(6000)) {
        proc.kill();
        proc.waitForFinished(1000);
        return {};
    }
    if (proc.exitCode() != 0) {
        return {};
    }
    const QString line = QString::fromUtf8(proc.readAllStandardOutput()).trimmed().section(QLatin1Char('\n'), 0, 0);
    const int colon = line.indexOf(QStringLiteral(": "));
    return colon > 0 ? line.left(colon).trimmed() : QString();
}

QString queryXbpsFileOwner(const QString &filePath)
{
    if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
        return {};
    }
    const QString xbpsQuery = QStandardPaths::findExecutable(QStringLiteral("xbps-query"));
    if (xbpsQuery.isEmpty()) {
        return {};
    }
    QString owner = queryXbpsSinglePathOwner(xbpsQuery, filePath);
    if (!owner.isEmpty()) {
        return owner;
    }
    const QFileInfo fi(filePath);
    const QString canonical = fi.canonicalFilePath();
    if (!canonical.isEmpty() && canonical != QDir::cleanPath(filePath)) {
        owner = queryXbpsSinglePathOwner(xbpsQuery, canonical);
    }
    return owner;
}

} // namespace

QHash<QString, QString> DesktopAppScanner::queryInstalledXbpsPackages()
{
    QHash<QString, QString> installed;
    const QString xbpsQuery = QStandardPaths::findExecutable(QStringLiteral("xbps-query"));
    if (xbpsQuery.isEmpty()) {
        return installed;
    }

    QProcess proc;
    proc.start(xbpsQuery, {QStringLiteral("-l")});
    if (!proc.waitForFinished(10000)) {
        proc.kill();
        proc.waitForFinished(1000);
        return installed;
    }
    if (proc.exitCode() != 0) {
        return installed;
    }

    const QString output = QString::fromUtf8(proc.readAllStandardOutput());
    const QStringList lines = output.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        // Format: "ii kwin-6.8.4_1   KDE Window Manager"
        const QStringList parts = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.size() < 2) {
            continue;
        }
        const QString pkgVer = parts.at(1);
        const QString pkgName = DesktopAppScanner::stripXbpsVersion(pkgVer);
        if (!pkgName.isEmpty()) {
            installed.insert(pkgName, pkgVer);
        }
    }
    return installed;
}

namespace
{
QString resolveExecutablePath(const QString &rawPath, const QString &binaryName)
{
    if (!rawPath.isEmpty() && QDir::isAbsolutePath(rawPath) && QFileInfo::exists(rawPath)) {
        return QDir::cleanPath(rawPath);
    }
    if (binaryName.isEmpty()) {
        return {};
    }
    const QString home = QDir::homePath();
    const QStringList searchDirs = {
        home + QStringLiteral("/.local/bin"),
        home + QStringLiteral("/.opencode/bin"),
        QStringLiteral("/usr/local/bin"),
        QStringLiteral("/usr/bin"),
        QStringLiteral("/bin"),
    };
    for (const QString &dir : searchDirs) {
        const QString cand = QDir(dir).filePath(binaryName);
        if (QFileInfo(cand).isExecutable()) {
            return QDir::cleanPath(cand);
        }
    }
    const QString found = QStandardPaths::findExecutable(binaryName);
    return found.isEmpty() ? QString() : QDir::cleanPath(found);
}
} // namespace

QString DesktopAppScanner::stripXbpsVersion(const QString &pkgVer)
{
    const int dash = pkgVer.lastIndexOf(QLatin1Char('-'));
    return dash > 0 ? pkgVer.left(dash) : pkgVer;
}

QHash<QString, QString> DesktopAppScanner::parseXbpsOwnerOutput(const QString &output)
{
    QHash<QString, QString> owners;
    const QStringList lines = output.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        // Formats:
        //   "dolphin-26.12.0_1: /usr/share/applications/org.kde.dolphin.desktop (regular file)"
        //   "firefox-162.0.2_1: /usr/share/applications/firefox.desktop -> /usr/lib/firefox/firefox.desktop (link)"
        const int colon = line.indexOf(QStringLiteral(": "));
        if (colon <= 0) {
            continue;
        }
        const QString pkgVer = line.left(colon).trimmed();
        QString rest = line.mid(colon + 2).trimmed();
        const int paren = rest.lastIndexOf(QStringLiteral(" ("));
        if (paren > 0) {
            rest = rest.left(paren).trimmed();
        }
        const int arrow = rest.indexOf(QStringLiteral(" -> "));
        if (arrow > 0) {
            rest = rest.left(arrow).trimmed();
        }
        if (!pkgVer.isEmpty() && !rest.isEmpty()) {
            owners.insert(QDir::cleanPath(rest), pkgVer);
        }
    }
    return owners;
}

bool DesktopAppScanner::desktopAllowedInEnvironment(const QString &onlyShowIn,
                                                    const QString &notShowIn,
                                                    const QString &xdgCurrentDesktop)
{
    const QString rawDesktop = !xdgCurrentDesktop.isEmpty()
        ? xdgCurrentDesktop
        : qEnvironmentVariable("XDG_CURRENT_DESKTOP");
    QStringList currentDesktops = rawDesktop.split(QLatin1Char(':'), Qt::SkipEmptyParts);
    if (currentDesktops.isEmpty()) {
        currentDesktops.append(QStringLiteral("KDE"));
    }

    auto matchesCurrentDesktop = [&currentDesktops](const QString &entry) {
        for (const QString &cur : currentDesktops) {
            if (entry.compare(cur.trimmed(), Qt::CaseInsensitive) == 0) {
                return true;
            }
        }
        return false;
    };

    if (!notShowIn.isEmpty()) {
        const QStringList list = notShowIn.split(QLatin1Char(';'), Qt::SkipEmptyParts);
        for (const QString &item : list) {
            if (matchesCurrentDesktop(item)) {
                return false;
            }
        }
    }
    if (!onlyShowIn.isEmpty()) {
        const QStringList list = onlyShowIn.split(QLatin1Char(';'), Qt::SkipEmptyParts);
        bool matched = false;
        for (const QString &item : list) {
            if (matchesCurrentDesktop(item)) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            return false;
        }
    }
    return true;
}

QVector<DesktopAppScanner::SearchDir> DesktopAppScanner::defaultSearchDirs(const QString &homeDir)
{
    const QString home = homeDir.isEmpty() ? QDir::homePath() : homeDir;
    return {
        {home + QStringLiteral("/.local/share/applications"), AppOrigin::Local},
        {home + QStringLiteral("/.local/share/flatpak/exports/share/applications"), AppOrigin::Flatpak},
        {QStringLiteral("/usr/local/share/applications"), AppOrigin::Local},
        {QStringLiteral("/var/lib/flatpak/exports/share/applications"), AppOrigin::Flatpak},
        {QStringLiteral("/usr/share/applications"), AppOrigin::Native},
    };
}

QStringList DesktopAppScanner::splitShellTokens(const QString &command)
{
    QStringList tokens;
    QString current;
    QChar quote;
    bool escape = false;
    bool inToken = false;

    for (int i = 0; i < command.size(); ++i) {
        const QChar c = command.at(i);
        if (escape) {
            current.append(c);
            escape = false;
            inToken = true;
            continue;
        }
        if (c == QLatin1Char('\\') && quote != QLatin1Char('\'')) {
            escape = true;
            inToken = true;
            continue;
        }
        if (!quote.isNull()) {
            if (c == quote) {
                quote = QChar();
            } else {
                current.append(c);
            }
            inToken = true;
            continue;
        }
        if (c == QLatin1Char('\'') || c == QLatin1Char('"')) {
            quote = c;
            inToken = true;
            continue;
        }
        if (c.isSpace()) {
            if (inToken) {
                tokens.append(current);
                current.clear();
                inToken = false;
            }
            continue;
        }
        current.append(c);
        inToken = true;
    }
    if (inToken) {
        tokens.append(current);
    }
    return tokens;
}

DesktopAppScanner::ExecSummary DesktopAppScanner::unwrapExec(const QString &execLine, const QString &tryExec)
{
    ExecSummary summary;
    const QStringList tokens = splitShellTokens(execLine);

    int i = 0;
    while (i < tokens.size()) {
        const QString &tok = tokens.at(i);
        if (isEnvAssignment(tok) || isFieldCode(tok) || tok == QLatin1String("--")) {
            ++i;
            continue;
        }
        const QString base = QFileInfo(tok).fileName();

        if (isWrapperBinary(base)) {
            ++i;
            while (i < tokens.size() && (tokens.at(i).startsWith(QLatin1Char('-')) || isEnvAssignment(tokens.at(i)))) {
                ++i;
            }
            continue;
        }

        if (isShellBinary(base)) {
            // Look for `-c "<snippet>"` (or `-lc "<snippet>"`).
            for (int j = i + 1; j + 1 < tokens.size(); ++j) {
                if (tokens.at(j).startsWith(QLatin1Char('-')) && tokens.at(j).contains(QLatin1Char('c'))) {
                    const QString inner = extractCommandFromShellSnippet(tokens.at(j + 1));
                    if (!inner.isEmpty() && inner != execLine) {
                        return unwrapExec(inner, tryExec);
                    }
                    break;
                }
            }
            break;
        }

        if (base == QLatin1String("flatpak")) {
            summary.isFlatpak = true;
            bool seenRun = false;
            for (int j = i + 1; j < tokens.size(); ++j) {
                const QString &arg = tokens.at(j);
                if (!seenRun) {
                    if (arg == QLatin1String("run")) {
                        seenRun = true;
                    }
                    continue;
                }
                if (arg.startsWith(QLatin1Char('-')) || isFieldCode(arg)) {
                    // Skip option values when flag doesn't use '=' (e.g., `--branch=stable` vs `--branch stable`).
                    if ((arg == QLatin1String("--branch") || arg == QLatin1String("--arch")
                         || arg == QLatin1String("--command") || arg == QLatin1String("--file-forwarding"))
                        && !arg.contains(QLatin1Char('='))) {
                        if (arg != QLatin1String("--file-forwarding")) {
                            ++j;
                        }
                    }
                    continue;
                }
                if (arg == QLatin1String("@@") || arg == QLatin1String("@@u")) {
                    continue;
                }
                if (looksLikeFlatpakId(arg)) {
                    summary.flatpakId = arg;
                    summary.binaryName = arg.section(QLatin1Char('.'), -1).toLower();
                    break;
                }
            }
            return summary;
        }

        if (!tok.startsWith(QLatin1Char('-')) && !isShellBuiltinOrRedirect(tok)) {
            summary.binaryName = base;
            if (QDir::isAbsolutePath(tok)) {
                summary.binaryPath = QDir::cleanPath(tok);
            }
            break;
        }
        ++i;
    }

    if (summary.binaryName.isEmpty() && !tryExec.trimmed().isEmpty()) {
        summary.binaryName = QFileInfo(tryExec.trimmed()).fileName();
        if (QDir::isAbsolutePath(tryExec.trimmed())) {
            summary.binaryPath = QDir::cleanPath(tryExec.trimmed());
        }
    }
    return summary;
}

bool DesktopAppScanner::parseDesktopFile(const QString &filePath,
                                         AppOrigin defaultOrigin,
                                         DesktopAppInfo *out,
                                         bool *isHiddenOrNoDisplay,
                                         bool allowNoDisplay)
{
    if (isHiddenOrNoDisplay) {
        *isHiddenOrNoDisplay = false;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return false;
    }

    QTextStream stream(&file);
    bool inMainGroup = false;
    bool foundMainGroup = false;

    QString type;
    QString name;
    QString genericName;
    QString genericNameEs;
    QString comment;
    QString commentEs;
    int commentEsPrio = 0;
    int genericEsPrio = 0;
    QString icon;
    QString execLine;
    QString tryExec;
    QString categoriesRaw;
    QString onlyShowIn;
    QString notShowIn;
    QString startupWMClass;
    QString flatpakField;
    bool nexoidAppImage = false;
    QString nexoidAppImageSlug;
    QString nexoidAppImagePath;
    QString nexoidAppImageRoot;
    bool noDisplay = false;
    bool hidden = false;
    bool terminal = false;

    while (!stream.atEnd()) {
        const QString line = stream.readLine().trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
            continue;
        }
        if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
            if (foundMainGroup) {
                break; // Stop before [Desktop Action ...] groups
            }
            inMainGroup = (line == QLatin1String("[Desktop Entry]"));
            if (inMainGroup) {
                foundMainGroup = true;
            }
            continue;
        }
        if (!inMainGroup) {
            continue;
        }

        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) {
            continue;
        }
        const QString key = line.left(eq).trimmed();
        const QString value = line.mid(eq + 1).trimmed();

        // Capture localized Spanish Comment[es]/GenericName[es] while ignoring other localized variants.
        if (const int lb = key.indexOf(QLatin1Char('[')); lb > 0) {
            auto esPrio = [lb](const QString &k, QLatin1StringView base) -> int {
                if (lb != base.size() || !k.startsWith(base)) {
                    return 0;
                }
                const QStringView loc = QStringView(k).mid(lb);
                if (loc == QLatin1String("[es_ES]")) {
                    return 3;
                }
                if (loc == QLatin1String("[es]")) {
                    return 2;
                }
                if (loc.startsWith(QLatin1String("[es_")) && loc.endsWith(QLatin1Char(']'))) {
                    return 1;
                }
                return 0;
            };
            if (const int p = esPrio(key, QLatin1String("Comment")); p > commentEsPrio) {
                commentEsPrio = p;
                commentEs = value;
            } else if (const int gp = esPrio(key, QLatin1String("GenericName")); gp > genericEsPrio) {
                genericEsPrio = gp;
                genericNameEs = value;
            }
            continue;
        }

        if (key == QLatin1String("Type")) {
            type = value;
        } else if (key == QLatin1String("Name")) {
            name = value;
        } else if (key == QLatin1String("GenericName")) {
            genericName = value;
        } else if (key == QLatin1String("Comment")) {
            comment = value;
        } else if (key == QLatin1String("Icon")) {
            icon = value;
        } else if (key == QLatin1String("Exec")) {
            execLine = value;
        } else if (key == QLatin1String("TryExec")) {
            tryExec = value;
        } else if (key == QLatin1String("Categories")) {
            categoriesRaw = value;
        } else if (key == QLatin1String("OnlyShowIn")) {
            onlyShowIn = value;
        } else if (key == QLatin1String("NotShowIn")) {
            notShowIn = value;
        } else if (key == QLatin1String("StartupWMClass")) {
            startupWMClass = value;
        } else if (key == QLatin1String("X-Flatpak")) {
            flatpakField = value;
        } else if (key == QLatin1String("X-Nexoid-AppImage")) {
            nexoidAppImage = (value.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0);
        } else if (key == QLatin1String("X-Nexoid-AppImage-Slug")) {
            nexoidAppImageSlug = value;
        } else if (key == QLatin1String("X-Nexoid-AppImage-Path")) {
            nexoidAppImagePath = value;
        } else if (key == QLatin1String("X-Nexoid-AppImage-Root")) {
            nexoidAppImageRoot = value;
        } else if (key == QLatin1String("NoDisplay")) {
            noDisplay = (value.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0);
        } else if (key == QLatin1String("Hidden")) {
            hidden = (value.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0);
        } else if (key == QLatin1String("Terminal")) {
            terminal = (value.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0);
        }
    }

    if (hidden || (noDisplay && !allowNoDisplay)) {
        if (isHiddenOrNoDisplay) {
            *isHiddenOrNoDisplay = true;
        }
        return false;
    }

    if (!foundMainGroup || type != QLatin1String("Application") || name.isEmpty() || execLine.isEmpty()) {
        return false;
    }

    if (!desktopAllowedInEnvironment(onlyShowIn, notShowIn)) {
        return false;
    }

    const QFileInfo fi(filePath);
    QString desktopId = fi.fileName();
    if (desktopId.endsWith(QStringLiteral(".desktop"), Qt::CaseInsensitive)) {
        desktopId.chop(8);
    }

    const ExecSummary execInfo = unwrapExec(execLine, tryExec);

    if (noDisplay) {
        const QString idLow = desktopId.toLower();
        const QString binLow = execInfo.binaryName.toLower();
        // Skip KCM control sub-modules, URL geo handlers, and dummy /usr/bin/false entries.
        if (idLow.startsWith(QLatin1String("kcm_"))
            || idLow.endsWith(QLatin1String("-geo-handler"))
            || binLow.isEmpty()
            || binLow == QLatin1String("false")
            || binLow == QLatin1String("kcmshell6")) {
            return false;
        }
    }

    DesktopAppInfo info;
    info.desktopId = desktopId;
    info.name = name;
    info.comment = !comment.isEmpty() ? comment : genericName;
    info.commentEs = !commentEs.isEmpty() ? commentEs : genericNameEs;
    info.iconName = icon;
    info.desktopFilePath = fi.absoluteFilePath();
    info.execRaw = execLine;
    info.binaryName = execInfo.binaryName;
    info.resolvedBinaryPath = resolveExecutablePath(execInfo.binaryPath, execInfo.binaryName);
    info.startupWMClass = startupWMClass;
    info.categories = categoriesRaw.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    info.isTerminal = terminal;
    if (noDisplay) {
        info.isSystemDangerous = true;
        info.requirePathsToShow = true;
        info.isSensitive = true;
        const bool useEs = qApp && qApp->property("uiLanguage").toString() == QLatin1String("es_ES");
        info.sensitiveReason = useEs
            ? QStringLiteral("PELIGROSO: Servicio o componente oculto del sistema. Restablecer su configuración o desinstalarlo puede romper Plasma, Wayland, el audio o la autenticación del escritorio.")
            : QStringLiteral("DANGEROUS: Hidden system/desktop component. Resetting its configuration or uninstalling it can break Plasma, Wayland, audio, or desktop authentication.");
    }

    if (nexoidAppImage || !nexoidAppImageRoot.isEmpty()) {
        info.origin = AppOrigin::AppImage;
        info.appImageSlug = !nexoidAppImageSlug.isEmpty()
            ? AppImageManager::sanitizeSlug(nexoidAppImageSlug)
            : AppImageManager::sanitizeSlug(QFileInfo(nexoidAppImageRoot).fileName());
        info.appImageRootDir = !nexoidAppImageRoot.isEmpty()
            ? QDir::cleanPath(nexoidAppImageRoot)
            : (AppImageManager::defaultRootDir() + QLatin1Char('/') + info.appImageSlug);
        info.appImagePath = !nexoidAppImagePath.isEmpty()
            ? QDir::cleanPath(nexoidAppImagePath)
            : (info.appImageRootDir + QLatin1Char('/') + info.appImageSlug + QStringLiteral(".AppImage"));
        if (auto rec = AppImageManager::loadFromAppRootDir(info.appImageRootDir)) {
            info.appImageSlug = rec->slug;
            info.appImagePath = rec->appImagePath;
            info.appImageVersion = rec->version;
            info.appImageIsolateData = rec->isolateData;
            if (!rec->comment.isEmpty()) {
                info.comment = rec->comment;
            }
            if (!rec->commentEs.isEmpty()) {
                info.commentEs = rec->commentEs;
            }
        }
        info.resolvedBinaryPath = info.appImagePath;
        const QString appImgBase = QFileInfo(info.appImagePath).fileName();
        info.binaryName = !appImgBase.isEmpty() ? appImgBase : info.appImageSlug;
    } else if (defaultOrigin == AppOrigin::Flatpak || execInfo.isFlatpak || !flatpakField.isEmpty()) {
        info.origin = AppOrigin::Flatpak;
        info.flatpakIsSystem = !info.desktopFilePath.startsWith(QDir::homePath() + QLatin1Char('/'));
        if (!flatpakField.isEmpty() && looksLikeFlatpakId(flatpakField)) {
            info.flatpakId = flatpakField;
        } else if (!execInfo.flatpakId.isEmpty() && looksLikeFlatpakId(execInfo.flatpakId)) {
            info.flatpakId = execInfo.flatpakId;
        } else if (looksLikeFlatpakId(desktopId)) {
            info.flatpakId = desktopId;
        }
        if (info.binaryName.isEmpty() && !info.flatpakId.isEmpty()) {
            info.binaryName = info.flatpakId.section(QLatin1Char('.'), -1).toLower();
        }
    } else {
        info.origin = defaultOrigin;
    }

    // Reclassify launcher-hosted / wrapper-launched apps (Steam games, Lutris, Heroic,
    // Bottles, Prism Launcher instances, browser PWAs, Wine shortcuts, URI shortcuts)
    // so they are never misattributed to their parent launcher's XBPS/Flatpak package.
    HostedAppEngine::detectAndClassify(info);

    if (out) {
        *out = info;
    }
    return true;
}

QVector<DesktopAppInfo> DesktopAppScanner::scan(
    const QVector<SearchDir> &dirs,
    bool probeXbpsOwnership,
    bool includeDangerousSystem,
    const QHash<QString, QString> *preloadedDesktopOwners,
    const QHash<QString, QString> *preloadedInstalledPkgs)
{
    const bool useDefaultDirs = dirs.isEmpty();
    const QVector<SearchDir> searchDirs = useDefaultDirs ? defaultSearchDirs() : dirs;
    const bool checkXbps = probeXbpsOwnership && useDefaultDirs;
    const QHash<QString, QString> ownedDesktopOwners = (checkXbps && !preloadedDesktopOwners)
        ? queryXbpsDesktopOwners()
        : QHash<QString, QString>();
    const QHash<QString, QString> &xbpsDesktopOwners =
        (checkXbps && preloadedDesktopOwners) ? *preloadedDesktopOwners : ownedDesktopOwners;

    QSet<QString> claimedDesktopIds;
    QVector<DesktopAppInfo> results;

    for (const SearchDir &searchDir : searchDirs) {
        QDir dir(searchDir.path);
        if (!dir.exists()) {
            continue;
        }

        const QFileInfoList entries = dir.entryInfoList(
            {QStringLiteral("*.desktop")},
            QDir::Files | QDir::Readable,
            QDir::Name);

        for (const QFileInfo &entry : entries) {
            QString desktopId = entry.fileName();
            if (desktopId.endsWith(QStringLiteral(".desktop"), Qt::CaseInsensitive)) {
                desktopId.chop(8);
            }

            // FreeDesktop precedence: first directory defining a desktopId wins,
            // including when a user override marks it Hidden=true / NoDisplay=true.
            if (claimedDesktopIds.contains(desktopId)) {
                continue;
            }

            DesktopAppInfo info;
            bool hiddenOrNoDisplay = false;
            const bool valid = parseDesktopFile(entry.absoluteFilePath(),
                                                searchDir.defaultOrigin,
                                                &info,
                                                &hiddenOrNoDisplay,
                                                includeDangerousSystem);
            if (hiddenOrNoDisplay) {
                claimedDesktopIds.insert(desktopId);
                continue;
            }
            if (!valid) {
                continue;
            }

            claimedDesktopIds.insert(desktopId);

            // Refine XBPS vs Local ownership using real XBPS database when scanning live system.
            if (checkXbps
                && info.origin != AppOrigin::Flatpak
                && info.origin != AppOrigin::AppImage
                && info.origin != AppOrigin::Hosted) {
                QString ownerPkgVer = xbpsDesktopOwners.value(QDir::cleanPath(info.desktopFilePath));
                const bool binaryIsLocalInstall =
                    !info.resolvedBinaryPath.isEmpty()
                    && (info.resolvedBinaryPath.startsWith(QDir::homePath() + QLatin1Char('/'))
                        || info.resolvedBinaryPath.startsWith(QStringLiteral("/usr/local/"))
                        || info.resolvedBinaryPath.startsWith(QStringLiteral("/opt/")));
                if (ownerPkgVer.isEmpty() && !binaryIsLocalInstall) {
                    // Check in-memory XBPS desktop map before forking xbps-query -o.
                    const QString sysDesktop =
                        QStringLiteral("/usr/share/applications/") + info.desktopId + QStringLiteral(".desktop");
                    ownerPkgVer = xbpsDesktopOwners.value(sysDesktop);
                }
                if (ownerPkgVer.isEmpty() && !info.resolvedBinaryPath.isEmpty() && !binaryIsLocalInstall) {
                    ownerPkgVer = queryXbpsFileOwner(info.resolvedBinaryPath);
                }
                if (!ownerPkgVer.isEmpty()) {
                    info.origin = AppOrigin::Native;
                    info.xbpsPackageVersion = ownerPkgVer;
                    info.xbpsPackage = stripXbpsVersion(ownerPkgVer);
                } else {
                    info.origin = AppOrigin::Local;
                }
            }

            if (includeDangerousSystem
                && info.desktopId.compare(QStringLiteral("nexoid"), Qt::CaseInsensitive) != 0
                && UninstallEngine::isProtectedFromUninstall(info, nullptr, false)) {
                info.isSystemDangerous = true;
                info.isSensitive = true;
                if (info.sensitiveReason.isEmpty()) {
                    const bool useEs = qApp && qApp->property("uiLanguage").toString() == QLatin1String("es_ES");
                    info.sensitiveReason = useEs
                        ? QStringLiteral("PELIGROSO: Componente protegido del sistema o controlador. Modificarlo o desinstalarlo puede dejar el escritorio o el sistema inestable.")
                        : QStringLiteral("DANGEROUS: Protected desktop or driver component. Modifying or uninstalling it can leave your desktop or system unstable.");
                }
            }

            results.append(info);
        }
    }

    // When Danger Zone system mode is enabled, also include core installed XBPS system packages
    // that have no .desktop launcher but carry real analyzable user configs/caches/data in $HOME.
    if (includeDangerousSystem && checkXbps) {
        const QHash<QString, QString> ownedInstalled = preloadedInstalledPkgs
            ? QHash<QString, QString>()
            : queryInstalledXbpsPackages();
        const QHash<QString, QString> &installedPkgs = preloadedInstalledPkgs ? *preloadedInstalledPkgs : ownedInstalled;
        QSet<QString> existingPkgs;
        for (const DesktopAppInfo &a : results) {
            if (!a.xbpsPackage.isEmpty()) {
                existingPkgs.insert(a.xbpsPackage.toLower());
            }
        }

        const bool useEs = qApp && qApp->property("uiLanguage").toString() == QLatin1String("es_ES");
        struct SystemPkgSpec {
            const char *pkg;
            const char *desktopId;
            const char *name;
            const char *binary;
            const char *icon;
            const char *commentEn;
            const char *commentEs;
            const char *reasonEn;
            const char *reasonEs;
        };
        static const SystemPkgSpec kSystemSpecs[] = {
            {"kwin", "sys-kwin", "KWin", "kwin_wayland", "kwin",
             "KDE Plasma Wayland compositor & window manager",
             "Compositor Wayland y gestor de ventanas de KDE Plasma",
             "DANGEROUS: Core KDE compositor. Resetting KWin config resets all window rules, monitor layouts, and shortcuts; uninstalling breaks Plasma.",
             "PELIGROSO: Compositor principal de KDE. Restablecer KWin borra reglas de ventanas, pantallas y atajos; desinstalarlo rompe Plasma."},
            {"fish-shell", "sys-fish", "Fish Shell", "fish", "utilities-terminal",
             "Interactive user shell, functions & prompt config",
             "Shell interactivo de usuario, funciones y configuración",
             "DANGEROUS: Your primary interactive shell (~/.config/fish). Deleting config removes custom functions and shell aliases.",
             "PELIGROSO: Tu shell interactivo principal (~/.config/fish). Borrar su configuración elimina funciones personalizadas y alias."},
            {"bash", "sys-bash", "Bash", "bash", "utilities-terminal",
             "GNU Bourne-Again shell & login startup scripts",
             "Shell GNU Bash y scripts de inicio de sesión",
             "DANGEROUS: Core POSIX/system shell (~/.bashrc, ~/.bash_profile). Removing bash or its startup scripts can break system scripts and login sessions.",
             "PELIGROSO: Shell base del sistema (~/.bashrc, ~/.bash_profile). Eliminar Bash o sus scripts puede romper el sistema y el inicio de sesión."},
            {"flatpak", "sys-flatpak", "Flatpak", "flatpak", "system-software-install",
             "Application sandbox runtime & global overrides",
             "Entorno aislado de aplicaciones y anulaciones globales",
             "DANGEROUS: Flatpak runtime manager and global sandbox overrides (~/.local/share/flatpak/overrides/global). Removing affects all Flatpak apps.",
             "PELIGROSO: Gestor de Flatpak y anulaciones globales (~/.local/share/flatpak/overrides/global). Tocarlo afecta a todas las apps Flatpak."},
            {"openssh", "sys-openssh", "OpenSSH", "ssh", "network-server",
             "SSH client private keys & known hosts (~/.ssh)",
             "Claves privadas SSH y hosts conocidos (~/.ssh)",
             "CRITICAL: ~/.ssh contains your private SSH authentication keys and server configs. Permanent deletion cannot be undone.",
             "CRÍTICO: ~/.ssh contiene tus claves privadas de autenticación SSH y configuraciones de servidores. El borrado permanente es irreversible."},
            {"gnupg", "sys-gnupg", "GnuPG", "gpg", "kgpg",
             "PGP/GPG encryption & signing keyring (~/.gnupg)",
             "Anillo de claves criptográficas PGP/GPG (~/.gnupg)",
             "CRITICAL: ~/.gnupg stores your private PGP/GPG keys and trust database. Deleting it permanently loses access to encrypted data.",
             "CRÍTICO: ~/.gnupg almacena tus claves privadas PGP/GPG y base de confianza. Borrarlo impide descifrar datos permanentemente."},
            {"git", "sys-git", "Git", "git", "vcs-normal",
             "Distributed version control global config",
             "Configuración global de control de versiones Git",
             "DANGEROUS: Stores your global Git identity, credentials helpers, and aliases (~/.gitconfig, ~/.config/git).",
             "PELIGROSO: Guarda tu identidad global de Git, credenciales y alias (~/.gitconfig, ~/.config/git)."},
            {"mesa-dri", "sys-mesa", "Mesa GPU Drivers", "glxinfo", "video-display",
             "OpenGL/Vulkan userspace drivers & shader cache",
             "Controladores gráficos OpenGL/Vulkan y caché de shaders",
             "DANGEROUS: Core Linux graphics stack. Clearing shader cache is recoverable, but uninstalling mesa-dri breaks 3D acceleration and Wayland.",
             "PELIGROSO: Pila gráfica principal de Linux. Limpiar la caché de shaders se regenera, pero desinstalar mesa-dri rompe Wayland y la aceleración 3D."},
            {"nvidia", "sys-nvidia", "NVIDIA Driver", "nvidia-smi", "nvidia",
             "Proprietary NVIDIA GPU driver & shader cache",
             "Controlador propietario NVIDIA y caché de shaders",
             "DANGEROUS: Core GPU driver. Clearing ~/.cache/nvidia regenerates shaders, but uninstalling nvidia breaks NVIDIA GPU acceleration.",
             "PELIGROSO: Controlador principal de la GPU. Limpiar ~/.cache/nvidia regenera los shaders, pero desinstalar nvidia rompe la aceleración GPU de NVIDIA."},
            {"powerdevil", "sys-powerdevil", "PowerDevil", "org_kde_powerdevil", "preferences-system-power-management",
             "KDE Plasma battery & power management daemon",
             "Servicio de gestión de energía y batería de KDE Plasma",
             "DANGEROUS: Manages laptop power profiles, sleep/suspend, and brightness. Resetting clears power rules; uninstalling breaks Plasma power control.",
             "PELIGROSO: Gestiona perfiles de energía, suspensión y brillo. Restablecerlo borra tus reglas de energía; desinstalarlo rompe el control energético."},
            {"kscreenlocker", "sys-kscreenlocker", "KScreenLocker", "kscreenlocker_greet", "system-lock-screen",
             "KDE Plasma screen lock service & settings",
             "Servicio de bloqueo de pantalla de KDE Plasma",
             "DANGEROUS: Controls session screen locking. Uninstalling or misconfiguring can break desktop locking.",
             "PELIGROSO: Controla el bloqueo de pantalla de la sesión. Desinstalarlo o dañarlo puede romper el bloqueo del escritorio."},
            {"gtk+3", "sys-gtk3", "GTK 3", "gtk-launch", "preferences-desktop-theme",
             "GTK 3 toolkit theme & interface configuration",
             "Configuración de tema e interfaz de GTK 3",
             "DANGEROUS: Core UI toolkit used by many apps (~/.config/gtk-3.0). Uninstalling breaks GTK 3 applications.",
             "PELIGROSO: Biblioteca gráfica usada por muchas aplicaciones (~/.config/gtk-3.0). Desinstalarla rompe las aplicaciones GTK 3."},
            {"gtk4", "sys-gtk4", "GTK 4", "gtk4-launch", "preferences-desktop-theme",
             "GTK 4 toolkit theme & interface configuration",
             "Configuración de tema e interfaz de GTK 4",
             "DANGEROUS: Core UI toolkit (~/.config/gtk-4.0). Uninstalling breaks GTK 4 applications.",
             "PELIGROSO: Biblioteca gráfica (~/.config/gtk-4.0). Desinstalarla rompe las aplicaciones GTK 4."},
            {"xsettingsd", "sys-xsettingsd", "XSettingsd", "xsettingsd", "preferences-desktop-theme",
             "XWayland theme, cursor & font settings daemon",
             "Servicio de temas, cursor y fuentes para XWayland",
             "DANGEROUS: Synchronizes KDE Breeze theme/DPI to XWayland apps (~/.config/xsettingsd).",
             "PELIGROSO: Sincroniza el tema y DPI de KDE Breeze hacia aplicaciones XWayland (~/.config/xsettingsd)."},
            {"fontconfig", "sys-fontconfig", "Fontconfig", "fc-cache", "preferences-desktop-font",
             "System font configuration & cache",
             "Configuración y caché de tipografías del sistema",
             "DANGEROUS: Core font rendering library. Clearing font cache regenerates, but uninstalling breaks text rendering.",
             "PELIGROSO: Biblioteca principal de fuentes. La caché se regenera, pero desinstalarla rompe el renderizado de texto."},
            {"fastfetch", "sys-fastfetch", "Fastfetch", "fastfetch", "hwinfo",
             "Custom terminal system info configuration",
             "Configuración personalizada de información del sistema",
             "CAUTION: Contains your custom Fastfetch layout and logo config (~/.config/fastfetch).",
             "PRECAUCIÓN: Contiene tu configuración personalizada de diseño y logo de Fastfetch (~/.config/fastfetch)."},
        };

        for (const SystemPkgSpec &spec : kSystemSpecs) {
            const QString pkgName = QString::fromLatin1(spec.pkg);
            if (!installedPkgs.contains(pkgName) || existingPkgs.contains(pkgName.toLower())) {
                continue;
            }
            DesktopAppInfo info;
            info.desktopId = QString::fromLatin1(spec.desktopId);
            info.name = QString::fromLatin1(spec.name);
            info.comment = QString::fromUtf8(spec.commentEn);
            info.commentEs = QString::fromUtf8(spec.commentEs);
            info.iconName = QString::fromLatin1(spec.icon);
            info.binaryName = QString::fromLatin1(spec.binary);
            info.resolvedBinaryPath = resolveExecutablePath(QString(), info.binaryName);
            info.execRaw = info.resolvedBinaryPath.isEmpty() ? info.binaryName : info.resolvedBinaryPath;
            info.origin = AppOrigin::Native;
            info.xbpsPackage = pkgName;
            info.xbpsPackageVersion = installedPkgs.value(pkgName);
            info.isSystemDangerous = true;
            info.requirePathsToShow = true;
            info.isSensitive = true;
            info.sensitiveReason = useEs ? QString::fromUtf8(spec.reasonEs) : QString::fromUtf8(spec.reasonEn);
            results.append(info);
            existingPkgs.insert(pkgName.toLower());
        }
    }

    // Deduplicate identical system aliases (e.g., systemsettings.desktop vs kdesystemsettings.desktop).
    QVector<DesktopAppInfo> deduped;
    QSet<QString> seenSignatures;
    for (const DesktopAppInfo &app : results) {
        QString sig;
        if (app.origin == AppOrigin::Flatpak) {
            sig = QStringLiteral("flatpak:") + app.flatpakId.toLower();
        } else if (app.origin == AppOrigin::Hosted) {
            sig = QStringLiteral("hosted:%1:%2:%3")
                      .arg(static_cast<int>(app.hostedKind))
                      .arg(app.hostedAppId.toLower(), app.desktopId.toLower());
        } else {
            sig = QStringLiteral("bin:") + app.binaryName.toLower() + QLatin1Char('|') + app.execRaw.trimmed();
        }
        if ((!app.binaryName.isEmpty() || app.origin == AppOrigin::Hosted) && seenSignatures.contains(sig)) {
            continue;
        }
        seenSignatures.insert(sig);
        deduped.append(app);
    }

    std::sort(deduped.begin(), deduped.end(), [](const DesktopAppInfo &a, const DesktopAppInfo &b) {
        const int cmp = QString::compare(a.name, b.name, Qt::CaseInsensitive);
        if (cmp != 0) {
            return cmp < 0;
        }
        return a.desktopId < b.desktopId;
    });

    return deduped;
}
