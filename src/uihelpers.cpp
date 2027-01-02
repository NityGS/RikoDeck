#include "uihelpers.h"

#include "appimagemanager.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPointer>
#include <QScreen>
#include <QScrollArea>
#include <QSet>
#include <QShowEvent>
#include <QStyle>
#include <QStyleOption>
#include <QStyleOptionButton>
#include <QTemporaryFile>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <KMessageWidget>

#include <algorithm>
#include <cmath>
#include <utility>

namespace NexoidUi
{
QIcon iconFromRawBytes(const QByteArray &bytes, const QString &ext)
{
    if (bytes.isEmpty()) {
        return {};
    }
    if (ext.compare(QStringLiteral("svg"), Qt::CaseInsensitive) == 0) {
        QTemporaryFile tmp(QDir::tempPath() + QStringLiteral("/nexoid-icon-XXXXXX.svg"));
        if (tmp.open()) {
            tmp.write(bytes);
            tmp.flush();
            QIcon svgIcon(tmp.fileName());
            const QPixmap pm = svgIcon.pixmap(QSize(64, 64));
            if (!pm.isNull()) {
                return QIcon(pm);
            }
        }
    }
    QPixmap pm;
    if (pm.loadFromData(bytes)) {
        return QIcon(pm);
    }
    return {};
}

AppImageDropPage::AppImageDropPage(std::function<void(const QString &)> onDropped, QWidget *parent)
    : QWidget(parent)
    , m_onDropped(std::move(onDropped))
{
    setAcceptDrops(true);
}

void AppImageDropPage::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        for (const QUrl &url : event->mimeData()->urls()) {
            if (url.isLocalFile()
                && url.toLocalFile().endsWith(QStringLiteral(".appimage"), Qt::CaseInsensitive)) {
                event->acceptProposedAction();
                return;
            }
        }
    }
    event->ignore();
}

void AppImageDropPage::dropEvent(QDropEvent *event)
{
    if (!event->mimeData() || !event->mimeData()->hasUrls()) {
        return;
    }
    for (const QUrl &url : event->mimeData()->urls()) {
        const QString path = url.toLocalFile();
        if (url.isLocalFile() && path.endsWith(QStringLiteral(".appimage"), Qt::CaseInsensitive)) {
            event->acceptProposedAction();
            if (m_onDropped) {
                m_onDropped(path);
            }
            return;
        }
    }
}

SizeTreeWidgetItem::SizeTreeWidgetItem(QTreeWidget *parent)
    : QTreeWidgetItem(parent)
{
}

bool SizeTreeWidgetItem::operator<(const QTreeWidgetItem &other) const
{
    const QTreeWidget *tw = treeWidget();
    const int col = tw ? tw->sortColumn() : 0;
    if (col == 2) {
        const QVariant a = data(2, kSizeBytesRole);
        const QVariant b = other.data(2, kSizeBytesRole);
        if (a.isValid() || b.isValid()) {
            const qint64 av = a.isValid() ? a.toLongLong() : -1;
            const qint64 bv = b.isValid() ? b.toLongLong() : -1;
            if (av != bv) {
                return av < bv;
            }
        }
    }
    return QString::localeAwareCompare(text(col), other.text(col)) < 0;
}

void addBreezeSearchIcon(QLineEdit *edit)
{
    if (!edit) {
        return;
    }
    QIcon baseIcon = QIcon::fromTheme(QStringLiteral("search"));
    if (baseIcon.isNull()) {
        baseIcon = QIcon::fromTheme(QStringLiteral("edit-find"));
    }
    QIcon shiftedIcon;
    if (!baseIcon.isNull()) {
        constexpr int kCanvasW = 22;
        constexpr int kCanvasH = 16;
        constexpr int kShiftX = 7;
        for (qreal dpr : {1.0, 2.0}) {
            QPixmap canvas(static_cast<int>(kCanvasW * dpr), static_cast<int>(kCanvasH * dpr));
            canvas.setDevicePixelRatio(dpr);
            canvas.fill(Qt::transparent);
            QPainter painter(&canvas);
            painter.drawPixmap(QPoint(kShiftX, 0), baseIcon.pixmap(QSize(16, 16), dpr));
            shiftedIcon.addPixmap(canvas);
        }
    }
    QAction *action = edit->addAction(shiftedIcon.isNull() ? baseIcon : shiftedIcon, QLineEdit::LeadingPosition);
    const QList<QToolButton *> buttons = edit->findChildren<QToolButton *>();
    for (QToolButton *button : buttons) {
        if (button->defaultAction() == action) {
            button->setIconSize(QSize(22, 16));
            break;
        }
    }
}

void styleDynamicTitlePill(QFrame *pill, QLabel *label, const QColor &col)
{
    const quint32 rgba = static_cast<quint32>(col.rgba());
    if (pill) {
        const QVariant prev = pill->property("_nexoidPillRgba");
        if (!prev.isValid() || prev.toUInt() != rgba) {
            pill->setProperty("_nexoidPillRgba", rgba);
            pill->setStyleSheet(
                QStringLiteral("QFrame#%1 {"
                               " background-color: rgba(%2, %3, %4, 38);"
                               " border: 1px solid rgba(%2, %3, %4, 145);"
                               " border-radius: 5px; }")
                    .arg(pill->objectName())
                    .arg(col.red())
                    .arg(col.green())
                    .arg(col.blue()));
        }
    }
    if (label) {
        const QVariant prev = label->property("_nexoidPillRgba");
        if (!prev.isValid() || prev.toUInt() != rgba) {
            label->setProperty("_nexoidPillRgba", rgba);
            label->setStyleSheet(
                QStringLiteral("color: %1; background: transparent;").arg(col.name()));
        }
    }
}

void styleSummaryPill(QLabel *label, const QColor &col)
{
    if (!label) {
        return;
    }
    const quint32 rgba = static_cast<quint32>(col.rgba());
    const QVariant prev = label->property("_nexoidPillRgba");
    if (prev.isValid() && prev.toUInt() == rgba) {
        return;
    }
    label->setProperty("_nexoidPillRgba", rgba);
    label->setStyleSheet(
        QStringLiteral("QLabel {"
                       " background-color: rgba(%1, %2, %3, 38);"
                       " color: %4;"
                       " border: 1px solid rgba(%1, %2, %3, 145);"
                       " padding: 2px 8px;"
                       " border-radius: 5px; }")
            .arg(col.red())
            .arg(col.green())
            .arg(col.blue())
            .arg(col.name()));
}

QFont brandWordmarkFont(qreal scaleFactor)
{
    static QString soraFamily;
    if (soraFamily.isEmpty()) {
        const int fontId = QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/Sora-Bold.ttf"));
        if (fontId >= 0) {
            const QStringList families = QFontDatabase::applicationFontFamilies(fontId);
            if (!families.isEmpty()) {
                soraFamily = families.first();
            }
        }
    }
    QFont font = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    const qreal basePt = font.pointSizeF() > 0 ? font.pointSizeF() : 9.5;
    if (!soraFamily.isEmpty()) {
        font.setFamily(soraFamily);
    }
    font.setBold(true);
    font.setWeight(QFont::Bold);
    font.setPointSizeF(basePt * scaleFactor);
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0.2);
    return font;
}

