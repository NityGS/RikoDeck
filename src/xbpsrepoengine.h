#pragma once

#include "xbpssecurityverifier.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

#include <atomic>
#include <functional>

struct XbpsRepoInfo {
    QString url;        // Full repository URL or local path reported by `xbps-query -L`
    QString label;      // Friendly short label (e.g. "current", "nonfree", "multilib", "multilib/nonfree")
    int packageCount = 0;
    bool rsaSigned = false;
    bool staged = false;
};

struct XbpsPackageEntry {
    QString name;       // Package name without version (e.g. "fastfetch")
    QString version;    // Version suffix (e.g. "2.72.0_1")
    QString pkgver;     // Full pkgver (e.g. "fastfetch-2.72.0_1")
    QString shortDesc;  // Short description
    QString repoLabel;  // Friendly host repo label
    QString repoUrl;    // Exact host repo URL
    bool installed = false;
    bool explicitInstall = false;
    bool isDevOrLib = false;
    QStringList requiredBy; // Installed packages that depend on this package (removal causes dependency conflict)
};

struct XbpsPackageDetails {
    bool valid = false;
    QString pkgname;
    QString pkgver;
    QString architecture;
    QString shortDesc;
    QString repository;
    QString installedSize;
    QString downloadSize;
    qint64 installedBytes = -1;
    qint64 downloadBytes = -1;
    QString license;
    QString homepage;
    QString maintainer;
    QStringList runDepends;
    QStringList provides;
};

struct XbpsInstallPreviewItem {
    QString pkgver;
    QString action;      // "install", "update", "reinstall", etc.
    QString arch;
    QString repoUrl;
    QString repoLabel;
    qint64 installedBytes = 0;
    qint64 downloadBytes = 0;
};

struct XbpsInstallPlan {
    bool allowed = false;
    bool blockedByError = false;
    QString errorText;
    QStringList requestedPackages;
    QString commandDisplay;
    QVector<XbpsInstallPreviewItem> items;
    QStringList rawLines;
    qint64 totalDownloadBytes = 0;
    qint64 totalInstalledBytes = 0;
};

struct XbpsRemovePlan {
    bool allowed = false;
    bool blockedByDeps = false;
    QString errorText;
    QStringList requestedPackages;
    bool removeUnusedDeps = true;
    QString commandDisplay;
    QVector<XbpsInstallPreviewItem> items;
    QStringList rawLines;
    qint64 totalFreedBytes = 0;
};

struct XbpsRemoveOptions {
    bool removeUnusedDeps = true;
    bool removeUserConfigs = true;
    bool cleanEmptyDirs = true;
    bool createBackupBeforeConfigDelete = false;
    bool moveUserConfigsToTrash = true;
    bool allowProtectedSystem = false;
    bool triggerRefreshApps = false;
};

struct XbpsActionResult {
    bool success = false;
    bool blockedBySecurity = false;
    bool securityAuditRan = false;
    QString summary;
    QString error;
    QStringList logLines;
    bool refreshedDesktopApps = false;
    bool desktopRefreshRecommended = false;
    QStringList detectedDesktopFiles;
    XbpsSecurityReport securityReport;
};

struct XbpsCatalogSnapshot {
    QVector<XbpsRepoInfo> repos;
    QVector<XbpsPackageEntry> packages;
    QString error;
};

enum class XbpsProgressStage {
    Preparing,
    SyncingRepos,
    Downloading,
    VerifyingIntegrity,
    SecurityAudit,
    Unpacking,
    Configuring,
    Removing,
    CleaningLeftovers,
    Finished,
};

struct XbpsProgressInfo {
    XbpsProgressStage stage = XbpsProgressStage::Preparing;
    int percent = -1;              // 0..100 for determinate bar, -1 for indeterminate
    int phaseIndex = 0;            // 1..phaseCount when multi-phase, 0 otherwise
    int phaseCount = 0;
    QString currentPackage;        // Current pkgver or repo label
    int itemIndex = 0;             // 1-based item counter
    int itemCount = 0;             // Total items in current stage
    qint64 downloadedBytes = 0;    // Cumulative downloaded bytes
    qint64 totalDownloadBytes = 0; // Planned total download bytes (0 if unknown)
    int filePercent = -1;          // 0..100 for active file download
    QString speedText;             // e.g. "4.2 MB/s"
    QString etaText;               // e.g. "00m05s"
};

using XbpsProgressCallback = std::function<void(const XbpsProgressInfo &)>;

