#include "mainwindow.h"

#include "desktopappscanner.h"
#include "kderefreshengine.h"
#include "maintenancepanel.h"
#include "runitservicespanel.h"
#include "translationengine.h"
#include "uihelpers.h"
#include "uisound.h"
#include "xbpscatalogmodel.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFrame>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHoverEvent>
#include <QIcon>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLayout>
#include <QLibraryInfo>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTabBar>
#include <QTabWidget>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QThread>
#include <QTime>
#include <QTimer>
#include <QTranslator>
#include <QTreeView>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>

#include <KColorScheme>
#include <KConfigGroup>
#include <KNotification>
#include <KPasswordDialog>
#include <KSharedConfig>

#include <algorithm>
#include <utility>

using namespace NexoidUi;

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(tr("Nexoid"));
    const QIcon appIcon = QApplication::windowIcon();
    setWindowIcon(appIcon.isNull()
                      ? QIcon::fromTheme(QStringLiteral("nexoid"),
                                         QIcon::fromTheme(QStringLiteral("edit-clear")))
                      : appIcon);
    int minMainW = 1120;
    int minMainH = 660;
    int defaultW = 1551;
    int defaultH = 871;
    if (QScreen *scr = QGuiApplication::primaryScreen()) {
        const QRect avail = scr->availableGeometry();
        minMainW = qMin(minMainW, qMax(860, static_cast<int>(avail.width() * 0.85)));
        minMainH = qMin(minMainH, qMax(540, static_cast<int>(avail.height() * 0.80)));
        defaultW = qMin(defaultW, qMax(minMainW, static_cast<int>(avail.width() * 0.90)));
        defaultH = qMin(defaultH, qMax(minMainH, static_cast<int>(avail.height() * 0.85)));
    }
    setMinimumSize(minMainW, minMainH);
    m_normalWindowSize = QSize(defaultW, defaultH);
    resize(m_normalWindowSize);

    m_sessionStartTime = QDateTime::currentDateTime();
    initializeColors();
    m_textEditorIcon = QIcon::fromTheme(QStringLiteral("document-open"));
    m_browserIcon = QIcon::fromTheme(QStringLiteral("internet-web-browser"));
    buildUi();
    buildShortcuts();
    loadSettings();
    m_nexoidXbpsHistory = XbpsInstallHistory::load();
    if (m_xbpsModel) {
        m_xbpsModel->setNexoidInstalledRecords(m_nexoidXbpsHistory);
    }
    setupAutoRefreshTimer();
    logSessionBanner();

    // Defer default-app MIME/icon probes and full app/orphan scan until right after first paint.
    QTimer::singleShot(0, this, [this]() {
        rescanAll();
        QTimer::singleShot(40, this, [this]() {
            detectDefaultTextEditor();
            detectDefaultBrowser();
            refreshDefaultAppButtonLabels();
        });
        if (!m_welcomeShown) {
            showWelcomeDialog();
        }
    });

    // Automatic background check for newer Nexoid releases (skipped in headless/offscreen mode).
    if (m_autoCheckUpdates
        && QGuiApplication::platformName() != QLatin1String("offscreen")
        && (!qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") || !qEnvironmentVariableIsEmpty("DISPLAY"))) {
        QTimer::singleShot(2500, this, [this]() { checkForUpdates(false); });
    }
}

MainWindow::~MainWindow()
{
    hideCategoryTabMenu();
    stopRescanWorker();
    stopSizeWorker();
    stopXbpsCatalogWorker();
    stopTrackedWorkers();
}