QString buildBreezeScrollbarCss(const QString &prefix,
                                const QColor &accent,
                                bool includeHorizontal,
                                int minHandle,
                                int padV)
{
    const QString sp = prefix.isEmpty() ? QString() : (prefix + QLatin1Char(' '));
    QString css = QStringLiteral(
                      "%1QScrollBar:vertical {"
                      "  background: transparent; width: 9px; margin: 0px; padding: %7px 2px %7px 2px; border: none;"
                      "}"
                      "%1QScrollBar::handle:vertical {"
                      "  background: rgba(%2, %3, %4, 175); min-height: %6px; border-radius: 2px;"
                      "}"
                      "%1QScrollBar::handle:vertical:hover,"
                      "%1QScrollBar::handle:vertical:pressed {"
                      "  background: %5;"
                      "}"
                      "%1QScrollBar::add-line:vertical,"
                      "%1QScrollBar::sub-line:vertical,"
                      "%1QScrollBar::add-page:vertical,"
                      "%1QScrollBar::sub-page:vertical {"
                      "  background: transparent; border: none; height: 0px;"
                      "}")
                      .arg(sp)
                      .arg(accent.red())
                      .arg(accent.green())
                      .arg(accent.blue())
                      .arg(accent.name())
                      .arg(minHandle)
                      .arg(padV);
    if (includeHorizontal) {
        css += QStringLiteral(
                   "%1QScrollBar:horizontal {"
                   "  background: transparent; height: 9px; margin: 0px; padding: 2px %7px 2px %7px; border: none;"
                   "}"
                   "%1QScrollBar::handle:horizontal {"
                   "  background: rgba(%2, %3, %4, 175); min-width: %6px; border-radius: 2px;"
                   "}"
                   "%1QScrollBar::handle:horizontal:hover,"
                   "%1QScrollBar::handle:horizontal:pressed {"
                   "  background: %5;"
                   "}"
                   "%1QScrollBar::add-line:horizontal,"
                   "%1QScrollBar::sub-line:horizontal,"
                   "%1QScrollBar::add-page:horizontal,"
                   "%1QScrollBar::sub-page:horizontal {"
                   "  background: transparent; border: none; width: 0px;"
                   "}")
                   .arg(sp)
                   .arg(accent.red())
                   .arg(accent.green())
                   .arg(accent.blue())
                   .arg(accent.name())
                   .arg(minHandle)
                   .arg(padV);
    }
    return css;
}

QString buildTransparentScrollAreaCss(const QString &objectName, const QColor &accent)
{
    return QStringLiteral("QScrollArea#%1 { background: transparent; border: none; }"
                          "QScrollArea#%1 > QWidget > QWidget { background: transparent; }")
               .arg(objectName)
        + buildBreezeScrollbarCss(QString(), accent, false, 22, 3);
}

QString buildIntegratedTableStyle(const QString &selector,
                                  const QString &baseBg,
                                  const QString &borderCol,
                                  const QColor &accent,
                                  const QString &fgCol,
                                  const QString &mutedCol,
                                  bool dark,
                                  bool includeHorizontalScrollbar,
                                  int itemHeightPx)
{
    const QString headerLine = dark
        ? QStringLiteral("rgba(255, 255, 255, 24)")
        : QStringLiteral("rgba(0, 0, 0, 24)");
    const QString itemHeightRule = itemHeightPx > 0
        ? QStringLiteral("  height: %1px;\n").arg(itemHeightPx)
        : QString();
    return QStringLiteral(
               "%1 {"
               "  background-color: %2;"
               "  border: 1px solid %3;"
               "  border-radius: 5px;"
               "  padding: 6px 8px;"
               "  outline: none;"
               "  selection-background-color: rgba(%4, %5, %6, 80);"
               "  selection-color: %7;"
               "}"
               "%1:focus {"
               "  border: 1px solid %3;"
               "}"
               "%1::corner {"
               "  background: transparent;"
               "}"
               "%1 QHeaderView {"
               "  background: transparent;"
               "  border: none;"
               "  margin-bottom: 4px;"
               "}"
               "%1 QHeaderView::section {"
               "  background: transparent;"
               "  color: %8;"
               "  font-weight: 600;"
               "  border: none;"
               "  border-bottom: 1px solid %9;"
               "  padding: 4px 10px 7px 10px;"
               "}"
               "%1::item {"
               "%10"
               "  padding: 2px 6px;"
               "}")
               .arg(selector, baseBg, borderCol)
               .arg(accent.red())
               .arg(accent.green())
               .arg(accent.blue())
               .arg(fgCol, mutedCol, headerLine, itemHeightRule)
        + buildBreezeScrollbarCss(selector, accent, includeHorizontalScrollbar, 26, 3);
}

ElidedLabel::ElidedLabel(QWidget *parent)
    : QLabel(parent)
{
    setMinimumWidth(0);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
}

QSize ElidedLabel::minimumSizeHint() const
{
    QSize s = QLabel::minimumSizeHint();
    s.setWidth(0);
    return s;
}

void ElidedLabel::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const QRect cr = contentsRect();
    if (cr.width() <= 0 || cr.height() <= 0) {
        return;
    }
    QStyleOption opt;
    opt.initFrom(this);
    const QString elided = fontMetrics().elidedText(text(), Qt::ElideRight, cr.width());
    style()->drawItemText(&painter,
                          cr,
                          alignment() | Qt::TextSingleLine,
                          opt.palette,
                          isEnabled(),
                          elided,
                          foregroundRole());
}

void CenteredIconPushButton::paintEvent(QPaintEvent *)
{
    QStyleOptionButton opt;
    initStyleOption(&opt);
    opt.icon = QIcon();
    opt.text.clear();

    QPainter painter(this);
    style()->drawControl(QStyle::CE_PushButtonBevel, &opt, &painter, this);

    const QIcon ic = icon();
    if (!ic.isNull()) {
        const QSize sz = iconSize().isValid() ? iconSize() : QSize(16, 16);
        const QIcon::Mode mode = !isEnabled()
            ? QIcon::Disabled
            : ((opt.state & QStyle::State_MouseOver) ? QIcon::Active : QIcon::Normal);
        const QIcon::State state = isChecked() ? QIcon::On : QIcon::Off;
        const QPixmap pm = ic.pixmap(sz, devicePixelRatioF(), mode, state);
        const int x = (width() - sz.width()) / 2;
        const int y = (height() - sz.height()) / 2;
        painter.drawPixmap(QRect(x, y, sz.width(), sz.height()), pm);
    }
}