// Stateful streaming parser for xbps-install / xbps-remove output lines.
// Exposed in the header so unit tests can feed synthetic output directly.
class XbpsInstallProgressTracker
{
public:
    XbpsInstallProgressTracker(const XbpsInstallPlan &plan,
                               bool syncFirst,
                               bool verifySecurity,
                               int repoCount = 0);

    bool feedLine(const QString &rawLine, XbpsProgressInfo *outInfo);
    XbpsProgressInfo makeSecurityAuditUpdate(int current, int total, const QString &pkgver);
    XbpsProgressInfo makeStageUpdate(XbpsProgressStage stage,
                                     const QString &pkg = QString(),
                                     int phaseIndex = 0);

    static QString stripAnsiSequences(const QString &text);
    static QString extractPkgVerFromArchiveName(const QString &fileName);

private:
    int clampMonotonic(int pct);
    int computeDownloadOverallPercent(qint64 liveBytes) const;
    int computeInstallOverallPercent() const;

    bool m_syncFirst = false;
    bool m_verifySecurity = true;
    int m_phaseCount = 0;
    int m_syncEndPct = 0;
    int m_dlEndPct = 75;
    int m_verifyEndPct = 78;
    int m_auditEndPct = 86;

    int m_repoTotal = 0;
    int m_repoSeen = 0;
    QString m_currentRepo;

    QHash<QString, qint64> m_plannedDownloadBytes;
    qint64 m_totalDownloadBytes = 0;
    qint64 m_completedDownloadBytes = 0;
    QSet<QString> m_completedDownloads;
    int m_expectedDownloadCount = 0;
    int m_expectedInstallCount = 0;
    int m_summaryInstallAccum = 0;
    bool m_inInstallPhase = false;
    QHash<QString, int> m_installStageByPkg; // 1=unpacked, 2=configuring, 3=finished
    int m_lastPercent = 0;
    XbpsProgressStage m_stage = XbpsProgressStage::Preparing;
};

class XbpsRepoEngine
{
public:
    static QVector<XbpsRepoInfo> listRepositories(QString *errorOut = nullptr);

    static XbpsCatalogSnapshot loadCatalog(const std::atomic_bool *cancelFlag = nullptr);

    static XbpsPackageDetails queryPackageDetails(const QString &pkgName,
                                                  const QString &repoUrl = QString());

    static XbpsInstallPlan buildInstallPlan(const QStringList &packages,
                                            bool syncFirst = false);

    static XbpsActionResult syncRepositories(const QString &sudoPassword,
                                             const XbpsProgressCallback &onProgress = {});

    static XbpsActionResult installPackages(const QStringList &packages,
                                            bool syncFirst,
                                            const QString &sudoPassword,
                                            bool triggerRefreshApps = false,
                                            bool verifySecurityBeforeInstall = true,
                                            const XbpsProgressCallback &onProgress = {});

    static XbpsRemovePlan buildRemovePlan(const QStringList &packages,
                                          bool removeUnusedDeps = true,
                                          bool allowProtectedSystem = false);

    static XbpsActionResult removePackages(const QStringList &packages,
                                           const XbpsRemoveOptions &options,
                                           const QString &sudoPassword,
                                           const QString &homeDir = QString(),
                                           const XbpsProgressCallback &onProgress = {});

    // Pure parsing & safety helpers exposed for unit tests.
    static qint64 parseSizeToBytes(const QString &text);
    static QString formatByteSize(qint64 bytes);
    static QString friendlyRepoLabel(const QString &repoUrl);
    static bool isDevOrLibPackage(const QString &pkgName);
    static bool isSafeEmptySystemDir(const QString &dirPath);
    static void splitPkgVer(const QString &pkgver, QString *nameOut, QString *versionOut);
    static QVector<XbpsRepoInfo> parseRepoListOutput(const QString &output);
    static QVector<XbpsPackageEntry> parseRepoPackagesOutput(const QString &output,
                                                             const QString &repoLabel,
                                                             const QString &repoUrl);
    static XbpsPackageDetails parsePackageShowOutput(const QString &output);
    static void parseDryRunOutput(const QString &output, XbpsInstallPlan &plan);
    static void parseRemoveDryRunOutput(const QString &output, XbpsRemovePlan &plan);
    static QHash<QString, QStringList> parseReverseDependencies(const QString &runDependsOutput,
                                                                const QString &providesOutput = QString());

private:
    static bool runSudoCommand(const QString &program,
                               const QStringList &args,
                               const QString &sudoPassword,
                               QString *outputOut,
                               QString *errorOut,
                               int timeoutMs = 600000,
                               const std::function<void(const QString &line)> &onLine = {});
};
