#include "runitservicespanel.h"

#include "uihelpers.h"
#include "uisound.h"

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTabWidget>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

namespace
{
constexpr int kEmptyPage = 0;
constexpr int kTreePage = 1;

constexpr int kColService = 0;
constexpr int kColStartup = 1;
constexpr int kColState = 2;
constexpr int kColPid = 3;
constexpr int kColUptime = 4;
constexpr int kColMemory = 5;
constexpr int kColPackage = 6;

constexpr int kServiceNameRole = Qt::UserRole + 40;
constexpr int kNumericSortRole = Qt::UserRole + 41;
constexpr int kProtectedStartupRole = Qt::UserRole + 42;
constexpr int kUnprotectedCoreRole = Qt::UserRole + 43;

// Renders the Startup column as a crisp Breeze pill with a lock/unlock icon
// for core services: blue "[lock] Enabled (Protected core service)" when protected,
// or red "[unlock] Enabled (Unprotected core)" when Danger Zone override is active.
class ProtectedStartupDelegate final : public QStyledItemDelegate
{
public:
    ProtectedStartupDelegate(const QColor &infoColor,
                             const QColor &critColor,
                             bool dark,
                             QObject *parent = nullptr)
        : QStyledItemDelegate(parent)
        , m_infoColor(infoColor)
        , m_critColor(critColor)
        , m_dark(dark)
        , m_lockIcon(QIcon::fromTheme(QStringLiteral("object-locked")))
        , m_unlockIcon(QIcon::fromTheme(QStringLiteral("object-unlocked")))
    {
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        if (!index.data(kProtectedStartupRole).toBool()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }

        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        const QWidget *w = opt.widget;
        QStyle *style = w ? w->style() : QApplication::style();
        opt.text.clear();
        opt.icon = QIcon();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, w);

        const bool unprotected = index.data(kUnprotectedCoreRole).toBool();
        const QIcon &badgeIcon = unprotected ? m_unlockIcon : m_lockIcon;

        const QString text = index.data(Qt::DisplayRole).toString();
        QFont pillFont = opt.font;
        pillFont.setPointSizeF(qMax(8.5, pillFont.pointSizeF() - 0.5));
        pillFont.setWeight(QFont::DemiBold);
        const QFontMetrics fm(pillFont);

        constexpr int kIconSz = 13;
        constexpr int kIconGap = 5;
        constexpr int kPadH = 8;
        constexpr int kPillH = 22;

        const int contentW = (badgeIcon.isNull() ? 0 : (kIconSz + kIconGap)) + fm.horizontalAdvance(text);
        const int pillW = contentW + kPadH * 2;
        const int pillX = option.rect.left() + 6;
        const int pillY = option.rect.top() + (option.rect.height() - kPillH) / 2;
        const QRectF pillRect(pillX + 0.5, pillY + 0.5, pillW, kPillH - 1.0);

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        const QColor &baseCol = unprotected ? m_critColor : m_infoColor;
        const QColor fillCol(baseCol.red(), baseCol.green(), baseCol.blue(), 46);
        const QColor borderCol(baseCol.red(), baseCol.green(), baseCol.blue(), 185);
        const QColor textCol = unprotected
            ? (m_dark ? QColor(QStringLiteral("#ff7b86")) : QColor(QStringLiteral("#b51f2d")))
            : (m_dark ? QColor(QStringLiteral("#7cd4ff")) : QColor(QStringLiteral("#14669c")));

        painter->setBrush(fillCol);
        painter->setPen(QPen(borderCol, 1.0));
        painter->drawRoundedRect(pillRect, 4.5, 4.5);

        int curX = pillX + kPadH;
        if (!badgeIcon.isNull()) {
            const int iconY = pillY + (kPillH - kIconSz) / 2;
            const qreal dpr = w ? w->devicePixelRatioF() : 1.0;
            painter->drawPixmap(curX, iconY, badgeIcon.pixmap(QSize(kIconSz, kIconSz), dpr));
            curX += kIconSz + kIconGap;
        }

        painter->setFont(pillFont);
        painter->setPen(textCol);
        painter->drawText(QRect(curX, pillY, fm.horizontalAdvance(text) + 2, kPillH),
                          Qt::AlignLeft | Qt::AlignVCenter,
                          text);
        painter->restore();
    }

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        if (!index.data(kProtectedStartupRole).toBool()) {
            return QStyledItemDelegate::sizeHint(option, index);
        }
        QFont pillFont = option.font;
        pillFont.setPointSizeF(qMax(8.5, pillFont.pointSizeF() - 0.5));
        pillFont.setWeight(QFont::DemiBold);
        const QFontMetrics fm(pillFont);
        const QString text = index.data(Qt::DisplayRole).toString();
        const int w = 6 + 8 + 13 + 5 + fm.horizontalAdvance(text) + 8 + 10;
        return QSize(w, 34);
    }

private:
    QColor m_infoColor;
    QColor m_critColor;
    bool m_dark = true;
    QIcon m_lockIcon;
    QIcon m_unlockIcon;
};

constexpr int kLogLevelInfo = 0;
constexpr int kLogLevelSuccess = 1;
constexpr int kLogLevelWarning = 2;
constexpr int kLogLevelError = 3;

class ServiceTreeItem final : public QTreeWidgetItem
{
public:
    using QTreeWidgetItem::QTreeWidgetItem;

    bool operator<(const QTreeWidgetItem &other) const override
    {
        const int col = treeWidget() ? treeWidget()->sortColumn() : 0;
        if (col == kColPid || col == kColUptime || col == kColMemory) {
            const qint64 a = data(col, kNumericSortRole).toLongLong();
            const qint64 b = other.data(col, kNumericSortRole).toLongLong();
            if (a != b) {
                return a < b;
            }
            return text(kColService).compare(other.text(kColService), Qt::CaseInsensitive) < 0;
        }
        return text(col).compare(other.text(col), Qt::CaseInsensitive) < 0;
    }
};

class ServiceCollapsibleHeader final : public QWidget
{
public:
    ServiceCollapsibleHeader(const QColor &normalColor,
                             const QColor &accentColor,
                             const QColor &mutedColor,
                             QWidget *parent = nullptr)
        : QWidget(parent)
        , m_normalColor(normalColor)
        , m_accentColor(accentColor)
    {
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setObjectName(QStringLiteral("svcCollapsibleHeader"));
        setStyleSheet(QStringLiteral("QWidget#svcCollapsibleHeader { background: transparent; }"));

        auto *row = new QHBoxLayout(this);
        row->setContentsMargins(2, 3, 2, 3);
        row->setSpacing(0);

        m_iconLabel = new QLabel(this);
        m_iconLabel->setFixedSize(14, 14);
        m_iconLabel->setStyleSheet(QStringLiteral("background: transparent;"));
        row->addWidget(m_iconLabel, 0, Qt::AlignVCenter);
        row->addSpacing(8);

        m_titleLabel = new QLabel(this);
        QFont f = m_titleLabel->font();
        f.setBold(true);
        m_titleLabel->setFont(f);
        row->addWidget(m_titleLabel, 0, Qt::AlignVCenter);
        row->addSpacing(8);

        m_summaryLabel = new NexoidUi::ElidedLabel(this);
        m_summaryLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedColor.name()));
        row->addWidget(m_summaryLabel, 1, Qt::AlignVCenter);

        updateTitleColor(false);
    }

    QLabel *iconLabel() const { return m_iconLabel; }
    QLabel *titleLabel() const { return m_titleLabel; }
    QLabel *summaryLabel() const { return m_summaryLabel; }

    void setOnClicked(std::function<void()> cb) { m_onClicked = std::move(cb); }

protected:
    void enterEvent(QEnterEvent *event) override
    {
        updateTitleColor(true);
        QWidget::enterEvent(event);
    }

    void leaveEvent(QEvent *event) override
    {
        updateTitleColor(false);
        QWidget::leaveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event && event->button() == Qt::LeftButton && rect().contains(event->pos()) && m_onClicked) {
            m_onClicked();
        }
        QWidget::mouseReleaseEvent(event);
    }

private:
    void updateTitleColor(bool hovered)
    {
        const QColor col = hovered ? m_accentColor : m_normalColor;
        m_titleLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(col.name()));
    }

    QColor m_normalColor;
    QColor m_accentColor;
    QLabel *m_iconLabel = nullptr;
    QLabel *m_titleLabel = nullptr;
    QLabel *m_summaryLabel = nullptr;
    std::function<void()> m_onClicked;
};

void setArrowIcon(QLabel *label, bool expanded)
{
    if (!label) {
        return;
    }
    const QIcon ic = QIcon::fromTheme(expanded ? QStringLiteral("arrow-down") : QStringLiteral("arrow-right"));
    label->setPixmap(ic.pixmap(QSize(14, 14), label->devicePixelRatioF()));
}

QString buildServiceTextViewCss(const QString &selector,
                                const QString &baseBg,
                                const QString &borderCol,
                                const QColor &accent,
                                const QString &fgCol)
{
    return QStringLiteral(
               "%1 {"
               "  background-color: %2;"
               "  color: %6;"
               "  border: 1px solid %3;"
               "  border-radius: 5px;"
               "  padding: 2px 4px;"
               "  outline: none;"
               "  selection-background-color: rgba(%4, %5, %7, 85);"
               "  selection-color: %6;"
               "}"
               "%1:focus { border: 1px solid %3; }"
               "%1::corner { background: transparent; }")
               .arg(selector, baseBg, borderCol)
               .arg(accent.red())
               .arg(accent.green())
               .arg(fgCol)
               .arg(accent.blue())
           + NexoidUi::buildBreezeScrollbarCss(selector, accent, true, 22, 3);
}

QString buildRedActionButtonCss(const QString &objectName, const QColor &redCol, bool dark)
{
    const QString redText = dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d");
    return QStringLiteral(
               "QPushButton#%6 {"
               "  background-color: rgba(%1, %2, %3, 45);"
               "  color: %4;"
               "  border: 1px solid rgba(%1, %2, %3, 185);"
               "  border-radius: 4px;"
               "  padding: 4px 12px;"
               "  font-weight: 600;"
               "}"
               "QPushButton#%6:hover {"
               "  background-color: rgba(%1, %2, %3, 195);"
               "  border: 1px solid %5;"
               "  color: #ffffff;"
               "}"
               "QPushButton#%6:pressed {"
               "  background-color: %5;"
               "  color: #ffffff;"
               "}"
               "QPushButton#%6:disabled {"
               "  background-color: transparent;"
               "  color: rgba(154, 164, 174, 115);"
               "  border: 1px solid rgba(154, 164, 174, 65);"
               "}")
        .arg(redCol.red())
        .arg(redCol.green())
        .arg(redCol.blue())
        .arg(redText, redCol.name(), objectName);
}

} // namespace

RunitServicesPanel::RunitServicesPanel(const PaletteColors &colors, QWidget *parent)
    : QWidget(parent)
    , m_colors(colors)
{
    buildUi();
}

RunitServicesPanel::~RunitServicesPanel()
{
    stopWorkers();
}

void RunitServicesPanel::stopWorkers()
{
    ++m_scanGeneration;
    ++m_logGeneration;
    for (const QPointer<QThread> &t : std::as_const(m_activeThreads)) {
        if (t && t->isRunning()) {
            t->wait(2000);
        }
    }
    m_activeThreads.clear();
    m_workerThread = nullptr;
    m_logThread = nullptr;
}

void RunitServicesPanel::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (m_detailsExpanded && !m_detailsResizePending
        && (!event || event->size() != event->oldSize())) {
        m_detailsResizePending = true;
        QPointer<RunitServicesPanel> guard(this);
        QTimer::singleShot(0, this, [guard]() {
            if (!guard) {
                return;
            }
            guard->m_detailsResizePending = false;
            if (guard->m_detailsExpanded) {
                guard->updateDetailsTabsHeight();
            }
        });
    }
}

void RunitServicesPanel::setHideTemplates(bool hide)
{
    if (m_hideTemplates == hide) {
        return;
    }
    m_hideTemplates = hide;
    if (m_loaded) {
        const QString keep = selectedService() ? selectedService()->name : QString();
        populateTree(keep);
        updateActionButtons();
        updateDetailsPanel();
    }
}