CollapsibleHeaderButton::CollapsibleHeaderButton(const QColor &normalColor,
                                                 const QColor &hoverColor,
                                                 const QColor &mutedColor,
                                                 QWidget *parent)
    : QAbstractButton(parent)
    , m_normalColor(normalColor)
    , m_hoverColor(hoverColor)
{
    setCheckable(true);
    setChecked(false);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(2, 3, 2, 3);
    row->setSpacing(0);

    m_iconLabel = new QLabel(this);
    m_iconLabel->setFixedSize(14, 14);
    m_iconLabel->setAlignment(Qt::AlignCenter);
    m_iconLabel->setStyleSheet(QStringLiteral("background: transparent;"));
    row->addWidget(m_iconLabel, 0, Qt::AlignVCenter);

    row->addSpacing(8);

    m_titleLabel = new QLabel(this);
    QFont f = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    f.setBold(true);
    m_titleLabel->setFont(f);
    m_titleLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_titleLabel->setStyleSheet(
        QStringLiteral("color: %1; background: transparent;").arg(m_normalColor.name()));
    row->addWidget(m_titleLabel, 0, Qt::AlignVCenter);

    row->addSpacing(12);

    m_summaryLabel = new ElidedLabel(this);
    QFont sf = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    m_summaryLabel->setFont(sf);
    m_summaryLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    {
        QPalette sp = m_summaryLabel->palette();
        sp.setColor(QPalette::WindowText, mutedColor);
        m_summaryLabel->setPalette(sp);
    }
    row->addWidget(m_summaryLabel, 1, Qt::AlignVCenter);
}

QSize CollapsibleHeaderButton::sizeHint() const
{
    return layout() ? layout()->sizeHint() : QAbstractButton::sizeHint();
}

void CollapsibleHeaderButton::enterEvent(QEnterEvent *event)
{
    QAbstractButton::enterEvent(event);
    if (m_titleLabel) {
        m_titleLabel->setStyleSheet(
            QStringLiteral("color: %1; background: transparent;").arg(m_hoverColor.name()));
    }
}

void CollapsibleHeaderButton::leaveEvent(QEvent *event)
{
    QAbstractButton::leaveEvent(event);
    if (m_titleLabel) {
        m_titleLabel->setStyleSheet(
            QStringLiteral("color: %1; background: transparent;").arg(m_normalColor.name()));
    }
}

void setCollapsibleHeaderArrow(QLabel *iconLabel, bool expanded)
{
    if (!iconLabel) {
        return;
    }
    const QIcon icon = QIcon::fromTheme(expanded ? QStringLiteral("arrow-down") : QStringLiteral("arrow-right"));
    iconLabel->setPixmap(icon.pixmap(QSize(14, 14), iconLabel->devicePixelRatioF()));
}

FlowLayout::FlowLayout(QWidget *parent, int margin, int hSpacing, int vSpacing)
    : QLayout(parent)
    , m_hSpace(hSpacing)
    , m_vSpace(vSpacing)
{
    setContentsMargins(margin, margin, margin, margin);
}

FlowLayout::~FlowLayout()
{
    QLayoutItem *item = nullptr;
    while ((item = takeAt(0)) != nullptr) {
        delete item;
    }
}

void FlowLayout::addItem(QLayoutItem *item) { m_items.append(item); }
int FlowLayout::count() const { return m_items.size(); }
QLayoutItem *FlowLayout::itemAt(int index) const { return m_items.value(index); }
QLayoutItem *FlowLayout::takeAt(int index)
{
    return (index >= 0 && index < m_items.size()) ? m_items.takeAt(index) : nullptr;
}
int FlowLayout::heightForWidth(int width) const { return doLayout(QRect(0, 0, width, 0), true); }

void FlowLayout::setGeometry(const QRect &rect)
{
    QLayout::setGeometry(rect);
    doLayout(rect, false);
}

QSize FlowLayout::sizeHint() const
{
    QSize size;
    for (const QLayoutItem *item : m_items) {
        if (item->isEmpty()) {
            continue;
        }
        size = size.expandedTo(item->sizeHint());
    }
    const QMargins m = contentsMargins();
    size += QSize(m.left() + m.right(), m.top() + m.bottom());
    return size;
}

QSize FlowLayout::minimumSize() const { return sizeHint(); }

int FlowLayout::doLayout(const QRect &rect, bool testOnly) const
{
    const QMargins m = contentsMargins();
    const QRect effective = rect.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
    int x = effective.x();
    int y = effective.y();
    int lineHeight = 0;
    bool anyVisible = false;

    for (QLayoutItem *item : m_items) {
        if (item->isEmpty()) {
            continue;
        }
        anyVisible = true;
        const QSize hint = item->sizeHint();
        int nextX = x + hint.width() + m_hSpace;
        if (nextX - m_hSpace > effective.right() && lineHeight > 0) {
            x = effective.x();
            y += lineHeight + m_vSpace;
            nextX = x + hint.width() + m_hSpace;
            lineHeight = 0;
        }
        if (!testOnly) {
            item->setGeometry(QRect(QPoint(x, y), hint));
        }
        x = nextX;
        lineHeight = qMax(lineHeight, hint.height());
    }
    if (!anyVisible) {
        return m.top() + m.bottom();
    }
    return y + lineHeight - rect.y() + m.bottom();
}

QVector<KdeCategorySpec> kdePlasmaCategorySpecs()
{
    return {
        {"Development", "applications-development", QT_TRANSLATE_NOOP("MainWindow", "Development")},
        {"Education", "applications-education", QT_TRANSLATE_NOOP("MainWindow", "Education")},
        {"Game", "applications-games", QT_TRANSLATE_NOOP("MainWindow", "Games")},
        {"Graphics", "applications-graphics", QT_TRANSLATE_NOOP("MainWindow", "Graphics")},
        {"Documentation", "help-about", QT_TRANSLATE_NOOP("MainWindow", "Help")},
        {"Network", "applications-internet", QT_TRANSLATE_NOOP("MainWindow", "Internet")},
        {"AudioVideo", "applications-multimedia", QT_TRANSLATE_NOOP("MainWindow", "Multimedia")},
        {"Office", "applications-office", QT_TRANSLATE_NOOP("MainWindow", "Office")},
        {"Science", "applications-science", QT_TRANSLATE_NOOP("MainWindow", "Science & Math")},
        {"Settings", "preferences-system", QT_TRANSLATE_NOOP("MainWindow", "Settings")},
        {"System", "applications-system", QT_TRANSLATE_NOOP("MainWindow", "System")},
        {"Utility", "applications-utilities", QT_TRANSLATE_NOOP("MainWindow", "Utilities")},
    };
}

QString kdeCategoryLabel(const QString &token)
{
    for (const KdeCategorySpec &spec : kdePlasmaCategorySpecs()) {
        if (token == QLatin1String(spec.token)) {
            return QCoreApplication::translate("MainWindow", spec.labelEn);
        }
    }
    return token;
}

QIcon kdeCategoryIcon(const QString &token)
{
    for (const KdeCategorySpec &spec : kdePlasmaCategorySpecs()) {
        if (token == QLatin1String(spec.token)) {
            QIcon icon = QIcon::fromTheme(QString::fromLatin1(spec.iconName));
            if (!icon.isNull()) {
                return icon;
            }
        }
    }
    return QIcon::fromTheme(QStringLiteral("applications-utilities"));
}