void MainWindow::trackWorkerThread(QThread *worker)
{
    if (!worker) {
        return;
    }
    m_trackedWorkers.append(worker);
    connect(worker, &QThread::finished, this, [this, worker]() {
        m_trackedWorkers.removeAll(worker);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
}

void MainWindow::stopTrackedWorkers()
{
    for (const QPointer<QThread> &t : std::as_const(m_trackedWorkers)) {
        if (t && t->isRunning()) {
            t->wait(2500);
        }
    }
    m_trackedWorkers.clear();
}

void MainWindow::refreshDefaultAppButtonLabels()
{
    const QString openFileLabel = m_textEditorName.isEmpty()
        ? tr("Open File")
        : tr("Open in %1").arg(m_textEditorName);
    const QString openFileTip = m_textEditorName.isEmpty()
        ? tr("Open this text file in your default editor")
        : tr("Open this text file in %1").arg(m_textEditorName);
    if (m_openFileButton) {
        m_openFileButton->setIcon(m_textEditorIcon);
        m_openFileButton->setText(openFileLabel);
        m_openFileButton->setToolTip(openFileTip);
    }
    if (m_orphanOpenFileButton) {
        m_orphanOpenFileButton->setIcon(m_textEditorIcon);
        m_orphanOpenFileButton->setText(openFileLabel);
        m_orphanOpenFileButton->setToolTip(openFileTip);
    }
    if (m_xbpsHomepageButton) {
        m_xbpsHomepageButton->setIcon(m_browserIcon);
        m_xbpsHomepageButton->setText(
            m_browserName.isEmpty()
                ? tr("Open Homepage Domain")
                : tr("Open Homepage Domain in %1").arg(m_browserName));
        m_xbpsHomepageButton->setToolTip(
            m_browserName.isEmpty()
                ? tr("Open the selected package's homepage in your web browser")
                : tr("Open the selected package's homepage in %1").arg(m_browserName));
    }
}

void MainWindow::setRelaunchHooks(std::function<void()> beforeRelaunch,
                                  std::function<void()> afterRelaunchFailed)
{
    m_beforeRelaunch = std::move(beforeRelaunch);
    m_afterRelaunchFailed = std::move(afterRelaunchFailed);
}

void MainWindow::initializeColors()
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const KColorScheme windowScheme(QPalette::Active, KColorScheme::Window);
    const bool schemeIsDark = windowScheme.background(KColorScheme::NormalBackground).color().lightness() < 128;

    if (schemeIsDark == dark) {
        m_normalColor = windowScheme.foreground(KColorScheme::NormalText).color();
        m_posColor = windowScheme.foreground(KColorScheme::PositiveText).color();
        m_warnColor = windowScheme.foreground(KColorScheme::NeutralText).color();
        m_critColor = windowScheme.foreground(KColorScheme::NegativeText).color();
        m_infoColor = windowScheme.foreground(KColorScheme::LinkText).color();
        m_mutedColor = windowScheme.foreground(KColorScheme::InactiveText).color();
    } else {
        // Non-KDE desktop where ~/.config/kdeglobals is absent/mismatched: derive crisp Breeze colors.
        m_normalColor = palette().color(QPalette::WindowText);
        m_posColor = dark ? QColor(QStringLiteral("#2ecc71")) : QColor(QStringLiteral("#27ae60"));
        m_warnColor = QColor(QStringLiteral("#f67400"));
        m_critColor = QColor(QStringLiteral("#da4453"));
        m_infoColor = dark ? QColor(QStringLiteral("#3daee9")) : QColor(QStringLiteral("#2980b9"));
        m_mutedColor = dark ? QColor(QStringLiteral("#9aa4ae")) : QColor(QStringLiteral("#55606c"));
    }

    // Nexoid warm golden-amber brand accent (paired with fixed Breeze blue UI controls).
    m_brandAccent = dark ? QColor(QStringLiteral("#f0a500")) : QColor(QStringLiteral("#b87200"));
}

void MainWindow::applyMutedPalette(QLabel *label) const
{
    QPalette pal = label->palette();
    pal.setColor(QPalette::WindowText, m_mutedColor);
    label->setPalette(pal);
}

void MainWindow::buildUi()
{
    auto *central = new QWidget(this);
    auto *centralLayout = new QVBoxLayout(central);
    centralLayout->setContentsMargins(12, 12, 12, 12);
    centralLayout->setSpacing(10);

    centralLayout->addWidget(buildBrandHeader());

    m_tabs = new QTabWidget(central);
    m_tabs->setFocusPolicy(Qt::NoFocus);
    m_tabs->tabBar()->setFocusPolicy(Qt::NoFocus);
    m_tabs->tabBar()->setMouseTracking(true);
    m_tabs->tabBar()->setAttribute(Qt::WA_Hover, true);
    m_tabs->tabBar()->installEventFilter(this);
    m_tabs->addTab(buildApplicationsCategoryPage(), tr("Applications"));
    m_tabs->addTab(buildCleanupCategoryPage(), tr("Cleanup"));
    m_tabs->addTab(buildSystemCategoryPage(), tr("System"));
    m_tabs->setTabToolTip(
        kTabApplications, tr("Manage installed launcher apps, browse and install Void Linux XBPS packages, and manage isolated AppImages."));
    m_tabs->setTabToolTip(
        kTabCleanup, tr("Run Void Linux + KDE Plasma maintenance diagnostics, cleanups, quick updates, and clean orphan leftovers."));
    m_tabs->setTabToolTip(
        kTabSystem, tr("Manage Void Linux runit services in /etc/sv and /var/service and inspect the chronological Nexoid session log."));
    connect(m_tabs, &QTabWidget::currentChanged, this, &MainWindow::onTabChanged);
    applyTabTheme();
    centralLayout->addWidget(m_tabs, 1);

    m_messageWidget = new KMessageWidget(central);
    m_messageWidget->setWordWrap(true);
    m_messageWidget->setCloseButtonVisible(true);
    m_messageWidget->hide();
    centralLayout->addWidget(m_messageWidget);

    m_updateBannerHideTimer = new QTimer(this);
    m_updateBannerHideTimer->setSingleShot(true);
    connect(m_updateBannerHideTimer, &QTimer::timeout, this, [this]() {
        if (m_messageWidget && m_updateBannerAction
            && m_messageWidget->actions().contains(m_updateBannerAction)) {
            m_messageWidget->animatedHide();
        }
    });

    m_messageHideTimer = new QTimer(this);
    m_messageHideTimer->setSingleShot(true);
    connect(m_messageHideTimer, &QTimer::timeout, this, [this]() {
        if (m_messageWidget && m_messageWidget->isVisible()
            && (!m_updateBannerAction || !m_messageWidget->actions().contains(m_updateBannerAction))) {
            m_messageWidget->animatedHide();
        }
    });

    setCentralWidget(central);
    buildCategoryTabPopup();
    updateRescanButtonContext();

    m_windowLoadingOverlay = new LoadingOverlay(this);
    beginWindowLoading(QStringLiteral("rescan"), tr("Analyzing installed applications…"));
}

QWidget *MainWindow::buildBrandHeader()
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QColor cardBackground(dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4"));
    const QColor cardBorder(dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2"));
    const QColor accentColor = m_brandAccent;

    auto *brandHeader = new QFrame(this);
    brandHeader->setObjectName(QStringLiteral("brandHeader"));
    brandHeader->setFixedHeight(78);
    brandHeader->setStyleSheet(
        QStringLiteral("QFrame#brandHeader {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(cardBackground.name(), cardBorder.name()));

    auto *brandLayout = new QHBoxLayout(brandHeader);
    brandLayout->setContentsMargins(14, 0, 14, 0);
    brandLayout->setSpacing(12);

    auto *iconLabel = new QLabel(brandHeader);
    iconLabel->setFixedSize(62, 62);
    QIcon brandIcon = QIcon::fromTheme(QStringLiteral("nexoid-brand"));
    if (brandIcon.isNull()) {
        brandIcon = QApplication::windowIcon();
    }
    iconLabel->setPixmap(brandIcon.pixmap(QSize(62, 62), devicePixelRatioF()));
    brandLayout->addWidget(iconLabel, 0, Qt::AlignVCenter);

    auto *titleColumn = new QVBoxLayout();
    titleColumn->setContentsMargins(0, 0, 0, 0);
    titleColumn->setSpacing(2);
    titleColumn->addStretch();

    auto *titleRow = new QHBoxLayout();
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(10);

    auto *titleLabel = new QLabel(
        QStringLiteral("Nexoid"),
        brandHeader);
    titleLabel->setFont(brandWordmarkFont(1.75));
    titleRow->addWidget(titleLabel, 0, Qt::AlignVCenter);

    auto *versionBadge = new QLabel(QStringLiteral("v") + QCoreApplication::applicationVersion(), brandHeader);
    QFont badgeFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    badgeFont.setBold(true);
    badgeFont.setPointSize(8);
    versionBadge->setFont(badgeFont);
    versionBadge->setStyleSheet(
        QStringLiteral("background-color: rgba(%1, %2, %3, 38);"
                       " color: %4;"
                       " border: 1px solid rgba(%1, %2, %3, 145);"
                       " padding: 2px 9px;"
                       " border-radius: 9px;")
            .arg(accentColor.red())
            .arg(accentColor.green())
            .arg(accentColor.blue())
            .arg(accentColor.name()));
    titleRow->addWidget(versionBadge, 0, Qt::AlignVCenter);
    titleRow->addStretch();
    titleColumn->addLayout(titleRow);

    m_brandSubtitleLabel = new QLabel(tr("Multi-purpose tool for Void Linux with KDE Plasma"), brandHeader);
    QFont subtitleFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    subtitleFont.setPointSize(9);
    m_brandSubtitleLabel->setFont(subtitleFont);
    applyMutedPalette(m_brandSubtitleLabel);
    titleColumn->addWidget(m_brandSubtitleLabel);
    titleColumn->addStretch();

    brandLayout->addLayout(titleColumn, 1);

    m_rescanButton = new QPushButton(QIcon::fromTheme(QStringLiteral("view-refresh")),
                                     tr("Analyze && Refresh"),
                                     brandHeader);
    m_rescanButton->setMinimumHeight(32);
    m_rescanButton->setToolTip(
        tr("Live-analyze all installed KDE launcher apps, inspect config/cache/data contents, sizes, and running processes (F5)"));
    connect(m_rescanButton, &QPushButton::clicked, this, &MainWindow::onRescanClicked);
    brandLayout->addWidget(m_rescanButton, 0, Qt::AlignVCenter);

    m_settingsButton = new QPushButton(QIcon::fromTheme(QStringLiteral("configure")),
                                       tr("Settings"),
                                       brandHeader);
    m_settingsButton->setMinimumHeight(32);
    m_settingsButton->setAutoDefault(false);
    m_settingsButton->setToolTip(tr("Open Nexoid settings (Ctrl+,)"));
    connect(m_settingsButton, &QPushButton::clicked, this, &MainWindow::onSettings);
    brandLayout->addWidget(m_settingsButton, 0, Qt::AlignVCenter);

    m_aboutButton = new QPushButton(QIcon::fromTheme(QStringLiteral("help-about")),
                                    tr("About this project"),
                                    brandHeader);
    m_aboutButton->setMinimumHeight(32);
    m_aboutButton->setAutoDefault(false);
    m_aboutButton->setToolTip(tr("About Nexoid"));
    connect(m_aboutButton, &QPushButton::clicked, this, &MainWindow::onAbout);
    brandLayout->addWidget(m_aboutButton, 0, Qt::AlignVCenter);

    return brandHeader;
}

QWidget *MainWindow::buildLeftPanel()
{
    auto *panel = new QWidget;
    panel->setMinimumWidth(306);
    auto *content = new QVBoxLayout(panel);
    content->setContentsMargins(0, 0, 4, 0);
    content->setSpacing(10);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QColor cardBackground(dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4"));
    const QColor cardBorder(dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2"));

    const QString groupCardStyle =
        QStringLiteral("QGroupBox#appsCard, QGroupBox#optionsCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px;"
                       " margin-top: 10px;"
                       " padding-top: 8px;"
                       " font-weight: 600;"
                       "}"
                       "QGroupBox#appsCard::title, QGroupBox#optionsCard::title {"
                       " subcontrol-origin: margin;"
                       " subcontrol-position: top left;"
                       " left: 12px;"
                       " padding: 0 6px;"
                       "}"
                       "QGroupBox#optionsCard QCheckBox {"
                       " font-weight: normal;"
                       " background: transparent;"
                       "}"
                       "QGroupBox#optionsCard QCheckBox:disabled {"
                       " color: %3;"
                       "}")
            .arg(cardBackground.name(), cardBorder.name(), m_mutedColor.name());

    // ---- Installed Apps card ----
    m_appsBox = new QGroupBox(QString(), panel);
    m_appsBox->setObjectName(QStringLiteral("appsCard"));
    m_appsBox->setStyleSheet(groupCardStyle);

    const QString winBg = palette().color(QPalette::Window).name();
    m_appsTitleLabel = new QLabel(m_appsBox);
    m_appsTitleLabel->setObjectName(QStringLiteral("appsCardTitle"));
    m_appsTitleLabel->setTextFormat(Qt::RichText);
    m_appsTitleLabel->setStyleSheet(
        QStringLiteral("QLabel#appsCardTitle {"
                       " background: qlineargradient(x1:0, y1:0, x2:0, y2:1,"
                       "  stop:0 %1, stop:0.50 %1, stop:0.51 %2, stop:1 %2);"
                       " color: %3;"
                       " font-weight: 600;"
                       " padding: 0 6px; }")
            .arg(winBg, cardBackground.name(), m_normalColor.name()));
    m_appsTitleLabel->setText(tr("Installed Apps"));
    m_appsTitleLabel->adjustSize();
    m_appsTitleLabel->move(12, qMax(0, 10 - m_appsTitleLabel->height() / 2));
    m_appsTitleLabel->raise();

    auto *appsLayout = new QVBoxLayout(m_appsBox);
    appsLayout->setContentsMargins(10, 12, 10, 10);
    appsLayout->setSpacing(6);

    auto *filterRow = new QHBoxLayout();
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(6);

    m_searchEdit = new QLineEdit(m_appsBox);
    m_searchEdit->setPlaceholderText(tr("Filter apps…"));
    m_searchEdit->setClearButtonEnabled(true);
    addBreezeSearchIcon(m_searchEdit);
    connect(m_searchEdit, &QLineEdit::textChanged, this, &MainWindow::onFilterChanged);
    filterRow->addWidget(m_searchEdit, 1);

    m_originFilter = new QComboBox(m_appsBox);
    m_originFilter->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_originFilter->addItem(tr("All"), QStringLiteral("all"));
    m_originFilter->addItem(tr("Flatpak"), QStringLiteral("flatpak"));
    m_originFilter->addItem(tr("XBPS"), QStringLiteral("native"));
    m_originFilter->addItem(tr("AppImage"), QStringLiteral("appimage"));
    m_originFilter->addItem(tr("Hosted"), QStringLiteral("hosted"));
    m_originFilter->addItem(tr("Local"), QStringLiteral("local"));
    m_originFilter->setToolTip(tr("Filter applications by installation source"));
    connect(m_originFilter, &QComboBox::currentIndexChanged, this, &MainWindow::onFilterChanged);
    filterRow->addWidget(m_originFilter, 0);

    m_appSortButton = new CenteredIconPushButton(
        QIcon::fromTheme(QStringLiteral("view-sort-descending"),
                         QIcon::fromTheme(QStringLiteral("view-sort"))),
        QString(),
        m_appsBox);
    m_appSortButton->setCheckable(true);
    m_appSortButton->setChecked(false);
    m_appSortButton->setFocusPolicy(Qt::NoFocus);
    m_appSortButton->setIconSize(QSize(16, 16));
    const int sortBtnH = qMax(28, m_originFilter->sizeHint().height());
    m_appSortButton->setFixedSize(sortBtnH, sortBtnH);
    connect(m_appSortButton, &QPushButton::toggled, this, [this](bool bySize) {
        m_sortAppsBySize = bySize;
        updateAppSortButtonUi();
        rebuildAppList();
    });
    updateAppSortButtonUi();
    filterRow->addWidget(m_appSortButton, 0);

    appsLayout->addLayout(filterRow);

    const QString baseBg = palette().color(QPalette::Base).name();
    const QColor accent = palette().color(QPalette::Highlight);
    const QString fgCol = palette().color(QPalette::WindowText).name();

    m_appList = new QListWidget(m_appsBox);
    m_appList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_appList->setUniformItemSizes(true);
    m_appList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_appList->setAccessibleName(tr("Installed KDE launcher applications"));
    m_appList->setItemDelegate(new AppListDelegate(m_mutedColor, m_posColor, m_warnColor, m_critColor, m_appList));
    m_appList->setStyleSheet(
        QStringLiteral(
            "QListWidget {"
            "  background-color: %1;"
            "  border: 1px solid %2;"
            "  border-radius: 5px;"
            "  padding: 6px 4px;"
            "  outline: none;"
            "  selection-background-color: rgba(%3, %4, %5, 80);"
            "  selection-color: %6;"
            "}"
            "QListWidget:focus { border: 1px solid %2; }")
            .arg(baseBg, cardBorder.name())
            .arg(accent.red())
            .arg(accent.green())
            .arg(accent.blue())
            .arg(fgCol)
        + buildBreezeScrollbarCss(QString(), accent, false, 26, 3));
    connect(m_appList, &QListWidget::currentItemChanged, this, &MainWindow::onSelectedAppChanged);
    appsLayout->addWidget(m_appList, 1);

    content->addWidget(m_appsBox, 1);

    // ---- Options card ----
    m_optionsBox = new QGroupBox(tr("Options"), panel);
    m_optionsBox->setObjectName(QStringLiteral("optionsCard"));
    m_optionsBox->setStyleSheet(groupCardStyle);
    auto *optionsLayout = new QVBoxLayout(m_optionsBox);
    optionsLayout->setContentsMargins(10, 6, 10, 10);
    optionsLayout->setSpacing(4);

    m_optCreateBackup = new QCheckBox(tr("Create .tar.zst backup before reset"), m_optionsBox);
    m_optCreateBackup->setToolTip(
        tr("Archive selected items to ~/Documents/AppBackups before deleting them. Aborts reset if backup fails."));
    optionsLayout->addWidget(m_optCreateBackup);

    m_optDeletePermanent = new QCheckBox(tr("Delete permanently (skip Trash)"), m_optionsBox);
    m_optDeletePermanent->setToolTip(
        tr("Permanently remove files instead of moving them to Trash. Enable \"Always delete permanently\" in Settings to keep this active on every launch."));
    connect(m_optDeletePermanent, &QCheckBox::toggled, this, &MainWindow::onPermanentDeleteToggled);
    optionsLayout->addWidget(m_optDeletePermanent);

    content->addWidget(m_optionsBox);
    return panel;
}

QWidget *MainWindow::buildApplicationsCategoryPage()
{
    m_appsSubStack = new QStackedWidget(m_tabs);
    m_appsSubStack->addWidget(buildOverviewPage());
    m_appsSubStack->addWidget(buildXbpsInstallerPage());
    m_appsSubStack->addWidget(buildAppImagesPage());
    return m_appsSubStack;
}

QWidget *MainWindow::buildCleanupCategoryPage()
{
    m_cleanupSubStack = new QStackedWidget(m_tabs);
    m_cleanupSubStack->addWidget(buildMaintenancePage());
    m_cleanupSubStack->addWidget(buildOrphansPage());
    return m_cleanupSubStack;
}

QWidget *MainWindow::buildSystemCategoryPage()
{
    m_systemSubStack = new QStackedWidget(m_tabs);
    m_systemSubStack->addWidget(buildServicesPage());
    m_systemSubStack->addWidget(buildLogPage());
    return m_systemSubStack;
}

void MainWindow::buildCategoryTabPopup()
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#4a5158") : QStringLiteral("#aeb7c0");
    const QString fgCol = palette().color(QPalette::WindowText).name();

    m_tabPopupCard = new QFrame(this);
    m_tabPopupCard->setObjectName(QStringLiteral("tabButtonsPopupCard"));
    m_tabPopupCard->setStyleSheet(
        QStringLiteral(
            "QFrame#tabButtonsPopupCard {"
            "  background-color: %1;"
            "  border: 1px solid %2;"
            "  border-radius: 6px;"
            "}"
            "QFrame#tabButtonsPopupCard QPushButton {"
            "  background: transparent;"
            "  color: %3;"
            "  border: 1px solid transparent;"
            "  border-radius: 4px;"
            "  padding: 5px 12px;"
            "  text-align: left;"
            "  outline: none;"
            "}"
            "QFrame#tabButtonsPopupCard QPushButton:hover:!checked {"
            "  background-color: rgba(%4, %5, %6, 28);"
            "  border: 1px solid rgba(%4, %5, %6, 90);"
            "}"
            "QFrame#tabButtonsPopupCard QPushButton:checked {"
            "  background-color: rgba(%4, %5, %6, %7);"
            "  border: 1px solid rgba(%4, %5, %6, 175);"
            "}")
            .arg(cardBg, borderCol, fgCol)
            .arg(accent.red())
            .arg(accent.green())
            .arg(accent.blue())
            .arg(dark ? 48 : 36));

    auto *cardLayout = new QVBoxLayout(m_tabPopupCard);
    cardLayout->setContentsMargins(4, 4, 4, 4);
    cardLayout->setSpacing(3);

    QFont btnFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    btnFont.setWeight(QFont::DemiBold);

    for (int i = 0; i < 3; ++i) {
        auto *btn = new QPushButton(m_tabPopupCard);
        btn->setCheckable(true);
        btn->setAutoDefault(false);
        btn->setDefault(false);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setFont(btnFont);
        connect(btn, &QPushButton::clicked, this, [this, i]() {
            const int targetTab = m_activeTabMenuIdx;
            const int targetSub = m_tabPopupSubIndices[i];
            hideCategoryTabMenu();
            if (targetTab >= 0) {
                navigateTo(targetTab, targetSub);
            }
        });
        cardLayout->addWidget(btn);
        m_tabPopupButtons[i] = btn;
    }

    m_tabPopupCard->hide();
}

void MainWindow::hideCategoryTabMenu()
{
    if (!m_tabPopupVisible) {
        return;
    }
    m_tabPopupVisible = false;
    m_activeTabMenuIdx = -1;
    if (m_tabPopupCard) {
        m_tabPopupCard->hide();
    }
    if (qApp) {
        qApp->removeEventFilter(this);
    }
}

bool MainWindow::isPointInsideTabPopupHitbox(const QPoint &winPos) const
{
    if (!m_tabs || !m_tabPopupCard || m_activeTabMenuIdx < 0) {
        return false;
    }
    const QRect tabLocal = m_tabs->tabBar()->tabRect(m_activeTabMenuIdx);
    const QRect tabRect(m_tabs->tabBar()->mapTo(this, tabLocal.topLeft()), tabLocal.size());
    const QRect popupRect = m_tabPopupCard->geometry();

    const int seamLeft = qMin(tabRect.left(), popupRect.left());
    const int seamRight = qMax(tabRect.right(), popupRect.right());
    const QRect seamRect(QPoint(seamLeft, tabRect.bottom()),
                         QPoint(seamRight, popupRect.top()));

    return tabRect.adjusted(-1, -1, 1, 2).contains(winPos)
        || popupRect.adjusted(-2, -2, 2, 2).contains(winPos)
        || seamRect.contains(winPos);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    const QEvent::Type t = event->type();
    if (t != QEvent::MouseButtonPress && t != QEvent::MouseMove && t != QEvent::HoverMove
        && t != QEvent::HoverEnter && t != QEvent::Leave && t != QEvent::KeyPress
        && t != QEvent::WindowDeactivate && t != QEvent::Resize) {
        return QMainWindow::eventFilter(watched, event);
    }

    if (m_tabs && watched == m_tabs->tabBar()) {
        if (t == QEvent::Leave) {
            m_suppressedHoverTabIdx = -1;
        } else if (m_openTabMenuOnHover
                   && (t == QEvent::MouseMove || t == QEvent::HoverMove || t == QEvent::HoverEnter)
                   && isActiveWindow()
                   && !QApplication::activeModalWidget()) {
            const QPoint localPos = (t == QEvent::MouseMove)
                ? static_cast<const QMouseEvent *>(event)->position().toPoint()
                : static_cast<const QHoverEvent *>(event)->position().toPoint();
            const int idx = m_tabs->tabBar()->tabAt(localPos);
            if (idx != m_suppressedHoverTabIdx) {
                m_suppressedHoverTabIdx = -1;
            }
            if ((idx == kTabApplications || idx == kTabCleanup || idx == kTabSystem)
                && idx != m_suppressedHoverTabIdx) {
                if (!m_tabPopupVisible || m_activeTabMenuIdx != idx) {
                    showCategoryTabMenu(idx);
                }
                return false;
            }
        } else if (t == QEvent::MouseButtonPress) {
            const auto *me = static_cast<const QMouseEvent *>(event);
            if (me->button() != Qt::LeftButton && me->button() != Qt::RightButton) {
                return QMainWindow::eventFilter(watched, event);
            }
            const int idx = m_tabs->tabBar()->tabAt(me->pos());
            if (idx == kTabApplications || idx == kTabCleanup || idx == kTabSystem) {
                if (m_tabPopupVisible && m_activeTabMenuIdx == idx) {
                    m_suppressedHoverTabIdx = idx;
                    hideCategoryTabMenu();
                } else {
                    m_suppressedHoverTabIdx = -1;
                    showCategoryTabMenu(idx);
                }
                return true;
            }
            if (m_tabPopupVisible) {
                hideCategoryTabMenu();
            }
            return false;
        }
    }

    if (m_tabPopupVisible) {
        if (t == QEvent::MouseMove) {
            auto handleWindowMove = [this](const QPoint &winPos) {
                if (m_openTabMenuOnHover && m_tabs && isActiveWindow() && !QApplication::activeModalWidget()) {
                    const QPoint tabBarPos = m_tabs->tabBar()->mapFrom(this, winPos);
                    if (m_tabs->tabBar()->rect().contains(tabBarPos)) {
                        const int hoverIdx = m_tabs->tabBar()->tabAt(tabBarPos);
                        if (hoverIdx != m_suppressedHoverTabIdx) {
                            m_suppressedHoverTabIdx = -1;
                        }
                        if ((hoverIdx == kTabApplications || hoverIdx == kTabCleanup || hoverIdx == kTabSystem)
                            && hoverIdx != m_activeTabMenuIdx
                            && hoverIdx != m_suppressedHoverTabIdx) {
                            showCategoryTabMenu(hoverIdx);
                            return;
                        }
                    }
                }
                if (!isPointInsideTabPopupHitbox(winPos)) {
                    hideCategoryTabMenu();
                }
            };
            if (watched == windowHandle()) {
                handleWindowMove(static_cast<const QMouseEvent *>(event)->position().toPoint());
            } else if (watched && watched->isWidgetType()) {
                const auto *w = static_cast<const QWidget *>(watched);
                if (w == this || isAncestorOf(w)) {
                    handleWindowMove(w->mapTo(this, static_cast<const QMouseEvent *>(event)->position().toPoint()));
                }
            }
        } else if (t == QEvent::HoverMove && watched && watched->isWidgetType()) {
            const auto *w = static_cast<const QWidget *>(watched);
            if (w == this || isAncestorOf(w)) {
                const QPoint winPos = w->mapTo(this, static_cast<const QHoverEvent *>(event)->position().toPoint());
                if (!isPointInsideTabPopupHitbox(winPos)) {
                    hideCategoryTabMenu();
                }
            }
        } else if (t == QEvent::Leave) {
            if (watched == this || watched == windowHandle()) {
                m_suppressedHoverTabIdx = -1;
                hideCategoryTabMenu();
            }
        } else if (t == QEvent::KeyPress) {
            const auto *ke = static_cast<const QKeyEvent *>(event);
            if (ke->key() == Qt::Key_Escape) {
                hideCategoryTabMenu();
                return true;
            }
        } else if (t == QEvent::WindowDeactivate || t == QEvent::Resize) {
            if (watched == this) {
                m_suppressedHoverTabIdx = -1;
                hideCategoryTabMenu();
            }
        } else if (t == QEvent::MouseButtonPress) {
            // Skip QWindow (QWidgetWindow) delivery; handle only the real QWidget event.
            if (!watched || !watched->isWidgetType()) {
                return QMainWindow::eventFilter(watched, event);
            }
            const auto *w = static_cast<const QWidget *>(watched);
            const auto *me = static_cast<const QMouseEvent *>(event);
            const bool insidePopup = m_tabPopupCard
                && (w == m_tabPopupCard
                    || m_tabPopupCard->isAncestorOf(w)
                    || ((w == this || isAncestorOf(w))
                        && m_tabPopupCard->geometry().contains(w->mapTo(this, me->position().toPoint()))));
            if (!insidePopup) {
                hideCategoryTabMenu();
            }
        }
    }

    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::showCategoryTabMenu(int tabIndex)
{
    if (!m_tabs || !m_tabPopupCard
        || (tabIndex != kTabApplications && tabIndex != kTabCleanup && tabIndex != kTabSystem)) {
        return;
    }

    int count = 0;
    auto setChoice = [&](const QString &label, const QString &tip, int subIdx, bool active) {
        if (count >= 3 || !m_tabPopupButtons[count]) {
            return;
        }
        QPushButton *btn = m_tabPopupButtons[count];
        const QSignalBlocker blocker(btn);
        btn->setText(label);
        btn->setToolTip(tip);
        btn->setChecked(active);
        btn->setVisible(true);
        m_tabPopupSubIndices[count] = subIdx;
        ++count;
    };

    const bool tabIsCurrent = (m_tabs->currentIndex() == tabIndex);
    if (tabIndex == kTabApplications) {
        const int cur = m_appsSubStack ? m_appsSubStack->currentIndex() : 0;
        setChoice(tr("Installed", "apps_subtab"),
                  tr("Inspect installed launcher applications, manage their configs, caches, and data, reset settings, or cleanly uninstall them."),
                  kSubAppsInstalled,
                  tabIsCurrent && cur == kSubAppsInstalled);
        setChoice(tr("XBPS"),
                  tr("Browse configured Void Linux XBPS repositories, install packages with automatic dependency detection, sync repos, or remove installed packages cleanly."),
                  kSubAppsXbps,
                  tabIsCurrent && cur == kSubAppsXbps);
        setChoice(m_installedAppImages.isEmpty()
                      ? tr("AppImages")
                      : tr("AppImages (%1)").arg(m_installedAppImages.size()),
                  tr("Install AppImages into /nexoidappimg/<app>/ with desktop entries and isolated config/data folders, launch them, or replace them with newer versions."),
                  kSubAppsAppImages,
                  tabIsCurrent && cur == kSubAppsAppImages);
    } else if (tabIndex == kTabCleanup) {
        const int cur = m_cleanupSubStack ? m_cleanupSubStack->currentIndex() : 0;
        setChoice(tr("Maintenance"),
                  tr("Run Void Linux + KDE Plasma system diagnostics, log analysis, safe/deep cleanup, quick updates, and manage local exclusion rules."),
                  kSubCleanupMaintenance,
                  tabIsCurrent && cur == kSubCleanupMaintenance);
        setChoice(m_orphans.isEmpty()
                      ? tr("Orphan Leftovers")
                      : tr("Orphan Leftovers (%1)").arg(m_orphans.size()),
                  tr("Find and safely clean leftover configs, caches, data folders, and Flatpak overrides from uninstalled applications."),
                  kSubCleanupOrphans,
                  tabIsCurrent && cur == kSubCleanupOrphans);
    } else if (tabIndex == kTabSystem) {
        const int cur = m_systemSubStack ? m_systemSubStack->currentIndex() : 0;
        setChoice(m_runitAlertCount > 0
                      ? tr("Services (runit) · %1").arg(m_runitAlertCount)
                      : tr("Services (runit)"),
                  tr("Manage Void Linux runit services in /etc/sv and /var/service, view live /proc or sv status, inspect service files and socklog logs, and detect Plasma/Void service conflicts."),
                  kSubSystemServices,
                  tabIsCurrent && cur == kSubSystemServices);
        setChoice(tr("Session Log"),
                  tr("View the chronological log of scans, resets, cleanups, package installations, AppImage actions, uninstallations, and KDE desktop refreshes."),
                  kSubSystemLog,
                  tabIsCurrent && cur == kSubSystemLog);
    }

    for (int i = count; i < 3; ++i) {
        if (m_tabPopupButtons[i]) {
            m_tabPopupButtons[i]->hide();
        }
    }

    const QRect tabRect = m_tabs->tabBar()->tabRect(tabIndex);
    m_tabPopupCard->setMinimumWidth(qMax(160, tabRect.width()));
    if (QLayout *l = m_tabPopupCard->layout()) {
        l->invalidate();
        l->activate();
    }
    m_tabPopupCard->resize(m_tabPopupCard->sizeHint());

    const QPoint origin = m_tabs->tabBar()->mapTo(this, QPoint(tabRect.left(), tabRect.bottom() + 2));
    const int x = qBound(8, origin.x(), qMax(8, width() - m_tabPopupCard->width() - 8));
    m_tabPopupCard->move(x, origin.y());
    m_tabPopupCard->raise();
    m_tabPopupCard->show();

    m_activeTabMenuIdx = tabIndex;
    if (!m_tabPopupVisible) {
        m_tabPopupVisible = true;
        if (qApp) {
            qApp->installEventFilter(this);
        }
    }
}

void MainWindow::collapseAllDetailsPanels()
{
    if (m_detailsToggleButton && m_detailsToggleButton->isChecked()) {
        m_detailsToggleButton->setChecked(false);
    }
    if (m_orphanDetailsToggleButton && m_orphanDetailsToggleButton->isChecked()) {
        m_orphanDetailsToggleButton->setChecked(false);
    }
    if (m_xbpsDetailsToggleButton && m_xbpsDetailsToggleButton->isChecked()) {
        m_xbpsDetailsToggleButton->setChecked(false);
    }
    if (m_appImageDetailsToggleButton && m_appImageDetailsToggleButton->isChecked()) {
        m_appImageDetailsToggleButton->setChecked(false);
    }
    if (m_maintenancePanel) {
        m_maintenancePanel->collapseDetails();
    }
    if (m_servicesPanel) {
        m_servicesPanel->collapseDetails();
    }
}

void MainWindow::navigateTo(int tabIndex, int subIndex)
{
    hideCategoryTabMenu();
    if (!m_tabs || tabIndex < 0 || tabIndex >= m_tabs->count()) {
        return;
    }
    const int prevTab = m_tabs->currentIndex();
    int prevSub = -1;
    if (prevTab == kTabApplications && m_appsSubStack) {
        prevSub = m_appsSubStack->currentIndex();
    } else if (prevTab == kTabCleanup && m_cleanupSubStack) {
        prevSub = m_cleanupSubStack->currentIndex();
    } else if (prevTab == kTabSystem && m_systemSubStack) {
        prevSub = m_systemSubStack->currentIndex();
    }

    int targetSub = prevSub;
    if (tabIndex == kTabApplications && subIndex >= 0 && m_appsSubStack && subIndex < m_appsSubStack->count()) {
        targetSub = subIndex;
        m_appsSubStack->setCurrentIndex(subIndex);
    } else if (tabIndex == kTabCleanup && subIndex >= 0 && m_cleanupSubStack && subIndex < m_cleanupSubStack->count()) {
        targetSub = subIndex;
        m_cleanupSubStack->setCurrentIndex(subIndex);
    } else if (tabIndex == kTabSystem && subIndex >= 0 && m_systemSubStack && subIndex < m_systemSubStack->count()) {
        targetSub = subIndex;
        m_systemSubStack->setCurrentIndex(subIndex);
    }
    if (tabIndex != prevTab || (subIndex >= 0 && targetSub != prevSub)) {
        collapseAllDetailsPanels();
    }
    if (tabIndex != prevTab) {
        const QSignalBlocker blocker(m_tabs);
        m_tabs->setCurrentIndex(tabIndex);
    }
    updateRescanButtonContext();
    ensureActiveWorkspaceLoaded();
}

void MainWindow::updateRescanButtonContext()
{
    if (!m_rescanButton || !m_tabs) {
        return;
    }
    const int tab = m_tabs->currentIndex();
    QString tip;
    if (tab == kTabApplications) {
        const int sub = m_appsSubStack ? m_appsSubStack->currentIndex() : kSubAppsInstalled;
        if (sub == kSubAppsXbps) {
            tip = tr("Reload the Void Linux XBPS package catalog along with installed apps and running processes (F5)");
        } else if (sub == kSubAppsAppImages) {
            tip = tr("Re-scan /nexoidappimg AppImages, desktop entries, storage sizes, and installed apps (F5)");
        } else {
            tip = tr("Refresh installed launcher apps, config/cache/data sizes, running processes, and orphan leftovers (F5)");
        }
    } else if (tab == kTabCleanup) {
        const int sub = m_cleanupSubStack ? m_cleanupSubStack->currentIndex() : kSubCleanupMaintenance;
        if (sub == kSubCleanupOrphans) {
            tip = tr("Re-scan leftover configs, caches, broken launchers, and Flatpak overrides from uninstalled apps (F5)");
        } else {
            tip = tr("Refresh host system info (kernel, memory, disk, packages, uptime) and re-analyze installed apps (F5)");
        }
    } else if (tab == kTabSystem) {
        const int sub = m_systemSubStack ? m_systemSubStack->currentIndex() : kSubSystemServices;
        if (sub == kSubSystemServices) {
            tip = tr("Refresh live runit services in /etc/sv and /var/service, active alerts, and installed apps (F5)");
        } else {
            tip = tr("Re-analyze installed apps, loaded catalogs, services, and system info across Nexoid (F5)");
        }
    } else {
        tip = tr("Refresh installed launcher apps, config/cache/data sizes, running processes, and orphan leftovers (F5)");
    }
    m_rescanButton->setToolTip(tip);
}

void MainWindow::ensureActiveWorkspaceLoaded()
{
    if (!m_tabs) {
        return;
    }
    const int tab = m_tabs->currentIndex();
    if (tab == kTabApplications) {
        if (m_appsSubStack && m_appsSubStack->currentIndex() == kSubAppsXbps
            && !m_xbpsCatalogLoaded && !m_xbpsCatalogThread) {
            loadXbpsCatalog(false);
        }
    } else if (tab == kTabCleanup) {
        if (m_cleanupSubStack && m_cleanupSubStack->currentIndex() == kSubCleanupMaintenance
            && m_maintenancePanel) {
            m_maintenancePanel->ensureSystemInfoLoaded();
        }
    } else if (tab == kTabSystem) {
        if (m_systemSubStack && m_systemSubStack->currentIndex() == kSubSystemServices
            && m_servicesPanel) {
            m_servicesPanel->ensureLoaded();
        }
    }
}

QWidget *MainWindow::buildOverviewPage()
{
    auto *container = new QWidget;
    auto *outerLayout = new QHBoxLayout(container);
    outerLayout->setContentsMargins(12, 10, 12, 10);
    outerLayout->setSpacing(0);

    m_splitter = new QSplitter(Qt::Horizontal, container);
    m_splitter->setObjectName(QStringLiteral("mainSplitter"));
    m_splitter->setChildrenCollapsible(false);
    m_splitter->setHandleWidth(8);
    m_splitter->setStyleSheet(
        QStringLiteral("QSplitter#mainSplitter::handle { background: transparent; }"));

    QWidget *leftPanel = buildLeftPanel();

    auto *page = new QWidget(m_splitter);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 0, 0, 0);
    layout->setSpacing(10);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString stripBg = palette().color(QPalette::Base).name();
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");

    // ---- Recessed app status card ----
    m_statusCard = new QFrame(page);
    m_statusCard->setObjectName(QStringLiteral("statusCard"));
    m_statusCard->setStyleSheet(
        QStringLiteral("QFrame#statusCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(stripBg, borderCol));

    auto *cardLayout = new QHBoxLayout(m_statusCard);
    cardLayout->setContentsMargins(12, 8, 12, 8);
    cardLayout->setSpacing(10);

    m_appIconLabel = new QLabel(m_statusCard);
    m_appIconLabel->setFixedSize(40, 40);
    m_appIconLabel->setAlignment(Qt::AlignCenter);
    cardLayout->addWidget(m_appIconLabel, 0, Qt::AlignVCenter);

    auto *metaCol = new QVBoxLayout();
    metaCol->setContentsMargins(0, 0, 0, 0);
    metaCol->setSpacing(2);

    m_appTitleLabel = new QLabel(tr("Select an application"), m_statusCard);
    QFont titleFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    titleFont.setBold(true);
    titleFont.setPointSizeF((titleFont.pointSizeF() > 0 ? titleFont.pointSizeF() : 9.5) + 1.5);
    m_appTitleLabel->setFont(titleFont);
    m_appTitleLabel->setStyleSheet(QStringLiteral("background: transparent;"));
    metaCol->addWidget(m_appTitleLabel);

    m_appSubtitleLabel = new QLabel(tr("Choose an installed app on the left to inspect its config and cache locations."), m_statusCard);
    QFont subFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    subFont.setPointSize(9);
    m_appSubtitleLabel->setFont(subFont);
    m_appSubtitleLabel->setWordWrap(true);
    m_appSubtitleLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_appSubtitleLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    metaCol->addWidget(m_appSubtitleLabel);

    cardLayout->addLayout(metaCol, 1);

    m_selectedSummaryLabel = new QLabel(m_statusCard);
    QFont pillFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    pillFont.setPointSize(9);
    m_selectedSummaryLabel->setFont(pillFont);
    m_selectedSummaryLabel->setAlignment(Qt::AlignCenter);
    cardLayout->addWidget(m_selectedSummaryLabel, 0, Qt::AlignVCenter);

    layout->addWidget(m_statusCard);

    // ---- Running banner (KMessageWidget-style translucent green banner with bold green title) ----
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    m_runningCard = new QFrame(page);
    m_runningCard->setObjectName(QStringLiteral("runningBanner"));
    m_runningCard->setStyleSheet(
        QStringLiteral("QFrame#runningBanner {"
                       " background-color: rgba(%1, %2, %3, 38);"
                       " border: 1px solid rgba(%1, %2, %3, 185);"
                       " border-radius: 5px; }")
            .arg(m_posColor.red())
            .arg(m_posColor.green())
            .arg(m_posColor.blue()));

    auto *runningLayout = new QHBoxLayout(m_runningCard);
    runningLayout->setContentsMargins(12, 8, 10, 8);
    runningLayout->setSpacing(10);

    m_runStatusLabel = new QLabel(m_runningCard);
    m_runStatusLabel->setFont(subFont);
    m_runStatusLabel->setTextFormat(Qt::RichText);
    m_runStatusLabel->setWordWrap(true);
    m_runStatusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_runStatusLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;").arg(m_normalColor.name()));
    runningLayout->addWidget(m_runStatusLabel, 1, Qt::AlignVCenter);

    m_closeAppButton = new QPushButton(QIcon::fromTheme(QStringLiteral("process-stop")),
                                       tr("Close App"),
                                       m_runningCard);
    m_closeAppButton->setIconSize(QSize(16, 16));
    m_closeAppButton->setMinimumHeight(28);
    m_closeAppButton->setToolTip(tr("Gracefully close the running application before resetting its config"));
    connect(m_closeAppButton, &QPushButton::clicked, this, &MainWindow::onCloseAppClicked);
    runningLayout->addWidget(m_closeAppButton, 0, Qt::AlignVCenter);

    m_runningCard->hide();
    layout->addWidget(m_runningCard);

    // ---- Caution / Danger banner (KMessageWidget-style translucent amber/red banner) ----
    m_cautionCard = new QFrame(page);
    m_cautionCard->setObjectName(QStringLiteral("cautionBanner"));
    m_cautionCard->setStyleSheet(
        QStringLiteral("QFrame#cautionBanner {"
                       " background-color: rgba(%1, %2, %3, 38);"
                       " border: 1px solid rgba(%1, %2, %3, 185);"
                       " border-radius: 5px; }")
            .arg(m_warnColor.red())
            .arg(m_warnColor.green())
            .arg(m_warnColor.blue()));

    auto *cautionLayout = new QHBoxLayout(m_cautionCard);
    cautionLayout->setContentsMargins(10, 7, 10, 7);
    cautionLayout->setSpacing(8);

    m_sensitiveBanner = new QLabel(m_cautionCard);
    m_sensitiveBanner->setFont(subFont);
    m_sensitiveBanner->setTextFormat(Qt::RichText);
    m_sensitiveBanner->setWordWrap(true);
    m_sensitiveBanner->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_sensitiveBanner->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;").arg(m_normalColor.name()));
    cautionLayout->addWidget(m_sensitiveBanner, 1, Qt::AlignVCenter);

    m_cautionCard->hide();
    layout->addWidget(m_cautionCard);

    // ---- Paths stack (empty state vs tree) ----
    m_pathsStack = new QStackedWidget(page);

    auto *emptyPage = new QWidget(m_pathsStack);
    auto *emptyLayout = new QVBoxLayout(emptyPage);
    emptyLayout->setContentsMargins(24, 24, 24, 24);
    emptyLayout->setSpacing(8);
    emptyLayout->addStretch(1);

    m_emptyIcon = new QLabel(emptyPage);
    m_emptyIcon->setAlignment(Qt::AlignCenter);
    m_emptyIcon->setPixmap(QIcon::fromTheme(QStringLiteral("dialog-ok-apply"))
                               .pixmap(QSize(64, 64), devicePixelRatioF()));
    emptyLayout->addWidget(m_emptyIcon, 0, Qt::AlignHCenter);

    m_emptyTitle = new QLabel(tr("No user files detected"), emptyPage);
    QFont emptyTitleFont = m_emptyTitle->font();
    emptyTitleFont.setPointSizeF(emptyTitleFont.pointSizeF() + 2.0);
    emptyTitleFont.setWeight(QFont::DemiBold);
    m_emptyTitle->setFont(emptyTitleFont);
    m_emptyTitle->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(m_emptyTitle, 0, Qt::AlignHCenter);

    m_emptySubtitle = new QLabel(
        tr("This application currently has no config, cache, state, or data files stored in your home directory."),
        emptyPage);
    m_emptySubtitle->setAlignment(Qt::AlignCenter);
    m_emptySubtitle->setWordWrap(true);
    m_emptySubtitle->setTextFormat(Qt::PlainText);
    m_emptySubtitle->setMaximumWidth(560);
    m_emptySubtitle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    applyMutedPalette(m_emptySubtitle);

    auto *emptyTextRow = new QHBoxLayout();
    emptyTextRow->setContentsMargins(0, 0, 0, 0);
    emptyTextRow->addStretch(1);
    emptyTextRow->addWidget(m_emptySubtitle, 100);
    emptyTextRow->addStretch(1);
    emptyLayout->addLayout(emptyTextRow);
    emptyLayout->addStretch(1);

    m_pathsStack->addWidget(emptyPage);

    m_pathsTree = new QTreeWidget(m_pathsStack);
    m_pathsTree->setObjectName(QStringLiteral("pathsTree"));
    m_pathsTree->setColumnCount(4);
    m_pathsTree->setHeaderLabels({tr("Location"), tr("Category"), tr("Size"), tr("Contents")});
    m_pathsTree->headerItem()->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
    m_pathsTree->setRootIsDecorated(false);
    m_pathsTree->setUniformRowHeights(true);
    m_pathsTree->setAlternatingRowColors(false);
    m_pathsTree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_pathsTree->setAllColumnsShowFocus(true);
    m_pathsTree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_pathsTree->header()->setStretchLastSection(true);
    m_pathsTree->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    m_pathsTree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_pathsTree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_pathsTree->header()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_pathsTree->setColumnWidth(0, 310);
    m_pathsTree->header()->setSortIndicatorShown(true);
    m_pathsTree->header()->setSortIndicator(-1, Qt::AscendingOrder);
    m_pathsTree->setSortingEnabled(true);
    m_pathsTree->setAccessibleName(tr("Detected configuration and cache paths"));
    m_pathsTreeLocked = true; // Force initial unlocked stylesheet application
    applyPathsTreeLockStyle(false);

    connect(m_pathsTree, &QTreeWidget::itemChanged, this, &MainWindow::onPathItemChanged);
    connect(m_pathsTree, &QTreeWidget::currentItemChanged, this, &MainWindow::updatePathActionButtons);
    connect(m_pathsTree, &QTreeWidget::customContextMenuRequested, this, &MainWindow::onPathContextMenu);
    m_pathsStack->addWidget(m_pathsTree);

    layout->addWidget(m_pathsStack, 1);

    // ---- Collapsible Details card (collapsed by default — opens only on "View details") ----
    m_detailsCard = new QFrame(page);
    m_detailsCard->setObjectName(QStringLiteral("detailsCard"));
    m_detailsCard->setStyleSheet(
        QStringLiteral("QFrame#detailsCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(cardBg, borderCol));

    auto *detailsOuterLayout = new QVBoxLayout(m_detailsCard);
    detailsOuterLayout->setContentsMargins(10, 4, 10, 4);
    detailsOuterLayout->setSpacing(6);

    auto *detailsHeaderBtn = new CollapsibleHeaderButton(
        m_normalColor,
        palette().color(QPalette::Active, QPalette::Highlight),
        m_mutedColor,
        m_detailsCard);
    m_detailsToggleButton = detailsHeaderBtn;
    m_detailsToggleIconLabel = detailsHeaderBtn->iconLabel();
    m_detailsToggleTextLabel = detailsHeaderBtn->titleLabel();
    m_detailsPathLabel = detailsHeaderBtn->summaryLabel();
    setCollapsibleHeaderArrow(m_detailsToggleIconLabel, false);
    m_detailsToggleTextLabel->setText(tr("View details"));
    detailsOuterLayout->addWidget(detailsHeaderBtn);

    m_detailsBody = new QWidget(m_detailsCard);
    m_detailsBody->setStyleSheet(QStringLiteral("background: transparent;"));
    auto *detailsLayout = new QVBoxLayout(m_detailsBody);
    detailsLayout->setContentsMargins(2, 0, 2, 4);
    detailsLayout->setSpacing(6);

    auto *detailsDivider = new QFrame(m_detailsBody);
    detailsDivider->setFrameShape(QFrame::NoFrame);
    detailsDivider->setFixedHeight(1);
    detailsDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    detailsLayout->addWidget(detailsDivider);

    m_pathNoteLabel = new QLabel(m_detailsBody);
    m_pathNoteLabel->setWordWrap(true);
    m_pathNoteLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QFont noteFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    noteFont.setPointSize(9);
    m_pathNoteLabel->setFont(noteFont);
    m_pathNoteLabel->setStyleSheet(
        QStringLiteral("color: %1; font-weight: normal; background: transparent;").arg(m_normalColor.name()));
    detailsLayout->addWidget(m_pathNoteLabel);

    auto makePathPill = [&]() -> QLabel * {
        auto *lbl = new QLabel(m_detailsBody);
        lbl->setFont(pillFont);
        lbl->setAlignment(Qt::AlignCenter);
        lbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        lbl->hide();
        return lbl;
    };

    auto *pathPillsRow = new FlowLayout(nullptr, 0, 6, 6);
    m_pathPillCategory = makePathPill();
    m_pathPillConfidence = makePathPill();
    m_pathPillType = makePathPill();
    m_pathPillSize = makePathPill();
    m_pathPillContents = makePathPill();
    pathPillsRow->addWidget(m_pathPillCategory);
    pathPillsRow->addWidget(m_pathPillConfidence);
    pathPillsRow->addWidget(m_pathPillType);
    pathPillsRow->addWidget(m_pathPillSize);
    pathPillsRow->addWidget(m_pathPillContents);
    detailsLayout->addLayout(pathPillsRow);

    m_detailsBody->hide();
    detailsOuterLayout->addWidget(m_detailsBody);

    connect(m_detailsToggleButton, &QAbstractButton::toggled, this, [this](bool expanded) {
        m_detailsExpanded = expanded;
        setCollapsibleHeaderArrow(m_detailsToggleIconLabel, expanded);
        if (m_detailsToggleTextLabel) {
            m_detailsToggleTextLabel->setText(expanded ? tr("Hide details") : tr("View details"));
        }
        if (m_detailsBody) {
            m_detailsBody->setVisible(expanded);
        }
    });

    m_detailsCard->hide();
    layout->addWidget(m_detailsCard);

    // ---- Action footer row ----
    auto *actionRow = new QHBoxLayout();
    actionRow->setContentsMargins(0, 0, 0, 0);
    actionRow->setSpacing(6);

    m_showFolderButton = new QPushButton(QIcon::fromTheme(QStringLiteral("folder-open")),
                                         tr("Open Folder"),
                                         page);
    m_showFolderButton->setMinimumHeight(30);
    m_showFolderButton->setToolTip(tr("Reveal the selected path in Dolphin"));
    m_showFolderButton->setEnabled(false);
    connect(m_showFolderButton, &QPushButton::clicked, this, &MainWindow::onShowInFolder);
    actionRow->addWidget(m_showFolderButton);

    const QString openFileLabel = m_textEditorName.isEmpty()
        ? tr("Open File")
        : tr("Open in %1").arg(m_textEditorName);
    m_openFileButton = new QPushButton(m_textEditorIcon, openFileLabel, page);
    m_openFileButton->setMinimumHeight(30);
    m_openFileButton->setToolTip(
        m_textEditorName.isEmpty()
            ? tr("Open this text file in the default text editor")
            : tr("Open this text file in %1").arg(m_textEditorName));
    m_openFileButton->hide();
    connect(m_openFileButton, &QPushButton::clicked, this, &MainWindow::onOpenFile);
    actionRow->addWidget(m_openFileButton);

    m_safeDefaultsButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-undo")),
                                           tr("Safe Defaults"),
                                           page);
    m_safeDefaultsButton->setMinimumHeight(30);
    m_safeDefaultsButton->setToolTip(tr("Select Config, Cache, and State only (uncheck Data and Flatpak Override)"));
    m_safeDefaultsButton->setEnabled(false);
    connect(m_safeDefaultsButton, &QPushButton::clicked, this, &MainWindow::onSelectSafeDefaults);
    actionRow->addWidget(m_safeDefaultsButton);

    m_copyPathButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-copy")),
                                       tr("Copy Path"),
                                       page);
    m_copyPathButton->setMinimumHeight(30);
    m_copyPathButton->setToolTip(tr("Copy the selected full path to the clipboard"));
    m_copyPathButton->setEnabled(false);
    connect(m_copyPathButton, &QPushButton::clicked, this, &MainWindow::onCopyPath);
    actionRow->addWidget(m_copyPathButton);

    actionRow->addStretch(1);

    m_openBinaryButton = new QPushButton(QIcon::fromTheme(QStringLiteral("application-x-executable")),
                                         tr("Binary Folder"),
                                         page);
    m_openBinaryButton->setMinimumHeight(30);
    m_openBinaryButton->setToolTip(tr("Open the directory containing this application's binary in Dolphin"));
    m_openBinaryButton->setEnabled(false);
    connect(m_openBinaryButton, &QPushButton::clicked, this, &MainWindow::onOpenBinaryLocation);
    actionRow->addWidget(m_openBinaryButton);

    m_updateAppImageOverviewButton = new QPushButton(QIcon::fromTheme(QStringLiteral("view-refresh")),
                                                     tr("Update AppImage…"),
                                                     page);
    m_updateAppImageOverviewButton->setMinimumHeight(30);
    m_updateAppImageOverviewButton->setToolTip(
        tr("Replace this installed AppImage with a newer file and update its desktop entry while keeping its configs and data"));
    m_updateAppImageOverviewButton->hide();
    connect(m_updateAppImageOverviewButton, &QPushButton::clicked, this, &MainWindow::onUpdateCurrentAppImageClicked);
    actionRow->addWidget(m_updateAppImageOverviewButton);

    m_resetButton = new QPushButton(QIcon::fromTheme(QStringLiteral("user-trash")),
                                    tr("Reset Selected"),
                                    page);
    m_resetButton->setMinimumHeight(30);
    m_resetButton->setEnabled(false);
    m_resetButton->setToolTip(tr("Remove the checked items to reset this application to default settings"));
    connect(m_resetButton, &QPushButton::clicked, this, &MainWindow::onResetClicked);
    actionRow->addWidget(m_resetButton);

    m_uninstallButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")),
                                        tr("Uninstall App"),
                                        page);
    m_uninstallButton->setObjectName(QStringLiteral("uninstallButton"));
    m_uninstallButton->setMinimumHeight(30);
    m_uninstallButton->setEnabled(false);
    const QColor redCol = m_critColor;
    const QString redText = dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d");
    m_uninstallButton->setStyleSheet(
        QStringLiteral(
            "QPushButton#uninstallButton {"
            "  background-color: rgba(%1, %2, %3, 45);"
            "  color: %4;"
            "  border: 1px solid rgba(%1, %2, %3, 185);"
            "  border-radius: 4px;"
            "  padding: 4px 12px;"
            "  font-weight: 600;"
            "}"
            "QPushButton#uninstallButton:hover {"
            "  background-color: rgba(%1, %2, %3, 195);"
            "  border: 1px solid %5;"
            "  color: #ffffff;"
            "}"
            "QPushButton#uninstallButton:pressed {"
            "  background-color: %5;"
            "  color: #ffffff;"
            "}"
            "QPushButton#uninstallButton:disabled {"
            "  background-color: transparent;"
            "  color: rgba(154, 164, 174, 115);"
            "  border: 1px solid rgba(154, 164, 174, 65);"
            "}")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue())
            .arg(redText, redCol.name()));
    connect(m_uninstallButton, &QPushButton::clicked, this, &MainWindow::onUninstallClicked);
    actionRow->addWidget(m_uninstallButton);

    layout->addLayout(actionRow);

    m_splitter->addWidget(leftPanel);
    m_splitter->addWidget(page);
    m_splitter->setStretchFactor(0, 0);
    m_splitter->setStretchFactor(1, 1);
    m_splitter->setSizes({340, 1328});
    outerLayout->addWidget(m_splitter);
    return container;
}

QWidget *MainWindow::buildOrphansPage()
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(8);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString stripBg = palette().color(QPalette::Base).name();
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");

    auto *statusCard = new QFrame(page);
    statusCard->setObjectName(QStringLiteral("orphanStatusCard"));
    statusCard->setStyleSheet(
        QStringLiteral("QFrame#orphanStatusCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(stripBg, borderCol));

    auto *cardLayout = new QHBoxLayout(statusCard);
    cardLayout->setContentsMargins(12, 8, 12, 8);
    cardLayout->setSpacing(10);

    auto *metaCol = new QVBoxLayout();
    metaCol->setContentsMargins(0, 0, 0, 0);
    metaCol->setSpacing(4);

    auto *topRow = new QHBoxLayout();
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(0);

    m_orphanTitlePill = new QFrame(statusCard);
    m_orphanTitlePill->setObjectName(QStringLiteral("orphanTitlePill"));
    m_orphanTitlePill->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    auto *titlePillLayout = new QHBoxLayout(m_orphanTitlePill);
    titlePillLayout->setContentsMargins(9, 3, 9, 3);
    titlePillLayout->setSpacing(0);

    m_orphanTitleLabel = new QLabel(tr("Scanning for orphan leftovers…"), m_orphanTitlePill);
    QFont titleFont = m_orphanTitleLabel->font();
    titleFont.setBold(true);
    m_orphanTitleLabel->setFont(titleFont);
    titlePillLayout->addWidget(m_orphanTitleLabel, 0, Qt::AlignVCenter);
    styleDynamicTitlePill(m_orphanTitlePill, m_orphanTitleLabel, m_infoColor);

    topRow->addWidget(m_orphanTitlePill, 0, Qt::AlignVCenter);
    topRow->addStretch(1);

    metaCol->addLayout(topRow);

    m_orphanSubtitleLabel = new QLabel(
        tr("Leftover configs, caches, and folders from uninstalled apps — unchecked by default for safety."),
        statusCard);
    QFont subFont = m_orphanSubtitleLabel->font();
    subFont.setPointSizeF(qMax(8.5, subFont.pointSizeF() - 0.5));
    m_orphanSubtitleLabel->setFont(subFont);
    m_orphanSubtitleLabel->setWordWrap(true);
    m_orphanSubtitleLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    metaCol->addWidget(m_orphanSubtitleLabel);

    cardLayout->addLayout(metaCol, 1);

    m_orphanSelectedLabel = new QLabel(statusCard);
    QFont orphanPillFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    orphanPillFont.setPointSize(9);
    m_orphanSelectedLabel->setFont(orphanPillFont);
    m_orphanSelectedLabel->setAlignment(Qt::AlignCenter);
    m_orphanSelectedLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    cardLayout->addWidget(m_orphanSelectedLabel, 0, Qt::AlignVCenter);

    layout->addWidget(statusCard);

    m_orphansStack = new QStackedWidget(page);

    auto *emptyPage = new QWidget(m_orphansStack);
    auto *emptyLayout = new QVBoxLayout(emptyPage);
    emptyLayout->setContentsMargins(24, 24, 24, 24);
    emptyLayout->setSpacing(8);
    emptyLayout->addStretch(1);

    auto *emptyIcon = new QLabel(emptyPage);
    emptyIcon->setAlignment(Qt::AlignCenter);
    emptyIcon->setPixmap(QIcon::fromTheme(QStringLiteral("dialog-ok-apply"))
                             .pixmap(QSize(64, 64), devicePixelRatioF()));
    emptyLayout->addWidget(emptyIcon, 0, Qt::AlignHCenter);

    m_orphanEmptyTitle = new QLabel(tr("No orphan leftovers detected"), emptyPage);
    QFont emptyTitleFont = m_orphanEmptyTitle->font();
    emptyTitleFont.setPointSizeF(emptyTitleFont.pointSizeF() + 2.0);
    emptyTitleFont.setWeight(QFont::DemiBold);
    m_orphanEmptyTitle->setFont(emptyTitleFont);
    m_orphanEmptyTitle->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(m_orphanEmptyTitle, 0, Qt::AlignHCenter);

    m_orphanEmptySub = new QLabel(
        tr("Every config, cache, state, and Flatpak folder in your home directory belongs to an installed app or core desktop component."),
        emptyPage);
    m_orphanEmptySub->setAlignment(Qt::AlignCenter);
    m_orphanEmptySub->setWordWrap(true);
    m_orphanEmptySub->setTextFormat(Qt::PlainText);
    m_orphanEmptySub->setMaximumWidth(560);
    m_orphanEmptySub->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    applyMutedPalette(m_orphanEmptySub);

    auto *emptyRow = new QHBoxLayout();
    emptyRow->setContentsMargins(0, 0, 0, 0);
    emptyRow->addStretch(1);
    emptyRow->addWidget(m_orphanEmptySub, 100);
    emptyRow->addStretch(1);
    emptyLayout->addLayout(emptyRow);
    emptyLayout->addStretch(1);

    m_orphansStack->addWidget(emptyPage);

    m_orphansTree = new QTreeWidget(m_orphansStack);
    m_orphansTree->setObjectName(QStringLiteral("orphansTree"));
    m_orphansTree->setColumnCount(4);
    m_orphansTree->setHeaderLabels({tr("Location"), tr("Type"), tr("Size"), tr("Contents & Reason")});
    m_orphansTree->headerItem()->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
    m_orphansTree->setRootIsDecorated(false);
    m_orphansTree->setUniformRowHeights(true);
    m_orphansTree->setAlternatingRowColors(false);
    m_orphansTree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_orphansTree->setAllColumnsShowFocus(true);
    m_orphansTree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_orphansTree->header()->setStretchLastSection(true);
    m_orphansTree->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    m_orphansTree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_orphansTree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_orphansTree->header()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_orphansTree->setColumnWidth(0, 310);
    m_orphansTree->header()->setSortIndicatorShown(true);
    m_orphansTree->header()->setSortIndicator(-1, Qt::AscendingOrder);
    m_orphansTree->setSortingEnabled(true);
    m_orphansTree->setAccessibleName(tr("Orphan application leftovers"));
    {
        const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);
        const QString fgCol = palette().color(QPalette::WindowText).name();
        m_orphansTree->setStyleSheet(buildIntegratedTableStyle(
            QStringLiteral("QTreeWidget#orphansTree"), stripBg, borderCol, accent, fgCol, mutedCol, dark));
    }

    connect(m_orphansTree, &QTreeWidget::itemChanged, this, &MainWindow::onOrphanItemChanged);
    connect(m_orphansTree, &QTreeWidget::currentItemChanged, this, &MainWindow::updateOrphanActionButtons);
    connect(m_orphansTree, &QTreeWidget::customContextMenuRequested, this, &MainWindow::onOrphanContextMenu);
    connect(m_orphansTree->header(), &QHeaderView::sortIndicatorChanged, this, [this](int section, Qt::SortOrder order) {
        if (!m_orphanSortSizeButton) {
            return;
        }
        const QSignalBlocker b(m_orphanSortSizeButton);
        m_orphanSortSizeButton->setChecked(section == 2 && order == Qt::DescendingOrder);
    });
    m_orphansStack->addWidget(m_orphansTree);

    layout->addWidget(m_orphansStack, 1);

    // ---- Collapsible Orphan Details card (collapsed by default — opens only on "View details") ----
    const QString orphanCardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    m_orphanDetailsCard = new QFrame(page);
    m_orphanDetailsCard->setObjectName(QStringLiteral("orphanDetailsCard"));
    m_orphanDetailsCard->setStyleSheet(
        QStringLiteral("QFrame#orphanDetailsCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(orphanCardBg, borderCol));

    auto *orphanOuterLayout = new QVBoxLayout(m_orphanDetailsCard);
    orphanOuterLayout->setContentsMargins(10, 4, 10, 4);
    orphanOuterLayout->setSpacing(6);

    auto *orphanHeaderBtn = new CollapsibleHeaderButton(
        m_normalColor,
        palette().color(QPalette::Active, QPalette::Highlight),
        m_mutedColor,
        m_orphanDetailsCard);
    m_orphanDetailsToggleButton = orphanHeaderBtn;
    m_orphanDetailsToggleIconLabel = orphanHeaderBtn->iconLabel();
    m_orphanDetailsToggleTextLabel = orphanHeaderBtn->titleLabel();
    m_orphanDetailsPathLabel = orphanHeaderBtn->summaryLabel();
    setCollapsibleHeaderArrow(m_orphanDetailsToggleIconLabel, false);
    m_orphanDetailsToggleTextLabel->setText(tr("View details"));
    orphanOuterLayout->addWidget(orphanHeaderBtn);

    m_orphanDetailsBody = new QWidget(m_orphanDetailsCard);
    m_orphanDetailsBody->setStyleSheet(QStringLiteral("background: transparent;"));
    auto *orphanDetailsLayout = new QVBoxLayout(m_orphanDetailsBody);
    orphanDetailsLayout->setContentsMargins(2, 0, 2, 4);
    orphanDetailsLayout->setSpacing(6);

    auto *orphanDetailsDivider = new QFrame(m_orphanDetailsBody);
    orphanDetailsDivider->setFrameShape(QFrame::NoFrame);
    orphanDetailsDivider->setFixedHeight(1);
    orphanDetailsDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    orphanDetailsLayout->addWidget(orphanDetailsDivider);

    m_orphanNoteLabel = new QLabel(m_orphanDetailsBody);
    m_orphanNoteLabel->setWordWrap(true);
    m_orphanNoteLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_orphanNoteLabel->setFont(subFont);
    m_orphanNoteLabel->setStyleSheet(
        QStringLiteral("color: %1; font-weight: normal; background: transparent;").arg(m_normalColor.name()));
    orphanDetailsLayout->addWidget(m_orphanNoteLabel);

    auto makeOrphanPill = [&]() -> QLabel * {
        auto *lbl = new QLabel(m_orphanDetailsBody);
        lbl->setFont(orphanPillFont);
        lbl->setAlignment(Qt::AlignCenter);
        lbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        lbl->hide();
        return lbl;
    };

    auto *orphanPillsRow = new FlowLayout(nullptr, 0, 6, 6);
    m_orphanPillType = makeOrphanPill();
    m_orphanPillApp = makeOrphanPill();
    m_orphanPillKind = makeOrphanPill();
    m_orphanPillSize = makeOrphanPill();
    m_orphanPillContents = makeOrphanPill();
    orphanPillsRow->addWidget(m_orphanPillType);
    orphanPillsRow->addWidget(m_orphanPillApp);
    orphanPillsRow->addWidget(m_orphanPillKind);
    orphanPillsRow->addWidget(m_orphanPillSize);
    orphanPillsRow->addWidget(m_orphanPillContents);
    orphanDetailsLayout->addLayout(orphanPillsRow);

    m_orphanDetailsBody->hide();
    orphanOuterLayout->addWidget(m_orphanDetailsBody);

    connect(m_orphanDetailsToggleButton, &QAbstractButton::toggled, this, [this](bool expanded) {
        m_orphanDetailsExpanded = expanded;
        setCollapsibleHeaderArrow(m_orphanDetailsToggleIconLabel, expanded);
        if (m_orphanDetailsToggleTextLabel) {
            m_orphanDetailsToggleTextLabel->setText(expanded ? tr("Hide details") : tr("View details"));
        }
        if (m_orphanDetailsBody) {
            m_orphanDetailsBody->setVisible(expanded);
        }
    });

    m_orphanDetailsCard->hide();
    layout->addWidget(m_orphanDetailsCard);

    auto *actionRow = new QHBoxLayout();
    actionRow->setContentsMargins(0, 0, 0, 0);
    actionRow->setSpacing(6);

    m_orphanSortSizeButton = new QPushButton(QIcon::fromTheme(QStringLiteral("view-sort-descending"),
                                                              QIcon::fromTheme(QStringLiteral("view-sort"))),
                                             tr("Largest First"),
                                             page);
    m_orphanSortSizeButton->setCheckable(true);
    m_orphanSortSizeButton->setChecked(false);
    m_orphanSortSizeButton->setMinimumHeight(30);
    m_orphanSortSizeButton->setToolTip(tr("Sort orphan leftovers by real disk size (largest first)"));
    connect(m_orphanSortSizeButton, &QPushButton::toggled, this, [this](bool largestFirst) {
        if (!m_orphansTree) {
            return;
        }
        if (largestFirst) {
            m_orphansTree->sortItems(2, Qt::DescendingOrder);
            m_orphansTree->header()->setSortIndicator(2, Qt::DescendingOrder);
        } else {
            m_orphansTree->header()->setSortIndicator(-1, Qt::AscendingOrder);
            populateOrphansTab();
        }
    });
    actionRow->addWidget(m_orphanSortSizeButton);

    m_selectSafeOrphansButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-select-all")),
                                                tr("Select Safe Orphans"),
                                                page);
    m_selectSafeOrphansButton->setMinimumHeight(30);
    m_selectSafeOrphansButton->setToolTip(
        tr("Check all real orphan leftovers while skipping KDE plasma-browser-integration stubs"));
    connect(m_selectSafeOrphansButton, &QPushButton::clicked, this, &MainWindow::onSelectSafeOrphans);
    actionRow->addWidget(m_selectSafeOrphansButton);

    m_clearOrphansButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-select-none")),
                                           tr("Clear Selection"),
                                           page);
    m_clearOrphansButton->setMinimumHeight(30);
    m_clearOrphansButton->setToolTip(tr("Uncheck all orphan items"));
    connect(m_clearOrphansButton, &QPushButton::clicked, this, &MainWindow::onClearOrphanSelection);
    actionRow->addWidget(m_clearOrphansButton);

    m_orphanOpenButton = new QPushButton(QIcon::fromTheme(QStringLiteral("folder-open")),
                                         tr("Open Folder"),
                                         page);
    m_orphanOpenButton->setMinimumHeight(30);
    m_orphanOpenButton->setEnabled(false);
    connect(m_orphanOpenButton, &QPushButton::clicked, this, &MainWindow::onOrphanShowInFolder);
    actionRow->addWidget(m_orphanOpenButton);

    const QString openFileLabel = m_textEditorName.isEmpty()
        ? tr("Open File")
        : tr("Open in %1").arg(m_textEditorName);
    m_orphanOpenFileButton = new QPushButton(m_textEditorIcon, openFileLabel, page);
    m_orphanOpenFileButton->setMinimumHeight(30);
    m_orphanOpenFileButton->setToolTip(
        m_textEditorName.isEmpty()
            ? tr("Open this text file in the default text editor")
            : tr("Open this text file in %1").arg(m_textEditorName));
    m_orphanOpenFileButton->hide();
    connect(m_orphanOpenFileButton, &QPushButton::clicked, this, &MainWindow::onOrphanOpenFile);
    actionRow->addWidget(m_orphanOpenFileButton);

    m_orphanCopyButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-copy")),
                                         tr("Copy Path"),
                                         page);
    m_orphanCopyButton->setMinimumHeight(30);
    m_orphanCopyButton->setEnabled(false);
    connect(m_orphanCopyButton, &QPushButton::clicked, this, &MainWindow::onOrphanCopyPath);
    actionRow->addWidget(m_orphanCopyButton);

    actionRow->addStretch(1);

    m_orphanDeletePermanent = new QCheckBox(tr("Delete permanently"), page);
    m_orphanDeletePermanent->setToolTip(
        tr("Permanently remove selected orphans instead of moving them to Trash. Synced with Options; enable \"Always delete permanently\" in Settings to keep it active on every launch."));
    connect(m_orphanDeletePermanent, &QCheckBox::toggled, this, &MainWindow::onPermanentDeleteToggled);
    actionRow->addWidget(m_orphanDeletePermanent, 0, Qt::AlignVCenter);

    m_cleanOrphansButton = new QPushButton(QIcon::fromTheme(QStringLiteral("user-trash")),
                                           tr("Move to Trash"),
                                           page);
    m_cleanOrphansButton->setMinimumHeight(30);
    m_cleanOrphansButton->setEnabled(false);
    connect(m_cleanOrphansButton, &QPushButton::clicked, this, &MainWindow::onCleanOrphansClicked);
    actionRow->addWidget(m_cleanOrphansButton);

    layout->addLayout(actionRow);
    return page;
}

QWidget *MainWindow::buildXbpsInstallerPage()
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(8);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString stripBg = palette().color(QPalette::Base).name();
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");

    // ---- Recessed XBPS status card (compact dynamic pill matching Log & Orphans) ----
    auto *statusCard = new QFrame(page);
    statusCard->setObjectName(QStringLiteral("xbpsStatusCard"));
    statusCard->setStyleSheet(
        QStringLiteral("QFrame#xbpsStatusCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(stripBg, borderCol));

    auto *cardLayout = new QHBoxLayout(statusCard);
    cardLayout->setContentsMargins(12, 8, 12, 8);
    cardLayout->setSpacing(10);

    auto *metaCol = new QVBoxLayout();
    metaCol->setContentsMargins(0, 0, 0, 0);
    metaCol->setSpacing(4);

    auto *topRow = new QHBoxLayout();
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(0);

    m_xbpsTitlePill = new QFrame(statusCard);
    m_xbpsTitlePill->setObjectName(QStringLiteral("xbpsTitlePill"));
    m_xbpsTitlePill->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    auto *titlePillLayout = new QHBoxLayout(m_xbpsTitlePill);
    titlePillLayout->setContentsMargins(9, 3, 9, 3);
    titlePillLayout->setSpacing(0);

    m_xbpsTitleLabel = new QLabel(tr("XBPS host repositories"), m_xbpsTitlePill);
    QFont titleFont = m_xbpsTitleLabel->font();
    titleFont.setBold(true);
    m_xbpsTitleLabel->setFont(titleFont);
    titlePillLayout->addWidget(m_xbpsTitleLabel, 0, Qt::AlignVCenter);
    styleDynamicTitlePill(m_xbpsTitlePill, m_xbpsTitleLabel, m_infoColor);

    topRow->addWidget(m_xbpsTitlePill, 0, Qt::AlignVCenter);
    topRow->addStretch(1);
    metaCol->addLayout(topRow);

    m_xbpsSubtitleLabel = new QLabel(
        tr("Browse and install packages directly from the XBPS repositories configured on this host."),
        statusCard);
    QFont subFont = m_xbpsSubtitleLabel->font();
    subFont.setPointSizeF(qMax(8.5, subFont.pointSizeF() - 0.5));
    m_xbpsSubtitleLabel->setFont(subFont);
    m_xbpsSubtitleLabel->setWordWrap(true);
    m_xbpsSubtitleLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    metaCol->addWidget(m_xbpsSubtitleLabel);

    cardLayout->addLayout(metaCol, 1);

    m_xbpsSelectedLabel = new QLabel(statusCard);
    QFont pillFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    pillFont.setPointSize(9);
    m_xbpsSelectedLabel->setFont(pillFont);
    m_xbpsSelectedLabel->setAlignment(Qt::AlignCenter);
    m_xbpsSelectedLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    cardLayout->addWidget(m_xbpsSelectedLabel, 0, Qt::AlignVCenter);

    layout->addWidget(statusCard);

    // ---- Search & filter bar (pure native Breeze controls) ----
    auto *filterRow = new QHBoxLayout();
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(8);

    m_xbpsSearchEdit = new QLineEdit(page);
    m_xbpsSearchEdit->setPlaceholderText(tr("Search XBPS packages by name or description…"));
    m_xbpsSearchEdit->setClearButtonEnabled(true);
    addBreezeSearchIcon(m_xbpsSearchEdit);
    m_xbpsSearchTimer = new QTimer(this);
    m_xbpsSearchTimer->setSingleShot(true);
    m_xbpsSearchTimer->setInterval(120);
    connect(m_xbpsSearchTimer, &QTimer::timeout, this, &MainWindow::onXbpsFilterChanged);
    connect(m_xbpsSearchEdit, &QLineEdit::textChanged, this, [this]() {
        if (m_xbpsSearchTimer) {
            m_xbpsSearchTimer->start();
        }
    });
    filterRow->addWidget(m_xbpsSearchEdit, 1);

    m_xbpsRepoFilter = new QComboBox(page);
    m_xbpsRepoFilter->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_xbpsRepoFilter->addItem(tr("All Repositories"), QStringLiteral("all"));
    m_xbpsRepoFilter->setMinimumWidth(165);
    m_xbpsRepoFilter->setToolTip(tr("Filter packages by host XBPS repository"));
    connect(m_xbpsRepoFilter, &QComboBox::currentIndexChanged, this, &MainWindow::onXbpsFilterChanged);
    filterRow->addWidget(m_xbpsRepoFilter, 0);

    m_xbpsOnlySelectedCheck = new QCheckBox(tr("Selected only"), page);
    m_xbpsOnlySelectedCheck->setToolTip(
        tr("Show only packages queued in this section and their auto-resolved dependencies"));
    connect(m_xbpsOnlySelectedCheck, &QCheckBox::toggled, this, &MainWindow::onXbpsFilterChanged);
    filterRow->addWidget(m_xbpsOnlySelectedCheck, 0, Qt::AlignVCenter);

    m_xbpsOnlyNexoidCheck = new QCheckBox(tr("Installed via Nexoid"), page);
    m_xbpsOnlyNexoidCheck->setToolTip(
        tr("Show only installed XBPS packages that were installed through Nexoid"));
    connect(m_xbpsOnlyNexoidCheck, &QCheckBox::toggled, this, &MainWindow::onXbpsFilterChanged);
    m_xbpsOnlyNexoidCheck->hide();
    filterRow->addWidget(m_xbpsOnlyNexoidCheck, 0, Qt::AlignVCenter);

    layout->addLayout(filterRow);

    // ---- Shared source model + two separate filtered views (Available vs Installed) ----
    XbpsCatalogModel::PaletteColors colors;
    colors.normal = m_normalColor;
    colors.positive = m_posColor;
    colors.warning = m_warnColor;
    colors.critical = m_critColor;
    colors.info = m_infoColor;
    colors.muted = m_mutedColor;
    colors.brandAccent = m_brandAccent;
    colors.multilibAccent = dark ? QColor(QStringLiteral("#c58af9")) : QColor(QStringLiteral("#6f42c1"));

    m_xbpsModel = new XbpsCatalogModel(colors, page);

    m_xbpsProxy = new XbpsFilterProxyModel(page);
    m_xbpsProxy->setSourceModel(m_xbpsModel);
    m_xbpsProxy->setStatusFilter(QStringLiteral("available"));

    m_xbpsInstalledProxy = new XbpsFilterProxyModel(page);
    m_xbpsInstalledProxy->setSourceModel(m_xbpsModel);
    m_xbpsInstalledProxy->setStatusFilter(QStringLiteral("installed"));

    const QColor xbpsAccent = palette().color(QPalette::Active, QPalette::Highlight);
    const QString xbpsFgCol = palette().color(QPalette::WindowText).name();
    auto configureXbpsView = [&](QTreeView *view, const QString &objName, QSortFilterProxyModel *proxy, const QString &accName) {
        view->setObjectName(objName);
        view->setModel(proxy);
        view->setRootIsDecorated(false);
        view->setUniformRowHeights(true);
        view->setAlternatingRowColors(false);
        view->setSortingEnabled(true);
        view->sortByColumn(XbpsCatalogModel::ColPackage, Qt::AscendingOrder);
        view->setSelectionMode(QAbstractItemView::SingleSelection);
        view->setSelectionBehavior(QAbstractItemView::SelectRows);
        view->setAllColumnsShowFocus(true);
        view->setContextMenuPolicy(Qt::CustomContextMenu);
        view->header()->setStretchLastSection(true);
        view->header()->setSectionResizeMode(XbpsCatalogModel::ColPackage, QHeaderView::Interactive);
        view->header()->setSectionResizeMode(XbpsCatalogModel::ColVersion, QHeaderView::Interactive);
        view->header()->setSectionResizeMode(XbpsCatalogModel::ColRepo, QHeaderView::Interactive);
        view->header()->setSectionResizeMode(XbpsCatalogModel::ColStatus, QHeaderView::Interactive);
        view->header()->setSectionResizeMode(XbpsCatalogModel::ColDescription, QHeaderView::Stretch);
        view->setColumnWidth(XbpsCatalogModel::ColPackage, 250);
        view->setColumnWidth(XbpsCatalogModel::ColVersion, 125);
        view->setColumnWidth(XbpsCatalogModel::ColRepo, 135);
        view->setColumnWidth(XbpsCatalogModel::ColStatus, 175);
        view->setAccessibleName(accName);
        view->setStyleSheet(buildIntegratedTableStyle(
            QStringLiteral("QTreeView#") + objName, stripBg, borderCol, xbpsAccent, xbpsFgCol, mutedCol, dark));
        connect(view->selectionModel(), &QItemSelectionModel::currentRowChanged,
                this, &MainWindow::onXbpsCurrentRowChanged);
        connect(view, &QTreeView::customContextMenuRequested, this, &MainWindow::onXbpsContextMenu);
    };

    m_xbpsSubTabs = new QTabWidget(page);
    m_xbpsSubTabs->setFocusPolicy(Qt::NoFocus);
    m_xbpsSubTabs->tabBar()->setFocusPolicy(Qt::NoFocus);

    auto *availWrap = new QWidget(m_xbpsSubTabs);
    auto *availLayout = new QVBoxLayout(availWrap);
    availLayout->setContentsMargins(8, 8, 8, 8);
    availLayout->setSpacing(0);
    m_xbpsTree = new QTreeView(availWrap);
    configureXbpsView(m_xbpsTree, QStringLiteral("xbpsAvailableTree"), m_xbpsProxy, tr("Available XBPS repository packages"));
    availLayout->addWidget(m_xbpsTree, 1);

    auto *instWrap = new QWidget(m_xbpsSubTabs);
    auto *instLayout = new QVBoxLayout(instWrap);
    instLayout->setContentsMargins(8, 8, 8, 8);
    instLayout->setSpacing(0);
    m_xbpsInstalledTree = new QTreeView(instWrap);
    configureXbpsView(m_xbpsInstalledTree, QStringLiteral("xbpsInstalledTree"), m_xbpsInstalledProxy, tr("Installed XBPS packages"));
    instLayout->addWidget(m_xbpsInstalledTree, 1);

    m_xbpsSubTabs->addTab(availWrap, tr("Available"));
    m_xbpsSubTabs->addTab(instWrap, tr("Installed"));
    connect(m_xbpsSubTabs, &QTabWidget::currentChanged, this, &MainWindow::onXbpsSubTabChanged);
    connect(m_xbpsModel, &XbpsCatalogModel::checkedPackagesChanged, this, &MainWindow::onXbpsSelectionChanged);
    connect(m_xbpsModel, &XbpsCatalogModel::removeCheckedPackagesChanged, this, &MainWindow::onXbpsRemoveSelectionChanged);

    layout->addWidget(m_xbpsSubTabs, 1);

    // ---- Collapsible Package Details card (collapsed by default — opens only on "View details") ----
    m_xbpsDetailsCard = new QFrame(page);
    m_xbpsDetailsCard->setObjectName(QStringLiteral("xbpsDetailsCard"));
    m_xbpsDetailsCard->setStyleSheet(
        QStringLiteral("QFrame#xbpsDetailsCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(cardBg, borderCol));

    auto *xbpsOuterLayout = new QVBoxLayout(m_xbpsDetailsCard);
    xbpsOuterLayout->setContentsMargins(10, 4, 10, 4);
    xbpsOuterLayout->setSpacing(6);

    auto *xbpsHeaderBtn = new CollapsibleHeaderButton(
        m_normalColor,
        xbpsAccent,
        m_mutedColor,
        m_xbpsDetailsCard);
    m_xbpsDetailsToggleButton = xbpsHeaderBtn;
    m_xbpsDetailsToggleIconLabel = xbpsHeaderBtn->iconLabel();
    m_xbpsDetailsToggleTextLabel = xbpsHeaderBtn->titleLabel();
    m_xbpsDetailsSummaryLabel = xbpsHeaderBtn->summaryLabel();
    setCollapsibleHeaderArrow(m_xbpsDetailsToggleIconLabel, false);
    m_xbpsDetailsToggleTextLabel->setText(tr("View details"));
    xbpsOuterLayout->addWidget(xbpsHeaderBtn);

    m_xbpsDetailsBody = new QWidget(m_xbpsDetailsCard);
    m_xbpsDetailsBody->setObjectName(QStringLiteral("xbpsDetailsBody"));
    m_xbpsDetailsBody->setStyleSheet(QStringLiteral("QWidget#xbpsDetailsBody { background: transparent; }"));
    auto *detailsLayout = new QVBoxLayout(m_xbpsDetailsBody);
    detailsLayout->setContentsMargins(2, 0, 2, 4);
    detailsLayout->setSpacing(6);

    auto *xbpsDetailsDivider = new QFrame(m_xbpsDetailsBody);
    xbpsDetailsDivider->setFrameShape(QFrame::NoFrame);
    xbpsDetailsDivider->setFixedHeight(1);
    xbpsDetailsDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    detailsLayout->addWidget(xbpsDetailsDivider);

    m_xbpsDetailsDescLabel = new QLabel(m_xbpsDetailsBody);
    m_xbpsDetailsDescLabel->setWordWrap(true);
    m_xbpsDetailsDescLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_xbpsDetailsDescLabel->setFont(subFont);
    {
        QPalette dp = m_xbpsDetailsDescLabel->palette();
        dp.setColor(QPalette::WindowText, m_normalColor);
        m_xbpsDetailsDescLabel->setPalette(dp);
    }
    detailsLayout->addWidget(m_xbpsDetailsDescLabel);

    auto makeMetaPill = [&]() -> QLabel * {
        auto *lbl = new QLabel(m_xbpsDetailsBody);
        lbl->setFont(pillFont);
        lbl->setAlignment(Qt::AlignCenter);
        lbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        lbl->hide();
        return lbl;
    };

    auto *pillsRow = new FlowLayout(nullptr, 0, 6, 6);
    m_xbpsPillOrigin = makeMetaPill();
    m_xbpsPillRequiredBy = makeMetaPill();
    m_xbpsPillDownload = makeMetaPill();
    m_xbpsPillInstalled = makeMetaPill();
    m_xbpsPillLicense = makeMetaPill();
    m_xbpsPillArch = makeMetaPill();
    m_xbpsPillRepo = makeMetaPill();
    m_xbpsPillDeps = makeMetaPill();
    pillsRow->addWidget(m_xbpsPillOrigin);
    pillsRow->addWidget(m_xbpsPillRequiredBy);
    pillsRow->addWidget(m_xbpsPillDownload);
    pillsRow->addWidget(m_xbpsPillInstalled);
    pillsRow->addWidget(m_xbpsPillLicense);
    pillsRow->addWidget(m_xbpsPillArch);
    pillsRow->addWidget(m_xbpsPillRepo);
    pillsRow->addWidget(m_xbpsPillDeps);
    detailsLayout->addLayout(pillsRow);

    m_xbpsDetailsBody->hide();
    xbpsOuterLayout->addWidget(m_xbpsDetailsBody);

    connect(m_xbpsDetailsToggleButton, &QAbstractButton::toggled, this, [this](bool expanded) {
        m_xbpsDetailsExpanded = expanded;
        setCollapsibleHeaderArrow(m_xbpsDetailsToggleIconLabel, expanded);
        if (m_xbpsDetailsToggleTextLabel) {
            m_xbpsDetailsToggleTextLabel->setText(expanded ? tr("Hide details") : tr("View details"));
        }
        if (m_xbpsDetailsBody) {
            m_xbpsDetailsBody->setVisible(expanded);
        }
    });

    m_xbpsDetailsCard->hide();
    layout->addWidget(m_xbpsDetailsCard);

    // ---- Live XBPS operation progress card (hidden while idle) ----
    m_xbpsProgressCard = new QFrame(page);
    m_xbpsProgressCard->setObjectName(QStringLiteral("xbpsProgressCard"));
    m_xbpsProgressCard->setStyleSheet(
        QStringLiteral("QFrame#xbpsProgressCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(stripBg, borderCol));
    auto *progOuter = new QVBoxLayout(m_xbpsProgressCard);
    progOuter->setContentsMargins(12, 8, 12, 8);
    progOuter->setSpacing(6);

    auto *progTopRow = new QHBoxLayout();
    progTopRow->setContentsMargins(0, 0, 0, 0);
    progTopRow->setSpacing(8);

    m_xbpsProgressPhaseLabel = new QLabel(m_xbpsProgressCard);
    QFont phaseFont = pillFont;
    phaseFont.setBold(true);
    m_xbpsProgressPhaseLabel->setFont(phaseFont);
    m_xbpsProgressPhaseLabel->setAlignment(Qt::AlignCenter);
    m_xbpsProgressPhaseLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    progTopRow->addWidget(m_xbpsProgressPhaseLabel, 0, Qt::AlignVCenter);

    m_xbpsProgressStatusLabel = new QLabel(m_xbpsProgressCard);
    m_xbpsProgressStatusLabel->setFont(subFont);
    m_xbpsProgressStatusLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;").arg(m_normalColor.name()));
    m_xbpsProgressStatusLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    progTopRow->addWidget(m_xbpsProgressStatusLabel, 1, Qt::AlignVCenter);

    m_xbpsProgressMetaLabel = new QLabel(m_xbpsProgressCard);
    m_xbpsProgressMetaLabel->setFont(pillFont);
    m_xbpsProgressMetaLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    m_xbpsProgressMetaLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_xbpsProgressMetaLabel->hide();
    progTopRow->addWidget(m_xbpsProgressMetaLabel, 0, Qt::AlignVCenter);

    progOuter->addLayout(progTopRow);

    auto *progBarRow = new QHBoxLayout();
    progBarRow->setContentsMargins(0, 0, 0, 0);
    progBarRow->setSpacing(10);

    m_xbpsProgressBar = new QProgressBar(m_xbpsProgressCard);
    m_xbpsProgressBar->setObjectName(QStringLiteral("xbpsProgressBar"));
    m_xbpsProgressBar->setRange(0, 100);
    m_xbpsProgressBar->setValue(0);
    m_xbpsProgressBar->setTextVisible(false);
    m_xbpsProgressBar->setFixedHeight(8);
    const QString progTrackBg = dark ? QStringLiteral("#1b1e20") : QStringLiteral("#e3e7ec");
    m_xbpsProgressBar->setStyleSheet(
        QStringLiteral("QProgressBar#xbpsProgressBar {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 4px;"
                       "}"
                       "QProgressBar#xbpsProgressBar::chunk {"
                       " background-color: %3;"
                       " border-radius: 3px;"
                       "}")
            .arg(progTrackBg, borderCol, xbpsAccent.name()));
    progBarRow->addWidget(m_xbpsProgressBar, 1, Qt::AlignVCenter);

    m_xbpsProgressPctLabel = new QLabel(QStringLiteral("0%"), m_xbpsProgressCard);
    m_xbpsProgressPctLabel->setFont(phaseFont);
    m_xbpsProgressPctLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    m_xbpsProgressPctLabel->setMinimumWidth(40);
    m_xbpsProgressPctLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    progBarRow->addWidget(m_xbpsProgressPctLabel, 0, Qt::AlignVCenter);

    progOuter->addLayout(progBarRow);
    m_xbpsProgressCard->hide();
    layout->addWidget(m_xbpsProgressCard);

    // ---- Action bar ----
    auto *actionRow = new QHBoxLayout();
    actionRow->setContentsMargins(0, 0, 0, 0);
    actionRow->setSpacing(6);

    m_xbpsClearButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-select-none")),
                                        tr("Clear Selection"),
                                        page);
    m_xbpsClearButton->setMinimumHeight(30);
    m_xbpsClearButton->setToolTip(tr("Uncheck all selected XBPS packages"));
    m_xbpsClearButton->setEnabled(false);
    connect(m_xbpsClearButton, &QPushButton::clicked, this, &MainWindow::onXbpsClearSelection);
    actionRow->addWidget(m_xbpsClearButton);

    m_xbpsCopyCmdButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-copy")),
                                          tr("Copy Command"),
                                          page);
    m_xbpsCopyCmdButton->setMinimumHeight(30);
    m_xbpsCopyCmdButton->setToolTip(tr("Copy the xbps-install command to the clipboard"));
    m_xbpsCopyCmdButton->setEnabled(false);
    connect(m_xbpsCopyCmdButton, &QPushButton::clicked, this, &MainWindow::onXbpsCopyCommand);
    actionRow->addWidget(m_xbpsCopyCmdButton);

    const QString openBrowserLabel = m_browserName.isEmpty()
        ? tr("Open Homepage Domain")
        : tr("Open Homepage Domain in %1").arg(m_browserName);
    m_xbpsHomepageButton = new QPushButton(m_browserIcon, openBrowserLabel, page);
    m_xbpsHomepageButton->setMinimumHeight(30);
    m_xbpsHomepageButton->setToolTip(
        m_browserName.isEmpty()
            ? tr("Open the selected package's homepage in your web browser")
            : tr("Open the selected package's homepage in %1").arg(m_browserName));
    m_xbpsHomepageButton->hide();
    connect(m_xbpsHomepageButton, &QPushButton::clicked, this, &MainWindow::onXbpsOpenHomepage);
    actionRow->addWidget(m_xbpsHomepageButton);

    actionRow->addStretch(1);

    m_xbpsSyncButton = new QPushButton(QIcon::fromTheme(QStringLiteral("view-refresh")),
                                       tr("Sync Repos (sudo)"),
                                       page);
    m_xbpsSyncButton->setMinimumHeight(30);
    m_xbpsSyncButton->setToolTip(
        tr("Synchronize remote XBPS repository metadata from the host mirrors (sudo xbps-install -S)"));
    connect(m_xbpsSyncButton, &QPushButton::clicked, this, &MainWindow::onXbpsSyncClicked);
    actionRow->addWidget(m_xbpsSyncButton);

    m_xbpsInstallButton = new QPushButton(QIcon::fromTheme(QStringLiteral("list-add")),
                                          tr("Install Selected"),
                                          page);
    m_xbpsInstallButton->setMinimumHeight(30);
    m_xbpsInstallButton->setEnabled(false);
    connect(m_xbpsInstallButton, &QPushButton::clicked, this, &MainWindow::onXbpsInstallClicked);
    actionRow->addWidget(m_xbpsInstallButton);

    m_xbpsRemoveDepsCheck = new QCheckBox(tr("Remove unused deps (-R)"), page);
    m_xbpsRemoveDepsCheck->setChecked(true);
    m_xbpsRemoveDepsCheck->setToolTip(
        tr("Also recursively remove unused dependencies that no other installed package requires (xbps-remove -R)"));
    connect(m_xbpsRemoveDepsCheck, &QCheckBox::toggled, this, [this](bool) {
        resolveXbpsRemoveDependencies();
        updateXbpsSummary();
        updateXbpsActionButtons();
    });
    m_xbpsRemoveDepsCheck->hide();
    actionRow->addWidget(m_xbpsRemoveDepsCheck, 0, Qt::AlignVCenter);

    m_xbpsRemoveButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")),
                                         tr("Remove Selected"),
                                         page);
    m_xbpsRemoveButton->setObjectName(QStringLiteral("xbpsRemoveButton"));
    m_xbpsRemoveButton->setMinimumHeight(30);
    m_xbpsRemoveButton->setEnabled(false);
    const QColor redCol = m_critColor;
    const QString redText = dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d");
    m_xbpsRemoveButton->setStyleSheet(
        QStringLiteral(
            "QPushButton#xbpsRemoveButton {"
            "  background-color: rgba(%1, %2, %3, 45);"
            "  color: %4;"
            "  border: 1px solid rgba(%1, %2, %3, 185);"
            "  border-radius: 4px;"
            "  padding: 4px 12px;"
            "  font-weight: 600;"
            "}"
            "QPushButton#xbpsRemoveButton:hover {"
            "  background-color: rgba(%1, %2, %3, 195);"
            "  border: 1px solid %5;"
            "  color: #ffffff;"
            "}"
            "QPushButton#xbpsRemoveButton:pressed {"
            "  background-color: %5;"
            "  color: #ffffff;"
            "}"
            "QPushButton#xbpsRemoveButton:disabled {"
            "  background-color: transparent;"
            "  color: rgba(154, 164, 174, 115);"
            "  border: 1px solid rgba(154, 164, 174, 65);"
            "}")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue())
            .arg(redText, redCol.name()));
    m_xbpsRemoveButton->hide();
    connect(m_xbpsRemoveButton, &QPushButton::clicked, this, &MainWindow::onXbpsRemoveClicked);
    actionRow->addWidget(m_xbpsRemoveButton);

    layout->addLayout(actionRow);

    updateXbpsSummary();
    updateXbpsActionButtons();
    return page;
}

QWidget *MainWindow::buildServicesPage()
{
    RunitServicesPanel::PaletteColors colors;
    colors.normal = m_normalColor;
    colors.positive = m_posColor;
    colors.warning = m_warnColor;
    colors.critical = m_critColor;
    colors.info = m_infoColor;
    colors.muted = m_mutedColor;
    colors.brandAccent = m_brandAccent;

    m_servicesPanel = new RunitServicesPanel(colors, m_tabs);
    m_servicesPanel->setHideTemplates(m_hideRunitTemplates);
    m_servicesPanel->setAllowProtectedServices(m_allowProtectedRunitServices);
    m_servicesPanel->setSkipConfirmDialogs(m_skipConfirmDialogs);

    connect(m_servicesPanel,
            &RunitServicesPanel::statusBannerRequested,
            this,
            [this](KMessageWidget::MessageType type, const QString &text, bool closable) {
                showMessage(type, text, closable);
            });

    connect(m_servicesPanel,
            &RunitServicesPanel::notificationRequested,
            this,
            [this](const QString &title, const QString &body) {
                notify(title, body);
            });

    connect(m_servicesPanel,
            &RunitServicesPanel::sudoPasswordRequested,
            this,
            [this](const QString &actionDesc, QString *passwordOut, bool *acceptedOut) {
                const bool ok = promptSudoPasswordForAction(actionDesc, passwordOut);
                if (acceptedOut) {
                    *acceptedOut = ok;
                }
            });

    connect(m_servicesPanel,
            &RunitServicesPanel::activityLogRequested,
            this,
            [this](int level, const QString &category, const QString &message) {
                LogLevel lvl = LogLevel::Info;
                if (level == 1) lvl = LogLevel::Success;
                else if (level == 2) lvl = LogLevel::Warning;
                else if (level == 3) lvl = LogLevel::Error;
                else if (level == 4) lvl = LogLevel::Detail;
                appendStructuredLog(lvl, category, message);
            });

    connect(m_servicesPanel,
            &RunitServicesPanel::loadingStateChanged,
            this,
            [this](bool active, const QString &subtitle) {
                if (active) {
                    beginWindowLoading(QStringLiteral("services"), subtitle);
                } else {
                    endWindowLoading(QStringLiteral("services"));
                }
            });

    connect(m_servicesPanel,
            &RunitServicesPanel::alertsCountChanged,
            this,
            [this](int alerts) {
                m_runitAlertCount = alerts;
            });

    return m_servicesPanel;
}

QWidget *MainWindow::buildMaintenancePage()
{
    MaintenancePanel::PaletteColors colors;
    colors.normal = m_normalColor;
    colors.positive = m_posColor;
    colors.warning = m_warnColor;
    colors.critical = m_critColor;
    colors.info = m_infoColor;
    colors.muted = m_mutedColor;
    colors.brandAccent = m_brandAccent;

    m_maintenancePanel = new MaintenancePanel(colors, m_tabs);

    connect(m_maintenancePanel,
            &MaintenancePanel::statusBannerRequested,
            this,
            [this](KMessageWidget::MessageType type, const QString &text, bool closable) {
                showMessage(type, text, closable);
            });

    connect(m_maintenancePanel,
            &MaintenancePanel::notificationRequested,
            this,
            [this](const QString &title, const QString &body) {
                notify(title, body);
            });

    connect(m_maintenancePanel,
            &MaintenancePanel::sudoPasswordRequested,
            this,
            [this](const QString &actionDesc, QString *passwordOut, bool *acceptedOut) {
                const bool ok = promptSudoPasswordForAction(actionDesc, passwordOut);
                if (acceptedOut) {
                    *acceptedOut = ok;
                }
            });

    connect(m_maintenancePanel,
            &MaintenancePanel::loadingStateChanged,
            this,
            [this](bool active, const QString &subtitle) {
                if (active) {
                    beginWindowLoading(QStringLiteral("maintenance"), subtitle);
                } else {
                    endWindowLoading(QStringLiteral("maintenance"));
                }
            });

    return m_maintenancePanel;
}

QWidget *MainWindow::buildLogPage()
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(10);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");

    // ---- Compact recessed status header card ----
    auto *statusCard = new QFrame(page);
    statusCard->setObjectName(QStringLiteral("statusCard"));
    statusCard->setStyleSheet(
        QStringLiteral("QFrame#statusCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(palette().color(QPalette::Base).name(), borderCol));
    auto *cardLayout = new QHBoxLayout(statusCard);
    cardLayout->setContentsMargins(12, 8, 12, 8);
    cardLayout->setSpacing(12);

    auto *metaCol = new QVBoxLayout();
    metaCol->setContentsMargins(0, 0, 0, 0);
    metaCol->setSpacing(4);

    // Dynamic-color pill enclosing the live status dot + "Session Activity Log · N entries"
    auto *titleRow = new QHBoxLayout();
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(0);

    m_logTitlePill = new QFrame(statusCard);
    m_logTitlePill->setObjectName(QStringLiteral("logTitlePill"));
    m_logTitlePill->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    auto *titlePillLayout = new QHBoxLayout(m_logTitlePill);
    titlePillLayout->setContentsMargins(9, 3, 9, 3);
    titlePillLayout->setSpacing(0);

    m_logTitleLabel = new QLabel(tr("Session Activity Log"), m_logTitlePill);
    QFont titleFont = m_logTitleLabel->font();
    titleFont.setBold(true);
    m_logTitleLabel->setFont(titleFont);
    titlePillLayout->addWidget(m_logTitleLabel, 0, Qt::AlignVCenter);

    titleRow->addWidget(m_logTitlePill, 0, Qt::AlignVCenter);
    titleRow->addStretch(1);
    metaCol->addLayout(titleRow);

    m_logSubtitleLabel = new QLabel(statusCard);
    QFont subFont = m_logSubtitleLabel->font();
    subFont.setPointSizeF(qMax(8.5, subFont.pointSizeF() - 0.5));
    m_logSubtitleLabel->setFont(subFont);
    m_logSubtitleLabel->setWordWrap(false);
    m_logSubtitleLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    metaCol->addWidget(m_logSubtitleLabel);

    cardLayout->addLayout(metaCol, 1);

    QFont pillFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    pillFont.setPointSize(9);
    auto makeSummaryPill = [&](const QColor &col) -> QLabel * {
        auto *lbl = new QLabel(statusCard);
        lbl->setFont(pillFont);
        lbl->setAlignment(Qt::AlignCenter);
        lbl->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        styleSummaryPill(lbl, col);
        return lbl;
    };

    auto *pillsRow = new QHBoxLayout();
    pillsRow->setContentsMargins(0, 0, 0, 0);
    pillsRow->setSpacing(6);
    m_logPillInfo = makeSummaryPill(m_infoColor);
    m_logPillSuccess = makeSummaryPill(m_posColor);
    m_logPillWarn = makeSummaryPill(m_brandAccent);
    m_logPillError = makeSummaryPill(m_critColor);
    pillsRow->addWidget(m_logPillInfo, 0, Qt::AlignVCenter);
    pillsRow->addWidget(m_logPillSuccess, 0, Qt::AlignVCenter);
    pillsRow->addWidget(m_logPillWarn, 0, Qt::AlignVCenter);
    pillsRow->addWidget(m_logPillError, 0, Qt::AlignVCenter);
    cardLayout->addLayout(pillsRow, 0);

    layout->addWidget(statusCard);

    // ---- Search & filter bar (pure native Breeze controls + magnifying glass) ----
    auto *filterRow = new QHBoxLayout();
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(8);

    m_logSearchEdit = new QLineEdit(page);
    m_logSearchEdit->setPlaceholderText(tr("Filter log entries by message, package, category, or path…"));
    m_logSearchEdit->setClearButtonEnabled(true);
    addBreezeSearchIcon(m_logSearchEdit);
    m_logSearchTimer = new QTimer(this);
    m_logSearchTimer->setSingleShot(true);
    m_logSearchTimer->setInterval(100);
    connect(m_logSearchTimer, &QTimer::timeout, this, &MainWindow::onLogFilterChanged);
    connect(m_logSearchEdit, &QLineEdit::textChanged, this, [this]() {
        if (m_logSearchTimer) {
            m_logSearchTimer->start();
        }
    });
    filterRow->addWidget(m_logSearchEdit, 1);

    m_logLevelFilter = new QComboBox(page);
    m_logLevelFilter->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_logLevelFilter->addItem(tr("All Levels"), QStringLiteral("all"));
    m_logLevelFilter->addItem(tr("Success"), QStringLiteral("success"));
    m_logLevelFilter->addItem(tr("Info"), QStringLiteral("info"));
    m_logLevelFilter->addItem(tr("Warnings"), QStringLiteral("warning"));
    m_logLevelFilter->addItem(tr("Errors"), QStringLiteral("error"));
    m_logLevelFilter->setMinimumWidth(115);
    m_logLevelFilter->setToolTip(tr("Filter log entries by severity level"));
    connect(m_logLevelFilter, &QComboBox::currentIndexChanged, this, &MainWindow::onLogFilterChanged);
    filterRow->addWidget(m_logLevelFilter, 0);

    m_logCategoryFilter = new QComboBox(page);
    m_logCategoryFilter->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_logCategoryFilter->addItem(tr("All Categories"), QStringLiteral("all"));
    m_logCategoryFilter->addItem(tr("System"), QStringLiteral("SYSTEM"));
    m_logCategoryFilter->addItem(tr("Apps"), QStringLiteral("APPS"));
    m_logCategoryFilter->addItem(tr("Orphans"), QStringLiteral("ORPHANS"));
    m_logCategoryFilter->addItem(tr("XBPS"), QStringLiteral("XBPS"));
    m_logCategoryFilter->addItem(tr("AppImage"), QStringLiteral("APPIMAGE"));
    m_logCategoryFilter->addItem(tr("Services"), QStringLiteral("SERVICES"));
    m_logCategoryFilter->addItem(tr("KDE Plasma"), QStringLiteral("KDE"));
    m_logCategoryFilter->addItem(tr("Updater"), QStringLiteral("UPDATE"));
    m_logCategoryFilter->setMinimumWidth(135);
    m_logCategoryFilter->setToolTip(tr("Filter log entries by Nexoid subsystem"));
    connect(m_logCategoryFilter, &QComboBox::currentIndexChanged, this, &MainWindow::onLogFilterChanged);
    filterRow->addWidget(m_logCategoryFilter, 0);

    m_logWrapCheck = new QCheckBox(tr("Wrap lines"), page);
    m_logWrapCheck->setChecked(false);
    m_logWrapCheck->setToolTip(tr("Wrap long log lines to fit the window width"));
    connect(m_logWrapCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_logView) {
            m_logView->setLineWrapMode(checked ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
        }
    });
    filterRow->addWidget(m_logWrapCheck, 0, Qt::AlignVCenter);

    layout->addLayout(filterRow);

    // ---- Color-coded structured activity log view (balanced border padding & slim 5 px scrollbar) ----
    m_logView = new QPlainTextEdit(page);
    m_logView->setObjectName(QStringLiteral("nexoidLogView"));
    m_logView->setReadOnly(true);
    m_logView->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_logView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_logView->document()->setDocumentMargin(4);
    m_logView->setPlaceholderText(tr("Session events, scans, backups, XBPS transactions, and security audits appear here."));
    m_logView->setAccessibleName(tr("Nexoid activity log"));
    {
        const QString baseBg = palette().color(QPalette::Base).name();
        const QString fgCol = palette().color(QPalette::WindowText).name();
        const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);
        m_logView->setStyleSheet(
            QStringLiteral("QPlainTextEdit#nexoidLogView {"
                           "  background-color: %1;"
                           "  color: %6;"
                           "  border: 1px solid %2;"
                           "  border-radius: 5px;"
                           "  padding: 6px 10px;"
                           "  outline: none;"
                           "  selection-background-color: rgba(%3, %4, %5, 85);"
                           "  selection-color: %6;"
                           "}"
                           "QPlainTextEdit#nexoidLogView:focus { border: 1px solid %2; }"
                           "QPlainTextEdit#nexoidLogView::corner { background: transparent; }")
                .arg(baseBg, borderCol)
                .arg(accent.red())
                .arg(accent.green())
                .arg(accent.blue())
                .arg(fgCol)
            + buildBreezeScrollbarCss(QStringLiteral("QPlainTextEdit#nexoidLogView"), accent, true, 26, 3));
    }
    m_logView->setMaximumBlockCount(5000);
    layout->addWidget(m_logView, 1);

    // ---- Footer action bar ----
    auto *footerRow = new QHBoxLayout();
    footerRow->setContentsMargins(0, 0, 0, 0);
    footerRow->setSpacing(8);

    m_logShownLabel = new ElidedLabel(page);
    applyMutedPalette(m_logShownLabel);
    footerRow->addWidget(m_logShownLabel, 1, Qt::AlignVCenter);

    m_logExportButton = new QPushButton(QIcon::fromTheme(QStringLiteral("document-save")), tr("Export Log…"), page);
    m_logExportButton->setMinimumHeight(30);
    m_logExportButton->setToolTip(tr("Save the current session log to a file"));
    connect(m_logExportButton, &QPushButton::clicked, this, &MainWindow::onExportLog);
    footerRow->addWidget(m_logExportButton);

    m_logCopyButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-copy")), tr("Copy"), page);
    m_logCopyButton->setMinimumHeight(30);
    m_logCopyButton->setToolTip(tr("Copy visible log entries to the clipboard (Ctrl+Shift+C)"));
    connect(m_logCopyButton, &QPushButton::clicked, this, &MainWindow::onCopyLog);
    footerRow->addWidget(m_logCopyButton);

    m_logClearButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-clear")), tr("Clear"), page);
    m_logClearButton->setMinimumHeight(30);
    m_logClearButton->setToolTip(tr("Clear the session log"));
    connect(m_logClearButton, &QPushButton::clicked, this, &MainWindow::onClearLog);
    footerRow->addWidget(m_logClearButton);

    layout->addLayout(footerRow);

    updateLogSummary();
    return page;
}

void MainWindow::buildShortcuts()
{
    m_rescanAction = new QAction(tr("Rescan Apps"), this);
    m_rescanAction->setShortcut(QKeySequence(Qt::Key_F5));
    connect(m_rescanAction, &QAction::triggered, this, &MainWindow::onRescanClicked);
    addAction(m_rescanAction);

    m_settingsAction = new QAction(tr("Settings"), this);
    m_settingsAction->setShortcut(QKeySequence::Preferences);
    connect(m_settingsAction, &QAction::triggered, this, &MainWindow::onSettings);
    addAction(m_settingsAction);

    m_findAction = new QAction(tr("Focus Filter"), this);
    m_findAction->setShortcut(QKeySequence::Find);
    connect(m_findAction, &QAction::triggered, this, [this] {
        if (!m_tabs) {
            return;
        }
        const int tab = m_tabs->currentIndex();
        if (tab == kTabApplications && m_appsSubStack) {
            const int sub = m_appsSubStack->currentIndex();
            if (sub == kSubAppsXbps && m_xbpsSearchEdit) {
                m_xbpsSearchEdit->setFocus();
                m_xbpsSearchEdit->selectAll();
            } else if (sub == kSubAppsAppImages && m_appImageSearchEdit) {
                m_appImageSearchEdit->setFocus();
                m_appImageSearchEdit->selectAll();
            } else if (m_searchEdit) {
                m_searchEdit->setFocus();
                m_searchEdit->selectAll();
            }
        } else if (tab == kTabCleanup && m_cleanupSubStack) {
            if (m_cleanupSubStack->currentIndex() == kSubCleanupMaintenance && m_maintenancePanel) {
                m_maintenancePanel->focusSearch();
            }
        } else if (tab == kTabSystem && m_systemSubStack) {
            if (m_systemSubStack->currentIndex() == kSubSystemServices && m_servicesPanel) {
                m_servicesPanel->focusSearch();
            } else if (m_logSearchEdit) {
                m_logSearchEdit->setFocus();
                m_logSearchEdit->selectAll();
            }
        }
    });
    addAction(m_findAction);

    m_copyLogAction = new QAction(tr("Copy Log"), this);
    m_copyLogAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+C")));
    connect(m_copyLogAction, &QAction::triggered, this, &MainWindow::onCopyLog);
    addAction(m_copyLogAction);

    m_quitAction = new QAction(tr("Quit"), this);
    m_quitAction->setShortcut(QKeySequence::Quit);
    connect(m_quitAction, &QAction::triggered, this, &QWidget::close);
    addAction(m_quitAction);

    auto addTabShortcut = [this](const QString &name, const QString &seq, int idx) -> QAction * {
        auto *a = new QAction(name, this);
        a->setShortcut(QKeySequence(seq));
        connect(a, &QAction::triggered, this, [this, idx] {
            navigateTo(idx);
        });
        addAction(a);
        return a;
    };
    m_tabAppsAction = addTabShortcut(tr("Applications"), QStringLiteral("Alt+1"), kTabApplications);
    m_tabCleanupAction = addTabShortcut(tr("Cleanup"), QStringLiteral("Alt+2"), kTabCleanup);
    m_tabSystemAction = addTabShortcut(tr("System"), QStringLiteral("Alt+3"), kTabSystem);

    auto addSubShortcut = [this](const QString &seq, int subIdx) {
        auto *a = new QAction(this);
        a->setShortcut(QKeySequence(seq));
        connect(a, &QAction::triggered, this, [this, subIdx]() {
            if (m_tabs) {
                navigateTo(m_tabs->currentIndex(), subIdx);
            }
        });
        addAction(a);
    };
    addSubShortcut(QStringLiteral("Ctrl+1"), 0);
    addSubShortcut(QStringLiteral("Ctrl+2"), 1);
    addSubShortcut(QStringLiteral("Ctrl+3"), 2);
}

void MainWindow::applyTabTheme()
{
    if (!m_tabs) {
        return;
    }

    // Fixed Breeze blue accent across tabs, selections, and scrollbars.
    const QColor accent = palette().color(QPalette::Highlight);
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString winBg = palette().color(QPalette::Window).name();
    const QString baseBg = palette().color(QPalette::Base).name();
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString fgCol = palette().color(QPalette::WindowText).name();
    const QString mutedFg = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QColor winText = palette().color(QPalette::WindowText);

    const QString css =
        QStringLiteral(
            "QTabWidget::pane {"
            "  border: 1px solid %1;"
            "  border-radius: 5px;"
            "  border-top-left-radius: 0px;"
            "  background-color: %2;"
            "  top: -1px;"
            "}"
            "QTabBar::tab {"
            "  background: transparent;"
            "  color: %3;"
            "  border: 1px solid transparent;"
            "  border-bottom: none;"
            "  border-top-left-radius: 5px;"
            "  border-top-right-radius: 5px;"
            "  padding: 6px 14px;"
            "  margin-right: 2px;"
            "}"
            "QTabBar::tab:hover:!selected {"
            "  color: %4;"
            "  border-top: 2px solid rgba(%5, %6, %7, 130);"
            "}"
            "QTabBar::tab:selected {"
            "  background-color: %2;"
            "  color: %4;"
            "  border: 1px solid %1;"
            "  border-top: 2px solid %8;"
            "  border-bottom: 1px solid %2;"
            "}"
            "QTabBar::tab:disabled {"
            "  color: rgba(%9, %10, %11, 110);"
            "}"
            "QTreeWidget, QTreeView, QPlainTextEdit {"
            "  background-color: %12;"
            "  border: 1px solid %1;"
            "  border-radius: 5px;"
            "  outline: none;"
            "  selection-background-color: rgba(%5, %6, %7, 80);"
            "  selection-color: %4;"
            "}"
            "QTreeWidget:focus, QTreeView:focus, QPlainTextEdit:focus {"
            "  border: 1px solid %1;"
            "}"
            "QTreeWidget QHeaderView::section, QTreeView QHeaderView::section {"
            "  background-color: %13;"
            "  color: %3;"
            "  border: none;"
            "  border-bottom: 1px solid %1;"
            "  border-right: 1px solid %1;"
            "  padding: 4px 8px;"
            "}"
            "QTreeWidget QHeaderView::section:last, QTreeView QHeaderView::section:last {"
            "  border-right: none;"
            "}")
            .arg(borderCol, winBg, mutedFg, fgCol)
            .arg(accent.red())
            .arg(accent.green())
            .arg(accent.blue())
            .arg(accent.name())
            .arg(winText.red())
            .arg(winText.green())
            .arg(winText.blue())
            .arg(baseBg, cardBg)
        + buildBreezeScrollbarCss(QString(), accent, true, 26, 3);

    m_tabs->setStyleSheet(css);
}

void MainWindow::loadSettings()
{
    KSharedConfigPtr config = KSharedConfig::openConfig(QStringLiteral("nexoidrc"));
    const KConfigGroup group = config->group(QStringLiteral("MainWindow"));

    const bool isWayland = (QGuiApplication::platformName() == QLatin1String("wayland"));
    const int savedW = group.readEntry("WindowWidth", 0);
    const int savedH = group.readEntry("WindowHeight", 0);
    const bool savedMax = group.readEntry("WindowMaximized", false);

    if (savedW > 0 && savedH > 0) {
        int w = qMax(minimumWidth(), savedW);
        int h = qMax(minimumHeight(), savedH);
        if (QScreen *scr = QGuiApplication::primaryScreen()) {
            const QRect avail = scr->availableGeometry();
            w = qMin(w, qMax(minimumWidth(), avail.width()));
            h = qMin(h, qMax(minimumHeight(), avail.height()));
        }
        m_normalWindowSize = QSize(w, h);
        resize(m_normalWindowSize);
        m_startMaximized = savedMax;
    } else {
        const QByteArray geometry = group.readEntry("Geometry", QByteArray());
        if (!isWayland && !geometry.isEmpty()) {
            restoreGeometry(geometry);
            if (!isMaximized() && size().isValid()) {
                m_normalWindowSize = size();
            }
        } else if (!isWayland) {
            if (QScreen *scr = QGuiApplication::primaryScreen()) {
                const QRect available = scr->availableGeometry();
                move(available.center() - rect().center());
            }
        }
    }

    const QByteArray splitterState = group.readEntry("Splitter", QByteArray());
    if (!splitterState.isEmpty()) {
        m_splitter->restoreState(splitterState);
    }

    m_autoRefreshEnabled = group.readEntry("AutoRefresh", false);
    m_autoRefreshIntervalSec = qBound(5, group.readEntry("AutoRefreshIntervalSec", 60), 3600);
    m_openTabMenuOnHover = group.readEntry("OpenTabMenuOnHover", false);
    m_blockCloseWhileBusy = group.readEntry("BlockCloseWhileBusy", true);
    m_showTerminalApps = group.readEntry("ShowTerminalApps", false);
    m_hideHostedApps = group.readEntry("HideHostedApps", false);
    m_hideDevLibPackages = group.readEntry("HideDevLibPackages", true);
    const KConfigGroup legacySvcGroup = config->group(QStringLiteral("Services"));
    m_hideRunitTemplates = group.readEntry("HideRunitTemplates", legacySvcGroup.readEntry("HideTemplates", true));
    m_xbpsSecurityAuditEnabled = group.readEntry("XbpsSecurityAudit", true);
    m_autoCheckUpdates = group.readEntry("AutoCheckUpdates", true);
    m_muteUiSounds = group.readEntry("MuteUiSounds", false);
    UiSound::setMuted(m_muteUiSounds);
    m_deleteAppImageSourceByDefault = group.readEntry("DeleteAppImageSourceByDefault", true);
    m_autoTranslateAppImages = group.readEntry("AutoTranslateAppImageDescriptions", true);
    m_alwaysPermanentDelete = group.readEntry("AlwaysPermanentDelete", false);
    m_skipConfirmDialogs = group.readEntry("SkipConfirmDialogs", false);
    m_includeDangerousSystem = group.readEntry("IncludeDangerousSystem", false);
    m_allowProtectedRunitServices = group.readEntry("AllowProtectedRunitServices", false);
    m_welcomeShown = group.readEntry("WelcomeShown", false);

    {
        const QSignalBlocker b2(m_optCreateBackup);
        const QSignalBlocker b3(m_optDeletePermanent);
        const QSignalBlocker b4(m_orphanDeletePermanent);
        m_optCreateBackup->setChecked(group.readEntry("CreateBackup", false));
        m_optDeletePermanent->setChecked(m_alwaysPermanentDelete);
        if (m_orphanDeletePermanent) {
            m_orphanDeletePermanent->setChecked(m_alwaysPermanentDelete);
        }
        if (m_xbpsProxy) {
            m_xbpsProxy->setHideDevLib(m_hideDevLibPackages);
        }
        if (m_xbpsInstalledProxy) {
            m_xbpsInstalledProxy->setHideDevLib(m_hideDevLibPackages);
        }
        if (m_xbpsModel) {
            m_xbpsModel->setAllowProtectedRemoval(m_includeDangerousSystem);
        }
    }
    syncPermanentDeleteLock();
    syncOriginFilterOptions();

    if (m_servicesPanel) {
        m_servicesPanel->setHideTemplates(m_hideRunitTemplates);
        m_servicesPanel->setAllowProtectedServices(m_allowProtectedRunitServices);
        m_servicesPanel->setSkipConfirmDialogs(m_skipConfirmDialogs);
    }
    if (m_maintenancePanel) {
        m_maintenancePanel->loadSettings(config->group(QStringLiteral("Maintenance")));
    }

    const QString savedLang = group.readEntry("Language", QStringLiteral("en_US"));
    const QString normalizedLang =
        (savedLang == QLatin1String("es_ES")) ? QStringLiteral("es_ES") : QStringLiteral("en_US");
    if (normalizedLang == QLatin1String("en_US") && m_language == QLatin1String("en_US")) {
        // UI is already constructed in en_US; avoid redundant full-tree retranslateUi() before show().
        qApp->setProperty("uiLanguage", QStringLiteral("en_US"));
    } else {
        applyLanguage(normalizedLang, false);
    }
}

namespace
{
QString lookupMimeDefaultFast(const QStringList &mimeTypes)
{
    const QString home = QDir::homePath();
    const QStringList files = {
        home + QStringLiteral("/.config/mimeapps.list"),
        home + QStringLiteral("/.local/share/applications/mimeapps.list"),
        QStringLiteral("/etc/xdg/mimeapps.list"),
        QStringLiteral("/usr/share/applications/mimeapps.list"),
    };
    QHash<QString, QString> found;
    for (const QString &filePath : files) {
        QFile f(filePath);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            continue;
        }
        bool inDefault = false;
        while (!f.atEnd()) {
            const QString line = QString::fromUtf8(f.readLine()).trimmed();
            if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
                continue;
            }
            if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
                inDefault = (line == QLatin1String("[Default Applications]"));
                continue;
            }
            if (!inDefault) {
                continue;
            }
            const int eq = line.indexOf(QLatin1Char('='));
            if (eq <= 0) {
                continue;
            }
            const QString key = line.left(eq).trimmed();
            if (found.contains(key)) {
                continue;
            }
            const QString val = line.mid(eq + 1).section(QLatin1Char(';'), 0, 0).trimmed();
            if (!val.isEmpty()) {
                found.insert(key, val);
            }
        }
        for (const QString &mime : mimeTypes) {
            if (const auto it = found.constFind(mime); it != found.constEnd()) {
                return it.value();
            }
        }
    }
    return {};
}
} // namespace

void MainWindow::detectDefaultTextEditor()
{
    m_textEditorName.clear();
    m_textEditorIcon = QIcon::fromTheme(QStringLiteral("document-open"));

    QString desktopFileName = lookupMimeDefaultFast({QStringLiteral("text/plain")});
    if (desktopFileName.isEmpty()) {
        const QString xdgMime = QStandardPaths::findExecutable(QStringLiteral("xdg-mime"));
        if (xdgMime.isEmpty()) {
            return;
        }
        QProcess proc;
        proc.start(xdgMime, {QStringLiteral("query"), QStringLiteral("default"), QStringLiteral("text/plain")});
        if (!proc.waitForFinished(3000)) {
            proc.kill();
            proc.waitForFinished(500);
            return;
        }
        if (proc.exitCode() != 0) {
            return;
        }
        desktopFileName = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    }
    if (desktopFileName.isEmpty()) {
        return;
    }

    for (const auto &dir : DesktopAppScanner::defaultSearchDirs()) {
        const QString candidate = QDir(dir.path).filePath(desktopFileName);
        if (!QFileInfo::exists(candidate)) {
            continue;
        }
        DesktopAppInfo info;
        if (DesktopAppScanner::parseDesktopFile(candidate, dir.defaultOrigin, &info)) {
            if (!info.name.isEmpty()) {
                m_textEditorName = info.name;
            }
            if (!info.iconName.isEmpty()) {
                QIcon themed = QIcon::fromTheme(info.iconName);
                if (!themed.isNull()) {
                    m_textEditorIcon = themed;
                }
            }
            return;
        }
    }
}

void MainWindow::detectDefaultBrowser()
{
    m_browserName.clear();
    m_browserFlatpakId.clear();
    m_browserExecPath.clear();
    m_browserIcon = QIcon::fromTheme(QStringLiteral("internet-web-browser"));

    const QStringList browserMimes = {
        QStringLiteral("x-scheme-handler/https"),
        QStringLiteral("x-scheme-handler/http"),
        QStringLiteral("text/html"),
    };
    QString desktopFileName = lookupMimeDefaultFast(browserMimes);
    if (desktopFileName.isEmpty()) {
        const QString xdgMime = QStandardPaths::findExecutable(QStringLiteral("xdg-mime"));
        if (xdgMime.isEmpty()) {
            return;
        }
        for (const QString &mime : browserMimes) {
            QProcess proc;
            proc.start(xdgMime, {QStringLiteral("query"), QStringLiteral("default"), mime});
            if (!proc.waitForFinished(3000)) {
                proc.kill();
                proc.waitForFinished(500);
                continue;
            }
            if (proc.exitCode() == 0) {
                desktopFileName = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
                if (!desktopFileName.isEmpty()) {
                    break;
                }
            }
        }
    }
    if (desktopFileName.isEmpty()) {
        return;
    }

    for (const auto &dir : DesktopAppScanner::defaultSearchDirs()) {
        const QString candidate = QDir(dir.path).filePath(desktopFileName);
        if (!QFileInfo::exists(candidate)) {
            continue;
        }
        DesktopAppInfo info;
        if (DesktopAppScanner::parseDesktopFile(candidate, dir.defaultOrigin, &info)) {
            if (!info.name.isEmpty()) {
                m_browserName = info.name;
            }
            if (info.origin == AppOrigin::Flatpak && !info.flatpakId.isEmpty()) {
                m_browserFlatpakId = info.flatpakId;
            } else if (!info.resolvedBinaryPath.isEmpty()) {
                m_browserExecPath = info.resolvedBinaryPath;
            }
            if (!info.iconName.isEmpty()) {
                QIcon themed = QIcon::fromTheme(info.iconName);
                if (themed.isNull()) {
                    const QString home = QDir::homePath();
                    const QStringList iconRoots = {
                        home + QStringLiteral("/.local/share/flatpak/exports/share/icons/hicolor"),
                        QStringLiteral("/var/lib/flatpak/exports/share/icons/hicolor"),
                        home + QStringLiteral("/.local/share/icons/hicolor"),
                        QStringLiteral("/usr/local/share/icons/hicolor"),
                        QStringLiteral("/usr/share/icons/hicolor"),
                    };
                    const QStringList sizes = {
                        QStringLiteral("64x64"), QStringLiteral("48x48"),
                        QStringLiteral("128x128"), QStringLiteral("scalable"),
                    };
                    const QStringList exts = {QStringLiteral(".png"), QStringLiteral(".svg")};
                    for (const QString &root : iconRoots) {
                        for (const QString &sz : sizes) {
                            for (const QString &ext : exts) {
                                const QString iconPath = root + QLatin1Char('/') + sz
                                    + QStringLiteral("/apps/") + info.iconName + ext;
                                if (QFileInfo::exists(iconPath)) {
                                    QIcon fileIcon(iconPath);
                                    if (!fileIcon.isNull()) {
                                        themed = fileIcon;
                                        break;
                                    }
                                }
                            }
                            if (!themed.isNull()) {
                                break;
                            }
                        }
                        if (!themed.isNull()) {
                            break;
                        }
                    }
                }
                if (!themed.isNull()) {
                    m_browserIcon = themed;
                }
            }
            return;
        }
    }
}

void MainWindow::syncOriginFilterOptions()
{
    if (!m_originFilter) {
        return;
    }
    const QSignalBlocker blocker(m_originFilter);
    auto syncEntry = [&](const QString &key, const QString &label, bool enabled, const QString &beforeKey = QString()) {
        const int idx = m_originFilter->findData(key);
        if (enabled) {
            if (idx < 0) {
                const int beforeIdx = beforeKey.isEmpty() ? -1 : m_originFilter->findData(beforeKey);
                if (beforeIdx >= 0) {
                    m_originFilter->insertItem(beforeIdx, label, key);
                } else {
                    m_originFilter->addItem(label, key);
                }
            }
        } else if (idx >= 0) {
            if (m_originFilter->currentIndex() == idx) {
                m_originFilter->setCurrentIndex(0);
            }
            m_originFilter->removeItem(idx);
        }
    };
    syncEntry(QStringLiteral("hosted"), tr("Hosted"), !m_hideHostedApps, QStringLiteral("local"));
    syncEntry(QStringLiteral("terminal"), tr("Terminal"), m_showTerminalApps);
    syncEntry(QStringLiteral("system_danger"), tr("System (Danger)"), m_includeDangerousSystem);
    m_originFilter->updateGeometry();
}

void MainWindow::savePreferences()
{
    m_skipSaveSettingsOnClose = false;
    KSharedConfigPtr config = KSharedConfig::openConfig(QStringLiteral("nexoidrc"));
    KConfigGroup group = config->group(QStringLiteral("MainWindow"));

    group.writeEntry("ShowTerminalApps", m_showTerminalApps);
    group.writeEntry("HideHostedApps", m_hideHostedApps);
    group.writeEntry("HideDevLibPackages", m_hideDevLibPackages);
    group.writeEntry("HideRunitTemplates", m_hideRunitTemplates);
    group.writeEntry("XbpsSecurityAudit", m_xbpsSecurityAuditEnabled);
    group.writeEntry("AutoCheckUpdates", m_autoCheckUpdates);
    group.writeEntry("MuteUiSounds", m_muteUiSounds);
    group.writeEntry("DeleteAppImageSourceByDefault", m_deleteAppImageSourceByDefault);
    group.writeEntry("AutoTranslateAppImageDescriptions", m_autoTranslateAppImages);
    group.writeEntry("CreateBackup", m_optCreateBackup->isChecked());
    group.writeEntry("Language", m_language);
    group.writeEntry("AutoRefresh", m_autoRefreshEnabled);
    group.writeEntry("AutoRefreshIntervalSec", m_autoRefreshIntervalSec);
    group.writeEntry("OpenTabMenuOnHover", m_openTabMenuOnHover);
    group.writeEntry("BlockCloseWhileBusy", m_blockCloseWhileBusy);
    group.writeEntry("AlwaysPermanentDelete", m_alwaysPermanentDelete);
    group.writeEntry("SkipConfirmDialogs", m_skipConfirmDialogs);
    group.writeEntry("IncludeDangerousSystem", m_includeDangerousSystem);
    group.writeEntry("AllowProtectedRunitServices", m_allowProtectedRunitServices);
    group.writeEntry("WelcomeShown", m_welcomeShown);
    config->sync();
}

bool MainWindow::hasNonDefaultPreferences() const
{
    const bool backupChecked = m_optCreateBackup && m_optCreateBackup->isChecked();
    return m_autoRefreshEnabled
        || m_autoRefreshIntervalSec != 60
        || m_openTabMenuOnHover
        || !m_blockCloseWhileBusy
        || m_showTerminalApps
        || m_hideHostedApps
        || !m_hideDevLibPackages
        || !m_hideRunitTemplates
        || !m_xbpsSecurityAuditEnabled
        || !m_autoCheckUpdates
        || m_muteUiSounds
        || !m_deleteAppImageSourceByDefault
        || !m_autoTranslateAppImages
        || m_alwaysPermanentDelete
        || m_skipConfirmDialogs
        || m_includeDangerousSystem
        || m_allowProtectedRunitServices
        || backupChecked;
}

void MainWindow::resetPreferencesToDefaults()
{
    const bool needRescan = m_includeDangerousSystem;
    const bool needRebuildApps = m_showTerminalApps || m_hideHostedApps;
    const bool devLibChanged = !m_hideDevLibPackages;

    m_autoRefreshEnabled = false;
    m_autoRefreshIntervalSec = 60;
    m_openTabMenuOnHover = false;
    hideCategoryTabMenu();
    m_blockCloseWhileBusy = true;
    m_showTerminalApps = false;
    m_hideHostedApps = false;
    m_hideDevLibPackages = true;
    m_hideRunitTemplates = true;
    m_xbpsSecurityAuditEnabled = true;
    m_autoCheckUpdates = true;
    m_muteUiSounds = false;
    UiSound::setMuted(false);
    m_deleteAppImageSourceByDefault = true;
    m_autoTranslateAppImages = true;
    m_alwaysPermanentDelete = false;
    m_skipConfirmDialogs = false;
    m_includeDangerousSystem = false;
    m_allowProtectedRunitServices = false;

    if (m_optCreateBackup) {
        const QSignalBlocker b(m_optCreateBackup);
        m_optCreateBackup->setChecked(false);
    }

    onPermanentDeleteToggled(false);
    syncPermanentDeleteLock();
    syncOriginFilterOptions();
    updateAutoRefreshTimer();

    if (devLibChanged) {
        if (m_xbpsProxy) {
            m_xbpsProxy->setHideDevLib(true);
        }
        if (m_xbpsInstalledProxy) {
            m_xbpsInstalledProxy->setHideDevLib(true);
        }
        updateXbpsSummary();
    }
    if (m_xbpsModel) {
        m_xbpsModel->setAllowProtectedRemoval(false);
    }
    if (m_servicesPanel) {
        m_servicesPanel->setHideTemplates(true);
        m_servicesPanel->setAllowProtectedServices(false);
        m_servicesPanel->setSkipConfirmDialogs(false);
    }

    savePreferences();

    if (needRescan) {
        const QString keepId = currentApp() ? currentApp()->desktopId : QString();
        rescanAll(keepId, false);
    } else if (needRebuildApps) {
        const QString keepId = currentApp() ? currentApp()->desktopId : QString();
        rebuildAppList(keepId);
    }

    appendStructuredLog(LogLevel::Success,
                        QStringLiteral("SYSTEM"),
                        tr("Settings restored to default values."));
    showMessage(KMessageWidget::Positive,
                tr("Settings restored to default values."),
                true);
}

void MainWindow::saveSettings()
{
    KSharedConfigPtr config = KSharedConfig::openConfig(QStringLiteral("nexoidrc"));
    KConfigGroup group = config->group(QStringLiteral("MainWindow"));

    const bool maximized = isMaximized();
    QSize normalSz = m_normalWindowSize;
    if (!maximized && !isFullScreen() && !isMinimized() && size().isValid()) {
        normalSz = size();
    }
    if (normalSz.isValid() && normalSz.width() >= minimumWidth() && normalSz.height() >= minimumHeight()) {
        group.writeEntry("WindowWidth", normalSz.width());
        group.writeEntry("WindowHeight", normalSz.height());
    }
    group.writeEntry("WindowMaximized", maximized);
    if (QGuiApplication::platformName() == QLatin1String("wayland")) {
        group.deleteEntry("Geometry");
    } else {
        group.writeEntry("Geometry", saveGeometry());
    }
    group.writeEntry("Splitter", m_splitter->saveState());
    if (m_maintenancePanel) {
        KConfigGroup maintGroup = config->group(QStringLiteral("Maintenance"));
        m_maintenancePanel->saveSettings(maintGroup);
    }
    config->sync();
    savePreferences();
}

void MainWindow::applyLanguage(const QString &langCode, bool saveToConfig)
{
    const QString normalized =
        (langCode == QLatin1String("es_ES")) ? QStringLiteral("es_ES") : QStringLiteral("en_US");

    qApp->setProperty("uiLanguage", normalized);

    if (m_appTranslator) {
        qApp->removeTranslator(m_appTranslator.get());
        m_appTranslator.reset();
    }
    if (m_qtTranslator) {
        qApp->removeTranslator(m_qtTranslator.get());
        m_qtTranslator.reset();
    }

    if (normalized == QLatin1String("es_ES")) {
        auto appTr = std::make_unique<QTranslator>();
        if (appTr->load(QStringLiteral(":/i18n/nexoid_es_ES.qm"))) {
            qApp->installTranslator(appTr.get());
            m_appTranslator = std::move(appTr);
        }
        auto qtTr = std::make_unique<QTranslator>();
        if (qtTr->load(QStringLiteral("qtbase_es"),
                       QLibraryInfo::path(QLibraryInfo::TranslationsPath))) {
            qApp->installTranslator(qtTr.get());
            m_qtTranslator = std::move(qtTr);
        }
    }

    m_language = normalized;

    if (saveToConfig) {
        KSharedConfigPtr config = KSharedConfig::openConfig(QStringLiteral("nexoidrc"));
        KConfigGroup group = config->group(QStringLiteral("MainWindow"));
        group.writeEntry("Language", m_language);
        config->sync();
    }

    retranslateUi();
}

void MainWindow::retranslateUi()
{
    setWindowTitle(tr("Nexoid"));

    if (m_brandSubtitleLabel) {
        m_brandSubtitleLabel->setText(tr("Multi-purpose tool for Void Linux with KDE Plasma"));
    }
    if (m_rescanButton) {
        m_rescanButton->setText(tr("Analyze && Refresh"));
        updateRescanButtonContext();
    }
    if (m_settingsButton) {
        m_settingsButton->setText(tr("Settings"));
        m_settingsButton->setToolTip(tr("Open Nexoid settings (Ctrl+,)"));
    }
    if (m_aboutButton) {
        m_aboutButton->setText(tr("About this project"));
        m_aboutButton->setToolTip(tr("About Nexoid"));
    }

    if (m_tabs) {
        m_tabs->setTabText(kTabApplications, tr("Applications"));
        m_tabs->setTabText(kTabCleanup, tr("Cleanup"));
        m_tabs->setTabText(kTabSystem, tr("System"));
        m_tabs->setTabToolTip(
            kTabApplications, tr("Manage installed launcher apps, browse and install Void Linux XBPS packages, and manage isolated AppImages."));
        m_tabs->setTabToolTip(
            kTabCleanup, tr("Run Void Linux + KDE Plasma maintenance diagnostics, cleanups, quick updates, and clean orphan leftovers."));
        m_tabs->setTabToolTip(
            kTabSystem, tr("Manage Void Linux runit services in /etc/sv and /var/service and inspect the chronological Nexoid session log."));
    }

    if (m_searchEdit) {
        m_searchEdit->setPlaceholderText(tr("Filter apps…"));
    }
    if (m_originFilter) {
        const QSignalBlocker blocker(m_originFilter);
        for (int i = 0; i < m_originFilter->count(); ++i) {
            const QString key = m_originFilter->itemData(i).toString();
            if (key == QLatin1String("all")) {
                m_originFilter->setItemText(i, tr("All"));
            } else if (key == QLatin1String("flatpak")) {
                m_originFilter->setItemText(i, tr("Flatpak"));
            } else if (key == QLatin1String("native")) {
                m_originFilter->setItemText(i, tr("XBPS"));
            } else if (key == QLatin1String("appimage")) {
                m_originFilter->setItemText(i, tr("AppImage"));
            } else if (key == QLatin1String("hosted")) {
                m_originFilter->setItemText(i, tr("Hosted"));
            } else if (key == QLatin1String("local")) {
                m_originFilter->setItemText(i, tr("Local"));
            } else if (key == QLatin1String("terminal")) {
                m_originFilter->setItemText(i, tr("Terminal"));
            } else if (key == QLatin1String("system_danger")) {
                m_originFilter->setItemText(i, tr("System (Danger)"));
            }
        }
        m_originFilter->setToolTip(tr("Filter applications by installation source"));
        m_originFilter->updateGeometry();
    }
    updateAppSortButtonUi();
    if (m_orphanSortSizeButton) {
        m_orphanSortSizeButton->setText(tr("Largest First"));
        m_orphanSortSizeButton->setToolTip(tr("Sort orphan leftovers by real disk size (largest first)"));
    }
    if (m_appList) {
        m_appList->setAccessibleName(tr("Installed KDE launcher applications"));
    }

    if (m_optionsBox) {
        m_optionsBox->setTitle(tr("Options"));
    }
    if (m_optCreateBackup) {
        m_optCreateBackup->setText(tr("Create .tar.zst backup before reset"));
        m_optCreateBackup->setToolTip(
            tr("Archive selected items to ~/Documents/AppBackups before deleting them. Aborts reset if backup fails."));
    }
    if (m_optDeletePermanent) {
        m_optDeletePermanent->setText(tr("Delete permanently (skip Trash)"));
    }

    if (m_closeAppButton) {
        m_closeAppButton->setText(tr("Close App"));
        m_closeAppButton->setToolTip(tr("Gracefully close the running application before resetting its config"));
    }
    if (m_detailsToggleTextLabel) {
        m_detailsToggleTextLabel->setText(m_detailsExpanded ? tr("Hide details") : tr("View details"));
    }
    if (m_pathsTree) {
        m_pathsTree->setHeaderLabels({tr("Location"), tr("Category"), tr("Size"), tr("Contents")});
        m_pathsTree->headerItem()->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
        m_pathsTree->setAccessibleName(tr("Detected configuration and cache paths"));
    }

    const QString openFileLabel = m_textEditorName.isEmpty()
        ? tr("Open File")
        : tr("Open in %1").arg(m_textEditorName);
    const QString openFileTip = m_textEditorName.isEmpty()
        ? tr("Open this text file in the default text editor")
        : tr("Open this text file in %1").arg(m_textEditorName);

    if (m_openFileButton) {
        m_openFileButton->setText(openFileLabel);
        m_openFileButton->setToolTip(openFileTip);
    }
    if (m_safeDefaultsButton) {
        m_safeDefaultsButton->setText(tr("Safe Defaults"));
        m_safeDefaultsButton->setToolTip(
            tr("Select Config, Cache, and State only (uncheck Data and Flatpak Override)"));
    }
    if (m_copyPathButton) {
        m_copyPathButton->setText(tr("Copy Path"));
        m_copyPathButton->setToolTip(tr("Copy the selected full path to the clipboard"));
    }
    if (m_openBinaryButton) {
        m_openBinaryButton->setText(tr("Binary Folder"));
        m_openBinaryButton->setToolTip(
            tr("Open the directory containing this application's binary in Dolphin"));
    }
    if (m_updateAppImageOverviewButton) {
        m_updateAppImageOverviewButton->setText(tr("Update AppImage…"));
        m_updateAppImageOverviewButton->setToolTip(
            tr("Replace this installed AppImage with a newer file and update its desktop entry while keeping its configs and data"));
    }
    if (m_resetButton) {
        m_resetButton->setToolTip(
            tr("Remove the checked items to reset this application to default settings"));
    }
    if (m_uninstallButton) {
        m_uninstallButton->setText(tr("Uninstall App"));
    }

    if (m_orphanSubtitleLabel) {
        m_orphanSubtitleLabel->setText(
            tr("Leftover configs, caches, and folders from uninstalled apps — unchecked by default for safety."));
    }
    if (m_orphanEmptyTitle) {
        m_orphanEmptyTitle->setText(tr("No orphan leftovers detected"));
    }
    if (m_orphanEmptySub) {
        m_orphanEmptySub->setText(
            tr("Every config, cache, state, and Flatpak folder in your home directory belongs to an installed app or core desktop component."));
    }
    if (m_orphansTree) {
        m_orphansTree->setHeaderLabels({tr("Location"), tr("Type"), tr("Size"), tr("Contents & Reason")});
        m_orphansTree->headerItem()->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
        m_orphansTree->setAccessibleName(tr("Orphan application leftovers"));
    }
    if (m_orphanDetailsToggleTextLabel) {
        m_orphanDetailsToggleTextLabel->setText(m_orphanDetailsExpanded ? tr("Hide details") : tr("View details"));
    }
    if (m_selectSafeOrphansButton) {
        m_selectSafeOrphansButton->setText(tr("Select Safe Orphans"));
        m_selectSafeOrphansButton->setToolTip(
            tr("Check all real orphan leftovers while skipping KDE plasma-browser-integration stubs"));
    }
    if (m_clearOrphansButton) {
        m_clearOrphansButton->setText(tr("Clear Selection"));
        m_clearOrphansButton->setToolTip(tr("Uncheck all orphan items"));
    }
    if (m_orphanOpenFileButton) {
        m_orphanOpenFileButton->setText(openFileLabel);
        m_orphanOpenFileButton->setToolTip(openFileTip);
    }
    if (m_orphanCopyButton) {
        m_orphanCopyButton->setText(tr("Copy Path"));
    }
    if (m_orphanDeletePermanent) {
        m_orphanDeletePermanent->setText(tr("Delete permanently"));
    }
    syncPermanentDeleteLock();

    if (m_xbpsSearchEdit) {
        m_xbpsSearchEdit->setPlaceholderText(tr("Search XBPS packages by name or description…"));
    }
    if (m_xbpsRepoFilter) {
        populateXbpsRepoFilter();
        m_xbpsRepoFilter->setToolTip(tr("Filter packages by host XBPS repository"));
    }
    if (m_xbpsOnlySelectedCheck) {
        m_xbpsOnlySelectedCheck->setText(tr("Selected only"));
        m_xbpsOnlySelectedCheck->setToolTip(
            tr("Show only packages queued in this section and their auto-resolved dependencies"));
    }
    if (m_xbpsOnlyNexoidCheck) {
        m_xbpsOnlyNexoidCheck->setToolTip(
            tr("Show only installed XBPS packages that were installed through Nexoid"));
    }
    if (m_xbpsRemoveDepsCheck) {
        m_xbpsRemoveDepsCheck->setText(tr("Remove unused deps (-R)"));
        m_xbpsRemoveDepsCheck->setToolTip(
            tr("Also recursively remove unused dependencies that no other installed package requires (xbps-remove -R)"));
    }
    if (m_xbpsTree) {
        m_xbpsTree->setAccessibleName(tr("Available XBPS repository packages"));
    }
    if (m_xbpsInstalledTree) {
        m_xbpsInstalledTree->setAccessibleName(tr("Installed XBPS packages"));
    }
    if (m_xbpsDetailsToggleTextLabel) {
        m_xbpsDetailsToggleTextLabel->setText(m_xbpsDetailsExpanded ? tr("Hide details") : tr("View details"));
    }
    if (m_xbpsModel) {
        m_xbpsModel->retranslate();
    }
    if (m_xbpsClearButton) {
        m_xbpsClearButton->setText(tr("Clear Selection"));
        m_xbpsClearButton->setToolTip(tr("Uncheck all selected XBPS packages"));
    }
    if (m_xbpsCopyCmdButton) {
        m_xbpsCopyCmdButton->setText(tr("Copy Command"));
        m_xbpsCopyCmdButton->setToolTip(tr("Copy the xbps-install command to the clipboard"));
    }
    if (m_xbpsHomepageButton) {
        m_xbpsHomepageButton->setIcon(m_browserIcon);
        m_xbpsHomepageButton->setText(
            m_browserName.isEmpty()
                ? tr("Open Homepage Domain")
                : tr("Open Homepage Domain in %1").arg(m_browserName));
        m_xbpsHomepageButton->setToolTip(
            m_browserName.isEmpty()
                ? tr("Open the selected package's homepage in your web browser")
                : tr("Open the selected package's homepage in %1").arg(m_browserName));
    }
    if (m_xbpsSyncButton) {
        m_xbpsSyncButton->setText(tr("Sync Repos (sudo)"));
        m_xbpsSyncButton->setToolTip(tr("Synchronize remote XBPS repository metadata from the host mirrors (sudo xbps-install -S)"));
    }

    if (m_appImageSubtitleLabel) {
        m_appImageSubtitleLabel->setText(
            tr("Install AppImages into %1/<app>/ with isolated configs and desktop entries — drop an .AppImage here or click Install.")
                .arg(m_appImageManager.rootDir()));
    }
    if (m_appImageSearchEdit) {
        m_appImageSearchEdit->setPlaceholderText(tr("Filter installed AppImages by name, version, or folder…"));
    }
    if (m_appImageEmptyTitle) {
        m_appImageEmptyTitle->setText(tr("No AppImages installed yet"));
    }
    if (m_appImageEmptySub) {
        m_appImageEmptySub->setText(
            tr("Install any .AppImage into %1/<app>/ as a desktop app with its own isolated config, cache, state, and data folders.")
                .arg(m_appImageManager.rootDir()));
    }
    if (m_appImageEmptyInstallButton) {
        m_appImageEmptyInstallButton->setText(tr("Install AppImage…"));
    }
    if (m_appImagesTree) {
        m_appImagesTree->setHeaderLabels({tr("Application"), tr("Version"), tr("Size"), tr("Storage"), tr("Folder")});
        m_appImagesTree->headerItem()->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
        m_appImagesTree->setAccessibleName(tr("Nexoid-installed AppImages"));
    }
    if (m_appImageDetailsToggleTextLabel) {
        m_appImageDetailsToggleTextLabel->setText(m_appImageDetailsExpanded ? tr("Hide details") : tr("View details"));
    }
    if (m_appImageLaunchButton) {
        m_appImageLaunchButton->setText(tr("Launch App"));
        m_appImageLaunchButton->setToolTip(tr("Launch the selected AppImage using its Nexoid launcher wrapper"));
    }
    if (m_appImageOpenFolderButton) {
        m_appImageOpenFolderButton->setText(tr("Open Folder"));
        m_appImageOpenFolderButton->setToolTip(tr("Open the dedicated /nexoidappimg/<app>/ folder in Dolphin"));
    }
    if (m_appImageInspectButton) {
        m_appImageInspectButton->setText(tr("Inspect Configs"));
        m_appImageInspectButton->setToolTip(tr("Open this AppImage in Installed Apps to inspect or reset its configs, cache, and data"));
    }
    if (m_appImageCopyPathButton) {
        m_appImageCopyPathButton->setText(tr("Copy Path"));
        m_appImageCopyPathButton->setToolTip(tr("Copy the AppImage folder path to the clipboard"));
    }
    if (m_appImageInstallButton) {
        m_appImageInstallButton->setText(tr("Install AppImage…"));
        m_appImageInstallButton->setToolTip(tr("Select an .AppImage file to install into /nexoidappimg/<app>/ and create its desktop entry"));
    }
    if (m_appImageUpdateButton) {
        m_appImageUpdateButton->setText(tr("Update AppImage…"));
        m_appImageUpdateButton->setToolTip(tr("Choose a newer .AppImage file to replace the executable and update its desktop entry while preserving configs and data"));
    }
    if (m_appImageUninstallButton) {
        m_appImageUninstallButton->setText(tr("Uninstall AppImage"));
        m_appImageUninstallButton->setToolTip(tr("Remove this AppImage, its desktop entry, and optionally its isolated config/data folders"));
    }

    if (m_logSearchEdit) {
        m_logSearchEdit->setPlaceholderText(tr("Filter log entries by message, package, category, or path…"));
    }
    if (m_logLevelFilter) {
        const QSignalBlocker blocker(m_logLevelFilter);
        m_logLevelFilter->setItemText(0, tr("All Levels"));
        m_logLevelFilter->setItemText(1, tr("Success"));
        m_logLevelFilter->setItemText(2, tr("Info"));
        m_logLevelFilter->setItemText(3, tr("Warnings"));
        m_logLevelFilter->setItemText(4, tr("Errors"));
        m_logLevelFilter->setToolTip(tr("Filter log entries by severity level"));
        m_logLevelFilter->updateGeometry();
    }
    if (m_logCategoryFilter) {
        const QSignalBlocker blocker(m_logCategoryFilter);
        m_logCategoryFilter->setItemText(0, tr("All Categories"));
        m_logCategoryFilter->setItemText(1, tr("System"));
        m_logCategoryFilter->setItemText(2, tr("Apps"));
        m_logCategoryFilter->setItemText(3, tr("Orphans"));
        m_logCategoryFilter->setItemText(4, tr("XBPS"));
        m_logCategoryFilter->setItemText(5, tr("AppImage"));
        m_logCategoryFilter->setItemText(6, tr("Services"));
        m_logCategoryFilter->setItemText(7, tr("KDE Plasma"));
        m_logCategoryFilter->setItemText(8, tr("Updater"));
        m_logCategoryFilter->setToolTip(tr("Filter log entries by Nexoid subsystem"));
        m_logCategoryFilter->updateGeometry();
    }
    if (m_servicesPanel) {
        m_servicesPanel->retranslateUi();
    }
    if (m_maintenancePanel) {
        m_maintenancePanel->retranslateUi();
    }
    if (m_logWrapCheck) {
        m_logWrapCheck->setText(tr("Wrap lines"));
        m_logWrapCheck->setToolTip(tr("Wrap long log lines to fit the window width"));
    }
    if (m_logExportButton) {
        m_logExportButton->setText(tr("Export Log…"));
        m_logExportButton->setToolTip(tr("Save the current session log to a file"));
    }
    if (m_logCopyButton) {
        m_logCopyButton->setText(tr("Copy"));
        m_logCopyButton->setToolTip(tr("Copy visible log entries to the clipboard (Ctrl+Shift+C)"));
    }
    if (m_logClearButton) {
        m_logClearButton->setText(tr("Clear"));
        m_logClearButton->setToolTip(tr("Clear the session log"));
    }
    if (m_logView) {
        m_logView->setPlaceholderText(tr("Session events, scans, backups, XBPS transactions, and security audits appear here."));
        m_logView->setAccessibleName(tr("Nexoid activity log"));
    }
    updateLogSummary();

    if (m_rescanAction) {
        m_rescanAction->setText(tr("Rescan Apps"));
    }
    if (m_settingsAction) {
        m_settingsAction->setText(tr("Settings"));
    }
    if (m_findAction) {
        m_findAction->setText(tr("Focus Filter"));
    }
    if (m_copyLogAction) {
        m_copyLogAction->setText(tr("Copy Log"));
    }
    if (m_quitAction) {
        m_quitAction->setText(tr("Quit"));
    }
    if (m_updateBannerAction && m_pendingUpdateInfo.ok && m_pendingUpdateInfo.updateAvailable) {
        m_updateBannerAction->setText(tr("Update to %1…").arg(m_pendingUpdateInfo.latestTag));
        if (m_messageWidget && m_messageWidget->actions().contains(m_updateBannerAction)) {
            m_messageWidget->setWordWrap(false);
            m_messageWidget->setCloseButtonVisible(false);
            m_messageWidget->setText(
                tr("A new version of Nexoid (%1) is available (installed: v%2).")
                    .arg(m_pendingUpdateInfo.latestTag, m_pendingUpdateInfo.currentVersion));
        }
    }
    if (m_tabAppsAction) {
        m_tabAppsAction->setText(tr("Applications"));
    }
    if (m_tabCleanupAction) {
        m_tabCleanupAction->setText(tr("Cleanup"));
    }
    if (m_tabSystemAction) {
        m_tabSystemAction->setText(tr("System"));
    }

    // Refresh live views so dynamic labels, categories, and button captions update immediately.
    const bool rescanPending = m_windowLoadingMessages.contains(QStringLiteral("rescan"));
    if (!rescanPending) {
        const QString keepId = currentApp() ? currentApp()->desktopId : QString();
        const QString keepSlug = currentInstalledAppImage() ? currentInstalledAppImage()->slug : QString();
        rebuildAppList(keepId);
        populateOrphansTab();
        populateAppImagesTab(keepSlug);
    } else {
        if (m_appsTitleLabel && m_appList) {
            const int visible = m_appList->count();
            const QString blueHex = palette().color(QPalette::Highlight).name();
            m_appsTitleLabel->setText(
                QStringLiteral("%1 · <span style=\"color:%2;\">%3</span> %4")
                    .arg(tr("Installed Apps").toHtmlEscaped(), blueHex)
                    .arg(visible)
                    .arg(tr("in total").toHtmlEscaped()));
            m_appsTitleLabel->adjustSize();
            m_appsTitleLabel->move(12, qMax(0, 10 - m_appsTitleLabel->height() / 2));
            m_appsTitleLabel->raise();
        }
        if (m_orphanTitleLabel) {
            m_orphanTitleLabel->setText(tr("Scanning for orphan leftovers…"));
            styleDynamicTitlePill(m_orphanTitlePill, m_orphanTitleLabel, m_infoColor);
        }
    }
    if (m_windowLoadingOverlay && m_windowLoadingOverlay->isLoading() && !m_windowLoadingOrder.isEmpty()) {
        const QString &activeKey = m_windowLoadingOrder.last();
        if (activeKey == QLatin1String("rescan")) {
            m_windowLoadingMessages.insert(
                activeKey,
                m_rescanFromAutoRefresh ? tr("Auto-refreshing installed applications…")
                                        : tr("Analyzing installed applications…"));
        } else if (activeKey == QLatin1String("xbps_catalog")) {
            m_windowLoadingMessages.insert(activeKey, tr("Reading configured XBPS repositories from this host…"));
        } else if (activeKey == QLatin1String("kde_refresh")) {
            m_windowLoadingMessages.insert(activeKey, tr("Refreshing KDE Plasma desktop…"));
        }
        m_windowLoadingOverlay->setMessage(tr("Loading…"), m_windowLoadingMessages.value(activeKey));
    }
    updatePathActionButtons();
    updateOrphanActionButtons();
    updateXbpsSummary();
    if (m_xbpsCatalogLoaded) {
        onXbpsCurrentRowChanged();
    } else {
        updateXbpsActionButtons();
    }
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    if (m_tabPopupVisible) {
        m_suppressedHoverTabIdx = -1;
        hideCategoryTabMenu();
    }
    if (isVisible()
        && !(windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen | Qt::WindowMinimized))) {
        m_normalWindowSize = event->size();
    }
}

