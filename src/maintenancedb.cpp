#include "maintenancedb.h"

#include "rustbridge.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>

namespace
{
constexpr int kMaxChangeLogEntries = 250;
constexpr int kMaxRecentRuns = 50;
constexpr int kMaxExcludedItemsPerRule = 100;

void appendUniqueExcludedItems(QStringList &target, const QStringList &incoming)
{
    for (const QString &raw : incoming) {
        const QString item = MaintenanceDatabase::cleanDisplayLine(raw);
        if (item.isEmpty()) {
            continue;
        }
        if (!target.contains(item)) {
            target.append(item);
            if (target.size() >= kMaxExcludedItemsPerRule) {
                break;
            }
        }
    }
}

QString nowIso()
{
    return QDateTime::currentDateTime().toString(Qt::ISODate);
}

MaintenanceExclusion exclusionFromJson(const QJsonObject &obj)
{
    MaintenanceExclusion e;
    e.id = obj.value(QStringLiteral("id")).toString();
    e.scope = MaintenanceDatabase::scopeFromKey(obj.value(QStringLiteral("scope")).toString());
    e.matchType = MaintenanceDatabase::matchTypeFromKey(obj.value(QStringLiteral("matchType")).toString());
    e.pattern = obj.value(QStringLiteral("pattern")).toString();
    e.label = obj.value(QStringLiteral("label")).toString();
    e.labelEs = obj.value(QStringLiteral("labelEs")).toString();
    e.reason = obj.value(QStringLiteral("reason")).toString();
    e.reasonEs = obj.value(QStringLiteral("reasonEs")).toString();
    e.sectionHint = obj.value(QStringLiteral("sectionHint")).toString();
    e.sampleLine = obj.value(QStringLiteral("sampleLine")).toString();
    const QJsonArray itemsArr = obj.value(QStringLiteral("excludedItems")).toArray();
    for (const QJsonValue &iv : itemsArr) {
        const QString s = iv.toString();
        if (!s.isEmpty()) {
            e.excludedItems.append(s);
        }
    }
    e.builtIn = obj.value(QStringLiteral("builtIn")).toBool(false);
    e.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
    e.createdAtIso = obj.value(QStringLiteral("createdAt")).toString();
    e.lastMatchedAtIso = obj.value(QStringLiteral("lastMatchedAt")).toString();
    e.matchCount = obj.value(QStringLiteral("matchCount")).toInt(0);
    e.hostOrigin = obj.value(QStringLiteral("hostOrigin")).toString();
    return e;
}

QJsonObject exclusionToJson(const MaintenanceExclusion &e)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), e.id);
    obj.insert(QStringLiteral("scope"), MaintenanceDatabase::scopeToKey(e.scope));
    obj.insert(QStringLiteral("matchType"), MaintenanceDatabase::matchTypeToKey(e.matchType));
    obj.insert(QStringLiteral("pattern"), e.pattern);
    obj.insert(QStringLiteral("label"), e.label);
    obj.insert(QStringLiteral("labelEs"), e.labelEs);
    obj.insert(QStringLiteral("reason"), e.reason);
    obj.insert(QStringLiteral("reasonEs"), e.reasonEs);
    obj.insert(QStringLiteral("sectionHint"), e.sectionHint);
    obj.insert(QStringLiteral("sampleLine"), e.sampleLine);
    QJsonArray itemsArr;
    for (const QString &it : e.excludedItems) {
        itemsArr.append(it);
    }
    obj.insert(QStringLiteral("excludedItems"), itemsArr);
    obj.insert(QStringLiteral("builtIn"), e.builtIn);
    obj.insert(QStringLiteral("enabled"), e.enabled);
    obj.insert(QStringLiteral("createdAt"), e.createdAtIso);
    obj.insert(QStringLiteral("lastMatchedAt"), e.lastMatchedAtIso);
    obj.insert(QStringLiteral("matchCount"), e.matchCount);
    obj.insert(QStringLiteral("hostOrigin"), e.hostOrigin);
    return obj;
}
} // namespace