KdeCategoryPickerWidget::KdeCategoryPickerWidget(const QColor &normalColor,
                                                 const QColor &accentColor,
                                                 const QColor &mutedColor,
                                                 const QString &baseBg,
                                                 const QString &borderCol,
                                                 bool dark,
                                                 QWidget *parent)
    : QWidget(parent)
    , m_normalColor(normalColor)
    , m_accentColor(accentColor)
    , m_mutedColor(mutedColor)
    , m_dark(dark)
{
    setStyleSheet(QStringLiteral("background: transparent;"));
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(6);

    m_tagsBox = new QFrame(this);
    m_tagsBox->setObjectName(QStringLiteral("categoryTagsBox"));
    m_tagsBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_tagsBox->setStyleSheet(
        QStringLiteral("QFrame#categoryTagsBox {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 5px; }")
            .arg(baseBg, borderCol));
    m_tagsLayout = new FlowLayout(m_tagsBox, 6, 6, 6);
    outer->addWidget(m_tagsBox);

    m_toggleFrame = new QFrame(this);
    m_toggleFrame->setObjectName(QStringLiteral("categoryPickerCard"));
    m_toggleFrame->setStyleSheet(
        QStringLiteral("QFrame#categoryPickerCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 5px; }")
            .arg(baseBg, borderCol));
    auto *cardLayout = new QVBoxLayout(m_toggleFrame);
    cardLayout->setContentsMargins(8, 3, 8, 3);
    cardLayout->setSpacing(6);

    m_headerBtn = new CollapsibleHeaderButton(m_normalColor, m_accentColor, m_mutedColor, m_toggleFrame);
    setCollapsibleHeaderArrow(m_headerBtn->iconLabel(), false);
    m_headerBtn->titleLabel()->setText(QCoreApplication::translate("MainWindow", "Choose KDE Plasma categories"));
    cardLayout->addWidget(m_headerBtn);

    m_menuBody = new QWidget(m_toggleFrame);
    m_menuBody->setStyleSheet(QStringLiteral("background: transparent;"));
    auto *menuOuter = new QVBoxLayout(m_menuBody);
    menuOuter->setContentsMargins(2, 0, 2, 6);
    menuOuter->setSpacing(6);

    auto *div = new QFrame(m_menuBody);
    div->setFrameShape(QFrame::NoFrame);
    div->setFixedHeight(1);
    div->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    menuOuter->addWidget(div);

    auto *grid = new QGridLayout();
    grid->setContentsMargins(0, 2, 0, 0);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(6);

    const QVector<KdeCategorySpec> specs = kdePlasmaCategorySpecs();
    for (int i = 0; i < specs.size(); ++i) {
        const QString token = QString::fromLatin1(specs.at(i).token);
        QString cbLabel = QCoreApplication::translate("MainWindow", specs.at(i).labelEn);
        cbLabel.replace(QLatin1Char('&'), QStringLiteral("&&"));
        auto *cb = new QCheckBox(cbLabel, m_menuBody);
        cb->setIcon(kdeCategoryIcon(token));
        cb->setIconSize(QSize(16, 16));
        cb->setStyleSheet(QStringLiteral("background: transparent;"));
        connect(cb, &QCheckBox::toggled, this, [this, token](bool checked) {
            if (m_syncing) {
                return;
            }
            if (checked) {
                if (!m_selected.contains(token)) {
                    m_selected.append(token);
                }
            } else {
                m_selected.removeAll(token);
            }
            rebuildTags();
        });
        m_checks.insert(token, cb);
        grid->addWidget(cb, i / 3, i % 3);
    }
    menuOuter->addLayout(grid);
    m_menuBody->hide();
    cardLayout->addWidget(m_menuBody);

    connect(m_headerBtn, &QAbstractButton::toggled, this, [this](bool expanded) {
        setCollapsibleHeaderArrow(m_headerBtn->iconLabel(), expanded);
        m_headerBtn->titleLabel()->setText(
            expanded
                ? QCoreApplication::translate("MainWindow", "Hide KDE Plasma categories")
                : QCoreApplication::translate("MainWindow", "Choose KDE Plasma categories"));
        m_menuBody->setVisible(expanded);
        relayoutAncestors();
    });

    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    outer->setSizeConstraint(QLayout::SetMinimumSize);
    outer->addWidget(m_toggleFrame);
    setCategoriesString(QStringLiteral("Utility;"));
}

void KdeCategoryPickerWidget::setCategoriesString(const QString &raw)
{
    QStringList normalized = AppImageManager::normalizeKdeCategories(raw);
    if (normalized.isEmpty()) {
        normalized.append(QStringLiteral("Utility"));
    }
    m_selected = normalized;

    m_syncing = true;
    for (auto it = m_checks.begin(); it != m_checks.end(); ++it) {
        it.value()->setChecked(m_selected.contains(it.key()));
    }
    m_syncing = false;
    rebuildTags();
}

QString KdeCategoryPickerWidget::categoriesString() const
{
    if (m_selected.isEmpty()) {
        return QStringLiteral("Utility;");
    }
    return m_selected.join(QLatin1Char(';')) + QLatin1Char(';');
}

void KdeCategoryPickerWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateTagsBoxHeight();
}

void KdeCategoryPickerWidget::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    updateTagsBoxHeight();
}

void KdeCategoryPickerWidget::relayoutAncestors()
{
    updateGeometry();
    if (layout()) {
        layout()->activate();
    }
    QWidget *p = parentWidget();
    int depth = 0;
    while (p && depth < 5) {
        p->updateGeometry();
        if (p->layout()) {
            p->layout()->activate();
        }
        p = p->parentWidget();
        ++depth;
    }
}

void KdeCategoryPickerWidget::updateTagsBoxHeight()
{
    if (!m_tagsBox || !m_tagsLayout) {
        return;
    }
    m_tagsBox->ensurePolished();
    const QMargins bm = m_tagsBox->contentsMargins();
    const int availW = (m_tagsBox->width() > 60)
        ? m_tagsBox->width()
        : qMax(300, width());
    const int innerW = qMax(140, availW - bm.left() - bm.right());
    const int flowH = m_tagsLayout->heightForWidth(innerW);
    const int exactH = qMax(40, flowH + bm.top() + bm.bottom() + 2);
    if (m_tagsBox->height() != exactH || m_tagsBox->minimumHeight() != exactH) {
        m_tagsBox->setFixedHeight(exactH);
        m_tagsLayout->invalidate();
        m_tagsLayout->activate();
        relayoutAncestors();
    }
}

