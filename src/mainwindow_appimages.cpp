#include "mainwindow.h"

#include "uihelpers.h"
#include "uisound.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMenu>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QThread>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>

using namespace NexoidUi;

QWidget *MainWindow::buildAppImagesPage()
{
    auto *page = new AppImageDropPage([this](const QString &droppedPath) {
        if (!m_appImageActionBusy) {
            showInstallAppImageDialog(droppedPath);
        }
    });
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(8);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString stripBg = palette().color(QPalette::Base).name();
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");

    // ---- Recessed AppImage status card ----
    auto *statusCard = new QFrame(page);
    statusCard->setObjectName(QStringLiteral("appImageStatusCard"));
    statusCard->setStyleSheet(
        QStringLiteral("QFrame#appImageStatusCard {"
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

    m_appImageTitlePill = new QFrame(statusCard);
    m_appImageTitlePill->setObjectName(QStringLiteral("appImageTitlePill"));
    m_appImageTitlePill->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    auto *titlePillLayout = new QHBoxLayout(m_appImageTitlePill);
    titlePillLayout->setContentsMargins(9, 3, 9, 3);
    titlePillLayout->setSpacing(0);

    m_appImageTitleLabel = new QLabel(tr("AppImage Manager"), m_appImageTitlePill);
    QFont titleFont = m_appImageTitleLabel->font();
    titleFont.setBold(true);
    m_appImageTitleLabel->setFont(titleFont);
    titlePillLayout->addWidget(m_appImageTitleLabel, 0, Qt::AlignVCenter);
    styleDynamicTitlePill(m_appImageTitlePill, m_appImageTitleLabel, m_infoColor);

    topRow->addWidget(m_appImageTitlePill, 0, Qt::AlignVCenter);
    topRow->addStretch(1);
    metaCol->addLayout(topRow);

    m_appImageSubtitleLabel = new QLabel(
        tr("Install AppImages into %1/<app>/ with isolated configs and desktop entries — drop an .AppImage here or click Install.")
            .arg(m_appImageManager.rootDir()),
        statusCard);
    QFont subFont = m_appImageSubtitleLabel->font();
    subFont.setPointSizeF(qMax(8.5, subFont.pointSizeF() - 0.5));
    m_appImageSubtitleLabel->setFont(subFont);
    m_appImageSubtitleLabel->setWordWrap(true);
    m_appImageSubtitleLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    metaCol->addWidget(m_appImageSubtitleLabel);

    cardLayout->addLayout(metaCol, 1);

    m_appImageSummaryLabel = new QLabel(statusCard);
    QFont pillFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    pillFont.setPointSize(9);
    m_appImageSummaryLabel->setFont(pillFont);
    m_appImageSummaryLabel->setAlignment(Qt::AlignCenter);
    m_appImageSummaryLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    cardLayout->addWidget(m_appImageSummaryLabel, 0, Qt::AlignVCenter);

    layout->addWidget(statusCard);

    // ---- Search bar ----
    auto *filterRow = new QHBoxLayout();
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(8);

    m_appImageSearchEdit = new QLineEdit(page);
    m_appImageSearchEdit->setPlaceholderText(tr("Filter installed AppImages by name, version, or folder…"));
    m_appImageSearchEdit->setClearButtonEnabled(true);
    addBreezeSearchIcon(m_appImageSearchEdit);
    connect(m_appImageSearchEdit, &QLineEdit::textChanged, this, &MainWindow::onAppImageFilterChanged);
    filterRow->addWidget(m_appImageSearchEdit, 1);

    layout->addLayout(filterRow);

    // ---- Stacked empty state vs installed AppImages tree ----
    m_appImagesStack = new QStackedWidget(page);

    auto *emptyPage = new QWidget(m_appImagesStack);
    auto *emptyLayout = new QVBoxLayout(emptyPage);
    emptyLayout->setContentsMargins(24, 24, 24, 24);
    emptyLayout->setSpacing(10);
    emptyLayout->addStretch(1);

    auto *emptyIcon = new QLabel(emptyPage);
    emptyIcon->setAlignment(Qt::AlignCenter);
    emptyIcon->setPixmap(QIcon::fromTheme(QStringLiteral("package-x-generic"))
                             .pixmap(QSize(64, 64), devicePixelRatioF()));
    emptyLayout->addWidget(emptyIcon, 0, Qt::AlignHCenter);

    m_appImageEmptyTitle = new QLabel(tr("No AppImages installed yet"), emptyPage);
    QFont emptyTitleFont = m_appImageEmptyTitle->font();
    emptyTitleFont.setPointSizeF(emptyTitleFont.pointSizeF() + 2.0);
    emptyTitleFont.setWeight(QFont::DemiBold);
    m_appImageEmptyTitle->setFont(emptyTitleFont);
    m_appImageEmptyTitle->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(m_appImageEmptyTitle, 0, Qt::AlignHCenter);

    m_appImageEmptySub = new QLabel(
        tr("Install any .AppImage into %1/<app>/ as a desktop app with its own isolated config, cache, state, and data folders.")
            .arg(m_appImageManager.rootDir()),
        emptyPage);
    m_appImageEmptySub->setAlignment(Qt::AlignCenter);
    m_appImageEmptySub->setWordWrap(true);
    m_appImageEmptySub->setTextFormat(Qt::PlainText);
    m_appImageEmptySub->setMaximumWidth(560);
    m_appImageEmptySub->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    applyMutedPalette(m_appImageEmptySub);

    auto *emptyTextRow = new QHBoxLayout();
    emptyTextRow->setContentsMargins(0, 0, 0, 0);
    emptyTextRow->addStretch(1);
    emptyTextRow->addWidget(m_appImageEmptySub, 100);
    emptyTextRow->addStretch(1);
    emptyLayout->addLayout(emptyTextRow);

    m_appImageEmptyInstallButton = new QPushButton(QIcon::fromTheme(QStringLiteral("list-add")),
                                                   tr("Install AppImage…"),
                                                   emptyPage);
    m_appImageEmptyInstallButton->setMinimumHeight(34);
    connect(m_appImageEmptyInstallButton, &QPushButton::clicked, this, &MainWindow::onAppImageInstallClicked);
    emptyLayout->addWidget(m_appImageEmptyInstallButton, 0, Qt::AlignHCenter);
    emptyLayout->addStretch(1);

    m_appImagesStack->addWidget(emptyPage);

    m_appImagesTree = new QTreeWidget(m_appImagesStack);
    m_appImagesTree->setObjectName(QStringLiteral("appImagesTree"));
    m_appImagesTree->setColumnCount(5);
    m_appImagesTree->setHeaderLabels({tr("Application"), tr("Version"), tr("Size"), tr("Storage"), tr("Folder")});
    m_appImagesTree->headerItem()->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
    m_appImagesTree->setRootIsDecorated(false);
    m_appImagesTree->setUniformRowHeights(true);
    m_appImagesTree->setAlternatingRowColors(false);
    m_appImagesTree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_appImagesTree->setAllColumnsShowFocus(true);
    m_appImagesTree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_appImagesTree->header()->setStretchLastSection(true);
    m_appImagesTree->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    m_appImagesTree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_appImagesTree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_appImagesTree->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_appImagesTree->header()->setSectionResizeMode(4, QHeaderView::Stretch);
    m_appImagesTree->setColumnWidth(0, 270);
    m_appImagesTree->header()->setSortIndicatorShown(true);
    m_appImagesTree->header()->setSortIndicator(-1, Qt::AscendingOrder);
    m_appImagesTree->setSortingEnabled(true);
    m_appImagesTree->setAccessibleName(tr("Nexoid-installed AppImages"));
    {
        const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);
        const QString fgCol = palette().color(QPalette::WindowText).name();
        m_appImagesTree->setStyleSheet(buildIntegratedTableStyle(
            QStringLiteral("QTreeWidget#appImagesTree"), stripBg, borderCol, accent, fgCol, mutedCol, dark));
    }
    connect(m_appImagesTree, &QTreeWidget::currentItemChanged, this, &MainWindow::onAppImageSelectionChanged);
    connect(m_appImagesTree, &QTreeWidget::customContextMenuRequested, this, &MainWindow::onAppImageContextMenu);
    m_appImagesStack->addWidget(m_appImagesTree);

    layout->addWidget(m_appImagesStack, 1);

    // ---- Collapsible AppImage Details card ----
    m_appImageDetailsCard = new QFrame(page);
    m_appImageDetailsCard->setObjectName(QStringLiteral("appImageDetailsCard"));
    m_appImageDetailsCard->setStyleSheet(
        QStringLiteral("QFrame#appImageDetailsCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(cardBg, borderCol));

    auto *detailsOuter = new QVBoxLayout(m_appImageDetailsCard);
    detailsOuter->setContentsMargins(10, 4, 10, 4);
    detailsOuter->setSpacing(6);

    auto *headerBtn = new CollapsibleHeaderButton(
        m_normalColor,
        palette().color(QPalette::Active, QPalette::Highlight),
        m_mutedColor,
        m_appImageDetailsCard);
    m_appImageDetailsToggleButton = headerBtn;
    m_appImageDetailsToggleIconLabel = headerBtn->iconLabel();
    m_appImageDetailsToggleTextLabel = headerBtn->titleLabel();
    m_appImageDetailsSummaryLabel = headerBtn->summaryLabel();
    setCollapsibleHeaderArrow(m_appImageDetailsToggleIconLabel, false);
    m_appImageDetailsToggleTextLabel->setText(tr("View details"));
    detailsOuter->addWidget(headerBtn);

    m_appImageDetailsBody = new QWidget(m_appImageDetailsCard);
    m_appImageDetailsBody->setObjectName(QStringLiteral("appImageDetailsBody"));
    m_appImageDetailsBody->setStyleSheet(QStringLiteral("QWidget#appImageDetailsBody { background: transparent; }"));
    auto *detailsLayout = new QVBoxLayout(m_appImageDetailsBody);
    detailsLayout->setContentsMargins(2, 0, 2, 4);
    detailsLayout->setSpacing(6);

    auto *divider = new QFrame(m_appImageDetailsBody);
    divider->setFrameShape(QFrame::NoFrame);
    divider->setFixedHeight(1);
    divider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    detailsLayout->addWidget(divider);

    m_appImageDetailsDescLabel = new QLabel(m_appImageDetailsBody);
    m_appImageDetailsDescLabel->setWordWrap(true);
    m_appImageDetailsDescLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_appImageDetailsDescLabel->setFont(subFont);
    m_appImageDetailsDescLabel->setStyleSheet(
        QStringLiteral("color: %1; font-weight: normal; background: transparent;").arg(m_normalColor.name()));
    detailsLayout->addWidget(m_appImageDetailsDescLabel);

    auto makePill = [&]() -> QLabel * {
        auto *lbl = new QLabel(m_appImageDetailsBody);
        lbl->setFont(pillFont);
        lbl->setAlignment(Qt::AlignCenter);
        lbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        lbl->hide();
        return lbl;
    };

    auto *pillsRow = new FlowLayout(nullptr, 0, 6, 6);
    m_appImagePillSlug = makePill();
    m_appImagePillVersion = makePill();
    m_appImagePillStorage = makePill();
    m_appImagePillDataSize = makePill();
    m_appImagePillSha = makePill();
    m_appImagePillUpdated = makePill();
    m_appImagePillDesktop = makePill();
    pillsRow->addWidget(m_appImagePillSlug);
    pillsRow->addWidget(m_appImagePillVersion);
    pillsRow->addWidget(m_appImagePillStorage);
    pillsRow->addWidget(m_appImagePillDataSize);
    pillsRow->addWidget(m_appImagePillSha);
    pillsRow->addWidget(m_appImagePillUpdated);
    pillsRow->addWidget(m_appImagePillDesktop);
    detailsLayout->addLayout(pillsRow);

    m_appImageDetailsBody->hide();
    detailsOuter->addWidget(m_appImageDetailsBody);

    connect(m_appImageDetailsToggleButton, &QAbstractButton::toggled, this, [this](bool expanded) {
        m_appImageDetailsExpanded = expanded;
        setCollapsibleHeaderArrow(m_appImageDetailsToggleIconLabel, expanded);
        if (m_appImageDetailsToggleTextLabel) {
            m_appImageDetailsToggleTextLabel->setText(expanded ? tr("Hide details") : tr("View details"));
        }
        if (m_appImageDetailsBody) {
            m_appImageDetailsBody->setVisible(expanded);
        }
    });

    m_appImageDetailsCard->hide();
    layout->addWidget(m_appImageDetailsCard);

    // ---- Action bar ----
    auto *actionRow = new QHBoxLayout();
    actionRow->setContentsMargins(0, 0, 0, 0);
    actionRow->setSpacing(6);

    m_appImageLaunchButton = new QPushButton(QIcon::fromTheme(QStringLiteral("media-playback-start"),
                                                              QIcon::fromTheme(QStringLiteral("application-x-executable"))),
                                             tr("Launch App"),
                                             page);
    m_appImageLaunchButton->setMinimumHeight(30);
    m_appImageLaunchButton->setEnabled(false);
    m_appImageLaunchButton->setToolTip(tr("Launch the selected AppImage using its Nexoid launcher wrapper"));
    connect(m_appImageLaunchButton, &QPushButton::clicked, this, &MainWindow::onAppImageLaunchClicked);
    actionRow->addWidget(m_appImageLaunchButton);

    m_appImageOpenFolderButton = new QPushButton(QIcon::fromTheme(QStringLiteral("folder-open")),
                                                 tr("Open Folder"),
                                                 page);
    m_appImageOpenFolderButton->setMinimumHeight(30);
    m_appImageOpenFolderButton->setEnabled(false);
    m_appImageOpenFolderButton->setToolTip(tr("Open the dedicated /nexoidappimg/<app>/ folder in Dolphin"));
    connect(m_appImageOpenFolderButton, &QPushButton::clicked, this, &MainWindow::onAppImageOpenFolderClicked);
    actionRow->addWidget(m_appImageOpenFolderButton);

    m_appImageInspectButton = new QPushButton(QIcon::fromTheme(QStringLiteral("document-open")),
                                              tr("Inspect Configs"),
                                              page);
    m_appImageInspectButton->setMinimumHeight(30);
    m_appImageInspectButton->setEnabled(false);
    m_appImageInspectButton->setToolTip(
        tr("Open this AppImage in Installed Apps to inspect or reset its configs, cache, and data"));
    connect(m_appImageInspectButton, &QPushButton::clicked, this, &MainWindow::onAppImageInspectInOverviewClicked);
    actionRow->addWidget(m_appImageInspectButton);

    m_appImageCopyPathButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-copy")),
                                               tr("Copy Path"),
                                               page);
    m_appImageCopyPathButton->setMinimumHeight(30);
    m_appImageCopyPathButton->setEnabled(false);
    m_appImageCopyPathButton->setToolTip(tr("Copy the AppImage folder path to the clipboard"));
    connect(m_appImageCopyPathButton, &QPushButton::clicked, this, &MainWindow::onAppImageCopyPathClicked);
    actionRow->addWidget(m_appImageCopyPathButton);

    actionRow->addStretch(1);

    m_appImageInstallButton = new QPushButton(QIcon::fromTheme(QStringLiteral("list-add")),
                                              tr("Install AppImage…"),
                                              page);
    m_appImageInstallButton->setMinimumHeight(30);
    m_appImageInstallButton->setToolTip(
        tr("Select an .AppImage file to install into /nexoidappimg/<app>/ and create its desktop entry"));
    connect(m_appImageInstallButton, &QPushButton::clicked, this, &MainWindow::onAppImageInstallClicked);
    actionRow->addWidget(m_appImageInstallButton);

    m_appImageUpdateButton = new QPushButton(QIcon::fromTheme(QStringLiteral("view-refresh")),
                                             tr("Update AppImage…"),
                                             page);
    m_appImageUpdateButton->setMinimumHeight(30);
    m_appImageUpdateButton->setEnabled(false);
    m_appImageUpdateButton->setToolTip(
        tr("Choose a newer .AppImage file to replace the executable and update its desktop entry while preserving configs and data"));
    connect(m_appImageUpdateButton, &QPushButton::clicked, this, &MainWindow::onAppImageUpdateClicked);
    actionRow->addWidget(m_appImageUpdateButton);

    m_appImageUninstallButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")),
                                                tr("Uninstall AppImage"),
                                                page);
    m_appImageUninstallButton->setObjectName(QStringLiteral("appImageUninstallButton"));
    m_appImageUninstallButton->setMinimumHeight(30);
    m_appImageUninstallButton->setEnabled(false);
    const QColor redCol = m_critColor;
    const QString redText = dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d");
    m_appImageUninstallButton->setStyleSheet(
        QStringLiteral(
            "QPushButton#appImageUninstallButton {"
            "  background-color: rgba(%1, %2, %3, 45);"
            "  color: %4;"
            "  border: 1px solid rgba(%1, %2, %3, 185);"
            "  border-radius: 4px;"
            "  padding: 4px 12px;"
            "  font-weight: 600;"
            "}"
            "QPushButton#appImageUninstallButton:hover {"
            "  background-color: rgba(%1, %2, %3, 195);"
            "  border: 1px solid %5;"
            "  color: #ffffff;"
            "}"
            "QPushButton#appImageUninstallButton:pressed {"
            "  background-color: %5;"
            "  color: #ffffff;"
            "}"
            "QPushButton#appImageUninstallButton:disabled {"
            "  background-color: transparent;"
            "  color: rgba(154, 164, 174, 115);"
            "  border: 1px solid rgba(154, 164, 174, 65);"
            "}")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue())
            .arg(redText, redCol.name()));
    m_appImageUninstallButton->setToolTip(
        tr("Remove this AppImage, its desktop entry, and optionally its isolated config/data folders"));
    connect(m_appImageUninstallButton, &QPushButton::clicked, this, &MainWindow::onAppImageUninstallClicked);
    actionRow->addWidget(m_appImageUninstallButton);

    layout->addLayout(actionRow);

    updateAppImageSummary();
    updateAppImageActionButtons();
    return page;
}