bool MaintenanceExclusion::isPatternValid(QString *errorOut) const
{
    QJsonObject req;
    req.insert(QStringLiteral("match_type"), MaintenanceDatabase::matchTypeToKey(matchType));
    req.insert(QStringLiteral("pattern"), pattern);
    const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_maintdb_validate_pattern_json, req);
    if (resp.value(QStringLiteral("valid")).toBool(false)) {
        return true;
    }
    if (errorOut) {
        const QString err = resp.value(QStringLiteral("error")).toString();
        if (err == QLatin1String("EMPTY") || err.isEmpty()) {
            *errorOut = QCoreApplication::translate("MaintenanceDatabase", "Pattern cannot be empty.");
        } else {
            *errorOut = err;
        }
    }
    return false;
}

void MaintenanceExclusion::precompileRegex() const
{
    if (matchType != ExclusionMatchType::Regex) {
        return;
    }
    // Warm the thread-safe Rust O(n) regex cache.
    QJsonObject req;
    req.insert(QStringLiteral("match_type"), QStringLiteral("regex"));
    req.insert(QStringLiteral("pattern"), pattern);
    (void)NexoidRust::callJsonObject(&nexoid_maintdb_validate_pattern_json, req);
}

bool MaintenanceExclusion::matches(const QString &text, ExclusionScope queryScope) const
{
    if (!enabled || (scope != ExclusionScope::Any && scope != queryScope)) {
        return false;
    }
    if (pattern.trimmed().isEmpty() || text.isEmpty()) {
        return false;
    }
    QJsonObject req;
    req.insert(QStringLiteral("scope"), MaintenanceDatabase::scopeToKey(scope));
    req.insert(QStringLiteral("match_type"), MaintenanceDatabase::matchTypeToKey(matchType));
    req.insert(QStringLiteral("pattern"), pattern);
    req.insert(QStringLiteral("enabled"), enabled);
    req.insert(QStringLiteral("text"), text);
    req.insert(QStringLiteral("query_scope"), MaintenanceDatabase::scopeToKey(queryScope));
    const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_maintdb_matches_json, req);
    return resp.value(QStringLiteral("matched")).toBool(false);
}

QString MaintenanceExclusion::displayLabel(bool spanish) const
{
    if (spanish && !labelEs.trimmed().isEmpty()) {
        return labelEs;
    }
    return label.trimmed().isEmpty() ? pattern : label;
}

QString MaintenanceExclusion::displayReason(bool spanish) const
{
    if (spanish && !reasonEs.trimmed().isEmpty()) {
        return reasonEs;
    }
    return reason;
}

MaintenanceDatabase::MaintenanceDatabase()
    : m_exclusions(builtInDefaults())
{
}

QString MaintenanceDatabase::defaultStoragePath()
{
    const QString dataBase = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (dataBase.isEmpty()) {
        return {};
    }
    return dataBase + QStringLiteral("/nexoid/maintenance-db.json");
}

QString MaintenanceDatabase::currentHostName()
{
    const QString host = QHostInfo::localHostName().trimmed();
    return host.isEmpty() ? QStringLiteral("localhost") : host;
}

QString MaintenanceDatabase::scopeToKey(ExclusionScope scope)
{
    switch (scope) {
    case ExclusionScope::Log:
        return QStringLiteral("log");
    case ExclusionScope::Xbps:
        return QStringLiteral("xbps");
    case ExclusionScope::Check:
        return QStringLiteral("check");
    case ExclusionScope::Any:
        return QStringLiteral("any");
    }
    return QStringLiteral("log");
}

ExclusionScope MaintenanceDatabase::scopeFromKey(const QString &key)
{
    const QString low = key.trimmed().toLower();
    if (low == QLatin1String("xbps")) {
        return ExclusionScope::Xbps;
    }
    if (low == QLatin1String("check")) {
        return ExclusionScope::Check;
    }
    if (low == QLatin1String("any")) {
        return ExclusionScope::Any;
    }
    return ExclusionScope::Log;
}

QString MaintenanceDatabase::matchTypeToKey(ExclusionMatchType matchType)
{
    switch (matchType) {
    case ExclusionMatchType::Contains:
        return QStringLiteral("contains");
    case ExclusionMatchType::Exact:
        return QStringLiteral("exact");
    case ExclusionMatchType::Regex:
        return QStringLiteral("regex");
    }
    return QStringLiteral("contains");
}

