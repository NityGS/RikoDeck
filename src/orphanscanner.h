#pragma once

#include "appinfo.h"

#include <QSet>
#include <QString>
#include <QVector>

class AppPathResolver;

class OrphanScanner
{
public:
    struct EnvironmentSnapshot {
        QSet<QString> installedFlatpakIds;
        QSet<QString> installedFlatpakRuntimes;
        QSet<QString> installedXbpsPackages;
        QSet<QString> installedExecutables;
        QSet<QString> allDesktopStems;
        QSet<QString> runningProcessNames;
        bool populated = false;
    };

    explicit OrphanScanner(const QString &homeDir = QString());

    QVector<OrphanItem> scan(const QVector<DesktopAppInfo> &installedApps,
                             const AppPathResolver &resolver,
                             const EnvironmentSnapshot *overrideEnv = nullptr) const;

    static EnvironmentSnapshot captureEnvironment(const QString &homeDir = QString(),
                                                  const QSet<QString> *preloadedXbpsPackages = nullptr,
                                                  const QSet<QString> *preloadedRunningProcesses = nullptr);

private:
    QString m_homeDir;
};