QIcon MainWindow::resolveInstalledAppImageIcon(const InstalledAppImage &rec) const
{
    if (!rec.iconPath.isEmpty() && QFileInfo::exists(rec.iconPath)) {
        QIcon icon(rec.iconPath);
        if (!icon.isNull()) {
            return icon;
        }
    }
    return QIcon::fromTheme(QStringLiteral("application-x-executable"));
}

const InstalledAppImage *MainWindow::currentInstalledAppImage() const
{
    if (!m_appImagesTree) {
        return nullptr;
    }
    const QTreeWidgetItem *ti = m_appImagesTree->currentItem();
    if (!ti) {
        return nullptr;
    }
    const QString slug = ti->data(0, kAppImageSlugRole).toString();
    if (slug.isEmpty()) {
        return nullptr;
    }
    for (const InstalledAppImage &rec : m_installedAppImages) {
        if (rec.slug == slug) {
            return &rec;
        }
    }
    return nullptr;
}

void MainWindow::populateAppImagesTab(const QString &preserveSlug)
{
    if (!m_appImagesTree || !m_appImagesStack) {
        return;
    }

    const QString keepSlug = !preserveSlug.isEmpty()
        ? preserveSlug
        : (currentInstalledAppImage() ? currentInstalledAppImage()->slug : QString());
    const QString query = m_appImageSearchEdit ? m_appImageSearchEdit->text().trimmed() : QString();

    const int prevSortCol = m_appImagesTree->header()->sortIndicatorSection();
    const Qt::SortOrder prevSortOrd = m_appImagesTree->header()->sortIndicatorOrder();
    m_appImagesTree->setUpdatesEnabled(false);
    m_appImagesTree->blockSignals(true);
    m_appImagesTree->setSortingEnabled(false);
    m_appImagesTree->clear();

    QTreeWidgetItem *restoreItem = nullptr;
    for (const InstalledAppImage &rec : m_installedAppImages) {
        if (!query.isEmpty()) {
            const bool match = rec.name.contains(query, Qt::CaseInsensitive)
                || rec.slug.contains(query, Qt::CaseInsensitive)
                || rec.version.contains(query, Qt::CaseInsensitive)
                || rec.comment.contains(query, Qt::CaseInsensitive)
                || rec.commentEs.contains(query, Qt::CaseInsensitive)
                || rec.rootDir.contains(query, Qt::CaseInsensitive)
                || rec.originalFileName.contains(query, Qt::CaseInsensitive);
            if (!match) {
                continue;
            }
        }

        auto *ti = new SizeTreeWidgetItem(m_appImagesTree);
        ti->setIcon(0, resolveInstalledAppImageIcon(rec));
        ti->setText(0, rec.name);
        ti->setData(0, kAppImageSlugRole, rec.slug);
        QFont nameFont = ti->font(0);
        nameFont.setWeight(QFont::DemiBold);
        ti->setFont(0, nameFont);

        QString tip = rec.appImagePath;
        const QString locComment = AppImageManager::localizedComment(rec, m_language);
        if (!locComment.isEmpty()) {
            tip += QLatin1Char('\n') + locComment;
        }
        if (!rec.originalFileName.isEmpty()) {
            tip += QLatin1Char('\n') + tr("Original file: %1").arg(rec.originalFileName);
        }
        ti->setToolTip(0, tip);

        ti->setText(1, rec.version.isEmpty() ? QStringLiteral("—") : rec.version);
        ti->setForeground(1, QBrush(rec.version.isEmpty() ? m_mutedColor : m_normalColor));

        ti->setText(2, formatSize(rec.appImageSizeBytes));
        ti->setData(2, kSizeBytesRole, rec.appImageSizeBytes);
        ti->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);

        const QString storageText = rec.isolateData ? tr("Isolated") : tr("Standard Home");
        ti->setText(3, storageText);
        ti->setForeground(3, QBrush(rec.isolateData ? m_posColor : m_mutedColor));
        QFont stFont = ti->font(3);
        stFont.setBold(rec.isolateData);
        ti->setFont(3, stFont);
        ti->setToolTip(3,
                       rec.isolateData
                           ? tr("Configs, data, cache, and state stored inside %1/{config,data,cache,state}").arg(rec.rootDir)
                           : tr("Uses standard home directory paths (~/.config, ~/.local/share, ~/.cache)"));

        ti->setText(4, rec.rootDir);
        ti->setToolTip(4, rec.rootDir);
        ti->setForeground(4, QBrush(m_mutedColor));

        if (!keepSlug.isEmpty() && rec.slug == keepSlug) {
            restoreItem = ti;
        }
    }

    m_appImagesTree->setSortingEnabled(true);
    if (prevSortCol >= 0) {
        m_appImagesTree->sortItems(prevSortCol, prevSortOrd);
    } else {
        m_appImagesTree->header()->setSortIndicator(-1, Qt::AscendingOrder);
    }

    if (!restoreItem && m_appImagesTree->topLevelItemCount() > 0) {
        restoreItem = m_appImagesTree->topLevelItem(0);
    }
    if (restoreItem) {
        m_appImagesTree->setCurrentItem(restoreItem);
    }
    m_appImagesTree->blockSignals(false);
    m_appImagesTree->setUpdatesEnabled(true);

    if (m_installedAppImages.isEmpty()) {
        m_appImagesStack->setCurrentIndex(kPathsEmptyPage);
    } else {
        m_appImagesStack->setCurrentIndex(kPathsTreePage);
    }

    updateAppImageSummary();
    updateAppImageActionButtons();
}