void KdeCategoryPickerWidget::rebuildTags()
{
    while (QLayoutItem *item = m_tagsLayout->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->hide();
            w->setParent(nullptr);
            w->deleteLater();
        }
        delete item;
    }

    if (m_selected.isEmpty()) {
        auto *emptyLbl = new QLabel(
            QCoreApplication::translate("MainWindow", "No categories selected (Utilities will be used by default)"),
            m_tagsBox);
        emptyLbl->setStyleSheet(
            QStringLiteral("color: %1; background: transparent; padding: 3px 2px;").arg(m_mutedColor.name()));
        emptyLbl->ensurePolished();
        emptyLbl->setFixedHeight(qMax(24, emptyLbl->sizeHint().height()));
        m_tagsLayout->addWidget(emptyLbl);
    } else {
        const QString tagHoverBg = m_dark
            ? QStringLiteral("rgba(255, 255, 255, 36)")
            : QStringLiteral("rgba(0, 0, 0, 26)");
        for (const QString &token : m_selected) {
            auto *chip = new QFrame(m_tagsBox);
            chip->setObjectName(QStringLiteral("categoryTagChip"));
            chip->setStyleSheet(
                QStringLiteral("QFrame#categoryTagChip {"
                               " background-color: rgba(%1, %2, %3, 38);"
                               " border: 1px solid rgba(%1, %2, %3, 155);"
                               " border-radius: 5px; }")
                    .arg(m_accentColor.red())
                    .arg(m_accentColor.green())
                    .arg(m_accentColor.blue()));

            auto *row = new QHBoxLayout(chip);
            row->setContentsMargins(7, 3, 4, 3);
            row->setSpacing(5);

            auto *ico = new QLabel(chip);
            ico->setFixedSize(14, 14);
            ico->setAlignment(Qt::AlignCenter);
            ico->setStyleSheet(QStringLiteral("background: transparent;"));
            ico->setPixmap(kdeCategoryIcon(token).pixmap(QSize(14, 14), devicePixelRatioF()));
            row->addWidget(ico, 0, Qt::AlignVCenter);

            auto *lbl = new QLabel(kdeCategoryLabel(token), chip);
            QFont f = lbl->font();
            f.setWeight(QFont::DemiBold);
            lbl->setFont(f);
            lbl->setStyleSheet(
                QStringLiteral("color: %1; background: transparent;").arg(m_normalColor.name()));
            row->addWidget(lbl, 0, Qt::AlignVCenter);

            auto *closeBtn = new QToolButton(chip);
            closeBtn->setAutoRaise(true);
            closeBtn->setCursor(Qt::PointingHandCursor);
            closeBtn->setFixedSize(18, 18);
            closeBtn->setIcon(QIcon::fromTheme(QStringLiteral("dialog-close"),
                                               QIcon::fromTheme(QStringLiteral("window-close"))));
            closeBtn->setIconSize(QSize(12, 12));
            closeBtn->setToolTip(
                QCoreApplication::translate("MainWindow", "Remove %1 category").arg(kdeCategoryLabel(token)));
            closeBtn->setStyleSheet(
                QStringLiteral("QToolButton { border: none; border-radius: 3px; background: transparent; padding: 1px; }"
                               "QToolButton:hover { background-color: %1; }")
                    .arg(tagHoverBg));
            connect(closeBtn, &QToolButton::clicked, this, [this, token]() {
                m_selected.removeAll(token);
                m_syncing = true;
                if (QCheckBox *cb = m_checks.value(token)) {
                    cb->setChecked(false);
                }
                m_syncing = false;
                rebuildTags();
            });
            row->addWidget(closeBtn, 0, Qt::AlignVCenter);

            chip->ensurePolished();
            const QSize chipHint = chip->sizeHint();
            chip->setFixedSize(chipHint.width(), qMax(26, chipHint.height()));
            m_tagsLayout->addWidget(chip);
        }
    }

    const int n = m_selected.size();
    m_headerBtn->summaryLabel()->setText(
        n == 1
            ? QCoreApplication::translate("MainWindow", "1 category")
            : QCoreApplication::translate("MainWindow", "%1 categories").arg(n));
    m_tagsLayout->invalidate();
    updateTagsBoxHeight();
}

QLabel *makeDialogHeaderIcon(QWidget *parent, const QString &iconName, qreal dpr)
{
    auto *iconLbl = new QLabel(parent);
    iconLbl->setFixedSize(40, 40);
    iconLbl->setAlignment(Qt::AlignCenter);
    iconLbl->setStyleSheet(QStringLiteral("background: transparent;"));
    const QIcon icon = QIcon::fromTheme(iconName);
    if (!icon.isNull()) {
        iconLbl->setPixmap(icon.pixmap(QSize(40, 40), dpr));
    }
    return iconLbl;
}

int confirmDialogMaxWidth(const QWidget *parent, bool confirmation)
{
    int maxW = confirmation ? kConfirmDialogMaxWidth : 760;
    if (const QScreen *scr = parent ? parent->screen() : QGuiApplication::primaryScreen()) {
        maxW = qMax(440, static_cast<int>(scr->availableGeometry().width() * 0.90));
    }
    if (confirmation) {
        maxW = qMin(maxW, kConfirmDialogMaxWidth);
    }
    return maxW;
}

void configureFixedDialogChrome(QDialog &dialog)
{
    dialog.setWindowFlags(Qt::Dialog | Qt::CustomizeWindowHint | Qt::WindowTitleHint
                          | Qt::WindowSystemMenuHint | Qt::WindowCloseButtonHint);
    dialog.setSizeGripEnabled(false);
}

ConfirmDialog::ConfirmDialog(QWidget *parent)
    : QDialog(parent)
{
    configureFixedDialogChrome(*this);
}

void fixWrappedLabelHeight(QLabel *label, int width)
{
    label->setWordWrap(true);
    label->setMinimumHeight(0);
    label->setMaximumHeight(QWIDGETSIZE_MAX);
    label->setFixedWidth(width);
    label->ensurePolished();
    const int h = label->heightForWidth(width);
    if (h > 0) {
        label->setFixedHeight(h);
    }
}

int confirmDialogContentWidth(int dialogWidth)
{
    return qMax(1, dialogWidth - 36);
}

QVBoxLayout *setupConfirmDialog(QDialog &dialog, int &dialogWidth, int preferredContentWidth)
{
    configureFixedDialogChrome(dialog);
    auto *confirmDialog = dynamic_cast<ConfirmDialog *>(&dialog);
    const bool confirmation = confirmDialog != nullptr;
    const int minWidth = confirmation ? kConfirmDialogMinWidth : kConfirmDialogWidth;
    const int maxWidth = confirmDialogMaxWidth(dialog.parentWidget(), confirmation);
    const int wantedWidth = preferredContentWidth > 0
        ? preferredContentWidth + (confirmation ? 36 : 32)
        : minWidth;
    dialogWidth = qMin(qMax(wantedWidth, minWidth), maxWidth);
    dialog.setFixedWidth(dialogWidth);

    if (confirmDialog) {
        auto *outer = new QVBoxLayout(&dialog);
        outer->setContentsMargins(0, 0, 0, 0);
        outer->setSpacing(0);

        auto *scrollArea = new QScrollArea(&dialog);
        scrollArea->setObjectName(QStringLiteral("confirmScrollArea"));
        scrollArea->setFrameShape(QFrame::NoFrame);
        scrollArea->setWidgetResizable(true);
        scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        const QColor accent = dialog.palette().color(QPalette::Active, QPalette::Highlight);
        scrollArea->setStyleSheet(buildTransparentScrollAreaCss(QStringLiteral("confirmScrollArea"), accent));

        auto *content = new QWidget(scrollArea);
        content->setObjectName(QStringLiteral("confirmScrollContent"));
        content->setStyleSheet(QStringLiteral("QWidget#confirmScrollContent { background: transparent; }"));
        auto *layout = new QVBoxLayout(content);
        layout->setContentsMargins(14, 12, 14, 8);
        layout->setSpacing(8);
        layout->setSizeConstraint(QLayout::SetMinimumSize);
        scrollArea->setWidget(content);
        outer->addWidget(scrollArea, 1);
        confirmDialog->setScrollWidgets(scrollArea, content);
        return layout;
    }

    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    layout->setSizeConstraint(QLayout::SetMinimumSize);
    return layout;
}

