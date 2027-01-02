#pragma once

#include "appinfo.h"
#include "appimagemanager.h"
#include "apppathresolver.h"
#include "orphanscanner.h"
#include "processmonitor.h"
#include "resetengine.h"
#include "selfupdateengine.h"
#include "uninstallengine.h"
#include "xbpsinstallhistory.h"
#include "xbpsrepoengine.h"

#include <QColor>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QMainWindow>
#include <QPointer>
#include <QSet>
#include <QVector>

#include <KMessageWidget>

#include <array>
#include <atomic>
#include <functional>
#include <memory>

class QAbstractButton;
class QAction;
class QCheckBox;
class QComboBox;
class QDialog;
class QFrame;
class QGroupBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSplitter;
class QStackedWidget;
class QTabWidget;
class QThread;
class QTimer;
class QTranslator;
class QTreeView;
class QTreeWidget;
class QTreeWidgetItem;
class QVariantAnimation;
class MaintenancePanel;
class RunitServicesPanel;
class XbpsCatalogModel;
class XbpsFilterProxyModel;

namespace NexoidUi
{
class LoadingOverlay;
}

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    void setRelaunchHooks(std::function<void()> beforeRelaunch,
                          std::function<void()> afterRelaunchFailed = {});
    bool shouldStartMaximized() const { return m_startMaximized; }

protected:
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void onRescanClicked();
    void onFilterChanged();
    void onSelectedAppChanged();
    void onPathItemChanged(QTreeWidgetItem *item, int column);
    void onSelectSafeDefaults();
    void onCloseAppClicked();
    void onResetClicked();
    void onUninstallClicked();
    void onUpdateCurrentAppImageClicked();
    void onShowInFolder();
    void onOpenBinaryLocation();
    void onOpenFile();
    void onCopyPath();
    void onPathContextMenu(const QPoint &pos);
    void onCopyLog();
    void onExportLog();
    void onClearLog();
    void onLogFilterChanged();
    void onAbout();
    void onSettings();
    void showWelcomeDialog();
    void onPermanentDeleteToggled(bool checked);
    void onOrphanItemChanged(QTreeWidgetItem *item, int column);
    void onSelectSafeOrphans();
    void onClearOrphanSelection();
    void onOrphanShowInFolder();
    void onOrphanOpenFile();
    void onOrphanCopyPath();
    void onOrphanContextMenu(const QPoint &pos);
    void onCleanOrphansClicked();
    void onTabChanged(int index);
    void onXbpsFilterChanged();
    void onXbpsSubTabChanged(int index);
    void onXbpsSelectionChanged();
    void onXbpsRemoveSelectionChanged();
    void onXbpsCurrentRowChanged();
    void onXbpsClearSelection();
    void onXbpsCopyCommand();
    void onXbpsOpenHomepage();
    void onXbpsContextMenu(const QPoint &pos);
    void onXbpsSyncClicked();
    void onXbpsInstallClicked();
    void onXbpsRemoveClicked();
    void onAppImageFilterChanged();
    void onAppImageSelectionChanged();
    void onAppImageInstallClicked();
    void onAppImageUpdateClicked();
    void onAppImageLaunchClicked();
    void onAppImageOpenFolderClicked();
    void onAppImageInspectInOverviewClicked();
    void onAppImageCopyPathClicked();
    void onAppImageUninstallClicked();
    void onAppImageContextMenu(const QPoint &pos);