void MainWindow::backfillMissingAppImageTranslations()
{
    if (m_appImageBackfillRunning || !m_autoTranslateAppImages
        || QGuiApplication::platformName() == QLatin1String("offscreen")) {
        return;
    }

    struct PendingTrans {
        QString slug;
        QString commentEn;
        QString commentEs;
    };
    QVector<PendingTrans> pending;
    for (const InstalledAppImage &rec : m_installedAppImages) {
        const QString en = rec.comment.trimmed();
        const QString es = rec.commentEs.trimmed();
        if (en.isEmpty() && es.isEmpty()) {
            continue;
        }
        const bool missingOne = en.isEmpty() || es.isEmpty();
        const bool sameUnchecked = !rec.commentBilingualChecked && (en.compare(es, Qt::CaseInsensitive) == 0);
        if (missingOne || sameUnchecked) {
            pending.append({rec.slug, en, es});
        }
    }
    if (pending.isEmpty()) {
        return;
    }

    m_appImageBackfillRunning = true;
    const QString appImgRoot = m_appImageManager.rootDir();
    QPointer<MainWindow> guard(this);
    QThread *worker = QThread::create([guard, appImgRoot, pending = std::move(pending)]() mutable {
        AppImageManager localMgr(appImgRoot);
        QVector<PendingTrans> updatedList;
        for (PendingTrans &item : pending) {
            if (!guard) {
                return;
            }
            QString en = item.commentEn;
            QString es = item.commentEs;
            AppImageManager::populateBilingualComments(en, es, QString(), true);
            if (localMgr.updateBilingualComments(item.slug, en, es)) {
                item.commentEn = en;
                item.commentEs = es;
                updatedList.append(item);
            }
        }
        if (!guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard,
            [guard, updatedList = std::move(updatedList)]() {
                if (!guard) {
                    return;
                }
                guard->m_appImageBackfillRunning = false;
                if (updatedList.isEmpty()) {
                    return;
                }
                for (const PendingTrans &u : updatedList) {
                    for (InstalledAppImage &rec : guard->m_installedAppImages) {
                        if (rec.slug == u.slug) {
                            rec.comment = u.commentEn;
                            rec.commentEs = u.commentEs;
                            rec.commentBilingualChecked = true;
                        }
                    }
                    for (DesktopAppInfo &app : guard->m_apps) {
                        if (app.origin == AppOrigin::AppImage && app.appImageSlug == u.slug) {
                            app.comment = u.commentEn;
                            app.commentEs = u.commentEs;
                        }
                    }
                }
                guard->populateAppImagesTab();
                guard->populateSelectedApp();
            },
            Qt::QueuedConnection);
    });
    trackWorkerThread(worker);
    worker->start();
}

void MainWindow::updateAppImageSummary()
{
    if (!m_appImageTitleLabel || !m_appImageTitlePill || !m_appImageSummaryLabel) {
        return;
    }

    const int total = m_installedAppImages.size();
    const bool ready = m_appImageManager.rootDirReady();
    if (total > 0) {
        m_appImageTitleLabel->setText(
            total == 1
                ? tr("AppImage Manager · 1 installed in %1").arg(m_appImageManager.rootDir())
                : tr("AppImage Manager · %1 installed in %2").arg(total).arg(m_appImageManager.rootDir()));
        styleDynamicTitlePill(m_appImageTitlePill, m_appImageTitleLabel, m_posColor);
    } else if (!ready) {
        m_appImageTitleLabel->setText(
            tr("AppImage Manager · %1 not initialized yet").arg(m_appImageManager.rootDir()));
        styleDynamicTitlePill(m_appImageTitlePill, m_appImageTitleLabel, m_brandAccent);
    } else {
        m_appImageTitleLabel->setText(
            tr("AppImage Manager · %1 ready").arg(m_appImageManager.rootDir()));
        styleDynamicTitlePill(m_appImageTitlePill, m_appImageTitleLabel, m_infoColor);
    }

    qint64 binBytes = 0;
    qint64 dataBytes = 0;
    bool allDataComputed = true;
    for (const InstalledAppImage &rec : m_installedAppImages) {
        binBytes += rec.appImageSizeBytes;
        if (rec.dataSizeComputed) {
            dataBytes += rec.dataSizeBytes;
        } else {
            allDataComputed = false;
        }
    }

    const QColor pillCol = total > 0 ? m_infoColor : m_mutedColor;
    m_appImageSummaryLabel->setStyleSheet(
        QStringLiteral("background-color: rgba(%1, %2, %3, 38);"
                       " color: %4;"
                       " border: 1px solid rgba(%1, %2, %3, 145);"
                       " padding: 2px 8px;"
                       " border-radius: 5px;")
            .arg(pillCol.red())
            .arg(pillCol.green())
            .arg(pillCol.blue())
            .arg(pillCol.name()));

    if (total == 0) {
        m_appImageSummaryLabel->setText(tr("0 apps · 0 B"));
    } else if (allDataComputed && dataBytes > 0) {
        m_appImageSummaryLabel->setText(
            tr("%1 %2 · %3 (+ %4 data)")
                .arg(total)
                .arg(total == 1 ? tr("app") : tr("apps"))
                .arg(formatSize(binBytes), formatSize(dataBytes)));
    } else {
        m_appImageSummaryLabel->setText(
            tr("%1 %2 · %3")
                .arg(total)
                .arg(total == 1 ? tr("app") : tr("apps"))
                .arg(formatSize(binBytes)));
    }
}

void MainWindow::updateAppImageActionButtons()
{
    const InstalledAppImage *rec = currentInstalledAppImage();
    const bool hasSel = rec != nullptr;
    const bool busy = m_appImageActionBusy || m_uninstallBusy;

    if (m_appImageLaunchButton) {
        m_appImageLaunchButton->setEnabled(hasSel && rec->binaryExists && !busy);
    }
    if (m_appImageOpenFolderButton) {
        m_appImageOpenFolderButton->setEnabled(hasSel && QFileInfo::exists(rec->rootDir));
    }
    if (m_appImageInspectButton) {
        m_appImageInspectButton->setEnabled(hasSel);
    }
    if (m_appImageCopyPathButton) {
        m_appImageCopyPathButton->setEnabled(hasSel);
    }
    if (m_appImageInstallButton) {
        m_appImageInstallButton->setEnabled(!busy);
    }
    if (m_appImageEmptyInstallButton) {
        m_appImageEmptyInstallButton->setEnabled(!busy);
    }
    if (m_appImageUpdateButton) {
        m_appImageUpdateButton->setEnabled(hasSel && !busy);
    }
    if (m_appImageUninstallButton) {
        m_appImageUninstallButton->setEnabled(hasSel && !busy);
    }

    if (!m_appImageDetailsCard || !m_appImageDetailsBody) {
        return;
    }
    if (!hasSel) {
        m_appImageDetailsBody->hide();
        m_appImageDetailsCard->hide();
        return;
    }

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QColor violetCol(dark ? QStringLiteral("#c58af9") : QStringLiteral("#6f42c1"));
    const QColor tealCol(dark ? QStringLiteral("#4fd1c5") : QStringLiteral("#0d7c74"));

    auto setPill = [](QLabel *pill, const QColor &col, const QString &text) {
        if (!pill || text.isEmpty()) {
            if (pill) {
                pill->hide();
            }
            return;
        }
        styleSummaryPill(pill, col);
        pill->setText(text);
        pill->setToolTip(QString());
        pill->show();
    };

    if (m_appImageDetailsSummaryLabel) {
        m_appImageDetailsSummaryLabel->setText(rec->appImagePath);
        m_appImageDetailsSummaryLabel->setToolTip(rec->appImagePath);
    }

    const QString locDesc = AppImageManager::localizedComment(*rec, m_language);
    QString desc = !locDesc.isEmpty() ? locDesc : rec->originalFileName;
    if (!rec->originalFileName.isEmpty() && desc != rec->originalFileName) {
        desc += QStringLiteral(" · ") + tr("Source file: %1").arg(rec->originalFileName);
    }
    m_appImageDetailsDescLabel->setText(desc.isEmpty() ? rec->rootDir : desc);

    setPill(m_appImagePillSlug, m_infoColor, tr("Folder: %1").arg(rec->slug));
    setPill(m_appImagePillVersion,
            m_brandAccent,
            rec->version.isEmpty() ? QString() : tr("Version: %1").arg(rec->version));
    setPill(m_appImagePillStorage,
            rec->isolateData ? m_posColor : m_mutedColor,
            rec->isolateData ? tr("Isolated: config/data/cache/state") : tr("Storage: Standard Home"));
    setPill(m_appImagePillDataSize,
            tealCol,
            rec->isolateData
                ? tr("Isolated data: %1").arg(rec->dataSizeComputed ? formatSize(rec->dataSizeBytes) : tr("…"))
                : QString());
    setPill(m_appImagePillSha,
            violetCol,
            rec->sha256.isEmpty() ? QString() : tr("SHA-256: %1…").arg(rec->sha256.left(12)));

    const QString tsIso = !rec->updatedAtIso.isEmpty() ? rec->updatedAtIso : rec->installedAtIso;
    const QString formattedDate = XbpsInstallHistory::formatDisplayDate(tsIso);
    setPill(m_appImagePillUpdated,
            m_mutedColor,
            formattedDate.isEmpty() ? QString() : tr("Updated: %1").arg(formattedDate));
    setPill(m_appImagePillDesktop,
            rec->desktopEntryExists ? m_posColor : m_critColor,
            rec->desktopEntryExists ? tr("Desktop entry: Active") : tr("Desktop entry: Missing"));

    m_appImageDetailsBody->setVisible(m_appImageDetailsExpanded);
    m_appImageDetailsCard->show();
}

void MainWindow::onAppImageFilterChanged()
{
    populateAppImagesTab();
}

void MainWindow::onAppImageSelectionChanged()
{
    updateAppImageActionButtons();
}

void MainWindow::onAppImageInstallClicked()
{
    if (m_appImageActionBusy) {
        return;
    }
    showInstallAppImageDialog();
}

void MainWindow::onAppImageUpdateClicked()
{
    if (m_appImageActionBusy) {
        return;
    }
    const InstalledAppImage *rec = currentInstalledAppImage();
    if (!rec) {
        return;
    }
    showUpdateAppImageDialog(rec->slug);
}

void MainWindow::onUpdateCurrentAppImageClicked()
{
    if (m_appImageActionBusy) {
        return;
    }
    const DesktopAppInfo *app = currentApp();
    if (!app || app->origin != AppOrigin::AppImage || app->appImageSlug.isEmpty()) {
        return;
    }
    m_processMonitor.refresh();
    if (m_processMonitor.statusForApp(*app).running) {
        const QString appId = app->desktopId;
        const QString appName = app->name;
        rebuildAppList(appId);
        showMessage(KMessageWidget::Warning,
                    tr("%1 is currently running. Close it first before updating its AppImage.").arg(appName),
                    true);
        return;
    }
    showUpdateAppImageDialog(app->appImageSlug);
}

void MainWindow::onAppImageLaunchClicked()
{
    const InstalledAppImage *rec = currentInstalledAppImage();
    if (!rec) {
        return;
    }
    QString err;
    if (AppImageManager::launchInstalled(*rec, QDir::homePath(), &err)) {
        appendStructuredLog(LogLevel::Success,
                            QStringLiteral("APPIMAGE"),
                            tr("Launched %1 (%2).").arg(rec->name, rec->launcherScriptPath));
        showMessage(KMessageWidget::Information, tr("Launched %1.").arg(rec->name), true);
    } else {
        appendStructuredLog(LogLevel::Error,
                            QStringLiteral("APPIMAGE"),
                            tr("Failed to launch %1: %2").arg(rec->name, err));
        showMessage(KMessageWidget::Error, tr("Failed to launch %1: %2").arg(rec->name, err), true);
    }
}

void MainWindow::onAppImageOpenFolderClicked()
{
    const InstalledAppImage *rec = currentInstalledAppImage();
    if (!rec || !QFileInfo::exists(rec->rootDir)) {
        return;
    }
    const QString dolphin = QStandardPaths::findExecutable(QStringLiteral("dolphin"));
    if (!dolphin.isEmpty()) {
        QProcess::startDetached(dolphin, {rec->rootDir});
    } else {
        QDesktopServices::openUrl(QUrl::fromLocalFile(rec->rootDir));
    }
}