ExclusionMatchType MaintenanceDatabase::matchTypeFromKey(const QString &key)
{
    const QString low = key.trimmed().toLower();
    if (low == QLatin1String("exact")) {
        return ExclusionMatchType::Exact;
    }
    if (low == QLatin1String("regex")) {
        return ExclusionMatchType::Regex;
    }
    return ExclusionMatchType::Contains;
}

QString MaintenanceDatabase::cleanDisplayLine(const QString &line)
{
    QJsonObject req;
    req.insert(QStringLiteral("text"), line);
    return NexoidRust::callJsonObject(&nexoid_maintdb_clean_display_json, req)
        .value(QStringLiteral("result"))
        .toString();
}

QString MaintenanceDatabase::normalizeLogLine(const QString &line)
{
    QJsonObject req;
    req.insert(QStringLiteral("text"), line);
    return NexoidRust::callJsonObject(&nexoid_maintdb_normalize_log_json, req)
        .value(QStringLiteral("result"))
        .toString();
}

QString MaintenanceDatabase::suggestPatternFromResult(ExclusionScope scope, const QString &rawText)
{
    QJsonObject req;
    req.insert(QStringLiteral("scope"), scopeToKey(scope));
    req.insert(QStringLiteral("raw_text"), rawText);
    return NexoidRust::callJsonObject(&nexoid_maintdb_suggest_pattern_json, req)
        .value(QStringLiteral("result"))
        .toString();
}

QString MaintenanceDatabase::buildMergedRegexPattern(ExclusionScope scope, const QStringList &rawItems)
{
    QJsonArray arr;
    for (const QString &it : rawItems) {
        arr.append(it);
    }
    QJsonObject req;
    req.insert(QStringLiteral("scope"), scopeToKey(scope));
    req.insert(QStringLiteral("raw_items"), arr);
    return NexoidRust::callJsonObject(&nexoid_maintdb_build_merged_regex_json, req)
        .value(QStringLiteral("result"))
        .toString();
}

QStringList MaintenanceDatabase::splitRegexBranches(const QString &pattern)
{
    QJsonObject req;
    req.insert(QStringLiteral("text"), pattern);
    const QJsonArray arr = NexoidRust::callJsonObject(&nexoid_maintdb_split_branches_json, req)
                               .value(QStringLiteral("branches"))
                               .toArray();
    QStringList out;
    out.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        out.append(v.toString());
    }
    return out;
}

QVector<MaintenanceExclusion> MaintenanceDatabase::builtInDefaults()
{
    const QJsonArray arr = NexoidRust::callJsonArray(&nexoid_maintdb_defaults_json, QJsonObject{});
    QVector<MaintenanceExclusion> out;
    out.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        if (v.isObject()) {
            out.append(exclusionFromJson(v.toObject()));
        }
    }
    return out;
}