QString MainWindow::activeBlockingOperationName() const
{
    if (m_xbpsActionBusy) {
        return tr("an XBPS package operation");
    }
    if (m_uninstallBusy) {
        return tr("an application uninstallation");
    }
    if (m_appImageActionBusy) {
        return tr("an AppImage operation");
    }
    if (m_maintenancePanel && m_maintenancePanel->isRunning()) {
        return tr("a Maintenance job");
    }
    if (m_servicesPanel && m_servicesPanel->isBusy()) {
        return tr("a Services (runit) operation");
    }
    if (m_kdeRefreshBusy) {
        return tr("a KDE Plasma desktop refresh");
    }
    if (m_updateApplyBusy) {
        return tr("a Nexoid update");
    }
    return {};
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_blockCloseWhileBusy) {
        const QString activeOp = activeBlockingOperationName();
        if (!activeOp.isEmpty()) {
            event->ignore();
            showMessage(KMessageWidget::Warning,
                        tr("Cannot close Nexoid while %1 is running. Wait for it to finish or override this protection in Settings → Danger Zone.")
                            .arg(activeOp),
                        true);
            return;
        }
    }
    if (m_windowLoadingOverlay) {
        m_windowLoadingOverlay->stopLoading(true);
    }
    for (KNotification *notif : findChildren<KNotification *>(QString(), Qt::FindDirectChildrenOnly)) {
        if (notif) {
            notif->close();
        }
    }
    stopRescanWorker();
    stopSizeWorker();
    stopXbpsCatalogWorker();
    stopTrackedWorkers();
    if (m_servicesPanel) {
        m_servicesPanel->stopWorkers();
    }
    if (m_maintenancePanel) {
        m_maintenancePanel->stopIfRunning(true);
    }
    if (!m_skipSaveSettingsOnClose) {
        saveSettings();
    }
    QMainWindow::closeEvent(event);
}