void MainWindow::onAppImageInspectInOverviewClicked()
{
    const InstalledAppImage *rec = currentInstalledAppImage();
    if (!rec) {
        return;
    }
    const QString targetDesktopId = rec->desktopId;
    if (m_searchEdit && !m_searchEdit->text().isEmpty()) {
        m_searchEdit->clear();
    }
    if (m_originFilter && m_originFilter->currentIndex() != 0) {
        m_originFilter->setCurrentIndex(0);
    }
    rebuildAppList(targetDesktopId);
    navigateTo(kTabApplications, kSubAppsInstalled);
}

void MainWindow::onAppImageCopyPathClicked()
{
    const InstalledAppImage *rec = currentInstalledAppImage();
    if (!rec) {
        return;
    }
    QApplication::clipboard()->setText(rec->rootDir);
    showMessage(KMessageWidget::Information, tr("Copied to clipboard: %1").arg(rec->rootDir), true);
}

void MainWindow::onAppImageContextMenu(const QPoint &pos)
{
    const InstalledAppImage *rec = currentInstalledAppImage();
    if (!rec) {
        return;
    }
    QMenu menu(this);
    QAction *launchAct = menu.addAction(
        QIcon::fromTheme(QStringLiteral("media-playback-start"), QIcon::fromTheme(QStringLiteral("application-x-executable"))),
        tr("Launch App"));
    launchAct->setEnabled(rec->binaryExists && !m_appImageActionBusy);
    QAction *updateAct = menu.addAction(QIcon::fromTheme(QStringLiteral("view-refresh")), tr("Update AppImage…"));
    updateAct->setEnabled(!m_appImageActionBusy);
    menu.addSeparator();
    QAction *folderAct = menu.addAction(QIcon::fromTheme(QStringLiteral("folder-open")), tr("Open Folder"));
    QAction *inspectAct = menu.addAction(QIcon::fromTheme(QStringLiteral("document-open")), tr("Inspect in Installed Apps"));
    QAction *copyAct = menu.addAction(QIcon::fromTheme(QStringLiteral("edit-copy")), tr("Copy Folder Path"));
    menu.addSeparator();
    QAction *uninstallAct = menu.addAction(QIcon::fromTheme(QStringLiteral("edit-delete")), tr("Uninstall AppImage"));
    uninstallAct->setEnabled(!m_appImageActionBusy && !m_uninstallBusy);

    QAction *chosen = menu.exec(m_appImagesTree->viewport()->mapToGlobal(pos));
    if (chosen == launchAct) {
        onAppImageLaunchClicked();
    } else if (chosen == updateAct) {
        onAppImageUpdateClicked();
    } else if (chosen == folderAct) {
        onAppImageOpenFolderClicked();
    } else if (chosen == inspectAct) {
        onAppImageInspectInOverviewClicked();
    } else if (chosen == copyAct) {
        onAppImageCopyPathClicked();
    } else if (chosen == uninstallAct) {
        onAppImageUninstallClicked();
    }
}

