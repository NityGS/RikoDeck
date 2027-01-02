#pragma once

#include "appinfo.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QVector>

#include <atomic>

class AppPathResolver
{
public:
    struct CuratedEntry {
        QString relativePath;
        EntryCategory category = EntryCategory::Config;
        QString note;
        QString noteEs;
    };

    struct CuratedRule {
        QStringList desktopIds;
        QStringList binaries;
        QStringList flatpakIds;
        bool replaceGenericFlatpak = false;
        bool sensitive = false;
        QString sensitiveReason;
        QString sensitiveReasonEs;
        QVector<CuratedEntry> entries;
    };

    explicit AppPathResolver(const QString &homeDir = QString(),
                             const QString &appImageRootDir = QString());

    void resolve(DesktopAppInfo &app, bool allowProtectedPaths = false) const;
    void resolveAll(QVector<DesktopAppInfo> &apps, bool allowProtectedPaths = false) const;

    bool isProtectedPath(const QString &absolutePath, bool allowProtectedSystemPaths = false) const;
    const QVector<CuratedRule> &rules() const { return m_rules; }
    const QSet<QString> &protectedPaths() const { return m_protectedPaths; }
    const QString &appImageRootDir() const { return m_appImageRootDir; }

    static qint64 computePathSize(const QString &path,
                                  int *itemCount = nullptr,
                                  const std::atomic_bool *cancelFlag = nullptr);

private:
    void loadRulesFromResource();
    void resolveCurated(DesktopAppInfo &app, QVector<AppDataPath> &out, bool allowProtectedPaths) const;
    void resolveHeuristics(const DesktopAppInfo &app,
                           QVector<AppDataPath> &out,
                           bool allowProtectedPaths) const;
    void addCandidateIfExists(const QString &absolutePath,
                              EntryCategory category,
                              MatchConfidence confidence,
                              const QString &note,
                              QVector<AppDataPath> &out,
                              bool allowProtectedPaths = false,
                              bool forceUnchecked = false) const;
    static void deduplicatePaths(QVector<AppDataPath> &paths);
    static bool defaultSelectionForCategory(EntryCategory category);

    QString m_homeDir;
    QString m_appImageRootDir;
    QSet<QString> m_protectedPaths;
    QVector<CuratedRule> m_rules;
    QHash<QString, QVector<int>> m_rulesByDesktopId;
    QHash<QString, QVector<int>> m_rulesByBinary;
    QHash<QString, QVector<int>> m_rulesByFlatpakId;
    QSet<QString> m_replaceFlatpakByDesktopId;
    QSet<QString> m_replaceFlatpakByFlatpakId;
};