bool MaintenanceDatabase::load(const QString &filePath)
{
    m_exclusions = builtInDefaults();
    m_changeLog.clear();
    m_recentRuns.clear();
    m_hostProfile = MaintenanceHostProfile();

    if (filePath.isEmpty()) {
        return false;
    }

    QJsonObject req;
    req.insert(QStringLiteral("path"), filePath);
    const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_maintdb_load_file_json, req);
    if (!resp.value(QStringLiteral("ok")).toBool(false)) {
        return false;
    }
    const QJsonObject dbObj = resp.value(QStringLiteral("db")).toObject();

    const QJsonObject hp = dbObj.value(QStringLiteral("hostProfile")).toObject();
    m_hostProfile.hostname = hp.value(QStringLiteral("hostname")).toString();
    m_hostProfile.kernel = hp.value(QStringLiteral("kernel")).toString();
    m_hostProfile.rootFs = hp.value(QStringLiteral("rootFs")).toString();
    m_hostProfile.hasBattery = hp.value(QStringLiteral("hasBattery")).toBool(false);
    m_hostProfile.hasFlatpak = hp.value(QStringLiteral("hasFlatpak")).toBool(false);
    m_hostProfile.updatedAtIso = hp.value(QStringLiteral("updatedAt")).toString();
    for (const QJsonValue &v : hp.value(QStringLiteral("gpus")).toArray()) {
        const QString g = v.toString().trimmed();
        if (!g.isEmpty()) {
            m_hostProfile.gpus.append(g);
        }
    }

    m_exclusions.clear();
    for (const QJsonValue &v : dbObj.value(QStringLiteral("exclusions")).toArray()) {
        if (v.isObject()) {
            m_exclusions.append(exclusionFromJson(v.toObject()));
        }
    }

    for (const QJsonValue &v : dbObj.value(QStringLiteral("changeLog")).toArray()) {
        if (!v.isObject()) {
            continue;
        }
        const QJsonObject obj = v.toObject();
        MaintenanceChangeRecord rec;
        rec.timestampIso = obj.value(QStringLiteral("timestamp")).toString();
        rec.action = obj.value(QStringLiteral("action")).toString();
        rec.exclusionId = obj.value(QStringLiteral("exclusionId")).toString();
        rec.summary = obj.value(QStringLiteral("summary")).toString();
        rec.host = obj.value(QStringLiteral("host")).toString();
        m_changeLog.append(rec);
    }

    for (const QJsonValue &v : dbObj.value(QStringLiteral("recentRuns")).toArray()) {
        if (!v.isObject()) {
            continue;
        }
        const QJsonObject obj = v.toObject();
        MaintenanceRunRecord rec;
        rec.timestampIso = obj.value(QStringLiteral("timestamp")).toString();
        rec.mode = obj.value(QStringLiteral("mode")).toString();
        rec.status = obj.value(QStringLiteral("status")).toString();
        rec.okCount = obj.value(QStringLiteral("okCount")).toInt(0);
        rec.warnCount = obj.value(QStringLiteral("warnCount")).toInt(0);
        rec.critCount = obj.value(QStringLiteral("critCount")).toInt(0);
        rec.excludedCount = obj.value(QStringLiteral("excludedCount")).toInt(0);
        rec.freedBytes = static_cast<qint64>(obj.value(QStringLiteral("freedBytes")).toDouble(0.0));
        m_recentRuns.append(rec);
    }

    return true;
}

bool MaintenanceDatabase::save(const QString &filePath) const
{
    if (filePath.isEmpty()) {
        return false;
    }

    const QFileInfo fi(filePath);
    if (!QDir().mkpath(fi.absolutePath())) {
        return false;
    }

    QJsonObject hp;
    hp.insert(QStringLiteral("hostname"), m_hostProfile.hostname);
    hp.insert(QStringLiteral("kernel"), m_hostProfile.kernel);
    hp.insert(QStringLiteral("rootFs"), m_hostProfile.rootFs);
    hp.insert(QStringLiteral("hasBattery"), m_hostProfile.hasBattery);
    hp.insert(QStringLiteral("hasFlatpak"), m_hostProfile.hasFlatpak);
    hp.insert(QStringLiteral("updatedAt"), m_hostProfile.updatedAtIso);
    QJsonArray gpus;
    for (const QString &g : m_hostProfile.gpus) {
        gpus.append(g);
    }
    hp.insert(QStringLiteral("gpus"), gpus);

    QJsonArray exclArr;
    for (const MaintenanceExclusion &e : m_exclusions) {
        exclArr.append(exclusionToJson(e));
    }

    QJsonArray changeArr;
    for (const MaintenanceChangeRecord &c : m_changeLog) {
        QJsonObject obj;
        obj.insert(QStringLiteral("timestamp"), c.timestampIso);
        obj.insert(QStringLiteral("action"), c.action);
        obj.insert(QStringLiteral("exclusionId"), c.exclusionId);
        obj.insert(QStringLiteral("summary"), c.summary);
        obj.insert(QStringLiteral("host"), c.host);
        changeArr.append(obj);
    }

    QJsonArray runsArr;
    for (const MaintenanceRunRecord &r : m_recentRuns) {
        QJsonObject obj;
        obj.insert(QStringLiteral("timestamp"), r.timestampIso);
        obj.insert(QStringLiteral("mode"), r.mode);
        obj.insert(QStringLiteral("status"), r.status);
        obj.insert(QStringLiteral("okCount"), r.okCount);
        obj.insert(QStringLiteral("warnCount"), r.warnCount);
        obj.insert(QStringLiteral("critCount"), r.critCount);
        obj.insert(QStringLiteral("excludedCount"), r.excludedCount);
        obj.insert(QStringLiteral("freedBytes"), static_cast<qint64>(r.freedBytes));
        runsArr.append(obj);
    }

    QJsonObject dbObj;
    dbObj.insert(QStringLiteral("schemaVersion"), 1);
    dbObj.insert(QStringLiteral("hostProfile"), hp);
    dbObj.insert(QStringLiteral("exclusions"), exclArr);
    dbObj.insert(QStringLiteral("changeLog"), changeArr);
    dbObj.insert(QStringLiteral("recentRuns"), runsArr);

    QJsonObject req;
    req.insert(QStringLiteral("db"), dbObj);
    const QJsonObject resp = NexoidRust::callJsonObject(&nexoid_maintdb_serialize_json, req);
    if (!resp.value(QStringLiteral("ok")).toBool(false)) {
        return false;
    }

    const QByteArray payload = resp.value(QStringLiteral("json")).toString().toUtf8();
    QSaveFile out(filePath);
    if (!out.open(QIODevice::WriteOnly)) {
        return false;
    }
    if (out.write(payload) != payload.size()) {
        out.cancelWriting();
        return false;
    }
    return out.commit();
}