void MainWindow::onAppImageUninstallClicked()
{
    if (m_uninstallBusy || m_appImageActionBusy) {
        return;
    }
    const InstalledAppImage *rec = currentInstalledAppImage();
    if (!rec) {
        return;
    }

    // Find matching DesktopAppInfo (preferred so all resolved paths are included), or synthesize one.
    DesktopAppInfo appCopy;
    bool foundInApps = false;
    for (const DesktopAppInfo &a : m_apps) {
        if (a.origin == AppOrigin::AppImage && a.appImageSlug == rec->slug) {
            appCopy = a;
            foundInApps = true;
            break;
        }
    }
    if (!foundInApps) {
        appCopy.desktopId = rec->desktopId;
        appCopy.name = rec->name;
        appCopy.comment = rec->comment;
        appCopy.iconName = rec->iconPath;
        appCopy.desktopFilePath = rec->desktopFilePath;
        appCopy.origin = AppOrigin::AppImage;
        appCopy.appImageSlug = rec->slug;
        appCopy.appImageRootDir = rec->rootDir;
        appCopy.appImagePath = rec->appImagePath;
        appCopy.appImageVersion = rec->version;
        appCopy.appImageIsolateData = rec->isolateData;
        appCopy.resolvedBinaryPath = rec->appImagePath;
        appCopy.binaryName = QFileInfo(rec->appImagePath).fileName();
        AppPathResolver resolver(QDir::homePath(), m_appImageManager.rootDir());
        resolver.resolve(appCopy, m_includeDangerousSystem);
    }

    const UninstallEngine::UninstallPlan plan = m_uninstallEngine.buildPlan(appCopy, false, m_includeDangerousSystem);
    if (!plan.allowed) {
        showMessage(KMessageWidget::Warning, plan.blockReason, true);
        return;
    }

    m_processMonitor.refresh();
    const auto runStatus = m_processMonitor.statusForApp(appCopy);

    bool removeUserTraces = true;
    if (!m_skipConfirmDialogs
        && !confirmUninstallDialog(appCopy, plan, runStatus.running, &removeUserTraces)) {
        return;
    }

    QString sudoPassword;
    if (plan.requiresSudo) {
        if (!promptSudoPassword(appCopy.name, &sudoPassword)) {
            showMessage(KMessageWidget::Information, tr("Uninstall cancelled."), true);
            return;
        }
    }

    if (runStatus.running) {
        QString closeErr;
        ProcessMonitor::closeApplication(appCopy, runStatus.pids, &closeErr);
    }

    m_uninstallBusy = true;
    m_rescanButton->setEnabled(false);
    updateAppImageActionButtons();
    const bool createBackup = m_optCreateBackup->isChecked();

    showMessage(KMessageWidget::Information, tr("Uninstalling AppImage %1…").arg(appCopy.name), false);
    appendStructuredLog(LogLevel::Info,
                        QStringLiteral("APPIMAGE"),
                        tr("Uninstalling AppImage %1 (%2)…").arg(appCopy.name, appCopy.appImageRootDir));

    QPointer<MainWindow> guard(this);
    const QString homeDir = QDir::homePath();
    const QString appImgRoot = m_appImageManager.rootDir();
    QThread *worker = QThread::create([guard, homeDir, appImgRoot, appCopy, plan, removeUserTraces, createBackup, sudoPassword = std::move(sudoPassword)]() mutable {
        UninstallEngine localEngine(homeDir, appImgRoot);
        const UninstallEngine::UninstallResult res =
            localEngine.execute(appCopy, plan, removeUserTraces, createBackup, sudoPassword, false);
        sudoPassword.fill(QChar::Null);
        if (!guard) {
            return;
        }

        QMetaObject::invokeMethod(
            guard,
            [guard, appCopy, res]() {
                if (!guard) {
                    return;
                }
                guard->m_uninstallBusy = false;
                guard->m_rescanButton->setEnabled(true);
                for (const QString &line : res.logLines) {
                    guard->appendStructuredLog(LogLevel::Detail, QStringLiteral("APPIMAGE"), line);
                }
                if (res.success) {
                    guard->appendStructuredLog(LogLevel::Success, QStringLiteral("APPIMAGE"), res.summary);
                    guard->showMessage(KMessageWidget::Positive, res.summary + QLatin1Char('.'), true);
                    if (!guard->isActiveWindow()) {
                        guard->notify(MainWindow::tr("Nexoid — Uninstalled %1").arg(appCopy.name), res.summary);
                    }
                } else {
                    guard->appendStructuredLog(LogLevel::Error, QStringLiteral("APPIMAGE"), res.error);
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
}

void MainWindow::showInstallAppImageDialog(const QString &initialFilePath)
{
    if (m_activeTopDialog) {
        m_activeTopDialog->close();
    }

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QColor activeAccent = palette().color(QPalette::Active, QPalette::Highlight);
    const QFont fixedFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);

    QDialog dialog(this);
    m_activeTopDialog = &dialog;
    configureFixedDialogChrome(dialog);
    dialog.setWindowTitle(tr("Install AppImage"));
    dialog.setWindowIcon(windowIcon());

    int dlgW = 680;
    int dlgH = 620;
    if (const QScreen *scr = screen()) {
        const QRect avail = scr->availableGeometry();
        dlgW = qMin(720, qMax(560, static_cast<int>(avail.width() * 0.88)));
        dlgH = qMin(640, qMax(480, static_cast<int>(avail.height() * 0.86)));
    }
    dialog.setFixedSize(dlgW, dlgH);

    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(14, 12, 14, 12);
    outer->setSpacing(10);

    // Header
    auto *headerRow = new QHBoxLayout();
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(12);

    auto *previewIconLbl = new QLabel(&dialog);
    previewIconLbl->setFixedSize(48, 48);
    previewIconLbl->setAlignment(Qt::AlignCenter);
    previewIconLbl->setPixmap(QIcon::fromTheme(QStringLiteral("application-x-executable"))
                                  .pixmap(QSize(48, 48), dialog.devicePixelRatioF()));
    headerRow->addWidget(previewIconLbl, 0, Qt::AlignVCenter);

    auto *headerCol = new QVBoxLayout();
    headerCol->setContentsMargins(0, 0, 0, 0);
    headerCol->setSpacing(2);
    auto *titleLbl = new QLabel(tr("Install AppImage into %1").arg(m_appImageManager.rootDir()), &dialog);
    QFont titleFont = dialog.font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1.5);
    titleLbl->setFont(titleFont);
    titleLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_infoColor.name()));
    headerCol->addWidget(titleLbl);

    auto *subtitleLbl = new QLabel(
        tr("Creates a dedicated folder %1/<app>/, desktop entry, and isolated config/data directories.")
            .arg(m_appImageManager.rootDir()),
        &dialog);
    subtitleLbl->setWordWrap(true);
    applyMutedPalette(subtitleLbl);
    headerCol->addWidget(subtitleLbl);
    headerRow->addLayout(headerCol, 1);
    outer->addLayout(headerRow);

    // Scrollable body
    auto *scroll = new QScrollArea(&dialog);
    scroll->setObjectName(QStringLiteral("appImageDialogScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setStyleSheet(buildTransparentScrollAreaCss(QStringLiteral("appImageDialogScroll"), activeAccent));

    auto *body = new QWidget(scroll);
    body->setObjectName(QStringLiteral("appImageInstallBody"));
    body->setStyleSheet(QStringLiteral("QWidget#appImageInstallBody { background: transparent; }"));
    auto *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 4, 0);
    bodyLayout->setSpacing(10);
    bodyLayout->setSizeConstraint(QLayout::SetMinimumSize);

    const QString cardStyle = QStringLiteral(
        "QFrame#dialogCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }"
        "QFrame#dialogCard QCheckBox:disabled { color: %3; }")
                                  .arg(cardBg, borderCol, m_mutedColor.name());

    // ---- Card 1: Source AppImage ----
    auto *srcCard = new QFrame(body);
    srcCard->setObjectName(QStringLiteral("dialogCard"));
    srcCard->setStyleSheet(cardStyle);
    auto *srcLayout = new QVBoxLayout(srcCard);
    srcLayout->setContentsMargins(12, 10, 12, 10);
    srcLayout->setSpacing(8);

    auto *srcTitle = new QLabel(tr("Source AppImage File"), srcCard);
    QFont boldFont = dialog.font();
    boldFont.setBold(true);
    srcTitle->setFont(boldFont);
    srcTitle->setStyleSheet(QStringLiteral("background: transparent;"));
    srcLayout->addWidget(srcTitle);

    auto *fileRow = new QHBoxLayout();
    fileRow->setContentsMargins(0, 0, 0, 0);
    fileRow->setSpacing(6);

    auto *sourceEdit = new QLineEdit(srcCard);
    sourceEdit->setReadOnly(true);
    sourceEdit->setPlaceholderText(tr("Choose an .AppImage file to inspect and install…"));
    fileRow->addWidget(sourceEdit, 1);

    auto *browseBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("document-open")),
                                      tr("Select .AppImage…"),
                                      srcCard);
    fileRow->addWidget(browseBtn);
    srcLayout->addLayout(fileRow);

    auto *inspectStatusLbl = new QLabel(tr("Select an .AppImage file to inspect its desktop metadata and icon."), srcCard);
    inspectStatusLbl->setWordWrap(true);
    inspectStatusLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
    srcLayout->addWidget(inspectStatusLbl);
    bodyLayout->addWidget(srcCard);

    // ---- Card 2: Application Metadata & Folder ----
    auto *metaCard = new QFrame(body);
    metaCard->setObjectName(QStringLiteral("dialogCard"));
    metaCard->setStyleSheet(cardStyle);
    auto *metaLayout = new QVBoxLayout(metaCard);
    metaLayout->setContentsMargins(12, 10, 12, 10);
    metaLayout->setSpacing(8);
    metaLayout->setSizeConstraint(QLayout::SetMinimumSize);

    auto *metaTitle = new QLabel(tr("Application Details & Dedicated Folder"), metaCard);
    metaTitle->setFont(boldFont);
    metaTitle->setStyleSheet(QStringLiteral("background: transparent;"));
    metaLayout->addWidget(metaTitle);

    auto *form = new QFormLayout();
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(8);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    auto *nameEdit = new QLineEdit(metaCard);
    nameEdit->setPlaceholderText(tr("Application display name (e.g. Obsidian)"));
    form->addRow(tr("Name:"), nameEdit);

    auto *slugEdit = new QLineEdit(metaCard);
    slugEdit->setPlaceholderText(tr("Folder name under /nexoidappimg (e.g. obsidian)"));
    form->addRow(tr("Folder name:"), slugEdit);

    auto *targetDirLbl = new QLabel(m_appImageManager.rootDir() + QStringLiteral("/<app>"), metaCard);
    targetDirLbl->setFont(fixedFont);
    targetDirLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
    targetDirLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_infoColor.name()));
    form->addRow(tr("Install path:"), targetDirLbl);

    auto *versionEdit = new QLineEdit(metaCard);
    versionEdit->setPlaceholderText(tr("Optional version (auto-detected if available)"));
    form->addRow(tr("Version:"), versionEdit);

    auto *commentWrap = new QWidget(metaCard);
    commentWrap->setObjectName(QStringLiteral("appImageCommentWrap"));
    commentWrap->setStyleSheet(QStringLiteral("QWidget#appImageCommentWrap { background: transparent; }"));
    auto *commentWrapLayout = new QVBoxLayout(commentWrap);
    commentWrapLayout->setContentsMargins(0, 0, 0, 0);
    commentWrapLayout->setSpacing(3);
    auto *commentEdit = new QLineEdit(commentWrap);
    commentEdit->setPlaceholderText(
        m_autoTranslateAppImages
            ? tr("Short description for the KDE Application Launcher (auto-translated EN/ES)")
            : tr("Short description for the KDE Application Launcher"));
    commentWrapLayout->addWidget(commentEdit);
    auto *commentAltPreview = new QLabel(commentWrap);
    QFont smallPreviewFont = dialog.font();
    smallPreviewFont.setPointSizeF(qMax(8.0, smallPreviewFont.pointSizeF() - 1.0));
    commentAltPreview->setFont(smallPreviewFont);
    commentAltPreview->setWordWrap(true);
    commentAltPreview->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
    commentAltPreview->hide();
    commentWrapLayout->addWidget(commentAltPreview);
    form->addRow(tr("Description:"), commentWrap);

    auto *categoryPicker = new KdeCategoryPickerWidget(
        m_normalColor, activeAccent, m_mutedColor, cardBg, borderCol, dark, metaCard);
    form->addRow(tr("Categories:"), categoryPicker);

    auto *iconRow = new QHBoxLayout();
    iconRow->setContentsMargins(0, 0, 0, 0);
    iconRow->setSpacing(6);
    auto *customIconEdit = new QLineEdit(metaCard);
    customIconEdit->setReadOnly(true);
    customIconEdit->setPlaceholderText(tr("Automatic (extracted from AppImage)"));
    auto *pickIconBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("document-open")), tr("Choose Icon…"), metaCard);
    auto *clearIconBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-clear")), tr("Auto"), metaCard);
    iconRow->addWidget(customIconEdit, 1);
    iconRow->addWidget(pickIconBtn);
    iconRow->addWidget(clearIconBtn);
    form->addRow(tr("Icon:"), iconRow);

    metaLayout->addLayout(form);

    auto *slugWarningLbl = new QLabel(metaCard);
    slugWarningLbl->setWordWrap(true);
    slugWarningLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_warnColor.name()));
    slugWarningLbl->hide();
    metaLayout->addWidget(slugWarningLbl);

    bodyLayout->addWidget(metaCard);

    // ---- Card 3: Isolated Storage & Options ----
    auto *optCard = new QFrame(body);
    optCard->setObjectName(QStringLiteral("dialogCard"));
    optCard->setStyleSheet(cardStyle);
    auto *optLayout = new QVBoxLayout(optCard);
    optLayout->setContentsMargins(12, 10, 12, 10);
    optLayout->setSpacing(6);

    auto *optTitle = new QLabel(tr("Storage & Options"), optCard);
    optTitle->setFont(boldFont);
    optTitle->setStyleSheet(QStringLiteral("background: transparent;"));
    optLayout->addWidget(optTitle);

    auto *isolateCheck = new QCheckBox(
        tr("Store configs, data, cache, and state inside %1/<app>/").arg(m_appImageManager.rootDir()),
        optCard);
    isolateCheck->setChecked(true);
    isolateCheck->setStyleSheet(QStringLiteral("background: transparent;"));
    isolateCheck->setToolTip(
        tr("Exports XDG_CONFIG_HOME, XDG_DATA_HOME, XDG_CACHE_HOME, and XDG_STATE_HOME to dedicated subfolders inside /nexoidappimg/<app>/ so all app files stay self-contained and easy to manage or reset in Nexoid."));
    optLayout->addWidget(isolateCheck);

    auto *removeSourceCheck = new QCheckBox(
        tr("Remove original source .AppImage file after installing"),
        optCard);
    removeSourceCheck->setChecked(m_deleteAppImageSourceByDefault);
    removeSourceCheck->setEnabled(!m_deleteAppImageSourceByDefault);
    removeSourceCheck->setStyleSheet(QStringLiteral("background: transparent;"));
    if (m_deleteAppImageSourceByDefault) {
        removeSourceCheck->setToolTip(
            tr("Locked on by Settings → AppImages → Always delete original .AppImage after installing or updating. Disable that setting to unlock this option."));
    }
    optLayout->addWidget(removeSourceCheck);

    if (!m_appImageManager.rootDirReady()) {
        QString user = qEnvironmentVariable("USER");
        if (user.isEmpty()) {
            user = QFileInfo(QDir::homePath()).fileName();
        }
        auto *sudoNote = new QLabel(
            tr("Note: %1 does not exist (or is not writable) yet. Nexoid will ask for your sudo password once to create %1 and assign ownership to %2 so future installs, updates, and app configs need no sudo.")
                .arg(m_appImageManager.rootDir(), user),
            optCard);
        sudoNote->setWordWrap(true);
        sudoNote->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_brandAccent.name()));
        optLayout->addWidget(sudoNote);
    }

    bodyLayout->addWidget(optCard);
    bodyLayout->addStretch(1);

    scroll->setWidget(body);
    outer->addWidget(scroll, 1);

    // Pinned footer buttons
    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dialog);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    btnRow->addWidget(cancelBtn);

    auto *installBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("list-add")), tr("Install AppImage"), &dialog);
    installBtn->setIconSize(QSize(16, 16));
    installBtn->setMinimumHeight(30);
    installBtn->setEnabled(false);
    installBtn->setDefault(true);
    connect(installBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    btnRow->addWidget(installBtn);
    outer->addLayout(btnRow);

    // Shared dialog state
    struct InstallDialogState {
        AppImageInspection inspection;
        bool inspecting = false;
        bool slugManuallyEdited = false;
        bool commentManuallyEdited = false;
        QString customIconPath;
        std::atomic_uint64_t gen{0};
    };
    auto state = std::make_shared<InstallDialogState>();

    auto updateInstallReadiness = [this, state, nameEdit, slugEdit, targetDirLbl, slugWarningLbl, installBtn]() {
        const QString cleanSlug = AppImageManager::sanitizeSlug(
            slugEdit->text().trimmed().isEmpty() ? nameEdit->text() : slugEdit->text());
        const QString fullDir = m_appImageManager.rootDir() + QLatin1Char('/') + cleanSlug;
        targetDirLbl->setText(fullDir + tr("  (config, data, cache, state)"));

        bool alreadyExists = false;
        for (const InstalledAppImage &installed : m_installedAppImages) {
            if (installed.slug.compare(cleanSlug, Qt::CaseInsensitive) == 0) {
                alreadyExists = true;
                break;
            }
        }
        if (alreadyExists) {
            slugWarningLbl->setText(
                tr("Folder %1 is already installed. Choose a different folder name or use Update AppImage instead.")
                    .arg(fullDir));
            slugWarningLbl->show();
        } else {
            slugWarningLbl->hide();
        }

        const bool ready = state->inspection.valid
            && !state->inspecting
            && !nameEdit->text().trimmed().isEmpty()
            && !alreadyExists;
        installBtn->setEnabled(ready);
    };

    auto refreshPreviewIcon = [&dialog, state, previewIconLbl]() {
        QIcon icon;
        if (!state->customIconPath.isEmpty() && QFileInfo::exists(state->customIconPath)) {
            icon = QIcon(state->customIconPath);
        } else if (!state->inspection.iconBytes.isEmpty()) {
            icon = iconFromRawBytes(state->inspection.iconBytes, state->inspection.iconExtension);
        }
        if (icon.isNull()) {
            icon = QIcon::fromTheme(QStringLiteral("application-x-executable"));
        }
        previewIconLbl->setPixmap(icon.pixmap(QSize(48, 48), dialog.devicePixelRatioF()));
    };

    QPointer<QDialog> dlgPtr(&dialog);
    auto inspectFileAsync = [this, dlgPtr, state, sourceEdit, inspectStatusLbl, nameEdit, slugEdit,
                             versionEdit, commentEdit, commentAltPreview, categoryPicker, body, bodyLayout,
                             updateInstallReadiness, refreshPreviewIcon](const QString &filePath) {
        if (filePath.isEmpty()) {
            return;
        }
        sourceEdit->setText(filePath);
        state->inspecting = true;
        state->inspection = AppImageInspection{};
        const quint64 myGen = ++state->gen;
        inspectStatusLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_infoColor.name()));
        inspectStatusLbl->setText(tr("Inspecting AppImage metadata & icon…"));
        commentAltPreview->hide();
        updateInstallReadiness();

        const bool allowNet = m_autoTranslateAppImages
            && QGuiApplication::platformName() != QLatin1String("offscreen");
        QPointer<MainWindow> winGuard(this);
        QThread *worker = QThread::create([winGuard, dlgPtr, state, myGen, filePath, allowNet, inspectStatusLbl,
                                           nameEdit, slugEdit, versionEdit, commentEdit, commentAltPreview,
                                           categoryPicker, body, bodyLayout, updateInstallReadiness,
                                           refreshPreviewIcon]() {
            const AppImageInspection insp = AppImageManager::inspectAppImage(filePath, true, allowNet);
            if (!winGuard) {
                return;
            }
            QMetaObject::invokeMethod(
                winGuard,
                [winGuard, dlgPtr, state, myGen, insp, inspectStatusLbl, nameEdit, slugEdit,
                 versionEdit, commentEdit, commentAltPreview, categoryPicker, body, bodyLayout,
                 updateInstallReadiness, refreshPreviewIcon]() {
                    if (!winGuard || !dlgPtr || state->gen.load() != myGen) {
                        return;
                    }
                    state->inspecting = false;
                    state->inspection = insp;
                    if (!insp.valid) {
                        inspectStatusLbl->setStyleSheet(
                            QStringLiteral("color: %1; background: transparent;").arg(winGuard->m_critColor.name()));
                        inspectStatusLbl->setText(insp.error);
                        refreshPreviewIcon();
                        updateInstallReadiness();
                        return;
                    }

                    const QString typeStr = insp.appImageType > 0
                        ? MainWindow::tr("Type %1").arg(insp.appImageType)
                        : MainWindow::tr("AppImage");
                    inspectStatusLbl->setStyleSheet(
                        QStringLiteral("color: %1; background: transparent;").arg(winGuard->m_posColor.name()));
                    inspectStatusLbl->setText(
                        MainWindow::tr("Valid AppImage (%1) · %2 · SHA-256: %3…")
                            .arg(typeStr, MainWindow::formatSize(insp.fileSizeBytes), insp.sha256.left(12)));

                    nameEdit->setText(insp.name);
                    state->slugManuallyEdited = false;
                    {
                        const QSignalBlocker b(slugEdit);
                        slugEdit->setText(insp.suggestedSlug);
                    }
                    versionEdit->setText(insp.version);
                    state->commentManuallyEdited = false;
                    const bool isEs = (winGuard->m_language == QLatin1String("es_ES"));
                    const QString displayComment = isEs
                        ? (!insp.commentEs.isEmpty() ? insp.commentEs : insp.comment)
                        : (!insp.comment.isEmpty() ? insp.comment : insp.commentEs);
                    const QString otherComment = isEs ? insp.comment : insp.commentEs;
                    {
                        const QSignalBlocker cb(commentEdit);
                        commentEdit->setText(displayComment);
                    }
                    if (!otherComment.isEmpty() && otherComment.compare(displayComment, Qt::CaseInsensitive) != 0) {
                        commentAltPreview->setText(
                            isEs
                                ? MainWindow::tr("English (.desktop Comment): %1").arg(otherComment)
                                : MainWindow::tr("Spanish (.desktop Comment[es]): %1").arg(otherComment));
                        commentAltPreview->show();
                    } else {
                        commentAltPreview->hide();
                    }
                    categoryPicker->setCategoriesString(insp.categories.isEmpty() ? QStringLiteral("Utility;") : insp.categories);
                    refreshPreviewIcon();
                    updateInstallReadiness();
                    if (QWidget *metaP = commentEdit->parentWidget()) {
                        metaP->updateGeometry();
                        if (metaP->parentWidget() && metaP->parentWidget()->layout()) {
                            metaP->parentWidget()->layout()->activate();
                        }
                    }
                    body->updateGeometry();
                    bodyLayout->activate();
                },
                Qt::QueuedConnection);
        });
        trackWorkerThread(worker);
        worker->start();
    };

    connect(browseBtn, &QPushButton::clicked, &dialog, [&dialog, inspectFileAsync]() {
        const QString startDir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        const QString chosen = QFileDialog::getOpenFileName(
            &dialog,
            tr("Select AppImage to Install"),
            startDir.isEmpty() ? QDir::homePath() : startDir,
            tr("AppImage Files (*.AppImage *.appimage);;All Files (*)"));
        if (!chosen.isEmpty()) {
            inspectFileAsync(chosen);
        }
    });

    connect(pickIconBtn, &QPushButton::clicked, &dialog, [&dialog, state, customIconEdit, refreshPreviewIcon]() {
        const QString chosen = QFileDialog::getOpenFileName(
            &dialog,
            tr("Choose Custom Application Icon"),
            QDir::homePath(),
            tr("Images (*.png *.svg)"));
        if (!chosen.isEmpty()) {
            state->customIconPath = chosen;
            customIconEdit->setText(chosen);
            refreshPreviewIcon();
        }
    });

    connect(clearIconBtn, &QPushButton::clicked, &dialog, [state, customIconEdit, refreshPreviewIcon]() {
        state->customIconPath.clear();
        customIconEdit->clear();
        refreshPreviewIcon();
    });

    connect(nameEdit, &QLineEdit::textChanged, &dialog, [state, slugEdit, updateInstallReadiness](const QString &text) {
        if (!state->slugManuallyEdited) {
            const QSignalBlocker b(slugEdit);
            slugEdit->setText(AppImageManager::sanitizeSlug(text));
        }
        updateInstallReadiness();
    });

    connect(slugEdit, &QLineEdit::textEdited, &dialog, [state, updateInstallReadiness](const QString &) {
        state->slugManuallyEdited = true;
        updateInstallReadiness();
    });

    connect(commentEdit, &QLineEdit::textEdited, &dialog, [state, commentAltPreview](const QString &) {
        state->commentManuallyEdited = true;
        commentAltPreview->hide();
    });

    if (!initialFilePath.isEmpty()) {
        QTimer::singleShot(0, &dialog, [inspectFileAsync, initialFilePath]() {
            inspectFileAsync(initialFilePath);
        });
    }

    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    if (!state->inspection.valid) {
        return;
    }

    AppImageInstallRequest req;
    req.sourceAppImagePath = state->inspection.sourcePath;
    req.name = nameEdit->text().trimmed();
    req.slug = AppImageManager::sanitizeSlug(
        slugEdit->text().trimmed().isEmpty() ? req.name : slugEdit->text().trimmed());
    req.version = versionEdit->text().trimmed();
    const QString editedDesc = commentEdit->text().trimmed();
    const bool uiIsEs = (m_language == QLatin1String("es_ES"));
    const bool needTranslateEdited = state->commentManuallyEdited;
    if (needTranslateEdited) {
        if (uiIsEs) {
            req.commentEs = editedDesc;
            req.comment.clear();
        } else {
            req.comment = editedDesc;
            req.commentEs.clear();
        }
    } else {
        req.comment = !state->inspection.comment.isEmpty() ? state->inspection.comment : editedDesc;
        req.commentEs = !state->inspection.commentEs.isEmpty() ? state->inspection.commentEs : editedDesc;
    }
    req.categories = categoryPicker->categoriesString();
    req.startupWMClass = state->inspection.startupWMClass;
    req.mimeType = state->inspection.mimeType;
    req.execFieldCode = state->inspection.execFieldCode;
    req.terminal = state->inspection.terminal;
    req.isolateData = isolateCheck->isChecked();
    req.removeSourceAfterInstall = removeSourceCheck->isChecked();
    req.customIconPath = state->customIconPath;
    req.extractedIconBytes = state->inspection.iconBytes;
    req.extractedIconExt = state->inspection.iconExtension;

    QString sudoPassword;
    if (!m_appImageManager.rootDirReady()) {
        if (!promptSudoPasswordForAction(
                tr("to initialize %1 for AppImage installations").arg(m_appImageManager.rootDir()),
                &sudoPassword)) {
            showMessage(KMessageWidget::Information, tr("AppImage installation cancelled."), true);
            return;
        }
    }

    m_appImageActionBusy = true;
    m_rescanButton->setEnabled(false);
    updateAppImageActionButtons();
    showMessage(KMessageWidget::Information,
                tr("Installing AppImage %1 into %2/%3…").arg(req.name, m_appImageManager.rootDir(), req.slug),
                false);
    appendStructuredLog(LogLevel::Info,
                        QStringLiteral("APPIMAGE"),
                        tr("Installing AppImage %1 into %2/%3…").arg(req.name, m_appImageManager.rootDir(), req.slug));

    const bool allowNetInstall = m_autoTranslateAppImages
        && QGuiApplication::platformName() != QLatin1String("offscreen");
    const QString appImgRoot = m_appImageManager.rootDir();
    QPointer<MainWindow> guard(this);
    QThread *worker = QThread::create([guard, appImgRoot, req, sudoPassword = std::move(sudoPassword), uiIsEs, allowNetInstall]() mutable {
        if (allowNetInstall && (!req.comment.isEmpty() || !req.commentEs.isEmpty())) {
            AppImageManager::populateBilingualComments(
                req.comment, req.commentEs, uiIsEs ? QStringLiteral("es") : QStringLiteral("en"), true);
        } else if (!req.comment.isEmpty() && req.commentEs.isEmpty()) {
            req.commentEs = req.comment;
        } else if (!req.commentEs.isEmpty() && req.comment.isEmpty()) {
            req.comment = req.commentEs;
        }
        AppImageManager localMgr(appImgRoot);
        const AppImageOperationResult res = localMgr.install(req, sudoPassword);
        sudoPassword.fill(QChar::Null);
        if (!guard) {
            return;
        }

        QMetaObject::invokeMethod(
            guard,
            [guard, req, res]() {
                if (!guard) {
                    return;
                }
                guard->m_appImageActionBusy = false;
                guard->m_rescanButton->setEnabled(true);

                for (const QString &line : res.logLines) {
                    guard->appendStructuredLog(LogLevel::Detail, QStringLiteral("APPIMAGE"), line);
                }

                if (res.success) {
                    guard->appendStructuredLog(LogLevel::Success, QStringLiteral("APPIMAGE"), res.summary);
                    guard->showMessage(KMessageWidget::Positive, res.summary + QLatin1Char('.'), true);
                    if (!guard->isActiveWindow()) {
                        guard->notify(MainWindow::tr("Nexoid — Installed %1").arg(res.record.name), res.summary);
                    }
                    guard->rescanAll(res.record.desktopId);
                    if (res.desktopRefreshRecommended) {
                        guard->promptAndRunKdeRefresh(
                            MainWindow::tr("%1 was installed into %2 with a new desktop entry. Refresh KDE Plasma so it appears immediately in the launcher.")
                                .arg(res.record.name, res.record.rootDir),
                            res.detectedDesktopFiles);
                    }
                } else {
                    guard->appendStructuredLog(LogLevel::Error, QStringLiteral("APPIMAGE"), res.error);
                    guard->showMessage(KMessageWidget::Error,
                                       MainWindow::tr("Failed to install %1: %2").arg(req.name, res.error),
                                       true);
                    guard->updateAppImageActionButtons();
                }
            },
            Qt::QueuedConnection);
    });
    trackWorkerThread(worker);
    worker->start();
    sudoPassword.fill(QChar::Null);
}

