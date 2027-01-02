#pragma once

#include "maintenancedb.h"
#include "maintenanceengine.h"

#include <QColor>
#include <QDateTime>
#include <QHash>
#include <QPointer>
#include <QVector>
#include <QWidget>

#include <KMessageWidget>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

class KConfigGroup;
class QAbstractButton;
class QButtonGroup;
class QCheckBox;
class QComboBox;
class QFrame;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QSplitter;
class QStackedWidget;
class QTabWidget;
class QTextEdit;
class QThread;
class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

class MaintenancePanel : public QWidget
{
    Q_OBJECT

public:
    struct PaletteColors {
        QColor normal;
        QColor positive;
        QColor warning;
        QColor critical;
        QColor info;
        QColor muted;
        QColor brandAccent;
    };

    explicit MaintenancePanel(const PaletteColors &colors, QWidget *parent = nullptr);
    ~MaintenancePanel() override;

    void loadSettings(const KConfigGroup &group);
    void saveSettings(KConfigGroup &group) const;
    void retranslateUi();
    void ensureSystemInfoLoaded();
    void refreshSystemInfo();
    void focusSearch();
    void collapseDetails();

    bool isRunning() const { return m_running; }
    void stopIfRunning(bool force = false);

signals:
    void statusBannerRequested(KMessageWidget::MessageType type, const QString &text, bool closable);
    void notificationRequested(const QString &title, const QString &body);
    void sudoPasswordRequested(const QString &actionDescription, QString *passwordOut, bool *acceptedOut);
    void loadingStateChanged(bool active, const QString &subtitle);

private slots:
    void onModeChanged();
    void onOptionChanged();
    void onRunClicked();
    void onStopClicked();

    // Results sub-tab (collapsible sections with log-output aesthetic)
    void onResultsFilterChanged();
    void onResultsSelectionChanged();
    void onResultsContextMenu(const QPoint &pos);
    void onExcludeSelectedClicked();
    void onCopyResultLineClicked();
    void onCopyAllResultsClicked();

    // Dedicated Maintenance Logs sub-tab
    void onMaintLogFilterChanged();
    void onMaintLogExportClicked();
    void onMaintLogCopyClicked();
    void onMaintLogClearClicked();

    // Exclusions sub-tab
    void onExclFilterChanged();
    void onExclSelectionChanged();
    void onExclItemChanged(QTreeWidgetItem *item, int column);
    void onExclContextMenu(const QPoint &pos);
    void onRemoveExclusionClicked();
    void onBackupExclusionsClicked();
    void onRestoreExclusionsClicked();
    void onResetDefaultsClicked();

private:
    struct ResultRow {
        enum Kind {
            Section = 0,
            Entry = 1,
            Detail = 2,
        };
        Kind kind = Entry;
        MaintenanceLevel level = MaintenanceLevel::Info;
        QString section;
        QString text;
        QString rawText;
        ExclusionScope exclusionScope = ExclusionScope::Check;
        bool excludable = false;
        QString matchedExclusionId;
        int parentSectionIdx = -1;
        int parentEntryIdx = -1;
    };

    struct MaintLogEntry {
        QDateTime timestamp;
        QString timeText;
        MaintenanceLogLevel level = MaintenanceLogLevel::Info;
        QString message;
    };

    void buildUi();
    QWidget *buildLeftPanel();
    void refreshSystemInfoCard();
    QWidget *buildResultsSubPage();
    QWidget *buildLogsSubPage();
    QWidget *buildExclusionsSubPage();

    MaintenanceMode currentMode() const;
    void setMode(MaintenanceMode mode);
    void clearAllOptions();
    void updateModeUi();
    void updateOptionStates();
    void setRunningUi(bool running);
    void resetResults();
    void setStatusHeader(const QColor &color, const QString &title, const QString &subtitle);
    void updateSummaryPills();

    void handleSectionAdded(const QString &title);
    void handleSectionReplaced(const QString &title);
    void handleEntryAdded(const MaintenanceResultEntry &entry);
    void handleDetailAdded(const QString &text,
                           const QString &rawText,
                           ExclusionScope scope,
                           bool excludable,
                           const QString &matchedExclusionId);
    void handleRunFinished(const MaintenanceSummary &summary);