MaintenanceBackupInfo MaintenanceDatabase::inspectBackup(const QString &backupPath)
{
    QJsonObject req;
    req.insert(QStringLiteral("path"), backupPath);
    const QJsonObject obj = NexoidRust::callJsonObject(&nexoid_maintdb_inspect_backup_json, req);
    MaintenanceBackupInfo info;
    info.valid = obj.value(QStringLiteral("valid")).toBool(false);
    info.error = obj.value(QStringLiteral("error")).toString();
    info.schemaVersion = obj.value(QStringLiteral("schemaVersion")).toInt(0);
    info.builtInCount = obj.value(QStringLiteral("builtInCount")).toInt(0);
    info.manualCount = obj.value(QStringLiteral("manualCount")).toInt(0);
    info.disabledBuiltInCount = obj.value(QStringLiteral("disabledBuiltInCount")).toInt(0);
    info.invalidPatternCount = obj.value(QStringLiteral("invalidPatternCount")).toInt(0);
    info.hostOrigin = obj.value(QStringLiteral("hostOrigin")).toString();
    return info;
}

bool MaintenanceDatabase::exportBackup(const QString &backupPath, QString *errorOut) const
{
    if (backupPath.trimmed().isEmpty()) {
        if (errorOut) {
            *errorOut = QStringLiteral("Backup file path is empty.");
        }
        return false;
    }
    if (!save(backupPath)) {
        if (errorOut) {
            *errorOut = QStringLiteral("Could not write backup file to %1.").arg(backupPath);
        }
        return false;
    }
    return true;
}

bool MaintenanceDatabase::importBackup(const QString &backupPath,
                                       bool replaceExisting,
                                       const QString &filePath,
                                       int *importedManualOut,
                                       int *skippedDuplicatesOut,
                                       QString *errorOut)
{
    if (importedManualOut) *importedManualOut = 0;
    if (skippedDuplicatesOut) *skippedDuplicatesOut = 0;

    const MaintenanceBackupInfo check = inspectBackup(backupPath);
    if (!check.valid) {
        if (errorOut) {
            *errorOut = check.error;
        }
        return false;
    }

    MaintenanceDatabase parsed;
    if (!parsed.load(backupPath)) {
        if (errorOut) {
            *errorOut = QStringLiteral("Could not read backup file.");
        }
        return false;
    }

    int importedManual = 0;
    int skippedDup = 0;

    if (replaceExisting) {
        QVector<MaintenanceExclusion> next = builtInDefaults();
        QHash<QString, int> builtInIdx;
        for (int i = 0; i < next.size(); ++i) {
            builtInIdx.insert(next[i].id, i);
        }

        QVector<MaintenanceExclusion> validManuals;
        for (const MaintenanceExclusion &e : parsed.m_exclusions) {
            if (e.builtIn) {
                if (builtInIdx.contains(e.id)) {
                    MaintenanceExclusion &dst = next[builtInIdx.value(e.id)];
                    dst.enabled = e.enabled;
                    dst.matchCount = e.matchCount;
                    dst.lastMatchedAtIso = e.lastMatchedAtIso;
                    dst.sampleLine = e.sampleLine;
                    dst.excludedItems = e.excludedItems;
                }
                continue;
            }
            if (!e.isPatternValid()) {
                continue;
            }
            validManuals.append(e);
            ++importedManual;
        }

        m_exclusions = next;
        m_exclusions.append(validManuals);
    } else {
        for (const MaintenanceExclusion &e : parsed.m_exclusions) {
            if (e.builtIn || !e.isPatternValid()) {
                continue;
            }
            if (findDuplicate(e.scope, e.matchType, e.pattern) != nullptr) {
                ++skippedDup;
                continue;
            }
            MaintenanceExclusion copy = e;
            if (copy.id.trimmed().isEmpty() || findById(copy.id) != nullptr) {
                copy.id = QStringLiteral("user:") + QUuid::createUuid().toString(QUuid::WithoutBraces);
            }
            if (copy.createdAtIso.isEmpty()) {
                copy.createdAtIso = nowIso();
            }
            m_exclusions.append(copy);
            ++importedManual;
        }
    }

    const QString fileName = QFileInfo(backupPath).fileName();
    appendChange(QStringLiteral("restored_backup"),
                 QString(),
                 replaceExisting
                     ? QStringLiteral("Restored exclusions backup '%1' (%2 manual rule(s))")
                           .arg(fileName)
                           .arg(importedManual)
                     : QStringLiteral("Merged exclusions backup '%1' (+%2 manual rule(s), %3 duplicate(s) skipped)")
                           .arg(fileName)
                           .arg(importedManual)
                           .arg(skippedDup));

    if (!filePath.isEmpty() && !save(filePath)) {
        if (errorOut) {
            *errorOut = QStringLiteral("Backup was parsed, but saving to %1 failed.").arg(filePath);
        }
        return false;
    }

    if (importedManualOut) *importedManualOut = importedManual;
    if (skippedDuplicatesOut) *skippedDuplicatesOut = skippedDup;
    return true;
}