void MainWindow::syncPermanentDeleteLock()
{
    const bool locked = m_alwaysPermanentDelete;
    if (locked) {
        onPermanentDeleteToggled(true);
    }
    if (m_optDeletePermanent) {
        m_optDeletePermanent->setEnabled(!locked);
        m_optDeletePermanent->setToolTip(
            locked
                ? tr("Locked on by \"Always delete permanently\" in Settings.")
                : tr("Permanently remove files instead of moving them to Trash. Enable \"Always delete permanently\" in Settings to keep this active on every launch."));
    }
    if (m_orphanDeletePermanent) {
        m_orphanDeletePermanent->setEnabled(!locked);
        m_orphanDeletePermanent->setToolTip(
            locked
                ? tr("Locked on by \"Always delete permanently\" in Settings.")
                : tr("Permanently remove selected orphans instead of moving them to Trash. Synced with Options; enable \"Always delete permanently\" in Settings to keep it active on every launch."));
    }
}

void MainWindow::setupAutoRefreshTimer()
{
    m_autoRefreshTimer = new QTimer(this);
    m_autoRefreshTimer->setSingleShot(false);

    connect(m_autoRefreshTimer, &QTimer::timeout, this, [this] {
        if (!m_autoRefreshEnabled
            || !isVisible()
            || isMinimized()
            || m_uninstallBusy
            || m_xbpsActionBusy
            || m_appImageActionBusy
            || m_kdeRefreshBusy
            || m_updateApplyBusy
            || (m_maintenancePanel && m_maintenancePanel->isRunning())
            || (m_servicesPanel && m_servicesPanel->isBusy())
            || QApplication::activeModalWidget()) {
            return;
        }
        const QString keepId = currentApp() ? currentApp()->desktopId : QString();
        rescanAll(keepId, true);
    });

    updateAutoRefreshTimer();
}