    // Results rendering & selection (collapsible sections)
    bool resultRowMatchesFilter(const ResultRow &row) const;
    void applyResultsWrapMode(bool wrap);
    void renderResultsView();
    QTreeWidgetItem *createResultTreeItem(int rowIndex, QTreeWidgetItem *parentItem);
    void refreshSectionHeaderItem(QTreeWidgetItem *secItem, int secRowIdx);
    int selectedResultRowIndex() const;
    QVector<int> selectedResultRowIndices() const;
    QVector<int> collectExcludableRowIndices(int selectedIdx) const;
    QVector<int> collectSelectedExcludableRowIndices() const;
    QString formatVisibleResultsAsText() const;
    void updateResultsButtons();
    void rebuildResultsFromBaseline(const QString &recordNewRuleId = QString());

    // Maintenance dedicated logs
    static QString stripRedundantLogTag(const QString &msg);
    void appendMaintLog(MaintenanceLogLevel level, const QString &message);
    bool maintLogMatchesFilter(const MaintLogEntry &entry) const;
    void appendFormattedMaintLog(const MaintLogEntry &entry, bool autoScroll = true);
    void renderMaintLogs();
    void updateMaintLogFooterUi();
    void updateMaintLogFooter();

    // Exclusions sub-tab
    void populateExclusionsTree(const QString &preserveId = QString());
    void updateExclusionsTabTitle();
    void updateExclusionsDetails();
    void updateExclusionsButtons();
    const MaintenanceExclusion *selectedExclusion() const;

    // Fixed-chrome Breeze dialogs
    bool openExclusionDialog(const MaintenanceExclusion *initial,
                             const QStringList &sampleDisplayItems,
                             const QVector<MaintenanceLevel> &sampleLevels,
                             MaintenanceExclusion *resultOut);
    QVector<InstalledKernelInfo> selectKernelsForInitramfsDialog(
        const QVector<InstalledKernelInfo> &availableKernels);
    bool confirmAutoYesDialog();
    bool confirmStopDialog();
    bool confirmPromptDialog(const QString &question, bool defaultYes);
    bool confirmRemoveExclusionDialog(const MaintenanceExclusion &excl);
    bool confirmRestoreBackupDialog(const QString &filePath,
                                    const MaintenanceBackupInfo &info,
                                    bool *replaceExistingOut);
    bool confirmResetDefaultsDialog(bool *clearManualOut);

    QString modeLabel(MaintenanceMode mode) const;
    QString modeDescription(MaintenanceMode mode) const;
    QString runButtonText(MaintenanceMode mode) const;
    QString completionLabel(MaintenanceMode mode) const;
    QString scopeLabel(ExclusionScope scope) const;
    QString matchTypeLabel(ExclusionMatchType type) const;
    QColor levelColor(MaintenanceLevel level) const;
    static QString levelTag(MaintenanceLevel level);
    bool isSpanish() const;

    PaletteColors m_colors;
    MaintenanceDatabase m_db;
    QHash<QString, int> m_lastRunHits;

    // Layout & left sidebar
    QSplitter *m_splitter = nullptr;
    QGroupBox *m_systemBox = nullptr;
    QLabel *m_sysRowHost = nullptr;
    QLabel *m_sysRowKernel = nullptr;
    QLabel *m_sysRowSession = nullptr;
    QLabel *m_sysRowCpu = nullptr;
    QLabel *m_sysRowGpu = nullptr;
    QLabel *m_sysRowMemory = nullptr;
    QLabel *m_sysRowRoot = nullptr;
    QLabel *m_sysRowPackages = nullptr;
    QLabel *m_sysRowUptime = nullptr;
    QGroupBox *m_modeBox = nullptr;
    QButtonGroup *m_modeGroup = nullptr;
    QRadioButton *m_modeRadios[6] = {};
    QGroupBox *m_optionsBox = nullptr;
    QCheckBox *m_optDeep = nullptr;
    QCheckBox *m_optDryRun = nullptr;
    QCheckBox *m_optYes = nullptr;
    QCheckBox *m_optNoSudo = nullptr;
    QCheckBox *m_optShowExcluded = nullptr;
    QCheckBox *m_optVerbose = nullptr;
    QPushButton *m_runButton = nullptr;
    QPushButton *m_stopButton = nullptr;

    // Right status header
    QFrame *m_statusCard = nullptr;
    QFrame *m_statusTitlePill = nullptr;
    QLabel *m_statusTitleLabel = nullptr;
    QLabel *m_statusSubtitleLabel = nullptr;
    QLabel *m_summaryMetaLabel = nullptr;
    QLabel *m_pillOk = nullptr;
    QLabel *m_pillWarn = nullptr;
    QLabel *m_pillCrit = nullptr;
    QLabel *m_pillExcluded = nullptr;

