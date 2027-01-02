#pragma once

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

enum class ExclusionScope {
    Log,
    Xbps,
    Check,
    Any,
};

enum class ExclusionMatchType {
    Contains,
    Exact,
    Regex,
};

struct MaintenanceExclusion {
    QString id;
    ExclusionScope scope = ExclusionScope::Log;
    ExclusionMatchType matchType = ExclusionMatchType::Contains;
    QString pattern;
    QString label;
    QString labelEs;
    QString reason;
    QString reasonEs;
    QString sectionHint;
    QString sampleLine;
    QStringList excludedItems;
    bool builtIn = false;
    bool enabled = true;
    QString createdAtIso;
    QString lastMatchedAtIso;
    int matchCount = 0;
    QString hostOrigin;

    bool isPatternValid(QString *errorOut = nullptr) const;
    bool matches(const QString &text, ExclusionScope queryScope) const;
    void precompileRegex() const;
    QString displayLabel(bool spanish) const;
    QString displayReason(bool spanish) const;
};

struct MaintenanceChangeRecord {
    QString timestampIso;
    QString action;
    QString exclusionId;
    QString summary;
    QString host;
};

struct MaintenanceHostProfile {
    QString hostname;
    QString kernel;
    QString rootFs;
    QStringList gpus;
    bool hasBattery = false;
    bool hasFlatpak = false;
    QString updatedAtIso;
};

struct MaintenanceRunRecord {
    QString timestampIso;
    QString mode;
    QString status;
    int okCount = 0;
    int warnCount = 0;
    int critCount = 0;
    int excludedCount = 0;
    qint64 freedBytes = 0;
};

struct MaintenanceBackupInfo {
    bool valid = false;
    QString error;
    int schemaVersion = 0;
    int builtInCount = 0;
    int manualCount = 0;
    int disabledBuiltInCount = 0;
    int invalidPatternCount = 0;
    QString hostOrigin;
};

class MaintenanceDatabase
{
public:
    MaintenanceDatabase();

    static QString defaultStoragePath();
    static QVector<MaintenanceExclusion> builtInDefaults();

    static QString scopeToKey(ExclusionScope scope);
    static ExclusionScope scopeFromKey(const QString &key);
    static QString matchTypeToKey(ExclusionMatchType matchType);
    static ExclusionMatchType matchTypeFromKey(const QString &key);

    static QString cleanDisplayLine(const QString &line);
    static QString normalizeLogLine(const QString &line);
    static QString suggestPatternFromResult(ExclusionScope scope, const QString &rawText);
    static QString buildMergedRegexPattern(ExclusionScope scope, const QStringList &rawItems);
    static QStringList splitRegexBranches(const QString &pattern);
    static QString currentHostName();

    bool load(const QString &filePath = defaultStoragePath());
    bool save(const QString &filePath = defaultStoragePath()) const;
    void detachAndPrecompile();

    static MaintenanceBackupInfo inspectBackup(const QString &backupPath);
    bool exportBackup(const QString &backupPath, QString *errorOut = nullptr) const;
    bool importBackup(const QString &backupPath,
                      bool replaceExisting,
                      const QString &filePath = defaultStoragePath(),
                      int *importedManualOut = nullptr,
                      int *skippedDuplicatesOut = nullptr,
                      QString *errorOut = nullptr);

    const QVector<MaintenanceExclusion> &exclusions() const { return m_exclusions; }
    const QVector<MaintenanceChangeRecord> &changeLog() const { return m_changeLog; }
    const QVector<MaintenanceRunRecord> &recentRuns() const { return m_recentRuns; }
    const MaintenanceHostProfile &hostProfile() const { return m_hostProfile; }

    const MaintenanceExclusion *findById(const QString &id) const;
    const MaintenanceExclusion *findDuplicate(ExclusionScope scope,
                                              ExclusionMatchType matchType,
                                              const QString &pattern,
                                              const QString &ignoreId = QString()) const;
    const MaintenanceExclusion *findMatchingExclusion(ExclusionScope scope,
                                                      const QString &text) const;

    int enabledCount() const;
    int manualCount() const;
    int builtInCount() const;

    QString addManualExclusion(const MaintenanceExclusion &item,
                               const QString &filePath = defaultStoragePath(),
                               QString *errorOut = nullptr);
    bool updateExclusion(const MaintenanceExclusion &updated,
                         const QString &filePath = defaultStoragePath(),
                         QString *errorOut = nullptr);
    bool setExclusionEnabled(const QString &id,
                             bool enabled,
                             const QString &filePath = defaultStoragePath());
    bool removeManualExclusion(const QString &id,
                               const QString &filePath = defaultStoragePath());
    bool resetBuiltInDefaults(bool clearManualExclusions,
                              const QString &filePath = defaultStoragePath());

    bool recordMatches(const QHash<QString, int> &hitsById,
                       const QHash<QString, QString> &samplesById,
                       const QString &filePath = defaultStoragePath(),
                       const QHash<QString, QStringList> &itemsById = {});
    bool recordRun(const MaintenanceRunRecord &run,
                   const MaintenanceHostProfile &profile,
                   const QString &filePath = defaultStoragePath());

private:
    void appendChange(const QString &action, const QString &exclusionId, const QString &summary);

    QVector<MaintenanceExclusion> m_exclusions;
    QVector<MaintenanceChangeRecord> m_changeLog;
    QVector<MaintenanceRunRecord> m_recentRuns;
    MaintenanceHostProfile m_hostProfile;
};