void MainWindow::updateAutoRefreshTimer()
{
    if (!m_autoRefreshTimer) {
        return;
    }

    m_autoRefreshIntervalSec = qBound(5, m_autoRefreshIntervalSec, 3600);
    if (!m_autoRefreshEnabled) {
        m_autoRefreshTimer->stop();
        return;
    }

    m_autoRefreshTimer->start(m_autoRefreshIntervalSec * 1000);
}

void MainWindow::stopRescanWorker()
{
    ++m_rescanGeneration;
    if (m_rescanCancel) {
        m_rescanCancel->store(true, std::memory_order_relaxed);
    }
    if (m_rescanThread) {
        QPointer<QThread> thread = m_rescanThread;
        m_rescanThread = nullptr;
        thread->requestInterruption();
        if (thread->isRunning()) {
            thread->wait(3000);
        }
    }
}

void MainWindow::beginWindowLoading(const QString &key, const QString &subtitle)
{
    if (key.isEmpty()) {
        return;
    }
    if (!m_windowLoadingOrder.contains(key)) {
        m_windowLoadingOrder.append(key);
    }
    m_windowLoadingMessages.insert(key, subtitle);
    if (m_windowLoadingOverlay) {
        m_windowLoadingOverlay->startLoading(tr("Loading…"), subtitle);
    }
}

void MainWindow::endWindowLoading(const QString &key)
{
    if (key.isEmpty()) {
        return;
    }
    m_windowLoadingOrder.removeAll(key);
    m_windowLoadingMessages.remove(key);
    if (!m_windowLoadingOverlay) {
        return;
    }
    if (m_windowLoadingOrder.isEmpty()) {
        m_windowLoadingOverlay->stopLoading();
        if (m_pendingRescanCompleteBanner) {
            m_pendingRescanCompleteBanner = false;
            int totalLocations = 0;
            for (const DesktopAppInfo &a : m_apps) {
                totalLocations += a.paths.size();
            }
            showMessage(KMessageWidget::Information,
                        tr("Live analysis complete: %1 apps (%2 locations) and %3 orphan leftovers detected.")
                            .arg(m_apps.size())
                            .arg(totalLocations)
                            .arg(m_orphans.size()),
                        true);
        }
    } else {
        const QString &activeKey = m_windowLoadingOrder.last();
        m_windowLoadingOverlay->setMessage(tr("Loading…"), m_windowLoadingMessages.value(activeKey));
    }
}

void MainWindow::rescanAll(const QString &preserveDesktopId, bool fromLiveWatcher)
{
    if (m_autoRefreshTimer) {
        m_autoRefreshTimer->stop();
    }
    stopRescanWorker();
    stopSizeWorker();
    m_iconCache.clear();
    m_rescanFromAutoRefresh = fromLiveWatcher;
    if (m_orphanTitleLabel) {
        m_orphanTitleLabel->setText(tr("Scanning for orphan leftovers…"));
        styleDynamicTitlePill(m_orphanTitlePill, m_orphanTitleLabel, m_infoColor);
    }
    beginWindowLoading(
        QStringLiteral("rescan"),
        fromLiveWatcher ? tr("Auto-refreshing installed applications…")
                        : tr("Analyzing installed applications…"));

    const quint64 rescanGen = ++m_rescanGeneration;
    auto cancelFlag = std::make_shared<std::atomic_bool>(false);
    m_rescanCancel = cancelFlag;

    const bool includeDangerous = m_includeDangerousSystem;
    const QString keepAppImageSlug = currentInstalledAppImage() ? currentInstalledAppImage()->slug : QString();
    const QString homeDir = QDir::homePath();
    const QString appImageRoot = m_appImageManager.rootDir();

    struct RescanSnapshot {
        QVector<DesktopAppInfo> apps;
        QVector<OrphanItem> orphans;
        QVector<InstalledAppImage> appImages;
        ProcessMonitor procMon;
        int totalLocations = 0;
        int xbpsCount = 0;
        int flatpakCount = 0;
        int appImageCount = 0;
        int localCount = 0;
        int runningCount = 0;
    };

    QPointer<MainWindow> guard(this);
    QThread *rescanThread = QThread::create([guard,
                                      rescanGen,
                                      cancelFlag,
                                      includeDangerous,
                                      preserveDesktopId,
                                      keepAppImageSlug,
                                      fromLiveWatcher,
                                      homeDir,
                                      appImageRoot]() {
        if (cancelFlag->load(std::memory_order_relaxed)) {
            return;
        }

        // Overlap xbps-query -o (~375 ms) and xbps-query -l (~25 ms) concurrently in parallel.
        const QString xbpsQuery = QStandardPaths::findExecutable(QStringLiteral("xbps-query"));
        QHash<QString, QString> desktopOwners;
        QHash<QString, QString> installedPkgsMap;
        QSet<QString> installedPkgsLower;
        if (!xbpsQuery.isEmpty()) {
            QProcess ownersProc;
            QProcess listProc;
            ownersProc.start(xbpsQuery, {QStringLiteral("-o"), QStringLiteral("/usr/share/applications/*.desktop")});
            listProc.start(xbpsQuery, {QStringLiteral("-l")});

            // Wait for the faster xbps-query -l first while xbps-query -o runs in parallel.
            if (!listProc.waitForFinished(10000)) {
                listProc.kill();
                listProc.waitForFinished(1000);
            } else if (listProc.exitCode() == 0) {
                const QString out = QString::fromUtf8(listProc.readAllStandardOutput());
                for (const QString &line : out.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                    const QStringList parts = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                    if (parts.size() >= 2) {
                        const QString pkgVer = parts.at(1);
                        const QString pkgName = DesktopAppScanner::stripXbpsVersion(pkgVer);
                        if (!pkgName.isEmpty()) {
                            installedPkgsMap.insert(pkgName, pkgVer);
                            installedPkgsLower.insert(pkgName.toLower());
                        }
                    }
                }
            }

            if (!ownersProc.waitForFinished(10000)) {
                ownersProc.kill();
                ownersProc.waitForFinished(1000);
            } else if (ownersProc.exitCode() == 0) {
                desktopOwners = DesktopAppScanner::parseXbpsOwnerOutput(
                    QString::fromUtf8(ownersProc.readAllStandardOutput()));
            }
        }
        if (cancelFlag->load(std::memory_order_relaxed)) {
            return;
        }

        auto snap = std::make_shared<RescanSnapshot>();
        AppImageManager appImgMgr(appImageRoot);
        snap->appImages = appImgMgr.listInstalled();

        snap->apps = DesktopAppScanner::scan({}, true, includeDangerous, &desktopOwners, &installedPkgsMap);
        if (cancelFlag->load(std::memory_order_relaxed)) {
            return;
        }

        AppPathResolver resolver(homeDir, appImageRoot);
        resolver.resolveAll(snap->apps, includeDangerous);
        snap->apps.erase(std::remove_if(snap->apps.begin(), snap->apps.end(), [](const DesktopAppInfo &a) {
                             return a.requirePathsToShow && a.paths.isEmpty();
                         }),
                         snap->apps.end());
        if (cancelFlag->load(std::memory_order_relaxed)) {
            return;
        }

        bool hasFlatpakApps = false;
        bool hasHostedApps = false;
        for (const DesktopAppInfo &a : snap->apps) {
            if (a.origin == AppOrigin::Flatpak) {
                hasFlatpakApps = true;
            } else if (a.origin == AppOrigin::Hosted) {
                hasHostedApps = true;
            }
        }
        // Skip expensive /proc/<pid>/environ reads when no AppImages or hosted apps are installed.
        snap->procMon.refresh(!snap->appImages.isEmpty() || hasHostedApps, hasFlatpakApps);
        if (cancelFlag->load(std::memory_order_relaxed)) {
            return;
        }

        // Reuse the single xbps-query -l set and /proc snapshot inside OrphanScanner.
        const QSet<QString> runningProcs = snap->procMon.runningProcessNames();
        const OrphanScanner::EnvironmentSnapshot envSnap = OrphanScanner::captureEnvironment(
            homeDir,
            xbpsQuery.isEmpty() ? nullptr : &installedPkgsLower,
            &runningProcs);
        OrphanScanner orphanScanner(homeDir);
        snap->orphans = orphanScanner.scan(snap->apps, resolver, &envSnap);
        if (cancelFlag->load(std::memory_order_relaxed)) {
            return;
        }

        for (const DesktopAppInfo &a : snap->apps) {
            snap->totalLocations += a.paths.size();
            if (a.origin == AppOrigin::Native) {
                ++snap->xbpsCount;
            } else if (a.origin == AppOrigin::Flatpak) {
                ++snap->flatpakCount;
            } else if (a.origin == AppOrigin::AppImage) {
                ++snap->appImageCount;
            } else {
                ++snap->localCount;
            }
            if (snap->procMon.statusForApp(a).running) {
                ++snap->runningCount;
            }
        }

        QMetaObject::invokeMethod(
            guard,
            [guard, rescanGen, snap, preserveDesktopId, keepAppImageSlug, fromLiveWatcher]() {
                if (!guard || rescanGen != guard->m_rescanGeneration) {
                    return;
                }
                guard->m_apps = std::move(snap->apps);
                guard->m_orphans = std::move(snap->orphans);
                guard->m_installedAppImages = std::move(snap->appImages);
                guard->m_processMonitor = std::move(snap->procMon);

                guard->rebuildAppList(preserveDesktopId);
                guard->populateOrphansTab();
                guard->populateAppImagesTab(keepAppImageSlug);
                guard->endWindowLoading(QStringLiteral("rescan"));
                guard->backfillMissingAppImageTranslations();
                guard->startSizeWorker();

                guard->appendStructuredLog(
                    LogLevel::Info,
                    QStringLiteral("APPS"),
                    MainWindow::tr("%1 %2 apps (XBPS: %3, Flatpak: %4, AppImage: %5, Local: %6 · %7 running · %8 locations) and %9 orphan leftovers.")
                        .arg(fromLiveWatcher ? MainWindow::tr("Auto-refresh — re-analyzed") : MainWindow::tr("Analyzed"))
                        .arg(guard->m_apps.size())
                        .arg(snap->xbpsCount)
                        .arg(snap->flatpakCount)
                        .arg(snap->appImageCount)
                        .arg(snap->localCount)
                        .arg(snap->runningCount)
                        .arg(snap->totalLocations)
                        .arg(guard->m_orphans.size()));

                if (guard->m_autoRefreshEnabled && guard->m_autoRefreshTimer) {
                    guard->m_autoRefreshTimer->start(guard->m_autoRefreshIntervalSec * 1000);
                }
            },
            Qt::QueuedConnection);
    });
    m_rescanThread = rescanThread;
    connect(rescanThread, &QThread::finished, rescanThread, &QObject::deleteLater);
    rescanThread->start();
}

void MainWindow::stopSizeWorker()
{
    if (m_sizeCancel) {
        m_sizeCancel->store(true, std::memory_order_relaxed);
    }
    if (m_sizeThread) {
        QPointer<QThread> thread = m_sizeThread;
        m_sizeThread = nullptr;
        thread->requestInterruption();
        if (thread->isRunning()) {
            thread->wait(3000);
        }
    }
}

void MainWindow::startSizeWorker()
{
    ++m_scanGeneration;
    const quint64 gen = m_scanGeneration;
    auto cancelFlag = std::make_shared<std::atomic_bool>(false);
    m_sizeCancel = cancelFlag;

    // Snapshot paths to measure off the UI thread.
    struct Job {
        int appIndex = 0;
        QStringList paths;
    };
    // Measure the currently selected app FIRST so the active view populates immediately.
    QVector<Job> jobs;
    jobs.reserve(m_apps.size());
    auto enqueueApp = [&](int i) {
        if (i < 0 || i >= m_apps.size()) {
            return;
        }
        if (m_apps.at(i).paths.isEmpty()) {
            m_apps[i].sizesComputed = true;
            return;
        }
        Job job;
        job.appIndex = i;
        for (const AppDataPath &p : m_apps.at(i).paths) {
            job.paths.append(p.path);
        }
        jobs.append(std::move(job));
    };
    if (m_currentAppIndex >= 0 && m_currentAppIndex < m_apps.size()) {
        enqueueApp(m_currentAppIndex);
    }
    for (int i = 0; i < m_apps.size(); ++i) {
        if (i != m_currentAppIndex) {
            enqueueApp(i);
        }
    }

    QStringList orphanPaths;
    orphanPaths.reserve(m_orphans.size());
    for (const OrphanItem &o : m_orphans) {
        orphanPaths.append(o.path);
    }

    QVector<QPair<int, QString>> appImageRoots;
    appImageRoots.reserve(m_installedAppImages.size());
    for (int i = 0; i < m_installedAppImages.size(); ++i) {
        appImageRoots.append({i, m_installedAppImages.at(i).rootDir});
    }

    if (jobs.isEmpty() && orphanPaths.isEmpty() && appImageRoots.isEmpty()) {
        return;
    }

    QPointer<MainWindow> guard(this);
    QThread *sizeThread = QThread::create([guard, jobs, orphanPaths, appImageRoots, gen, cancelFlag]() {
        for (const Job &job : jobs) {
            if (cancelFlag->load(std::memory_order_relaxed) || !guard) {
                return;
            }
            QVector<qint64> sizes;
            QVector<int> counts;
            sizes.reserve(job.paths.size());
            counts.reserve(job.paths.size());
            qint64 total = 0;

            for (int k = 0; k < job.paths.size(); ++k) {
                if (cancelFlag->load(std::memory_order_relaxed)) {
                    return;
                }
                const QString &path = job.paths.at(k);
                int count = 0;
                const qint64 bytes = AppPathResolver::computePathSize(path, &count, cancelFlag.get());
                sizes.append(bytes);
                counts.append(count);

                // Avoid double-counting children that lie inside another listed parent path
                // (e.g., discord/Cache [Cache] inside discord/ [Data]).
                bool insideListedParent = false;
                for (int m = 0; m < job.paths.size(); ++m) {
                    if (m != k && path.startsWith(job.paths.at(m) + QLatin1Char('/'))) {
                        insideListedParent = true;
                        break;
                    }
                }
                if (!insideListedParent) {
                    total += bytes;
                }
            }

            if (cancelFlag->load(std::memory_order_relaxed) || !guard) {
                return;
            }

            const int idx = job.appIndex;
            QMetaObject::invokeMethod(
                guard,
                [guard, gen, idx, sizes, counts, total]() {
                    if (!guard || gen != guard->m_scanGeneration || idx < 0 || idx >= guard->m_apps.size()) {
                        return;
                    }
                    DesktopAppInfo &app = guard->m_apps[idx];
                    for (int j = 0; j < app.paths.size() && j < sizes.size(); ++j) {
                        app.paths[j].sizeBytes = sizes.at(j);
                        app.paths[j].itemCount = counts.at(j);
                    }
                    app.totalSizeBytes = total;
                    app.sizesComputed = true;

                    // If this app is currently selected, update overview summary & tree sizes without losing checkboxes.
                    if (idx == guard->m_currentAppIndex) {
                        const QString statsText = app.paths.isEmpty()
                            ? MainWindow::tr("Clean · 0 locations")
                            : MainWindow::tr("%1 %2 · %3 total")
                                  .arg(app.paths.size())
                                  .arg(app.paths.size() == 1 ? MainWindow::tr("location") : MainWindow::tr("locations"))
                                  .arg(MainWindow::formatSize(app.totalSizeBytes));
                        QString sub = statsText;
                        const QString localizedCmt = localizedDesktopComment(app, guard->m_language);
                        if (!localizedCmt.isEmpty()) {
                            sub += QStringLiteral(" · ") + localizedCmt;
                        }
                        guard->m_appSubtitleLabel->setText(sub);

                        guard->m_updatingTree = true;
                        const int activeSortCol = guard->m_pathsTree->header()->sortIndicatorSection();
                        const Qt::SortOrder activeSortOrd = guard->m_pathsTree->header()->sortIndicatorOrder();
                        guard->m_pathsTree->setSortingEnabled(false);
                        for (int r = 0; r < guard->m_pathsTree->topLevelItemCount(); ++r) {
                            QTreeWidgetItem *ti = guard->m_pathsTree->topLevelItem(r);
                            const int pIdx = ti->data(0, kPathIndexRole).toInt();
                            if (pIdx >= 0 && pIdx < app.paths.size()) {
                                const qint64 b = app.paths.at(pIdx).sizeBytes;
                                ti->setText(2, MainWindow::formatSize(b));
                                ti->setData(2, kSizeBytesRole, b);
                            }
                        }
                        guard->m_pathsTree->setSortingEnabled(true);
                        if (activeSortCol >= 0) {
                            guard->m_pathsTree->sortItems(activeSortCol, activeSortOrd);
                        } else {
                            guard->m_pathsTree->header()->setSortIndicator(-1, Qt::AscendingOrder);
                        }
                        guard->m_updatingTree = false;
                        guard->updateSelectionSummary();
                        guard->updatePathActionButtons();
                    }
                },
                Qt::QueuedConnection);
        }

        // If user enabled Sort by Size, re-sort Installed Apps once all app sizes are measured.
        if (!cancelFlag->load(std::memory_order_relaxed) && guard) {
            QMetaObject::invokeMethod(
                guard,
                [guard, gen]() {
                    if (!guard || gen != guard->m_scanGeneration || !guard->m_sortAppsBySize) {
                        return;
                    }
                    const QString keepId = guard->currentApp() ? guard->currentApp()->desktopId : QString();
                    guard->rebuildAppList(keepId);
                },
                Qt::QueuedConnection);
        }

        // Measure orphan leftover sizes in the same background worker and apply in one batched UI update.
        struct OrphanSizeResult {
            int index = 0;
            qint64 bytes = 0;
            int count = 0;
        };
        QVector<OrphanSizeResult> orphanResults;
        orphanResults.reserve(orphanPaths.size());
        for (int oi = 0; oi < orphanPaths.size(); ++oi) {
            if (cancelFlag->load(std::memory_order_relaxed)) {
                return;
            }
            int count = 0;
            const qint64 bytes = AppPathResolver::computePathSize(orphanPaths.at(oi), &count, cancelFlag.get());
            if (cancelFlag->load(std::memory_order_relaxed)) {
                return;
            }
            orphanResults.append({oi, bytes, count});
        }
        if (!orphanResults.isEmpty() && guard) {
            QMetaObject::invokeMethod(
                guard,
                [guard, gen, orphanResults = std::move(orphanResults)]() {
                    if (!guard || gen != guard->m_scanGeneration) {
                        return;
                    }
                    QHash<int, QTreeWidgetItem *> orphanRowMap;
                    orphanRowMap.reserve(guard->m_orphansTree->topLevelItemCount());
                    for (int r = 0; r < guard->m_orphansTree->topLevelItemCount(); ++r) {
                        QTreeWidgetItem *ti = guard->m_orphansTree->topLevelItem(r);
                        orphanRowMap.insert(ti->data(0, kPathIndexRole).toInt(), ti);
                    }

                    guard->m_updatingOrphans = true;
                    const int activeSortCol = guard->m_orphansTree->header()->sortIndicatorSection();
                    const Qt::SortOrder activeSortOrd = guard->m_orphansTree->header()->sortIndicatorOrder();
                    guard->m_orphansTree->setSortingEnabled(false);
                    for (const OrphanSizeResult &res : orphanResults) {
                        if (res.index < 0 || res.index >= guard->m_orphans.size()) {
                            continue;
                        }
                        guard->m_orphans[res.index].sizeBytes = res.bytes;
                        guard->m_orphans[res.index].itemCount = res.count;
                        guard->m_orphans[res.index].sizeComputed = true;
                        if (QTreeWidgetItem *ti = orphanRowMap.value(res.index, nullptr)) {
                            ti->setText(2, MainWindow::formatSize(res.bytes));
                            ti->setData(2, kSizeBytesRole, res.bytes);
                        }
                    }
                    guard->m_orphansTree->setSortingEnabled(true);
                    if (activeSortCol >= 0) {
                        guard->m_orphansTree->sortItems(activeSortCol, activeSortOrd);
                    } else {
                        guard->m_orphansTree->header()->setSortIndicator(-1, Qt::AscendingOrder);
                    }
                    guard->m_updatingOrphans = false;
                    guard->updateOrphanSelectionSummary();
                    guard->updateOrphanActionButtons();
                },
                Qt::QueuedConnection);
        }

        // Measure isolated config/data/cache/state sizes for installed AppImages (batched UI update).
        QVector<QPair<int, qint64>> appImageSizes;
        appImageSizes.reserve(appImageRoots.size());
        for (const auto &[aiIdx, rootPath] : appImageRoots) {
            if (cancelFlag->load(std::memory_order_relaxed)) {
                return;
            }
            qint64 dataTotal = 0;
            for (const QString &sub : {QStringLiteral("config"),
                                       QStringLiteral("data"),
                                       QStringLiteral("cache"),
                                       QStringLiteral("state")}) {
                if (cancelFlag->load(std::memory_order_relaxed)) {
                    return;
                }
                const QString subPath = rootPath + QLatin1Char('/') + sub;
                if (QFileInfo::exists(subPath)) {
                    dataTotal += AppPathResolver::computePathSize(subPath, nullptr, cancelFlag.get());
                }
            }
            if (cancelFlag->load(std::memory_order_relaxed)) {
                return;
            }
            appImageSizes.append({aiIdx, dataTotal});
        }
        if (!appImageSizes.isEmpty() && guard) {
            QMetaObject::invokeMethod(
                guard,
                [guard, gen, appImageSizes = std::move(appImageSizes)]() {
                    if (!guard || gen != guard->m_scanGeneration) {
                        return;
                    }
                    for (const auto &[aiIdx, dataTotal] : appImageSizes) {
                        if (aiIdx >= 0 && aiIdx < guard->m_installedAppImages.size()) {
                            guard->m_installedAppImages[aiIdx].dataSizeBytes = dataTotal;
                            guard->m_installedAppImages[aiIdx].dataSizeComputed = true;
                        }
                    }
                    guard->updateAppImageSummary();
                    guard->updateAppImageActionButtons();
                },
                Qt::QueuedConnection);
        }
    });
    m_sizeThread = sizeThread;
    connect(sizeThread, &QThread::finished, sizeThread, &QObject::deleteLater);
    sizeThread->start();
}