    // Right sub-tabs: Results | Logs | Exclusions
    QTabWidget *m_subTabs = nullptr;

    // Results sub-tab (collapsible tree with log-output look)
    QLineEdit *m_resultsSearchEdit = nullptr;
    QComboBox *m_resultsLevelFilter = nullptr;
    QCheckBox *m_resultsWrapCheck = nullptr;
    QStackedWidget *m_resultsStack = nullptr;
    QLabel *m_resultsEmptyTitle = nullptr;
    QLabel *m_resultsEmptySub = nullptr;
    QTreeWidget *m_resultsTree = nullptr;
    QTreeWidgetItem *m_currentSectionItem = nullptr;
    QTreeWidgetItem *m_currentEntryItem = nullptr;
    int m_currentSectionRowIdx = -1;
    int m_currentEntryRowIdx = -1;
    QLabel *m_resultsHintLabel = nullptr;
    QPushButton *m_copyResultBtn = nullptr;
    QPushButton *m_excludeSelectedBtn = nullptr;
    QVector<ResultRow> m_resultRows;
    QString m_currentSectionName;
    MaintenanceLevel m_lastEntryLevel = MaintenanceLevel::Info;

    // Dedicated Maintenance Logs sub-tab
    QLineEdit *m_maintLogSearchEdit = nullptr;
    QComboBox *m_maintLogLevelFilter = nullptr;
    QCheckBox *m_maintLogWrapCheck = nullptr;
    QTextEdit *m_maintLogView = nullptr;
    QLabel *m_maintLogCountLabel = nullptr;
    QPushButton *m_maintLogExportBtn = nullptr;
    QPushButton *m_maintLogCopyBtn = nullptr;
    QPushButton *m_maintLogClearBtn = nullptr;
    QVector<MaintLogEntry> m_maintLogs;
    int m_maintLogShownCount = 0;
    int m_currentRunLogStartIdx = 0;

    // Exclusions sub-tab
    QLineEdit *m_exclSearchEdit = nullptr;
    QComboBox *m_exclScopeFilter = nullptr;
    QComboBox *m_exclStateFilter = nullptr;
    QTreeWidget *m_exclTree = nullptr;
    QFrame *m_exclDetailsCard = nullptr;
    QAbstractButton *m_exclDetailsToggleBtn = nullptr;
    QLabel *m_exclDetailsToggleIcon = nullptr;
    QLabel *m_exclDetailsToggleText = nullptr;
    QLabel *m_exclDetailsSummary = nullptr;
    QWidget *m_exclDetailsBody = nullptr;
    bool m_exclDetailsExpanded = false;
    QLabel *m_exclDetailsReason = nullptr;
    QLabel *m_exclPillMatch = nullptr;
    QLabel *m_exclPillScope = nullptr;
    QLabel *m_exclPillSource = nullptr;
    QLabel *m_exclPillHost = nullptr;
    QLabel *m_exclPillStats = nullptr;
    QLabel *m_exclContentHeader = nullptr;
    QTextEdit *m_exclContentView = nullptr;
    QLabel *m_exclDbPathLabel = nullptr;
    QLabel *m_exclSummaryLabel = nullptr;
    QPushButton *m_exclBackupBtn = nullptr;
    QPushButton *m_exclRestoreBtn = nullptr;
    QPushButton *m_exclResetBtn = nullptr;
    QPushButton *m_exclRemoveBtn = nullptr;

    // Runtime state
    MaintenanceSummary m_summary;
    QString m_lastCompletedTime;
    QVector<ResultRow> m_baselineResultRows;
    MaintenanceSummary m_baselineSummary;
    MaintenanceMode m_activeMode = MaintenanceMode::Check;
    bool m_running = false;
    bool m_emittedLoading = false;
    bool m_updatingExclTree = false;
    bool m_dbLoaded = false;
    bool m_sysInfoLoaded = false;
    struct PromptWakeup {
        std::mutex mtx;
        std::condition_variable cv;
    };

    QTimer *m_filterRenderTimer = nullptr;
    QPointer<QThread> m_workerThread;
    std::shared_ptr<std::atomic_bool> m_cancelFlag;
    std::shared_ptr<PromptWakeup> m_promptWakeup;
};
