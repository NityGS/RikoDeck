#pragma once

#include "runitserviceengine.h"

#include <QColor>
#include <QHash>
#include <QIcon>
#include <QPointer>
#include <QVector>
#include <QWidget>

#include <KMessageWidget>

class QCheckBox;
class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;
class QStackedWidget;
class QTabWidget;
class QTextEdit;
class QThread;
class QTreeWidget;
class QTreeWidgetItem;

class RunitServicesPanel : public QWidget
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

    explicit RunitServicesPanel(const PaletteColors &colors, QWidget *parent = nullptr);
    ~RunitServicesPanel() override;

    void retranslateUi();
    void ensureLoaded();
    void refreshIfLoaded();
    void focusSearch();
    void collapseDetails();
    void setHideTemplates(bool hide);
    void setAllowProtectedServices(bool allow);
    void setSkipConfirmDialogs(bool skip);

    bool isBusy() const { return m_busy; }
    void stopWorkers();

protected:
    void resizeEvent(QResizeEvent *event) override;

signals:
    void statusBannerRequested(KMessageWidget::MessageType type, const QString &text, bool closable);
    void notificationRequested(const QString &title, const QString &body);
    void sudoPasswordRequested(const QString &actionDescription, QString *passwordOut, bool *acceptedOut);
    void activityLogRequested(int level, const QString &category, const QString &message);
    void loadingStateChanged(bool active, const QString &subtitle);
    void alertsCountChanged(int alertCount);

private slots:
    void onRefreshClicked();
    void onVerifySvStatusClicked();
    void onFilterChanged();
    void onSelectionChanged();
    void onContextMenuRequested(const QPoint &pos);
    void onDetailsToggleClicked();
    void onLogFilterChanged();
    void onReloadLogsClicked();
    void onLoadLogsWithSudoClicked();
    void onSaveLogsClicked();
    void onOpenFolderClicked();

    void onStartClicked();
    void onStopClicked();
    void onRestartClicked();
    void onReloadClicked();
    void onEnableClicked();
    void onDisableClicked();
    void onToggleDownFlagClicked();
    void onRemoveBrokenSymlinkClicked();

private:
    void buildUi();
    void startScan(bool resolveXbpsOwners);
    void populateTree(const QString &preserveName = QString());
    void updateStatusSummary();
    void updateActionButtons();
    void updateDetailsPanel();
    void updateDetailsTabsHeight();
    void loadLogsForCurrentService(bool withSudo);
    void renderServiceLogs();
    void runServiceAction(RunitAction action);
    bool confirmActionDialog(RunitAction action,
                             const RunitServiceInfo &svc,
                             const QVector<RunitServiceIssue> &extraWarnings);
    const RunitServiceInfo *selectedService() const;
    QStringList enabledServiceNames() const;
    void setBusy(bool busy);

    PaletteColors m_colors;
    RunitServiceEngine m_engine;
    QVector<RunitServiceInfo> m_services;
    QHash<QString, RunitSvStatusEntry> m_svStatusCache;

    bool m_loaded = false;
    bool m_busy = false;
    bool m_hideTemplates = true;
    bool m_allowProtectedServices = false;
    bool m_skipConfirmDialogs = false;
    bool m_detailsExpanded = false;
    bool m_hasEverVerifiedSv = false;
    bool m_emittedLoading = false;
    quint64 m_scanGeneration = 0;
    quint64 m_logGeneration = 0;

    QString m_currentLogSource;
    QString m_currentLogError;
    bool m_currentLogPermDenied = false;
    QStringList m_currentLogLines;
    QString m_currentLogServiceName;

    QPointer<QThread> m_workerThread;
    QPointer<QThread> m_logThread;
    QVector<QPointer<QThread>> m_activeThreads;

    // Status header
    QFrame *m_titlePill = nullptr;
    QLabel *m_titleLabel = nullptr;
    QLabel *m_subtitleLabel = nullptr;
    QLabel *m_pillRunning = nullptr;
    QLabel *m_pillEnabled = nullptr;
    QLabel *m_pillDisabled = nullptr;
    QLabel *m_pillAlerts = nullptr;

    // Filter bar
    QLineEdit *m_searchEdit = nullptr;
    QComboBox *m_filterCombo = nullptr;
    QPushButton *m_refreshBtn = nullptr;
    QPushButton *m_verifySvBtn = nullptr;

    // Main stack + table
    QStackedWidget *m_stack = nullptr;
    QLabel *m_emptyTitleLabel = nullptr;
    QLabel *m_emptySubLabel = nullptr;
    QTreeWidget *m_tree = nullptr;

    // Collapsible details card
    QFrame *m_detailsCard = nullptr;
    QLabel *m_detailsToggleIcon = nullptr;
    QLabel *m_detailsToggleText = nullptr;
    QLabel *m_detailsSummaryLabel = nullptr;
    QWidget *m_detailsBody = nullptr;
    QTabWidget *m_detailsTabs = nullptr;
    bool m_detailsResizePending = false;

    // Details sub-tab 0: Overview
    QWidget *m_scriptsPage = nullptr;
    QLabel *m_detailMetaLabel = nullptr;
    QFrame *m_detailDefBox = nullptr;
    QLabel *m_detailDefLabel = nullptr;
    QFrame *m_detailLiveBox = nullptr;
    QLabel *m_detailLiveIcon = nullptr;
    QLabel *m_detailLiveLabel = nullptr;
    QFrame *m_detailProtectedBox = nullptr;
    QLabel *m_detailProtectedIcon = nullptr;
    QLabel *m_detailProtectedLabel = nullptr;
    QLabel *m_detailIssuesLabel = nullptr;
    QPushButton *m_openFolderBtn = nullptr;
    QPushButton *m_reloadBtn = nullptr;
    QPushButton *m_toggleDownBtn = nullptr;
    QPushButton *m_removeBrokenBtn = nullptr;

    // Details sub-tab 1: Service Logs
    QLineEdit *m_logFilterEdit = nullptr;
    QCheckBox *m_logWrapCheck = nullptr;
    QPushButton *m_logReloadBtn = nullptr;
    QPushButton *m_logSudoBtn = nullptr;
    QPushButton *m_logSaveBtn = nullptr;
    QTextEdit *m_logView = nullptr;
    QLabel *m_logFooterLabel = nullptr;

    // Footer action bar
    QLabel *m_footerCountLabel = nullptr;
    QPushButton *m_startBtn = nullptr;
    QPushButton *m_stopBtn = nullptr;
    QPushButton *m_restartBtn = nullptr;
    QPushButton *m_enableBtn = nullptr;
    QPushButton *m_disableBtn = nullptr;
};