void RunitServicesPanel::setAllowProtectedServices(bool allow)
{
    if (m_allowProtectedServices == allow) {
        return;
    }
    m_allowProtectedServices = allow;
    if (m_loaded) {
        const QString keep = selectedService() ? selectedService()->name : QString();
        populateTree(keep);
    }
    updateActionButtons();
    updateDetailsPanel();
}

void RunitServicesPanel::setSkipConfirmDialogs(bool skip)
{
    m_skipConfirmDialogs = skip;
}

void RunitServicesPanel::focusSearch()
{
    if (m_searchEdit) {
        m_searchEdit->setFocus();
        m_searchEdit->selectAll();
    }
}

void RunitServicesPanel::ensureLoaded()
{
    if (m_loaded) {
        return;
    }
    m_loaded = true;
    startScan(true);
}

void RunitServicesPanel::refreshIfLoaded()
{
    if (m_loaded && !m_busy) {
        startScan(true);
    }
}

void RunitServicesPanel::buildUi()
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(10);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString baseBg = palette().color(QPalette::Base).name();
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QString fgCol = palette().color(QPalette::WindowText).name();
    const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);

    // ---- Compact recessed status card ----
    auto *statusCard = new QFrame(this);
    statusCard->setObjectName(QStringLiteral("statusCard"));
    statusCard->setStyleSheet(
        QStringLiteral("QFrame#statusCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(baseBg, borderCol));
    auto *cardLayout = new QHBoxLayout(statusCard);
    cardLayout->setContentsMargins(12, 8, 12, 8);
    cardLayout->setSpacing(12);

    auto *metaCol = new QVBoxLayout();
    metaCol->setContentsMargins(0, 0, 0, 0);
    metaCol->setSpacing(4);

    auto *titleRow = new QHBoxLayout();
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(0);

    m_titlePill = new QFrame(statusCard);
    m_titlePill->setObjectName(QStringLiteral("servicesTitlePill"));
    m_titlePill->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    auto *pillLayout = new QHBoxLayout(m_titlePill);
    pillLayout->setContentsMargins(9, 3, 9, 3);
    pillLayout->setSpacing(0);

    m_titleLabel = new QLabel(tr("runit Services"), m_titlePill);
    QFont titleFont = m_titleLabel->font();
    titleFont.setBold(true);
    m_titleLabel->setFont(titleFont);
    pillLayout->addWidget(m_titleLabel, 0, Qt::AlignVCenter);
    NexoidUi::styleDynamicTitlePill(m_titlePill, m_titleLabel, m_colors.info);

    titleRow->addWidget(m_titlePill, 0, Qt::AlignVCenter);
    titleRow->addStretch(1);
    metaCol->addLayout(titleRow);

    m_subtitleLabel = new QLabel(
        tr("Manage Void Linux runit services in /etc/sv and /var/service with live /proc telemetry, conflict guards, and socklog logs."),
        statusCard);
    QFont subFont = m_subtitleLabel->font();
    subFont.setPointSizeF(qMax(8.5, subFont.pointSizeF() - 0.5));
    m_subtitleLabel->setFont(subFont);
    m_subtitleLabel->setWordWrap(true);
    m_subtitleLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    metaCol->addWidget(m_subtitleLabel);

    cardLayout->addLayout(metaCol, 1);

    QFont pillFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    pillFont.setPointSize(9);
    auto makePill = [&](const QColor &col) -> QLabel * {
        auto *lbl = new QLabel(statusCard);
        lbl->setFont(pillFont);
        lbl->setAlignment(Qt::AlignCenter);
        lbl->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        NexoidUi::styleSummaryPill(lbl, col);
        return lbl;
    };

    auto *pillsRow = new QHBoxLayout();
    pillsRow->setContentsMargins(0, 0, 0, 0);
    pillsRow->setSpacing(6);
    m_pillRunning = makePill(m_colors.positive);
    m_pillEnabled = makePill(m_colors.info);
    m_pillDisabled = makePill(m_colors.muted);
    m_pillAlerts = makePill(m_colors.brandAccent);
    m_pillAlerts->setVisible(false);
    pillsRow->addWidget(m_pillRunning, 0, Qt::AlignVCenter);
    pillsRow->addWidget(m_pillEnabled, 0, Qt::AlignVCenter);
    pillsRow->addWidget(m_pillDisabled, 0, Qt::AlignVCenter);
    pillsRow->addWidget(m_pillAlerts, 0, Qt::AlignVCenter);
    cardLayout->addLayout(pillsRow, 0);

    layout->addWidget(statusCard);

    // ---- Search & filter bar ----
    auto *filterRow = new QHBoxLayout();
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(8);

    m_searchEdit = new QLineEdit(this);
    m_searchEdit->setPlaceholderText(tr("Filter runit services by name, package, command, or description…"));
    m_searchEdit->setClearButtonEnabled(true);
    NexoidUi::addBreezeSearchIcon(m_searchEdit);
    connect(m_searchEdit, &QLineEdit::textChanged, this, &RunitServicesPanel::onFilterChanged);
    filterRow->addWidget(m_searchEdit, 1);

    m_filterCombo = new QComboBox(this);
    m_filterCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_filterCombo->addItem(tr("All Services"), QStringLiteral("all"));
    m_filterCombo->addItem(tr("Enabled"), QStringLiteral("enabled"));
    m_filterCombo->addItem(tr("Running"), QStringLiteral("running"));
    m_filterCombo->addItem(tr("Down"), QStringLiteral("down"));
    m_filterCombo->addItem(tr("Disabled"), QStringLiteral("disabled"));
    m_filterCombo->addItem(tr("Warnings & Issues"), QStringLiteral("issues"));
    m_filterCombo->setMinimumWidth(140);
    m_filterCombo->setToolTip(tr("Filter services by startup state, live status, or detected issues"));
    connect(m_filterCombo, &QComboBox::currentIndexChanged, this, &RunitServicesPanel::onFilterChanged);
    filterRow->addWidget(m_filterCombo, 0);

    m_refreshBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("view-refresh")), tr("Refresh"), this);
    m_refreshBtn->setToolTip(tr("Rescan /etc/sv, /var/service, and /proc live telemetry without sudo"));
    connect(m_refreshBtn, &QPushButton::clicked, this, &RunitServicesPanel::onRefreshClicked);
    filterRow->addWidget(m_refreshBtn, 0);

    m_verifySvBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-ok-apply")), tr("Verify (sudo)"), this);
    m_verifySvBtn->setToolTip(tr("Query authoritative runit state (sv status) for all enabled services using sudo"));
    connect(m_verifySvBtn, &QPushButton::clicked, this, &RunitServicesPanel::onVerifySvStatusClicked);
    filterRow->addWidget(m_verifySvBtn, 0);

    layout->addLayout(filterRow);

    // ---- Main stack (empty state + services tree) ----
    m_stack = new QStackedWidget(this);

    auto *emptyPage = new QWidget(m_stack);
    auto *emptyLayout = new QVBoxLayout(emptyPage);
    emptyLayout->setContentsMargins(24, 24, 24, 24);
    emptyLayout->setSpacing(8);
    emptyLayout->addStretch(1);

    auto *emptyIcon = new QLabel(emptyPage);
    emptyIcon->setAlignment(Qt::AlignCenter);
    emptyIcon->setPixmap(QIcon::fromTheme(QStringLiteral("preferences-system-services"))
                             .pixmap(QSize(64, 64), devicePixelRatioF()));
    emptyLayout->addWidget(emptyIcon, 0, Qt::AlignHCenter);

    m_emptyTitleLabel = new QLabel(tr("No matching runit services"), emptyPage);
    QFont etf = m_emptyTitleLabel->font();
    etf.setPointSizeF(etf.pointSizeF() + 2.0);
    etf.setWeight(QFont::DemiBold);
    m_emptyTitleLabel->setFont(etf);
    m_emptyTitleLabel->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(m_emptyTitleLabel, 0, Qt::AlignHCenter);

    m_emptySubLabel = new QLabel(tr("Adjust your search filter or click Refresh to scan /etc/sv and /var/service."), emptyPage);
    m_emptySubLabel->setAlignment(Qt::AlignCenter);
    m_emptySubLabel->setWordWrap(true);
    m_emptySubLabel->setMaximumWidth(560);
    m_emptySubLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_emptySubLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));

    auto *emptySubRow = new QHBoxLayout();
    emptySubRow->setContentsMargins(0, 0, 0, 0);
    emptySubRow->addStretch(1);
    emptySubRow->addWidget(m_emptySubLabel, 100);
    emptySubRow->addStretch(1);
    emptyLayout->addLayout(emptySubRow);
    emptyLayout->addStretch(1);
    m_stack->addWidget(emptyPage);

    m_tree = new QTreeWidget(m_stack);
    m_tree->setObjectName(QStringLiteral("runitServicesTree"));
    m_tree->setColumnCount(7);
    m_tree->setHeaderLabels({
        tr("Service"),
        tr("Startup"),
        tr("State"),
        tr("PID"),
        tr("Uptime"),
        tr("Memory"),
        tr("Package"),
    });
    m_tree->headerItem()->setTextAlignment(kColPid, Qt::AlignRight | Qt::AlignVCenter);
    m_tree->headerItem()->setTextAlignment(kColUptime, Qt::AlignRight | Qt::AlignVCenter);
    m_tree->headerItem()->setTextAlignment(kColMemory, Qt::AlignRight | Qt::AlignVCenter);
    m_tree->setRootIsDecorated(false);
    m_tree->setUniformRowHeights(true);
    m_tree->setAlternatingRowColors(false);
    m_tree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_tree->setAllColumnsShowFocus(true);
    m_tree->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_tree->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_tree->header()->setStretchLastSection(true);
    m_tree->header()->setSectionResizeMode(kColService, QHeaderView::Interactive);
    m_tree->header()->setSectionResizeMode(kColStartup, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(kColState, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(kColPid, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(kColUptime, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(kColMemory, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(kColPackage, QHeaderView::Stretch);
    m_tree->setColumnWidth(kColService, 290);
    m_tree->header()->setSortIndicatorShown(true);
    m_tree->setSortingEnabled(true);
    m_tree->sortByColumn(kColService, Qt::AscendingOrder);
    m_tree->setAccessibleName(tr("Void Linux runit services"));
    m_tree->setItemDelegateForColumn(
        kColStartup, new ProtectedStartupDelegate(m_colors.info, m_colors.critical, dark, m_tree));
    m_tree->setStyleSheet(NexoidUi::buildIntegratedTableStyle(
        QStringLiteral("QTreeWidget#runitServicesTree"), baseBg, borderCol, accent, fgCol, mutedCol, dark, true, 34));

    connect(m_tree, &QTreeWidget::currentItemChanged, this, &RunitServicesPanel::onSelectionChanged);
    connect(m_tree, &QTreeWidget::customContextMenuRequested, this, &RunitServicesPanel::onContextMenuRequested);
    m_stack->addWidget(m_tree);

    layout->addWidget(m_stack, 1);

    // ---- Collapsible Details card ----
    m_detailsCard = new QFrame(this);
    m_detailsCard->setObjectName(QStringLiteral("runitDetailsCard"));
    m_detailsCard->setStyleSheet(
        QStringLiteral("QFrame#runitDetailsCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(cardBg, borderCol));

    auto *detailsOuter = new QVBoxLayout(m_detailsCard);
    detailsOuter->setContentsMargins(10, 4, 10, 4);
    detailsOuter->setSpacing(6);

    auto *headerBtn = new ServiceCollapsibleHeader(m_colors.normal, accent, m_colors.muted, m_detailsCard);
    m_detailsToggleIcon = headerBtn->iconLabel();
    m_detailsToggleText = headerBtn->titleLabel();
    m_detailsSummaryLabel = headerBtn->summaryLabel();
    setArrowIcon(m_detailsToggleIcon, false);
    m_detailsToggleText->setText(tr("View details"));
    headerBtn->setOnClicked([this]() { onDetailsToggleClicked(); });
    detailsOuter->addWidget(headerBtn);

    m_detailsBody = new QWidget(m_detailsCard);
    m_detailsBody->setObjectName(QStringLiteral("runitDetailsBody"));
    m_detailsBody->setStyleSheet(QStringLiteral("QWidget#runitDetailsBody { background: transparent; }"));
    auto *bodyLayout = new QVBoxLayout(m_detailsBody);
    bodyLayout->setContentsMargins(2, 0, 2, 4);
    bodyLayout->setSpacing(8);

    auto *divider = new QFrame(m_detailsBody);
    divider->setFrameShape(QFrame::NoFrame);
    divider->setFixedHeight(1);
    divider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    bodyLayout->addWidget(divider);

    m_detailsTabs = new QTabWidget(m_detailsBody);
    m_detailsTabs->setObjectName(QStringLiteral("runitDetailSubTabs"));
    m_detailsTabs->setFocusPolicy(Qt::NoFocus);
    m_detailsTabs->tabBar()->setFocusPolicy(Qt::NoFocus);
    m_detailsTabs->setDocumentMode(false);
    connect(m_detailsTabs, &QTabWidget::currentChanged, this, [this](int idx) {
        updateDetailsTabsHeight();
        if (idx == 1 && m_detailsExpanded) {
            const RunitServiceInfo *svc = selectedService();
            if (svc && m_currentLogServiceName != svc->name) {
                loadLogsForCurrentService(false);
            }
        }
    });

    // Sub-tab 0: Overview
    m_scriptsPage = new QWidget(m_detailsTabs);
    auto *scriptsLayout = new QVBoxLayout(m_scriptsPage);
    scriptsLayout->setContentsMargins(12, 10, 12, 10);
    scriptsLayout->setSpacing(6);

    m_detailMetaLabel = new QLabel(m_scriptsPage);
    m_detailMetaLabel->setWordWrap(true);
    m_detailMetaLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    m_detailMetaLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_detailMetaLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_detailMetaLabel->setStyleSheet(QStringLiteral("background: transparent;"));
    scriptsLayout->addWidget(m_detailMetaLabel);

    // Box 1: Service definition path / symlink / files (neutral recessed Breeze slate box)
    m_detailDefBox = new QFrame(m_scriptsPage);
    m_detailDefBox->setObjectName(QStringLiteral("runitDefBox"));
    m_detailDefBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_detailDefBox->setStyleSheet(
        QStringLiteral("QFrame#runitDefBox {"
                       " background-color: rgba(%1, %2, %3, 28);"
                       " border: 1px solid rgba(%1, %2, %3, 125);"
                       " border-radius: 5px; }")
            .arg(m_colors.muted.red())
            .arg(m_colors.muted.green())
            .arg(m_colors.muted.blue()));
    auto *defBoxLayout = new QHBoxLayout(m_detailDefBox);
    defBoxLayout->setContentsMargins(10, 6, 10, 6);
    defBoxLayout->setSpacing(8);

    auto *defIconLbl = new QLabel(m_detailDefBox);
    defIconLbl->setFixedSize(15, 15);
    defIconLbl->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
    defIconLbl->setPixmap(QIcon::fromTheme(QStringLiteral("folder"))
                              .pixmap(QSize(15, 15), devicePixelRatioF()));
    defBoxLayout->addWidget(defIconLbl, 0, Qt::AlignTop);

    m_detailDefLabel = new QLabel(m_detailDefBox);
    m_detailDefLabel->setWordWrap(true);
    m_detailDefLabel->setTextFormat(Qt::PlainText);
    m_detailDefLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_detailDefLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_detailDefLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_detailDefLabel->setStyleSheet(
        QStringLiteral("QLabel { color: %1; background: transparent; }").arg(fgCol));
    defBoxLayout->addWidget(m_detailDefLabel, 1);

    m_detailDefBox->setVisible(false);
    scriptsLayout->addWidget(m_detailDefBox);

    // Box 2: Live /proc or sv status telemetry (semantic green when running, amber/red/muted otherwise)
    m_detailLiveBox = new QFrame(m_scriptsPage);
    m_detailLiveBox->setObjectName(QStringLiteral("runitLiveBox"));
    m_detailLiveBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *liveBoxLayout = new QHBoxLayout(m_detailLiveBox);
    liveBoxLayout->setContentsMargins(10, 6, 10, 6);
    liveBoxLayout->setSpacing(8);

    m_detailLiveIcon = new QLabel(m_detailLiveBox);
    m_detailLiveIcon->setFixedSize(15, 15);
    m_detailLiveIcon->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
    liveBoxLayout->addWidget(m_detailLiveIcon, 0, Qt::AlignTop);

    m_detailLiveLabel = new QLabel(m_detailLiveBox);
    m_detailLiveLabel->setWordWrap(true);
    m_detailLiveLabel->setTextFormat(Qt::PlainText);
    m_detailLiveLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_detailLiveLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_detailLiveLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    liveBoxLayout->addWidget(m_detailLiveLabel, 1);

    m_detailLiveBox->setVisible(false);
    scriptsLayout->addWidget(m_detailLiveBox);

    // Box 3: Protected / Unprotected core service notice
    m_detailProtectedBox = new QFrame(m_scriptsPage);
    m_detailProtectedBox->setObjectName(QStringLiteral("runitProtectedBox"));
    m_detailProtectedBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_detailProtectedBox->setStyleSheet(
        QStringLiteral("QFrame#runitProtectedBox {"
                       " background-color: rgba(%1, %2, %3, 38);"
                       " border: 1px solid rgba(%1, %2, %3, 155);"
                       " border-radius: 5px; }")
            .arg(m_colors.info.red())
            .arg(m_colors.info.green())
            .arg(m_colors.info.blue()));
    auto *protBoxLayout = new QHBoxLayout(m_detailProtectedBox);
    protBoxLayout->setContentsMargins(10, 6, 10, 6);
    protBoxLayout->setSpacing(8);

    m_detailProtectedIcon = new QLabel(m_detailProtectedBox);
    m_detailProtectedIcon->setFixedSize(15, 15);
    m_detailProtectedIcon->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
    m_detailProtectedIcon->setPixmap(QIcon::fromTheme(QStringLiteral("object-locked"))
                                         .pixmap(QSize(15, 15), devicePixelRatioF()));
    protBoxLayout->addWidget(m_detailProtectedIcon, 0, Qt::AlignTop);

    m_detailProtectedLabel = new QLabel(m_detailProtectedBox);
    m_detailProtectedLabel->setWordWrap(true);
    m_detailProtectedLabel->setTextFormat(Qt::PlainText);
    m_detailProtectedLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_detailProtectedLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_detailProtectedLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    const QString protTextCol = dark ? QStringLiteral("#7cd4ff") : QStringLiteral("#14669c");
    m_detailProtectedLabel->setStyleSheet(
        QStringLiteral("QLabel { color: %1; background: transparent; }").arg(protTextCol));
    protBoxLayout->addWidget(m_detailProtectedLabel, 1);

    m_detailProtectedBox->setVisible(false);
    scriptsLayout->addWidget(m_detailProtectedBox);

    m_detailIssuesLabel = new QLabel(m_scriptsPage);
    m_detailIssuesLabel->setWordWrap(true);
    m_detailIssuesLabel->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    m_detailIssuesLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_detailIssuesLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_detailIssuesLabel->setVisible(false);
    m_detailIssuesLabel->setStyleSheet(QStringLiteral("background: transparent;"));
    scriptsLayout->addWidget(m_detailIssuesLabel);

    auto *detailActionRow = new QHBoxLayout();
    detailActionRow->setContentsMargins(0, 2, 0, 0);
    detailActionRow->setSpacing(8);

    m_openFolderBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("folder-open")), tr("Open service folder"), m_scriptsPage);
    m_openFolderBtn->setToolTip(tr("Open the service definition directory inside /etc/sv in your file manager"));
    connect(m_openFolderBtn, &QPushButton::clicked, this, &RunitServicesPanel::onOpenFolderClicked);
    detailActionRow->addWidget(m_openFolderBtn, 0);

    m_reloadBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("view-refresh")), tr("Reload (HUP)"), m_scriptsPage);
    m_reloadBtn->setToolTip(tr("Send SIGHUP to reload the running service configuration without a full restart (sudo sv reload)"));
    connect(m_reloadBtn, &QPushButton::clicked, this, &RunitServicesPanel::onReloadClicked);
    detailActionRow->addWidget(m_reloadBtn, 0);

    m_toggleDownBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("media-playback-pause")), tr("Set Manual Start (down)"), m_scriptsPage);
    m_toggleDownBtn->setToolTip(tr("Toggle the /etc/sv/<service>/down file so runit supervises the service without auto-starting it at boot"));
    connect(m_toggleDownBtn, &QPushButton::clicked, this, &RunitServicesPanel::onToggleDownFlagClicked);
    detailActionRow->addWidget(m_toggleDownBtn, 0);

    m_removeBrokenBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")), tr("Remove Broken Symlink"), m_scriptsPage);
    m_removeBrokenBtn->setObjectName(QStringLiteral("runitRemoveBrokenDetailBtn"));
    m_removeBrokenBtn->setToolTip(tr("Remove this stale broken symlink from /var/service"));
    m_removeBrokenBtn->setStyleSheet(buildRedActionButtonCss(QStringLiteral("runitRemoveBrokenDetailBtn"), m_colors.critical, dark));
    m_removeBrokenBtn->setVisible(false);
    connect(m_removeBrokenBtn, &QPushButton::clicked, this, &RunitServicesPanel::onRemoveBrokenSymlinkClicked);
    detailActionRow->addWidget(m_removeBrokenBtn, 0);

    detailActionRow->addStretch(1);

    scriptsLayout->addLayout(detailActionRow);
    scriptsLayout->addStretch(1);

    m_detailsTabs->addTab(m_scriptsPage, tr("Overview"));

    // Sub-tab 1: Service Logs
    auto *logsPage = new QWidget(m_detailsTabs);
    auto *logsLayout = new QVBoxLayout(logsPage);
    logsLayout->setContentsMargins(12, 10, 12, 10);
    logsLayout->setSpacing(7);

    auto *logToolbar = new QHBoxLayout();
    logToolbar->setContentsMargins(0, 0, 0, 0);
    logToolbar->setSpacing(8);

    m_logFilterEdit = new QLineEdit(logsPage);
    m_logFilterEdit->setPlaceholderText(tr("Filter log lines for this service…"));
    m_logFilterEdit->setClearButtonEnabled(true);
    NexoidUi::addBreezeSearchIcon(m_logFilterEdit);
    connect(m_logFilterEdit, &QLineEdit::textChanged, this, &RunitServicesPanel::onLogFilterChanged);
    logToolbar->addWidget(m_logFilterEdit, 1, Qt::AlignVCenter);

    m_logWrapCheck = new QCheckBox(tr("Wrap lines"), logsPage);
    m_logWrapCheck->setChecked(false);
    connect(m_logWrapCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_logView) {
            m_logView->setLineWrapMode(checked ? QTextEdit::WidgetWidth : QTextEdit::NoWrap);
            updateDetailsTabsHeight();
        }
    });
    logToolbar->addWidget(m_logWrapCheck, 0, Qt::AlignVCenter);

    m_logReloadBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("view-refresh")), tr("Reload"), logsPage);
    connect(m_logReloadBtn, &QPushButton::clicked, this, &RunitServicesPanel::onReloadLogsClicked);
    logToolbar->addWidget(m_logReloadBtn, 0, Qt::AlignVCenter);

    m_logSudoBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-password")), tr("Load Logs (sudo)"), logsPage);
    m_logSudoBtn->setToolTip(tr("Read protected socklog / svlogd logs using sudo"));
    connect(m_logSudoBtn, &QPushButton::clicked, this, &RunitServicesPanel::onLoadLogsWithSudoClicked);
    logToolbar->addWidget(m_logSudoBtn, 0, Qt::AlignVCenter);

    m_logSaveBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("document-save")), tr("Save Log…"), logsPage);
    m_logSaveBtn->setToolTip(tr("Save the visible service logs to a file"));
    m_logSaveBtn->setEnabled(false);
    connect(m_logSaveBtn, &QPushButton::clicked, this, &RunitServicesPanel::onSaveLogsClicked);
    logToolbar->addWidget(m_logSaveBtn, 0, Qt::AlignVCenter);

    const int unifiedLogToolbarH = qMax(30, qMax(m_logFilterEdit->sizeHint().height(), m_logReloadBtn->sizeHint().height()));
    m_logFilterEdit->setFixedHeight(unifiedLogToolbarH);
    m_logReloadBtn->setFixedHeight(unifiedLogToolbarH);
    m_logSudoBtn->setFixedHeight(unifiedLogToolbarH);
    m_logSaveBtn->setFixedHeight(unifiedLogToolbarH);

    logsLayout->addLayout(logToolbar);

    m_logView = new QTextEdit(logsPage);
    m_logView->setObjectName(QStringLiteral("runitServiceLogView"));
    m_logView->setReadOnly(true);
    m_logView->setLineWrapMode(QTextEdit::NoWrap);
    m_logView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_logView->document()->setDocumentMargin(4);
    m_logView->setMinimumHeight(34);
    m_logView->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_logView->setStyleSheet(buildServiceTextViewCss(
        QStringLiteral("QTextEdit#runitServiceLogView"), baseBg, borderCol, accent, fgCol));
    logsLayout->addWidget(m_logView, 1);

    m_logFooterLabel = new NexoidUi::ElidedLabel(logsPage);
    m_logFooterLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    {
        QPalette fp = m_logFooterLabel->palette();
        fp.setColor(QPalette::WindowText, m_colors.muted);
        m_logFooterLabel->setPalette(fp);
    }
    logsLayout->addWidget(m_logFooterLabel, 0);

    m_detailsTabs->addTab(logsPage, tr("Service Logs"));

    bodyLayout->addWidget(m_detailsTabs);
    m_detailsBody->setVisible(false);
    detailsOuter->addWidget(m_detailsBody);
    layout->addWidget(m_detailsCard, 0);

    // ---- Footer action bar ----
    auto *footerRow = new QHBoxLayout();
    footerRow->setContentsMargins(0, 0, 0, 0);
    footerRow->setSpacing(8);

    m_footerCountLabel = new NexoidUi::ElidedLabel(this);
    m_footerCountLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    footerRow->addWidget(m_footerCountLabel, 1, Qt::AlignVCenter);

    m_startBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("media-playback-start")), tr("Start"), this);
    m_startBtn->setMinimumHeight(30);
    m_startBtn->setToolTip(tr("Start the selected enabled service (sudo sv up)"));
    connect(m_startBtn, &QPushButton::clicked, this, &RunitServicesPanel::onStartClicked);
    footerRow->addWidget(m_startBtn);

    m_restartBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("view-refresh")), tr("Restart"), this);
    m_restartBtn->setMinimumHeight(30);
    m_restartBtn->setToolTip(tr("Restart the selected enabled service (sudo sv restart)"));
    connect(m_restartBtn, &QPushButton::clicked, this, &RunitServicesPanel::onRestartClicked);
    footerRow->addWidget(m_restartBtn);

    m_stopBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("media-playback-stop")), tr("Stop"), this);
    m_stopBtn->setMinimumHeight(30);
    m_stopBtn->setToolTip(tr("Stop the selected running service (sudo sv down)"));
    connect(m_stopBtn, &QPushButton::clicked, this, &RunitServicesPanel::onStopClicked);
    footerRow->addWidget(m_stopBtn);

    m_enableBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("list-add")), tr("Enable"), this);
    m_enableBtn->setMinimumHeight(30);
    m_enableBtn->setToolTip(tr("Link the selected service into /var/service so runit supervises and starts it at boot"));
    connect(m_enableBtn, &QPushButton::clicked, this, &RunitServicesPanel::onEnableClicked);
    footerRow->addWidget(m_enableBtn);

    m_disableBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")), tr("Disable"), this);
    m_disableBtn->setObjectName(QStringLiteral("runitDisableBtn"));
    m_disableBtn->setMinimumHeight(30);
    m_disableBtn->setToolTip(tr("Remove the service symlink from /var/service (stops supervision and disables boot start)"));
    m_disableBtn->setStyleSheet(buildRedActionButtonCss(QStringLiteral("runitDisableBtn"), m_colors.critical, dark));
    connect(m_disableBtn, &QPushButton::clicked, this, &RunitServicesPanel::onDisableClicked);
    footerRow->addWidget(m_disableBtn);

    layout->addLayout(footerRow);

    updateStatusSummary();
    updateActionButtons();
}