void pinConfirmDialogButtons(ConfirmDialog &dialog, QHBoxLayout *buttonRow)
{
    auto *footer = new QWidget(&dialog);
    auto *footerLayout = new QVBoxLayout(footer);
    footerLayout->setContentsMargins(14, 0, 14, 12);
    footerLayout->setSpacing(0);
    footerLayout->addLayout(buttonRow);
    if (auto *outer = qobject_cast<QVBoxLayout *>(dialog.layout())) {
        outer->addWidget(footer, 0);
    }
    dialog.setFooterWidget(footer);
}

void fitDialogToContent(QDialog &dialog, int width)
{
    dialog.ensurePolished();
    const auto children = dialog.findChildren<QWidget *>();
    for (QWidget *child : children) {
        child->ensurePolished();
    }

    if (auto *confirmDialog = dynamic_cast<ConfirmDialog *>(&dialog)) {
        QScrollArea *scrollArea = confirmDialog->scrollArea();
        QWidget *content = confirmDialog->contentWidget();
        if (scrollArea && content && content->layout()) {
            QLayout *contentLayout = content->layout();
            contentLayout->activate();
            int contentHeight = contentLayout->totalSizeHint().height();
            if (contentLayout->hasHeightForWidth()) {
                const int hfw = contentLayout->totalHeightForWidth(qMax(1, width - 8));
                if (hfw > 0) {
                    contentHeight = qMax(contentHeight, hfw);
                }
            }
            contentHeight = qMax(contentHeight, contentLayout->totalMinimumSize().height());
            int footerHeight = 0;
            if (QWidget *footer = confirmDialog->footerWidget()) {
                footer->ensurePolished();
                footerHeight = footer->sizeHint().height();
            }
            const int desiredHeight = contentHeight + footerHeight;
            int maxHeight = desiredHeight;
            if (const QScreen *scr = dialog.screen()) {
                maxHeight = qMax(300, static_cast<int>(scr->availableGeometry().height() * 0.90));
            }
            const bool needsScroll = desiredHeight > maxHeight;
            scrollArea->setVerticalScrollBarPolicy(needsScroll ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
            dialog.setFixedSize(width, qMin(desiredHeight, maxHeight));
            return;
        }
    }

    QLayout *layout = dialog.layout();
    if (!layout) {
        return;
    }
    // Clear previous fixed vertical constraints and invalidate nested layouts so
    // live language switches (e.g., Spanish -> shorter English) shrink cleanly.
    dialog.setMinimumHeight(0);
    dialog.setMaximumHeight(QWIDGETSIZE_MAX);
    for (QWidget *child : children) {
        if (QLayout *childLayout = child->layout()) {
            childLayout->invalidate();
        }
        child->updateGeometry();
    }
    layout->invalidate();
    layout->activate();
    int height = layout->totalSizeHint().height();
    if (layout->hasHeightForWidth()) {
        const int hfw = layout->totalHeightForWidth(width);
        if (hfw > 0) {
            height = hfw;
        }
    }
    if (height <= 0) {
        height = layout->totalSizeHint().height();
    }
    height = qMax(height, layout->totalMinimumSize().height());
    if (const QScreen *scr = dialog.screen()) {
        const int maxHeight = qMax(300, static_cast<int>(scr->availableGeometry().height() * 0.90));
        height = qMin(height, maxHeight);
    }
    dialog.setFixedSize(width, height);
}

void polishMessageWidgetButtons(KMessageWidget *widget)
{
    if (!widget) {
        return;
    }
    const QList<QAction *> ownActions = widget->actions();
    const QList<QToolButton *> buttons =
        widget->findChildren<QToolButton *>(QString(), Qt::FindDirectChildrenOnly);
    constexpr int kButtonExtent = 30;
    for (QToolButton *button : buttons) {
        const QAction *action = button->defaultAction();
        const bool isCloseButton = action && !ownActions.contains(const_cast<QAction *>(action));
        button->setIconSize(QSize(16, 16));
        if (isCloseButton) {
            button->setFixedSize(kButtonExtent, kButtonExtent);
        } else {
            button->setMinimumHeight(kButtonExtent);
        }
    }
}

AppListDelegate::AppListDelegate(QColor mutedColor,
                                 QColor runningColor,
                                 QColor warnColor,
                                 QColor critColor,
                                 QObject *parent)
    : QStyledItemDelegate(parent)
    , m_muted(mutedColor)
    , m_running(runningColor)
    , m_warn(warnColor)
    , m_crit(critColor)
{
}

QSize AppListDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    Q_UNUSED(index);
    const QFontMetrics fm(option.font);
    const int h = qMax(48, fm.height() * 2 + 18);
    return {option.rect.width(), h};
}

void AppListDelegate::paint(QPainter *painter,
                            const QStyleOptionViewItem &option,
                            const QModelIndex &index) const
{
    QStyleOptionViewItem opt(option);
    initStyleOption(&opt, index);
    opt.rect = opt.rect.adjusted(4, 1, -6, -1);

    painter->save();
    opt.text.clear();
    opt.icon = QIcon();
    const QStyle *style = opt.widget ? opt.widget->style() : QApplication::style();
    style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

    const QRect r = opt.rect.adjusted(10, 5, -10, -5);
    const int iconSize = 26;
    const QRect iconRect(r.left(), r.top() + (r.height() - iconSize) / 2, iconSize, iconSize);
    const QIcon icon = qvariant_cast<QIcon>(index.data(Qt::DecorationRole));
    icon.paint(painter, iconRect, Qt::AlignCenter);

    const int textLeft = iconRect.right() + 11;
    const bool isRunning = index.data(kAppRunningRole).toBool();
    const bool isSensitive = index.data(kAppSensitiveRole).toBool();
    const bool isDangerous = index.data(kAppDangerousRole).toBool();
    const int dotReserve = (isRunning && isDangerous) ? 28 : ((isRunning || isSensitive || isDangerous) ? 16 : 0);

    QFont titleFont = opt.font;
    titleFont.setWeight(QFont::DemiBold);
    QFont subFont = opt.font;
    subFont.setPointSizeF(qMax(7.5, opt.font.pointSizeF() - 1.0));

    const QFontMetrics titleFm(titleFont);
    const QFontMetrics subFm(subFont);

    const int titleWidth = qMax(10, r.right() - dotReserve - textLeft);
    const int subWidth = titleWidth;

    const QString title = titleFm.elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideRight, titleWidth);
    const QString subtitle = subFm.elidedText(index.data(kAppSubtitleRole).toString(), Qt::ElideRight, subWidth);

    const bool selected = opt.state & QStyle::State_Selected;
    const QColor titleCol = selected
        ? opt.palette.color(QPalette::HighlightedText)
        : opt.palette.color(QPalette::Text);
    QColor subCol = selected ? titleCol : m_muted;
    if (selected) {
        subCol.setAlpha(210);
    }

    const int totalH = titleFm.height() + subFm.height() + 3;
    const int y0 = r.top() + (r.height() - totalH) / 2;

    painter->setFont(titleFont);
    painter->setPen(titleCol);
    painter->drawText(QRect(textLeft, y0, titleWidth, titleFm.height()),
                      Qt::AlignLeft | Qt::AlignVCenter,
                      title);

    painter->setFont(subFont);
    painter->setPen(subCol);
    const int subY = y0 + titleFm.height() + 3;
    painter->drawText(QRect(textLeft, subY, subWidth, subFm.height()),
                      Qt::AlignLeft | Qt::AlignVCenter,
                      subtitle);

    if (isRunning || isSensitive || isDangerous) {
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->setPen(Qt::NoPen);
        const int dotD = 8;
        const int dotY = r.center().y() - dotD / 2;
        if (isRunning && isDangerous) {
            painter->setBrush(m_crit);
            painter->drawEllipse(QRect(r.right() - dotD, dotY, dotD, dotD));
            painter->setBrush(m_running);
            painter->drawEllipse(QRect(r.right() - dotD * 2 - 4, dotY, dotD, dotD));
        } else {
            const QColor dotCol = isDangerous ? m_crit : (isRunning ? m_running : m_warn);
            painter->setBrush(dotCol);
            painter->drawEllipse(QRect(r.right() - dotD, dotY, dotD, dotD));
        }
    }

    painter->restore();
}