QIcon MainWindow::resolveAppIcon(const DesktopAppInfo &app) const
{
    const QString &key = app.iconName;
    if (!key.isEmpty()) {
        const auto it = m_iconCache.constFind(key);
        if (it != m_iconCache.constEnd()) {
            return it.value();
        }
        QIcon resolved;
        if (key.startsWith(QLatin1Char('/')) && QFileInfo::exists(key)) {
            QIcon fileIcon(key);
            if (!fileIcon.isNull()) {
                resolved = fileIcon;
            }
        }
        if (resolved.isNull()) {
            QIcon themed = QIcon::fromTheme(key);
            if (!themed.isNull()) {
                resolved = themed;
            }
        }
        if (resolved.isNull()) {
            resolved = QIcon::fromTheme(QStringLiteral("application-x-executable"));
        }
        m_iconCache.insert(key, resolved);
        return resolved;
    }
    return QIcon::fromTheme(QStringLiteral("application-x-executable"));
}

void MainWindow::updateAppSortButtonUi()
{
    if (!m_appSortButton) {
        return;
    }
    m_appSortButton->setToolTip(
        m_sortAppsBySize
            ? tr("Sorted by disk size (largest first) — click to restore alphabetical order (A–Z)")
            : tr("Sort applications by real disk size (largest first) — currently A–Z"));
}

void MainWindow::applyPathsTreeLockStyle(bool locked)
{
    if (!m_pathsTree || m_pathsTreeLocked == locked) {
        return;
    }
    m_pathsTreeLocked = locked;

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString bgCol = locked
        ? (dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4"))
        : palette().color(QPalette::Base).name();
    const QString fgCol = locked
        ? mutedCol
        : palette().color(QPalette::WindowText).name();

    if (locked) {
        const QSignalBlocker treeBlocker(m_pathsTree);
        m_pathsTree->clearSelection();
        m_pathsTree->setCurrentItem(nullptr);
    }
    m_pathsTree->setSelectionMode(locked ? QAbstractItemView::NoSelection : QAbstractItemView::SingleSelection);
    m_pathsTree->setFocusPolicy(locked ? Qt::NoFocus : Qt::StrongFocus);
    m_pathsTree->setContextMenuPolicy(locked ? Qt::NoContextMenu : Qt::CustomContextMenu);
    m_pathsTree->header()->setSectionsClickable(!locked);

    QString css = buildIntegratedTableStyle(
        QStringLiteral("QTreeWidget#pathsTree"), bgCol, borderCol, accent, fgCol, mutedCol, dark);
    if (locked) {
        css += QStringLiteral(
            "QTreeWidget#pathsTree::item:hover,"
            "QTreeWidget#pathsTree::item:selected,"
            "QTreeWidget#pathsTree::item:selected:active,"
            "QTreeWidget#pathsTree::item:selected:!active {"
            "  background: transparent;"
            "  border: none;"
            "}");
    }
    m_pathsTree->setStyleSheet(css);
}

void MainWindow::rebuildAppList(const QString &preserveDesktopId)
{
    const QString keepId = !preserveDesktopId.isEmpty()
        ? preserveDesktopId
        : (currentApp() ? currentApp()->desktopId : QString());

    const QString query = m_searchEdit->text().trimmed();
    const QString originMode = m_originFilter->currentData().toString();
    const bool showTerminal = m_showTerminalApps;

    QVector<int> matchedIndices;
    matchedIndices.reserve(m_apps.size());

    for (int i = 0; i < m_apps.size(); ++i) {
        const DesktopAppInfo &app = m_apps.at(i);
        if (app.isTerminal && !showTerminal) {
            continue;
        }
        if (app.origin == AppOrigin::Hosted && m_hideHostedApps) {
            continue;
        }

        if (originMode == QLatin1String("flatpak") && app.origin != AppOrigin::Flatpak) {
            continue;
        }
        if (originMode == QLatin1String("native") && app.origin != AppOrigin::Native) {
            continue;
        }
        if (originMode == QLatin1String("appimage") && app.origin != AppOrigin::AppImage) {
            continue;
        }
        if (originMode == QLatin1String("hosted") && app.origin != AppOrigin::Hosted) {
            continue;
        }
        if (originMode == QLatin1String("local") && app.origin != AppOrigin::Local) {
            continue;
        }
        if (originMode == QLatin1String("terminal") && !app.isTerminal) {
            continue;
        }
        if (originMode == QLatin1String("system_danger") && !app.isSystemDangerous) {
            continue;
        }

        if (!query.isEmpty()) {
            const bool match = app.name.contains(query, Qt::CaseInsensitive)
                || app.desktopId.contains(query, Qt::CaseInsensitive)
                || app.binaryName.contains(query, Qt::CaseInsensitive)
                || app.flatpakId.contains(query, Qt::CaseInsensitive)
                || app.appImageSlug.contains(query, Qt::CaseInsensitive)
                || app.hostedPlatform.contains(query, Qt::CaseInsensitive)
                || app.hostedAppId.contains(query, Qt::CaseInsensitive)
                || app.xbpsPackage.contains(query, Qt::CaseInsensitive);
            if (!match) {
                continue;
            }
        }
        matchedIndices.append(i);
    }

    if (m_sortAppsBySize) {
        std::stable_sort(matchedIndices.begin(), matchedIndices.end(), [this](int a, int b) {
            const DesktopAppInfo &da = m_apps.at(a);
            const DesktopAppInfo &db = m_apps.at(b);
            if (da.sizesComputed != db.sizesComputed) {
                return da.sizesComputed;
            }
            if (da.totalSizeBytes != db.totalSizeBytes) {
                return da.totalSizeBytes > db.totalSizeBytes;
            }
            return QString::localeAwareCompare(da.name, db.name) < 0;
        });
    }

    m_appList->setUpdatesEnabled(false);
    m_appList->blockSignals(true);
    m_appList->clear();

    int restoreRow = -1;

    for (int i : matchedIndices) {
        const DesktopAppInfo &app = m_apps.at(i);
        const auto runStatus = m_processMonitor.statusForApp(app);
        QString fullId;
        if (!app.flatpakId.isEmpty()) {
            fullId = app.flatpakId;
        } else if (app.origin == AppOrigin::AppImage && !app.appImageSlug.isEmpty()) {
            fullId = app.appImageSlug;
        } else if (app.origin == AppOrigin::Hosted) {
            if (app.hostedKind == HostedAppKind::Steam && !app.hostedAppId.isEmpty()) {
                fullId = tr("App %1").arg(app.hostedAppId);
            } else if (!app.hostedAppId.isEmpty()) {
                fullId = app.hostedAppId;
            } else {
                fullId = app.desktopId;
            }
        } else if (app.isSystemDangerous && !app.xbpsPackage.isEmpty()) {
            fullId = app.xbpsPackage;
        } else {
            fullId = app.desktopId;
        }
        const QString typeLabel = app.isSystemDangerous
            ? tr("System")
            : (app.isTerminal ? tr("Terminal") : appOriginBadge(app));
        const QString listSub = QStringLiteral("%1 · %2").arg(typeLabel, fullId);

        auto *item = new QListWidgetItem(resolveAppIcon(app), app.name, m_appList);
        item->setData(kAppIndexRole, i);
        item->setData(kAppSubtitleRole, listSub);
        item->setData(kAppRunningRole, runStatus.running);
        item->setData(kAppSensitiveRole, app.isSensitive);
        item->setData(kAppDangerousRole, app.isSystemDangerous);
        item->setToolTip(QStringLiteral("%1\n%2").arg(app.name, listSub));

        if (!keepId.isEmpty() && app.desktopId == keepId) {
            restoreRow = m_appList->count() - 1;
        }
    }

    if (restoreRow < 0 && m_appList->count() > 0) {
        restoreRow = 0;
    }
    if (restoreRow >= 0) {
        m_appList->setCurrentRow(restoreRow);
    }
    m_appList->blockSignals(false);
    m_appList->setUpdatesEnabled(true);

    const int visible = m_appList->count();
    const QString blueHex = palette().color(QPalette::Highlight).name();
    m_appsTitleLabel->setText(
        QStringLiteral("%1 · <span style=\"color:%2;\">%3</span> %4")
            .arg(tr("Installed Apps").toHtmlEscaped(), blueHex)
            .arg(visible)
            .arg(tr("in total").toHtmlEscaped()));
    m_appsTitleLabel->adjustSize();
    m_appsTitleLabel->move(12, qMax(0, 10 - m_appsTitleLabel->height() / 2));
    m_appsTitleLabel->raise();

    onSelectedAppChanged();
}

DesktopAppInfo *MainWindow::currentApp()
{
    if (m_currentAppIndex < 0 || m_currentAppIndex >= m_apps.size()) {
        return nullptr;
    }
    return &m_apps[m_currentAppIndex];
}

const DesktopAppInfo *MainWindow::currentApp() const
{
    if (m_currentAppIndex < 0 || m_currentAppIndex >= m_apps.size()) {
        return nullptr;
    }
    return &m_apps[m_currentAppIndex];
}

void MainWindow::onRescanClicked()
{
    m_pendingRescanCompleteBanner = true;
    const QString keepId = currentApp() ? currentApp()->desktopId : QString();
    rescanAll(keepId, false);
    const int activeTab = m_tabs ? m_tabs->currentIndex() : -1;
    const bool onXbps = (activeTab == kTabApplications
                         && m_appsSubStack
                         && m_appsSubStack->currentIndex() == kSubAppsXbps);
    if (m_xbpsCatalogLoaded || onXbps) {
        loadXbpsCatalog(true);
    }
    if (m_servicesPanel) {
        m_servicesPanel->refreshIfLoaded();
    }
    if (m_maintenancePanel) {
        m_maintenancePanel->refreshSystemInfo();
    }
}

void MainWindow::onFilterChanged()
{
    rebuildAppList();
}

void MainWindow::onSelectedAppChanged()
{
    QListWidgetItem *item = m_appList->currentItem();
    m_currentAppIndex = item ? item->data(kAppIndexRole).toInt() : -1;
    populateSelectedApp();
}

void MainWindow::populateSelectedApp()
{
    const DesktopAppInfo *app = currentApp();
    if (!app) {
        m_appIconLabel->clear();
        m_appTitleLabel->setText(tr("No application selected"));
        m_appSubtitleLabel->setText(tr("Adjust your filter or select an app from the left panel."));
        m_openBinaryButton->setEnabled(false);
        m_openBinaryButton->setToolTip(tr("Select an application to open its binary directory"));
        if (m_updateAppImageOverviewButton) {
            m_updateAppImageOverviewButton->hide();
        }
        m_selectedSummaryLabel->clear();
        applyPathsTreeLockStyle(false);
        m_runningCard->hide();
        m_cautionCard->hide();
        m_safeDefaultsButton->setEnabled(false);
        m_pathsTree->clear();
        m_pathsStack->setCurrentIndex(kPathsEmptyPage);
        m_emptyTitle->setText(tr("No applications match the filter"));
        m_emptySubtitle->setText(tr("Clear the search box or change the source filter to see installed KDE apps."));
        m_resetButton->setEnabled(false);
        m_uninstallButton->setEnabled(false);
        m_uninstallButton->setToolTip(tr("Select an application to uninstall"));
        updatePathActionButtons();
        return;
    }

    m_appIconLabel->setPixmap(resolveAppIcon(*app).pixmap(QSize(40, 40), devicePixelRatioF()));
    m_appTitleLabel->setText(app->name);

    QString statsText;
    if (app->paths.isEmpty()) {
        statsText = tr("Clean · 0 locations");
    } else {
        statsText = tr("%1 %2 · %3")
                        .arg(app->paths.size())
                        .arg(app->paths.size() == 1 ? tr("location") : tr("locations"))
                        .arg(app->sizesComputed ? tr("%1 total").arg(formatSize(app->totalSizeBytes))
                                                : tr("measuring…"));
    }
    QString subtitle = statsText;
    QString localizedCmt = localizedDesktopComment(*app, m_language);

    // Dynamic bidirectional EN <-> ES description translation with local DB caching.
    if (m_autoTranslateAppImages) {
        const bool wantEs = (m_language == QLatin1String("es_ES"));
        const QString targetLang = wantEs ? QStringLiteral("es") : QStringLiteral("en");
        const QString missingTarget = wantEs ? app->commentEs : app->comment;
        const QString availableSource = wantEs ? app->comment : app->commentEs;
        const bool sameFallback = !app->comment.isEmpty() && !app->commentEs.isEmpty()
            && app->comment.compare(app->commentEs, Qt::CaseInsensitive) == 0;

        if ((missingTarget.isEmpty() || sameFallback) && !availableSource.isEmpty()) {
            const QString srcLang = TranslationEngine::detectLanguage(
                availableSource, wantEs ? QStringLiteral("en") : QStringLiteral("es"));
            if (srcLang != targetLang) {
                const TranslationOutcome cached = TranslationEngine::lookupCached(
                    availableSource, srcLang, targetLang);
                if (cached.ok && !cached.text.isEmpty()) {
                    DesktopAppInfo &mutableApp = m_apps[m_currentAppIndex];
                    if (wantEs) {
                        mutableApp.commentEs = cached.text;
                    } else {
                        mutableApp.comment = cached.text;
                    }
                    localizedCmt = cached.text;
                } else if (QGuiApplication::platformName() != QLatin1String("offscreen")) {
                    const QString reqKey = app->desktopId + QLatin1Char('|') + targetLang;
                    if (!m_appCommentTranslatingKeys.contains(reqKey)) {
                        m_appCommentTranslatingKeys.insert(reqKey);
                        const QString desktopId = app->desktopId;
                        const QString srcText = availableSource;
                        QPointer<MainWindow> guard(this);
                        QThread *worker = QThread::create([guard, desktopId, reqKey, srcText, srcLang, targetLang, wantEs]() {
                            const TranslationOutcome translated = TranslationEngine::translate(
                                srcText, srcLang, targetLang, true);
                            if (!guard) {
                                return;
                            }
                            QMetaObject::invokeMethod(
                                guard,
                                [guard, desktopId, reqKey, translated, wantEs]() {
                                    if (!guard) {
                                        return;
                                    }
                                    guard->m_appCommentTranslatingKeys.remove(reqKey);
                                    if (!translated.ok || translated.text.isEmpty()) {
                                        return;
                                    }
                                    for (DesktopAppInfo &item : guard->m_apps) {
                                        if (item.desktopId == desktopId) {
                                            if (wantEs) {
                                                item.commentEs = translated.text;
                                            } else {
                                                item.comment = translated.text;
                                            }
                                            break;
                                        }
                                    }
                                    if (const DesktopAppInfo *cur = guard->currentApp();
                                        cur && cur->desktopId == desktopId) {
                                        guard->populateSelectedApp();
                                    }
                                },
                                Qt::QueuedConnection);
                        });
                        trackWorkerThread(worker);
                        worker->start();
                    }
                }
            }
        }
    }

    if (!localizedCmt.isEmpty()) {
        subtitle += QStringLiteral(" · ") + localizedCmt;
    }
    m_appSubtitleLabel->setText(subtitle);

    const QString binTarget = binaryLocationTarget(*app);
    m_openBinaryButton->setEnabled(!binTarget.isEmpty());
    m_openBinaryButton->setToolTip(
        binTarget.isEmpty()
            ? tr("Binary location could not be resolved for this application")
            : tr("Open binary location in Dolphin:\n%1").arg(binTarget));

    const auto runStatus = m_processMonitor.statusForApp(*app);
    const bool appRunning = runStatus.running;
    const QString runningLockTip = tr("Close %1 first before modifying or removing its data.").arg(app->name);

    if (m_updateAppImageOverviewButton) {
        const bool isManagedAppImage = (app->origin == AppOrigin::AppImage && !app->appImageSlug.isEmpty());
        m_updateAppImageOverviewButton->setVisible(isManagedAppImage);
        m_updateAppImageOverviewButton->setEnabled(
            isManagedAppImage && !appRunning && !m_appImageActionBusy && !m_uninstallBusy);
        if (isManagedAppImage) {
            m_updateAppImageOverviewButton->setToolTip(
                appRunning
                    ? runningLockTip
                    : tr("Replace this installed AppImage with a newer .AppImage file while preserving its configs and data"));
        }
    }

    QString protectReason;
    if (UninstallEngine::isProtectedFromUninstall(*app, &protectReason, m_includeDangerousSystem)) {
        m_uninstallButton->setEnabled(false);
        m_uninstallButton->setToolTip(protectReason);
    } else if (appRunning) {
        m_uninstallButton->setEnabled(false);
        m_uninstallButton->setToolTip(runningLockTip);
    } else {
        m_uninstallButton->setEnabled(!m_uninstallBusy);
        if (app->origin == AppOrigin::Flatpak) {
            m_uninstallButton->setToolTip(tr("Completely uninstall Flatpak %1 and remove all traces").arg(app->flatpakId));
        } else if (app->origin == AppOrigin::Native) {
            m_uninstallButton->setToolTip(tr("Completely uninstall XBPS package %1 (xbps-remove -R) and remove all traces").arg(app->xbpsPackage));
        } else if (app->origin == AppOrigin::AppImage) {
            m_uninstallButton->setToolTip(tr("Completely remove installed AppImage %1 (%2), its desktop entry, and optionally its configs/data").arg(app->name, app->appImageRootDir));
        } else if (app->origin == AppOrigin::Hosted) {
            m_uninstallButton->setToolTip(tr("Remove %1 desktop shortcut (%2) without uninstalling its host launcher or browser").arg(app->name, appOriginBadge(*app)));
        } else {
            m_uninstallButton->setToolTip(tr("Completely remove local app %1 (binary, launcher, icons, and user data)").arg(app->name));
        }
    }

    applyPathsTreeLockStyle(appRunning);

    if (appRunning) {
        const int n = runStatus.pids.size();
        const QString runBody =
            n == 1
                ? tr("Active process detected (PID %1) — data modifications are locked until this app is closed.").arg(runStatus.pids.first())
                : tr("%1 active processes detected — data modifications are locked until this app is closed.").arg(n);
        m_runStatusLabel->setText(
            QStringLiteral("<span style=\"color:%1; font-weight:600;\">%2:</span> %3")
                .arg(m_posColor.name(), tr("Running").toHtmlEscaped(), runBody.toHtmlEscaped()));
        m_closeAppButton->setEnabled(true);
        m_runningCard->show();
    } else {
        m_runningCard->hide();
    }

    if (app->isSensitive && !app->sensitiveReason.isEmpty()) {
        const bool dark = palette().color(QPalette::Window).lightness() < 128;
        const QString redText = dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d");
        if (app->isSystemDangerous) {
            m_cautionCard->setStyleSheet(
                QStringLiteral("QFrame#cautionBanner {"
                               " background-color: rgba(%1, %2, %3, 38);"
                               " border: 1px solid rgba(%1, %2, %3, 185);"
                               " border-radius: 5px; }")
                    .arg(m_critColor.red())
                    .arg(m_critColor.green())
                    .arg(m_critColor.blue()));
            m_sensitiveBanner->setText(
                QStringLiteral("<span style=\"color:%1; font-weight:600;\">%2:</span> %3")
                    .arg(redText,
                         tr("Danger — Core System Component").toHtmlEscaped(),
                         app->sensitiveReason.toHtmlEscaped()));
        } else {
            m_cautionCard->setStyleSheet(
                QStringLiteral("QFrame#cautionBanner {"
                               " background-color: rgba(%1, %2, %3, 38);"
                               " border: 1px solid rgba(%1, %2, %3, 185);"
                               " border-radius: 5px; }")
                    .arg(m_warnColor.red())
                    .arg(m_warnColor.green())
                    .arg(m_warnColor.blue()));
            m_sensitiveBanner->setText(
                QStringLiteral("<span style=\"color:%1; font-weight:600;\">%2:</span> %3")
                    .arg(m_warnColor.name(),
                         tr("Caution").toHtmlEscaped(),
                         app->sensitiveReason.toHtmlEscaped()));
        }
        m_cautionCard->show();
    } else {
        m_cautionCard->hide();
    }

    // Populate tree items (preserve selected path across live retranslation/rescan)
    const QString keepPath = selectedTreePath();
    m_updatingTree = true;
    const int prevSortCol = m_pathsTree->header()->sortIndicatorSection();
    const Qt::SortOrder prevSortOrd = m_pathsTree->header()->sortIndicatorOrder();
    m_pathsTree->setUpdatesEnabled(false);
    m_pathsTree->setSortingEnabled(false);
    m_pathsTree->clear();

    const QIcon rawFolderIcon = QIcon::fromTheme(QStringLiteral("folder"));
    const QIcon rawFileIcon = QIcon::fromTheme(QStringLiteral("text-x-generic"));
    const qreal dpr = devicePixelRatioF();
    const QIcon folderRowIcon = appRunning
        ? QIcon(rawFolderIcon.pixmap(QSize(16, 16), dpr, QIcon::Disabled))
        : rawFolderIcon;
    const QIcon fileRowIcon = appRunning
        ? QIcon(rawFileIcon.pixmap(QSize(16, 16), dpr, QIcon::Disabled))
        : rawFileIcon;

    QTreeWidgetItem *restorePathItem = nullptr;
    for (int i = 0; i < app->paths.size(); ++i) {
        const AppDataPath &p = app->paths.at(i);

        auto *ti = new SizeTreeWidgetItem(m_pathsTree);
        if (appRunning) {
            ti->setFlags((ti->flags() | Qt::ItemIsEnabled) & ~(Qt::ItemIsSelectable | Qt::ItemIsUserCheckable));
            ti->setData(0, Qt::CheckStateRole, QVariant());
        } else {
            ti->setFlags(ti->flags() | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
            ti->setCheckState(0, p.defaultSelected ? Qt::Checked : Qt::Unchecked);
        }
        ti->setText(0, displayHomePath(p.path));
        ti->setIcon(0, p.isDirectory ? folderRowIcon : fileRowIcon);
        ti->setData(0, kPathIndexRole, i);
        if (!keepPath.isEmpty() && p.path == keepPath) {
            restorePathItem = ti;
        }

        QString tip = p.path;
        if (!p.note.isEmpty()) {
            tip += QStringLiteral("\n") + p.note;
        }
        if (!p.contentSummary.isEmpty()) {
            tip += QStringLiteral("\n") + tr("Inside file: %1").arg(p.contentSummary);
        }
        if (appRunning) {
            tip += QStringLiteral("\n") + runningLockTip;
        }
        ti->setToolTip(0, tip);

        ti->setText(1, categoryLabel(p.category));
        QColor catCol = m_normalColor;
        switch (p.category) {
        case EntryCategory::Config: catCol = m_infoColor; break;
        case EntryCategory::Cache: catCol = m_posColor; break;
        case EntryCategory::State: catCol = m_mutedColor; break;
        case EntryCategory::Data: catCol = m_warnColor; break;
        case EntryCategory::FlatpakOverride: catCol = m_critColor; break;
        }
        if (appRunning) {
            catCol.setAlpha(155);
        }
        ti->setForeground(1, QBrush(catCol));
        QFont catFont = ti->font(1);
        catFont.setBold(true);
        ti->setFont(1, catFont);

        ti->setText(2, app->sizesComputed ? formatSize(p.sizeBytes) : tr("…"));
        ti->setData(2, kSizeBytesRole, app->sizesComputed ? p.sizeBytes : -1);
        ti->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);

        QString contentsText = !p.note.isEmpty()
            ? p.note
            : tr("%1 (%2 match)").arg(categoryLabel(p.category), confidenceLabel(p.confidence));
        if (!p.contentSummary.isEmpty()) {
            contentsText = !p.note.isEmpty()
                ? QStringLiteral("%1 · %2").arg(p.contentSummary, p.note)
                : p.contentSummary;
        }
        ti->setText(3, contentsText);
        ti->setToolTip(3, contentsText);
        ti->setForeground(3, QBrush(m_mutedColor));
        if (appRunning) {
            ti->setForeground(0, QBrush(m_mutedColor));
            ti->setForeground(2, QBrush(m_mutedColor));
        }
    }
    m_pathsTree->setSortingEnabled(true);
    if (prevSortCol >= 0) {
        m_pathsTree->sortItems(prevSortCol, prevSortOrd);
    } else {
        m_pathsTree->header()->setSortIndicator(-1, Qt::AscendingOrder);
    }
    if (restorePathItem && !appRunning) {
        const QSignalBlocker treeBlocker(m_pathsTree);
        m_pathsTree->setCurrentItem(restorePathItem);
    } else if (appRunning) {
        const QSignalBlocker treeBlocker(m_pathsTree);
        m_pathsTree->clearSelection();
        m_pathsTree->setCurrentItem(nullptr);
    }
    m_pathsTree->setUpdatesEnabled(true);
    m_updatingTree = false;

    m_safeDefaultsButton->setEnabled(!app->paths.isEmpty() && !appRunning);
    m_safeDefaultsButton->setToolTip(
        appRunning
            ? runningLockTip
            : tr("Select Config, Cache, and State only (uncheck Data and Flatpak Override)"));

    if (app->paths.isEmpty()) {
        m_pathsStack->setCurrentIndex(kPathsEmptyPage);
        m_emptyIcon->setPixmap(QIcon::fromTheme(QStringLiteral("dialog-ok-apply"))
                                   .pixmap(QSize(64, 64), devicePixelRatioF()));
        m_emptyTitle->setText(tr("%1 is already clean").arg(app->name));
        m_emptySubtitle->setText(
            tr("No user configuration, cache, state, or data files were found for this application in your home directory."));
    } else {
        m_pathsStack->setCurrentIndex(kPathsTreePage);
    }

    updateSelectionSummary();
    updatePathActionButtons();
}

void MainWindow::onPathItemChanged(QTreeWidgetItem *item, int column)
{
    if (m_updatingTree || !item || column != 0) {
        return;
    }
    const DesktopAppInfo *app = currentApp();
    if (app && m_processMonitor.statusForApp(*app).running) {
        return;
    }
    updateSelectionSummary();
}

void MainWindow::onSelectSafeDefaults()
{
    const DesktopAppInfo *app = currentApp();
    if (!app || m_processMonitor.statusForApp(*app).running) {
        return;
    }
    m_updatingTree = true;
    for (int r = 0; r < m_pathsTree->topLevelItemCount(); ++r) {
        QTreeWidgetItem *ti = m_pathsTree->topLevelItem(r);
        const int idx = ti->data(0, kPathIndexRole).toInt();
        if (idx >= 0 && idx < app->paths.size()) {
            ti->setCheckState(0, app->paths.at(idx).defaultSelected ? Qt::Checked : Qt::Unchecked);
        }
    }
    m_updatingTree = false;
    updateSelectionSummary();
}

QVector<AppDataPath> MainWindow::checkedPaths() const
{
    QVector<AppDataPath> out;
    const DesktopAppInfo *app = currentApp();
    if (!app) {
        return out;
    }
    for (int r = 0; r < m_pathsTree->topLevelItemCount(); ++r) {
        const QTreeWidgetItem *ti = m_pathsTree->topLevelItem(r);
        if (ti->checkState(0) != Qt::Checked) {
            continue;
        }
        const int idx = ti->data(0, kPathIndexRole).toInt();
        if (idx >= 0 && idx < app->paths.size()) {
            out.append(app->paths.at(idx));
        }
    }
    return out;
}

void MainWindow::updateSelectionSummary()
{
    const DesktopAppInfo *app = currentApp();
    const QVector<AppDataPath> selected = checkedPaths();

    qint64 bytes = 0;
    for (const AppDataPath &p : selected) {
        bool coveredBySelectedParent = false;
        for (const AppDataPath &other : selected) {
            if (other.path != p.path && p.path.startsWith(other.path + QLatin1Char('/'))) {
                coveredBySelectedParent = true;
                break;
            }
        }
        if (!coveredBySelectedParent) {
            bytes += p.sizeBytes;
        }
    }

    const bool permanent = m_optDeletePermanent->isChecked();
    m_resetButton->setIcon(QIcon::fromTheme(
        permanent ? QStringLiteral("edit-delete") : QStringLiteral("user-trash")));

    const bool appRunning = app && m_processMonitor.statusForApp(*app).running;
    if (appRunning) {
        styleSummaryPill(m_selectedSummaryLabel, m_warnColor);
        m_selectedSummaryLabel->setText(tr("Locked · App Running"));
        m_resetButton->setText(permanent ? tr("Delete Permanently") : tr("Move to Trash"));
        m_resetButton->setEnabled(false);
        m_resetButton->setToolTip(tr("Close %1 first before modifying or removing its data.").arg(app->name));
        return;
    }

    if (!app || selected.isEmpty()) {
        styleSummaryPill(m_selectedSummaryLabel, m_mutedColor);
        m_selectedSummaryLabel->setText(tr("0 items selected"));
        m_resetButton->setText(permanent ? tr("Delete Permanently") : tr("Move to Trash"));
        m_resetButton->setEnabled(false);
        m_resetButton->setToolTip(tr("Remove the checked items to reset this application to default settings"));
        return;
    }

    const QString sizeStr = app->sizesComputed ? formatSize(bytes) : tr("measuring…");
    styleSummaryPill(m_selectedSummaryLabel, m_normalColor);
    m_selectedSummaryLabel->setText(
        tr("%1 %2 · %3")
            .arg(selected.size())
            .arg(selected.size() == 1 ? tr("item selected") : tr("items selected"))
            .arg(sizeStr));

    if (permanent) {
        m_resetButton->setText(tr("Delete Permanently (%1)").arg(sizeStr));
    } else {
        m_resetButton->setText(tr("Move to Trash (%1)").arg(sizeStr));
    }
    m_resetButton->setToolTip(tr("Remove the checked items to reset this application to default settings"));
    m_resetButton->setEnabled(true);
}

void MainWindow::onPermanentDeleteToggled(bool checked)
{
    if (m_optDeletePermanent && m_optDeletePermanent->isChecked() != checked) {
        const QSignalBlocker blocker(m_optDeletePermanent);
        m_optDeletePermanent->setChecked(checked);
    }
    if (m_orphanDeletePermanent && m_orphanDeletePermanent->isChecked() != checked) {
        const QSignalBlocker blocker(m_orphanDeletePermanent);
        m_orphanDeletePermanent->setChecked(checked);
    }
    updateSelectionSummary();
    updateOrphanSelectionSummary();
}

QString MainWindow::selectedTreePath() const
{
    if (m_pathsTreeLocked) {
        return {};
    }
    const DesktopAppInfo *app = currentApp();
    const QTreeWidgetItem *ti = m_pathsTree->currentItem();
    if (!app || !ti) {
        return {};
    }
    const int idx = ti->data(0, kPathIndexRole).toInt();
    if (idx < 0 || idx >= app->paths.size()) {
        return {};
    }
    return app->paths.at(idx).path;
}

void MainWindow::updatePathActionButtons()
{
    const DesktopAppInfo *app = currentApp();
    const QTreeWidgetItem *ti = m_pathsTreeLocked ? nullptr : m_pathsTree->currentItem();
    const AppDataPath *selectedPath = nullptr;
    if (app && ti) {
        const int idx = ti->data(0, kPathIndexRole).toInt();
        if (idx >= 0 && idx < app->paths.size()) {
            selectedPath = &app->paths.at(idx);
        }
    }

    const bool hasSelection = (selectedPath != nullptr && !selectedPath->path.isEmpty());
    const bool isDir = hasSelection && (selectedPath->isDirectory || QFileInfo(selectedPath->path).isDir());
    const bool textFile = hasSelection && !isDir && isTextFile(selectedPath->path);

    m_showFolderButton->setEnabled(hasSelection);
    m_copyPathButton->setEnabled(hasSelection);
    m_openFileButton->setVisible(textFile);
    m_openFileButton->setEnabled(textFile);

    if (isDir) {
        m_showFolderButton->setText(tr("Open Folder"));
        m_showFolderButton->setToolTip(tr("Open this directory directly in Dolphin"));
    } else {
        m_showFolderButton->setText(tr("Show in Folder"));
        m_showFolderButton->setToolTip(tr("Reveal the selected file in Dolphin"));
    }

    if (selectedPath) {
        const AppDataPath &p = *selectedPath;
        const bool dark = palette().color(QPalette::Window).lightness() < 128;
        const QColor violetCol(dark ? QStringLiteral("#c58af9") : QStringLiteral("#6f42c1"));
        const QColor tealCol(dark ? QStringLiteral("#4fd1c5") : QStringLiteral("#0d7c74"));

        auto setPill = [](QLabel *pill, const QColor &col, const QString &text) {
            if (text.isEmpty()) {
                pill->hide();
                return;
            }
            styleSummaryPill(pill, col);
            pill->setText(text);
            pill->setToolTip(QString());
            pill->show();
        };

        if (m_detailsPathLabel) {
            m_detailsPathLabel->setText(displayHomePath(p.path));
            m_detailsPathLabel->setToolTip(p.path);
        }
        m_pathNoteLabel->setText(!p.note.isEmpty() ? p.note : p.path);

        QColor catCol = m_infoColor;
        switch (p.category) {
        case EntryCategory::Config: catCol = m_infoColor; break;
        case EntryCategory::Cache: catCol = m_posColor; break;
        case EntryCategory::State: catCol = violetCol; break;
        case EntryCategory::Data: catCol = m_brandAccent; break;
        case EntryCategory::FlatpakOverride: catCol = dark ? QColor(QStringLiteral("#ff7b86")) : m_critColor; break;
        }
        setPill(m_pathPillCategory, catCol, tr("Category: %1").arg(categoryLabel(p.category)));

        QColor confCol = violetCol;
        if (p.confidence == MatchConfidence::Exact) {
            confCol = m_posColor;
        } else if (p.confidence == MatchConfidence::Curated) {
            confCol = m_brandAccent;
        }
        setPill(m_pathPillConfidence, confCol, tr("Match: %1").arg(confidenceLabel(p.confidence)));

        QString typeStr;
        if (p.isSymlink) {
            typeStr = tr("Symlink");
        } else if (p.isDirectory) {
            typeStr = (app->sizesComputed && p.itemCount > 0)
                ? tr("Folder (%1)").arg(p.itemCount)
                : tr("Folder");
        } else {
            typeStr = tr("File");
        }
        setPill(m_pathPillType, violetCol, typeStr);

        setPill(m_pathPillSize,
                m_posColor,
                tr("Size: %1").arg(app->sizesComputed ? formatSize(p.sizeBytes) : tr("…")));

        if (!p.contentSummary.isEmpty()) {
            QString summary = p.contentSummary;
            if (summary.size() > 54) {
                summary = summary.left(53).trimmed() + QStringLiteral("…");
            }
            setPill(m_pathPillContents, tealCol, tr("Inside: %1").arg(summary));
        } else {
            m_pathPillContents->hide();
        }

        if (m_detailsBody) {
            m_detailsBody->setVisible(m_detailsExpanded);
        }
        m_detailsCard->show();
        return;
    }
    if (m_detailsBody) {
        m_detailsBody->hide();
    }
    m_detailsCard->hide();
}

void MainWindow::onShowInFolder()
{
    const QString path = selectedTreePath();
    if (path.isEmpty()) {
        return;
    }
    const QFileInfo fi(path);
    const QString dolphin = QStandardPaths::findExecutable(QStringLiteral("dolphin"));
    if (fi.isDir()) {
        if (!dolphin.isEmpty()) {
            QProcess::startDetached(dolphin, {path});
        } else {
            QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        }
    } else {
        if (!dolphin.isEmpty()) {
            QProcess::startDetached(dolphin, {QStringLiteral("--select"), path});
        } else {
            QDesktopServices::openUrl(QUrl::fromLocalFile(fi.absolutePath()));
        }
    }
}

void MainWindow::onOpenBinaryLocation()
{
    const DesktopAppInfo *app = currentApp();
    if (!app) {
        return;
    }
    const QString target = binaryLocationTarget(*app);
    if (target.isEmpty()) {
        showMessage(KMessageWidget::Warning, tr("Could not locate the binary directory for %1.").arg(app->name), true);
        return;
    }
    const QFileInfo fi(target);
    const QString dolphin = QStandardPaths::findExecutable(QStringLiteral("dolphin"));
    if (fi.isDir()) {
        if (!dolphin.isEmpty()) {
            QProcess::startDetached(dolphin, {target});
        } else {
            QDesktopServices::openUrl(QUrl::fromLocalFile(target));
        }
    } else {
        if (!dolphin.isEmpty()) {
            QProcess::startDetached(dolphin, {QStringLiteral("--select"), target});
        } else {
            QDesktopServices::openUrl(QUrl::fromLocalFile(fi.absolutePath()));
        }
    }
}

void MainWindow::onOpenFile()
{
    const QString path = selectedTreePath();
    if (path.isEmpty() || !isTextFile(path)) {
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void MainWindow::onCopyPath()
{
    const QString path = selectedTreePath();
    if (path.isEmpty()) {
        return;
    }
    QGuiApplication::clipboard()->setText(path);
    showMessage(KMessageWidget::Information, tr("Path copied: %1").arg(displayHomePath(path)), true);
}

void MainWindow::onPathContextMenu(const QPoint &pos)
{
    if (m_pathsTreeLocked || !m_pathsTree->itemAt(pos)) {
        return;
    }
    const QString path = selectedTreePath();
    const bool isDir = !path.isEmpty() && QFileInfo(path).isDir();
    QMenu menu(this);
    menu.addAction(QIcon::fromTheme(QStringLiteral("folder-open")),
                   isDir ? tr("Open Folder") : tr("Show in Folder"),
                   this,
                   &MainWindow::onShowInFolder);
    if (!isDir && isTextFile(path)) {
        menu.addAction(m_textEditorIcon,
                       m_textEditorName.isEmpty() ? tr("Open File") : tr("Open in %1").arg(m_textEditorName),
                       this,
                       &MainWindow::onOpenFile);
    }
    menu.addAction(QIcon::fromTheme(QStringLiteral("edit-copy")), tr("Copy Path"), this, &MainWindow::onCopyPath);
    menu.exec(m_pathsTree->viewport()->mapToGlobal(pos));
}

void MainWindow::onCloseAppClicked()
{
    const DesktopAppInfo *app = currentApp();
    if (!app) {
        return;
    }
    m_processMonitor.refresh();
    const auto status = m_processMonitor.statusForApp(*app);
    if (!status.running) {
        populateSelectedApp();
        return;
    }

    QString err;
    if (!ProcessMonitor::closeApplication(*app, status.pids, &err)) {
        showMessage(KMessageWidget::Error, tr("Could not close %1: %2").arg(app->name, err), true);
        return;
    }

    appendLog(tr("[%1] Sent close signal to %2.")
                  .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")), app->name));
    showMessage(KMessageWidget::Information, tr("Requested %1 to close…").arg(app->name), true);

    const QString appId = app->desktopId;
    QTimer::singleShot(900, this, [this, appId] {
        m_processMonitor.refresh();
        rebuildAppList(appId);
        if (const DesktopAppInfo *cur = currentApp();
            cur && cur->desktopId == appId && m_processMonitor.statusForApp(*cur).running) {
            QTimer::singleShot(1600, this, [this, appId] {
                m_processMonitor.refresh();
                rebuildAppList(appId);
            });
        }
    });
}

bool MainWindow::confirmResetDialog(const DesktopAppInfo &app,
                                    const QVector<AppDataPath> &selected,
                                    bool permanent,
                                    bool createBackup,
                                    bool appRunning) const
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");

    ConfirmDialog dialog(const_cast<MainWindow *>(this));
    dialog.setWindowTitle(permanent ? tr("Confirm Permanent Deletion") : tr("Confirm App Reset"));
    dialog.setWindowIcon(windowIcon());
    UiSound::play(permanent ? UiSound::Cue::Warning : UiSound::Cue::Question);

    QFont boldFont = dialog.font();
    boldFont.setBold(true);
    QFont titleFont = dialog.font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1.5);
    const QFontMetrics regularFm(dialog.font());
    const QFontMetrics boldFm(boldFont);
    const QFontMetrics titleFm(titleFont);

    const QString titleText = permanent
        ? tr("Permanently delete %1 %2 for %3?")
              .arg(selected.size())
              .arg(selected.size() == 1 ? tr("item") : tr("items"), app.name)
        : tr("Reset %1 by moving %2 %3 to Trash?")
              .arg(app.name)
              .arg(selected.size())
              .arg(selected.size() == 1 ? tr("item") : tr("items"));

    QString targetNote = permanent
        ? tr("Mode: Permanent deletion (cannot be undone unless backed up).")
        : tr("Mode: Move to Trash (can be restored from Dolphin's Trash).");
    if (createBackup) {
        targetNote += QStringLiteral("\n")
            + tr("Backup: A .tar.zst archive will be saved to %1 first.")
                  .arg(QDir::homePath() + QStringLiteral("/Documents/AppBackups"));
    }

    bool includesSensitiveData = false;
    qint64 totalBytes = 0;
    int preferredContentW = titleFm.horizontalAdvance(titleText) + 50 + 4;
    for (const QString &noteLine : targetNote.split(QLatin1Char('\n'))) {
        preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(noteLine) + 50 + 4);
    }

    for (const AppDataPath &p : selected) {
        if (p.category == EntryCategory::Data || p.category == EntryCategory::FlatpakOverride) {
            includesSensitiveData = true;
        }
        bool coveredBySelectedParent = false;
        for (const AppDataPath &other : selected) {
            if (other.path != p.path && p.path.startsWith(other.path + QLatin1Char('/'))) {
                coveredBySelectedParent = true;
                break;
            }
        }
        if (!coveredBySelectedParent) {
            totalBytes += p.sizeBytes;
        }
        const QString categoryText = categoryLabel(p.category) + QLatin1Char(':');
        const QString sizeText = formatSize(p.sizeBytes);
        const int rowW = boldFm.horizontalAdvance(categoryText) + 4
            + regularFm.horizontalAdvance(p.path) + 10 + regularFm.horizontalAdvance(sizeText);
        preferredContentW = qMax(preferredContentW, rowW + 26);
    }
    preferredContentW = qMax(preferredContentW,
                             boldFm.horizontalAdvance(tr("Total estimated size")) + 10
                                 + boldFm.horizontalAdvance(formatSize(totalBytes)) + 26);

    const QString warnRunText = appRunning
        ? tr("Warning: %1 is running right now. Closing it first is recommended so it does not overwrite its config on exit.").arg(app.name)
        : QString();
    const QString warnDataText = (includesSensitiveData || permanent)
        ? (includesSensitiveData
               ? tr("Caution: Selection includes Data or Flatpak Override items (logins, profiles, presets, or sandbox rules).")
               : tr("Caution: Permanent deletion bypasses the Trash."))
        : QString();
    if (!warnRunText.isEmpty()) {
        preferredContentW = qMax(preferredContentW, boldFm.horizontalAdvance(warnRunText) + 4);
    }
    if (!warnDataText.isEmpty()) {
        preferredContentW = qMax(preferredContentW, boldFm.horizontalAdvance(warnDataText) + 4);
    }

    int dialogWidth = 0;
    auto *layout = setupConfirmDialog(dialog, dialogWidth, preferredContentW);

    const int contentW = confirmDialogContentWidth(dialogWidth);
    const int cardInnerW = contentW - 22;
    const int headerTextW = contentW - 50;
    auto fixWrappedHeight = [contentW](QLabel *lbl, int maxW = -1) {
        fixWrappedLabelHeight(lbl, maxW > 0 ? maxW : contentW);
    };

    auto *headerRow = new QHBoxLayout();
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(10);
    headerRow->addWidget(
        makeDialogHeaderIcon(&dialog,
                             permanent ? QStringLiteral("dialog-warning") : QStringLiteral("dialog-question"),
                             dialog.devicePixelRatioF()),
        0,
        Qt::AlignLeft | Qt::AlignTop);

    auto *headerCol = new QVBoxLayout();
    headerCol->setContentsMargins(0, 0, 0, 0);
    headerCol->setSpacing(2);

    auto *title = new QLabel(titleText, &dialog);
    title->setFont(titleFont);
    title->setStyleSheet(QStringLiteral("color: %1; background: transparent;")
                             .arg((permanent ? m_critColor : m_infoColor).name()));
    fixWrappedHeight(title, headerTextW);
    headerCol->addWidget(title, 0, Qt::AlignLeft);

    auto *modeLabel = new QLabel(targetNote, &dialog);
    applyMutedPalette(modeLabel);
    fixWrappedHeight(modeLabel, headerTextW);
    headerCol->addWidget(modeLabel, 0, Qt::AlignLeft);

    headerRow->addLayout(headerCol);
    headerRow->addStretch(1);
    layout->addLayout(headerRow);

    if (!warnRunText.isEmpty() || !warnDataText.isEmpty()) {
        auto *noticesCol = new QVBoxLayout();
        noticesCol->setContentsMargins(0, 0, 0, 0);
        noticesCol->setSpacing(3);

        if (!warnRunText.isEmpty()) {
            auto *warnRun = new QLabel(warnRunText, &dialog);
            warnRun->setFont(boldFont);
            warnRun->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            warnRun->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_warnColor.name()));
            fixWrappedHeight(warnRun);
            noticesCol->addWidget(warnRun, 0, Qt::AlignLeft);
        }

        if (!warnDataText.isEmpty()) {
            auto *warnData = new QLabel(warnDataText, &dialog);
            warnData->setFont(boldFont);
            warnData->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            warnData->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_critColor.name()));
            fixWrappedHeight(warnData);
            noticesCol->addWidget(warnData, 0, Qt::AlignLeft);
        }

        layout->addLayout(noticesCol);
    }

    auto *filesCard = new QFrame(&dialog);
    filesCard->setObjectName(QStringLiteral("confirmFilesCard"));
    filesCard->setStyleSheet(
        QStringLiteral("QFrame#confirmFilesCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(cardBg, borderCol));
    auto *filesLayout = new QVBoxLayout(filesCard);
    filesLayout->setContentsMargins(10, 7, 10, 7);
    filesLayout->setSpacing(3);

    for (const AppDataPath &p : selected) {
        auto *row = new QHBoxLayout();
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(10);

        auto *nameRow = new QHBoxLayout();
        nameRow->setContentsMargins(0, 0, 0, 0);
        nameRow->setSpacing(4);

        const QString categoryText = categoryLabel(p.category) + QLatin1Char(':');
        auto *categoryLbl = new QLabel(categoryText, filesCard);
        categoryLbl->setFont(boldFont);
        categoryLbl->setTextFormat(Qt::PlainText);
        categoryLbl->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        categoryLbl->setStyleSheet(QStringLiteral("background: transparent;"));
        nameRow->addWidget(categoryLbl, 0, Qt::AlignLeft | Qt::AlignTop);

        const QString sizeText = formatSize(p.sizeBytes);
        auto *sizeLabel = new QLabel(sizeText, filesCard);
        sizeLabel->setAlignment(Qt::AlignRight | Qt::AlignTop);
        sizeLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
        categoryLbl->ensurePolished();
        sizeLabel->ensurePolished();

        auto *pathLabel = new QLabel(p.path, filesCard);
        pathLabel->setTextFormat(Qt::PlainText);
        pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        pathLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        pathLabel->setStyleSheet(QStringLiteral("background: transparent;"));
        const int catW = qMax(categoryLbl->sizeHint().width(), boldFm.horizontalAdvance(categoryText));
        const int sizeW = qMax(sizeLabel->sizeHint().width(), regularFm.horizontalAdvance(sizeText));
        const int pathW = qMax(120, cardInnerW - catW - 4 - 10 - sizeW);
        fixWrappedLabelHeight(pathLabel, pathW);
        nameRow->addWidget(pathLabel, 0, Qt::AlignLeft | Qt::AlignTop);
        nameRow->addStretch(1);
        row->addLayout(nameRow, 1);

        row->addWidget(sizeLabel, 0, Qt::AlignRight | Qt::AlignTop);

        filesLayout->addLayout(row);
    }

    auto *divider = new QFrame(filesCard);
    divider->setFrameShape(QFrame::NoFrame);
    divider->setFixedHeight(1);
    divider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    filesLayout->addWidget(divider);

    auto *totalRow = new QHBoxLayout();
    totalRow->setContentsMargins(0, 0, 0, 0);
    totalRow->setSpacing(12);

    auto *totalTitle = new QLabel(tr("Total estimated size"), filesCard);
    QFont totFont = totalTitle->font();
    totFont.setBold(true);
    totalTitle->setFont(totFont);
    totalTitle->setStyleSheet(QStringLiteral("background: transparent;"));
    totalRow->addWidget(totalTitle, 1);

    auto *totalVal = new QLabel(formatSize(totalBytes), filesCard);
    totalVal->setFont(totFont);
    totalVal->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    totalVal->setStyleSheet(QStringLiteral("background: transparent;"));
    totalRow->addWidget(totalVal, 0);

    filesLayout->addLayout(totalRow);
    layout->addWidget(filesCard);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dialog);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    cancelBtn->setDefault(true);
    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    btnRow->addWidget(cancelBtn);

    auto *confirmBtn = new QPushButton(
        QIcon::fromTheme(permanent ? QStringLiteral("edit-delete") : QStringLiteral("user-trash")),
        permanent ? tr("Delete Permanently") : tr("Move to Trash"),
        &dialog);
    confirmBtn->setIconSize(QSize(16, 16));
    confirmBtn->setMinimumHeight(30);
    connect(confirmBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    btnRow->addWidget(confirmBtn);

    pinConfirmDialogButtons(dialog, btnRow);
    fitDialogToContent(dialog, dialogWidth);
    return dialog.exec() == QDialog::Accepted;
}

void MainWindow::onResetClicked()
{
    const DesktopAppInfo *app = currentApp();
    if (!app) {
        return;
    }
    const QVector<AppDataPath> selected = checkedPaths();
    if (selected.isEmpty()) {
        return;
    }

    m_processMonitor.refresh();
    const auto runStatus = m_processMonitor.statusForApp(*app);
    if (runStatus.running) {
        const QString appId = app->desktopId;
        const QString appName = app->name;
        rebuildAppList(appId);
        showMessage(KMessageWidget::Warning,
                    tr("%1 is currently running. Close it first before resetting or deleting its data.").arg(appName),
                    true);
        return;
    }
    const bool permanent = m_optDeletePermanent->isChecked();
    const bool createBackup = m_optCreateBackup->isChecked();

    if (!m_skipConfirmDialogs
        && !confirmResetDialog(*app, selected, permanent, createBackup, runStatus.running)) {
        return;
    }

    ResetEngine::Options opts;
    opts.moveToTrash = !permanent;
    opts.createBackup = createBackup;
    opts.allowProtectedSystemFiles = m_includeDangerousSystem;

    const DesktopAppInfo appCopy = *app;
    const ResetReport report = m_resetEngine.execute(appCopy, selected, opts);

    const QString stamp = QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
    appendLog(QStringLiteral(""));
    appendLog(tr("[%1] Reset requested for %2 (%3)").arg(stamp, report.appName, report.appId));

    if (report.abortedByBackupFailure) {
        appendLog(tr("  ERROR: Backup failed (%1) — reset aborted, no files were modified.").arg(report.backupError));
        showMessage(KMessageWidget::Error,
                    tr("Backup failed (%1). Reset aborted — no files were deleted.").arg(report.backupError),
                    true);
        return;
    }

    if (report.backupCreated) {
        appendLog(tr("  Backup saved: %1").arg(report.backupPath));
    }

    for (const ResetItemResult &res : report.items) {
        if (res.success) {
            appendLog(tr("  [OK] %1 %2 (%3)")
                          .arg(res.movedToTrash ? tr("Trashed") : tr("Deleted"),
                               displayHomePath(res.path),
                               formatSize(res.freedBytes)));
        } else {
            appendLog(tr("  [FAIL] %1 — %2").arg(displayHomePath(res.path), res.error));
        }
    }

    QString summary;
    if (report.failedCount == 0) {
        summary = tr("%1 reset complete: %2 %3 (%4 freed).")
                      .arg(report.appName)
                      .arg(report.succeededCount)
                      .arg(permanent ? tr("items deleted") : tr("items moved to Trash"))
                      .arg(formatSize(report.totalFreedBytes));
        if (report.backupCreated) {
            summary += tr(" Backup saved to %1.").arg(displayHomePath(report.backupPath));
        }
        showMessage(KMessageWidget::Positive, summary, true);
    } else {
        summary = tr("%1 reset finished with %2 succeeded and %3 failed (%4 freed). See Log.")
                      .arg(report.appName)
                      .arg(report.succeededCount)
                      .arg(report.failedCount)
                      .arg(formatSize(report.totalFreedBytes));
        showMessage(KMessageWidget::Warning, summary, true);
    }

    appendLog(tr("  Summary: %1").arg(summary));

    if (!isActiveWindow()) {
        const QString notifTitle =
            (report.appName.compare(QStringLiteral("Nexoid"), Qt::CaseInsensitive) == 0)
                ? tr("Nexoid — Reset Complete")
                : tr("Nexoid — %1").arg(report.appName);
        notify(notifTitle, summary);
    }

    rescanAll(appCopy.desktopId);
}

bool MainWindow::confirmUninstallDialog(const DesktopAppInfo &app,
                                        const UninstallEngine::UninstallPlan &plan,
                                        bool appRunning,
                                        bool *removeUserTracesOut) const
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");

    ConfirmDialog dialog(const_cast<MainWindow *>(this));
    dialog.setWindowTitle(tr("Confirm Application Uninstall"));
    dialog.setWindowIcon(windowIcon());
    UiSound::play(UiSound::Cue::Warning);

    const QFont fixedFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    QFont boldFont = dialog.font();
    boldFont.setBold(true);
    QFont titleFont = dialog.font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1.5);
    const QFontMetrics fixedFm(fixedFont);
    const QFontMetrics regularFm(dialog.font());
    const QFontMetrics boldFm(boldFont);
    const QFontMetrics titleFm(titleFont);

    int preferredContentW = 0;
    auto considerRowWidth = [&preferredContentW](int rowW) {
        preferredContentW = qMax(preferredContentW, rowW + 26);
    };

    const QString titleText = tr("Completely uninstall %1?").arg(app.name);
    preferredContentW = qMax(preferredContentW, titleFm.horizontalAdvance(titleText) + 50 + 4);

    const QString commandLineText = QStringLiteral("$ ") + plan.commandDisplay;
    considerRowWidth(fixedFm.horizontalAdvance(commandLineText));

    const QString sudoNoteText = tr("Administrator password (sudo) will be requested inside Nexoid.");
    if (plan.requiresSudo) {
        considerRowWidth(regularFm.horizontalAdvance(sudoNoteText));
    }

    const QString runWarnText = appRunning
        ? tr("Note: %1 is currently running and will be closed automatically before uninstalling.").arg(app.name)
        : QString();
    if (!runWarnText.isEmpty()) {
        preferredContentW = qMax(preferredContentW, boldFm.horizontalAdvance(runWarnText) + 4);
    }

    const QString descText = tr("Source: %1 · %2")
                                 .arg(appOriginBadge(app),
                                      app.origin == AppOrigin::Flatpak
                                          ? app.flatpakId
                                          : (app.origin == AppOrigin::Native
                                                 ? app.xbpsPackageVersion
                                                 : (app.origin == AppOrigin::AppImage
                                                        ? app.appImageRootDir
                                                        : (app.origin == AppOrigin::Hosted && !app.hostedAppId.isEmpty()
                                                               ? app.hostedAppId
                                                               : app.desktopId))));
    preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(descText) + 50 + 4);

    const QString tracesText = app.origin == AppOrigin::AppImage
        ? (plan.userDataPaths.isEmpty()
               ? tr("Also remove isolated config, data, cache, and state folders inside %1").arg(app.appImageRootDir)
               : tr("Also remove all %1 isolated config, cache, state, and data locations (leave no trace)")
                     .arg(plan.userDataPaths.size()))
        : (plan.userDataPaths.isEmpty()
               ? tr("Also remove any remaining user config/cache/data traces")
               : tr("Also remove all %1 user config, cache, state, and data locations (leave no trace)")
                     .arg(plan.userDataPaths.size()));
    preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(tracesText) + 32);

    const QString localHdrText = app.origin == AppOrigin::AppImage
        ? tr("AppImage folder & desktop entry to remove")
        : (app.origin == AppOrigin::Hosted
               ? tr("Shortcut files to remove (host launcher/browser is never touched)")
               : tr("Installed files to remove (source repos are never touched)"));
    QStringList allLocal = plan.rootPathsToRemove;
    allLocal.append(plan.userPathsToRemove);
    if (app.origin == AppOrigin::Local || app.origin == AppOrigin::AppImage || app.origin == AppOrigin::Hosted) {
        considerRowWidth(boldFm.horizontalAdvance(localHdrText));
        for (const QString &path : allLocal) {
            considerRowWidth(fixedFm.horizontalAdvance(path));
        }
    } else if (app.origin == AppOrigin::Native && !plan.xbpsPreviewLines.isEmpty()) {
        if (plan.xbpsBlockedByDeps) {
            for (const QString &line : plan.xbpsPreviewLines) {
                preferredContentW = qMax(preferredContentW,
                                         qMin(fixedFm.horizontalAdvance(line) + 26, 680));
            }
        } else {
            for (const QString &raw : plan.xbpsPreviewLines) {
                const QStringList cols = raw.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                const QString pkgLabelText = cols.size() >= 2 ? cols.at(0) : raw;
                QString rightText = tr("remove");
                if (cols.size() >= 5) {
                    bool ok = false;
                    const qint64 installedBytes = cols.at(4).toLongLong(&ok);
                    if (ok && installedBytes > 0) {
                        rightText = formatSize(installedBytes);
                    }
                }
                considerRowWidth(fixedFm.horizontalAdvance(pkgLabelText) + 10
                                 + regularFm.horizontalAdvance(rightText));
            }
        }
    }

    int dialogWidth = 0;
    auto *layout = setupConfirmDialog(dialog, dialogWidth, preferredContentW);

    const int contentW = confirmDialogContentWidth(dialogWidth);
    const int cardInnerW = contentW - 22;
    const int headerTextW = contentW - 50;
    auto fixWrappedHeight = [contentW](QLabel *lbl, int maxW = -1) {
        fixWrappedLabelHeight(lbl, maxW > 0 ? maxW : contentW);
    };

    auto *headerRow = new QHBoxLayout();
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(10);
    headerRow->addWidget(
        makeDialogHeaderIcon(&dialog, QStringLiteral("dialog-warning"), dialog.devicePixelRatioF()),
        0,
        Qt::AlignLeft | Qt::AlignTop);

    auto *headerCol = new QVBoxLayout();
    headerCol->setContentsMargins(0, 0, 0, 0);
    headerCol->setSpacing(2);

    auto *title = new QLabel(titleText, &dialog);
    title->setFont(titleFont);
    title->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_critColor.name()));
    fixWrappedHeight(title, headerTextW);
    headerCol->addWidget(title, 0, Qt::AlignLeft);

    auto *desc = new QLabel(descText, &dialog);
    applyMutedPalette(desc);
    fixWrappedHeight(desc, headerTextW);
    headerCol->addWidget(desc, 0, Qt::AlignLeft);

    headerRow->addLayout(headerCol);
    headerRow->addStretch(1);
    layout->addLayout(headerRow);

    // Compact Command card
    auto *cmdCard = new QFrame(&dialog);
    cmdCard->setObjectName(QStringLiteral("confirmCmdCard"));
    cmdCard->setStyleSheet(
        QStringLiteral("QFrame#confirmCmdCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
            .arg(cardBg, borderCol));
    auto *cmdLayout = new QVBoxLayout(cmdCard);
    cmdLayout->setContentsMargins(10, 7, 10, 7);
    cmdLayout->setSpacing(3);

    auto *cmdTitle = new QLabel(tr("Command"), cmdCard);
    cmdTitle->setFont(boldFont);
    cmdTitle->setStyleSheet(QStringLiteral("background: transparent;"));
    cmdLayout->addWidget(cmdTitle);

    auto *cmdLine = new QLabel(commandLineText, cmdCard);
    cmdLine->setFont(fixedFont);
    cmdLine->setTextInteractionFlags(Qt::TextSelectableByMouse);
    cmdLine->setStyleSheet(QStringLiteral("background: transparent;"));
    fixWrappedHeight(cmdLine, cardInnerW);
    cmdLayout->addWidget(cmdLine);

    if (plan.requiresSudo) {
        auto *sudoNote = new QLabel(sudoNoteText, cmdCard);
        sudoNote->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
        fixWrappedHeight(sudoNote, cardInnerW);
        cmdLayout->addWidget(sudoNote);
    }
    layout->addWidget(cmdCard);

    if (!runWarnText.isEmpty()) {
        auto *runWarn = new QLabel(runWarnText, &dialog);
        runWarn->setFont(boldFont);
        runWarn->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        runWarn->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_warnColor.name()));
        fixWrappedHeight(runWarn);
        layout->addWidget(runWarn, 0, Qt::AlignLeft);
    }

    // Clean, auto-sized XBPS package preview OR Local file list
    if (app.origin == AppOrigin::Native && !plan.xbpsPreviewLines.isEmpty()) {
        auto *pkgCard = new QFrame(&dialog);
        pkgCard->setObjectName(QStringLiteral("confirmPkgCard"));
        pkgCard->setStyleSheet(
            QStringLiteral("QFrame#confirmPkgCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
                .arg(cardBg, borderCol));
        auto *pl = new QVBoxLayout(pkgCard);
        pl->setContentsMargins(10, 7, 10, 7);
        pl->setSpacing(3);

        auto *hdr = new QLabel(
            plan.xbpsBlockedByDeps
                ? tr("Dependency conflict — uninstall blocked:")
                : tr("Packages to remove"),
            pkgCard);
        hdr->setFont(boldFont);
        hdr->setStyleSheet(plan.xbpsBlockedByDeps
                               ? QStringLiteral("color: %1; background: transparent;").arg(m_critColor.name())
                               : QStringLiteral("background: transparent;"));
        pl->addWidget(hdr);

        if (plan.xbpsBlockedByDeps) {
            auto *errText = new QLabel(plan.xbpsPreviewLines.join(QLatin1Char('\n')), pkgCard);
            errText->setFont(fixedFont);
            errText->setStyleSheet(QStringLiteral("background: transparent;"));
            fixWrappedHeight(errText, cardInnerW);
            pl->addWidget(errText);
        } else {
            for (const QString &raw : plan.xbpsPreviewLines) {
                const QStringList cols = raw.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                auto *row = new QHBoxLayout();
                row->setContentsMargins(0, 0, 0, 0);
                row->setSpacing(12);

                const QString pkgLabelText = cols.size() >= 2 ? cols.at(0) : raw;
                auto *left = new QLabel(pkgLabelText, pkgCard);
                left->setFont(fixedFont);
                left->setStyleSheet(QStringLiteral("background: transparent;"));
                row->addWidget(left, 1);

                QString rightText = tr("remove");
                if (cols.size() >= 5) {
                    bool ok = false;
                    const qint64 installedBytes = cols.at(4).toLongLong(&ok);
                    if (ok && installedBytes > 0) {
                        rightText = formatSize(installedBytes);
                    }
                }
                auto *right = new QLabel(rightText, pkgCard);
                right->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
                right->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
                row->addWidget(right, 0);

                pl->addLayout(row);
            }
        }
        layout->addWidget(pkgCard);
    } else if (app.origin == AppOrigin::Local || app.origin == AppOrigin::AppImage || app.origin == AppOrigin::Hosted) {
        auto *filesCard = new QFrame(&dialog);
        filesCard->setObjectName(QStringLiteral("confirmLocalFilesCard"));
        filesCard->setStyleSheet(
            QStringLiteral("QFrame#confirmLocalFilesCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
                .arg(cardBg, borderCol));
        auto *fl = new QVBoxLayout(filesCard);
        fl->setContentsMargins(10, 7, 10, 7);
        fl->setSpacing(3);

        auto *hdr = new QLabel(localHdrText, filesCard);
        hdr->setFont(boldFont);
        hdr->setStyleSheet(QStringLiteral("background: transparent;"));
        fixWrappedHeight(hdr, cardInnerW);
        fl->addWidget(hdr);

        for (const QString &path : allLocal) {
            auto *row = new QLabel(path, filesCard);
            row->setTextFormat(Qt::PlainText);
            row->setFont(fixedFont);
            row->setTextInteractionFlags(Qt::TextSelectableByMouse);
            row->setAlignment(Qt::AlignLeft | Qt::AlignTop);
            row->setStyleSheet(QStringLiteral("background: transparent;"));
            fixWrappedHeight(row, cardInnerW);
            fl->addWidget(row);
        }
        layout->addWidget(filesCard);
    }

    auto *removeTracesCheck = new QCheckBox(tracesText, &dialog);
    removeTracesCheck->setChecked(true);
    if (!plan.userDataPaths.isEmpty()) {
        removeTracesCheck->setToolTip(
            tr("Also remove user config, cache, state, and data locations from your home directory (leave no trace)."));
    }
    layout->addWidget(removeTracesCheck);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dialog);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    cancelBtn->setDefault(true);
    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    btnRow->addWidget(cancelBtn);

    auto *confirmBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")),
                                       tr("Uninstall %1").arg(app.name),
                                       &dialog);
    confirmBtn->setIconSize(QSize(16, 16));
    confirmBtn->setMinimumHeight(30);
    confirmBtn->setEnabled(!plan.xbpsBlockedByDeps);
    connect(confirmBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    btnRow->addWidget(confirmBtn);

    pinConfirmDialogButtons(dialog, btnRow);
    fitDialogToContent(dialog, dialogWidth);
    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    if (removeUserTracesOut) {
        *removeUserTracesOut = removeTracesCheck->isChecked();
    }
    return true;
}