void RunitServicesPanel::retranslateUi()
{
    if (m_subtitleLabel) {
        m_subtitleLabel->setText(
            tr("Manage Void Linux runit services in /etc/sv and /var/service with live /proc telemetry, conflict guards, and socklog logs."));
    }
    if (m_searchEdit) {
        m_searchEdit->setPlaceholderText(tr("Filter runit services by name, package, command, or description…"));
    }
    if (m_filterCombo) {
        const QSignalBlocker blocker(m_filterCombo);
        m_filterCombo->setItemText(0, tr("All Services"));
        m_filterCombo->setItemText(1, tr("Enabled"));
        m_filterCombo->setItemText(2, tr("Running"));
        m_filterCombo->setItemText(3, tr("Down"));
        m_filterCombo->setItemText(4, tr("Disabled"));
        m_filterCombo->setItemText(5, tr("Warnings & Issues"));
        m_filterCombo->setToolTip(tr("Filter services by startup state, live status, or detected issues"));
        m_filterCombo->updateGeometry();
    }
    if (m_refreshBtn) {
        m_refreshBtn->setText(tr("Refresh"));
        m_refreshBtn->setToolTip(tr("Rescan /etc/sv, /var/service, and /proc live telemetry without sudo"));
    }
    if (m_verifySvBtn) {
        m_verifySvBtn->setText(tr("Verify (sudo)"));
        m_verifySvBtn->setToolTip(tr("Query authoritative runit state (sv status) for all enabled services using sudo"));
    }
    if (m_emptyTitleLabel) {
        m_emptyTitleLabel->setText(tr("No matching runit services"));
    }
    if (m_emptySubLabel) {
        m_emptySubLabel->setText(tr("Adjust your search filter or click Refresh to scan /etc/sv and /var/service."));
    }
    if (m_tree) {
        m_tree->setHeaderLabels({
            tr("Service"),
            tr("Startup"),
            tr("State"),
            tr("PID"),
            tr("Uptime"),
            tr("Memory"),
            tr("Package"),
        });
        m_tree->headerItem()->setTextAlignment(kColPid, Qt::AlignRight | Qt::AlignVCenter);
        m_tree->headerItem()->setTextAlignment(kColUptime, Qt::AlignRight | Qt::AlignVCenter);
        m_tree->headerItem()->setTextAlignment(kColMemory, Qt::AlignRight | Qt::AlignVCenter);
        m_tree->setAccessibleName(tr("Void Linux runit services"));
    }
    if (m_detailsToggleText) {
        m_detailsToggleText->setText(m_detailsExpanded ? tr("Hide details") : tr("View details"));
    }
    if (m_detailsTabs) {
        m_detailsTabs->setTabText(0, tr("Overview"));
        m_detailsTabs->setTabText(1, tr("Service Logs"));
    }
    if (m_openFolderBtn) {
        m_openFolderBtn->setText(tr("Open service folder"));
        m_openFolderBtn->setToolTip(tr("Open the service definition directory inside /etc/sv in your file manager"));
    }
    if (m_reloadBtn) {
        m_reloadBtn->setText(tr("Reload (HUP)"));
        m_reloadBtn->setToolTip(tr("Send SIGHUP to reload the running service configuration without a full restart (sudo sv reload)"));
    }
    if (m_toggleDownBtn) {
        m_toggleDownBtn->setToolTip(tr("Toggle the /etc/sv/<service>/down file so runit supervises the service without auto-starting it at boot"));
    }
    if (m_removeBrokenBtn) {
        m_removeBrokenBtn->setText(tr("Remove Broken Symlink"));
        m_removeBrokenBtn->setToolTip(tr("Remove this stale broken symlink from /var/service"));
    }
    if (m_logFilterEdit) {
        m_logFilterEdit->setPlaceholderText(tr("Filter log lines for this service…"));
    }
    if (m_logWrapCheck) {
        m_logWrapCheck->setText(tr("Wrap lines"));
    }
    if (m_logReloadBtn) {
        m_logReloadBtn->setText(tr("Reload"));
    }
    if (m_logSudoBtn) {
        m_logSudoBtn->setText(tr("Load Logs (sudo)"));
        m_logSudoBtn->setToolTip(tr("Read protected socklog / svlogd logs using sudo"));
    }
    if (m_logSaveBtn) {
        m_logSaveBtn->setText(tr("Save Log…"));
        m_logSaveBtn->setToolTip(tr("Save the visible service logs to a file"));
    }
    if (m_startBtn) {
        m_startBtn->setText(tr("Start"));
        m_startBtn->setToolTip(tr("Start the selected enabled service (sudo sv up)"));
    }
    if (m_restartBtn) {
        m_restartBtn->setText(tr("Restart"));
        m_restartBtn->setToolTip(tr("Restart the selected enabled service (sudo sv restart)"));
    }
    if (m_stopBtn) {
        m_stopBtn->setText(tr("Stop"));
        m_stopBtn->setToolTip(tr("Stop the selected running service (sudo sv down)"));
    }
    if (m_enableBtn) {
        m_enableBtn->setText(tr("Enable"));
        m_enableBtn->setToolTip(tr("Link the selected service into /var/service so runit supervises and starts it at boot"));
    }
    if (m_disableBtn) {
        m_disableBtn->setText(tr("Disable"));
        m_disableBtn->setToolTip(tr("Remove the service symlink from /var/service (stops supervision and disables boot start)"));
    }

    // Re-translate dynamic service descriptions & diagnostics and repopulate labels
    for (RunitServiceInfo &s : m_services) {
        s.description = RunitServiceEngine::inferServiceDescription(s.name, s.execCommand);
    }
    RunitServiceEngine::evaluateDiagnostics(m_services);

    const QString keep = selectedService() ? selectedService()->name : QString();
    if (m_emittedLoading) {
        emit loadingStateChanged(true, tr("Scanning runit services…"));
    }
    populateTree(keep);
    updateStatusSummary();
    updateActionButtons();
    updateDetailsPanel();
    if (!m_currentLogServiceName.isEmpty()) {
        renderServiceLogs();
    }
}

