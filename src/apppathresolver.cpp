#include "apppathresolver.h"

#include "appimagemanager.h"
#include "hostedappengine.h"
#include "livestorageanalyzer.h"
#include "rustbridge.h"

#include <QByteArray>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include <algorithm>
#include <cstdint>
#include <utility>

namespace
{
QString cleanAbsolute(const QString &path)
{
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

QString categoryToKey(EntryCategory cat)
{
    switch (cat) {
    case EntryCategory::Config:
        return QStringLiteral("config");
    case EntryCategory::Cache:
        return QStringLiteral("cache");
    case EntryCategory::State:
        return QStringLiteral("state");
    case EntryCategory::Data:
        return QStringLiteral("data");
    case EntryCategory::FlatpakOverride:
        return QStringLiteral("flatpak_override");
    }
    return QStringLiteral("config");
}

EntryCategory categoryFromKey(const QString &key)
{
    if (key == QLatin1String("cache")) return EntryCategory::Cache;
    if (key == QLatin1String("state")) return EntryCategory::State;
    if (key == QLatin1String("data")) return EntryCategory::Data;
    if (key == QLatin1String("flatpak_override")) return EntryCategory::FlatpakOverride;
    return EntryCategory::Config;
}

QString confidenceToKey(MatchConfidence conf)
{
    switch (conf) {
    case MatchConfidence::Exact:
        return QStringLiteral("exact");
    case MatchConfidence::Curated:
        return QStringLiteral("curated");
    case MatchConfidence::Heuristic:
        return QStringLiteral("heuristic");
    }
    return QStringLiteral("heuristic");
}

MatchConfidence confidenceFromKey(const QString &key)
{
    if (key == QLatin1String("exact")) return MatchConfidence::Exact;
    if (key == QLatin1String("curated")) return MatchConfidence::Curated;
    return MatchConfidence::Heuristic;
}

QJsonArray setToJsonArray(const QSet<QString> &set)
{
    QJsonArray arr;
    for (const QString &s : set) {
        arr.append(s);
    }
    return arr;
}
} // namespace

AppPathResolver::AppPathResolver(const QString &homeDir, const QString &appImageRootDir)
    : m_homeDir(cleanAbsolute(homeDir.isEmpty() ? QDir::homePath() : homeDir))
    , m_appImageRootDir(cleanAbsolute(appImageRootDir.isEmpty() ? AppImageManager::defaultRootDir() : appImageRootDir))
{
    loadRulesFromResource();
}

void AppPathResolver::loadRulesFromResource()
{
    Q_INIT_RESOURCE(rules);

    QFile file(QStringLiteral(":/rules/rules.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        return;
    }

    QJsonObject req;
    req.insert(QStringLiteral("rules_json"), QString::fromUtf8(file.readAll()));
    req.insert(QStringLiteral("home_dir"), m_homeDir);
    const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_resolver_parse_rules_json, req);

    for (const QJsonValue &val : resp.value(QStringLiteral("protected_paths")).toArray()) {
        const QString p = val.toString();
        if (!p.isEmpty()) {
            m_protectedPaths.insert(p);
        }
    }

    for (const QJsonValue &val : resp.value(QStringLiteral("rules")).toArray()) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        CuratedRule rule;
        for (const QJsonValue &id : obj.value(QStringLiteral("desktop_ids")).toArray()) {
            rule.desktopIds.append(id.toString());
        }
        for (const QJsonValue &bin : obj.value(QStringLiteral("binaries")).toArray()) {
            rule.binaries.append(bin.toString());
        }
        for (const QJsonValue &fp : obj.value(QStringLiteral("flatpak_ids")).toArray()) {
            rule.flatpakIds.append(fp.toString());
        }
        rule.replaceGenericFlatpak = obj.value(QStringLiteral("replace_generic_flatpak")).toBool(false);
        rule.sensitive = obj.value(QStringLiteral("sensitive")).toBool(false);
        rule.sensitiveReason = obj.value(QStringLiteral("sensitive_reason")).toString();
        rule.sensitiveReasonEs = obj.value(QStringLiteral("sensitive_reason_es")).toString();
        for (const QJsonValue &ev : obj.value(QStringLiteral("entries")).toArray()) {
            const QJsonObject eo = ev.toObject();
            CuratedEntry ce;
            ce.relativePath = eo.value(QStringLiteral("relative_path")).toString();
            ce.category = categoryFromKey(eo.value(QStringLiteral("category")).toString());
            ce.note = eo.value(QStringLiteral("note")).toString();
            ce.noteEs = eo.value(QStringLiteral("note_es")).toString();
            if (!ce.relativePath.isEmpty()) {
                rule.entries.append(std::move(ce));
            }
        }
        const int ruleIdx = m_rules.size();
        for (const QString &id : rule.desktopIds) {
            m_rulesByDesktopId[id].append(ruleIdx);
            if (rule.replaceGenericFlatpak) {
                m_replaceFlatpakByDesktopId.insert(id);
            }
        }
        for (const QString &bin : rule.binaries) {
            m_rulesByBinary[bin].append(ruleIdx);
        }
        for (const QString &fp : rule.flatpakIds) {
            m_rulesByFlatpakId[fp].append(ruleIdx);
            if (rule.replaceGenericFlatpak) {
                m_replaceFlatpakByFlatpakId.insert(fp);
            }
        }
        m_rules.append(std::move(rule));
    }
}