const MaintenanceExclusion *MaintenanceDatabase::findById(const QString &id) const
{
    for (const MaintenanceExclusion &e : m_exclusions) {
        if (e.id == id) {
            return &e;
        }
    }
    return nullptr;
}

const MaintenanceExclusion *MaintenanceDatabase::findDuplicate(ExclusionScope scope,
                                                               ExclusionMatchType matchType,
                                                               const QString &pattern,
                                                               const QString &ignoreId) const
{
    const QString clean = pattern.trimmed();
    for (const MaintenanceExclusion &e : m_exclusions) {
        if (!ignoreId.isEmpty() && e.id == ignoreId) {
            continue;
        }
        if (e.scope == scope
            && e.matchType == matchType
            && e.pattern.trimmed().compare(clean, Qt::CaseInsensitive) == 0) {
            return &e;
        }
    }
    return nullptr;
}

const MaintenanceExclusion *MaintenanceDatabase::findMatchingExclusion(ExclusionScope scope,
                                                                       const QString &text) const
{
    for (int pass = 0; pass < 2; ++pass) {
        const bool wantBuiltIn = (pass == 1);
        for (const MaintenanceExclusion &e : m_exclusions) {
            if (e.builtIn != wantBuiltIn || !e.enabled) {
                continue;
            }
            if (e.matches(text, scope)) {
                return &e;
            }
        }
    }
    return nullptr;
}

int MaintenanceDatabase::enabledCount() const
{
    int n = 0;
    for (const MaintenanceExclusion &e : m_exclusions) {
        if (e.enabled) {
            ++n;
        }
    }
    return n;
}

int MaintenanceDatabase::manualCount() const
{
    int n = 0;
    for (const MaintenanceExclusion &e : m_exclusions) {
        if (!e.builtIn) {
            ++n;
        }
    }
    return n;
}

int MaintenanceDatabase::builtInCount() const
{
    int n = 0;
    for (const MaintenanceExclusion &e : m_exclusions) {
        if (e.builtIn) {
            ++n;
        }
    }
    return n;
}

void MaintenanceDatabase::appendChange(const QString &action,
                                       const QString &exclusionId,
                                       const QString &summary)
{
    MaintenanceChangeRecord rec;
    rec.timestampIso = nowIso();
    rec.action = action;
    rec.exclusionId = exclusionId;
    rec.summary = summary;
    rec.host = currentHostName();
    m_changeLog.prepend(rec);
    while (m_changeLog.size() > kMaxChangeLogEntries) {
        m_changeLog.removeLast();
    }
}