class LoadingOverlayClock final : public QObject
{
public:
    static LoadingOverlayClock &instance()
    {
        static LoadingOverlayClock clock;
        return clock;
    }

    qint64 nowMs()
    {
        if (!m_elapsed.isValid()) {
            m_elapsed.start();
        }
        return m_elapsed.elapsed();
    }

    void add(LoadingOverlay *w)
    {
        if (!w || m_widgets.contains(w)) {
            return;
        }
        m_widgets.insert(w);
        if (!m_elapsed.isValid()) {
            m_elapsed.start();
        }
        if (m_widgets.size() == 1
            && QGuiApplication::platformName() != QLatin1String("offscreen")) {
            m_timer.start();
        }
    }

    void remove(LoadingOverlay *w)
    {
        if (!w) {
            return;
        }
        m_widgets.remove(w);
        if (m_widgets.isEmpty()) {
            m_timer.stop();
        }
    }

    qreal spinnerAngleDeg()
    {
        constexpr qreal kRevMs = 900.0;
        const qreal t = std::fmod(static_cast<qreal>(nowMs()), kRevMs) / kRevMs;
        return t * 360.0;
    }

private:
    LoadingOverlayClock()
    {
        m_timer.setInterval(16);
        if (QCoreApplication *app = QCoreApplication::instance()) {
            connect(app, &QCoreApplication::aboutToQuit, this, [this]() {
                m_timer.stop();
                m_widgets.clear();
            });
        }
        connect(&m_timer, &QTimer::timeout, this, [this]() {
            if (m_widgets.isEmpty()) {
                m_timer.stop();
                return;
            }
            const auto snapshot = m_widgets;
            for (LoadingOverlay *w : snapshot) {
                if (!w) {
                    continue;
                }
                if (w->isVisible() && w->m_loading) {
                    w->update();
                } else if (!w->m_loading) {
                    w->stopLoading(true);
                }
            }
        });
    }

    QTimer m_timer;
    QElapsedTimer m_elapsed;
    QSet<LoadingOverlay *> m_widgets;
};

namespace
{
constexpr int kLoadingShadowMargin = 10;
constexpr int kLoadingPadX = 22;
constexpr int kLoadingPadY = 18;
constexpr int kLoadingSpinnerSize = 30;
constexpr int kLoadingGapX = 14;
} // namespace

LoadingOverlay::LoadingOverlay(QWidget *host)
    : QDialog(host, Qt::Dialog | Qt::FramelessWindowHint)
    , m_host(host)
{
    setWindowModality(Qt::NonModal);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setSizeGripEnabled(false);
    setFocusPolicy(Qt::NoFocus);
    if (m_host) {
        m_host->installEventFilter(this);
    }
    hide();
}

LoadingOverlay::~LoadingOverlay()
{
    unregisterTick();
    if (m_host) {
        m_host->removeEventFilter(this);
    }
}

void LoadingOverlay::setMessage(const QString &title, const QString &subtitle)
{
    m_title = title;
    m_subtitle = subtitle;
    if (isVisible()) {
        updateCardGeometry();
        update();
    }
}

void LoadingOverlay::startLoading(const QString &title, const QString &subtitle)
{
    m_title = title;
    m_subtitle = subtitle;
    m_loading = true;

    if (!m_host || !m_host->isVisible()) {
        return;
    }

    if (isVisible()) {
        updateCardGeometry();
        registerTick();
        update();
        return;
    }

    presentIfReady();
}

void LoadingOverlay::presentIfReady()
{
    if (!m_loading || !m_host || !m_host->isVisible() || m_host->isMinimized()) {
        return;
    }
    if (QWidget *activeModal = QApplication::activeModalWidget()) {
        if (activeModal != this) {
            return;
        }
    }
    if (windowModality() != Qt::WindowModal) {
        setWindowModality(Qt::WindowModal);
    }
    updateCardGeometry();
    show();
    registerTick();
    update();
}

void LoadingOverlay::stopLoading(bool immediate)
{
    Q_UNUSED(immediate);
    const bool wasActive = isActiveWindow();
    m_loading = false;
    m_presentScheduled = false;
    unregisterTick();
    if (!isHidden()) {
        hide();
    }
    if (windowModality() != Qt::NonModal) {
        setWindowModality(Qt::NonModal);
    }
    if (wasActive && m_host && m_host->isVisible() && !m_host->isMinimized()) {
        m_host->activateWindow();
    }
}

bool LoadingOverlay::eventFilter(QObject *watched, QEvent *event)
{
    const QEvent::Type t = event->type();
    if (t != QEvent::Show && t != QEvent::Resize && t != QEvent::Move && t != QEvent::Hide) {
        return QDialog::eventFilter(watched, event);
    }
    if (watched == m_host) {
        if (t == QEvent::Show && m_loading && !isVisible() && !m_presentScheduled) {
            m_presentScheduled = true;
            QPointer<LoadingOverlay> guard(this);
            QTimer::singleShot(0, this, [guard]() {
                if (!guard) {
                    return;
                }
                guard->m_presentScheduled = false;
                guard->presentIfReady();
            });
        } else if ((t == QEvent::Resize || t == QEvent::Move) && isVisible()) {
            updateCardGeometry();
        } else if (t == QEvent::Hide && isVisible()) {
            hide();
        }
    }
    return QDialog::eventFilter(watched, event);
}