bool MainWindow::promptSudoPassword(const QString &appName, QString *passwordOut)
{
    return promptSudoPasswordForAction(tr("to uninstall %1").arg(appName), passwordOut);
}

bool MainWindow::promptSudoPasswordForAction(const QString &actionDescription, QString *passwordOut)
{
    QString user = qEnvironmentVariable("USER");
    if (user.isEmpty()) {
        user = QFileInfo(QDir::homePath()).fileName();
    }

    QString lastError;
    for (int attempt = 0; attempt < 3; ++attempt) {
        KPasswordDialog dialog(this);
        configureFixedDialogChrome(dialog);
        dialog.setWindowTitle(tr("Authentication Required"));
        dialog.setWindowIcon(windowIcon());
        QString prompt = tr("Enter your sudo password %1 (user: %2).").arg(actionDescription, user);
        if (!lastError.isEmpty()) {
            prompt = tr("Incorrect password. Please try again %1 (user: %2).").arg(actionDescription, user);
        }
        dialog.setPrompt(prompt);
        if (QLayout *dlgLayout = dialog.layout()) {
            dlgLayout->setSizeConstraint(QLayout::SetFixedSize);
        }

        if (dialog.exec() != QDialog::Accepted) {
            return false;
        }

        QString pw = dialog.password();
        QString err;
        if (UninstallEngine::verifySudoPassword(pw, &err)) {
            if (passwordOut) {
                *passwordOut = pw;
            }
            pw.fill(QChar::Null);
            return true;
        }
        pw.fill(QChar::Null);
        lastError = err;
    }

    showMessage(KMessageWidget::Error, tr("Sudo authentication failed after 3 attempts."), true);
    return false;
}

void MainWindow::onUninstallClicked()
{
    if (m_uninstallBusy) {
        return;
    }
    const DesktopAppInfo *app = currentApp();
    if (!app) {
        return;
    }

    const DesktopAppInfo appCopy = *app;
    const UninstallEngine::UninstallPlan plan = m_uninstallEngine.buildPlan(appCopy, true, m_includeDangerousSystem);
    if (!plan.allowed) {
        showMessage(KMessageWidget::Warning, plan.blockReason, true);
        return;
    }

    m_processMonitor.refresh();
    const auto runStatus = m_processMonitor.statusForApp(appCopy);
    if (runStatus.running) {
        rebuildAppList(appCopy.desktopId);
        showMessage(KMessageWidget::Warning,
                    tr("%1 is currently running. Close it first before uninstalling it.").arg(appCopy.name),
                    true);
        return;
    }

    bool removeUserTraces = true;
    if (m_skipConfirmDialogs) {
        if (plan.xbpsBlockedByDeps) {
            showMessage(KMessageWidget::Warning,
                        tr("Cannot uninstall %1 due to dependency conflicts:\n%2")
                            .arg(appCopy.name, plan.xbpsPreviewLines.join(QLatin1Char('\n'))),
                        true);
            return;
        }
    } else if (!confirmUninstallDialog(appCopy, plan, runStatus.running, &removeUserTraces)) {
        return;
    }

    QString sudoPassword;
    if (plan.requiresSudo) {
        if (!promptSudoPassword(appCopy.name, &sudoPassword)) {
            showMessage(KMessageWidget::Information, tr("Uninstall cancelled."), true);
            return;
        }
    }

    // Close app first if running.
    if (runStatus.running) {
        QString closeErr;
        ProcessMonitor::closeApplication(appCopy, runStatus.pids, &closeErr);
    }

    m_uninstallBusy = true;
    m_uninstallButton->setEnabled(false);
    m_resetButton->setEnabled(false);
    m_rescanButton->setEnabled(false);
    const bool createBackup = m_optCreateBackup->isChecked();

    showMessage(KMessageWidget::Information, tr("Uninstalling %1…").arg(appCopy.name), false);
    appendLog(QStringLiteral(""));
    appendLog(tr("[%1] Uninstalling %2 (%3)…")
                  .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")),
                       appCopy.name,
                       originLabel(appCopy.origin)));

    // Run uninstall on a background thread so the UI stays responsive.
    QPointer<MainWindow> guard(this);
    QThread *worker = QThread::create([guard, appCopy, plan, removeUserTraces, createBackup, sudoPassword]() mutable {
        UninstallEngine engine;
        const UninstallEngine::UninstallResult res =
            engine.execute(appCopy, plan, removeUserTraces, createBackup, sudoPassword, false);
        sudoPassword.fill(QChar::Null);

        QMetaObject::invokeMethod(
            guard,
            [guard, appCopy, res]() {
                if (!guard) {
                    return;
                }
                guard->m_uninstallBusy = false;
                guard->m_rescanButton->setEnabled(true);

                for (const QString &line : res.logLines) {
                    guard->appendLog(line);
                }

                if (res.success) {
                    if (appCopy.origin == AppOrigin::Native && !appCopy.xbpsPackage.isEmpty()) {
                        XbpsInstallHistory::removePackages(guard->m_nexoidXbpsHistory, {appCopy.xbpsPackage});
                        if (guard->m_xbpsModel) {
                            guard->m_xbpsModel->setNexoidInstalledRecords(guard->m_nexoidXbpsHistory);
                        }
                        guard->m_xbpsCatalogLoaded = false;
                    }
                    guard->appendLog(MainWindow::tr("  Summary: %1").arg(res.summary));
                    guard->showMessage(KMessageWidget::Positive, res.summary + QLatin1Char('.'), true);
                    if (!guard->isActiveWindow()) {
                        guard->notify(MainWindow::tr("Nexoid — Uninstalled %1").arg(appCopy.name), res.summary);
                    }
                } else {
                    guard->appendLog(MainWindow::tr("  ERROR: %1").arg(res.error));
                    guard->showMessage(KMessageWidget::Error,
                                       MainWindow::tr("Failed to uninstall %1: %2").arg(appCopy.name, res.error),
                                       true);
                }

                guard->rescanAll();

                if (res.success && res.desktopRefreshRecommended) {
                    guard->promptAndRunKdeRefresh(
                        MainWindow::tr("%1 was uninstalled. Refresh KDE Plasma to update the application launcher and icon caches.")
                            .arg(appCopy.name),
                        res.detectedDesktopFiles);
                }
            },
            Qt::QueuedConnection);
    });
    trackWorkerThread(worker);
    worker->start();
    sudoPassword.fill(QChar::Null);
}