bool AppPathResolver::isProtectedPath(const QString &absolutePath, bool allowProtectedSystemPaths) const
{
    QJsonObject req;
    req.insert(QStringLiteral("absolute_path"), absolutePath);
    req.insert(QStringLiteral("home_dir"), m_homeDir);
    req.insert(QStringLiteral("appimage_root_dir"), m_appImageRootDir);
    req.insert(QStringLiteral("protected_paths"), setToJsonArray(m_protectedPaths));
    req.insert(QStringLiteral("allow_protected_system_paths"), allowProtectedSystemPaths);
    return NexoidRust::callJsonObject(&nexoid_resolver_is_protected_json, req)
        .value(QStringLiteral("value"))
        .toBool(true);
}

bool AppPathResolver::defaultSelectionForCategory(EntryCategory category)
{
    return category == EntryCategory::Config
           || category == EntryCategory::Cache
           || category == EntryCategory::State;
}

void AppPathResolver::addCandidateIfExists(const QString &absolutePath,
                                           EntryCategory category,
                                           MatchConfidence confidence,
                                           const QString &note,
                                           QVector<AppDataPath> &out,
                                           bool allowProtectedPaths,
                                           bool forceUnchecked) const
{
    const QString cleaned = cleanAbsolute(absolutePath);
    if (isProtectedPath(cleaned, allowProtectedPaths)) {
        return;
    }

    const QFileInfo fi(cleaned);
    if (!fi.exists() && !fi.isSymLink()) {
        return;
    }

    if (fi.isDir() && !fi.isSymLink()) {
        QDirIterator it(cleaned, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        if (!it.hasNext()) {
            return;
        }
    }

    AppDataPath item;
    item.path = cleaned;
    item.category = category;
    item.confidence = confidence;
    item.isDirectory = fi.isDir() && !fi.isSymLink();
    item.isSymlink = fi.isSymLink();
    item.defaultSelected = (forceUnchecked || m_protectedPaths.contains(cleaned))
        ? false
        : defaultSelectionForCategory(category);
    item.note = note;
    out.append(std::move(item));
}

void AppPathResolver::resolveCurated(DesktopAppInfo &app,
                                     QVector<AppDataPath> &out,
                                     bool allowProtectedPaths) const
{
    const QString idLow = app.desktopId.toLower();
    const QString binLow = app.binaryName.toLower();
    const QString fpLow = app.flatpakId.toLower();
    const bool useEs = qApp && qApp->property("uiLanguage").toString() == QLatin1String("es_ES");

    QVector<int> matchedIndices;
    auto collectMatches = [&](const QHash<QString, QVector<int>> &index, const QString &key) {
        if (key.isEmpty()) {
            return;
        }
        const auto it = index.constFind(key);
        if (it == index.constEnd()) {
            return;
        }
        for (int idx : it.value()) {
            if (!matchedIndices.contains(idx)) {
                matchedIndices.append(idx);
            }
        }
    };
    collectMatches(m_rulesByDesktopId, idLow);
    collectMatches(m_rulesByBinary, binLow);
    collectMatches(m_rulesByFlatpakId, fpLow);
    if (matchedIndices.size() > 1) {
        std::sort(matchedIndices.begin(), matchedIndices.end());
    }

    for (int idx : matchedIndices) {
        const CuratedRule &rule = m_rules.at(idx);
        if (rule.sensitive) {
            app.isSensitive = true;
            const QString reason = (useEs && !rule.sensitiveReasonEs.isEmpty())
                ? rule.sensitiveReasonEs
                : rule.sensitiveReason;
            if (!reason.isEmpty()) {
                app.sensitiveReason = reason;
            }
        }
        for (const CuratedEntry &entry : rule.entries) {
            const QString absPath = m_homeDir + QLatin1Char('/') + entry.relativePath;
            const QString note = (useEs && !entry.noteEs.isEmpty()) ? entry.noteEs : entry.note;
            addCandidateIfExists(absPath,
                                 entry.category,
                                 MatchConfidence::Curated,
                                 note,
                                 out,
                                 allowProtectedPaths,
                                 app.isSystemDangerous);
        }
    }
}

void AppPathResolver::resolveHeuristics(const DesktopAppInfo &app,
                                        QVector<AppDataPath> &out,
                                        bool allowProtectedPaths) const
{
    QJsonObject req;
    req.insert(QStringLiteral("home_dir"), m_homeDir);
    req.insert(QStringLiteral("appimage_root_dir"), m_appImageRootDir);
    req.insert(QStringLiteral("protected_paths"), setToJsonArray(m_protectedPaths));
    req.insert(QStringLiteral("allow_protected_paths"), allowProtectedPaths);
    req.insert(QStringLiteral("is_system_dangerous"), app.isSystemDangerous);
    req.insert(QStringLiteral("desktop_id"), app.desktopId);
    req.insert(QStringLiteral("binary_name"), app.binaryName);
    req.insert(QStringLiteral("startup_wm_class"), app.startupWMClass);
    req.insert(QStringLiteral("appimage_slug"), app.appImageSlug);
    req.insert(QStringLiteral("name"), app.name);

    const QJsonArray arr = NexoidRust::callJsonArray(&nexoid_resolver_heuristics_json, req);
    for (const QJsonValue &v : arr) {
        if (!v.isObject()) {
            continue;
        }
        const QJsonObject o = v.toObject();
        AppDataPath item;
        item.path = o.value(QStringLiteral("path")).toString();
        item.category = categoryFromKey(o.value(QStringLiteral("category")).toString());
        item.confidence = confidenceFromKey(o.value(QStringLiteral("confidence")).toString());
        item.isDirectory = o.value(QStringLiteral("is_directory")).toBool(false);
        item.isSymlink = o.value(QStringLiteral("is_symlink")).toBool(false);
        item.defaultSelected = o.value(QStringLiteral("default_selected")).toBool(false);
        item.note = o.value(QStringLiteral("note")).toString();
        item.contentSummary = o.value(QStringLiteral("content_summary")).toString();
        out.append(std::move(item));
    }
}

void AppPathResolver::deduplicatePaths(QVector<AppDataPath> &paths)
{
    QJsonArray inArr;
    for (const AppDataPath &p : paths) {
        QJsonObject o;
        o.insert(QStringLiteral("path"), p.path);
        o.insert(QStringLiteral("category"), categoryToKey(p.category));
        o.insert(QStringLiteral("confidence"), confidenceToKey(p.confidence));
        o.insert(QStringLiteral("is_directory"), p.isDirectory);
        o.insert(QStringLiteral("is_symlink"), p.isSymlink);
        o.insert(QStringLiteral("default_selected"), p.defaultSelected);
        o.insert(QStringLiteral("note"), p.note);
        o.insert(QStringLiteral("content_summary"), p.contentSummary);
        inArr.append(o);
    }
    QJsonObject req;
    req.insert(QStringLiteral("paths"), inArr);
    const QJsonArray outArr = NexoidRust::callJsonArray(&nexoid_resolver_dedup_json, req);

    QVector<AppDataPath> unique;
    unique.reserve(outArr.size());
    for (const QJsonValue &v : outArr) {
        if (!v.isObject()) {
            continue;
        }
        const QJsonObject o = v.toObject();
        AppDataPath item;
        item.path = o.value(QStringLiteral("path")).toString();
        item.category = categoryFromKey(o.value(QStringLiteral("category")).toString());
        item.confidence = confidenceFromKey(o.value(QStringLiteral("confidence")).toString());
        item.isDirectory = o.value(QStringLiteral("is_directory")).toBool(false);
        item.isSymlink = o.value(QStringLiteral("is_symlink")).toBool(false);
        item.defaultSelected = o.value(QStringLiteral("default_selected")).toBool(false);
        item.note = o.value(QStringLiteral("note")).toString();
        item.contentSummary = o.value(QStringLiteral("content_summary")).toString();
        unique.append(std::move(item));
    }
    paths = std::move(unique);
}

void AppPathResolver::resolve(DesktopAppInfo &app, bool allowProtectedPaths) const
{
    QVector<AppDataPath> found;
    if (app.origin == AppOrigin::Flatpak) {
        const QString idLow = app.desktopId.toLower();
        const QString fpLow = app.flatpakId.toLower();
        const bool replacedByCurated =
            (!fpLow.isEmpty() && m_replaceFlatpakByFlatpakId.contains(fpLow))
            || (!idLow.isEmpty() && m_replaceFlatpakByDesktopId.contains(idLow));
        resolveCurated(app, found, allowProtectedPaths);
        if (!replacedByCurated) {
            LiveStorageAnalyzer::analyzeFlatpakLive(app, m_homeDir, found);
        }
    } else if (app.origin == AppOrigin::AppImage) {
        LiveStorageAnalyzer::analyzeAppImageLive(app, found);
        resolveCurated(app, found, allowProtectedPaths);
        resolveHeuristics(app, found, allowProtectedPaths);
    } else if (app.origin == AppOrigin::Hosted) {
        HostedAppEngine::resolvePaths(app, m_homeDir, found);
    } else {
        resolveCurated(app, found, allowProtectedPaths);
        resolveHeuristics(app, found, allowProtectedPaths);
    }
    LiveStorageAnalyzer::enrichResolvedPaths(app, found);
    if (app.isSystemDangerous) {
        for (AppDataPath &p : found) {
            p.defaultSelected = false;
        }
    }
    deduplicatePaths(found);
    app.paths = std::move(found);
    app.totalSizeBytes = 0;
    app.sizesComputed = false;
}

void AppPathResolver::resolveAll(QVector<DesktopAppInfo> &apps, bool allowProtectedPaths) const
{
    // Batch all apps that need heuristic matching into a single Rust XDG directory snapshot.
    QVector<int> batchIndices;
    QJsonArray batchApps;
    for (int i = 0; i < apps.size(); ++i) {
        const DesktopAppInfo &app = apps.at(i);
        if (app.origin == AppOrigin::Flatpak || app.origin == AppOrigin::Hosted) {
            continue;
        }
        batchIndices.append(i);
        QJsonObject a;
        a.insert(QStringLiteral("is_system_dangerous"), app.isSystemDangerous);
        a.insert(QStringLiteral("desktop_id"), app.desktopId);
        a.insert(QStringLiteral("binary_name"), app.binaryName);
        a.insert(QStringLiteral("startup_wm_class"), app.startupWMClass);
        a.insert(QStringLiteral("appimage_slug"), app.appImageSlug);
        a.insert(QStringLiteral("name"), app.name);
        batchApps.append(a);
    }

    QHash<int, QVector<AppDataPath>> batchedHeuristics;
    if (!batchIndices.isEmpty()) {
        QJsonObject req;
        req.insert(QStringLiteral("home_dir"), m_homeDir);
        req.insert(QStringLiteral("appimage_root_dir"), m_appImageRootDir);
        req.insert(QStringLiteral("protected_paths"), setToJsonArray(m_protectedPaths));
        req.insert(QStringLiteral("allow_protected_paths"), allowProtectedPaths);
        req.insert(QStringLiteral("apps"), batchApps);

        const QJsonArray outer = NexoidRust::callJsonArray(&nexoid_resolver_heuristics_batch_json, req);
        for (int b = 0; b < batchIndices.size() && b < outer.size(); ++b) {
            QVector<AppDataPath> list;
            for (const QJsonValue &v : outer.at(b).toArray()) {
                if (!v.isObject()) {
                    continue;
                }
                const QJsonObject o = v.toObject();
                AppDataPath item;
                item.path = o.value(QStringLiteral("path")).toString();
                item.category = categoryFromKey(o.value(QStringLiteral("category")).toString());
                item.confidence = confidenceFromKey(o.value(QStringLiteral("confidence")).toString());
                item.isDirectory = o.value(QStringLiteral("is_directory")).toBool(false);
                item.isSymlink = o.value(QStringLiteral("is_symlink")).toBool(false);
                item.defaultSelected = o.value(QStringLiteral("default_selected")).toBool(false);
                item.note = o.value(QStringLiteral("note")).toString();
                item.contentSummary = o.value(QStringLiteral("content_summary")).toString();
                list.append(std::move(item));
            }
            batchedHeuristics.insert(batchIndices.at(b), std::move(list));
        }
    }

    for (int i = 0; i < apps.size(); ++i) {
        DesktopAppInfo &app = apps[i];
        if (!batchedHeuristics.contains(i)) {
            resolve(app, allowProtectedPaths);
            continue;
        }
        QVector<AppDataPath> found;
        if (app.origin == AppOrigin::AppImage) {
            LiveStorageAnalyzer::analyzeAppImageLive(app, found);
        }
        resolveCurated(app, found, allowProtectedPaths);
        found.append(batchedHeuristics.take(i));
        LiveStorageAnalyzer::enrichResolvedPaths(app, found);
        if (app.isSystemDangerous) {
            for (AppDataPath &p : found) {
                p.defaultSelected = false;
            }
        }
        deduplicatePaths(found);
        app.paths = std::move(found);
        app.totalSizeBytes = 0;
        app.sizesComputed = false;
    }
}

qint64 AppPathResolver::computePathSize(const QString &path,
                                        int *itemCount,
                                        const std::atomic_bool *cancelFlag)
{
    static_assert(sizeof(std::atomic_bool) == sizeof(std::uint8_t)
                  && alignof(std::atomic_bool) == alignof(std::uint8_t)
                  && std::atomic_bool::is_always_lock_free);

    if (itemCount) {
        *itemCount = 0;
    }
    const QByteArray rootUtf8 = QFile::encodeName(path);
    if (rootUtf8.isEmpty()) {
        return 0;
    }
    std::int32_t outCount = 0;
    const auto *rawCancel = cancelFlag
        ? reinterpret_cast<const std::uint8_t *>(cancelFlag)
        : nullptr;
    const std::int64_t bytes = nexoid_compute_path_size(
        rootUtf8.constData(),
        itemCount ? &outCount : nullptr,
        rawCancel);
    if (itemCount) {
        *itemCount = static_cast<int>(outCount);
    }
    return static_cast<qint64>(bytes);
}