private:
    void initializeColors();
    void applyMutedPalette(QLabel *label) const;
    void buildUi();
    QWidget *buildBrandHeader();
    QWidget *buildLeftPanel();
    QWidget *buildApplicationsCategoryPage();
    QWidget *buildCleanupCategoryPage();
    QWidget *buildSystemCategoryPage();
    QWidget *buildOverviewPage();
    QWidget *buildOrphansPage();
    QWidget *buildXbpsInstallerPage();
    QWidget *buildAppImagesPage();
    QWidget *buildServicesPage();
    QWidget *buildMaintenancePage();
    QWidget *buildLogPage();
    void buildShortcuts();
    void applyTabTheme();
    void buildCategoryTabPopup();
    void navigateTo(int tabIndex, int subIndex = -1);
    void collapseAllDetailsPanels();
    void showCategoryTabMenu(int tabIndex);
    void hideCategoryTabMenu();
    bool isPointInsideTabPopupHitbox(const QPoint &winPos) const;
    void ensureActiveWorkspaceLoaded();
    void updateRescanButtonContext();

    void loadSettings();
    void saveSettings();
    void savePreferences();
    bool hasNonDefaultPreferences() const;
    void resetPreferencesToDefaults();
    QString activeBlockingOperationName() const;
    void applyLanguage(const QString &langCode, bool saveToConfig = true);
    void retranslateUi();
    void setupAutoRefreshTimer();
    void updateAutoRefreshTimer();
    void syncPermanentDeleteLock();
    void syncOriginFilterOptions();
    void detectDefaultTextEditor();
    void detectDefaultBrowser();
    void refreshDefaultAppButtonLabels();
    void trackWorkerThread(QThread *worker);
    void stopTrackedWorkers();

    void rescanAll(const QString &preserveDesktopId = QString(), bool fromLiveWatcher = false);
    void stopRescanWorker();
    void beginWindowLoading(const QString &key, const QString &subtitle);
    void endWindowLoading(const QString &key);
    void setXbpsCatalogLoading(bool loading);
    void showXbpsProgress(const XbpsProgressInfo &info);
    void finishXbpsProgress(bool success, const QString &finalText = QString());
    void hideXbpsProgress(bool animated = true);
    void animateXbpsProgressCard(bool show);
    void startSizeWorker();
    void stopSizeWorker();
    void rebuildAppList(const QString &preserveDesktopId = QString());
    void updateAppSortButtonUi();
    void applyPathsTreeLockStyle(bool locked);
    void populateSelectedApp();
    void populateOrphansTab();
    void populateAppImagesTab(const QString &preserveSlug = QString());
    void backfillMissingAppImageTranslations();
    void updateAppImageSummary();
    void updateAppImageActionButtons();
    void showInstallAppImageDialog(const QString &initialFilePath = QString());
    void showUpdateAppImageDialog(const QString &slug);
    const InstalledAppImage *currentInstalledAppImage() const;
    QIcon resolveInstalledAppImageIcon(const InstalledAppImage &rec) const;
    void updateSelectionSummary();
    void updateOrphanSelectionSummary();
    void updatePathActionButtons();
    void updateOrphanActionButtons();
    void loadXbpsCatalog(bool forceReload = false);
    void stopXbpsCatalogWorker();
    void populateXbpsRepoFilter();
    void updateXbpsSummary();
    void updateXbpsActionButtons();
    void applyHideDevLibFilter(bool hide);
    void resolveXbpsDependencies();
    void resolveXbpsRemoveDependencies();
    void requestXbpsDetails(const XbpsPackageEntry &entry);
    void renderXbpsDetails(const XbpsPackageEntry &entry, const XbpsPackageDetails &details);
    void openExternalUrl(const QString &url);
    const XbpsPackageEntry *currentXbpsEntry() const;

    DesktopAppInfo *currentApp();
    const DesktopAppInfo *currentApp() const;
    QVector<AppDataPath> checkedPaths() const;
    QVector<AppDataPath> checkedOrphanPaths() const;
    QString selectedTreePath() const;
    QString selectedOrphanPath() const;
    QIcon resolveAppIcon(const DesktopAppInfo &app) const;

    bool confirmResetDialog(const DesktopAppInfo &app,
                            const QVector<AppDataPath> &selected,
                            bool permanent,
                            bool createBackup,
                            bool appRunning) const;
    bool confirmUninstallDialog(const DesktopAppInfo &app,
                                const UninstallEngine::UninstallPlan &plan,
                                bool appRunning,
                                bool *removeUserTracesOut) const;
    bool confirmXbpsInstallDialog(const XbpsInstallPlan &plan, bool *syncFirstOut) const;
    bool confirmXbpsRemoveDialog(const XbpsRemovePlan &initialPlan, XbpsRemoveOptions *optionsOut) const;
    void showXbpsSecurityBlockedDialog(const XbpsSecurityReport &report) const;
    bool confirmKdeRefreshDialog(const QString &contextSummary, const QStringList &desktopFiles) const;
    bool confirmDangerZoneToggle(QWidget *parent,
                                 const QString &optionTitle,
                                 const QString &summary,
                                 const QStringList &riskBullets) const;
    bool confirmResetSettingsDefaultsDialog(QWidget *parent) const;
    bool confirmFactoryResetNexoidDialog(QWidget *parent,
                                         const QVector<NexoidResetTarget> &targets,
                                         const QStringList &nexoidXbpsPackages,
                                         bool *removeXbpsPackagesOut,
                                         bool *clearTranslationsOut) const;
    bool confirmFactoryResetFinalDialog(QWidget *parent,
                                        int targetCount,
                                        const QStringList &xbpsPackagesToRemove) const;
    bool performFactoryResetNexoid(QWidget *parent);
    void promptAndRunKdeRefresh(const QString &contextSummary, const QStringList &desktopFiles);
    bool promptSudoPassword(const QString &appName, QString *passwordOut);
    bool promptSudoPasswordForAction(const QString &actionDescription, QString *passwordOut);

    enum class LogLevel {
        Info,
        Success,
        Warning,
        Error,
        Detail,
    };

    struct LogEntry {
        QDateTime timestamp;
        QString timeText;
        LogLevel level = LogLevel::Info;
        QString category;
        QString message;
    };

    void appendLog(const QString &line);
    void appendStructuredLog(LogLevel level, const QString &category, const QString &message);
    void appendFormattedLogEntry(const LogEntry &entry, bool autoScroll = true);
    bool logEntryMatchesFilter(const LogEntry &entry) const;
    void renderLogEntries();
    void updateLogSummaryUi();
    void updateLogSummary();
    void logSessionBanner();
    void showMessage(KMessageWidget::MessageType type, const QString &text, bool closable = true);
    void notify(const QString &title, const QString &body);
    void checkForUpdates(bool userInitiated);
    void showUpdateDialog(const ReleaseUpdateInfo &info);

    static QString formatSize(qint64 bytes);
    static QString displayHomePath(const QString &absolutePath);
    static QString binaryLocationTarget(const DesktopAppInfo &app);
    static bool isTextFile(const QString &path);

    // Colors
    QColor m_normalColor;
    QColor m_posColor;
    QColor m_warnColor;
    QColor m_critColor;
    QColor m_infoColor;
    QColor m_mutedColor;
    QColor m_brandAccent;

    // Default text editor (resolved from xdg-mime text/plain)
    QString m_textEditorName;
    QIcon m_textEditorIcon;

    // Default web browser (resolved from xdg-mime x-scheme-handler/https)
    QString m_browserName;
    QIcon m_browserIcon;
    QString m_browserFlatpakId;
    QString m_browserExecPath;

    // Localization & preferences
    QString m_language = QStringLiteral("en_US");
    std::unique_ptr<QTranslator> m_appTranslator;
    std::unique_ptr<QTranslator> m_qtTranslator;
    bool m_autoRefreshEnabled = false;
    int m_autoRefreshIntervalSec = 60;
    bool m_openTabMenuOnHover = false;
    bool m_blockCloseWhileBusy = true;
    bool m_showTerminalApps = false;
    bool m_hideHostedApps = false;
    bool m_hideDevLibPackages = true;
    bool m_hideRunitTemplates = true;
    bool m_xbpsSecurityAuditEnabled = true;
    bool m_autoCheckUpdates = true;
    bool m_muteUiSounds = false;
    bool m_deleteAppImageSourceByDefault = true;
    bool m_autoTranslateAppImages = true;
    bool m_alwaysPermanentDelete = false;
    bool m_skipConfirmDialogs = false;
    bool m_includeDangerousSystem = false;
    bool m_allowProtectedRunitServices = false;
    bool m_welcomeShown = false;

    // Core services
    AppImageManager m_appImageManager;
    ProcessMonitor m_processMonitor;
    ResetEngine m_resetEngine;
    UninstallEngine m_uninstallEngine;
    QVector<DesktopAppInfo> m_apps;
    QVector<OrphanItem> m_orphans;
    QVector<InstalledAppImage> m_installedAppImages;
    int m_currentAppIndex = -1;
    bool m_uninstallBusy = false;
    bool m_xbpsActionBusy = false;
    bool m_appImageActionBusy = false;
    bool m_appImageBackfillRunning = false;
    QSet<QString> m_appCommentTranslatingKeys;
    QSet<QString> m_xbpsDescTranslatingKeys;
    bool m_xbpsCatalogLoaded = false;
    bool m_xbpsCatalogLoading = false;
    bool m_xbpsProgressHiding = false;
    bool m_pendingRescanCompleteBanner = false;
    bool m_rescanFromAutoRefresh = false;
    quint64 m_xbpsProgressGeneration = 0;

    // Async rescan worker, size worker, XBPS catalog worker & periodic auto-refresh timer
    QPointer<QThread> m_rescanThread;
    std::shared_ptr<std::atomic_bool> m_rescanCancel;
    quint64 m_rescanGeneration = 0;
    QPointer<QThread> m_sizeThread;
    std::shared_ptr<std::atomic_bool> m_sizeCancel;
    quint64 m_scanGeneration = 0;
    QVector<QPointer<QThread>> m_trackedWorkers;
    QTimer *m_xbpsSearchTimer = nullptr;
    QPointer<QThread> m_xbpsCatalogThread;
    std::shared_ptr<std::atomic_bool> m_xbpsCatalogCancel;
    quint64 m_xbpsCatalogGeneration = 0;
    quint64 m_xbpsDetailsGeneration = 0;
    quint64 m_xbpsDepsGeneration = 0;
    bool m_xbpsDepsResolving = false;
    qint64 m_xbpsQueuedDownloadBytes = 0;
    quint64 m_xbpsRemoveDepsGeneration = 0;
    bool m_xbpsRemoveDepsResolving = false;
    bool m_xbpsRemoveBlocked = false;
    qint64 m_xbpsQueuedFreedBytes = 0;
    QVector<XbpsRepoInfo> m_xbpsRepos;
    QHash<QString, XbpsPackageDetails> m_xbpsDetailsCache;
    QHash<QString, NexoidInstalledRecord> m_nexoidXbpsHistory;
    QString m_xbpsCurrentHomepage;
    QTimer *m_autoRefreshTimer = nullptr;

    // Main layout & header
    QLabel *m_brandSubtitleLabel = nullptr;
    QSplitter *m_splitter = nullptr;
    QTabWidget *m_tabs = nullptr;
    int m_runitAlertCount = 0;
    QStackedWidget *m_appsSubStack = nullptr;
    QStackedWidget *m_cleanupSubStack = nullptr;
    QStackedWidget *m_systemSubStack = nullptr;
    QFrame *m_tabPopupCard = nullptr;
    std::array<QPushButton *, 3> m_tabPopupButtons{nullptr, nullptr, nullptr};
    std::array<int, 3> m_tabPopupSubIndices{0, 1, 2};
    int m_activeTabMenuIdx = -1;
    int m_suppressedHoverTabIdx = -1;
    bool m_tabPopupVisible = false;
    QSize m_normalWindowSize;
    bool m_startMaximized = false;
    KMessageWidget *m_messageWidget = nullptr;
    NexoidUi::LoadingOverlay *m_windowLoadingOverlay = nullptr;
    QStringList m_windowLoadingOrder;
    QHash<QString, QString> m_windowLoadingMessages;

    // Left panel
    QGroupBox *m_appsBox = nullptr;
    QLabel *m_appsTitleLabel = nullptr;
    QLineEdit *m_searchEdit = nullptr;
    QComboBox *m_originFilter = nullptr;
    QPushButton *m_appSortButton = nullptr;
    bool m_sortAppsBySize = false;
    QListWidget *m_appList = nullptr;
    QGroupBox *m_optionsBox = nullptr;
    QCheckBox *m_optCreateBackup = nullptr;
    QCheckBox *m_optDeletePermanent = nullptr;
    QPushButton *m_rescanButton = nullptr;
    QPushButton *m_settingsButton = nullptr;
    QPushButton *m_aboutButton = nullptr;

    // Overview tab
    QFrame *m_statusCard = nullptr;
    QLabel *m_appIconLabel = nullptr;
    QLabel *m_appTitleLabel = nullptr;
    QLabel *m_appSubtitleLabel = nullptr;
    QPushButton *m_openBinaryButton = nullptr;
    QPushButton *m_updateAppImageOverviewButton = nullptr;
    QLabel *m_selectedSummaryLabel = nullptr;
    QFrame *m_runningCard = nullptr;
    QLabel *m_runStatusLabel = nullptr;
    QPushButton *m_closeAppButton = nullptr;
    QFrame *m_cautionCard = nullptr;
    QLabel *m_sensitiveBanner = nullptr;

    QStackedWidget *m_pathsStack = nullptr;
    QLabel *m_emptyIcon = nullptr;
    QLabel *m_emptyTitle = nullptr;
    QLabel *m_emptySubtitle = nullptr;
    QTreeWidget *m_pathsTree = nullptr;
    bool m_pathsTreeLocked = false;
    QFrame *m_detailsCard = nullptr;
    QAbstractButton *m_detailsToggleButton = nullptr;
    QLabel *m_detailsToggleTextLabel = nullptr;
    QLabel *m_detailsToggleIconLabel = nullptr;
    QLabel *m_detailsPathLabel = nullptr;
    QWidget *m_detailsBody = nullptr;
    bool m_detailsExpanded = false;
    QLabel *m_pathNoteLabel = nullptr;
    QLabel *m_pathPillCategory = nullptr;
    QLabel *m_pathPillConfidence = nullptr;
    QLabel *m_pathPillType = nullptr;
    QLabel *m_pathPillSize = nullptr;
    QLabel *m_pathPillContents = nullptr;

    QPushButton *m_showFolderButton = nullptr;
    QPushButton *m_openFileButton = nullptr;
    QPushButton *m_safeDefaultsButton = nullptr;
    QPushButton *m_copyPathButton = nullptr;
    QPushButton *m_resetButton = nullptr;
    QPushButton *m_uninstallButton = nullptr;

    // Orphans tab
    QFrame *m_orphanTitlePill = nullptr;
    QLabel *m_orphanTitleLabel = nullptr;
    QLabel *m_orphanSubtitleLabel = nullptr;
    QLabel *m_orphanSelectedLabel = nullptr;
    QPushButton *m_orphanSortSizeButton = nullptr;
    QLabel *m_orphanEmptyTitle = nullptr;
    QLabel *m_orphanEmptySub = nullptr;
    QPushButton *m_selectSafeOrphansButton = nullptr;
    QPushButton *m_clearOrphansButton = nullptr;
    QStackedWidget *m_orphansStack = nullptr;
    QTreeWidget *m_orphansTree = nullptr;
    QFrame *m_orphanDetailsCard = nullptr;
    QAbstractButton *m_orphanDetailsToggleButton = nullptr;
    QLabel *m_orphanDetailsToggleTextLabel = nullptr;
    QLabel *m_orphanDetailsToggleIconLabel = nullptr;
    QLabel *m_orphanDetailsPathLabel = nullptr;
    QWidget *m_orphanDetailsBody = nullptr;
    bool m_orphanDetailsExpanded = false;
    QLabel *m_orphanNoteLabel = nullptr;
    QLabel *m_orphanPillType = nullptr;
    QLabel *m_orphanPillApp = nullptr;
    QLabel *m_orphanPillKind = nullptr;
    QLabel *m_orphanPillSize = nullptr;
    QLabel *m_orphanPillContents = nullptr;
    QPushButton *m_orphanOpenButton = nullptr;
    QPushButton *m_orphanOpenFileButton = nullptr;
    QPushButton *m_orphanCopyButton = nullptr;
    QCheckBox *m_orphanDeletePermanent = nullptr;
    QPushButton *m_cleanOrphansButton = nullptr;

    // XBPS Installer tab
    QFrame *m_xbpsTitlePill = nullptr;
    QLabel *m_xbpsTitleLabel = nullptr;
    QLabel *m_xbpsSubtitleLabel = nullptr;
    QLabel *m_xbpsSelectedLabel = nullptr;
    QLineEdit *m_xbpsSearchEdit = nullptr;
    QComboBox *m_xbpsRepoFilter = nullptr;
    QCheckBox *m_xbpsOnlySelectedCheck = nullptr;
    QCheckBox *m_xbpsOnlyNexoidCheck = nullptr;
    QTabWidget *m_xbpsSubTabs = nullptr;
    QTreeView *m_xbpsTree = nullptr;
    QTreeView *m_xbpsInstalledTree = nullptr;
    XbpsCatalogModel *m_xbpsModel = nullptr;
    XbpsFilterProxyModel *m_xbpsProxy = nullptr;
    XbpsFilterProxyModel *m_xbpsInstalledProxy = nullptr;
    QFrame *m_xbpsDetailsCard = nullptr;
    QAbstractButton *m_xbpsDetailsToggleButton = nullptr;
    QLabel *m_xbpsDetailsToggleTextLabel = nullptr;
    QLabel *m_xbpsDetailsToggleIconLabel = nullptr;
    QLabel *m_xbpsDetailsSummaryLabel = nullptr;
    QWidget *m_xbpsDetailsBody = nullptr;
    bool m_xbpsDetailsExpanded = false;
    QLabel *m_xbpsDetailsDescLabel = nullptr;
    QLabel *m_xbpsPillOrigin = nullptr;
    QLabel *m_xbpsPillRequiredBy = nullptr;
    QLabel *m_xbpsPillDownload = nullptr;
    QLabel *m_xbpsPillInstalled = nullptr;
    QLabel *m_xbpsPillLicense = nullptr;
    QLabel *m_xbpsPillArch = nullptr;
    QLabel *m_xbpsPillRepo = nullptr;
    QLabel *m_xbpsPillDeps = nullptr;
    QFrame *m_xbpsProgressCard = nullptr;
    QLabel *m_xbpsProgressPhaseLabel = nullptr;
    QLabel *m_xbpsProgressStatusLabel = nullptr;
    QLabel *m_xbpsProgressMetaLabel = nullptr;
    QProgressBar *m_xbpsProgressBar = nullptr;
    QLabel *m_xbpsProgressPctLabel = nullptr;
    QPointer<QVariantAnimation> m_xbpsProgressAnim;
    QColor m_xbpsProgressLastAccent;
    QPushButton *m_xbpsClearButton = nullptr;
    QPushButton *m_xbpsCopyCmdButton = nullptr;
    QPushButton *m_xbpsHomepageButton = nullptr;
    QPushButton *m_xbpsSyncButton = nullptr;
    QPushButton *m_xbpsInstallButton = nullptr;
    QCheckBox *m_xbpsRemoveDepsCheck = nullptr;
    QPushButton *m_xbpsRemoveButton = nullptr;

    // AppImage Manager tab
    QFrame *m_appImageTitlePill = nullptr;
    QLabel *m_appImageTitleLabel = nullptr;
    QLabel *m_appImageSubtitleLabel = nullptr;
    QLabel *m_appImageSummaryLabel = nullptr;
    QLineEdit *m_appImageSearchEdit = nullptr;
    QStackedWidget *m_appImagesStack = nullptr;
    QLabel *m_appImageEmptyTitle = nullptr;
    QLabel *m_appImageEmptySub = nullptr;
    QPushButton *m_appImageEmptyInstallButton = nullptr;
    QTreeWidget *m_appImagesTree = nullptr;
    QFrame *m_appImageDetailsCard = nullptr;
    QAbstractButton *m_appImageDetailsToggleButton = nullptr;
    QLabel *m_appImageDetailsToggleTextLabel = nullptr;
    QLabel *m_appImageDetailsToggleIconLabel = nullptr;
    QLabel *m_appImageDetailsSummaryLabel = nullptr;
    QWidget *m_appImageDetailsBody = nullptr;
    bool m_appImageDetailsExpanded = false;
    QLabel *m_appImageDetailsDescLabel = nullptr;
    QLabel *m_appImagePillSlug = nullptr;
    QLabel *m_appImagePillVersion = nullptr;
    QLabel *m_appImagePillStorage = nullptr;
    QLabel *m_appImagePillDataSize = nullptr;
    QLabel *m_appImagePillSha = nullptr;
    QLabel *m_appImagePillUpdated = nullptr;
    QLabel *m_appImagePillDesktop = nullptr;
    QPushButton *m_appImageLaunchButton = nullptr;
    QPushButton *m_appImageOpenFolderButton = nullptr;
    QPushButton *m_appImageInspectButton = nullptr;
    QPushButton *m_appImageCopyPathButton = nullptr;
    QPushButton *m_appImageInstallButton = nullptr;
    QPushButton *m_appImageUpdateButton = nullptr;
    QPushButton *m_appImageUninstallButton = nullptr;

    // Services (runit) tab
    RunitServicesPanel *m_servicesPanel = nullptr;

    // Maintenance tab
    MaintenancePanel *m_maintenancePanel = nullptr;

    // Log tab
    QDateTime m_sessionStartTime;
    QVector<LogEntry> m_logEntries;
    int m_logInfoCount = 0;
    int m_logOkCount = 0;
    int m_logWarnCount = 0;
    int m_logErrCount = 0;
    int m_logShownCount = 0;
    mutable QHash<QString, QIcon> m_iconCache;
    QString m_lastLogCategory = QStringLiteral("SYSTEM");
    QFrame *m_logTitlePill = nullptr;
    QLabel *m_logTitleLabel = nullptr;
    QLabel *m_logSubtitleLabel = nullptr;
    QLabel *m_logPillInfo = nullptr;
    QLabel *m_logPillSuccess = nullptr;
    QLabel *m_logPillWarn = nullptr;
    QLabel *m_logPillError = nullptr;
    QLineEdit *m_logSearchEdit = nullptr;
    QTimer *m_logSearchTimer = nullptr;
    QComboBox *m_logLevelFilter = nullptr;
    QComboBox *m_logCategoryFilter = nullptr;
    QCheckBox *m_logWrapCheck = nullptr;
    QLabel *m_logShownLabel = nullptr;
    QPushButton *m_logExportButton = nullptr;
    QPushButton *m_logCopyButton = nullptr;
    QPushButton *m_logClearButton = nullptr;
    QPlainTextEdit *m_logView = nullptr;

    // Window actions
    QAction *m_rescanAction = nullptr;
    QAction *m_settingsAction = nullptr;
    QAction *m_findAction = nullptr;
    QAction *m_copyLogAction = nullptr;
    QAction *m_quitAction = nullptr;
    QAction *m_tabAppsAction = nullptr;
    QAction *m_tabCleanupAction = nullptr;
    QAction *m_tabSystemAction = nullptr;

    bool m_updatingTree = false;
    bool m_updatingOrphans = false;
    bool m_kdeRefreshBusy = false;
    bool m_updateCheckBusy = false;
    bool m_updateApplyBusy = false;
    bool m_skipSaveSettingsOnClose = false;
    ReleaseUpdateInfo m_pendingUpdateInfo;
    QAction *m_updateBannerAction = nullptr;
    QTimer *m_updateBannerHideTimer = nullptr;
    QTimer *m_messageHideTimer = nullptr;
    QPointer<QDialog> m_activeTopDialog;
    std::function<void()> m_beforeRelaunch;
    std::function<void()> m_afterRelaunchFailed;
};