void MainWindow::logSessionBanner()
{
    const QString platform = QGuiApplication::platformName();
    const QString desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP");
    const QString sessionDesc = desktop.isEmpty() ? platform : QStringLiteral("%1 (%2)").arg(desktop, platform);
    appendStructuredLog(
        LogLevel::Info,
        QStringLiteral("SYSTEM"),
        tr("Session started — Nexoid v%1 on %2 · Language: %3 · UI sounds: %4 · XBPS security audit: %5 · Nexoid-tracked XBPS packages: %6.")
            .arg(QCoreApplication::applicationVersion(),
                 sessionDesc,
                 m_language,
                 m_muteUiSounds ? tr("Muted") : tr("Enabled"),
                 m_xbpsSecurityAuditEnabled ? tr("Enabled") : tr("Disabled"),
                 QString::number(m_nexoidXbpsHistory.size())));
}

void MainWindow::appendLog(const QString &line)
{
    if (line.trimmed().isEmpty()) {
        return;
    }

    QString msg = line;
    static const QRegularExpression tsPrefixRe(QStringLiteral("^\\[(\\d{2}:\\d{2}:\\d{2})\\]\\s+"));
    const QRegularExpressionMatch tsMatch = tsPrefixRe.match(msg);
    if (tsMatch.hasMatch()) {
        msg = msg.mid(tsMatch.capturedLength());
    }

    const bool indentedDetail = msg.startsWith(QStringLiteral("  "));
    const QString cleanMsg = msg.trimmed();
    const QString low = cleanMsg.toLower();

    // Detect category from content, or inherit last category for indented detail lines.
    QString category = m_lastLogCategory;
    if (!indentedDetail) {
        if (low.contains(QStringLiteral("appimage")) || low.contains(QStringLiteral("nexoidappimg"))) {
            category = QStringLiteral("APPIMAGE");
        } else if (low.contains(QStringLiteral("xbps")) || low.contains(QStringLiteral("repositor"))) {
            category = QStringLiteral("XBPS");
        } else if (low.contains(QStringLiteral("orphan")) || low.contains(QStringLiteral("huérfan"))) {
            category = QStringLiteral("ORPHANS");
        } else if (low.contains(QStringLiteral("plasma")) || low.contains(QStringLiteral("kbuildsycoca"))
                   || low.contains(QStringLiteral("kde"))) {
            category = QStringLiteral("KDE");
        } else if (low.contains(QStringLiteral("update")) || low.contains(QStringLiteral("release"))
                   || low.contains(QStringLiteral("github")) || low.contains(QStringLiteral("actualiz"))
                   || low.contains(QStringLiteral("versión"))) {
            category = QStringLiteral("UPDATE");
        } else if (low.contains(QStringLiteral("uninstall")) || low.contains(QStringLiteral("reset"))
                   || low.contains(QStringLiteral("backup")) || low.contains(QStringLiteral("trash"))
                   || low.contains(QStringLiteral("close")) || low.contains(QStringLiteral("app"))
                   || low.contains(QStringLiteral("desinstal")) || low.contains(QStringLiteral("restablec"))
                   || low.contains(QStringLiteral("copia de seguridad")) || low.contains(QStringLiteral("papelera"))) {
            category = QStringLiteral("APPS");
        } else {
            category = QStringLiteral("SYSTEM");
        }
    }

    LogLevel level = indentedDetail ? LogLevel::Detail : LogLevel::Info;
    if (low.startsWith(QStringLiteral("error:")) || low.startsWith(QStringLiteral("blocked:"))
        || low.startsWith(QStringLiteral("bloqueado:"))
        || low.contains(QStringLiteral("critical")) || low.contains(QStringLiteral("crític"))
        || low.contains(QStringLiteral("failed")) || low.contains(QStringLiteral("falló"))
        || low.contains(QStringLiteral("threat")) || low.contains(QStringLiteral("amenaza"))) {
        level = LogLevel::Error;
    } else if (low.startsWith(QStringLiteral("warning")) || low.contains(QStringLiteral("warning"))
               || low.startsWith(QStringLiteral("advertencia")) || low.contains(QStringLiteral("advertencia"))
               || low.contains(QStringLiteral("skipped")) || low.contains(QStringLiteral("omitid"))
               || low.contains(QStringLiteral("cancelled")) || low.contains(QStringLiteral("cancelad"))) {
        level = LogLevel::Warning;
    } else if (low.startsWith(QStringLiteral("summary:")) || low.startsWith(QStringLiteral("resumen:"))
               || low.startsWith(QStringLiteral("ok:"))
               || low.contains(QStringLiteral("synchronized")) || low.contains(QStringLiteral("sincronizad"))
               || low.contains(QStringLiteral("passed")) || low.contains(QStringLiteral("superad"))
               || low.contains(QStringLiteral("installed successfully"))
               || low.contains(QStringLiteral("instalado correctamente"))
               || low.contains(QStringLiteral("instalados correctamente"))
               || low.contains(QStringLiteral("backup created"))
               || low.contains(QStringLiteral("copia de seguridad creada"))) {
        level = LogLevel::Success;
    }

    appendStructuredLog(level, category, indentedDetail ? (QStringLiteral("  ") + cleanMsg) : cleanMsg);
}

void MainWindow::appendStructuredLog(LogLevel level, const QString &category, const QString &message)
{
    if (message.trimmed().isEmpty()) {
        return;
    }
    const QString cat = category.isEmpty() ? QStringLiteral("SYSTEM") : category.toUpper();
    m_lastLogCategory = cat;

    LogEntry entry;
    entry.timestamp = QDateTime::currentDateTime();
    entry.timeText = entry.timestamp.toString(QStringLiteral("HH:mm:ss"));
    entry.level = level;
    entry.category = cat;
    entry.message = message;

    constexpr int kMaxLogEntries = 5000;
    constexpr int kEvictLogEntries = 500;
    if (m_logEntries.size() >= kMaxLogEntries) {
        m_logEntries.erase(m_logEntries.begin(), m_logEntries.begin() + kEvictLogEntries);
        m_logEntries.append(entry);
        updateLogSummary();
        renderLogEntries();
        return;
    }

    m_logEntries.append(entry);

    switch (entry.level) {
    case LogLevel::Success:
        ++m_logOkCount;
        break;
    case LogLevel::Warning:
        ++m_logWarnCount;
        break;
    case LogLevel::Error:
        ++m_logErrCount;
        break;
    case LogLevel::Info:
    case LogLevel::Detail:
        ++m_logInfoCount;
        break;
    }

    if (logEntryMatchesFilter(entry)) {
        ++m_logShownCount;
        appendFormattedLogEntry(entry, true);
    }
    updateLogSummaryUi();
}

bool MainWindow::logEntryMatchesFilter(const LogEntry &entry) const
{
    if (m_logLevelFilter) {
        const QString lvl = m_logLevelFilter->currentData().toString();
        if (lvl == QLatin1String("success") && entry.level != LogLevel::Success) {
            return false;
        }
        if (lvl == QLatin1String("info") && entry.level != LogLevel::Info && entry.level != LogLevel::Detail) {
            return false;
        }
        if (lvl == QLatin1String("warning") && entry.level != LogLevel::Warning) {
            return false;
        }
        if (lvl == QLatin1String("error") && entry.level != LogLevel::Error) {
            return false;
        }
    }

    if (m_logCategoryFilter) {
        const QString cat = m_logCategoryFilter->currentData().toString();
        if (cat != QLatin1String("all") && entry.category != cat) {
            return false;
        }
    }

    if (m_logSearchEdit) {
        const QString query = m_logSearchEdit->text().trimmed();
        if (!query.isEmpty()
            && !entry.message.contains(query, Qt::CaseInsensitive)
            && !entry.category.contains(query, Qt::CaseInsensitive)
            && !entry.timeText.contains(query, Qt::CaseInsensitive)) {
            return false;
        }
    }
    return true;
}

void MainWindow::appendFormattedLogEntry(const LogEntry &entry, bool autoScroll)
{
    if (!m_logView) {
        return;
    }

    QTextCursor cursor = m_logView->textCursor();
    cursor.movePosition(QTextCursor::End);
    if (!m_logView->document()->isEmpty()) {
        cursor.insertText(QStringLiteral("\n"));
    }

    QTextCharFormat tsFmt;
    tsFmt.setForeground(m_mutedColor);
    cursor.insertText(entry.timeText + QLatin1Char(' '), tsFmt);

    QString badgeTag = QStringLiteral("[INFO]");
    QColor badgeColor = m_infoColor;
    QColor msgColor = m_normalColor;
    switch (entry.level) {
    case LogLevel::Info:
        badgeTag = QStringLiteral("[INFO]");
        badgeColor = m_infoColor;
        msgColor = m_normalColor;
        break;
    case LogLevel::Success:
        badgeTag = QStringLiteral("[OK]");
        badgeColor = m_posColor;
        msgColor = m_posColor;
        break;
    case LogLevel::Warning:
        badgeTag = QStringLiteral("[WARN]");
        badgeColor = m_brandAccent;
        msgColor = m_brandAccent;
        break;
    case LogLevel::Error:
        badgeTag = QStringLiteral("[ERR]");
        badgeColor = m_critColor;
        msgColor = m_critColor;
        break;
    case LogLevel::Detail:
        badgeTag = QStringLiteral("[-]");
        badgeColor = m_mutedColor;
        msgColor = m_mutedColor;
        break;
    }

    // Tight brackets with padding AFTER ']' + uniform ASCII DemiBold weight so
    // every severity/category column aligns to the exact pixel with no gaps inside brackets.
    QTextCharFormat badgeFmt;
    badgeFmt.setForeground(badgeColor);
    badgeFmt.setFontWeight(QFont::DemiBold);
    cursor.insertText(badgeTag.leftJustified(7, QLatin1Char(' ')), badgeFmt);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    QColor catColor = m_infoColor;
    if (entry.category == QLatin1String("XBPS")) {
        catColor = m_posColor;
    } else if (entry.category == QLatin1String("APPIMAGE")) {
        catColor = dark ? QColor(QStringLiteral("#56d4ff")) : QColor(QStringLiteral("#0077b6"));
    } else if (entry.category == QLatin1String("SERVICES")) {
        catColor = dark ? QColor(QStringLiteral("#7dd3fc")) : QColor(QStringLiteral("#0369a1"));
    } else if (entry.category == QLatin1String("ORPHANS")) {
        catColor = m_brandAccent;
    } else if (entry.category == QLatin1String("KDE")) {
        catColor = dark ? QColor(QStringLiteral("#c58af9")) : QColor(QStringLiteral("#6f42c1"));
    } else if (entry.category == QLatin1String("UPDATE")) {
        catColor = dark ? QColor(QStringLiteral("#4fd1c5")) : QColor(QStringLiteral("#0d7c74"));
    } else if (entry.category == QLatin1String("SYSTEM")) {
        catColor = m_mutedColor;
    }

    QTextCharFormat catFmt;
    catFmt.setForeground(catColor);
    catFmt.setFontWeight(QFont::DemiBold);
    const QString catTag = QStringLiteral("[%1]").arg(entry.category).leftJustified(11, QLatin1Char(' '));
    cursor.insertText(catTag, catFmt);

    QTextCharFormat msgFmt;
    msgFmt.setForeground(msgColor);
    if (entry.level == LogLevel::Error) {
        msgFmt.setFontWeight(QFont::DemiBold);
    }
    cursor.insertText(entry.message, msgFmt);

    if (autoScroll) {
        QScrollBar *sb = m_logView->verticalScrollBar();
        sb->setValue(sb->maximum());
    }
}

void MainWindow::renderLogEntries()
{
    if (!m_logView) {
        return;
    }
    m_logView->setUpdatesEnabled(false);
    m_logView->clear();
    QTextCursor editCursor = m_logView->textCursor();
    editCursor.beginEditBlock();
    m_logShownCount = 0;
    for (const LogEntry &entry : m_logEntries) {
        if (logEntryMatchesFilter(entry)) {
            ++m_logShownCount;
            appendFormattedLogEntry(entry, false);
        }
    }
    editCursor.endEditBlock();
    if (QScrollBar *sb = m_logView->verticalScrollBar()) {
        sb->setValue(sb->maximum());
    }
    m_logView->setUpdatesEnabled(true);
    updateLogSummaryUi();
}

void MainWindow::updateLogSummaryUi()
{
    if (!m_logTitleLabel || !m_logSubtitleLabel || !m_logTitlePill) {
        return;
    }

    QColor dotCol = m_infoColor;
    if (m_logErrCount > 0) {
        dotCol = m_critColor;
    } else if (m_logWarnCount > 0) {
        dotCol = m_brandAccent;
    } else if (m_logOkCount > 0) {
        dotCol = m_posColor;
    }
    styleDynamicTitlePill(m_logTitlePill, m_logTitleLabel, dotCol);

    const int total = m_logEntries.size();
    m_logTitleLabel->setText(
        tr("Session Activity Log · %1 %2")
            .arg(total)
            .arg(total == 1 ? tr("entry") : tr("entries")));
    m_logSubtitleLabel->setText(
        tr("Started at %1 · Nexoid v%2 · Tracks scans, cleanups, XBPS, services, and updates.")
            .arg(m_sessionStartTime.isValid()
                     ? m_sessionStartTime.toString(QStringLiteral("HH:mm:ss"))
                     : QTime::currentTime().toString(QStringLiteral("HH:mm:ss")),
                 QCoreApplication::applicationVersion()));

    if (m_logPillInfo) {
        m_logPillInfo->setText(tr("%1 info").arg(m_logInfoCount));
        m_logPillInfo->setVisible(m_logInfoCount > 0);
    }
    if (m_logPillSuccess) {
        m_logPillSuccess->setText(tr("%1 ok").arg(m_logOkCount));
        m_logPillSuccess->setVisible(m_logOkCount > 0);
    }
    if (m_logPillWarn) {
        m_logPillWarn->setText(tr("%1 warn").arg(m_logWarnCount));
        m_logPillWarn->setVisible(m_logWarnCount > 0);
    }
    if (m_logPillError) {
        m_logPillError->setText(tr("%1 err").arg(m_logErrCount));
        m_logPillError->setVisible(m_logErrCount > 0);
    }
    if (m_logShownLabel) {
        m_logShownLabel->setText(
            m_logShownCount == total
                ? tr("Showing all %1 %2").arg(total).arg(total == 1 ? tr("entry") : tr("entries"))
                : tr("Showing %1 of %2 entries (filtered)").arg(m_logShownCount).arg(total));
    }
    if (m_logExportButton) {
        m_logExportButton->setEnabled(total > 0);
    }
    if (m_logCopyButton) {
        m_logCopyButton->setEnabled(m_logShownCount > 0);
    }
    if (m_logClearButton) {
        m_logClearButton->setEnabled(total > 0);
    }
}

void MainWindow::updateLogSummary()
{
    m_logInfoCount = 0;
    m_logOkCount = 0;
    m_logWarnCount = 0;
    m_logErrCount = 0;
    m_logShownCount = 0;
    for (const LogEntry &entry : m_logEntries) {
        if (logEntryMatchesFilter(entry)) {
            ++m_logShownCount;
        }
        switch (entry.level) {
        case LogLevel::Success:
            ++m_logOkCount;
            break;
        case LogLevel::Warning:
            ++m_logWarnCount;
            break;
        case LogLevel::Error:
            ++m_logErrCount;
            break;
        case LogLevel::Info:
        case LogLevel::Detail:
            ++m_logInfoCount;
            break;
        }
    }
    updateLogSummaryUi();
}

void MainWindow::onLogFilterChanged()
{
    renderLogEntries();
}

void MainWindow::onCopyLog()
{
    QGuiApplication::clipboard()->setText(m_logView->toPlainText());
    showMessage(KMessageWidget::Information, tr("Log copied to clipboard."), true);
}

void MainWindow::onExportLog()
{
    if (m_logEntries.isEmpty()) {
        return;
    }
    const QString defaultName = QDir::homePath()
        + QStringLiteral("/nexoid-session-%1.log")
              .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const QString path = QFileDialog::getSaveFileName(
        this,
        tr("Export Session Log"),
        defaultName,
        tr("Log files (*.log *.txt);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        showMessage(KMessageWidget::Error,
                    tr("Could not export log to %1: %2").arg(displayHomePath(path), file.errorString()),
                    true);
        return;
    }
    const QByteArray payload = m_logView->toPlainText().toUtf8() + '\n';
    file.write(payload);
    file.close();
    appendStructuredLog(LogLevel::Success,
                        QStringLiteral("SYSTEM"),
                        tr("Exported session log to %1.").arg(displayHomePath(path)));
    showMessage(KMessageWidget::Positive,
                tr("Session log exported to %1.").arg(displayHomePath(path)),
                true);
}

void MainWindow::onClearLog()
{
    m_logEntries.clear();
    m_logInfoCount = 0;
    m_logOkCount = 0;
    m_logWarnCount = 0;
    m_logErrCount = 0;
    m_logShownCount = 0;
    m_logView->clear();
    updateLogSummaryUi();
}

void MainWindow::populateOrphansTab()
{
    const QString keepOrphanPath = selectedOrphanPath();
    m_updatingOrphans = true;
    const int prevSortCol = m_orphansTree->header()->sortIndicatorSection();
    const Qt::SortOrder prevSortOrd = m_orphansTree->header()->sortIndicatorOrder();
    m_orphansTree->setUpdatesEnabled(false);
    m_orphansTree->setSortingEnabled(false);
    m_orphansTree->clear();

    const QIcon folderRowIcon = QIcon::fromTheme(QStringLiteral("folder"));
    const QIcon fileRowIcon = QIcon::fromTheme(QStringLiteral("text-x-generic"));

    QTreeWidgetItem *restoreOrphanItem = nullptr;
    for (int i = 0; i < m_orphans.size(); ++i) {
        const OrphanItem &o = m_orphans.at(i);
        auto *ti = new SizeTreeWidgetItem(m_orphansTree);
        ti->setFlags(ti->flags() | Qt::ItemIsUserCheckable);
        ti->setCheckState(0, Qt::Unchecked);
        ti->setText(0, displayHomePath(o.path));
        ti->setIcon(0, o.isDirectory ? folderRowIcon : fileRowIcon);
        ti->setData(0, kPathIndexRole, i);
        if (!keepOrphanPath.isEmpty() && o.path == keepOrphanPath) {
            restoreOrphanItem = ti;
        }

        QString tip = o.path;
        if (!o.reason.isEmpty()) {
            tip += QStringLiteral("\n") + o.reason;
        }
        if (!o.note.isEmpty()) {
            tip += QStringLiteral("\n") + o.note;
        }
        if (!o.contentSummary.isEmpty()) {
            tip += QStringLiteral("\n") + tr("Inside file: %1").arg(o.contentSummary);
        }
        ti->setToolTip(0, tip);

        QString typeText;
        QColor typeCol = m_warnColor;
        if (o.isBrowserIntegrationStub) {
            typeText = tr("Browser Stub");
            typeCol = m_mutedColor;
        } else if (o.isBrokenLauncher) {
            typeText = tr("Broken Launcher");
            typeCol = m_critColor;
        } else if (o.isBrokenSymlink) {
            typeText = tr("Broken Symlink");
            typeCol = m_critColor;
        } else if (o.isFlatpak) {
            typeText = o.category == EntryCategory::FlatpakOverride ? tr("Flatpak Override") : tr("Flatpak");
            typeCol = m_brandAccent;
        } else {
            typeText = categoryLabel(o.category);
            typeCol = (o.category == EntryCategory::Cache) ? m_posColor : m_warnColor;
        }
        ti->setText(1, typeText);
        ti->setForeground(1, QBrush(typeCol));
        QFont tf = ti->font(1);
        tf.setBold(true);
        ti->setFont(1, tf);

        ti->setText(2, o.sizeComputed ? formatSize(o.sizeBytes) : tr("…"));
        ti->setData(2, kSizeBytesRole, o.sizeComputed ? o.sizeBytes : -1);
        ti->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);

        QString desc = o.reason;
        if (!o.contentSummary.isEmpty()) {
            desc = QStringLiteral("%1 · %2").arg(o.contentSummary, o.reason);
        } else if (!o.note.isEmpty()) {
            desc = QStringLiteral("%1 · %2").arg(o.note, o.reason);
        }
        ti->setText(3, desc);
        ti->setToolTip(3, desc);
        ti->setForeground(3, QBrush(m_mutedColor));
    }
    m_orphansTree->setSortingEnabled(true);
    if (prevSortCol >= 0) {
        m_orphansTree->sortItems(prevSortCol, prevSortOrd);
    } else {
        m_orphansTree->header()->setSortIndicator(-1, Qt::AscendingOrder);
    }
    if (restoreOrphanItem) {
        const QSignalBlocker orphanBlocker(m_orphansTree);
        m_orphansTree->setCurrentItem(restoreOrphanItem);
    }
    m_orphansTree->setUpdatesEnabled(true);
    m_updatingOrphans = false;

    const bool hasOrphans = !m_orphans.isEmpty();
    m_orphansStack->setCurrentIndex(hasOrphans ? kPathsTreePage : kPathsEmptyPage);
    m_selectSafeOrphansButton->setEnabled(hasOrphans);
    m_clearOrphansButton->setEnabled(hasOrphans);

    updateOrphanSelectionSummary();
    updateOrphanActionButtons();
}

void MainWindow::onOrphanItemChanged(QTreeWidgetItem *item, int column)
{
    if (m_updatingOrphans || !item || column != 0) {
        return;
    }
    updateOrphanSelectionSummary();
}

void MainWindow::onSelectSafeOrphans()
{
    m_updatingOrphans = true;
    for (int r = 0; r < m_orphansTree->topLevelItemCount(); ++r) {
        QTreeWidgetItem *ti = m_orphansTree->topLevelItem(r);
        const int idx = ti->data(0, kPathIndexRole).toInt();
        if (idx >= 0 && idx < m_orphans.size()) {
            ti->setCheckState(0, m_orphans.at(idx).isBrowserIntegrationStub ? Qt::Unchecked : Qt::Checked);
        }
    }
    m_updatingOrphans = false;
    updateOrphanSelectionSummary();
}

void MainWindow::onClearOrphanSelection()
{
    m_updatingOrphans = true;
    for (int r = 0; r < m_orphansTree->topLevelItemCount(); ++r) {
        m_orphansTree->topLevelItem(r)->setCheckState(0, Qt::Unchecked);
    }
    m_updatingOrphans = false;
    updateOrphanSelectionSummary();
}

QVector<AppDataPath> MainWindow::checkedOrphanPaths() const
{
    QVector<AppDataPath> out;
    for (int r = 0; r < m_orphansTree->topLevelItemCount(); ++r) {
        const QTreeWidgetItem *ti = m_orphansTree->topLevelItem(r);
        if (ti->checkState(0) != Qt::Checked) {
            continue;
        }
        const int idx = ti->data(0, kPathIndexRole).toInt();
        if (idx >= 0 && idx < m_orphans.size()) {
            const OrphanItem &o = m_orphans.at(idx);
            AppDataPath p;
            p.path = o.path;
            p.category = o.category;
            p.confidence = o.isFlatpak ? MatchConfidence::Exact : MatchConfidence::Heuristic;
            p.sizeBytes = o.sizeBytes;
            p.isDirectory = o.isDirectory;
            p.isSymlink = o.isBrokenSymlink;
            p.note = o.reason;
            out.append(p);
        }
    }
    return out;
}

void MainWindow::updateOrphanSelectionSummary()
{
    qint64 totalAll = 0;
    int realOrphanCount = 0;
    int stubCount = 0;
    bool allMeasured = true;
    for (const OrphanItem &o : m_orphans) {
        totalAll += o.sizeBytes;
        if (!o.sizeComputed) {
            allMeasured = false;
        }
        if (o.isBrowserIntegrationStub) {
            ++stubCount;
        } else {
            ++realOrphanCount;
        }
    }

    if (m_orphans.isEmpty()) {
        m_orphanTitleLabel->setText(tr("No orphan leftovers detected"));
        styleDynamicTitlePill(m_orphanTitlePill, m_orphanTitleLabel, m_posColor);
    } else {
        QString title = tr("%1 orphan %2 found (%3)")
                            .arg(m_orphans.size())
                            .arg(m_orphans.size() == 1 ? tr("item") : tr("items"))
                            .arg(allMeasured ? formatSize(totalAll) : tr("measuring…"));
        if (stubCount > 0) {
            title += tr(" · %1 browser stubs").arg(stubCount);
        }
        m_orphanTitleLabel->setText(title);
        styleDynamicTitlePill(m_orphanTitlePill, m_orphanTitleLabel, m_brandAccent);
    }

    m_selectSafeOrphansButton->setEnabled(realOrphanCount > 0);
    if (m_orphanSortSizeButton) {
        m_orphanSortSizeButton->setEnabled(!m_orphans.isEmpty());
    }

    const QVector<AppDataPath> selected = checkedOrphanPaths();
    qint64 selBytes = 0;
    for (const AppDataPath &p : selected) {
        selBytes += p.sizeBytes;
    }

    const bool permanent = m_optDeletePermanent->isChecked();
    m_cleanOrphansButton->setIcon(QIcon::fromTheme(
        permanent ? QStringLiteral("edit-delete") : QStringLiteral("user-trash")));

    if (selected.isEmpty()) {
        styleSummaryPill(m_orphanSelectedLabel, m_mutedColor);
        m_orphanSelectedLabel->setText(tr("0 selected"));
        m_cleanOrphansButton->setText(permanent ? tr("Delete Permanently") : tr("Move to Trash"));
        m_cleanOrphansButton->setEnabled(false);
        return;
    }

    const QString sizeStr = formatSize(selBytes);
    styleSummaryPill(m_orphanSelectedLabel, m_normalColor);
    m_orphanSelectedLabel->setText(tr("%1 selected · %2").arg(selected.size()).arg(sizeStr));
    m_cleanOrphansButton->setText(
        permanent ? tr("Delete Permanently (%1)").arg(sizeStr)
                  : tr("Move to Trash (%1)").arg(sizeStr));
    m_cleanOrphansButton->setEnabled(true);
}

QString MainWindow::selectedOrphanPath() const
{
    const QTreeWidgetItem *ti = m_orphansTree->currentItem();
    if (!ti) {
        return {};
    }
    const int idx = ti->data(0, kPathIndexRole).toInt();
    if (idx < 0 || idx >= m_orphans.size()) {
        return {};
    }
    return m_orphans.at(idx).path;
}

void MainWindow::updateOrphanActionButtons()
{
    const QTreeWidgetItem *ti = m_orphansTree->currentItem();
    const OrphanItem *selectedOrphan = nullptr;
    if (ti) {
        const int idx = ti->data(0, kPathIndexRole).toInt();
        if (idx >= 0 && idx < m_orphans.size()) {
            selectedOrphan = &m_orphans.at(idx);
        }
    }

    const bool hasSelection = (selectedOrphan != nullptr && !selectedOrphan->path.isEmpty());
    const bool isDir = hasSelection && (selectedOrphan->isDirectory || (!selectedOrphan->isBrokenSymlink && QFileInfo(selectedOrphan->path).isDir()));
    const bool textFile = hasSelection && !isDir && !selectedOrphan->isBrokenSymlink && isTextFile(selectedOrphan->path);

    m_orphanOpenButton->setEnabled(hasSelection);
    m_orphanCopyButton->setEnabled(hasSelection);
    m_orphanOpenFileButton->setVisible(textFile);
    m_orphanOpenFileButton->setEnabled(textFile);

    if (isDir) {
        m_orphanOpenButton->setText(tr("Open Folder"));
        m_orphanOpenButton->setToolTip(tr("Open this leftover directory directly in Dolphin"));
    } else {
        m_orphanOpenButton->setText(tr("Show in Folder"));
        m_orphanOpenButton->setToolTip(tr("Reveal this leftover file in Dolphin"));
    }

    if (selectedOrphan) {
        const OrphanItem &o = *selectedOrphan;
        const bool dark = palette().color(QPalette::Window).lightness() < 128;
        const QColor violetCol(dark ? QStringLiteral("#c58af9") : QStringLiteral("#6f42c1"));
        const QColor tealCol(dark ? QStringLiteral("#4fd1c5") : QStringLiteral("#0d7c74"));

        auto setPill = [](QLabel *pill, const QColor &col, const QString &text) {
            if (text.isEmpty()) {
                pill->hide();
                return;
            }
            styleSummaryPill(pill, col);
            pill->setText(text);
            pill->setToolTip(QString());
            pill->show();
        };

        if (m_orphanDetailsPathLabel) {
            m_orphanDetailsPathLabel->setText(displayHomePath(o.path));
            m_orphanDetailsPathLabel->setToolTip(o.path);
        }
        QString desc = o.reason;
        if (!o.note.isEmpty()) {
            desc += QStringLiteral(" · ") + o.note;
        }
        m_orphanNoteLabel->setText(desc);

        QString typeText;
        QColor typeCol = m_brandAccent;
        if (o.isBrokenLauncher) {
            typeText = tr("Broken Launcher");
            typeCol = dark ? QColor(QStringLiteral("#ff7b86")) : m_critColor;
        } else if (o.isBrokenSymlink) {
            typeText = tr("Broken Symlink");
            typeCol = dark ? QColor(QStringLiteral("#ff7b86")) : m_critColor;
        } else if (o.isBrowserIntegrationStub) {
            typeText = tr("Browser Stub");
            typeCol = m_mutedColor;
        } else if (o.isFlatpak) {
            typeText = o.category == EntryCategory::FlatpakOverride ? tr("Flatpak Override") : tr("Flatpak");
            typeCol = o.category == EntryCategory::FlatpakOverride
                ? (dark ? QColor(QStringLiteral("#ff7b86")) : m_critColor)
                : m_brandAccent;
        } else {
            typeText = categoryLabel(o.category);
            switch (o.category) {
            case EntryCategory::Config: typeCol = m_infoColor; break;
            case EntryCategory::Cache: typeCol = m_posColor; break;
            case EntryCategory::State: typeCol = violetCol; break;
            case EntryCategory::Data: typeCol = m_brandAccent; break;
            case EntryCategory::FlatpakOverride: typeCol = dark ? QColor(QStringLiteral("#ff7b86")) : m_critColor; break;
            }
        }
        setPill(m_orphanPillType, typeCol, tr("Type: %1").arg(typeText));

        setPill(m_orphanPillApp,
                violetCol,
                o.appHint.isEmpty() ? QString() : tr("App: %1").arg(o.appHint));

        const QString kindStr = o.isBrokenLauncher
            ? tr("Desktop Entry")
            : (o.isBrokenSymlink
                   ? tr("Symlink")
                   : (o.isDirectory
                          ? ((o.sizeComputed && o.itemCount > 0) ? tr("Folder (%1)").arg(o.itemCount) : tr("Folder"))
                          : tr("File")));
        setPill(m_orphanPillKind, m_infoColor, kindStr);

        setPill(m_orphanPillSize,
                m_posColor,
                tr("Size: %1").arg(o.sizeComputed ? formatSize(o.sizeBytes) : tr("…")));

        if (!o.contentSummary.isEmpty()) {
            QString summary = o.contentSummary;
            if (summary.size() > 54) {
                summary = summary.left(53).trimmed() + QStringLiteral("…");
            }
            setPill(m_orphanPillContents, tealCol, tr("Inside: %1").arg(summary));
        } else {
            m_orphanPillContents->hide();
        }

        if (m_orphanDetailsBody) {
            m_orphanDetailsBody->setVisible(m_orphanDetailsExpanded);
        }
        m_orphanDetailsCard->show();
        return;
    }
    if (m_orphanDetailsBody) {
        m_orphanDetailsBody->hide();
    }
    m_orphanDetailsCard->hide();
}

void MainWindow::onOrphanShowInFolder()
{
    const QString path = selectedOrphanPath();
    if (path.isEmpty()) {
        return;
    }
    const QFileInfo fi(path);
    const QString dolphin = QStandardPaths::findExecutable(QStringLiteral("dolphin"));
    if (fi.isDir()) {
        if (!dolphin.isEmpty()) {
            QProcess::startDetached(dolphin, {path});
        } else {
            QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        }
    } else {
        if (!dolphin.isEmpty()) {
            QProcess::startDetached(dolphin, {QStringLiteral("--select"), path});
        } else {
            QDesktopServices::openUrl(QUrl::fromLocalFile(fi.absolutePath()));
        }
    }
}

void MainWindow::onOrphanOpenFile()
{
    const QString path = selectedOrphanPath();
    if (path.isEmpty() || !isTextFile(path)) {
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void MainWindow::onOrphanCopyPath()
{
    const QString path = selectedOrphanPath();
    if (path.isEmpty()) {
        return;
    }
    QGuiApplication::clipboard()->setText(path);
    showMessage(KMessageWidget::Information, tr("Path copied: %1").arg(displayHomePath(path)), true);
}

void MainWindow::onOrphanContextMenu(const QPoint &pos)
{
    if (!m_orphansTree->itemAt(pos)) {
        return;
    }
    const QString path = selectedOrphanPath();
    const bool isDir = !path.isEmpty() && QFileInfo(path).isDir();
    QMenu menu(this);
    menu.addAction(QIcon::fromTheme(QStringLiteral("folder-open")),
                   isDir ? tr("Open Folder") : tr("Show in Folder"),
                   this,
                   &MainWindow::onOrphanShowInFolder);
    if (!isDir && isTextFile(path)) {
        menu.addAction(m_textEditorIcon,
                       m_textEditorName.isEmpty() ? tr("Open File") : tr("Open in %1").arg(m_textEditorName),
                       this,
                       &MainWindow::onOrphanOpenFile);
    }
    menu.addAction(QIcon::fromTheme(QStringLiteral("edit-copy")), tr("Copy Path"), this, &MainWindow::onOrphanCopyPath);
    menu.exec(m_orphansTree->viewport()->mapToGlobal(pos));
}

void MainWindow::onCleanOrphansClicked()
{
    const QVector<AppDataPath> selected = checkedOrphanPaths();
    if (selected.isEmpty()) {
        return;
    }

    DesktopAppInfo pseudoApp;
    pseudoApp.desktopId = QStringLiteral("orphan-leftovers");
    pseudoApp.name = tr("Orphan Leftovers");

    const bool permanent = m_optDeletePermanent->isChecked();
    const bool createBackup = m_optCreateBackup->isChecked();

    if (!m_skipConfirmDialogs
        && !confirmResetDialog(pseudoApp, selected, permanent, createBackup, false)) {
        return;
    }

    ResetEngine::Options opts;
    opts.moveToTrash = !permanent;
    opts.createBackup = createBackup;
    opts.allowProtectedSystemFiles = m_includeDangerousSystem;

    const ResetReport report = m_resetEngine.execute(pseudoApp, selected, opts);

    const QString stamp = QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
    appendLog(QStringLiteral(""));
    appendLog(tr("[%1] Orphan cleanup requested (%2 items)").arg(stamp).arg(selected.size()));

    if (report.abortedByBackupFailure) {
        appendLog(tr("  ERROR: Backup failed (%1) — cleanup aborted.").arg(report.backupError));
        showMessage(KMessageWidget::Error,
                    tr("Backup failed (%1). Cleanup aborted — no files were deleted.").arg(report.backupError),
                    true);
        return;
    }

    if (report.backupCreated) {
        appendLog(tr("  Backup saved: %1").arg(report.backupPath));
    }

    for (const ResetItemResult &res : report.items) {
        if (res.success) {
            appendLog(tr("  [OK] %1 %2 (%3)")
                          .arg(res.movedToTrash ? tr("Trashed") : tr("Deleted"),
                               displayHomePath(res.path),
                               formatSize(res.freedBytes)));
        } else {
            appendLog(tr("  [FAIL] %1 — %2").arg(displayHomePath(res.path), res.error));
        }
    }

    QString summary = report.failedCount == 0
        ? tr("Orphan cleanup complete: %1 %2 (%3 freed).")
              .arg(report.succeededCount)
              .arg(permanent ? tr("items deleted") : tr("items moved to Trash"))
              .arg(formatSize(report.totalFreedBytes))
        : tr("Orphan cleanup finished: %1 succeeded, %2 failed (%3 freed). See Log.")
              .arg(report.succeededCount)
              .arg(report.failedCount)
              .arg(formatSize(report.totalFreedBytes));

    if (report.backupCreated) {
        summary += tr(" Backup saved to %1.").arg(displayHomePath(report.backupPath));
    }

    showMessage(report.failedCount == 0 ? KMessageWidget::Positive : KMessageWidget::Warning, summary, true);
    appendLog(tr("  Summary: %1").arg(summary));

    const QString keepId = currentApp() ? currentApp()->desktopId : QString();
    rescanAll(keepId, false);
}