void LoadingOverlay::updateCardGeometry()
{
    m_titleFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    m_titleFont.setBold(true);
    m_titleFont.setPointSizeF((m_titleFont.pointSizeF() > 0 ? m_titleFont.pointSizeF() : 9.5) + 1.0);

    m_subFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    m_subFont.setPointSizeF(qMax(8.5, (m_subFont.pointSizeF() > 0 ? m_subFont.pointSizeF() : 9.5) - 0.5));

    const QString titleText = m_title.isEmpty()
        ? QCoreApplication::translate("MainWindow", "Loading…")
        : m_title;
    const QFontMetrics titleFm(m_titleFont);
    const QFontMetrics subFm(m_subFont);

    const int hostW = (m_host && m_host->width() > 260) ? m_host->width() : 640;
    const int maxCardW = qMin(430, qMax(240, hostW - 60));
    const int minCardW = qMin(290, maxCardW);

    const int maxTextW = qMax(120, maxCardW - kLoadingPadX * 2 - kLoadingSpinnerSize - kLoadingGapX);
    const int titleW = qMin(maxTextW, titleFm.horizontalAdvance(titleText));
    int subW = 0;
    int subH = 0;
    if (!m_subtitle.isEmpty()) {
        const QRect subBound = subFm.boundingRect(QRect(0, 0, maxTextW, 120),
                                                  Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                                                  m_subtitle);
        subW = qMin(maxTextW, subBound.width());
        subH = subBound.height();
    }

    const int textBlockW = qMax(titleW, subW);
    m_titleH = titleFm.height();
    const int textBlockH = m_titleH + (subH > 0 ? (3 + subH) : 0);
    m_subH = subH;
    m_cardW = qBound(minCardW, kLoadingPadX * 2 + kLoadingSpinnerSize + kLoadingGapX + textBlockW + 4, maxCardW);
    m_cardH = qMax(68, kLoadingPadY * 2 + qMax(kLoadingSpinnerSize, textBlockH));
    const int availTitleW = qMax(40, m_cardW - kLoadingPadX * 2 - kLoadingSpinnerSize - kLoadingGapX);
    m_elidedTitle = titleFm.elidedText(titleText, Qt::ElideRight, availTitleW);

    const int totalW = m_cardW + kLoadingShadowMargin * 2;
    const int totalH = m_cardH + kLoadingShadowMargin * 2;
    if (minimumWidth() != totalW || maximumWidth() != totalW
        || minimumHeight() != totalH || maximumHeight() != totalH) {
        setFixedSize(totalW, totalH);
    }

    if (m_host && m_host->isVisible()
        && QGuiApplication::platformName() != QLatin1String("wayland")) {
        const QRect hostGeom = m_host->frameGeometry();
        move(hostGeom.center() - QPoint(totalW / 2, totalH / 2));
    }
}

void LoadingOverlay::registerTick()
{
    if (!m_registered) {
        m_registered = true;
        LoadingOverlayClock::instance().add(this);
    }
}

void LoadingOverlay::unregisterTick()
{
    if (m_registered) {
        m_registered = false;
        LoadingOverlayClock::instance().remove(this);
    }
}

void LoadingOverlay::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);
    if (!m_loading) {
        stopLoading(true);
        return;
    }
    registerTick();
}

void LoadingOverlay::hideEvent(QHideEvent *event)
{
    unregisterTick();
    QDialog::hideEvent(event);
    if (!m_loading && windowModality() != Qt::NonModal) {
        setWindowModality(Qt::NonModal);
    }
}

void LoadingOverlay::keyPressEvent(QKeyEvent *event)
{
    if (event && event->key() == Qt::Key_Escape && m_loading) {
        event->accept();
        return;
    }
    QDialog::keyPressEvent(event);
}

void LoadingOverlay::closeEvent(QCloseEvent *event)
{
    if (m_loading) {
        event->ignore();
        return;
    }
    QDialog::closeEvent(event);
}

void LoadingOverlay::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);

    const QRect r = rect();
    if (r.width() <= 8 || r.height() <= 8) {
        return;
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);
    const QColor cardBg = dark ? QColor(0x23, 0x26, 0x29) : QColor(0xfc, 0xfc, 0xfc);
    const QColor cardBorder = dark ? QColor(0x46, 0x4d, 0x54) : QColor(0xbc, 0xc4, 0xcc);
    const QColor titleCol = palette().color(QPalette::WindowText);
    const QColor subCol = dark ? QColor(0x9a, 0xa4, 0xae) : QColor(0x55, 0x60, 0x6c);

    const QRectF cardRect(kLoadingShadowMargin,
                          kLoadingShadowMargin,
                          r.width() - kLoadingShadowMargin * 2,
                          r.height() - kLoadingShadowMargin * 2);

    // Subtle soft shadow around the floating loading card
    painter.setPen(Qt::NoPen);
    for (int i = 3; i >= 1; --i) {
        const int alpha = dark ? (26 - i * 6) : (18 - i * 4);
        painter.setBrush(QColor(0, 0, 0, qMax(2, alpha)));
        painter.drawRoundedRect(cardRect.adjusted(-i * 1.5, -i + 2.0, i * 1.5, i * 2.0 + 2.0),
                                8.0 + i,
                                8.0 + i);
    }

    // Floating Breeze dialog-style card
    painter.setBrush(cardBg);
    painter.setPen(QPen(cardBorder, 1.0));
    painter.drawRoundedRect(cardRect.adjusted(0.5, 0.5, -0.5, -0.5), 8.0, 8.0);

    // Circular Breeze spinner on the left
    const QRectF spinRect(cardRect.left() + kLoadingPadX,
                          cardRect.top() + (cardRect.height() - kLoadingSpinnerSize) / 2.0,
                          kLoadingSpinnerSize,
                          kLoadingSpinnerSize);
    const QColor trackCol = dark ? QColor(255, 255, 255, 32) : QColor(0, 0, 0, 24);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(trackCol, 3.0, Qt::SolidLine, Qt::RoundCap));
    painter.drawEllipse(spinRect.adjusted(2.0, 2.0, -2.0, -2.0));

    const qreal startAngle = -LoadingOverlayClock::instance().spinnerAngleDeg();
    painter.setPen(QPen(accent, 3.0, Qt::SolidLine, Qt::RoundCap));
    painter.drawArc(spinRect.adjusted(2.0, 2.0, -2.0, -2.0),
                    static_cast<int>(startAngle * 16.0),
                    -105 * 16);

    // Title + optional subtitle (fonts & elided title precomputed in updateCardGeometry())
    const int textBlockH = m_titleH + (m_subH > 0 ? (3 + m_subH) : 0);
    const qreal textX = spinRect.right() + kLoadingGapX;
    const qreal textY = cardRect.top() + (cardRect.height() - textBlockH) / 2.0;
    const qreal textW = cardRect.right() - kLoadingPadX - textX;

    painter.setFont(m_titleFont);
    painter.setPen(titleCol);
    painter.drawText(QRectF(textX, textY, textW, m_titleH + 2),
                     Qt::AlignLeft | Qt::AlignVCenter,
                     m_elidedTitle);

    if (!m_subtitle.isEmpty()) {
        painter.setFont(m_subFont);
        painter.setPen(subCol);
        painter.drawText(QRectF(textX, textY + m_titleH + 3.0, textW, m_subH + 4),
                         Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                         m_subtitle);
    }
}
} // namespace NexoidUi
