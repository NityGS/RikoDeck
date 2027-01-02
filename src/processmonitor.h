#pragma once

#include "appinfo.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QVector>

class ProcessMonitor
{
public:
    struct RunningStatus {
        bool running = false;
        QVector<qint64> pids;
    };

    // Snapshot running user processes once so checking all apps is fast.
    // Pass scanAppImageEnv=false when no AppImages are installed to skip reading /proc/<pid>/environ.
    void refresh(bool scanAppImageEnv = true, bool queryFlatpak = true);

    // Export normalized running process names so OrphanScanner can reuse this /proc snapshot.
    QSet<QString> runningProcessNames() const;

    RunningStatus statusForApp(const DesktopAppInfo &app) const;

    static bool closeApplication(const DesktopAppInfo &app,
                                 const QVector<qint64> &pids,
                                 QString *errorMessage = nullptr);

    struct ProcEntry {
        qint64 pid = 0;
        QString commLower;
        QString exeBaseLower;
        QString exePathClean;
        QString cmdline;
        QString appImageEnv;
        QString steamAppId;
        QString winePrefixEnv;
    };

    // Exposed for deterministic unit testing without probing live /proc.
    void setProcessesForTest(const QVector<ProcEntry> &procs);

private:
    QVector<ProcEntry> m_userProcs;
    QHash<QString, QVector<qint64>> m_flatpakPids;
    QHash<QString, QVector<qint64>> m_exeToPids;
    QHash<QString, QVector<qint64>> m_commToPids;
    mutable QHash<QString, RunningStatus> m_statusCache;
};