QString MaintenanceDatabase::addManualExclusion(const MaintenanceExclusion &item,
                                                const QString &filePath,
                                                QString *errorOut)
{
    MaintenanceExclusion entry = item;
    entry.pattern = entry.pattern.trimmed();
    entry.label = entry.label.trimmed();
    entry.reason = entry.reason.trimmed();
    entry.sectionHint = entry.sectionHint.trimmed();
    entry.sampleLine = cleanDisplayLine(entry.sampleLine);
    QStringList cleanItems;
    appendUniqueExcludedItems(cleanItems, entry.excludedItems);
    if (cleanItems.isEmpty() && !entry.sampleLine.isEmpty()) {
        cleanItems.append(entry.sampleLine);
    }
    entry.excludedItems = cleanItems;
    if (entry.sampleLine.isEmpty() && !entry.excludedItems.isEmpty()) {
        entry.sampleLine = entry.excludedItems.first();
    }
    entry.builtIn = false;

    if (!entry.isPatternValid(errorOut)) {
        return {};
    }

    if (const MaintenanceExclusion *dup = findDuplicate(entry.scope, entry.matchType, entry.pattern)) {
        if (errorOut) {
            *errorOut = QStringLiteral("An identical exclusion already exists (%1).").arg(dup->displayLabel(false));
        }
        return {};
    }

    if (entry.label.isEmpty()) {
        entry.label = entry.pattern.left(80);
    }
    entry.id = QStringLiteral("user:") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    entry.createdAtIso = nowIso();
    entry.hostOrigin = currentHostName();

    m_exclusions.prepend(entry);
    appendChange(QStringLiteral("added"),
                 entry.id,
                 QStringLiteral("[%1] %2 — %3").arg(scopeToKey(entry.scope), entry.label, entry.pattern));
    if (!filePath.isEmpty() && !save(filePath)) {
        m_exclusions.removeFirst();
        if (!m_changeLog.isEmpty() && m_changeLog.first().exclusionId == entry.id) {
            m_changeLog.removeFirst();
        }
        if (errorOut) {
            *errorOut = QStringLiteral("Could not save maintenance database to %1.").arg(filePath);
        }
        return {};
    }
    return entry.id;
}

void MaintenanceDatabase::detachAndPrecompile()
{
    m_exclusions.detach();
    for (MaintenanceExclusion &e : m_exclusions) {
        e.precompileRegex();
    }
}

bool MaintenanceDatabase::updateExclusion(const MaintenanceExclusion &updated,
                                          const QString &filePath,
                                          QString *errorOut)
{
    for (MaintenanceExclusion &e : m_exclusions) {
        if (e.id != updated.id) {
            continue;
        }
        if (e.builtIn) {
            e.enabled = updated.enabled;
            appendChange(e.enabled ? QStringLiteral("enabled") : QStringLiteral("disabled"),
                         e.id,
                         e.label);
            return filePath.isEmpty() ? true : save(filePath);
        }

        MaintenanceExclusion candidate = updated;
        candidate.pattern = candidate.pattern.trimmed();
        candidate.label = candidate.label.trimmed();
        candidate.reason = candidate.reason.trimmed();
        if (!candidate.isPatternValid(errorOut)) {
            return false;
        }
        if (const MaintenanceExclusion *dup =
                findDuplicate(candidate.scope, candidate.matchType, candidate.pattern, e.id)) {
            if (errorOut) {
                *errorOut = QStringLiteral("An identical exclusion already exists (%1).").arg(dup->displayLabel(false));
            }
            return false;
        }
        if (candidate.label.isEmpty()) {
            candidate.label = candidate.pattern.left(80);
        }

        e.scope = candidate.scope;
        e.matchType = candidate.matchType;
        e.pattern = candidate.pattern;
        e.label = candidate.label;
        e.reason = candidate.reason;
        e.enabled = candidate.enabled;
        if (!candidate.sectionHint.trimmed().isEmpty()) {
            e.sectionHint = candidate.sectionHint.trimmed();
        }
        if (!candidate.sampleLine.trimmed().isEmpty()) {
            e.sampleLine = candidate.sampleLine.trimmed();
        }
        if (!candidate.excludedItems.isEmpty()) {
            e.excludedItems.clear();
            appendUniqueExcludedItems(e.excludedItems, candidate.excludedItems);
        }
        appendChange(QStringLiteral("edited"),
                     e.id,
                     QStringLiteral("[%1] %2 — %3").arg(scopeToKey(e.scope), e.label, e.pattern));
        return filePath.isEmpty() ? true : save(filePath);
    }
    if (errorOut) {
        *errorOut = QStringLiteral("Exclusion not found.");
    }
    return false;
}

