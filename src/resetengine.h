#pragma once

#include "appinfo.h"

#include <QString>
#include <QVector>

struct NexoidResetTarget {
    QString path;
    QString label;
    bool isDirectory = false;
    bool isDesktopEntry = false;
    bool isAppImagesRoot = false;
    bool requiresRoot = false;
    qint64 sizeBytes = 0;
};

struct NexoidFactoryResetReport {
    int removedCount = 0;
    int failedCount = 0;
    bool desktopFilesRemoved = false;
    bool appImagesRootRemoved = false;
    qint64 freedBytes = 0;
    QStringList removedPaths;
    QStringList errors;
};

class ResetEngine
{
public:
    struct Options {
        bool moveToTrash = true;
        bool createBackup = false;
        bool allowProtectedSystemFiles = false;
        QString backupDirectory; // Defaults to ~/Documents/AppBackups
    };

    explicit ResetEngine(const QString &homeDir = QString(),
                         const QString &appImageRootDir = QString());

    bool validatePathForDeletion(const QString &path,
                                 QString *reasonOut = nullptr,
                                 bool allowProtectedSystemFiles = false) const;

    ResetReport execute(const DesktopAppInfo &app,
                        const QVector<AppDataPath> &items,
                        const Options &options) const;

    static QVector<NexoidResetTarget> collectNexoidFactoryResetTargets(
        const QString &configBase = QString(),
        const QString &dataBase = QString(),
        const QString &cacheBase = QString(),
        const QString &stateBase = QString(),
        const QString &homeDir = QString(),
        const QString &appImageRootDir = QString(),
        bool includeTranslationsDb = true);

    static NexoidFactoryResetReport executeNexoidFactoryReset(
        const QVector<NexoidResetTarget> &targets,
        const QString &sudoPassword = QString());

private:
    bool createBackupArchive(const DesktopAppInfo &app,
                             const QVector<AppDataPath> &validItems,
                             const QString &backupDir,
                             QString *archivePathOut,
                             QString *errorOut) const;

    QString resolvedAppImageRoot() const;

    QString m_homeDir;
    QString m_canonicalHome;
    QString m_appImageRootDir;
};