void MainWindow::showUpdateAppImageDialog(const QString &slug)
{
    const auto recOpt = m_appImageManager.loadInstalled(slug);
    if (!recOpt.has_value()) {
        showMessage(KMessageWidget::Warning,
                    tr("Installed AppImage '%1' could not be loaded from %2.").arg(slug, m_appImageManager.rootDir()),
                    true);
        return;
    }
    const InstalledAppImage existing = *recOpt;

    if (m_activeTopDialog) {
        m_activeTopDialog->close();
    }

    m_processMonitor.refresh();
    DesktopAppInfo probeApp;
    probeApp.origin = AppOrigin::AppImage;
    probeApp.appImageSlug = existing.slug;
    probeApp.appImageRootDir = existing.rootDir;
    probeApp.appImagePath = existing.appImagePath;
    const auto runStatus = m_processMonitor.statusForApp(probeApp);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QColor activeAccent = palette().color(QPalette::Active, QPalette::Highlight);
    const QFont fixedFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);

    QDialog dialog(this);
    m_activeTopDialog = &dialog;
    configureFixedDialogChrome(dialog);
    dialog.setWindowTitle(tr("Update AppImage — %1").arg(existing.name));
    dialog.setWindowIcon(windowIcon());

    int dlgW = 700;
    int dlgH = 650;
    if (const QScreen *scr = screen()) {
        const QRect avail = scr->availableGeometry();
        dlgW = qMin(740, qMax(580, static_cast<int>(avail.width() * 0.88)));
        dlgH = qMin(680, qMax(500, static_cast<int>(avail.height() * 0.86)));
    }
    dialog.setFixedSize(dlgW, dlgH);

    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(14, 12, 14, 12);
    outer->setSpacing(10);

    // Header
    auto *headerRow = new QHBoxLayout();
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(12);

    auto *iconLbl = new QLabel(&dialog);
    iconLbl->setFixedSize(48, 48);
    iconLbl->setAlignment(Qt::AlignCenter);
    iconLbl->setPixmap(resolveInstalledAppImageIcon(existing).pixmap(QSize(48, 48), dialog.devicePixelRatioF()));
    headerRow->addWidget(iconLbl, 0, Qt::AlignVCenter);

    auto *headerCol = new QVBoxLayout();
    headerCol->setContentsMargins(0, 0, 0, 0);
    headerCol->setSpacing(2);

    auto *titleLbl = new QLabel(tr("Update %1").arg(existing.name), &dialog);
    QFont titleFont = dialog.font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1.5);
    titleLbl->setFont(titleFont);
    titleLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_infoColor.name()));
    headerCol->addWidget(titleLbl);

    auto *curMetaLbl = new QLabel(
        tr("Installed in %1 · Current version: %2 · %3")
            .arg(existing.rootDir,
                 existing.version.isEmpty() ? QStringLiteral("—") : existing.version,
                 formatSize(existing.appImageSizeBytes)),
        &dialog);
    curMetaLbl->setWordWrap(true);
    applyMutedPalette(curMetaLbl);
    headerCol->addWidget(curMetaLbl);
    headerRow->addLayout(headerCol, 1);
    outer->addLayout(headerRow);

    // Scrollable content
    auto *scroll = new QScrollArea(&dialog);
    scroll->setObjectName(QStringLiteral("appImageUpdateScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setStyleSheet(buildTransparentScrollAreaCss(QStringLiteral("appImageUpdateScroll"), activeAccent));

    auto *body = new QWidget(scroll);
    body->setObjectName(QStringLiteral("appImageUpdateBody"));
    body->setStyleSheet(QStringLiteral("QWidget#appImageUpdateBody { background: transparent; }"));
    auto *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 4, 0);
    bodyLayout->setSpacing(10);
    bodyLayout->setSizeConstraint(QLayout::SetMinimumSize);

    const QString cardStyle = QStringLiteral(
        "QFrame#dialogCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }"
        "QFrame#dialogCard QCheckBox:disabled { color: %3; }")
                                  .arg(cardBg, borderCol, m_mutedColor.name());
    QFont boldFont = dialog.font();
    boldFont.setBold(true);

    // ---- Card 1: Locate New AppImage ----
    auto *srcCard = new QFrame(body);
    srcCard->setObjectName(QStringLiteral("dialogCard"));
    srcCard->setStyleSheet(cardStyle);
    auto *srcLayout = new QVBoxLayout(srcCard);
    srcLayout->setContentsMargins(12, 10, 12, 10);
    srcLayout->setSpacing(8);

    auto *srcTitle = new QLabel(tr("Locate New AppImage to Replace Files"), srcCard);
    srcTitle->setFont(boldFont);
    srcTitle->setStyleSheet(QStringLiteral("background: transparent;"));
    srcLayout->addWidget(srcTitle);

    auto *srcHint = new QLabel(
        tr("Select the newer .AppImage file to replace the installed executable while keeping your configs, data, and saved categories."),
        srcCard);
    srcHint->setWordWrap(true);
    srcHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
    srcLayout->addWidget(srcHint);

    auto *pickRow = new QHBoxLayout();
    pickRow->setContentsMargins(0, 0, 0, 0);
    pickRow->setSpacing(6);

    auto *newPathEdit = new QLineEdit(srcCard);
    newPathEdit->setReadOnly(true);
    newPathEdit->setPlaceholderText(tr("Choose a newer .AppImage file…"));
    pickRow->addWidget(newPathEdit, 1);

    auto *pickFileBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("document-open")),
                                        tr("Select .AppImage…"),
                                        srcCard);
    pickRow->addWidget(pickFileBtn);
    srcLayout->addLayout(pickRow);

    auto *inspectStatusLbl = new QLabel(
        tr("Waiting for a new .AppImage file to compare against the installed version."),
        srcCard);
    inspectStatusLbl->setWordWrap(true);
    inspectStatusLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
    srcLayout->addWidget(inspectStatusLbl);

    bodyLayout->addWidget(srcCard);

    // ---- Card 2: Comparison & Desktop Entry Metadata ----
    auto *cmpCard = new QFrame(body);
    cmpCard->setObjectName(QStringLiteral("dialogCard"));
    cmpCard->setStyleSheet(cardStyle);
    auto *cmpLayout = new QVBoxLayout(cmpCard);
    cmpLayout->setContentsMargins(12, 10, 12, 10);
    cmpLayout->setSpacing(8);
    cmpLayout->setSizeConstraint(QLayout::SetMinimumSize);

    auto *cmpTitle = new QLabel(tr("Replacement Summary & Desktop Entry Metadata"), cmpCard);
    cmpTitle->setFont(boldFont);
    cmpTitle->setStyleSheet(QStringLiteral("background: transparent;"));
    cmpLayout->addWidget(cmpTitle);

    auto *cmpSummaryLbl = new QLabel(
        tr("Target executable: %1").arg(existing.appImagePath),
        cmpCard);
    cmpSummaryLbl->setFont(fixedFont);
    cmpSummaryLbl->setWordWrap(true);
    cmpSummaryLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
    cmpSummaryLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
    cmpLayout->addWidget(cmpSummaryLbl);

    auto *form = new QFormLayout();
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(8);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    auto *nameEdit = new QLineEdit(existing.name, cmpCard);
    form->addRow(tr("Name:"), nameEdit);

    auto *versionEdit = new QLineEdit(existing.version, cmpCard);
    form->addRow(tr("Version:"), versionEdit);

    auto *commentWrap = new QWidget(cmpCard);
    commentWrap->setObjectName(QStringLiteral("appImageUpdateCommentWrap"));
    commentWrap->setStyleSheet(QStringLiteral("QWidget#appImageUpdateCommentWrap { background: transparent; }"));
    auto *commentWrapLayout = new QVBoxLayout(commentWrap);
    commentWrapLayout->setContentsMargins(0, 0, 0, 0);
    commentWrapLayout->setSpacing(3);
    auto *commentEdit = new QLineEdit(AppImageManager::localizedComment(existing, m_language), commentWrap);
    commentEdit->setPlaceholderText(
        m_autoTranslateAppImages
            ? tr("Short description for the KDE Application Launcher (auto-translated EN/ES)")
            : tr("Short description for the KDE Application Launcher"));
    commentWrapLayout->addWidget(commentEdit);
    auto *commentAltPreview = new QLabel(commentWrap);
    QFont smallPreviewFont = dialog.font();
    smallPreviewFont.setPointSizeF(qMax(8.0, smallPreviewFont.pointSizeF() - 1.0));
    commentAltPreview->setFont(smallPreviewFont);
    commentAltPreview->setWordWrap(true);
    commentAltPreview->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
    {
        const bool isEs = (m_language == QLatin1String("es_ES"));
        const QString curText = commentEdit->text();
        const QString otherText = isEs ? existing.comment : existing.commentEs;
        if (!otherText.isEmpty() && otherText.compare(curText, Qt::CaseInsensitive) != 0) {
            commentAltPreview->setText(
                isEs
                    ? tr("English (.desktop Comment): %1").arg(otherText)
                    : tr("Spanish (.desktop Comment[es]): %1").arg(otherText));
        } else {
            commentAltPreview->hide();
        }
    }
    commentWrapLayout->addWidget(commentAltPreview);
    form->addRow(tr("Description:"), commentWrap);

    auto *categoryPicker = new KdeCategoryPickerWidget(
        m_normalColor, activeAccent, m_mutedColor, cardBg, borderCol, dark, cmpCard);
    categoryPicker->setCategoriesString(existing.categories);
    form->addRow(tr("Categories:"), categoryPicker);
    cmpLayout->addLayout(form);

    bodyLayout->addWidget(cmpCard);

    // ---- Card 3: Update Options & Preservation Guarantee ----
    auto *optCard = new QFrame(body);
    optCard->setObjectName(QStringLiteral("dialogCard"));
    optCard->setStyleSheet(cardStyle);
    auto *optLayout = new QVBoxLayout(optCard);
    optLayout->setContentsMargins(12, 10, 12, 10);
    optLayout->setSpacing(6);

    auto *optTitle = new QLabel(tr("Update Options"), optCard);
    optTitle->setFont(boldFont);
    optTitle->setStyleSheet(QStringLiteral("background: transparent;"));
    optLayout->addWidget(optTitle);

    auto *preserveNote = new QLabel(
        tr("Your existing config/, data/, cache/, and state/ folders inside %1 will be preserved untouched.")
            .arg(existing.rootDir),
        optCard);
    preserveNote->setWordWrap(true);
    preserveNote->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_posColor.name()));
    optLayout->addWidget(preserveNote);

    if (runStatus.running) {
        auto *runWarn = new QLabel(
            tr("Note: %1 is currently running and will be closed cleanly before replacing the AppImage.")
                .arg(existing.name),
            optCard);
        runWarn->setFont(boldFont);
        runWarn->setWordWrap(true);
        runWarn->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_warnColor.name()));
        optLayout->addWidget(runWarn);
    }

    auto *updateDesktopCheck = new QCheckBox(
        tr("Update desktop entry (%1) and launcher metadata").arg(QFileInfo(existing.desktopFilePath).fileName()),
        optCard);
    updateDesktopCheck->setChecked(existing.updateDesktopEntryPref);
    updateDesktopCheck->setStyleSheet(QStringLiteral("background: transparent;"));
    optLayout->addWidget(updateDesktopCheck);

    auto *updateIconCheck = new QCheckBox(
        tr("Update application icon from the new AppImage"),
        optCard);
    updateIconCheck->setChecked(existing.updateIconPref);
    updateIconCheck->setStyleSheet(QStringLiteral("background: transparent;"));
    optLayout->addWidget(updateIconCheck);

    auto *isolateCheck = new QCheckBox(
        tr("Keep isolated config, data, cache, and state inside %1/").arg(existing.rootDir),
        optCard);
    isolateCheck->setChecked(existing.isolateData);
    isolateCheck->setStyleSheet(QStringLiteral("background: transparent;"));
    optLayout->addWidget(isolateCheck);

    auto *removeSourceCheck = new QCheckBox(
        tr("Remove source .AppImage file after replacing"),
        optCard);
    removeSourceCheck->setChecked(m_deleteAppImageSourceByDefault ? true : existing.removeSourcePref);
    removeSourceCheck->setEnabled(!m_deleteAppImageSourceByDefault);
    removeSourceCheck->setStyleSheet(QStringLiteral("background: transparent;"));
    if (m_deleteAppImageSourceByDefault) {
        removeSourceCheck->setToolTip(
            tr("Locked on by Settings → AppImages → Always delete original .AppImage after installing or updating. Disable that setting to unlock this option."));
    }
    optLayout->addWidget(removeSourceCheck);

    bodyLayout->addWidget(optCard);
    bodyLayout->addStretch(1);

    scroll->setWidget(body);
    outer->addWidget(scroll, 1);

    // Pinned footer
    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dialog);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    btnRow->addWidget(cancelBtn);

    auto *updateBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("view-refresh")),
                                      tr("Replace && Update AppImage"),
                                      &dialog);
    updateBtn->setIconSize(QSize(16, 16));
    updateBtn->setMinimumHeight(30);
    updateBtn->setEnabled(false);
    updateBtn->setDefault(true);
    connect(updateBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    btnRow->addWidget(updateBtn);
    outer->addLayout(btnRow);

    struct UpdateDialogState {
        AppImageInspection inspection;
        bool inspecting = false;
        bool commentManuallyEdited = false;
        std::atomic_uint64_t gen{0};
    };
    auto state = std::make_shared<UpdateDialogState>();

    connect(commentEdit, &QLineEdit::textEdited, &dialog, [state, commentAltPreview](const QString &) {
        state->commentManuallyEdited = true;
        commentAltPreview->hide();
    });

    QPointer<QDialog> dlgPtr(&dialog);
    auto inspectNewFileAsync = [this, dlgPtr, state, existing, newPathEdit, inspectStatusLbl, cmpSummaryLbl,
                                iconLbl, versionEdit, commentEdit, commentAltPreview,
                                body, bodyLayout, updateDesktopCheck, updateIconCheck, updateBtn](const QString &filePath) {
        if (filePath.isEmpty()) {
            return;
        }
        newPathEdit->setText(filePath);
        state->inspecting = true;
        state->inspection = AppImageInspection{};
        const quint64 myGen = ++state->gen;
        inspectStatusLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_infoColor.name()));
        inspectStatusLbl->setText(tr("Inspecting new AppImage…"));
        updateBtn->setEnabled(false);

        const bool allowNet = m_autoTranslateAppImages
            && QGuiApplication::platformName() != QLatin1String("offscreen");
        QPointer<MainWindow> winGuard(this);
        QThread *worker = QThread::create([winGuard, dlgPtr, state, myGen, filePath, existing, allowNet,
                                           inspectStatusLbl, cmpSummaryLbl, iconLbl,
                                           versionEdit, commentEdit, commentAltPreview,
                                           body, bodyLayout, updateDesktopCheck, updateIconCheck, updateBtn]() {
            const AppImageInspection insp = AppImageManager::inspectAppImage(filePath, true, allowNet);
            if (!winGuard) {
                return;
            }
            QMetaObject::invokeMethod(
                winGuard,
                [winGuard, dlgPtr, state, myGen, insp, existing, inspectStatusLbl, cmpSummaryLbl,
                 iconLbl, versionEdit, commentEdit, commentAltPreview,
                 body, bodyLayout, updateDesktopCheck, updateIconCheck, updateBtn]() {
                    if (!winGuard || !dlgPtr || state->gen.load() != myGen) {
                        return;
                    }
                    state->inspecting = false;
                    state->inspection = insp;
                    if (!insp.valid) {
                        inspectStatusLbl->setStyleSheet(
                            QStringLiteral("color: %1; background: transparent;").arg(winGuard->m_critColor.name()));
                        inspectStatusLbl->setText(insp.error);
                        updateBtn->setEnabled(false);
                        return;
                    }

                    const bool sameHash = !existing.sha256.isEmpty() && insp.sha256 == existing.sha256;
                    inspectStatusLbl->setStyleSheet(
                        QStringLiteral("color: %1; background: transparent;")
                            .arg(sameHash ? winGuard->m_warnColor.name() : winGuard->m_posColor.name()));
                    inspectStatusLbl->setText(
                        sameHash
                            ? MainWindow::tr("Identical SHA-256 checksum (%1…) — this is the exact same AppImage binary, but you can still re-apply/refresh it.")
                                  .arg(insp.sha256.left(12))
                            : MainWindow::tr("New valid AppImage ready · %1 · SHA-256: %2…")
                                  .arg(MainWindow::formatSize(insp.fileSizeBytes), insp.sha256.left(12)));

                    const QString oldVer = existing.version.isEmpty() ? QStringLiteral("—") : existing.version;
                    const QString newVer = insp.version.isEmpty() ? QStringLiteral("—") : insp.version;
                    cmpSummaryLbl->setText(
                        MainWindow::tr("Version: %1 → %2 · Size: %3 → %4\nTarget: %5")
                            .arg(oldVer,
                                 newVer,
                                 MainWindow::formatSize(existing.appImageSizeBytes),
                                 MainWindow::formatSize(insp.fileSizeBytes),
                                 existing.appImagePath));

                    if (updateIconCheck->isChecked() && !insp.iconBytes.isEmpty()) {
                        const QIcon newIcon = iconFromRawBytes(insp.iconBytes, insp.iconExtension);
                        if (!newIcon.isNull()) {
                            iconLbl->setPixmap(newIcon.pixmap(QSize(48, 48), dlgPtr->devicePixelRatioF()));
                        }
                    }

                    // Preserve the user's previously chosen name, categories, and description across updates.
                    // Update only the detected version (and fill description if previously empty).
                    if (updateDesktopCheck->isChecked()) {
                        if (!insp.version.isEmpty()) {
                            versionEdit->setText(insp.version);
                        }
                        if (commentEdit->text().trimmed().isEmpty()) {
                            const bool isEs = (winGuard->m_language == QLatin1String("es_ES"));
                            const QString locNewComment = isEs
                                ? (!insp.commentEs.isEmpty() ? insp.commentEs : insp.comment)
                                : (!insp.comment.isEmpty() ? insp.comment : insp.commentEs);
                            const QString otherNewComment = isEs ? insp.comment : insp.commentEs;
                            if (!locNewComment.isEmpty()) {
                                state->commentManuallyEdited = false;
                                const QSignalBlocker cb(commentEdit);
                                commentEdit->setText(locNewComment);
                                if (!otherNewComment.isEmpty()
                                    && otherNewComment.compare(locNewComment, Qt::CaseInsensitive) != 0) {
                                    commentAltPreview->setText(
                                        isEs
                                            ? MainWindow::tr("English (.desktop Comment): %1").arg(otherNewComment)
                                            : MainWindow::tr("Spanish (.desktop Comment[es]): %1").arg(otherNewComment));
                                    commentAltPreview->show();
                                } else {
                                    commentAltPreview->hide();
                                }
                            }
                        }
                    }

                    if (QWidget *cmpP = commentEdit->parentWidget()) {
                        cmpP->updateGeometry();
                        if (cmpP->parentWidget() && cmpP->parentWidget()->layout()) {
                            cmpP->parentWidget()->layout()->activate();
                        }
                    }
                    body->updateGeometry();
                    bodyLayout->activate();
                    updateBtn->setEnabled(true);
                },
                Qt::QueuedConnection);
        });
        trackWorkerThread(worker);
        worker->start();
    };

    const QString initialDir = (!existing.sourceDir.isEmpty() && QDir(existing.sourceDir).exists())
        ? existing.sourceDir
        : (QStandardPaths::writableLocation(QStandardPaths::DownloadLocation).isEmpty()
               ? QDir::homePath()
               : QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));

    connect(pickFileBtn, &QPushButton::clicked, &dialog,
            [&dialog, initialDir, inspectNewFileAsync]() {
                const QString chosen = QFileDialog::getOpenFileName(
                    &dialog,
                    tr("Select Newer AppImage File"),
                    initialDir,
                    tr("AppImage Files (*.AppImage *.appimage);;All Files (*)"));
                if (!chosen.isEmpty()) {
                    inspectNewFileAsync(chosen);
                }
            });

    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    if (!state->inspection.valid) {
        return;
    }

    AppImageUpdateRequest req;
    req.slug = existing.slug;
    req.newAppImagePath = state->inspection.sourcePath;
    req.updateDesktopEntry = updateDesktopCheck->isChecked();
    req.updateIcon = updateIconCheck->isChecked();
    req.removeSourceAfterUpdate = m_deleteAppImageSourceByDefault ? true : removeSourceCheck->isChecked();
    req.persistUpdatePrefs = true;
    req.hasIsolateDataOverride = true;
    req.overrideIsolateData = isolateCheck->isChecked();
    req.overrideCategories = categoryPicker->categoriesString();
    const bool uiIsEsUpdate = (m_language == QLatin1String("es_ES"));
    if (req.updateDesktopEntry) {
        req.overrideName = nameEdit->text().trimmed();
        req.overrideVersion = versionEdit->text().trimmed();
        const QString editedDesc = commentEdit->text().trimmed();
        if (state->commentManuallyEdited) {
            if (uiIsEsUpdate) {
                req.overrideCommentEs = editedDesc;
                req.overrideComment = QStringLiteral("");
            } else {
                req.overrideComment = editedDesc;
                req.overrideCommentEs = QStringLiteral("");
            }
        } else {
            req.overrideComment = !existing.comment.isEmpty()
                ? existing.comment
                : (!state->inspection.comment.isEmpty() ? state->inspection.comment : editedDesc);
            req.overrideCommentEs = !existing.commentEs.isEmpty()
                ? existing.commentEs
                : (!state->inspection.commentEs.isEmpty() ? state->inspection.commentEs : editedDesc);
        }
        req.overrideStartupWMClass = state->inspection.startupWMClass.isEmpty()
            ? existing.startupWMClass
            : state->inspection.startupWMClass;
        req.overrideMimeType = state->inspection.mimeType.isEmpty()
            ? existing.mimeType
            : state->inspection.mimeType;
        req.overrideExecFieldCode = state->inspection.execFieldCode.isEmpty()
            ? existing.execFieldCode
            : state->inspection.execFieldCode;
        req.overrideTerminal = state->inspection.terminal;
    }
    if (req.updateIcon) {
        req.extractedIconBytes = state->inspection.iconBytes;
        req.extractedIconExt = state->inspection.iconExtension;
    }

    // Only ask for sudo if the existing folder isn't writable by the current user.
    QString sudoPassword;
    if (!m_appImageManager.ensureDirectoryWritable(existing.rootDir, QString())) {
        if (!promptSudoPasswordForAction(tr("to update %1 in %2").arg(existing.name, existing.rootDir), &sudoPassword)) {
            showMessage(KMessageWidget::Information, tr("AppImage update cancelled."), true);
            return;
        }
    }

    // Gracefully close running AppImage before replacing the executable.
    m_processMonitor.refresh();
    const auto liveRun = m_processMonitor.statusForApp(probeApp);
    if (liveRun.running) {
        QString closeErr;
        ProcessMonitor::closeApplication(probeApp, liveRun.pids, &closeErr);
    }

    m_appImageActionBusy = true;
    m_rescanButton->setEnabled(false);
    updateAppImageActionButtons();
    showMessage(KMessageWidget::Information, tr("Updating AppImage %1…").arg(existing.name), false);
    appendStructuredLog(LogLevel::Info,
                        QStringLiteral("APPIMAGE"),
                        tr("Updating AppImage %1 from %2…").arg(existing.name, req.newAppImagePath));

    const bool allowNetUpdate = m_autoTranslateAppImages
        && QGuiApplication::platformName() != QLatin1String("offscreen");
    const QString appImgRoot = m_appImageManager.rootDir();
    QPointer<MainWindow> guard(this);
    QThread *worker = QThread::create([guard, appImgRoot, existing, req, sudoPassword = std::move(sudoPassword), uiIsEsUpdate, allowNetUpdate]() mutable {
        if (req.updateDesktopEntry && allowNetUpdate
            && (!req.overrideComment.isEmpty() || !req.overrideCommentEs.isEmpty())) {
            AppImageManager::populateBilingualComments(
                req.overrideComment,
                req.overrideCommentEs,
                uiIsEsUpdate ? QStringLiteral("es") : QStringLiteral("en"),
                true);
        } else if (req.updateDesktopEntry) {
            if (!req.overrideComment.isEmpty() && req.overrideCommentEs.isEmpty()) {
                req.overrideCommentEs = req.overrideComment;
            } else if (!req.overrideCommentEs.isEmpty() && req.overrideComment.isEmpty()) {
                req.overrideComment = req.overrideCommentEs;
            }
        }
        AppImageManager localMgr(appImgRoot);
        const AppImageOperationResult res = localMgr.update(req, sudoPassword);
        sudoPassword.fill(QChar::Null);
        if (!guard) {
            return;
        }

        QMetaObject::invokeMethod(
            guard,
            [guard, existing, res]() {
                if (!guard) {
                    return;
                }
                guard->m_appImageActionBusy = false;
                guard->m_rescanButton->setEnabled(true);

                for (const QString &line : res.logLines) {
                    guard->appendStructuredLog(LogLevel::Detail, QStringLiteral("APPIMAGE"), line);
                }

                if (res.success) {
                    guard->appendStructuredLog(LogLevel::Success, QStringLiteral("APPIMAGE"), res.summary);
                    guard->showMessage(KMessageWidget::Positive, res.summary + QLatin1Char('.'), true);
                    if (!guard->isActiveWindow()) {
                        guard->notify(MainWindow::tr("Nexoid — Updated %1").arg(res.record.name), res.summary);
                    }
                    guard->rescanAll(res.record.desktopId);
                    if (res.desktopRefreshRecommended) {
                        guard->promptAndRunKdeRefresh(
                            MainWindow::tr("%1 was updated and its desktop entry was refreshed. Refresh KDE Plasma to update launcher icons and caches.")
                                .arg(res.record.name),
                            res.detectedDesktopFiles);
                    }
                } else {
                    guard->appendStructuredLog(LogLevel::Error, QStringLiteral("APPIMAGE"), res.error);
                    guard->showMessage(KMessageWidget::Error,
                                       MainWindow::tr("Failed to update %1: %2").arg(existing.name, res.error),
                                       true);
                    guard->updateAppImageActionButtons();
                }
            },
            Qt::QueuedConnection);
    });
    trackWorkerThread(worker);
    worker->start();
}