bool MaintenanceDatabase::setExclusionEnabled(const QString &id,
                                              bool enabled,
                                              const QString &filePath)
{
    for (MaintenanceExclusion &e : m_exclusions) {
        if (e.id == id) {
            if (e.enabled == enabled) {
                return true;
            }
            e.enabled = enabled;
            appendChange(enabled ? QStringLiteral("enabled") : QStringLiteral("disabled"),
                         e.id,
                         e.label);
            return filePath.isEmpty() ? true : save(filePath);
        }
    }
    return false;
}

bool MaintenanceDatabase::removeManualExclusion(const QString &id, const QString &filePath)
{
    for (int i = 0; i < m_exclusions.size(); ++i) {
        if (m_exclusions[i].id == id) {
            if (m_exclusions[i].builtIn) {
                return false;
            }
            const QString removedSummary =
                QStringLiteral("[%1] %2").arg(scopeToKey(m_exclusions[i].scope), m_exclusions[i].label);
            m_exclusions.removeAt(i);
            appendChange(QStringLiteral("removed"), id, removedSummary);
            return filePath.isEmpty() ? true : save(filePath);
        }
    }
    return false;
}

bool MaintenanceDatabase::resetBuiltInDefaults(bool clearManualExclusions, const QString &filePath)
{
    QVector<MaintenanceExclusion> preservedManual;
    if (!clearManualExclusions) {
        for (const MaintenanceExclusion &e : m_exclusions) {
            if (!e.builtIn) {
                preservedManual.append(e);
            }
        }
    }

    m_exclusions = preservedManual;
    m_exclusions.append(builtInDefaults());
    appendChange(QStringLiteral("reset_defaults"),
                 QString(),
                 clearManualExclusions
                     ? QStringLiteral("Reset built-in exclusions and cleared manual exclusions")
                     : QStringLiteral("Restored built-in exclusions to defaults"));
    return filePath.isEmpty() ? true : save(filePath);
}

bool MaintenanceDatabase::recordMatches(const QHash<QString, int> &hitsById,
                                        const QHash<QString, QString> &samplesById,
                                        const QString &filePath,
                                        const QHash<QString, QStringList> &itemsById)
{
    if (hitsById.isEmpty() && itemsById.isEmpty()) {
        return true;
    }
    const QString ts = nowIso();
    bool changed = false;
    for (MaintenanceExclusion &e : m_exclusions) {
        const int hits = hitsById.value(e.id, 0);
        const QStringList extraItems = itemsById.value(e.id);
        if (hits <= 0 && extraItems.isEmpty()) {
            continue;
        }
        if (hits > 0) {
            e.matchCount += hits;
            e.lastMatchedAtIso = ts;
        }
        if (!extraItems.isEmpty()) {
            appendUniqueExcludedItems(e.excludedItems, extraItems);
        }
        const QString sample = cleanDisplayLine(samplesById.value(e.id));
        if (!sample.isEmpty()) {
            e.sampleLine = sample;
            appendUniqueExcludedItems(e.excludedItems, {sample});
        } else if (e.sampleLine.isEmpty() && !e.excludedItems.isEmpty()) {
            e.sampleLine = e.excludedItems.first();
        }
        changed = true;
    }
    if (!changed) {
        return true;
    }
    return filePath.isEmpty() ? true : save(filePath);
}

bool MaintenanceDatabase::recordRun(const MaintenanceRunRecord &run,
                                    const MaintenanceHostProfile &profile,
                                    const QString &filePath)
{
    if (!profile.hostname.isEmpty() || !profile.kernel.isEmpty()) {
        m_hostProfile = profile;
        m_hostProfile.updatedAtIso = nowIso();
    }
    MaintenanceRunRecord rec = run;
    if (rec.timestampIso.isEmpty()) {
        rec.timestampIso = nowIso();
    }
    m_recentRuns.prepend(rec);
    while (m_recentRuns.size() > kMaxRecentRuns) {
        m_recentRuns.removeLast();
    }
    return filePath.isEmpty() ? true : save(filePath);
}