void RunitServicesPanel::setBusy(bool busy)
{
    m_busy = busy;
    if (m_refreshBtn) {
        m_refreshBtn->setEnabled(!busy);
    }
    if (m_verifySvBtn) {
        m_verifySvBtn->setEnabled(!busy);
    }
    updateActionButtons();
}

void RunitServicesPanel::startScan(bool resolveXbpsOwners)
{
    if (m_busy) {
        return;
    }
    setBusy(true);
    const quint64 gen = ++m_scanGeneration;
    const QString preserve = selectedService() ? selectedService()->name : QString();
    const QHash<QString, RunitSvStatusEntry> svCache = m_svStatusCache;

    if (m_titleLabel) {
        m_titleLabel->setText(tr("Scanning runit services…"));
        NexoidUi::styleDynamicTitlePill(m_titlePill, m_titleLabel, m_colors.info);
    }
    if (m_services.isEmpty() || resolveXbpsOwners) {
        m_emittedLoading = true;
        emit loadingStateChanged(true, tr("Scanning runit services…"));
    }

    const RunitServiceEngine engineCopy = m_engine;
    QPointer<RunitServicesPanel> guard(this);
    QThread *worker = QThread::create([guard, engineCopy, gen, resolveXbpsOwners, svCache, preserve]() {
        const QVector<RunitServiceInfo> scanned = engineCopy.scanServices(resolveXbpsOwners, svCache);
        if (!guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard,
            [guard, gen, scanned, preserve]() {
                if (!guard || gen != guard->m_scanGeneration) {
                    return;
                }
                guard->m_services = scanned;
                guard->setBusy(false);
                guard->populateTree(preserve);
                guard->updateStatusSummary();
                guard->updateActionButtons();
                guard->updateDetailsPanel();
                if (guard->m_emittedLoading) {
                    guard->m_emittedLoading = false;
                    emit guard->loadingStateChanged(false, QString());
                }
            },
            Qt::QueuedConnection);
    });
    m_workerThread = worker;
    m_activeThreads.append(worker);
    connect(worker, &QThread::finished, this, [this, worker]() {
        m_activeThreads.removeAll(worker);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void RunitServicesPanel::populateTree(const QString &preserveName)
{
    if (!m_tree || !m_stack) {
        return;
    }

    const QString query = m_searchEdit ? m_searchEdit->text().trimmed().toLower() : QString();
    const QString filterKey = m_filterCombo ? m_filterCombo->currentData().toString() : QStringLiteral("all");
    const bool hideTemplates = m_hideTemplates;

    const int sortCol = m_tree->sortColumn();
    const Qt::SortOrder sortOrd = m_tree->header()->sortIndicatorOrder();

    const QSignalBlocker blocker(m_tree);
    m_tree->setUpdatesEnabled(false);
    m_tree->setSortingEnabled(false);
    m_tree->clear();

    QTreeWidgetItem *toSelect = nullptr;
    int shown = 0;

    for (const RunitServiceInfo &s : m_services) {
        if (hideTemplates && s.isTemplateOrTty && !s.hasWarningOrCriticalIssue()) {
            continue;
        }

        if (filterKey == QLatin1String("enabled") && !s.isEnabled()) {
            continue;
        }
        if (filterKey == QLatin1String("running") && s.runState != RunitRunState::Running) {
            continue;
        }
        if (filterKey == QLatin1String("down")
            && (s.runState == RunitRunState::Running || !s.isEnabled())) {
            continue;
        }
        if (filterKey == QLatin1String("disabled") && s.startup != RunitStartupState::Disabled) {
            continue;
        }
        if (filterKey == QLatin1String("issues") && !s.hasWarningOrCriticalIssue()) {
            continue;
        }

        if (!query.isEmpty()) {
            const bool match = s.name.contains(query, Qt::CaseInsensitive)
                || s.ownerPackage.contains(query, Qt::CaseInsensitive)
                || s.description.contains(query, Qt::CaseInsensitive)
                || s.execCommand.contains(query, Qt::CaseInsensitive)
                || s.aliasTarget.contains(query, Qt::CaseInsensitive);
            if (!match) {
                continue;
            }
        }

        auto *item = new ServiceTreeItem(m_tree);
        QString displayName = s.name;
        if (s.isAlias && !s.aliasTarget.isEmpty()) {
            displayName += QStringLiteral(" → %1").arg(s.aliasTarget);
        }
        item->setText(kColService, displayName);
        item->setData(kColService, kServiceNameRole, s.name);

        // Startup column
        const QString baseStartup = RunitServiceEngine::startupStateDisplayName(s.startup);
        if (s.isProtected) {
            item->setText(kColStartup,
                          m_allowProtectedServices
                              ? tr("%1 (Unprotected core)").arg(baseStartup)
                              : tr("%1 (Protected core service)").arg(baseStartup));
            item->setData(kColStartup, kProtectedStartupRole, true);
            item->setData(kColStartup, kUnprotectedCoreRole, m_allowProtectedServices);
            item->setToolTip(kColStartup, s.protectionReason);
        } else {
            item->setText(kColStartup, baseStartup);
            item->setData(kColStartup, kProtectedStartupRole, false);
            item->setData(kColStartup, kUnprotectedCoreRole, false);
            if (s.startup == RunitStartupState::BrokenSymlink) {
                item->setForeground(kColStartup, m_colors.critical);
            } else if (s.startup == RunitStartupState::Enabled) {
                item->setForeground(kColStartup, m_colors.info);
            } else if (s.startup == RunitStartupState::EnabledDown) {
                item->setForeground(kColStartup, m_colors.brandAccent);
            } else {
                item->setForeground(kColStartup, m_colors.muted);
            }
        }

        // State column
        const QString stateText = RunitServiceEngine::runStateDisplayName(s.runState);
        item->setText(kColState, stateText);
        if (s.runState == RunitRunState::Running) {
            item->setForeground(kColState, m_colors.positive);
        } else if (s.runState == RunitRunState::Down) {
            item->setForeground(kColState,
                                (s.startup == RunitStartupState::Enabled && s.verifiedBySv)
                                    ? m_colors.critical
                                    : m_colors.muted);
        } else if (s.runState == RunitRunState::Paused || s.runState == RunitRunState::Finish
                   || s.runState == RunitRunState::WantUp || s.runState == RunitRunState::WantDown) {
            item->setForeground(kColState, m_colors.brandAccent);
        } else {
            item->setForeground(kColState, m_colors.muted);
        }

        // PID column (numeric)
        item->setText(kColPid, s.pid > 0 ? QString::number(s.pid) : QStringLiteral("—"));
        item->setData(kColPid, kNumericSortRole, s.pid);
        item->setTextAlignment(kColPid, Qt::AlignRight | Qt::AlignVCenter);
        if (s.pid <= 0) {
            item->setForeground(kColPid, m_colors.muted);
        }

        // Uptime column (numeric)
        item->setText(kColUptime, RunitServiceEngine::formatUptime(s.uptimeSeconds));
        item->setData(kColUptime, kNumericSortRole, s.uptimeSeconds);
        item->setTextAlignment(kColUptime, Qt::AlignRight | Qt::AlignVCenter);
        if (s.uptimeSeconds < 0) {
            item->setForeground(kColUptime, m_colors.muted);
        }

        // Memory column (numeric)
        item->setText(kColMemory, RunitServiceEngine::formatMemoryBytes(s.memoryBytes));
        item->setData(kColMemory, kNumericSortRole, s.memoryBytes);
        item->setTextAlignment(kColMemory, Qt::AlignRight | Qt::AlignVCenter);
        if (s.memoryBytes < 0) {
            item->setForeground(kColMemory, m_colors.muted);
        }

        // Package column
        if (!s.ownerPackage.isEmpty()) {
            item->setText(kColPackage, s.ownerPackage);
        } else {
            item->setText(kColPackage, tr("Custom"));
            item->setForeground(kColPackage, m_colors.muted);
        }

        // Rich tooltip on Service column (single-newline clean formatting)
        QStringList tipLines;
        tipLines << s.name;
        if (!s.description.isEmpty()) {
            tipLines << s.description;
        }
        tipLines << tr("Path: %1").arg(s.svPath);
        if (s.isProtected && !s.protectionReason.isEmpty()) {
            tipLines << tr("Protected: %1").arg(s.protectionReason);
        }
        for (const RunitServiceIssue &issue : s.issues) {
            tipLines << tr("Alert: %1").arg(issue.title);
        }
        item->setToolTip(kColService, tipLines.join(QLatin1Char('\n')));

        if (!preserveName.isEmpty() && s.name == preserveName) {
            toSelect = item;
        }
        ++shown;
    }

    m_tree->setSortingEnabled(true);
    m_tree->sortByColumn(sortCol >= 0 ? sortCol : kColService, sortOrd);
    m_tree->setUpdatesEnabled(true);

    m_stack->setCurrentIndex(shown > 0 ? kTreePage : kEmptyPage);
    if (toSelect) {
        m_tree->setCurrentItem(toSelect);
    } else if (m_tree->topLevelItemCount() > 0) {
        m_tree->setCurrentItem(m_tree->topLevelItem(0));
    }

    if (m_footerCountLabel) {
        m_footerCountLabel->setText(
            tr("Showing %1 of %2 services%3")
                .arg(shown)
                .arg(m_services.size())
                .arg(m_hasEverVerifiedSv ? tr(" · Verified via sv status") : tr(" · Live /proc view")));
    }
}

void RunitServicesPanel::updateStatusSummary()
{
    int running = 0;
    int enabled = 0;
    int disabled = 0;
    int warnings = 0;
    int criticals = 0;

    for (const RunitServiceInfo &s : m_services) {
        if (s.isEnabled()) {
            ++enabled;
        } else if (s.startup == RunitStartupState::Disabled) {
            ++disabled;
        }
        if (s.runState == RunitRunState::Running) {
            ++running;
        }
        for (const RunitServiceIssue &i : s.issues) {
            if (i.severity == RunitIssueSeverity::Critical) {
                ++criticals;
            } else if (i.severity == RunitIssueSeverity::Warning) {
                ++warnings;
            }
        }
    }

    if (m_pillRunning) {
        m_pillRunning->setText(tr("%1 running").arg(running));
        m_pillRunning->setVisible(running > 0);
    }
    if (m_pillEnabled) {
        m_pillEnabled->setText(tr("%1 enabled").arg(enabled));
        m_pillEnabled->setVisible(enabled > 0);
    }
    if (m_pillDisabled) {
        m_pillDisabled->setText(tr("%1 disabled").arg(disabled));
        m_pillDisabled->setVisible(disabled > 0);
    }

    const int totalAlerts = criticals + warnings;
    if (m_pillAlerts) {
        m_pillAlerts->setVisible(totalAlerts > 0);
        if (totalAlerts > 0) {
            m_pillAlerts->setText(totalAlerts == 1 ? tr("1 alert") : tr("%1 alerts").arg(totalAlerts));
            NexoidUi::styleSummaryPill(m_pillAlerts, criticals > 0 ? m_colors.critical : m_colors.brandAccent);
        }
    }
    emit alertsCountChanged(totalAlerts);

    if (!m_titleLabel || !m_titlePill) {
        return;
    }
    if (m_services.isEmpty()) {
        m_titleLabel->setText(tr("runit Services"));
        NexoidUi::styleDynamicTitlePill(m_titlePill, m_titleLabel, m_colors.info);
    } else if (criticals > 0) {
        m_titleLabel->setText(tr("runit Services · %1 critical").arg(criticals));
        NexoidUi::styleDynamicTitlePill(m_titlePill, m_titleLabel, m_colors.critical);
    } else if (warnings > 0) {
        m_titleLabel->setText(tr("runit Services · %1 warning(s)").arg(warnings));
        NexoidUi::styleDynamicTitlePill(m_titlePill, m_titleLabel, m_colors.brandAccent);
    } else {
        m_titleLabel->setText(tr("Active services: %1").arg(running));
        NexoidUi::styleDynamicTitlePill(m_titlePill, m_titleLabel, m_colors.positive);
    }
}

const RunitServiceInfo *RunitServicesPanel::selectedService() const
{
    if (!m_tree) {
        return nullptr;
    }
    QTreeWidgetItem *cur = m_tree->currentItem();
    if (!cur) {
        return nullptr;
    }
    const QString name = cur->data(kColService, kServiceNameRole).toString();
    for (const RunitServiceInfo &s : m_services) {
        if (s.name == name) {
            return &s;
        }
    }
    return nullptr;
}

QStringList RunitServicesPanel::enabledServiceNames() const
{
    QStringList names;
    for (const RunitServiceInfo &s : m_services) {
        if (s.isEnabled()) {
            names.append(s.name);
        }
    }
    return names;
}

void RunitServicesPanel::updateActionButtons()
{
    const RunitServiceInfo *svc = selectedService();
    const bool ok = (svc != nullptr && !m_busy);
    const bool enabled = ok && svc->isEnabled();
    const bool broken = ok && svc->startup == RunitStartupState::BrokenSymlink;
    const bool disabled = ok && svc->startup == RunitStartupState::Disabled;
    const bool running = enabled && svc->runState == RunitRunState::Running;
    const bool blockProtectedStop = ok && svc->isProtected && !m_allowProtectedServices;

    if (m_startBtn) {
        m_startBtn->setEnabled(enabled && !running);
    }
    if (m_restartBtn) {
        m_restartBtn->setEnabled(enabled && !blockProtectedStop);
    }
    if (m_stopBtn) {
        m_stopBtn->setEnabled(enabled && (running || svc->runState == RunitRunState::Unknown) && !blockProtectedStop);
    }
    if (m_enableBtn) {
        m_enableBtn->setEnabled(disabled && !svc->isAlias && svc->hasRunScript);
    }
    if (m_disableBtn) {
        m_disableBtn->setEnabled((enabled && !blockProtectedStop) || broken);
        m_disableBtn->setText(broken ? tr("Remove Link") : tr("Disable"));
    }
    if (m_reloadBtn) {
        m_reloadBtn->setEnabled(enabled && running && !blockProtectedStop);
    }
    if (m_toggleDownBtn) {
        const bool canToggleDown = ok && !broken && !svc->isAlias && svc->hasRunScript
            && (!blockProtectedStop || svc->hasDownFile);
        m_toggleDownBtn->setEnabled(canToggleDown);
        m_toggleDownBtn->setText((svc && svc->hasDownFile)
                                     ? tr("Restore Auto-Start")
                                     : tr("Set Manual Start (down)"));
    }
    if (m_removeBrokenBtn) {
        m_removeBrokenBtn->setVisible(broken);
        m_removeBrokenBtn->setEnabled(broken);
    }
}

void RunitServicesPanel::updateDetailsPanel()
{
    const RunitServiceInfo *svc = selectedService();
    if (!svc) {
        if (m_detailsSummaryLabel) {
            m_detailsSummaryLabel->setText(tr("Select a service to inspect its scripts, status, and logs."));
        }
        if (m_detailMetaLabel) {
            m_detailMetaLabel->clear();
        }
        if (m_detailDefBox) {
            m_detailDefBox->setVisible(false);
        }
        if (m_detailLiveBox) {
            m_detailLiveBox->setVisible(false);
        }
        if (m_detailProtectedBox) {
            m_detailProtectedBox->setVisible(false);
        }
        if (m_detailIssuesLabel) {
            m_detailIssuesLabel->setVisible(false);
        }
        if (m_openFolderBtn) {
            m_openFolderBtn->setEnabled(false);
        }
        return;
    }

    if (m_detailsSummaryLabel) {
        QString sum = svc->name;
        if (!svc->svPath.isEmpty()) {
            sum += QStringLiteral(" · ") + svc->svPath;
        }
        if (!svc->description.isEmpty()) {
            sum += QStringLiteral(" · ") + svc->description;
        }
        m_detailsSummaryLabel->setText(sum);
    }

    if (!m_detailsExpanded) {
        return;
    }

    // Title line: service name + description
    if (m_detailMetaLabel) {
        m_detailMetaLabel->setText(
            QStringLiteral("<b>%1</b> — %2").arg(svc->name.toHtmlEscaped(), svc->description.toHtmlEscaped()));
    }

    // Box 1: Definition / Link / Files (neutral Breeze slate card)
    QStringList flags;
    if (svc->hasRunScript) flags << QStringLiteral("run");
    if (svc->hasFinishScript) flags << QStringLiteral("finish");
    if (svc->hasCheckScript) flags << QStringLiteral("check");
    if (svc->hasConfFile) flags << QStringLiteral("conf");
    if (svc->hasLogService) flags << QStringLiteral("log/run");
    if (svc->hasDownFile) flags << QStringLiteral("down");

    QString pathLine = tr("Definition: %1").arg(svc->svPath);
    if (!svc->servicePath.isEmpty()) {
        pathLine += QStringLiteral(" · ") + tr("Link: %1").arg(svc->servicePath);
    }
    if (!flags.isEmpty()) {
        pathLine += QStringLiteral(" · ") + tr("Files: %1").arg(flags.join(QStringLiteral(", ")));
    }
    if (m_detailDefBox && m_detailDefLabel) {
        m_detailDefBox->setVisible(true);
        m_detailDefLabel->setText(pathLine);
    }

    // Box 2: Live /proc or sv status telemetry (semantic color matching live state)
    QString liveText;
    if (!svc->statusDetail.isEmpty()) {
        liveText = tr("sv status: %1").arg(svc->statusDetail);
    } else if (svc->runsvPid > 0) {
        liveText = tr("Live /proc: runsv PID %1 · daemon PID %2 · %3")
                       .arg(svc->runsvPid)
                       .arg(svc->pid > 0 ? QString::number(svc->pid) : QStringLiteral("—"))
                       .arg(RunitServiceEngine::formatMemoryBytes(svc->memoryBytes));
    }
    if (m_detailLiveBox && m_detailLiveLabel) {
        const bool showLive = !liveText.isEmpty();
        m_detailLiveBox->setVisible(showLive);
        if (showLive) {
            const bool dark = palette().color(QPalette::Window).lightness() < 128;
            QColor boxCol = m_colors.muted;
            QString textCol = palette().color(QPalette::WindowText).name();
            QString iconName = QStringLiteral("preferences-system-services");

            if (svc->runState == RunitRunState::Running) {
                boxCol = m_colors.positive;
                textCol = dark ? QStringLiteral("#5ee298") : QStringLiteral("#1c7d47");
                iconName = QStringLiteral("dialog-ok-apply");
            } else if (svc->runState == RunitRunState::Down
                       && svc->startup == RunitStartupState::Enabled && svc->verifiedBySv) {
                boxCol = m_colors.critical;
                textCol = dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d");
                iconName = QStringLiteral("dialog-error");
            } else if (svc->runState == RunitRunState::Paused || svc->runState == RunitRunState::Finish
                       || svc->runState == RunitRunState::WantUp || svc->runState == RunitRunState::WantDown) {
                boxCol = m_colors.brandAccent;
                textCol = dark ? QStringLiteral("#ffd166") : QStringLiteral("#9c5d00");
                iconName = QStringLiteral("dialog-warning");
            } else {
                boxCol = m_colors.muted;
                textCol = m_colors.muted.name();
                iconName = QStringLiteral("media-playback-stop");
            }

            m_detailLiveBox->setStyleSheet(
                QStringLiteral("QFrame#runitLiveBox {"
                               " background-color: rgba(%1, %2, %3, 34);"
                               " border: 1px solid rgba(%1, %2, %3, 155);"
                               " border-radius: 5px; }")
                    .arg(boxCol.red())
                    .arg(boxCol.green())
                    .arg(boxCol.blue()));
            m_detailLiveLabel->setStyleSheet(
                QStringLiteral("QLabel { color: %1; background: transparent; }").arg(textCol));
            if (m_detailLiveIcon) {
                m_detailLiveIcon->setPixmap(
                    QIcon::fromTheme(iconName).pixmap(QSize(15, 15), devicePixelRatioF()));
            }
            m_detailLiveLabel->setText(liveText);
        }
    }

    // Protected core service framed box (blue when protected, red when Danger Zone override is active)
    const bool showProt = svc->isProtected && !svc->protectionReason.isEmpty();
    if (m_detailProtectedBox && m_detailProtectedLabel) {
        m_detailProtectedBox->setVisible(showProt);
        if (showProt) {
            const bool dark = palette().color(QPalette::Window).lightness() < 128;
            const QColor &boxCol = m_allowProtectedServices ? m_colors.critical : m_colors.info;
            const QString textCol = m_allowProtectedServices
                ? (dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d"))
                : (dark ? QStringLiteral("#7cd4ff") : QStringLiteral("#14669c"));
            m_detailProtectedBox->setStyleSheet(
                QStringLiteral("QFrame#runitProtectedBox {"
                               " background-color: rgba(%1, %2, %3, 38);"
                               " border: 1px solid rgba(%1, %2, %3, 165);"
                               " border-radius: 5px; }")
                    .arg(boxCol.red())
                    .arg(boxCol.green())
                    .arg(boxCol.blue()));
            m_detailProtectedLabel->setStyleSheet(
                QStringLiteral("QLabel { color: %1; background: transparent; }").arg(textCol));
            if (m_detailProtectedIcon) {
                const QString iconName = m_allowProtectedServices
                    ? QStringLiteral("object-unlocked")
                    : QStringLiteral("object-locked");
                m_detailProtectedIcon->setPixmap(
                    QIcon::fromTheme(iconName).pixmap(QSize(15, 15), devicePixelRatioF()));
            }
            const QString prefix = m_allowProtectedServices
                ? tr("Unprotected core")
                : tr("Protected core service");
            m_detailProtectedLabel->setText(
                QStringLiteral("%1 · %2").arg(prefix, svc->protectionReason));
        }
    }

    // Diagnostic issues (warnings / criticals)
    QStringList alertHtml;
    for (const RunitServiceIssue &issue : svc->issues) {
        const QString col = (issue.severity == RunitIssueSeverity::Critical)
            ? m_colors.critical.name()
            : m_colors.brandAccent.name();
        alertHtml << QStringLiteral("<span style='color:%1;'><b>%2:</b> %3</span>")
                         .arg(col, issue.title.toHtmlEscaped(), issue.detail.toHtmlEscaped());
    }
    if (m_detailIssuesLabel) {
        m_detailIssuesLabel->setVisible(!alertHtml.isEmpty());
        m_detailIssuesLabel->setText(alertHtml.join(QStringLiteral("<br>")));
    }

    const QString inspectPath = (svc->isAlias && !svc->symlinkTarget.isEmpty())
        ? svc->symlinkTarget
        : svc->svPath;
    if (m_openFolderBtn) {
        m_openFolderBtn->setEnabled(QFileInfo::exists(inspectPath));
    }

    updateDetailsTabsHeight();

    if (m_detailsTabs && m_detailsTabs->currentIndex() == 1 && m_currentLogServiceName != svc->name) {
        loadLogsForCurrentService(false);
    }
}

void RunitServicesPanel::updateDetailsTabsHeight()
{
    if (!m_detailsTabs) {
        return;
    }
    const QTabBar *tb = m_detailsTabs->tabBar();
    const int tabH = tb ? qMax(tb->height(), tb->sizeHint().height()) : 32;
    const QMargins tabMargins = m_detailsTabs->contentsMargins();
    const int paneFrameH = tabMargins.top() + tabMargins.bottom() + 4;
    const int rawW = m_detailsTabs->width() > 200 ? m_detailsTabs->width() : (width() > 200 ? width() - 56 : 960);

    if (m_detailsTabs->currentIndex() == 1) {
        const int logAvailW = qMax(240, rawW - 38);
        int desiredLogH = 34;
        if (m_logView && m_logView->document()) {
            const QFontMetrics fm(m_logView->font());
            const qreal docMargin = m_logView->document()->documentMargin();
            const int verticalChrome = static_cast<int>(std::ceil(docMargin * 2.0)) + 8; // 2*docMargin + 4 padding + 2 border + 2 slack
            const bool wrapped = (m_logView->lineWrapMode() == QTextEdit::WidgetWidth);
            if (wrapped) {
                m_logView->document()->setTextWidth(logAvailW);
                const int docH = static_cast<int>(std::ceil(m_logView->document()->size().height()));
                desiredLogH = docH + 8;
            } else {
                const int lineCount = qMax(1, m_logView->document()->blockCount());
                int maxLinePx = 0;
                for (QTextBlock blk = m_logView->document()->begin(); blk.isValid(); blk = blk.next()) {
                    maxLinePx = qMax(maxLinePx, fm.horizontalAdvance(blk.text()));
                }
                const int hScrollExtra = (maxLinePx + static_cast<int>(docMargin * 2) > logAvailW) ? 9 : 0;
                const int textH = (lineCount - 1) * fm.lineSpacing() + fm.height();
                desiredLogH = textH + verticalChrome + hScrollExtra;
            }
        }
        const int maxLogH = qBound(160, static_cast<int>(height() * 0.36), 300);
        const int logViewH = qBound(34, desiredLogH, maxLogH);
        const int toolbarH = m_logFilterEdit
            ? qMax(30, qMax(m_logFilterEdit->height(), m_logFilterEdit->sizeHint().height()))
            : 30;
        const int footerH = m_logFooterLabel ? qMax(18, m_logFooterLabel->sizeHint().height()) : 18;
        int totalH = tabH + paneFrameH + 20 + toolbarH + 7 + logViewH + 7 + footerH;
        if (height() > 360) {
            totalH = qMin(totalH, qMax(180, height() - 290));
        }
        m_detailsTabs->setFixedHeight(totalH);
        return;
    }

    const int availW = qMax(240, rawW - 28);

    int contentH = 20; // 10 px top + 10 px bottom margins on scriptsLayout
    const int boxLabelW = qMax(180, availW - 46);
    if (m_detailMetaLabel && !m_detailMetaLabel->text().isEmpty()) {
        m_detailMetaLabel->ensurePolished();
        const int mh = m_detailMetaLabel->heightForWidth(availW);
        contentH += (mh > 0 ? mh : m_detailMetaLabel->sizeHint().height());
    }
    if (m_detailDefBox && m_detailDefBox->isVisible() && m_detailDefLabel) {
        m_detailDefLabel->ensurePolished();
        const int dh = m_detailDefLabel->heightForWidth(boxLabelW);
        contentH += 6 + qMax(18, dh > 0 ? dh : m_detailDefLabel->sizeHint().height()) + 14;
    }
    if (m_detailLiveBox && m_detailLiveBox->isVisible() && m_detailLiveLabel) {
        m_detailLiveLabel->ensurePolished();
        const int lh = m_detailLiveLabel->heightForWidth(boxLabelW);
        contentH += 6 + qMax(18, lh > 0 ? lh : m_detailLiveLabel->sizeHint().height()) + 14;
    }
    if (m_detailProtectedBox && m_detailProtectedBox->isVisible() && m_detailProtectedLabel) {
        m_detailProtectedLabel->ensurePolished();
        const int ph = m_detailProtectedLabel->heightForWidth(boxLabelW);
        contentH += 6 + qMax(18, ph > 0 ? ph : m_detailProtectedLabel->sizeHint().height()) + 14;
    }
    if (m_detailIssuesLabel && m_detailIssuesLabel->isVisible()) {
        m_detailIssuesLabel->ensurePolished();
        const int ih = m_detailIssuesLabel->heightForWidth(availW);
        contentH += 6 + (ih > 0 ? ih : m_detailIssuesLabel->sizeHint().height());
    }
    const int btnH = m_openFolderBtn ? qMax(30, m_openFolderBtn->sizeHint().height()) : 30;
    contentH += 8 + btnH; // 6 px layout spacing + 2 px toolbar top margin + button row

    m_detailsTabs->setFixedHeight(qBound(120, tabH + paneFrameH + contentH + 6, 420));
}

void RunitServicesPanel::collapseDetails()
{
    if (!m_detailsExpanded) {
        return;
    }
    m_detailsExpanded = false;
    if (m_detailsBody) {
        m_detailsBody->setVisible(false);
    }
    setArrowIcon(m_detailsToggleIcon, false);
    if (m_detailsToggleText) {
        m_detailsToggleText->setText(tr("View details"));
    }
}

void RunitServicesPanel::onDetailsToggleClicked()
{
    m_detailsExpanded = !m_detailsExpanded;
    if (m_detailsBody) {
        m_detailsBody->setVisible(m_detailsExpanded);
    }
    setArrowIcon(m_detailsToggleIcon, m_detailsExpanded);
    if (m_detailsToggleText) {
        m_detailsToggleText->setText(m_detailsExpanded ? tr("Hide details") : tr("View details"));
    }
    if (m_detailsExpanded) {
        updateDetailsPanel();
        QPointer<RunitServicesPanel> guard(this);
        QTimer::singleShot(0, this, [guard]() {
            if (guard && guard->m_detailsExpanded) {
                guard->updateDetailsTabsHeight();
            }
        });
    }
}

void RunitServicesPanel::loadLogsForCurrentService(bool withSudo)
{
    const RunitServiceInfo *svc = selectedService();
    if (!svc) {
        return;
    }

    QString password;
    if (withSudo) {
        bool accepted = false;
        emit sudoPasswordRequested(tr("to read system logs for service '%1'").arg(svc->name), &password, &accepted);
        if (!accepted) {
            return;
        }
    }

    const RunitServiceInfo svcCopy = *svc;
    const quint64 gen = ++m_logGeneration;
    m_currentLogServiceName = svcCopy.name;

    if (m_logView) {
        m_logView->setPlainText(tr("Loading logs for %1…").arg(svcCopy.name));
    }
    if (m_logFooterLabel) {
        m_logFooterLabel->setText(tr("Reading socklog / svlogd…"));
    }
    if (m_logSaveBtn) {
        m_logSaveBtn->setEnabled(false);
    }
    updateDetailsTabsHeight();

    const RunitServiceEngine engineCopy = m_engine;
    QPointer<RunitServicesPanel> guard(this);
    QThread *worker = QThread::create([guard, engineCopy, gen, svcCopy, password = std::move(password)]() mutable {
        const RunitLogResult res = engineCopy.readServiceLogs(svcCopy, 300, password);
        password.fill(QLatin1Char('\0'));
        if (!guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard,
            [guard, gen, res]() {
                if (!guard || gen != guard->m_logGeneration) {
                    return;
                }
                guard->m_currentLogSource = res.sourcePath;
                guard->m_currentLogError = res.error;
                guard->m_currentLogPermDenied = res.permissionDenied;
                guard->m_currentLogLines = res.lines;
                guard->renderServiceLogs();
            },
            Qt::QueuedConnection);
    });
    m_logThread = worker;
    m_activeThreads.append(worker);
    connect(worker, &QThread::finished, this, [this, worker]() {
        m_activeThreads.removeAll(worker);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void RunitServicesPanel::renderServiceLogs()
{
    if (!m_logView) {
        return;
    }
    const QString query = m_logFilterEdit ? m_logFilterEdit->text().trimmed() : QString();

    if (m_logSudoBtn) {
        QFont f = m_logSudoBtn->font();
        f.setBold(m_currentLogPermDenied);
        m_logSudoBtn->setFont(f);
    }

    if (m_currentLogLines.isEmpty()) {
        m_logView->setPlainText(m_currentLogError.isEmpty()
                                    ? tr("No recent log entries found.")
                                    : m_currentLogError);
        if (m_logFooterLabel) {
            const QString footerText = m_currentLogSource.isEmpty()
                ? tr("No log source available")
                : tr("Source: %1").arg(m_currentLogSource);
            m_logFooterLabel->setText(footerText);
            m_logFooterLabel->setToolTip(footerText);
        }
        if (m_logSaveBtn) {
            m_logSaveBtn->setEnabled(false);
        }
        updateDetailsTabsHeight();
        return;
    }

    QStringList filtered;
    filtered.reserve(m_currentLogLines.size());
    for (const QString &ln : m_currentLogLines) {
        if (query.isEmpty() || ln.contains(query, Qt::CaseInsensitive)) {
            filtered.append(ln);
        }
    }

    m_logView->setUpdatesEnabled(false);
    m_logView->setPlainText(filtered.join(QLatin1Char('\n')));
    m_logView->setUpdatesEnabled(true);

    if (m_logSaveBtn) {
        m_logSaveBtn->setEnabled(!filtered.isEmpty());
    }
    if (m_logFooterLabel) {
        const QString footerText = tr("Showing %1 of %2 log lines · Source: %3")
                                       .arg(filtered.size())
                                       .arg(m_currentLogLines.size())
                                       .arg(m_currentLogSource);
        m_logFooterLabel->setText(footerText);
        m_logFooterLabel->setToolTip(footerText);
    }
    updateDetailsTabsHeight();
    QPointer<RunitServicesPanel> guard(this);
    QTimer::singleShot(0, this, [guard]() {
        if (guard && guard->m_logView) {
            if (QScrollBar *sb = guard->m_logView->verticalScrollBar()) {
                sb->setValue(sb->maximum());
            }
        }
    });
}

bool RunitServicesPanel::confirmActionDialog(RunitAction action,
                                             const RunitServiceInfo &svc,
                                             const QVector<RunitServiceIssue> &extraWarnings)
{
    const bool isRoutineSafe = (action == RunitAction::Start
                                || action == RunitAction::Restart
                                || action == RunitAction::Reload)
        && !svc.isProtected
        && extraWarnings.isEmpty();
    if (m_skipConfirmDialogs && isRoutineSafe) {
        return true;
    }

    QDialog dialog(window() ? window() : this);
    NexoidUi::configureFixedDialogChrome(dialog);
    dialog.setModal(true);
    dialog.setWindowIcon(window() ? window()->windowIcon() : windowIcon());
    dialog.setWindowTitle(tr("%1 Service — %2").arg(RunitServiceEngine::actionDisplayName(action), svc.name));

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString baseBg = palette().color(QPalette::Base).name();
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");

    constexpr int kDlgWidth = 580;
    constexpr int kContentW = kDlgWidth - 28;

    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(14, 12, 14, 12);
    outer->setSpacing(10);

    const bool isDestructive = (action == RunitAction::Disable
                                || action == RunitAction::Stop
                                || action == RunitAction::RemoveBrokenSymlink);
    const bool hasAlerts = !extraWarnings.isEmpty() || svc.isProtected;

    // Header row: 40x40 flush-left top-aligned icon + title + subtitle
    auto *headerRow = new QHBoxLayout();
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(10);

    auto *iconLbl = new QLabel(&dialog);
    iconLbl->setFixedSize(40, 40);
    const QString iconName = (svc.isProtected || isDestructive || hasAlerts)
        ? QStringLiteral("dialog-warning")
        : QStringLiteral("dialog-information");
    iconLbl->setPixmap(QIcon::fromTheme(iconName).pixmap(QSize(40, 40), dialog.devicePixelRatioF()));
    headerRow->addWidget(iconLbl, 0, Qt::AlignTop);

    auto *titleCol = new QVBoxLayout();
    titleCol->setContentsMargins(0, 0, 0, 0);
    titleCol->setSpacing(2);

    auto *titleLbl = new QLabel(
        tr("%1 runit service '%2'?").arg(RunitServiceEngine::actionDisplayName(action), svc.name),
        &dialog);
    QFont tf = titleLbl->font();
    tf.setPointSizeF(tf.pointSizeF() + 1.5);
    tf.setBold(true);
    titleLbl->setFont(tf);
    const QColor titleColAccent = (isDestructive || svc.isProtected) ? m_colors.critical : m_colors.info;
    titleLbl->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(titleColAccent.name()));
    NexoidUi::fixWrappedLabelHeight(titleLbl, kContentW - 50);
    titleCol->addWidget(titleLbl, 0, Qt::AlignLeft);

    auto *subLbl = new QLabel(
        svc.description.isEmpty() ? svc.svPath : svc.description,
        &dialog);
    subLbl->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));
    NexoidUi::fixWrappedLabelHeight(subLbl, kContentW - 50);
    titleCol->addWidget(subLbl, 0, Qt::AlignLeft);

    headerRow->addLayout(titleCol);
    headerRow->addStretch(1);
    outer->addLayout(headerRow);

    // Command preview box
    auto *cmdCard = new QFrame(&dialog);
    cmdCard->setObjectName(QStringLiteral("svcCmdPreviewCard"));
    cmdCard->setStyleSheet(
        QStringLiteral("QFrame#svcCmdPreviewCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(baseBg, borderCol));
    auto *cmdLayout = new QVBoxLayout(cmdCard);
    cmdLayout->setContentsMargins(10, 8, 10, 8);
    cmdLayout->setSpacing(4);

    auto *cmdHint = new QLabel(tr("Command to execute:"), cmdCard);
    cmdHint->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));
    cmdLayout->addWidget(cmdHint);

    const QString cliCmd = RunitServiceEngine::buildCliPreview(action, svc.name, m_engine.svDir(), m_engine.serviceDir());
    auto *cmdText = new QLabel(cliCmd, cmdCard);
    cmdText->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    cmdText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    cmdText->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
    NexoidUi::fixWrappedLabelHeight(cmdText, kContentW - 22);
    cmdLayout->addWidget(cmdText);

    outer->addWidget(cmdCard);

    if (svc.isProtected
        && (action == RunitAction::Stop || action == RunitAction::Disable
            || action == RunitAction::Restart || action == RunitAction::SetDownFlag)) {
        auto *protLbl = new QLabel(
            tr("Warning: %1").arg(svc.protectionReason),
            &dialog);
        protLbl->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(m_colors.critical.name()));
        QFont pf = protLbl->font();
        pf.setBold(true);
        protLbl->setFont(pf);
        NexoidUi::fixWrappedLabelHeight(protLbl, kContentW);
        outer->addWidget(protLbl);
    }

    for (const RunitServiceIssue &w : extraWarnings) {
        auto *wLbl = new QLabel(
            tr("Caution: %1 — %2").arg(w.title, w.detail),
            &dialog);
        const QColor col = (w.severity == RunitIssueSeverity::Critical) ? m_colors.critical : m_colors.brandAccent;
        wLbl->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(col.name()));
        NexoidUi::fixWrappedLabelHeight(wLbl, kContentW);
        outer->addWidget(wLbl);
    }

    // Pinned footer buttons
    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 4, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dialog);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    btnRow->addWidget(cancelBtn);

    auto *okBtn = new QPushButton(
        QIcon::fromTheme(isDestructive ? QStringLiteral("edit-delete") : QStringLiteral("dialog-ok-apply")),
        RunitServiceEngine::actionDisplayName(action),
        &dialog);
    okBtn->setIconSize(QSize(16, 16));
    okBtn->setMinimumHeight(30);
    if (isDestructive || svc.isProtected) {
        okBtn->setObjectName(QStringLiteral("runitConfirmDangerBtn"));
        okBtn->setStyleSheet(buildRedActionButtonCss(QStringLiteral("runitConfirmDangerBtn"), m_colors.critical, dark));
        cancelBtn->setDefault(true);
    } else {
        okBtn->setDefault(true);
    }
    connect(okBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    btnRow->addWidget(okBtn);
    outer->addLayout(btnRow);

    dialog.setFixedWidth(kDlgWidth);
    dialog.adjustSize();
    dialog.setFixedSize(dialog.sizeHint());

    UiSound::play(hasAlerts || isDestructive ? UiSound::Cue::Warning : UiSound::Cue::Question);
    return dialog.exec() == QDialog::Accepted;
}

void RunitServicesPanel::runServiceAction(RunitAction action)
{
    if (m_busy) {
        return;
    }
    const RunitServiceInfo *svcPtr = selectedService();
    if (!svcPtr) {
        return;
    }
    const RunitServiceInfo svc = *svcPtr;

    if (svc.isProtected
        && !m_allowProtectedServices
        && (action == RunitAction::Stop || action == RunitAction::Disable
            || action == RunitAction::Restart || action == RunitAction::Reload
            || action == RunitAction::SetDownFlag)) {
        UiSound::play(UiSound::Cue::Warning);
        emit statusBannerRequested(
            KMessageWidget::Warning,
            tr("'%1' is a protected core service (%2). Enable 'Allow modifying protected core runit services' in Settings → Danger Zone to override.")
                .arg(svc.name, svc.protectionReason),
            true);
        return;
    }

    QVector<RunitServiceIssue> warnings;
    if (action == RunitAction::Enable) {
        warnings = RunitServiceEngine::previewEnableConflicts(svc.name, m_services);
    }

    if (!confirmActionDialog(action, svc, warnings)) {
        return;
    }

    QString password;
    bool accepted = false;
    emit sudoPasswordRequested(
        tr("to %1 runit service '%2'").arg(RunitServiceEngine::actionDisplayName(action).toLower(), svc.name),
        &password,
        &accepted);
    if (!accepted) {
        return;
    }

    setBusy(true);
    const quint64 gen = ++m_scanGeneration;
    const QStringList enabledList = enabledServiceNames();

    const RunitServiceEngine engineCopy = m_engine;
    QPointer<RunitServicesPanel> guard(this);
    QThread *worker = QThread::create([guard, engineCopy, gen, action, svc, password = std::move(password), enabledList]() mutable {
        const RunitActionResult actRes = engineCopy.executeAction(action, svc.name, password, enabledList);
        password.fill(QLatin1Char('\0'));
        if (!guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard,
            [guard, gen, action, svc, actRes]() {
                if (!guard || gen != guard->m_scanGeneration) {
                    return;
                }
                if (!actRes.refreshedStatuses.isEmpty()) {
                    guard->m_svStatusCache = actRes.refreshedStatuses;
                    guard->m_hasEverVerifiedSv = true;
                } else if (action == RunitAction::Disable || action == RunitAction::RemoveBrokenSymlink) {
                    guard->m_svStatusCache.remove(svc.name);
                }

                guard->setBusy(false);

                if (actRes.success) {
                    UiSound::play(UiSound::Cue::Success);
                    emit guard->statusBannerRequested(KMessageWidget::Positive, actRes.summary, true);
                    emit guard->activityLogRequested(kLogLevelSuccess, QStringLiteral("SERVICES"), actRes.summary);
                    emit guard->notificationRequested(RunitServicesPanel::tr("runit Service Updated"), actRes.summary);
                } else {
                    UiSound::play(UiSound::Cue::Error);
                    emit guard->statusBannerRequested(KMessageWidget::Error, actRes.summary, true);
                    emit guard->activityLogRequested(kLogLevelError, QStringLiteral("SERVICES"), actRes.summary);
                }

                guard->startScan(false);
            },
            Qt::QueuedConnection);
    });
    m_workerThread = worker;
    m_activeThreads.append(worker);
    connect(worker, &QThread::finished, this, [this, worker]() {
        m_activeThreads.removeAll(worker);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void RunitServicesPanel::onRefreshClicked()
{
    startScan(true);
}

void RunitServicesPanel::onVerifySvStatusClicked()
{
    if (m_busy) {
        return;
    }
    const QStringList enabled = enabledServiceNames();
    if (enabled.isEmpty()) {
        emit statusBannerRequested(KMessageWidget::Information,
                                   tr("No enabled services were found in %1.").arg(m_engine.serviceDir()),
                                   true);
        return;
    }

    QString password;
    bool accepted = false;
    emit sudoPasswordRequested(tr("to verify live status (sv status) of enabled runit services"), &password, &accepted);
    if (!accepted) {
        return;
    }

    setBusy(true);
    const quint64 gen = ++m_scanGeneration;

    const RunitServiceEngine engineCopy = m_engine;
    QPointer<RunitServicesPanel> guard(this);
    QThread *worker = QThread::create([guard, engineCopy, gen, enabled, password = std::move(password)]() mutable {
        const RunitActionResult res = engineCopy.queryLiveSvStatus(enabled, password);
        password.fill(QLatin1Char('\0'));
        if (!guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard,
            [guard, gen, res]() {
                if (!guard || gen != guard->m_scanGeneration) {
                    return;
                }
                guard->setBusy(false);
                if (res.success) {
                    guard->m_svStatusCache = res.refreshedStatuses;
                    guard->m_hasEverVerifiedSv = true;
                    UiSound::play(UiSound::Cue::Success);
                    emit guard->statusBannerRequested(KMessageWidget::Positive, res.summary, true);
                    emit guard->activityLogRequested(kLogLevelInfo, QStringLiteral("SERVICES"), res.summary);
                    guard->startScan(false);
                } else {
                    UiSound::play(UiSound::Cue::Error);
                    emit guard->statusBannerRequested(KMessageWidget::Error, res.summary, true);
                    emit guard->activityLogRequested(kLogLevelError, QStringLiteral("SERVICES"), res.summary);
                }
            },
            Qt::QueuedConnection);
    });
    m_workerThread = worker;
    m_activeThreads.append(worker);
    connect(worker, &QThread::finished, this, [this, worker]() {
        m_activeThreads.removeAll(worker);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void RunitServicesPanel::onFilterChanged()
{
    const QString keep = selectedService() ? selectedService()->name : QString();
    populateTree(keep);
    updateActionButtons();
    updateDetailsPanel();
}

void RunitServicesPanel::onSelectionChanged()
{
    updateActionButtons();
    updateDetailsPanel();
}

void RunitServicesPanel::onContextMenuRequested(const QPoint &pos)
{
    if (!m_tree) {
        return;
    }
    QTreeWidgetItem *item = m_tree->itemAt(pos);
    if (!item) {
        return;
    }
    m_tree->setCurrentItem(item);
    const RunitServiceInfo *svc = selectedService();
    if (!svc) {
        return;
    }

    const bool enabled = svc->isEnabled();
    const bool broken = svc->startup == RunitStartupState::BrokenSymlink;
    const bool disabled = svc->startup == RunitStartupState::Disabled;
    const bool running = enabled && svc->runState == RunitRunState::Running;
    const bool blockProtected = svc->isProtected && !m_allowProtectedServices;

    QMenu menu(this);
    QAction *aStart = menu.addAction(QIcon::fromTheme(QStringLiteral("media-playback-start")), tr("Start"), this, &RunitServicesPanel::onStartClicked);
    aStart->setEnabled(!m_busy && enabled && !running);

    QAction *aRestart = menu.addAction(QIcon::fromTheme(QStringLiteral("view-refresh")), tr("Restart"), this, &RunitServicesPanel::onRestartClicked);
    aRestart->setEnabled(!m_busy && enabled && !blockProtected);

    QAction *aReload = menu.addAction(QIcon::fromTheme(QStringLiteral("view-refresh")), tr("Reload (HUP)"), this, &RunitServicesPanel::onReloadClicked);
    aReload->setEnabled(!m_busy && enabled && running && !blockProtected);

    QAction *aStop = menu.addAction(QIcon::fromTheme(QStringLiteral("media-playback-stop")), tr("Stop"), this, &RunitServicesPanel::onStopClicked);
    aStop->setEnabled(!m_busy && enabled && (running || svc->runState == RunitRunState::Unknown) && !blockProtected);

    menu.addSeparator();

    QAction *aEnable = menu.addAction(QIcon::fromTheme(QStringLiteral("list-add")), tr("Enable at Boot"), this, &RunitServicesPanel::onEnableClicked);
    aEnable->setEnabled(!m_busy && disabled && !svc->isAlias && svc->hasRunScript);

    QAction *aDisable = menu.addAction(QIcon::fromTheme(QStringLiteral("edit-delete")),
                                       broken ? tr("Remove Broken Symlink") : tr("Disable at Boot"),
                                       this,
                                       broken ? &RunitServicesPanel::onRemoveBrokenSymlinkClicked
                                              : &RunitServicesPanel::onDisableClicked);
    aDisable->setEnabled(!m_busy && ((enabled && !blockProtected) || broken));

    QAction *aDown = menu.addAction(QIcon::fromTheme(QStringLiteral("media-playback-pause")),
                                    svc->hasDownFile ? tr("Restore Auto-Start (remove down file)")
                                                     : tr("Set Manual Start (create down file)"),
                                    this,
                                    &RunitServicesPanel::onToggleDownFlagClicked);
    aDown->setEnabled(!m_busy && !broken && !svc->isAlias && svc->hasRunScript
                      && (!blockProtected || svc->hasDownFile));

    menu.addSeparator();
    QAction *aFolder = menu.addAction(QIcon::fromTheme(QStringLiteral("folder-open")), tr("Open service folder"), this, &RunitServicesPanel::onOpenFolderClicked);
    aFolder->setEnabled(!svc->svPath.isEmpty() && QFileInfo::exists(svc->svPath));

    menu.exec(m_tree->viewport()->mapToGlobal(pos));
}

void RunitServicesPanel::onLogFilterChanged()
{
    renderServiceLogs();
}

void RunitServicesPanel::onReloadLogsClicked()
{
    loadLogsForCurrentService(false);
}

void RunitServicesPanel::onLoadLogsWithSudoClicked()
{
    loadLogsForCurrentService(true);
}

void RunitServicesPanel::onSaveLogsClicked()
{
    if (!m_logView || m_currentLogLines.isEmpty()) {
        return;
    }
    const QString svcSlug = m_currentLogServiceName.isEmpty() ? QStringLiteral("service") : m_currentLogServiceName;
    const QString defaultName = QDir::homePath()
        + QStringLiteral("/nexoid-service-%1-%2.log")
              .arg(svcSlug, QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const QString path = QFileDialog::getSaveFileName(
        window() ? window() : this,
        tr("Save Service Log"),
        defaultName,
        tr("Log files (*.log *.txt);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        UiSound::play(UiSound::Cue::Error);
        emit statusBannerRequested(KMessageWidget::Error,
                                   tr("Could not save service log: %1").arg(f.errorString()),
                                   true);
        return;
    }
    QTextStream ts(&f);
    ts << m_logView->toPlainText() << '\n';
    f.close();
    UiSound::play(UiSound::Cue::Success);
    emit statusBannerRequested(KMessageWidget::Positive, tr("Service log saved to %1.").arg(path), true);
}

void RunitServicesPanel::onOpenFolderClicked()
{
    const RunitServiceInfo *svc = selectedService();
    if (!svc) {
        return;
    }
    const QString target = (svc->isAlias && !svc->symlinkTarget.isEmpty()) ? svc->symlinkTarget : svc->svPath;
    if (QFileInfo::exists(target)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(target));
    }
}

void RunitServicesPanel::onStartClicked()
{
    runServiceAction(RunitAction::Start);
}

void RunitServicesPanel::onStopClicked()
{
    runServiceAction(RunitAction::Stop);
}

void RunitServicesPanel::onRestartClicked()
{
    runServiceAction(RunitAction::Restart);
}

void RunitServicesPanel::onReloadClicked()
{
    runServiceAction(RunitAction::Reload);
}

void RunitServicesPanel::onEnableClicked()
{
    runServiceAction(RunitAction::Enable);
}

void RunitServicesPanel::onDisableClicked()
{
    const RunitServiceInfo *svc = selectedService();
    if (!svc) {
        return;
    }
    if (svc->startup == RunitStartupState::BrokenSymlink) {
        runServiceAction(RunitAction::RemoveBrokenSymlink);
    } else {
        runServiceAction(RunitAction::Disable);
    }
}

void RunitServicesPanel::onToggleDownFlagClicked()
{
    const RunitServiceInfo *svc = selectedService();
    if (!svc) {
        return;
    }
    runServiceAction(svc->hasDownFile ? RunitAction::ClearDownFlag : RunitAction::SetDownFlag);
}

void RunitServicesPanel::onRemoveBrokenSymlinkClicked()
{
    runServiceAction(RunitAction::RemoveBrokenSymlink);
}
