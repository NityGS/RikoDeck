#include "maintenancepanel.h"

#include "uihelpers.h"
#include "uisound.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QLocale>
#include <QMenu>
#include <QMetaObject>
#include <QPainter>
#include <QPen>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyle>
#include <QStyleOptionButton>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QSysInfo>
#include <QTabBar>
#include <QTabWidget>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextStream>
#include <QThread>
#include <QTime>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QVariant>

#include <KConfigGroup>

#include <algorithm>
#include <sys/statvfs.h>
#include <unistd.h>
#include <utility>

namespace
{
constexpr int kResultsPlaceholderPage = 0;
constexpr int kResultsViewPage = 1;

constexpr int kSubTabResults = 0;
constexpr int kSubTabLogs = 1;
constexpr int kSubTabExclusions = 2;

constexpr int kExclIdRole = Qt::UserRole + 20;
constexpr int kExclMatchesSortRole = Qt::UserRole + 21;
constexpr int kResultRowIdxRole = Qt::UserRole + 22;
constexpr int kResultTagRole = Qt::UserRole + 23;
constexpr int kResultTagColorRole = Qt::UserRole + 24;
constexpr int kResultTextRole = Qt::UserRole + 25;
constexpr int kResultTextColorRole = Qt::UserRole + 26;
constexpr int kResultBoldTextRole = Qt::UserRole + 27;
constexpr int kResultMetaRole = Qt::UserRole + 28;
constexpr int kExclBuiltInRole = Qt::UserRole + 29;
constexpr int kExclEnabledRole = Qt::UserRole + 30;
constexpr int kExclChildOrderRole = Qt::UserRole + 31;
constexpr int kExclChildRawLineRole = Qt::UserRole + 32;

// Tree widget supporting mouse multi-selection (Ctrl/Shift+click and drag)
// while keeping keyboard navigation strictly single-selection.
class MouseMultiSelectTreeWidget final : public QTreeWidget
{
public:
    using QTreeWidget::QTreeWidget;

protected:
    void keyPressEvent(QKeyEvent *ev) override
    {
        if (!ev) {
            return;
        }
        const Qt::KeyboardModifiers mods = ev->modifiers();
        const int key = ev->key();
        if ((mods & Qt::ControlModifier) && (key == Qt::Key_A || key == Qt::Key_Space)) {
            ev->accept();
            return;
        }
        if ((mods & Qt::ShiftModifier)
            && (key == Qt::Key_Up || key == Qt::Key_Down || key == Qt::Key_PageUp
                || key == Qt::Key_PageDown || key == Qt::Key_Home || key == Qt::Key_End)) {
            QKeyEvent singleEv(ev->type(), key, mods & ~Qt::ShiftModifier, ev->text(), ev->isAutoRepeat(), ev->count());
            QTreeWidget::keyPressEvent(&singleEv);
            ev->accept();
            return;
        }
        QTreeWidget::keyPressEvent(ev);
    }
};

// Renders the Source column in the Exclusions table so both locked built-in rules
// (red pill + lock icon) and user-added manual rules (green pill + unlock icon)
// stand out inside crisp Breeze rounded tag containers.
class ExclusionSourceDelegate final : public QStyledItemDelegate
{
public:
    ExclusionSourceDelegate(const QColor &critColor,
                            const QColor &posColor,
                            bool dark,
                            QObject *parent = nullptr)
        : QStyledItemDelegate(parent)
        , m_critColor(critColor)
        , m_posColor(posColor)
        , m_dark(dark)
        , m_lockIcon(QIcon::fromTheme(QStringLiteral("object-locked")))
        , m_unlockIcon(QIcon::fromTheme(QStringLiteral("object-unlocked")))
    {
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        if (index.parent().isValid() || !index.data(kExclBuiltInRole).isValid()) {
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

        const bool builtIn = index.data(kExclBuiltInRole).toBool();
        const bool enabled = index.data(kExclEnabledRole).toBool();
        const QString text = index.data(Qt::DisplayRole).toString();
        QFont pillFont = opt.font;
        pillFont.setPointSizeF(qMax(8.5, pillFont.pointSizeF() - 0.5));
        pillFont.setWeight(QFont::DemiBold);
        const QFontMetrics fm(pillFont);

        const QIcon &badgeIcon = builtIn ? m_lockIcon : m_unlockIcon;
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

        const QColor baseCol = builtIn ? m_critColor : m_posColor;
        const QColor fillCol(baseCol.red(), baseCol.green(), baseCol.blue(), enabled ? 46 : 26);
        const QColor borderCol(baseCol.red(), baseCol.green(), baseCol.blue(), enabled ? 185 : 110);
        QColor textCol = builtIn
            ? (m_dark ? QColor(QStringLiteral("#ff7b86")) : QColor(QStringLiteral("#b51f2d")))
            : (m_dark ? QColor(QStringLiteral("#5ee298")) : QColor(QStringLiteral("#1c7d47")));
        if (!enabled) {
            textCol.setAlpha(175);
        }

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
        if (index.parent().isValid() || !index.data(kExclBuiltInRole).isValid()) {
            return QStyledItemDelegate::sizeHint(option, index);
        }
        QFont pillFont = option.font;
        pillFont.setPointSizeF(qMax(8.5, pillFont.pointSizeF() - 0.5));
        pillFont.setWeight(QFont::DemiBold);
        const QFontMetrics fm(pillFont);
        const QString text = index.data(Qt::DisplayRole).toString();
        const int w = 6 + 8 + 13 + 5 + fm.horizontalAdvance(text) + 8 + 8;
        return QSize(w, 34);
    }

private:
    QColor m_critColor;
    QColor m_posColor;
    bool m_dark = true;
    QIcon m_lockIcon;
    QIcon m_unlockIcon;
};

// Custom single-column delegate so collapsible tree rows have tight, uniform
// 1-space separation between bold color-coded tags ([OK]/[CRIT]/•) and text,
// with zero awkward column gaps and accurate NoWrap / WordWrap sizing.
class ResultItemDelegate final : public QStyledItemDelegate
{
public:
    ResultItemDelegate(QTreeWidget *tree, const QColor &mutedColor, QObject *parent = nullptr)
        : QStyledItemDelegate(parent)
        , m_tree(tree)
        , m_mutedColor(mutedColor)
    {
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        const QWidget *w = opt.widget;
        QStyle *style = w ? w->style() : QApplication::style();
        opt.text.clear();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, w);

        const QString tag = index.data(kResultTagRole).toString();
        const QColor tagCol = index.data(kResultTagColorRole).value<QColor>();
        const QString msg = index.data(kResultTextRole).toString();
        const QColor msgCol = index.data(kResultTextColorRole).value<QColor>();
        const bool boldMsg = index.data(kResultBoldTextRole).toBool();
        const QString meta = index.data(kResultMetaRole).toString();

        painter->save();
        const QFont baseFont = opt.font;
        QFont tagFont = baseFont;
        tagFont.setWeight(QFont::DemiBold);
        QFont msgFont = baseFont;
        if (boldMsg) {
            msgFont.setWeight(QFont::DemiBold);
        }

        const QFontMetrics tagFm(tagFont);
        const QFontMetrics msgFm(msgFont);
        const int leftPad = 3;
        const int gap = tagFm.horizontalAdvance(QLatin1Char(' '));
        const int tagW = tag.isEmpty() ? 0 : tagFm.horizontalAdvance(tag);
        const int lineH = qMax(tagFm.height(), msgFm.height());

        const QRect contentRect = opt.rect.adjusted(leftPad, 2, -6, -2);

        if (!tag.isEmpty()) {
            const QRect tagRect(contentRect.left(), contentRect.top(), tagW + 2, lineH);
            painter->setFont(tagFont);
            painter->setPen(tagCol.isValid() ? tagCol : opt.palette.color(QPalette::Text));
            painter->drawText(tagRect, Qt::AlignLeft | Qt::AlignVCenter, tag);
        }

        const int msgX = contentRect.left() + (tagW > 0 ? (tagW + gap) : 0);
        const QRect msgRect(msgX, contentRect.top(), qMax(10, contentRect.right() - msgX + 1), contentRect.height());
        painter->setFont(msgFont);
        painter->setPen(msgCol.isValid() ? msgCol : opt.palette.color(QPalette::Text));

        const bool wrap = m_tree && m_tree->wordWrap();
        if (!wrap) {
            painter->drawText(msgRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, msg);
            if (!meta.isEmpty()) {
                const int msgW = msgFm.horizontalAdvance(msg);
                const QRect metaRect(msgX + msgW, contentRect.top(),
                                     qMax(0, contentRect.right() - (msgX + msgW) + 1), lineH);
                painter->setFont(baseFont);
                painter->setPen(m_mutedColor);
                painter->drawText(metaRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, meta);
            }
        } else {
            const QString fullMsg = meta.isEmpty() ? msg : (msg + meta);
            painter->drawText(msgRect, Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, fullMsg);
        }
        painter->restore();
    }

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);

        const QString tag = index.data(kResultTagRole).toString();
        const QString msg = index.data(kResultTextRole).toString();
        const QString meta = index.data(kResultMetaRole).toString();
        const bool boldMsg = index.data(kResultBoldTextRole).toBool();

        const QFont baseFont = opt.font;
        QFont tagFont = baseFont;
        tagFont.setWeight(QFont::DemiBold);
        QFont msgFont = baseFont;
        if (boldMsg) {
            msgFont.setWeight(QFont::DemiBold);
        }

        const QFontMetrics tagFm(tagFont);
        const QFontMetrics msgFm(msgFont);
        const QFontMetrics metaFm(baseFont);
        const int leftPad = 3;
        const int gap = tagFm.horizontalAdvance(QLatin1Char(' '));
        const int tagW = tag.isEmpty() ? 0 : tagFm.horizontalAdvance(tag);
        const int lineH = qMax(tagFm.height(), msgFm.height());

        const bool wrap = m_tree && m_tree->wordWrap();
        if (!wrap) {
            const int totalW = leftPad + (tagW > 0 ? (tagW + gap) : 0)
                + msgFm.horizontalAdvance(msg)
                + (meta.isEmpty() ? 0 : metaFm.horizontalAdvance(meta)) + 16;
            return QSize(totalW, lineH + 5);
        }

        int depth = 1;
        QModelIndex p = index.parent();
        while (p.isValid()) {
            ++depth;
            p = p.parent();
        }
        const int indentPx = m_tree ? depth * m_tree->indentation() : depth * 16;
        const int availW = (m_tree && m_tree->viewport()) ? m_tree->viewport()->width() : 600;
        const int textAvailW = qMax(120, availW - indentPx - leftPad - (tagW > 0 ? (tagW + gap) : 0) - 18);
        const QString fullMsg = meta.isEmpty() ? msg : (msg + meta);
        const QRect br = msgFm.boundingRect(QRect(0, 0, textAvailW, 10000),
                                            Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
                                            fullMsg);
        return QSize(qMax(120, availW - indentPx - 6), qMax(lineH, br.height()) + 5);
    }

private:
    QTreeWidget *m_tree = nullptr;
    QColor m_mutedColor;
};

QString detectOsPrettyShort()
{
    QFile f(QStringLiteral("/etc/os-release"));
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QString name;
        QString pretty;
        const QString data = QString::fromUtf8(f.readAll());
        for (const QString &raw : data.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            const QString ln = raw.trimmed();
            if (ln.startsWith(QLatin1String("PRETTY_NAME="))) {
                pretty = ln.mid(12).remove(QLatin1Char('"'));
            } else if (ln.startsWith(QLatin1String("NAME="))) {
                name = ln.mid(5).remove(QLatin1Char('"'));
            }
        }
        if (!pretty.isEmpty()) {
            return pretty;
        }
        if (!name.isEmpty()) {
            return name;
        }
    }
    return QStringLiteral("Void Linux");
}

QString detectSessionShort()
{
    QString de = qEnvironmentVariable("XDG_CURRENT_DESKTOP");
    if (de.contains(QLatin1String("KDE"), Qt::CaseInsensitive)) {
        const QString kdeVer = qEnvironmentVariable("KDE_SESSION_VERSION");
        de = kdeVer.isEmpty() ? QStringLiteral("KDE Plasma") : QStringLiteral("KDE Plasma %1").arg(kdeVer);
    } else if (de.isEmpty()) {
        de = QStringLiteral("Linux");
    }

    QString sess = qEnvironmentVariable("XDG_SESSION_TYPE");
    if (sess.compare(QLatin1String("wayland"), Qt::CaseInsensitive) == 0) {
        sess = QStringLiteral("Wayland");
    } else if (sess.compare(QLatin1String("x11"), Qt::CaseInsensitive) == 0) {
        sess = QStringLiteral("X11");
    }
    return sess.isEmpty() ? de : QStringLiteral("%1 (%2)").arg(de, sess);
}

QString detectCpuShort()
{
    QFile f(QStringLiteral("/proc/cpuinfo"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QSysInfo::currentCpuArchitecture();
    }
    const QString data = QString::fromUtf8(f.readAll());
    QString model;
    int threads = 0;
    for (const QString &ln : data.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        if (ln.startsWith(QLatin1String("processor"))) {
            ++threads;
        } else if (model.isEmpty() && ln.startsWith(QLatin1String("model name"))) {
            model = ln.section(QLatin1Char(':'), 1).trimmed();
        }
    }
    if (model.isEmpty()) {
        return QSysInfo::currentCpuArchitecture();
    }
    static const QRegularExpression genRe(QStringLiteral("^\\d+(?:st|nd|rd|th)\\s+Gen\\s+"),
                                          QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression noiseRe(QStringLiteral("\\(R\\)|\\(TM\\)|\\bCPU\\b|\\bProcessor\\b|\\s+w/.*$"),
                                            QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression freqRe(QStringLiteral("\\s*@\\s*[\\d.]+\\s*[GM]Hz.*$"),
                                           QRegularExpression::CaseInsensitiveOption);
    model.remove(genRe);
    model.remove(freqRe);
    model.remove(noiseRe);
    model = model.simplified();
    if (model.size() > 28) {
        model = model.left(27).trimmed() + QChar(0x2026);
    }
    return threads > 0 ? QStringLiteral("%1 (%2t)").arg(model).arg(threads) : model;
}

QString detectGpuShort()
{
    QStringList gpuVendors;
    QDir drmDir(QStringLiteral("/sys/class/drm"));
    const QStringList cards = drmDir.entryList({QStringLiteral("card[0-9]*")}, QDir::Dirs, QDir::Name);
    for (const QString &card : cards) {
        if (card.contains(QLatin1Char('-'))) {
            continue;
        }
        QFile vf(drmDir.filePath(card + QStringLiteral("/device/vendor")));
        if (!vf.open(QIODevice::ReadOnly | QIODevice::Text)) {
            continue;
        }
        const QString v = QString::fromUtf8(vf.readAll()).trimmed().toLower();
        QString name;
        if (v == QLatin1String("0x8086")) name = QStringLiteral("Intel");
        else if (v == QLatin1String("0x10de")) name = QStringLiteral("NVIDIA");
        else if (v == QLatin1String("0x1002")) name = QStringLiteral("AMD");
        else if (v == QLatin1String("0x1af4") || v == QLatin1String("0x1234") || v == QLatin1String("0x15ad")) {
            name = QStringLiteral("Virtual GPU");
        }
        if (!name.isEmpty() && !gpuVendors.contains(name)) {
            gpuVendors.append(name);
        }
    }
    return gpuVendors.isEmpty() ? QStringLiteral("—") : gpuVendors.join(QStringLiteral(" + "));
}

QString detectMemoryShort()
{
    QFile memFile(QStringLiteral("/proc/meminfo"));
    if (!memFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QStringLiteral("—");
    }
    qint64 totalKib = 0;
    qint64 availKib = 0;
    const QString memData = QString::fromUtf8(memFile.readAll());
    for (const QString &ln : memData.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        if (ln.startsWith(QLatin1String("MemTotal:"))) {
            const QStringList toks = ln.simplified().split(QLatin1Char(' '));
            if (toks.size() >= 2) totalKib = toks[1].toLongLong();
        } else if (ln.startsWith(QLatin1String("MemAvailable:"))) {
            const QStringList toks = ln.simplified().split(QLatin1Char(' '));
            if (toks.size() >= 2) availKib = toks[1].toLongLong();
        }
    }
    if (totalKib <= 0) {
        return QStringLiteral("—");
    }
    const qint64 usedKib = qMax<qint64>(0, totalKib - availKib);
    const int pct = qBound(0, static_cast<int>((usedKib * 100) / totalKib), 100);
    return QStringLiteral("%1 / %2 (%3%)")
        .arg(MaintenanceEngine::formatBytes(usedKib * 1024),
             MaintenanceEngine::formatBytes(totalKib * 1024))
        .arg(pct);
}

int countInstalledXbpsPackagesFast()
{
    const QDir dbDir(QStringLiteral("/var/db/xbps"));
    const QStringList plists = dbDir.entryList({QStringLiteral("pkgdb-*.plist")}, QDir::Files, QDir::Name);
    if (plists.isEmpty()) {
        return -1;
    }
    QFile f(dbDir.filePath(plists.first()));
    if (!f.open(QIODevice::ReadOnly)) {
        return -1;
    }
    // Stream in 64 KB chunks with overlap instead of slurping ~2.7 MB into RAM at once.
    const QByteArray needle("<key>pkgver</key>");
    constexpr qint64 kChunkBytes = 64 * 1024;
    const qsizetype overlap = needle.size() - 1;
    QByteArray carry;
    int count = 0;
    while (!f.atEnd()) {
        const QByteArray chunk = f.read(kChunkBytes);
        if (chunk.isEmpty()) {
            break;
        }
        const QByteArray buf = carry.isEmpty() ? chunk : (carry + chunk);
        qsizetype pos = 0;
        while ((pos = buf.indexOf(needle, pos)) != -1) {
            ++count;
            pos += needle.size();
        }
        carry = (buf.size() >= overlap) ? buf.right(overlap) : buf;
    }
    return count;
}

int countActiveRunitServicesFast()
{
    const QDir svcDir(QStringLiteral("/var/service"));
    if (!svcDir.exists()) {
        return -1;
    }
    const QStringList entries = svcDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    return entries.size();
}

QString detectUptimeShort()
{
    QFile f(QStringLiteral("/proc/uptime"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QStringLiteral("—");
    }
    const QString first = QString::fromUtf8(f.readAll()).simplified().section(QLatin1Char(' '), 0, 0);
    bool ok = false;
    const qint64 secs = static_cast<qint64>(first.toDouble(&ok));
    if (!ok || secs < 0) {
        return QStringLiteral("—");
    }
    const qint64 days = secs / 86400;
    const qint64 hours = (secs % 86400) / 3600;
    const qint64 mins = (secs % 3600) / 60;
    if (days > 0) {
        return QStringLiteral("%1d %2h %3m").arg(days).arg(hours).arg(mins);
    }
    if (hours > 0) {
        return QStringLiteral("%1h %2m").arg(hours).arg(mins);
    }
    return QStringLiteral("%1m").arg(qMax<qint64>(1, mins));
}

// Unified Nexoid dialog header matching Confirm App Reset (40x40 icon top-left aligned
// flush with bold title + 2 px subtitle gap + 10 px icon-to-text spacing).
void addMaintDialogHeader(QDialog *dialog,
                          QVBoxLayout *outer,
                          const QString &iconName,
                          const QString &titleText,
                          const QColor &titleColor,
                          const QString &subtitleText,
                          const QString &mutedCol,
                          int dialogW)
{
    const int contentW = dialogW - 28; // 14 px left/right outer margins
    const int headerTextW = qMax(180, contentW - 50); // 40 px icon + 10 px spacing

    auto *headerRow = new QHBoxLayout();
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(10);

    auto *iconLbl = new QLabel(dialog);
    iconLbl->setFixedSize(40, 40);
    iconLbl->setAlignment(Qt::AlignCenter);
    iconLbl->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
    const QIcon icon = QIcon::fromTheme(iconName);
    if (!icon.isNull()) {
        iconLbl->setPixmap(icon.pixmap(QSize(40, 40), dialog->devicePixelRatioF()));
    }
    headerRow->addWidget(iconLbl, 0, Qt::AlignLeft | Qt::AlignTop);

    auto *headerCol = new QVBoxLayout();
    headerCol->setContentsMargins(0, 0, 0, 0);
    headerCol->setSpacing(2);

    auto *titleLbl = new QLabel(titleText, dialog);
    QFont titleFont = dialog->font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1.5);
    titleLbl->setFont(titleFont);
    if (titleColor.isValid()) {
        titleLbl->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(titleColor.name()));
    } else {
        titleLbl->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
    }
    NexoidUi::fixWrappedLabelHeight(titleLbl, headerTextW);
    headerCol->addWidget(titleLbl, 0, Qt::AlignLeft);

    if (!subtitleText.isEmpty()) {
        auto *subLbl = new QLabel(subtitleText, dialog);
        subLbl->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));
        NexoidUi::fixWrappedLabelHeight(subLbl, headerTextW);
        headerCol->addWidget(subLbl, 0, Qt::AlignLeft);
    }

    headerRow->addLayout(headerCol);
    headerRow->addStretch(1);
    outer->addLayout(headerRow);
}

// Sleek pixel-scrolled log/output container with crisp borders, transparent scroll corner,
// and zero bottom dead space when scrolled to the end (padding lives inside documentMargin).
QString buildPaddedLogViewStyle(const QString &selector,
                                const QString &baseBg,
                                const QString &borderCol,
                                const QColor &accent,
                                const QString &fgCol)
{
    return QStringLiteral(
               "%1 {"
               "  background-color: %2;"
               "  color: %7;"
               "  border: 1px solid %3;"
               "  border-radius: 5px;"
               "  padding: 2px 4px;"
               "  outline: none;"
               "  selection-background-color: rgba(%4, %5, %6, 85);"
               "  selection-color: %7;"
               "}"
               "%1:focus {"
               "  border: 1px solid %3;"
               "}"
               "%1 QAbstractScrollArea::corner,"
               "%1::corner {"
               "  background: transparent;"
               "}")
               .arg(selector, baseBg, borderCol)
               .arg(accent.red())
               .arg(accent.green())
               .arg(accent.blue())
               .arg(fgCol)
        + NexoidUi::buildBreezeScrollbarCss(selector, accent, true, 26, 3);
}

// Collapsible results tree styled with balanced log-output borders and Breeze scrollbars.
QString buildResultsTreeStyle(const QString &selector,
                              const QString &baseBg,
                              const QString &borderCol,
                              const QColor &accent,
                              const QString &fgCol)
{
    return QStringLiteral(
               "%1 {"
               "  background-color: %2;"
               "  color: %7;"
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
               "%1::item {"
               "  padding: 2px 6px;"
               "}")
               .arg(selector, baseBg, borderCol)
               .arg(accent.red())
               .arg(accent.green())
               .arg(accent.blue())
               .arg(fgCol)
        + NexoidUi::buildBreezeScrollbarCss(selector, accent, true, 26, 3);
}

class MaintCollapsibleHeaderButton final : public QAbstractButton
{
public:
    MaintCollapsibleHeaderButton(const QColor &normalColor,
                                 const QColor &hoverColor,
                                 const QColor &mutedColor,
                                 QWidget *parent = nullptr)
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
        m_iconLabel->setFixedSize(16, 16);
        m_iconLabel->setAlignment(Qt::AlignCenter);
        m_iconLabel->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
        row->addWidget(m_iconLabel, 0, Qt::AlignVCenter);
        row->addSpacing(5);

        m_titleLabel = new QLabel(this);
        QFont tf = m_titleLabel->font();
        tf.setBold(true);
        m_titleLabel->setFont(tf);
        m_titleLabel->setStyleSheet(
            QStringLiteral("QLabel { color: %1; background: transparent; }").arg(m_normalColor.name()));
        row->addWidget(m_titleLabel, 0, Qt::AlignVCenter);
        row->addSpacing(10);

        m_summaryLabel = new NexoidUi::ElidedLabel(this);
        QFont sf = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        sf.setPointSize(9);
        m_summaryLabel->setFont(sf);
        m_summaryLabel->setStyleSheet(
            QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedColor.name()));
        row->addWidget(m_summaryLabel, 1, Qt::AlignVCenter);
    }

    QLabel *iconLabel() const { return m_iconLabel; }
    QLabel *titleLabel() const { return m_titleLabel; }
    QLabel *summaryLabel() const { return m_summaryLabel; }

protected:
    void paintEvent(QPaintEvent *) override {}
    void enterEvent(QEnterEvent *e) override
    {
        QAbstractButton::enterEvent(e);
        if (m_titleLabel) {
            m_titleLabel->setStyleSheet(
                QStringLiteral("QLabel { color: %1; background: transparent; }").arg(m_hoverColor.name()));
        }
    }
    void leaveEvent(QEvent *e) override
    {
        QAbstractButton::leaveEvent(e);
        if (m_titleLabel) {
            m_titleLabel->setStyleSheet(
                QStringLiteral("QLabel { color: %1; background: transparent; }").arg(m_normalColor.name()));
        }
    }

private:
    QColor m_normalColor;
    QColor m_hoverColor;
    QLabel *m_iconLabel = nullptr;
    QLabel *m_titleLabel = nullptr;
    QLabel *m_summaryLabel = nullptr;
};

void setArrowIcon(QLabel *iconLabel, bool expanded)
{
    if (!iconLabel) {
        return;
    }
    const QIcon icon = QIcon::fromTheme(expanded ? QStringLiteral("arrow-down") : QStringLiteral("arrow-right"));
    iconLabel->setPixmap(icon.pixmap(QSize(14, 14), iconLabel->devicePixelRatioF()));
}

class ExclusionTreeItem final : public QTreeWidgetItem
{
public:
    explicit ExclusionTreeItem(QTreeWidget *parent)
        : QTreeWidgetItem(parent)
    {
    }

    explicit ExclusionTreeItem(QTreeWidgetItem *parent)
        : QTreeWidgetItem(parent)
    {
    }

    bool operator<(const QTreeWidgetItem &other) const override
    {
        if (parent() != nullptr) {
            return data(0, kExclChildOrderRole).toInt() < other.data(0, kExclChildOrderRole).toInt();
        }
        const QTreeWidget *tw = treeWidget();
        const int col = tw ? tw->sortColumn() : 0;
        if (col == 4) {
            const int a = data(4, kExclMatchesSortRole).toInt();
            const int b = other.data(4, kExclMatchesSortRole).toInt();
            if (a != b) {
                return a < b;
            }
        }
        return QString::localeAwareCompare(text(col), other.text(col)) < 0;
    }
};

QString formatIsoShort(const QString &iso)
{
    if (iso.trimmed().isEmpty()) {
        return {};
    }
    const QDateTime dt = QDateTime::fromString(iso, Qt::ISODate);
    if (!dt.isValid()) {
        return iso;
    }
    return QLocale().toString(dt.toLocalTime(), QLocale::ShortFormat);
}
} // namespace

MaintenancePanel::MaintenancePanel(const PaletteColors &colors, QWidget *parent)
    : QWidget(parent)
    , m_colors(colors)
{
    buildUi();
    m_filterRenderTimer = new QTimer(this);
    m_filterRenderTimer->setSingleShot(true);
    m_filterRenderTimer->setInterval(40);
    connect(m_filterRenderTimer, &QTimer::timeout, this, &MaintenancePanel::renderResultsView);
    resetResults();
    setRunningUi(false);
    setMode(MaintenanceMode::Check);
    updateMaintLogFooter();
}

MaintenancePanel::~MaintenancePanel()
{
    stopIfRunning(true);
}

bool MaintenancePanel::isSpanish() const
{
    return qApp && qApp->property("uiLanguage").toString() == QLatin1String("es_ES");
}

void MaintenancePanel::buildUi()
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString stripBg = palette().color(QPalette::Base).name();
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");

    auto *rootLayout = new QHBoxLayout(this);
    rootLayout->setContentsMargins(12, 10, 12, 10);
    rootLayout->setSpacing(0);

    m_splitter = new QSplitter(Qt::Horizontal, this);
    m_splitter->setObjectName(QStringLiteral("maintSplitter"));
    m_splitter->setChildrenCollapsible(false);
    m_splitter->setHandleWidth(8);
    m_splitter->setStyleSheet(
        QStringLiteral("QSplitter#maintSplitter::handle { background: transparent; }"));

    QWidget *leftPanel = buildLeftPanel();

    auto *rightPanel = new QWidget(m_splitter);
    auto *rightLayout = new QVBoxLayout(rightPanel);
    rightLayout->setContentsMargins(4, 0, 0, 0);
    rightLayout->setSpacing(10);

    // ---- Recessed status header card (2-row layout matching XBPS, AppImages, Orphans, Services & Log) ----
    m_statusCard = new QFrame(rightPanel);
    m_statusCard->setObjectName(QStringLiteral("maintStatusCard"));
    m_statusCard->setStyleSheet(
        QStringLiteral("QFrame#maintStatusCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(stripBg, borderCol));

    auto *cardLayout = new QHBoxLayout(m_statusCard);
    cardLayout->setContentsMargins(12, 8, 12, 8);
    cardLayout->setSpacing(12);

    auto *metaCol = new QVBoxLayout();
    metaCol->setContentsMargins(0, 0, 0, 0);
    metaCol->setSpacing(4);

    auto *titleRow = new QHBoxLayout();
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(8);

    m_statusTitlePill = new QFrame(m_statusCard);
    m_statusTitlePill->setObjectName(QStringLiteral("maintStatusTitlePill"));
    m_statusTitlePill->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    auto *titlePillLayout = new QHBoxLayout(m_statusTitlePill);
    titlePillLayout->setContentsMargins(9, 3, 9, 3);
    titlePillLayout->setSpacing(0);

    m_statusTitleLabel = new QLabel(tr("READY"), m_statusTitlePill);
    QFont titleFont = m_statusTitleLabel->font();
    titleFont.setBold(true);
    m_statusTitleLabel->setFont(titleFont);
    titlePillLayout->addWidget(m_statusTitleLabel, 0, Qt::AlignVCenter);
    titleRow->addWidget(m_statusTitlePill, 0, Qt::AlignVCenter);

    QFont subFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    subFont.setPointSizeF(qMax(8.5, subFont.pointSizeF() - 0.5));

    m_summaryMetaLabel = new QLabel(m_statusCard);
    m_summaryMetaLabel->setFont(subFont);
    m_summaryMetaLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_summaryMetaLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));
    m_summaryMetaLabel->hide();
    titleRow->addWidget(m_summaryMetaLabel, 0, Qt::AlignVCenter);
    titleRow->addStretch(1);
    metaCol->addLayout(titleRow);

    m_statusSubtitleLabel = new QLabel(tr("Select a maintenance mode and press Run to start."), m_statusCard);
    m_statusSubtitleLabel->setFont(subFont);
    m_statusSubtitleLabel->setWordWrap(true);
    m_statusSubtitleLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_statusSubtitleLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));
    metaCol->addWidget(m_statusSubtitleLabel);

    cardLayout->addLayout(metaCol, 1);

    QFont pillFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    pillFont.setPointSize(9);
    auto makePill = [&](const QColor &col) -> QLabel * {
        auto *lbl = new QLabel(m_statusCard);
        lbl->setFont(pillFont);
        lbl->setAlignment(Qt::AlignCenter);
        lbl->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        NexoidUi::styleSummaryPill(lbl, col);
        return lbl;
    };

    auto *pillsRow = new QHBoxLayout();
    pillsRow->setContentsMargins(0, 0, 0, 0);
    pillsRow->setSpacing(6);
    m_pillOk = makePill(m_colors.positive);
    m_pillWarn = makePill(m_colors.brandAccent);
    m_pillCrit = makePill(m_colors.critical);
    m_pillExcluded = makePill(m_colors.info);
    pillsRow->addWidget(m_pillOk, 0, Qt::AlignVCenter);
    pillsRow->addWidget(m_pillWarn, 0, Qt::AlignVCenter);
    pillsRow->addWidget(m_pillCrit, 0, Qt::AlignVCenter);
    pillsRow->addWidget(m_pillExcluded, 0, Qt::AlignVCenter);
    cardLayout->addLayout(pillsRow, 0);

    rightLayout->addWidget(m_statusCard);

    // ---- Inner sub-tabs: Results | Logs | Exclusions ----
    m_subTabs = new QTabWidget(rightPanel);
    m_subTabs->setFocusPolicy(Qt::NoFocus);
    m_subTabs->tabBar()->setFocusPolicy(Qt::NoFocus);
    m_subTabs->addTab(buildResultsSubPage(), tr("Results"));
    m_subTabs->addTab(buildLogsSubPage(), tr("Logs"));
    m_subTabs->addTab(buildExclusionsSubPage(), tr("Exclusions"));
    m_subTabs->setTabToolTip(
        kSubTabResults,
        tr("Collapsible color-coded maintenance sections styled like Nexoid's Log view. Click any finding line to add a manual exclusion."));
    m_subTabs->setTabToolTip(
        kSubTabLogs,
        tr("Dedicated chronological log for Maintenance runs, package updates, initramfs regeneration, and exclusion changes."));
    m_subTabs->setTabToolTip(
        kSubTabExclusions,
        tr("View and manage all built-in and manually added exclusions stored in the local database."));
    connect(m_subTabs, &QTabWidget::currentChanged, this, [this](int) {
        collapseDetails();
    });
    rightLayout->addWidget(m_subTabs, 1);

    m_splitter->addWidget(leftPanel);
    m_splitter->addWidget(rightPanel);
    m_splitter->setStretchFactor(0, 0);
    m_splitter->setStretchFactor(1, 1);
    m_splitter->setSizes({356, 1144});

    rootLayout->addWidget(m_splitter, 1);
}

QWidget *MaintenancePanel::buildLeftPanel()
{
    auto *container = new QWidget(m_splitter);
    container->setMinimumWidth(348);
    auto *outerLayout = new QVBoxLayout(container);
    outerLayout->setContentsMargins(0, 0, 4, 0);
    outerLayout->setSpacing(8);

    auto *scroll = new QScrollArea(container);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setBackgroundRole(QPalette::Window);
    scroll->viewport()->setBackgroundRole(QPalette::Window);

    auto *panel = new QWidget(scroll);
    panel->setBackgroundRole(QPalette::Window);
    auto *content = new QVBoxLayout(panel);
    content->setContentsMargins(0, 0, 2, 0);
    content->setSpacing(10);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString cardBorder = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");

    const QString groupCardStyle =
        QStringLiteral("QGroupBox#maintSystemCard, QGroupBox#maintModeCard, QGroupBox#maintOptionsCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px;"
                       " margin-top: 10px;"
                       " padding-top: 8px;"
                       " font-weight: 600;"
                       "}"
                       "QGroupBox#maintSystemCard::title, QGroupBox#maintModeCard::title, QGroupBox#maintOptionsCard::title {"
                       " subcontrol-origin: margin;"
                       " subcontrol-position: top left;"
                       " left: 12px;"
                       " padding: 0 6px;"
                       "}"
                       "QGroupBox#maintSystemCard QLabel#maintSysRow,"
                       "QGroupBox#maintModeCard QRadioButton,"
                       "QGroupBox#maintOptionsCard QCheckBox {"
                       " font-weight: normal;"
                       " background: transparent;"
                       "}"
                       "QGroupBox#maintOptionsCard QCheckBox:disabled {"
                       " color: %3;"
                       "}")
            .arg(cardBg, cardBorder, m_colors.muted.name());

    // ---- Brief System Info card (above Mode, tight left-aligned inline rows) ----
    m_systemBox = new QGroupBox(tr("System"), panel);
    m_systemBox->setObjectName(QStringLiteral("maintSystemCard"));
    m_systemBox->setStyleSheet(groupCardStyle);
    auto *sysLayout = new QVBoxLayout(m_systemBox);
    sysLayout->setContentsMargins(12, 6, 12, 10);
    sysLayout->setSpacing(3);

    QFont sysFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    sysFont.setPointSizeF(qMax(8.5, sysFont.pointSizeF() - 0.5));
    const QString fgHex = palette().color(QPalette::WindowText).name();

    auto makeSysRow = [&]() -> QLabel * {
        auto *lbl = new QLabel(m_systemBox);
        lbl->setObjectName(QStringLiteral("maintSysRow"));
        lbl->setFont(sysFont);
        lbl->setTextFormat(Qt::RichText);
        lbl->setWordWrap(false);
        lbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        lbl->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        lbl->setMinimumWidth(0);
        lbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        lbl->setStyleSheet(QStringLiteral("QLabel#maintSysRow { color: %1; background: transparent; }").arg(fgHex));
        sysLayout->addWidget(lbl);
        return lbl;
    };

    m_sysRowHost = makeSysRow();
    m_sysRowKernel = makeSysRow();
    m_sysRowSession = makeSysRow();
    m_sysRowCpu = makeSysRow();
    m_sysRowGpu = makeSysRow();
    m_sysRowMemory = makeSysRow();
    m_sysRowRoot = makeSysRow();
    m_sysRowPackages = makeSysRow();
    m_sysRowUptime = makeSysRow();
    content->addWidget(m_systemBox);

    // ---- Mode card ----
    m_modeBox = new QGroupBox(tr("Mode"), panel);
    m_modeBox->setObjectName(QStringLiteral("maintModeCard"));
    m_modeBox->setStyleSheet(groupCardStyle);
    auto *modeLayout = new QVBoxLayout(m_modeBox);
    modeLayout->setContentsMargins(12, 8, 12, 10);
    modeLayout->setSpacing(5);

    m_modeGroup = new QButtonGroup(this);
    m_modeGroup->setExclusive(true);

    const MaintenanceMode modes[] = {
        MaintenanceMode::Check,
        MaintenanceMode::Clean,
        MaintenanceMode::Full,
        MaintenanceMode::Logs,
        MaintenanceMode::Gpu,
        MaintenanceMode::QuickUpdate,
    };
    for (MaintenanceMode mode : modes) {
        if (mode == MaintenanceMode::QuickUpdate) {
            auto *divider = new QFrame(m_modeBox);
            divider->setFrameShape(QFrame::NoFrame);
            divider->setFixedHeight(1);
            divider->setStyleSheet(QStringLiteral("QFrame { background-color: %1; border: none; }").arg(cardBorder));
            modeLayout->addSpacing(3);
            modeLayout->addWidget(divider);
            modeLayout->addSpacing(3);
        }
        QString radioText = modeLabel(mode);
        radioText.replace(QLatin1Char('&'), QStringLiteral("&&"));
        auto *radio = new QRadioButton(radioText, m_modeBox);
        radio->setToolTip(modeDescription(mode));
        m_modeGroup->addButton(radio, static_cast<int>(mode));
        m_modeRadios[static_cast<int>(mode)] = radio;
        modeLayout->addWidget(radio);
    }

    connect(m_modeGroup, &QButtonGroup::idToggled, this, [this](int, bool checked) {
        if (checked) {
            onModeChanged();
        }
    });

    content->addWidget(m_modeBox);

    // ---- Options card ----
    m_optionsBox = new QGroupBox(tr("Options"), panel);
    m_optionsBox->setObjectName(QStringLiteral("maintOptionsCard"));
    m_optionsBox->setStyleSheet(groupCardStyle);
    auto *optionsLayout = new QVBoxLayout(m_optionsBox);
    optionsLayout->setContentsMargins(12, 8, 12, 12);
    optionsLayout->setSpacing(6);

    auto makeCheck = [&](const QString &text, const QString &tip) {
        auto *cb = new QCheckBox(text, m_optionsBox);
        cb->setToolTip(tip);
        connect(cb, &QCheckBox::toggled, this, &MaintenancePanel::onOptionChanged);
        optionsLayout->addWidget(cb);
        return cb;
    };

    m_optDeep = makeCheck(
        tr("Deep clean"),
        tr("Clean/Full only: XBPS -OO & full cache purge prompt, purge all old kernels, active socklog rotation, "
           "Mesa/NVIDIA/Qt/QML/GStreamer/DrKonqi/KDE Plasma caches (auto-rebuilt via fc-cache & kbuildsycoca6), "
           "expanded Flatpak app caches & flatpak repair, opt-in shell histories, developer/container & Steam/Vulkan caches, "
           "safe broken user symlinks, closed-browser SQLite VACUUM, and multi-SSD/NVMe fstrim."));
    m_optDryRun = makeCheck(
        tr("Dry run"),
        tr("Clean/Full/Quick update only: preview every action without deleting or modifying anything."));
    m_optYes = makeCheck(
        tr("Auto-confirm all prompts"),
        tr("Clean/Full/Quick update only: answer Yes to every confirmation prompt automatically. "
           "Not remembered between launches."));
    m_optNoSudo = makeCheck(
        tr("No sudo"),
        tr("Run user-level checks and cleanup only without prompting for sudo privileges."));
    m_optShowExcluded = makeCheck(
        tr("Show excluded / ignored items"),
        tr("Check/Full/System logs: display items matched and suppressed by active exclusion rules in Results."));
    m_optVerbose = makeCheck(
        tr("Verbose"),
        tr("Show additional diagnostic and package-stream details in Results and Maintenance Logs."));

    content->addWidget(m_optionsBox);
    content->addStretch(1);

    scroll->setWidget(panel);
    outerLayout->addWidget(scroll, 1);

    // ---- Primary actions pinned cleanly at the bottom: Run / Stop ----
    auto *buttonsRow = new QHBoxLayout();
    buttonsRow->setContentsMargins(0, 0, 0, 0);
    buttonsRow->setSpacing(8);

    m_runButton = new QPushButton(QIcon::fromTheme(QStringLiteral("media-playback-start")),
                                  tr("Run Check"),
                                  container);
    m_runButton->setMinimumHeight(32);
    m_runButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_runButton->setToolTip(tr("Run the selected maintenance mode"));
    connect(m_runButton, &QPushButton::clicked, this, &MaintenancePanel::onRunClicked);
    buttonsRow->addWidget(m_runButton, 1);

    m_stopButton = new QPushButton(QIcon::fromTheme(QStringLiteral("process-stop")),
                                   tr("Stop"),
                                   container);
    m_stopButton->setMinimumHeight(32);
    m_stopButton->setToolTip(tr("Stop the running maintenance job"));
    m_stopButton->setEnabled(false);
    connect(m_stopButton, &QPushButton::clicked, this, &MaintenancePanel::onStopClicked);
    buttonsRow->addWidget(m_stopButton, 0);

    outerLayout->addLayout(buttonsRow);
    return container;
}

QWidget *MaintenancePanel::buildResultsSubPage()
{
    auto *page = new QWidget(m_subTabs);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString stripBg = palette().color(QPalette::Base).name();
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QString fgCol = palette().color(QPalette::WindowText).name();
    const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);

    // ---- Filter & wrap bar ----
    auto *filterRow = new QHBoxLayout();
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(8);

    m_resultsSearchEdit = new QLineEdit(page);
    m_resultsSearchEdit->setPlaceholderText(tr("Filter maintenance results…"));
    m_resultsSearchEdit->setClearButtonEnabled(true);
    NexoidUi::addBreezeSearchIcon(m_resultsSearchEdit);
    connect(m_resultsSearchEdit, &QLineEdit::textChanged, this, &MaintenancePanel::onResultsFilterChanged);
    filterRow->addWidget(m_resultsSearchEdit, 1);

    m_resultsLevelFilter = new QComboBox(page);
    m_resultsLevelFilter->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_resultsLevelFilter->addItem(tr("All Results"), QStringLiteral("all"));
    m_resultsLevelFilter->addItem(tr("Issues (WARN / CRIT)"), QStringLiteral("issues"));
    m_resultsLevelFilter->addItem(tr("Critical Only"), QStringLiteral("crit"));
    m_resultsLevelFilter->addItem(tr("Warnings Only"), QStringLiteral("warn"));
    m_resultsLevelFilter->addItem(tr("OK Only"), QStringLiteral("ok"));
    m_resultsLevelFilter->addItem(tr("Info Only"), QStringLiteral("info"));
    m_resultsLevelFilter->addItem(tr("Excluded Only"), QStringLiteral("excluded"));
    m_resultsLevelFilter->setMinimumWidth(145);
    connect(m_resultsLevelFilter, &QComboBox::currentIndexChanged, this, &MaintenancePanel::onResultsFilterChanged);
    filterRow->addWidget(m_resultsLevelFilter, 0);

    m_resultsWrapCheck = new QCheckBox(tr("Wrap lines"), page);
    m_resultsWrapCheck->setChecked(false);
    m_resultsWrapCheck->setToolTip(tr("Wrap long result lines to fit the panel width"));
    connect(m_resultsWrapCheck, &QCheckBox::toggled, this, [this](bool checked) {
        applyResultsWrapMode(checked);
    });
    filterRow->addWidget(m_resultsWrapCheck, 0, Qt::AlignVCenter);

    layout->addLayout(filterRow);

    // ---- Results stack: Centered bordered empty frame vs Collapsible log-styled QTreeWidget ----
    m_resultsStack = new QStackedWidget(page);

    auto *placeholderCard = new QFrame(m_resultsStack);
    placeholderCard->setObjectName(QStringLiteral("maintResultsEmptyCard"));
    placeholderCard->setStyleSheet(
        QStringLiteral("QFrame#maintResultsEmptyCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(stripBg, borderCol));
    auto *phLayout = new QVBoxLayout(placeholderCard);
    phLayout->setContentsMargins(32, 32, 32, 32);
    phLayout->setSpacing(10);
    phLayout->addStretch(1);

    auto *phIcon = new QLabel(placeholderCard);
    phIcon->setAlignment(Qt::AlignCenter);
    phIcon->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
    phIcon->setPixmap(QIcon::fromTheme(QStringLiteral("dialog-question"))
                          .pixmap(QSize(64, 64), devicePixelRatioF()));
    phLayout->addWidget(phIcon, 0, Qt::AlignHCenter);

    m_resultsEmptyTitle = new QLabel(tr("No maintenance results yet"), placeholderCard);
    QFont phFont = m_resultsEmptyTitle->font();
    phFont.setPointSizeF(phFont.pointSizeF() + 2.0);
    phFont.setWeight(QFont::DemiBold);
    m_resultsEmptyTitle->setFont(phFont);
    m_resultsEmptyTitle->setAlignment(Qt::AlignCenter);
    m_resultsEmptyTitle->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
    phLayout->addWidget(m_resultsEmptyTitle, 0, Qt::AlignHCenter);

    m_resultsEmptySub = new QLabel(
        tr("Choose a mode on the left and press Run. Results stream here in collapsible sections, and you can exclude any finding locally."),
        placeholderCard);
    m_resultsEmptySub->setAlignment(Qt::AlignCenter);
    m_resultsEmptySub->setWordWrap(true);
    m_resultsEmptySub->setMaximumWidth(560);
    m_resultsEmptySub->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_resultsEmptySub->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));

    auto *phRow = new QHBoxLayout();
    phRow->setContentsMargins(0, 0, 0, 0);
    phRow->addStretch(1);
    phRow->addWidget(m_resultsEmptySub, 100);
    phRow->addStretch(1);
    phLayout->addLayout(phRow);
    phLayout->addStretch(1);

    m_resultsStack->addWidget(placeholderCard);

    m_resultsTree = new MouseMultiSelectTreeWidget(m_resultsStack);
    m_resultsTree->setObjectName(QStringLiteral("maintResultsTree"));
    m_resultsTree->setColumnCount(1);
    m_resultsTree->setHeaderHidden(true);
    m_resultsTree->setRootIsDecorated(true);
    m_resultsTree->setItemsExpandable(true);
    m_resultsTree->setExpandsOnDoubleClick(true);
    m_resultsTree->setIndentation(16);
    m_resultsTree->setAlternatingRowColors(false);
    m_resultsTree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_resultsTree->setAllColumnsShowFocus(true);
    m_resultsTree->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_resultsTree->setTextElideMode(Qt::ElideNone);
    m_resultsTree->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_resultsTree->setItemDelegate(new ResultItemDelegate(m_resultsTree, m_colors.muted, m_resultsTree));
    m_resultsTree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_resultsTree->setStyleSheet(buildResultsTreeStyle(
        QStringLiteral("QTreeWidget#maintResultsTree"), stripBg, borderCol, accent, fgCol));
    applyResultsWrapMode(false);
    connect(m_resultsTree, &QTreeWidget::itemSelectionChanged, this, &MaintenancePanel::onResultsSelectionChanged);
    connect(m_resultsTree, &QTreeWidget::customContextMenuRequested, this, &MaintenancePanel::onResultsContextMenu);
    m_resultsStack->addWidget(m_resultsTree);

    layout->addWidget(m_resultsStack, 1);

    // ---- Footer action bar ----
    auto *footerRow = new QHBoxLayout();
    footerRow->setContentsMargins(0, 0, 0, 0);
    footerRow->setSpacing(8);

    m_resultsHintLabel = new QLabel(
        tr("Select findings (Ctrl/Shift + click) or a section to exclude locally."),
        page);
    m_resultsHintLabel->setMinimumWidth(0);
    m_resultsHintLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));
    footerRow->addWidget(m_resultsHintLabel, 1, Qt::AlignVCenter);

    m_copyResultBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-copy")), tr("Copy Line"), page);
    m_copyResultBtn->setMinimumHeight(30);
    m_copyResultBtn->setToolTip(tr("Copy the selected result line to the clipboard"));
    m_copyResultBtn->setEnabled(false);
    connect(m_copyResultBtn, &QPushButton::clicked, this, &MaintenancePanel::onCopyResultLineClicked);
    footerRow->addWidget(m_copyResultBtn, 0);

    m_excludeSelectedBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("list-add")),
                                           tr("Exclude Selected…"),
                                           page);
    m_excludeSelectedBtn->setMinimumHeight(30);
    m_excludeSelectedBtn->setToolTip(
        tr("Add the selected finding or log line to the local exclusions database so future runs ignore it"));
    m_excludeSelectedBtn->setEnabled(false);
    connect(m_excludeSelectedBtn, &QPushButton::clicked, this, &MaintenancePanel::onExcludeSelectedClicked);
    footerRow->addWidget(m_excludeSelectedBtn, 0);

    layout->addLayout(footerRow);
    return page;
}

QWidget *MaintenancePanel::buildLogsSubPage()
{
    auto *page = new QWidget(m_subTabs);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString stripBg = palette().color(QPalette::Base).name();
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QString fgCol = palette().color(QPalette::WindowText).name();
    const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);

    // ---- Search & severity filter bar ----
    auto *filterRow = new QHBoxLayout();
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(8);

    m_maintLogSearchEdit = new QLineEdit(page);
    m_maintLogSearchEdit->setPlaceholderText(tr("Filter maintenance log entries…"));
    m_maintLogSearchEdit->setClearButtonEnabled(true);
    NexoidUi::addBreezeSearchIcon(m_maintLogSearchEdit);
    connect(m_maintLogSearchEdit, &QLineEdit::textChanged, this, &MaintenancePanel::onMaintLogFilterChanged);
    filterRow->addWidget(m_maintLogSearchEdit, 1);

    m_maintLogLevelFilter = new QComboBox(page);
    m_maintLogLevelFilter->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_maintLogLevelFilter->addItem(tr("All Levels"), QStringLiteral("all"));
    m_maintLogLevelFilter->addItem(tr("Success"), QStringLiteral("success"));
    m_maintLogLevelFilter->addItem(tr("Info"), QStringLiteral("info"));
    m_maintLogLevelFilter->addItem(tr("Warnings"), QStringLiteral("warning"));
    m_maintLogLevelFilter->addItem(tr("Errors"), QStringLiteral("error"));
    m_maintLogLevelFilter->setMinimumWidth(120);
    connect(m_maintLogLevelFilter, &QComboBox::currentIndexChanged, this, &MaintenancePanel::onMaintLogFilterChanged);
    filterRow->addWidget(m_maintLogLevelFilter, 0);

    m_maintLogWrapCheck = new QCheckBox(tr("Wrap lines"), page);
    m_maintLogWrapCheck->setChecked(false);
    m_maintLogWrapCheck->setToolTip(tr("Wrap long log lines to fit the panel width"));
    connect(m_maintLogWrapCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_maintLogView) {
            m_maintLogView->setLineWrapMode(checked ? QTextEdit::WidgetWidth : QTextEdit::NoWrap);
        }
    });
    filterRow->addWidget(m_maintLogWrapCheck, 0, Qt::AlignVCenter);

    layout->addLayout(filterRow);

    // ---- Dedicated pixel-scrolled Maintenance log view ----
    m_maintLogView = new QTextEdit(page);
    m_maintLogView->setObjectName(QStringLiteral("maintLogView"));
    m_maintLogView->setReadOnly(true);
    m_maintLogView->setLineWrapMode(QTextEdit::NoWrap);
    m_maintLogView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_maintLogView->document()->setDocumentMargin(6);
    m_maintLogView->setPlaceholderText(
        tr("Maintenance diagnostics, cleanup steps, package updates, initramfs output, and exclusion updates appear here."));
    m_maintLogView->setStyleSheet(buildPaddedLogViewStyle(
        QStringLiteral("QTextEdit#maintLogView"), stripBg, borderCol, accent, fgCol));
    layout->addWidget(m_maintLogView, 1);

    // ---- Footer action bar ----
    auto *footerRow = new QHBoxLayout();
    footerRow->setContentsMargins(0, 0, 0, 0);
    footerRow->setSpacing(8);

    m_maintLogCountLabel = new NexoidUi::ElidedLabel(page);
    m_maintLogCountLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));
    footerRow->addWidget(m_maintLogCountLabel, 1, Qt::AlignVCenter);

    m_maintLogExportBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("document-save")), tr("Export Log…"), page);
    m_maintLogExportBtn->setMinimumHeight(30);
    m_maintLogExportBtn->setToolTip(tr("Save the Maintenance log to a text file"));
    connect(m_maintLogExportBtn, &QPushButton::clicked, this, &MaintenancePanel::onMaintLogExportClicked);
    footerRow->addWidget(m_maintLogExportBtn);

    m_maintLogCopyBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-copy")), tr("Copy"), page);
    m_maintLogCopyBtn->setMinimumHeight(30);
    m_maintLogCopyBtn->setToolTip(tr("Copy visible Maintenance log entries to the clipboard"));
    connect(m_maintLogCopyBtn, &QPushButton::clicked, this, &MaintenancePanel::onMaintLogCopyClicked);
    footerRow->addWidget(m_maintLogCopyBtn);

    m_maintLogClearBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-clear")), tr("Clear"), page);
    m_maintLogClearBtn->setMinimumHeight(30);
    m_maintLogClearBtn->setToolTip(tr("Clear the Maintenance log"));
    connect(m_maintLogClearBtn, &QPushButton::clicked, this, &MaintenancePanel::onMaintLogClearClicked);
    footerRow->addWidget(m_maintLogClearBtn);

    layout->addLayout(footerRow);
    return page;
}

QWidget *MaintenancePanel::buildExclusionsSubPage()
{
    auto *page = new QWidget(m_subTabs);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString stripBg = palette().color(QPalette::Base).name();
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QString fgCol = palette().color(QPalette::WindowText).name();
    const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);

    // ---- Search & filter bar ----
    auto *filterRow = new QHBoxLayout();
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(8);

    m_exclSearchEdit = new QLineEdit(page);
    m_exclSearchEdit->setPlaceholderText(tr("Filter exclusions by label, pattern, scope, or reason…"));
    m_exclSearchEdit->setClearButtonEnabled(true);
    NexoidUi::addBreezeSearchIcon(m_exclSearchEdit);
    connect(m_exclSearchEdit, &QLineEdit::textChanged, this, &MaintenancePanel::onExclFilterChanged);
    filterRow->addWidget(m_exclSearchEdit, 1);

    m_exclScopeFilter = new QComboBox(page);
    m_exclScopeFilter->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_exclScopeFilter->addItem(tr("All Scopes"), QStringLiteral("all"));
    m_exclScopeFilter->addItem(tr("Log lines"), QStringLiteral("log"));
    m_exclScopeFilter->addItem(tr("XBPS integrity"), QStringLiteral("xbps"));
    m_exclScopeFilter->addItem(tr("Diagnostic checks"), QStringLiteral("check"));
    m_exclScopeFilter->addItem(tr("All scopes (merged)"), QStringLiteral("any"));
    m_exclScopeFilter->setMinimumWidth(135);
    connect(m_exclScopeFilter, &QComboBox::currentIndexChanged, this, &MaintenancePanel::onExclFilterChanged);
    filterRow->addWidget(m_exclScopeFilter, 0);

    m_exclStateFilter = new QComboBox(page);
    m_exclStateFilter->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_exclStateFilter->addItem(tr("All Sources"), QStringLiteral("all"));
    m_exclStateFilter->addItem(tr("Manual only"), QStringLiteral("manual"));
    m_exclStateFilter->addItem(tr("Built-in only"), QStringLiteral("builtin"));
    m_exclStateFilter->addItem(tr("Enabled"), QStringLiteral("enabled"));
    m_exclStateFilter->addItem(tr("Disabled"), QStringLiteral("disabled"));
    m_exclStateFilter->addItem(tr("Matched in last run"), QStringLiteral("matched"));
    m_exclStateFilter->setMinimumWidth(145);
    connect(m_exclStateFilter, &QComboBox::currentIndexChanged, this, &MaintenancePanel::onExclFilterChanged);
    filterRow->addWidget(m_exclStateFilter, 0);

    layout->addLayout(filterRow);

    // ---- Exclusions tree ----
    m_exclTree = new QTreeWidget(page);
    m_exclTree->setObjectName(QStringLiteral("maintExclusionsTree"));
    m_exclTree->setColumnCount(5);
    m_exclTree->setHeaderLabels({tr("Exclusion / Rule"), tr("Scope"), tr("Pattern"), tr("Source"), tr("Matches")});
    m_exclTree->setRootIsDecorated(true);
    m_exclTree->setUniformRowHeights(false);
    m_exclTree->setAlternatingRowColors(false);
    m_exclTree->setSortingEnabled(true);
    m_exclTree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_exclTree->setAllColumnsShowFocus(true);
    m_exclTree->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_exclTree->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_exclTree->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_exclTree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_exclTree->header()->setStretchLastSection(false);
    m_exclTree->header()->setMinimumSectionSize(76);
    m_exclTree->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    m_exclTree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_exclTree->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_exclTree->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_exclTree->header()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    m_exclTree->setColumnWidth(0, 220);
    m_exclTree->setItemDelegateForColumn(
        3, new ExclusionSourceDelegate(m_colors.critical, m_colors.positive, dark, m_exclTree));
    m_exclTree->setStyleSheet(NexoidUi::buildIntegratedTableStyle(
        QStringLiteral("QTreeWidget#maintExclusionsTree"), stripBg, borderCol, accent, fgCol, mutedCol, dark, true, 0));
    connect(m_exclTree, &QTreeWidget::itemSelectionChanged, this, &MaintenancePanel::onExclSelectionChanged);
    connect(m_exclTree, &QTreeWidget::itemChanged, this, &MaintenancePanel::onExclItemChanged);
    connect(m_exclTree, &QTreeWidget::customContextMenuRequested, this, &MaintenancePanel::onExclContextMenu);
    layout->addWidget(m_exclTree, 1);

    // ---- Collapsible Exclusion Details card ----
    m_exclDetailsCard = new QFrame(page);
    m_exclDetailsCard->setObjectName(QStringLiteral("maintExclDetailsCard"));
    m_exclDetailsCard->setStyleSheet(
        QStringLiteral("QFrame#maintExclDetailsCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(cardBg, borderCol));

    auto *detailsOuter = new QVBoxLayout(m_exclDetailsCard);
    detailsOuter->setContentsMargins(12, 6, 12, 6);
    detailsOuter->setSpacing(6);

    auto *hdrBtn = new MaintCollapsibleHeaderButton(m_colors.normal, accent, m_colors.muted, m_exclDetailsCard);
    m_exclDetailsToggleBtn = hdrBtn;
    m_exclDetailsToggleIcon = hdrBtn->iconLabel();
    m_exclDetailsToggleText = hdrBtn->titleLabel();
    m_exclDetailsSummary = hdrBtn->summaryLabel();
    setArrowIcon(m_exclDetailsToggleIcon, false);
    m_exclDetailsToggleText->setText(tr("View details"));
    detailsOuter->addWidget(hdrBtn);

    m_exclDetailsBody = new QWidget(m_exclDetailsCard);
    m_exclDetailsBody->setObjectName(QStringLiteral("maintExclDetailsBody"));
    m_exclDetailsBody->setStyleSheet(QStringLiteral("QWidget#maintExclDetailsBody { background: transparent; }"));
    auto *detailsLayout = new QVBoxLayout(m_exclDetailsBody);
    detailsLayout->setContentsMargins(2, 0, 2, 4);
    detailsLayout->setSpacing(6);

    auto *divider = new QFrame(m_exclDetailsBody);
    divider->setFrameShape(QFrame::NoFrame);
    divider->setFixedHeight(1);
    divider->setStyleSheet(QStringLiteral("QFrame { background-color: %1; border: none; }").arg(borderCol));
    detailsLayout->addWidget(divider);

    QFont subFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    subFont.setPointSizeF(qMax(8.5, subFont.pointSizeF() - 0.5));
    QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    monoFont.setPointSize(9);

    m_exclDetailsReason = new QLabel(m_exclDetailsBody);
    m_exclDetailsReason->setWordWrap(true);
    m_exclDetailsReason->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_exclDetailsReason->setFont(subFont);
    m_exclDetailsReason->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(fgCol));
    detailsLayout->addWidget(m_exclDetailsReason);

    auto makeMetaPill = [&](const QColor &col) {
        auto *lbl = new QLabel(m_exclDetailsBody);
        lbl->setFont(monoFont);
        lbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        NexoidUi::styleSummaryPill(lbl, col);
        lbl->hide();
        return lbl;
    };

    auto *pillsRow = new NexoidUi::FlowLayout(nullptr, 0, 6, 6);
    m_exclPillMatch = makeMetaPill(m_colors.info);
    m_exclPillScope = makeMetaPill(m_colors.brandAccent);
    m_exclPillSource = makeMetaPill(m_colors.positive);
    m_exclPillHost = makeMetaPill(m_colors.muted);
    m_exclPillStats = makeMetaPill(m_colors.muted);
    pillsRow->addWidget(m_exclPillMatch);
    pillsRow->addWidget(m_exclPillScope);
    pillsRow->addWidget(m_exclPillSource);
    pillsRow->addWidget(m_exclPillHost);
    pillsRow->addWidget(m_exclPillStats);
    detailsLayout->addLayout(pillsRow);

    m_exclContentHeader = new QLabel(m_exclDetailsBody);
    QFont chf = subFont;
    chf.setBold(true);
    m_exclContentHeader->setFont(chf);
    m_exclContentHeader->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));
    m_exclContentHeader->hide();
    detailsLayout->addWidget(m_exclContentHeader);

    m_exclContentView = new QTextEdit(m_exclDetailsBody);
    m_exclContentView->setObjectName(QStringLiteral("maintExclContentView"));
    m_exclContentView->setReadOnly(true);
    m_exclContentView->setAcceptRichText(false);
    m_exclContentView->setLineWrapMode(QTextEdit::NoWrap);
    m_exclContentView->setFont(monoFont);
    m_exclContentView->document()->setDocumentMargin(4);
    m_exclContentView->setMaximumHeight(116);
    m_exclContentView->setStyleSheet(buildPaddedLogViewStyle(
        QStringLiteral("QTextEdit#maintExclContentView"), stripBg, borderCol, accent, fgCol));
    m_exclContentView->hide();
    detailsLayout->addWidget(m_exclContentView);

    m_exclDbPathLabel = new QLabel(m_exclDetailsBody);
    m_exclDbPathLabel->setFont(monoFont);
    m_exclDbPathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_exclDbPathLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));
    detailsLayout->addWidget(m_exclDbPathLabel);

    m_exclDetailsBody->hide();
    detailsOuter->addWidget(m_exclDetailsBody);

    connect(hdrBtn, &QAbstractButton::toggled, this, [this](bool expanded) {
        m_exclDetailsExpanded = expanded;
        setArrowIcon(m_exclDetailsToggleIcon, expanded);
        if (m_exclDetailsToggleText) {
            m_exclDetailsToggleText->setText(expanded ? tr("Hide details") : tr("View details"));
        }
        if (m_exclDetailsBody) {
            m_exclDetailsBody->setVisible(expanded);
        }
    });

    m_exclDetailsCard->hide();
    layout->addWidget(m_exclDetailsCard);

    // ---- Footer action bar ----
    auto *footerRow = new QHBoxLayout();
    footerRow->setContentsMargins(0, 0, 0, 0);
    footerRow->setSpacing(8);

    m_exclSummaryLabel = new NexoidUi::ElidedLabel(page);
    m_exclSummaryLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));
    footerRow->addWidget(m_exclSummaryLabel, 1, Qt::AlignVCenter);

    m_exclBackupBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("document-save")), tr("Backup…"), page);
    m_exclBackupBtn->setMinimumHeight(30);
    m_exclBackupBtn->setToolTip(tr("Save a JSON backup copy of your local exclusions database"));
    connect(m_exclBackupBtn, &QPushButton::clicked, this, &MaintenancePanel::onBackupExclusionsClicked);
    footerRow->addWidget(m_exclBackupBtn);

    m_exclRestoreBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("document-open")), tr("Restore…"), page);
    m_exclRestoreBtn->setMinimumHeight(30);
    m_exclRestoreBtn->setToolTip(tr("Load and restore exclusions from a saved JSON backup file"));
    connect(m_exclRestoreBtn, &QPushButton::clicked, this, &MaintenancePanel::onRestoreExclusionsClicked);
    footerRow->addWidget(m_exclRestoreBtn);

    m_exclResetBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-undo")), tr("Reset Defaults…"), page);
    m_exclResetBtn->setMinimumHeight(30);
    m_exclResetBtn->setToolTip(tr("Restore built-in Void Linux + KDE exclusions to their default enabled state"));
    connect(m_exclResetBtn, &QPushButton::clicked, this, &MaintenancePanel::onResetDefaultsClicked);
    footerRow->addWidget(m_exclResetBtn);

    m_exclRemoveBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")), tr("Remove"), page);
    m_exclRemoveBtn->setObjectName(QStringLiteral("maintRemoveExclBtn"));
    m_exclRemoveBtn->setMinimumHeight(30);
    m_exclRemoveBtn->setToolTip(tr("Permanently remove the selected manual exclusion from the local database"));
    m_exclRemoveBtn->setEnabled(false);
    const QColor redCol = m_colors.critical;
    const QString redText = dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d");
    m_exclRemoveBtn->setStyleSheet(
        QStringLiteral("QPushButton#maintRemoveExclBtn {"
                       "  background-color: rgba(%1, %2, %3, 45);"
                       "  color: %4;"
                       "  border: 1px solid rgba(%1, %2, %3, 185);"
                       "  border-radius: 4px;"
                       "  padding: 4px 12px;"
                       "  font-weight: 600;"
                       "}"
                       "QPushButton#maintRemoveExclBtn:hover {"
                       "  background-color: rgba(%1, %2, %3, 195);"
                       "  border: 1px solid %5;"
                       "  color: #ffffff;"
                       "}"
                       "QPushButton#maintRemoveExclBtn:pressed {"
                       "  background-color: %5;"
                       "  color: #ffffff;"
                       "}"
                       "QPushButton#maintRemoveExclBtn:disabled {"
                       "  background-color: transparent;"
                       "  color: rgba(154, 164, 174, 115);"
                       "  border: 1px solid rgba(154, 164, 174, 65);"
                       "}")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue())
            .arg(redText, redCol.name()));
    connect(m_exclRemoveBtn, &QPushButton::clicked, this, &MaintenancePanel::onRemoveExclusionClicked);
    footerRow->addWidget(m_exclRemoveBtn);

    layout->addLayout(footerRow);
    return page;
}

// ---------------------------------------------------------------------------
// Settings & Localization
// ---------------------------------------------------------------------------

void MaintenancePanel::loadSettings(const KConfigGroup &group)
{
    const QByteArray splitterState = group.readEntry("Splitter", QByteArray());
    if (!splitterState.isEmpty() && m_splitter) {
        m_splitter->restoreState(splitterState);
    }

    const QString modeStr = group.readEntry("Mode", QStringLiteral("check"));
    MaintenanceMode mode = MaintenanceMode::Check;
    if (modeStr == QLatin1String("clean")) mode = MaintenanceMode::Clean;
    else if (modeStr == QLatin1String("full")) mode = MaintenanceMode::Full;
    else if (modeStr == QLatin1String("logs")) mode = MaintenanceMode::Logs;
    else if (modeStr == QLatin1String("gpu")) mode = MaintenanceMode::Gpu;
    else if (modeStr == QLatin1String("update")) mode = MaintenanceMode::QuickUpdate;
    setMode(mode);
    clearAllOptions();
    updateOptionStates();
}

void MaintenancePanel::saveSettings(KConfigGroup &group) const
{
    if (m_splitter) {
        group.writeEntry("Splitter", m_splitter->saveState());
    }
    group.writeEntry("Mode", MaintenanceEngine::modeKey(currentMode()));
}

void MaintenancePanel::ensureSystemInfoLoaded()
{
    if (!m_dbLoaded) {
        m_db.load();
        m_dbLoaded = true;
        populateExclusionsTree();
    }
    if (!m_sysInfoLoaded) {
        refreshSystemInfoCard();
    }
}

void MaintenancePanel::refreshSystemInfo()
{
    if (m_sysInfoLoaded) {
        refreshSystemInfoCard();
    }
}

void MaintenancePanel::refreshSystemInfoCard()
{
    m_sysInfoLoaded = true;
    const QString mutedHex = m_colors.muted.name();
    auto setRow = [&](QLabel *lbl, const QString &key, const QString &val) {
        if (!lbl) {
            return;
        }
        lbl->setText(QStringLiteral("<span style=\"color:%1;\">%2</span> %3")
                         .arg(mutedHex, key.toHtmlEscaped(), val.toHtmlEscaped()));
    };

    const QString host = QSysInfo::machineHostName();
    const QString os = detectOsPrettyShort();
    setRow(m_sysRowHost, tr("Host:"), host.isEmpty() ? os : QStringLiteral("%1 · %2").arg(host, os));

    setRow(m_sysRowKernel,
           tr("Kernel:"),
           QStringLiteral("%1 (%2)").arg(QSysInfo::kernelVersion(), QSysInfo::currentCpuArchitecture()));

    setRow(m_sysRowSession, tr("Session:"), detectSessionShort());
    setRow(m_sysRowCpu, tr("CPU:"), detectCpuShort());
    setRow(m_sysRowGpu, tr("GPU:"), detectGpuShort());
    setRow(m_sysRowMemory, tr("Memory:"), detectMemoryShort());

    QString fs;
    QFile mounts(QStringLiteral("/proc/mounts"));
    if (mounts.open(QIODevice::ReadOnly | QIODevice::Text)) {
        fs = MaintenanceEngine::detectRootFsType(QString::fromUtf8(mounts.readAll()));
    }
    qint64 totalBytes = 0;
    qint64 freeBytes = 0;
    struct statvfs st {};
    if (::statvfs("/", &st) == 0 && st.f_blocks > 0) {
        totalBytes = static_cast<qint64>(st.f_blocks) * static_cast<qint64>(st.f_frsize);
        freeBytes = static_cast<qint64>(st.f_bavail) * static_cast<qint64>(st.f_frsize);
    }
    const QString freeStr = MaintenanceEngine::formatBytes(freeBytes);
    const int usedPct = totalBytes > 0
        ? qBound(0, static_cast<int>(((totalBytes - freeBytes) * 100) / totalBytes), 100)
        : 0;
    const QString rootVal = fs.isEmpty()
        ? tr("%1 free (%2% used)").arg(freeStr).arg(usedPct)
        : tr("%1 · %2 free (%3%)").arg(fs, freeStr).arg(usedPct);
    setRow(m_sysRowRoot, tr("Root (/):"), rootVal);

    const int pkgCount = countInstalledXbpsPackagesFast();
    const int svcCount = countActiveRunitServicesFast();
    QStringList sysCounts;
    if (pkgCount >= 0) {
        sysCounts << tr("%1 XBPS").arg(QLocale().toString(pkgCount));
    }
    if (svcCount >= 0) {
        sysCounts << tr("%1 services").arg(svcCount);
    }
    setRow(m_sysRowPackages,
           tr("Packages:"),
           sysCounts.isEmpty() ? QStringLiteral("—") : sysCounts.join(QStringLiteral(" · ")));

    setRow(m_sysRowUptime, tr("Uptime:"), detectUptimeShort());
}

void MaintenancePanel::retranslateUi()
{
    if (m_systemBox) m_systemBox->setTitle(tr("System"));
    if (m_sysInfoLoaded) {
        refreshSystemInfoCard();
    }

    if (m_modeBox) m_modeBox->setTitle(tr("Mode"));
    if (m_optionsBox) m_optionsBox->setTitle(tr("Options"));

    for (int i = 0; i < 6; ++i) {
        if (m_modeRadios[i]) {
            const auto mode = static_cast<MaintenanceMode>(i);
            QString radioText = modeLabel(mode);
            radioText.replace(QLatin1Char('&'), QStringLiteral("&&"));
            m_modeRadios[i]->setText(radioText);
            m_modeRadios[i]->setToolTip(modeDescription(mode));
        }
    }
    if (m_optDeep) {
        m_optDeep->setText(tr("Deep clean"));
        m_optDeep->setToolTip(
            tr("Clean/Full only: XBPS -OO & full cache purge prompt, purge all old kernels, active socklog rotation, "
               "Mesa/NVIDIA/Qt/QML/GStreamer/DrKonqi/KDE Plasma caches (auto-rebuilt via fc-cache & kbuildsycoca6), "
               "expanded Flatpak app caches & flatpak repair, opt-in shell histories, developer/container & Steam/Vulkan caches, "
               "safe broken user symlinks, closed-browser SQLite VACUUM, and multi-SSD/NVMe fstrim."));
    }
    if (m_optDryRun) {
        m_optDryRun->setText(tr("Dry run"));
        m_optDryRun->setToolTip(
            tr("Clean/Full/Quick update only: preview every action without deleting or modifying anything."));
    }
    if (m_optYes) {
        m_optYes->setText(tr("Auto-confirm all prompts"));
        m_optYes->setToolTip(
            tr("Clean/Full/Quick update only: answer Yes to every confirmation prompt automatically. "
               "Not remembered between launches."));
    }
    if (m_optNoSudo) {
        m_optNoSudo->setText(tr("No sudo"));
        m_optNoSudo->setToolTip(
            tr("Run user-level checks and cleanup only without prompting for sudo privileges."));
    }
    if (m_optShowExcluded) {
        m_optShowExcluded->setText(tr("Show excluded / ignored items"));
        m_optShowExcluded->setToolTip(
            tr("Check/Full/System logs: display items matched and suppressed by active exclusion rules in Results."));
    }
    if (m_optVerbose) {
        m_optVerbose->setText(tr("Verbose"));
        m_optVerbose->setToolTip(
            tr("Show additional diagnostic and package-stream details in Results and Maintenance Logs."));
    }
    if (m_runButton) {
        m_runButton->setToolTip(tr("Run the selected maintenance mode"));
    }
    if (m_stopButton) {
        m_stopButton->setText(tr("Stop"));
        m_stopButton->setToolTip(tr("Stop the running maintenance job"));
    }

    if (m_subTabs) {
        m_subTabs->setTabText(kSubTabResults, tr("Results"));
        m_subTabs->setTabText(kSubTabLogs, tr("Logs"));
        m_subTabs->setTabToolTip(
            kSubTabResults,
            tr("Collapsible color-coded maintenance sections styled like Nexoid's Log view. Click any finding line to add a manual exclusion."));
        m_subTabs->setTabToolTip(
            kSubTabLogs,
            tr("Dedicated chronological log for Maintenance runs, package updates, initramfs regeneration, and exclusion changes."));
        m_subTabs->setTabToolTip(
            kSubTabExclusions,
            tr("View and manage all built-in and manually added exclusions stored in the local database."));
        updateExclusionsTabTitle();
    }

    if (m_resultsSearchEdit) m_resultsSearchEdit->setPlaceholderText(tr("Filter maintenance results…"));
    if (m_resultsLevelFilter) {
        const QSignalBlocker b(m_resultsLevelFilter);
        m_resultsLevelFilter->setItemText(0, tr("All Results"));
        m_resultsLevelFilter->setItemText(1, tr("Issues (WARN / CRIT)"));
        m_resultsLevelFilter->setItemText(2, tr("Critical Only"));
        m_resultsLevelFilter->setItemText(3, tr("Warnings Only"));
        m_resultsLevelFilter->setItemText(4, tr("OK Only"));
        m_resultsLevelFilter->setItemText(5, tr("Info Only"));
        m_resultsLevelFilter->setItemText(6, tr("Excluded Only"));
        m_resultsLevelFilter->updateGeometry();
    }
    if (m_resultsWrapCheck) {
        m_resultsWrapCheck->setText(tr("Wrap lines"));
        m_resultsWrapCheck->setToolTip(tr("Wrap long result lines to fit the panel width"));
    }
    if (m_resultsEmptyTitle) m_resultsEmptyTitle->setText(tr("No maintenance results yet"));
    if (m_resultsEmptySub) {
        m_resultsEmptySub->setText(
            tr("Choose a mode on the left and press Run. Results stream here in collapsible sections, and you can exclude any finding locally."));
    }
    if (m_copyResultBtn) {
        m_copyResultBtn->setText(tr("Copy Line"));
        m_copyResultBtn->setToolTip(tr("Copy the selected result line to the clipboard"));
    }
    if (m_excludeSelectedBtn) {
        m_excludeSelectedBtn->setText(tr("Exclude Selected…"));
        m_excludeSelectedBtn->setToolTip(
            tr("Add the selected finding or log line to the local exclusions database so future runs ignore it"));
    }

    if (m_maintLogSearchEdit) m_maintLogSearchEdit->setPlaceholderText(tr("Filter maintenance log entries…"));
    if (m_maintLogLevelFilter) {
        const QSignalBlocker b(m_maintLogLevelFilter);
        m_maintLogLevelFilter->setItemText(0, tr("All Levels"));
        m_maintLogLevelFilter->setItemText(1, tr("Success"));
        m_maintLogLevelFilter->setItemText(2, tr("Info"));
        m_maintLogLevelFilter->setItemText(3, tr("Warnings"));
        m_maintLogLevelFilter->setItemText(4, tr("Errors"));
        m_maintLogLevelFilter->updateGeometry();
    }
    if (m_maintLogWrapCheck) {
        m_maintLogWrapCheck->setText(tr("Wrap lines"));
        m_maintLogWrapCheck->setToolTip(tr("Wrap long log lines to fit the panel width"));
    }
    if (m_maintLogView) {
        m_maintLogView->setPlaceholderText(
            tr("Maintenance diagnostics, cleanup steps, package updates, initramfs output, and exclusion updates appear here."));
    }
    if (m_maintLogExportBtn) {
        m_maintLogExportBtn->setText(tr("Export Log…"));
        m_maintLogExportBtn->setToolTip(tr("Save the Maintenance log to a text file"));
    }
    if (m_maintLogCopyBtn) {
        m_maintLogCopyBtn->setText(tr("Copy"));
        m_maintLogCopyBtn->setToolTip(tr("Copy visible Maintenance log entries to the clipboard"));
    }
    if (m_maintLogClearBtn) {
        m_maintLogClearBtn->setText(tr("Clear"));
        m_maintLogClearBtn->setToolTip(tr("Clear the Maintenance log"));
    }

    if (m_exclSearchEdit) m_exclSearchEdit->setPlaceholderText(tr("Filter exclusions by label, pattern, scope, or reason…"));
    if (m_exclScopeFilter) {
        const QSignalBlocker b(m_exclScopeFilter);
        m_exclScopeFilter->setItemText(0, tr("All Scopes"));
        m_exclScopeFilter->setItemText(1, tr("Log lines"));
        m_exclScopeFilter->setItemText(2, tr("XBPS integrity"));
        m_exclScopeFilter->setItemText(3, tr("Diagnostic checks"));
        if (m_exclScopeFilter->count() > 4) {
            m_exclScopeFilter->setItemText(4, tr("All scopes (merged)"));
        }
        m_exclScopeFilter->updateGeometry();
    }
    if (m_exclStateFilter) {
        const QSignalBlocker b(m_exclStateFilter);
        m_exclStateFilter->setItemText(0, tr("All Sources"));
        m_exclStateFilter->setItemText(1, tr("Manual only"));
        m_exclStateFilter->setItemText(2, tr("Built-in only"));
        m_exclStateFilter->setItemText(3, tr("Enabled"));
        m_exclStateFilter->setItemText(4, tr("Disabled"));
        m_exclStateFilter->setItemText(5, tr("Matched in last run"));
        m_exclStateFilter->updateGeometry();
    }
    if (m_exclTree) {
        m_exclTree->setHeaderLabels({tr("Exclusion / Rule"), tr("Scope"), tr("Pattern"), tr("Source"), tr("Matches")});
    }
    if (m_exclDetailsToggleText) {
        m_exclDetailsToggleText->setText(m_exclDetailsExpanded ? tr("Hide details") : tr("View details"));
    }
    if (m_exclBackupBtn) {
        m_exclBackupBtn->setText(tr("Backup…"));
        m_exclBackupBtn->setToolTip(tr("Save a JSON backup copy of your local exclusions database"));
    }
    if (m_exclRestoreBtn) {
        m_exclRestoreBtn->setText(tr("Restore…"));
        m_exclRestoreBtn->setToolTip(tr("Load and restore exclusions from a saved JSON backup file"));
    }
    if (m_exclResetBtn) {
        m_exclResetBtn->setText(tr("Reset Defaults…"));
        m_exclResetBtn->setToolTip(tr("Restore built-in Void Linux + KDE exclusions to their default enabled state"));
    }
    if (m_exclRemoveBtn) m_exclRemoveBtn->setText(tr("Remove"));

    if (m_emittedLoading) {
        emit loadingStateChanged(true, tr("Running %1…").arg(modeLabel(m_activeMode)));
    }
    updateModeUi();
    updateSummaryPills();
    updateResultsButtons();
    updateMaintLogFooter();
    if (!m_running && !m_summary.completed && !m_summary.canceled) {
        const bool dark = palette().color(QPalette::Window).lightness() < 128;
        const QColor idleAccent(dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c"));
        setStatusHeader(idleAccent, tr("READY"), tr("Select a maintenance mode and press Run to start."));
    } else if (!m_running && m_summary.canceled) {
        setStatusHeader(m_colors.muted,
                        tr("Run cancelled"),
                        tr("%1 was stopped before finishing.").arg(completionLabel(m_activeMode)));
    } else if (!m_running && m_summary.completed) {
        const QString completedSub = m_lastCompletedTime.isEmpty()
            ? m_statusSubtitleLabel->text()
            : tr("%1 completed at %2").arg(completionLabel(m_activeMode), m_lastCompletedTime);
        if (m_summary.critCount > 0) {
            setStatusHeader(m_colors.critical, tr("NEEDS ATTENTION"), completedSub);
        } else if (m_summary.warnCount > 0) {
            setStatusHeader(m_colors.brandAccent, tr("WARNINGS FOUND"), completedSub);
        } else {
            setStatusHeader(m_colors.positive, tr("SYSTEM HEALTHY"), completedSub);
        }
    }
    if (m_dbLoaded) {
        const MaintenanceExclusion *sel = selectedExclusion();
        populateExclusionsTree(sel ? sel->id : QString());
    }
}

void MaintenancePanel::focusSearch()
{
    if (!m_subTabs) {
        return;
    }
    const int idx = m_subTabs->currentIndex();
    if (idx == kSubTabExclusions && m_exclSearchEdit) {
        m_exclSearchEdit->setFocus();
        m_exclSearchEdit->selectAll();
    } else if (idx == kSubTabLogs && m_maintLogSearchEdit) {
        m_maintLogSearchEdit->setFocus();
        m_maintLogSearchEdit->selectAll();
    } else if (m_resultsSearchEdit) {
        m_resultsSearchEdit->setFocus();
        m_resultsSearchEdit->selectAll();
    }
}

void MaintenancePanel::collapseDetails()
{
    if (m_exclDetailsToggleBtn && m_exclDetailsToggleBtn->isChecked()) {
        m_exclDetailsToggleBtn->setChecked(false);
        return;
    }
    if (!m_exclDetailsExpanded) {
        return;
    }
    m_exclDetailsExpanded = false;
    setArrowIcon(m_exclDetailsToggleIcon, false);
    if (m_exclDetailsToggleText) {
        m_exclDetailsToggleText->setText(tr("View details"));
    }
    if (m_exclDetailsBody) {
        m_exclDetailsBody->setVisible(false);
    }
}

// ---------------------------------------------------------------------------
// Mode & Options Helpers
// ---------------------------------------------------------------------------

MaintenanceMode MaintenancePanel::currentMode() const
{
    const int id = m_modeGroup ? m_modeGroup->checkedId() : 0;
    if (id >= 0 && id < 6) {
        return static_cast<MaintenanceMode>(id);
    }
    return MaintenanceMode::Check;
}

void MaintenancePanel::setMode(MaintenanceMode mode)
{
    if (m_running) {
        return;
    }
    const int idx = static_cast<int>(mode);
    if (idx < 0 || idx >= 6) {
        return;
    }
    if (m_modeGroup && m_modeRadios[idx]) {
        const QSignalBlocker b(m_modeGroup);
        m_modeRadios[idx]->setChecked(true);
    }
    clearAllOptions();
    updateModeUi();
}

void MaintenancePanel::clearAllOptions()
{
    for (QCheckBox *cb : {m_optDeep, m_optDryRun, m_optYes, m_optNoSudo, m_optShowExcluded, m_optVerbose}) {
        if (cb) {
            const QSignalBlocker blocker(cb);
            cb->setChecked(false);
        }
    }
}

QString MaintenancePanel::modeLabel(MaintenanceMode mode) const
{
    switch (mode) {
    case MaintenanceMode::Check: return tr("Check");
    case MaintenanceMode::Clean: return tr("Clean");
    case MaintenanceMode::Full: return tr("Full maintenance");
    case MaintenanceMode::Logs: return tr("System logs");
    case MaintenanceMode::Gpu: return tr("GPU & Drivers");
    case MaintenanceMode::QuickUpdate: return tr("Quick update");
    }
    return tr("Check");
}

QString MaintenancePanel::modeDescription(MaintenanceMode mode) const
{
    switch (mode) {
    case MaintenanceMode::Check:
        return tr("Parallel read-only Void Linux + KDE audit: kernel, runit services, DKMS/GPU (Intel/AMD/NVIDIA, RTD3, Vulkan, VA-API), storage (inodes, /etc/fstab, PSI, deep SMART/NVMe), tuning, XBPS integrity/alternatives/updates/merges, xcheckrestart, Flatpak, and logs.");
    case MaintenanceMode::Clean:
        return tr("Safe cleanup of XBPS cache/orphans, pending xbps-reconfigure -a, older kernels (keeping newest fallback), rotated /var/log archives, Flatpak runtimes, closed browser/Electron & KDE/fontconfig caches, crash reports, Trash, and /tmp + /var/tmp.");
    case MaintenanceMode::Full:
        return tr("Run the full read-only health audit first, then the safe cleanup in the same job.");
    case MaintenanceMode::Logs:
        return tr("Analyze dmesg and socklog for real errors and warnings, applying your local exclusion rules.");
    case MaintenanceMode::Gpu:
        return tr("Inspect DKMS kernel modules, Intel/AMD/NVIDIA telemetry, hybrid RTD3 power state, Vulkan & VA-API acceleration, audio session daemons, and Flatpak health.");
    case MaintenanceMode::QuickUpdate:
        return tr("Update XBPS system packages and Flatpaks, run built-in KDE Plasma refresh, check stale libraries (xcheckrestart), then choose installed Linux kernel(s) to regenerate initramfs and update GRUB.");
    }
    return {};
}

QString MaintenancePanel::runButtonText(MaintenanceMode mode) const
{
    switch (mode) {
    case MaintenanceMode::Check: return tr("Run Check");
    case MaintenanceMode::Clean: return tr("Start Cleanup");
    case MaintenanceMode::Full: return tr("Run Full Maintenance");
    case MaintenanceMode::Logs: return tr("Analyze Logs");
    case MaintenanceMode::Gpu: return tr("Inspect GPU");
    case MaintenanceMode::QuickUpdate: return tr("Run Quick Update");
    }
    return tr("Run");
}

QString MaintenancePanel::completionLabel(MaintenanceMode mode) const
{
    switch (mode) {
    case MaintenanceMode::Check: return tr("Check");
    case MaintenanceMode::Clean: return tr("Cleanup");
    case MaintenanceMode::Full: return tr("Full maintenance");
    case MaintenanceMode::Logs: return tr("System log analysis");
    case MaintenanceMode::Gpu: return tr("GPU inspection");
    case MaintenanceMode::QuickUpdate: return tr("Quick update");
    }
    return tr("Maintenance");
}

QString MaintenancePanel::scopeLabel(ExclusionScope scope) const
{
    switch (scope) {
    case ExclusionScope::Log: return tr("Log line");
    case ExclusionScope::Xbps: return tr("XBPS integrity");
    case ExclusionScope::Check: return tr("Diagnostic check");
    case ExclusionScope::Any: return tr("All scopes");
    }
    return tr("Log line");
}

QString MaintenancePanel::matchTypeLabel(ExclusionMatchType type) const
{
    switch (type) {
    case ExclusionMatchType::Contains: return tr("Contains");
    case ExclusionMatchType::Exact: return tr("Exact");
    case ExclusionMatchType::Regex: return tr("Regex");
    }
    return tr("Contains");
}

QColor MaintenancePanel::levelColor(MaintenanceLevel level) const
{
    switch (level) {
    case MaintenanceLevel::Ok: return m_colors.positive;
    case MaintenanceLevel::Info: return m_colors.info;
    case MaintenanceLevel::Warn: return m_colors.brandAccent;
    case MaintenanceLevel::Crit: return m_colors.critical;
    case MaintenanceLevel::Excluded: return m_colors.muted;
    }
    return m_colors.normal;
}

QString MaintenancePanel::levelTag(MaintenanceLevel level)
{
    switch (level) {
    case MaintenanceLevel::Ok: return QStringLiteral("[OK]");
    case MaintenanceLevel::Info: return QStringLiteral("[INFO]");
    case MaintenanceLevel::Warn: return QStringLiteral("[WARN]");
    case MaintenanceLevel::Crit: return QStringLiteral("[CRIT]");
    case MaintenanceLevel::Excluded: return QStringLiteral("[EXCL]");
    }
    return QStringLiteral("[INFO]");
}

void MaintenancePanel::onModeChanged()
{
    if (!m_running) {
        clearAllOptions();
        updateModeUi();
    }
}

void MaintenancePanel::onOptionChanged()
{
    updateOptionStates();
}

void MaintenancePanel::updateModeUi()
{
    const MaintenanceMode mode = currentMode();
    if (m_runButton) {
        m_runButton->setText(runButtonText(mode));
    }
    updateOptionStates();
}

void MaintenancePanel::updateOptionStates()
{
    const MaintenanceMode mode = currentMode();
    const bool editable = !m_running;
    const bool supportsDeep = MaintenanceEngine::modeSupportsDeep(mode);
    const bool supportsAction = MaintenanceEngine::modeSupportsDryRunAndYes(mode);
    const bool supportsExcl = MaintenanceEngine::modeSupportsShowExcluded(mode);

    if (m_optDeep) m_optDeep->setEnabled(editable && supportsDeep);
    if (m_optDryRun) m_optDryRun->setEnabled(editable && supportsAction);
    if (m_optYes) m_optYes->setEnabled(editable && supportsAction);
    if (m_optNoSudo) m_optNoSudo->setEnabled(editable);
    if (m_optShowExcluded) m_optShowExcluded->setEnabled(editable && supportsExcl);
    if (m_optVerbose) m_optVerbose->setEnabled(editable);
}

void MaintenancePanel::setRunningUi(bool running)
{
    m_running = running;
    for (QRadioButton *r : m_modeRadios) {
        if (r) {
            r->setEnabled(!running);
        }
    }
    if (m_runButton) m_runButton->setEnabled(!running);
    if (m_stopButton) m_stopButton->setEnabled(running);
    updateOptionStates();
    updateResultsButtons();
    updateExclusionsButtons();
}

void MaintenancePanel::setStatusHeader(const QColor &color, const QString &title, const QString &subtitle)
{
    NexoidUi::styleDynamicTitlePill(m_statusTitlePill, m_statusTitleLabel, color);
    if (m_statusTitleLabel) m_statusTitleLabel->setText(title);
    if (m_statusSubtitleLabel) m_statusSubtitleLabel->setText(subtitle);
}

void MaintenancePanel::updateSummaryPills()
{
    if (m_pillOk) {
        m_pillOk->setText(tr("%1 OK").arg(m_summary.okCount));
        m_pillOk->setVisible(m_summary.okCount > 0);
    }
    if (m_pillWarn) {
        m_pillWarn->setText(tr("%1 WARN").arg(m_summary.warnCount));
        m_pillWarn->setVisible(m_summary.warnCount > 0);
    }
    if (m_pillCrit) {
        m_pillCrit->setText(tr("%1 CRIT").arg(m_summary.critCount));
        m_pillCrit->setVisible(m_summary.critCount > 0);
    }

    const int exclTotal = m_summary.totalExcludedCount();
    if (m_pillExcluded) {
        m_pillExcluded->setText(tr("%1 excluded").arg(exclTotal));
        m_pillExcluded->setVisible(exclTotal > 0);
    }

    QStringList meta;
    if (m_summary.hasFreed) {
        const QString lbl = m_summary.dryRunFreed ? tr("Would free") : tr("Space freed");
        meta << tr("%1: %2").arg(lbl, MaintenanceEngine::formatBytes(m_summary.freedBytes));
    }
    if (m_summaryMetaLabel) {
        m_summaryMetaLabel->setText(meta.join(QStringLiteral(" · ")));
        m_summaryMetaLabel->setVisible(!meta.isEmpty());
    }
}

void MaintenancePanel::resetResults()
{
    m_resultRows.clear();
    m_baselineResultRows.clear();
    m_baselineSummary = MaintenanceSummary();
    m_currentSectionItem = nullptr;
    m_currentEntryItem = nullptr;
    m_currentSectionRowIdx = -1;
    m_currentEntryRowIdx = -1;
    m_currentSectionName.clear();
    m_lastEntryLevel = MaintenanceLevel::Info;
    if (m_resultsTree) {
        m_resultsTree->clear();
    }
    m_summary = MaintenanceSummary();
    m_lastCompletedTime.clear();
    if (m_resultsStack) m_resultsStack->setCurrentIndex(kResultsPlaceholderPage);
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QColor idleAccent(dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c"));
    setStatusHeader(idleAccent, tr("READY"), tr("Select a maintenance mode and press Run to start."));
    updateSummaryPills();
    updateResultsButtons();
}

// ---------------------------------------------------------------------------
// Running Jobs (Standard Modes & Standalone Kernel Initramfs Regeneration)
// ---------------------------------------------------------------------------

void MaintenancePanel::onRunClicked()
{
    if (m_running || (m_workerThread && m_workerThread->isRunning())) {
        return;
    }

    const MaintenanceMode mode = currentMode();
    const bool dryRun = MaintenanceEngine::modeSupportsDryRunAndYes(mode) && m_optDryRun->isChecked();
    const bool assumeYes = MaintenanceEngine::modeSupportsDryRunAndYes(mode) && m_optYes->isChecked();
    const bool noSudo = m_optNoSudo->isChecked();

    if (assumeYes && !dryRun) {
        if (!confirmAutoYesDialog()) {
            return;
        }
    }

    QString sudoPassword;
    if (!noSudo && ::geteuid() != 0 && MaintenanceEngine::modeBenefitsFromSudo(mode, dryRun)) {
        bool accepted = false;
        emit sudoPasswordRequested(tr("to run %1 maintenance").arg(modeLabel(mode).toLower()),
                                   &sudoPassword,
                                   &accepted);
        if (!accepted) {
            emit statusBannerRequested(KMessageWidget::Information,
                                       tr("Authentication cancelled — maintenance was not started."),
                                       true);
            return;
        }
    }

    MaintenanceOptions opts;
    opts.mode = mode;
    opts.deep = MaintenanceEngine::modeSupportsDeep(mode) && m_optDeep->isChecked();
    opts.dryRun = dryRun;
    opts.assumeYes = assumeYes;
    opts.noSudo = noSudo;
    opts.showExcluded = MaintenanceEngine::modeSupportsShowExcluded(mode) && m_optShowExcluded->isChecked();
    opts.verbose = m_optVerbose->isChecked();
    opts.sudoPassword = std::move(sudoPassword);

    m_activeMode = mode;
    m_lastRunHits.clear();
    m_currentRunLogStartIdx = m_maintLogs.size();
    resetResults();
    if (m_subTabs) m_subTabs->setCurrentIndex(kSubTabResults);
    if (m_resultsStack) m_resultsStack->setCurrentIndex(kResultsViewPage);
    m_emittedLoading = true;
    emit loadingStateChanged(true, tr("Running %1…").arg(modeLabel(mode)));

    setStatusHeader(m_colors.info,
                    tr("Running %1…").arg(modeLabel(mode)),
                    dryRun ? tr("Dry-run preview active — nothing will be deleted or modified.")
                           : tr("Running live diagnostics and streaming details to Maintenance Logs…"));

    emit statusBannerRequested(
        KMessageWidget::Information,
        dryRun ? tr("Running %1 in dry-run mode — nothing will be modified.").arg(modeLabel(mode))
               : tr("Running maintenance: %1…").arg(modeLabel(mode)),
        false);

    setRunningUi(true);

    m_cancelFlag = std::make_shared<std::atomic_bool>(false);
    m_promptWakeup = std::make_shared<PromptWakeup>();
    if (!m_dbLoaded) {
        m_db.load();
        m_dbLoaded = true;
        populateExclusionsTree();
    }
    MaintenanceDatabase dbSnapshot = m_db;
    dbSnapshot.detachAndPrecompile();
    const auto cancelCopy = m_cancelFlag;
    const auto wakeupCopy = m_promptWakeup;
    QPointer<MaintenancePanel> guard(this);

    QThread *worker = QThread::create([guard, opts = std::move(opts), dbSnapshot = std::move(dbSnapshot), cancelCopy, wakeupCopy]() mutable {
        MaintenanceCallbacks cb;
        cb.cancelFlag = cancelCopy;

        cb.onSection = [guard](const QString &title) {
            QMetaObject::invokeMethod(
                guard,
                [guard, title]() {
                    if (guard) {
                        guard->handleSectionAdded(title);
                    }
                },
                Qt::QueuedConnection);
        };
        cb.onReplaceSection = [guard](const QString &title) {
            QMetaObject::invokeMethod(
                guard,
                [guard, title]() {
                    if (guard) {
                        guard->handleSectionReplaced(title);
                    }
                },
                Qt::QueuedConnection);
        };
        cb.onEntry = [guard](const MaintenanceResultEntry &entry) {
            QMetaObject::invokeMethod(
                guard,
                [guard, entry]() {
                    if (guard) {
                        guard->handleEntryAdded(entry);
                    }
                },
                Qt::QueuedConnection);
        };
        cb.onDetail = [guard](const QString &text,
                              const QString &rawText,
                              ExclusionScope scope,
                              bool excludable,
                              const QString &matchedExclId) {
            QMetaObject::invokeMethod(
                guard,
                [guard, text, rawText, scope, excludable, matchedExclId]() {
                    if (guard) {
                        guard->handleDetailAdded(text, rawText, scope, excludable, matchedExclId);
                    }
                },
                Qt::QueuedConnection);
        };
        cb.onConsoleLog = [guard](MaintenanceLogLevel lvl, const QString &line) {
            QMetaObject::invokeMethod(
                guard,
                [guard, lvl, line]() {
                    if (guard) {
                        guard->appendMaintLog(lvl, line);
                    }
                },
                Qt::QueuedConnection);
        };
        cb.onProgressSummary = [guard](const MaintenanceProgressCounts &partial) {
            QMetaObject::invokeMethod(
                guard,
                [guard, partial]() {
                    if (!guard) {
                        return;
                    }
                    guard->m_summary.okCount = partial.okCount;
                    guard->m_summary.warnCount = partial.warnCount;
                    guard->m_summary.critCount = partial.critCount;
                    guard->m_summary.excludedCheckCount = partial.excludedCheckCount;
                    guard->m_summary.excludedLogCount = partial.excludedLogCount;
                    guard->m_summary.excludedXbpsCount = partial.excludedXbpsCount;
                    guard->m_summary.hasFreed = partial.hasFreed;
                    guard->m_summary.dryRunFreed = partial.dryRunFreed;
                    guard->m_summary.freedBytes = partial.freedBytes;
                    guard->updateSummaryPills();
                },
                Qt::QueuedConnection);
        };
        cb.onConfirm = [guard, cancelCopy, wakeupCopy](const QString &question, bool defaultYes) -> bool {
            if (cancelCopy && cancelCopy->load(std::memory_order_relaxed)) {
                return false;
            }
            auto state = std::make_shared<std::pair<bool, bool>>(false, false); // {done, answer}
            QMetaObject::invokeMethod(
                guard,
                [guard, question, defaultYes, state, cancelCopy, wakeupCopy]() {
                    bool ans = false;
                    if (guard && (!cancelCopy || !cancelCopy->load(std::memory_order_relaxed))) {
                        ans = guard->confirmPromptDialog(question, defaultYes);
                    }
                    {
                        std::lock_guard<std::mutex> lk(wakeupCopy->mtx);
                        state->second = ans;
                        state->first = true;
                    }
                    wakeupCopy->cv.notify_all();
                },
                Qt::QueuedConnection);
            std::unique_lock<std::mutex> lk(wakeupCopy->mtx);
            wakeupCopy->cv.wait(lk, [&]() {
                return state->first || (cancelCopy && cancelCopy->load(std::memory_order_relaxed));
            });
            return state->first ? state->second : false;
        };
        cb.onSelectKernels = [guard, cancelCopy, wakeupCopy](const QVector<InstalledKernelInfo> &available) -> QVector<InstalledKernelInfo> {
            if (cancelCopy && cancelCopy->load(std::memory_order_relaxed)) {
                return {};
            }
            struct KernelPromptState {
                bool done = false;
                QVector<InstalledKernelInfo> chosen;
            };
            auto state = std::make_shared<KernelPromptState>();
            QMetaObject::invokeMethod(
                guard,
                [guard, available, state, cancelCopy, wakeupCopy]() {
                    QVector<InstalledKernelInfo> picked;
                    if (guard && (!cancelCopy || !cancelCopy->load(std::memory_order_relaxed))) {
                        picked = guard->selectKernelsForInitramfsDialog(available);
                    }
                    {
                        std::lock_guard<std::mutex> lk(wakeupCopy->mtx);
                        state->chosen = std::move(picked);
                        state->done = true;
                    }
                    wakeupCopy->cv.notify_all();
                },
                Qt::QueuedConnection);
            std::unique_lock<std::mutex> lk(wakeupCopy->mtx);
            wakeupCopy->cv.wait(lk, [&]() {
                return state->done || (cancelCopy && cancelCopy->load(std::memory_order_relaxed));
            });
            return state->done ? state->chosen : QVector<InstalledKernelInfo>{};
        };

        const MaintenanceSummary finalSummary = MaintenanceEngine::run(opts, dbSnapshot, cb);
        opts.sudoPassword.fill(QChar::Null);

        QMetaObject::invokeMethod(
            guard,
            [guard, finalSummary]() {
                if (guard) {
                    guard->handleRunFinished(finalSummary);
                }
            },
            Qt::QueuedConnection);
    });

    m_workerThread = worker;
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &QThread::finished, this, [this, worker]() {
        if (m_workerThread == worker) {
            m_workerThread = nullptr;
        }
    });
    worker->start();
}

void MaintenancePanel::onStopClicked()
{
    if (!m_running) {
        return;
    }
    if (!confirmStopDialog()) {
        return;
    }
    stopIfRunning(false);
}

void MaintenancePanel::stopIfRunning(bool force)
{
    if (m_cancelFlag) {
        m_cancelFlag->store(true, std::memory_order_relaxed);
    }
    if (m_promptWakeup) {
        {
            std::lock_guard<std::mutex> lk(m_promptWakeup->mtx);
        }
        m_promptWakeup->cv.notify_all();
    }
    if (m_stopButton) {
        m_stopButton->setEnabled(false);
    }
    if (force && m_emittedLoading) {
        m_emittedLoading = false;
        emit loadingStateChanged(false, QString());
    }
    if (!force && m_running) {
        emit statusBannerRequested(KMessageWidget::Information, tr("Stopping the running maintenance job…"), false);
    }
    if (force && m_workerThread) {
        m_workerThread->wait(4000);
    }
}

// ---------------------------------------------------------------------------
// Results Rendering (Collapsible Sections + Log-Output Aesthetic)
// ---------------------------------------------------------------------------

void MaintenancePanel::applyResultsWrapMode(bool wrap)
{
    if (!m_resultsTree) {
        return;
    }
    m_resultsTree->setWordWrap(wrap);
    m_resultsTree->setUniformRowHeights(false);
    if (wrap) {
        m_resultsTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        m_resultsTree->header()->setStretchLastSection(true);
        m_resultsTree->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    } else {
        m_resultsTree->header()->setStretchLastSection(false);
        m_resultsTree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        m_resultsTree->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        m_resultsTree->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    }
    m_resultsTree->doItemsLayout();
}

void MaintenancePanel::handleSectionAdded(const QString &title)
{
    if (m_emittedLoading) {
        m_emittedLoading = false;
        emit loadingStateChanged(false, QString());
    }
    if (m_resultsStack && m_resultsStack->currentIndex() != kResultsViewPage) {
        m_resultsStack->setCurrentIndex(kResultsViewPage);
    }
    m_currentSectionName = title;
    m_lastEntryLevel = MaintenanceLevel::Info;

    ResultRow row;
    row.kind = ResultRow::Section;
    row.level = MaintenanceLevel::Info;
    row.section = title;
    row.text = title;
    row.rawText = title;
    row.excludable = false;
    m_resultRows.append(row);

    const int idx = m_resultRows.size() - 1;
    m_currentSectionRowIdx = idx;
    m_currentEntryRowIdx = -1;
    m_currentEntryItem = nullptr;

    const bool unfiltered = (!m_resultsSearchEdit || m_resultsSearchEdit->text().trimmed().isEmpty())
        && (!m_resultsLevelFilter || m_resultsLevelFilter->currentData().toString() == QLatin1String("all"));
    if (unfiltered) {
        m_currentSectionItem = createResultTreeItem(idx, nullptr);
        if (m_currentSectionItem) {
            m_currentSectionItem->setExpanded(true);
        }
    } else {
        m_currentSectionItem = nullptr;
    }
}

void MaintenancePanel::handleSectionReplaced(const QString &title)
{
    if (title.isEmpty()) {
        return;
    }

    int removedSecIdx = -1;
    for (int i = 0; i < m_resultRows.size(); ++i) {
        if (m_resultRows[i].kind == ResultRow::Section && m_resultRows[i].text == title) {
            removedSecIdx = i;
            break;
        }
    }
    if (removedSecIdx >= 0) {
        QVector<ResultRow> compacted;
        compacted.reserve(m_resultRows.size());
        QHash<int, int> indexMap;
        for (int i = 0; i < m_resultRows.size(); ++i) {
            const ResultRow &r = m_resultRows[i];
            if (i == removedSecIdx || r.parentSectionIdx == removedSecIdx) {
                continue;
            }
            const int newIdx = compacted.size();
            indexMap.insert(i, newIdx);
            ResultRow copy = r;
            if (copy.parentSectionIdx >= 0) {
                copy.parentSectionIdx = indexMap.value(copy.parentSectionIdx, -1);
            }
            if (copy.parentEntryIdx >= 0) {
                copy.parentEntryIdx = indexMap.value(copy.parentEntryIdx, -1);
            }
            compacted.append(copy);
        }
        m_resultRows = std::move(compacted);
        m_currentSectionRowIdx = -1;
        m_currentEntryRowIdx = -1;
        m_currentEntryItem = nullptr;
        for (int i = m_resultRows.size() - 1; i >= 0; --i) {
            if (m_resultRows[i].kind == ResultRow::Section) {
                m_currentSectionRowIdx = i;
                m_currentSectionName = m_resultRows[i].text;
                break;
            }
        }
        renderResultsView();
    }

    // Remove the stale pre-cleanup section from the current run's console logs too
    // so both the Maintenance Logs view and exported .log files reflect the clean post-rescan state.
    const QString secHeader = QStringLiteral("◆ ") + title;
    const int logStart = qBound(0, m_currentRunLogStartIdx, static_cast<int>(m_maintLogs.size()));
    int blockStart = -1;
    for (int i = logStart; i < m_maintLogs.size(); ++i) {
        if (m_maintLogs[i].level == MaintenanceLogLevel::Info && m_maintLogs[i].message == secHeader) {
            blockStart = i;
            break;
        }
    }
    if (blockStart >= 0) {
        int blockEnd = m_maintLogs.size();
        for (int j = blockStart + 1; j < m_maintLogs.size(); ++j) {
            if (m_maintLogs[j].level == MaintenanceLogLevel::Info
                && m_maintLogs[j].message.startsWith(QStringLiteral("◆ "))) {
                blockEnd = j;
                break;
            }
        }
        m_maintLogs.erase(m_maintLogs.begin() + blockStart, m_maintLogs.begin() + blockEnd);
        renderMaintLogs();
    }
}

void MaintenancePanel::handleEntryAdded(const MaintenanceResultEntry &entry)
{
    if (m_emittedLoading) {
        m_emittedLoading = false;
        emit loadingStateChanged(false, QString());
    }
    if (m_resultsStack && m_resultsStack->currentIndex() != kResultsViewPage) {
        m_resultsStack->setCurrentIndex(kResultsViewPage);
    }
    m_lastEntryLevel = entry.level;

    ResultRow row;
    row.kind = ResultRow::Entry;
    row.level = entry.level;
    row.section = entry.section.isEmpty() ? m_currentSectionName : entry.section;
    row.text = entry.text;
    row.rawText = entry.rawText.isEmpty() ? entry.text : entry.rawText;
    row.exclusionScope = entry.exclusionScope;
    row.excludable = entry.excludable;
    row.matchedExclusionId = entry.matchedExclusionId;
    row.parentSectionIdx = m_currentSectionRowIdx;
    m_resultRows.append(row);

    const int idx = m_resultRows.size() - 1;
    m_currentEntryRowIdx = idx;

    const bool unfiltered = (!m_resultsSearchEdit || m_resultsSearchEdit->text().trimmed().isEmpty())
        && (!m_resultsLevelFilter || m_resultsLevelFilter->currentData().toString() == QLatin1String("all"));
    if (unfiltered) {
        m_currentEntryItem = createResultTreeItem(idx, m_currentSectionItem);
        if (m_currentSectionItem && m_currentSectionRowIdx >= 0) {
            refreshSectionHeaderItem(m_currentSectionItem, m_currentSectionRowIdx);
        }
        if (m_running && m_resultsTree && m_currentEntryItem) {
            m_resultsTree->scrollToItem(m_currentEntryItem, QAbstractItemView::PositionAtBottom);
        }
    } else if (resultRowMatchesFilter(row)) {
        if (m_filterRenderTimer) {
            m_filterRenderTimer->start();
        } else {
            renderResultsView();
        }
    }
}

void MaintenancePanel::handleDetailAdded(const QString &text,
                                         const QString &rawText,
                                         ExclusionScope scope,
                                         bool excludable,
                                         const QString &matchedExclusionId)
{
    ResultRow row;
    row.kind = ResultRow::Detail;
    row.level = matchedExclusionId.isEmpty() ? m_lastEntryLevel : MaintenanceLevel::Excluded;
    row.section = m_currentSectionName;
    row.text = text;
    row.rawText = rawText.isEmpty() ? text : rawText;
    row.exclusionScope = scope;
    row.excludable = excludable;
    row.matchedExclusionId = matchedExclusionId;
    row.parentSectionIdx = m_currentSectionRowIdx;
    row.parentEntryIdx = m_currentEntryRowIdx;
    m_resultRows.append(row);

    const int idx = m_resultRows.size() - 1;
    const bool unfiltered = (!m_resultsSearchEdit || m_resultsSearchEdit->text().trimmed().isEmpty())
        && (!m_resultsLevelFilter || m_resultsLevelFilter->currentData().toString() == QLatin1String("all"));
    if (unfiltered) {
        QTreeWidgetItem *parentItem = m_currentEntryItem ? m_currentEntryItem : m_currentSectionItem;
        QTreeWidgetItem *detailItem = createResultTreeItem(idx, parentItem);
        if (m_currentEntryItem && m_lastEntryLevel != MaintenanceLevel::Excluded) {
            m_currentEntryItem->setExpanded(true);
        }
        if (m_running && m_resultsTree && detailItem && m_lastEntryLevel != MaintenanceLevel::Excluded) {
            m_resultsTree->scrollToItem(detailItem, QAbstractItemView::PositionAtBottom);
        }
    } else if (resultRowMatchesFilter(row)) {
        if (m_filterRenderTimer) {
            m_filterRenderTimer->start();
        } else {
            renderResultsView();
        }
    }
}

bool MaintenancePanel::resultRowMatchesFilter(const ResultRow &row) const
{
    const QString query = m_resultsSearchEdit ? m_resultsSearchEdit->text().trimmed() : QString();
    const QString levelKey = m_resultsLevelFilter ? m_resultsLevelFilter->currentData().toString() : QStringLiteral("all");

    if (row.kind == ResultRow::Section) {
        return query.isEmpty() && levelKey == QLatin1String("all");
    }

    auto levelMatches = [&](MaintenanceLevel lvl) -> bool {
        if (levelKey == QLatin1String("all")) return true;
        if (levelKey == QLatin1String("issues")) return lvl == MaintenanceLevel::Warn || lvl == MaintenanceLevel::Crit;
        if (levelKey == QLatin1String("crit")) return lvl == MaintenanceLevel::Crit;
        if (levelKey == QLatin1String("warn")) return lvl == MaintenanceLevel::Warn;
        if (levelKey == QLatin1String("ok")) return lvl == MaintenanceLevel::Ok;
        if (levelKey == QLatin1String("info")) return lvl == MaintenanceLevel::Info;
        if (levelKey == QLatin1String("excluded")) return lvl == MaintenanceLevel::Excluded;
        return true;
    };

    if (!levelMatches(row.level)) {
        return false;
    }
    if (!query.isEmpty()
        && !row.text.contains(query, Qt::CaseInsensitive)
        && !row.section.contains(query, Qt::CaseInsensitive)
        && !levelTag(row.level).contains(query, Qt::CaseInsensitive)) {
        return false;
    }
    return true;
}

QTreeWidgetItem *MaintenancePanel::createResultTreeItem(int rowIndex, QTreeWidgetItem *parentItem)
{
    if (!m_resultsTree || rowIndex < 0 || rowIndex >= m_resultRows.size()) {
        return nullptr;
    }
    const ResultRow &row = m_resultRows[rowIndex];
    auto *item = parentItem ? new QTreeWidgetItem(parentItem) : new QTreeWidgetItem(m_resultsTree);
    item->setData(0, kResultRowIdxRole, rowIndex);

    if (row.kind == ResultRow::Section) {
        item->setData(0, kResultTagRole, QStringLiteral("[INFO]"));
        item->setData(0, kResultTagColorRole, m_colors.info);
        item->setData(0, kResultTextRole, QStringLiteral("◆ ") + row.text);
        item->setData(0, kResultTextColorRole, m_colors.info);
        item->setData(0, kResultBoldTextRole, true);
        item->setData(0, kResultMetaRole, QString());
        refreshSectionHeaderItem(item, rowIndex);
    } else if (row.kind == ResultRow::Entry) {
        const QColor badgeCol = levelColor(row.level);
        QColor msgCol = m_colors.normal;
        if (row.level == MaintenanceLevel::Ok) msgCol = m_colors.positive;
        else if (row.level == MaintenanceLevel::Warn) msgCol = m_colors.brandAccent;
        else if (row.level == MaintenanceLevel::Crit) msgCol = m_colors.critical;
        else if (row.level == MaintenanceLevel::Excluded) msgCol = m_colors.muted;

        const QString tag = levelTag(row.level);
        item->setData(0, kResultTagRole, tag);
        item->setData(0, kResultTagColorRole, badgeCol);
        item->setData(0, kResultTextRole, row.text);
        item->setData(0, kResultTextColorRole, msgCol);
        item->setData(0, kResultBoldTextRole, row.level == MaintenanceLevel::Crit);
        item->setData(0, kResultMetaRole, QString());
        item->setText(0, tag + QLatin1Char(' ') + row.text);
    } else {
        const bool isExcluded = !row.matchedExclusionId.isEmpty() || row.level == MaintenanceLevel::Excluded;
        const QString tag = isExcluded ? QStringLiteral("[EXCL]") : QStringLiteral("•");
        item->setData(0, kResultTagRole, tag);
        item->setData(0, kResultTagColorRole, m_colors.muted);
        item->setData(0, kResultTextRole, row.text);
        item->setData(0, kResultTextColorRole, row.excludable ? m_colors.normal : m_colors.muted);
        item->setData(0, kResultBoldTextRole, false);
        item->setData(0, kResultMetaRole, QString());
        item->setText(0, tag + QLatin1Char(' ') + row.text);
    }

    return item;
}

void MaintenancePanel::refreshSectionHeaderItem(QTreeWidgetItem *secItem, int secRowIdx)
{
    if (!secItem || secRowIdx < 0 || secRowIdx >= m_resultRows.size()) {
        return;
    }

    int okCount = 0;
    int warnCount = 0;
    int critCount = 0;
    int exclCount = 0;
    for (int i = secRowIdx + 1; i < m_resultRows.size(); ++i) {
        const ResultRow &r = m_resultRows[i];
        if (r.kind == ResultRow::Section) {
            break;
        }
        if (r.kind == ResultRow::Entry) {
            switch (r.level) {
            case MaintenanceLevel::Ok: ++okCount; break;
            case MaintenanceLevel::Warn: ++warnCount; break;
            case MaintenanceLevel::Crit: ++critCount; break;
            case MaintenanceLevel::Excluded: ++exclCount; break;
            case MaintenanceLevel::Info: break;
            }
        }
    }

    MaintenanceLevel worst = MaintenanceLevel::Info;
    if (critCount > 0) worst = MaintenanceLevel::Crit;
    else if (warnCount > 0) worst = MaintenanceLevel::Warn;
    else if (okCount > 0) worst = MaintenanceLevel::Ok;
    else if (exclCount > 0) worst = MaintenanceLevel::Excluded;

    QStringList parts;
    if (critCount > 0) parts << tr("%1 CRIT").arg(critCount);
    if (warnCount > 0) parts << tr("%1 WARN").arg(warnCount);
    if (okCount > 0) parts << tr("%1 OK").arg(okCount);
    if (exclCount > 0) parts << tr("%1 EXCL").arg(exclCount);

    const QString tag = levelTag(worst);
    const QString baseTitle = QStringLiteral("◆ ") + m_resultRows[secRowIdx].text;
    const QString meta = parts.isEmpty() ? QString() : (QStringLiteral(" · ") + parts.join(QStringLiteral(" · ")));

    secItem->setData(0, kResultTagRole, tag);
    secItem->setData(0, kResultTagColorRole, levelColor(worst));
    secItem->setData(0, kResultTextRole, baseTitle);
    secItem->setData(0, kResultTextColorRole, m_colors.info);
    secItem->setData(0, kResultBoldTextRole, true);
    secItem->setData(0, kResultMetaRole, meta);
    secItem->setText(0, tag + QLatin1Char(' ') + baseTitle + meta);
}

void MaintenancePanel::renderResultsView()
{
    if (!m_resultsTree) {
        return;
    }

    const bool filtering = !(m_resultsSearchEdit && m_resultsSearchEdit->text().trimmed().isEmpty())
        || (m_resultsLevelFilter && m_resultsLevelFilter->currentData().toString() != QLatin1String("all"));

    // Preserve user collapse/expand state across redraws (keyed by logical identity)
    QHash<QString, bool> expandedSections;
    QHash<QString, bool> expandedEntries;
    const int prevSelectedIdx = selectedResultRowIndex();
    for (int i = 0; i < m_resultsTree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *sec = m_resultsTree->topLevelItem(i);
        const int sIdx = sec->data(0, kResultRowIdxRole).toInt();
        const QString sKey = (sIdx >= 0 && sIdx < m_resultRows.size()) ? m_resultRows[sIdx].text : sec->text(0);
        expandedSections.insert(sKey, sec->isExpanded());
        for (int j = 0; j < sec->childCount(); ++j) {
            QTreeWidgetItem *ent = sec->child(j);
            if (ent->childCount() > 0) {
                const int eIdx = ent->data(0, kResultRowIdxRole).toInt();
                const QString eKey = sKey + QLatin1Char('|')
                    + ((eIdx >= 0 && eIdx < m_resultRows.size()) ? m_resultRows[eIdx].text : ent->text(0));
                expandedEntries.insert(eKey, ent->isExpanded());
            }
        }
    }

    m_resultsTree->setUpdatesEnabled(false);
    m_resultsTree->clear();
    m_currentSectionItem = nullptr;
    m_currentEntryItem = nullptr;

    QSet<int> visibleSections;
    QSet<int> visibleEntries;
    QSet<int> visibleDetails;
    if (filtering) {
        for (int i = 0; i < m_resultRows.size(); ++i) {
            const ResultRow &row = m_resultRows[i];
            if (row.kind == ResultRow::Entry && resultRowMatchesFilter(row)) {
                visibleEntries.insert(i);
                if (row.parentSectionIdx >= 0) visibleSections.insert(row.parentSectionIdx);
            } else if (row.kind == ResultRow::Detail && resultRowMatchesFilter(row)) {
                visibleDetails.insert(i);
                if (row.parentEntryIdx >= 0) visibleEntries.insert(row.parentEntryIdx);
                if (row.parentSectionIdx >= 0) visibleSections.insert(row.parentSectionIdx);
            }
        }
        // When an Entry itself matches a filter, keep its Detail children visible too unless level-filtered exclusively
        const QString levelKey = m_resultsLevelFilter ? m_resultsLevelFilter->currentData().toString() : QStringLiteral("all");
        const QString query = m_resultsSearchEdit ? m_resultsSearchEdit->text().trimmed() : QString();
        for (int i = 0; i < m_resultRows.size(); ++i) {
            const ResultRow &row = m_resultRows[i];
            if (row.kind == ResultRow::Detail && row.parentEntryIdx >= 0
                && visibleEntries.contains(row.parentEntryIdx) && query.isEmpty()
                && (levelKey == QLatin1String("all") || resultRowMatchesFilter(row))) {
                visibleDetails.insert(i);
            }
        }
    }

    QHash<int, QTreeWidgetItem *> sectionItems;
    QHash<int, QTreeWidgetItem *> entryItems;
    QTreeWidgetItem *itemToReselect = nullptr;

    for (int i = 0; i < m_resultRows.size(); ++i) {
        const ResultRow &row = m_resultRows[i];
        QTreeWidgetItem *created = nullptr;
        if (row.kind == ResultRow::Section) {
            if (!filtering || visibleSections.contains(i)) {
                created = createResultTreeItem(i, nullptr);
                sectionItems.insert(i, created);
                m_currentSectionItem = created;
                m_currentEntryItem = nullptr;
                const bool shouldExpand = filtering || expandedSections.value(row.text, true);
                if (created) created->setExpanded(shouldExpand);
            }
        } else if (row.kind == ResultRow::Entry) {
            if (!filtering || visibleEntries.contains(i)) {
                QTreeWidgetItem *parentSec = sectionItems.value(row.parentSectionIdx, nullptr);
                created = createResultTreeItem(i, parentSec);
                entryItems.insert(i, created);
                m_currentEntryItem = created;
            }
        } else {
            if (!filtering || visibleDetails.contains(i)) {
                QTreeWidgetItem *parentItem = entryItems.value(row.parentEntryIdx, nullptr);
                if (!parentItem) parentItem = sectionItems.value(row.parentSectionIdx, nullptr);
                created = createResultTreeItem(i, parentItem);
            }
        }
        if (created && i == prevSelectedIdx) {
            itemToReselect = created;
        }
    }

    for (auto it = entryItems.constBegin(); it != entryItems.constEnd(); ++it) {
        if (it.value() && it.value()->childCount() > 0) {
            const ResultRow &er = m_resultRows[it.key()];
            const QString eKey = er.section + QLatin1Char('|') + er.text;
            const bool defaultExpanded = (er.level != MaintenanceLevel::Excluded);
            const bool shouldExpand = filtering || expandedEntries.value(eKey, defaultExpanded);
            it.value()->setExpanded(shouldExpand);
        }
    }

    m_resultsTree->setUpdatesEnabled(true);
    if (itemToReselect) {
        m_resultsTree->setCurrentItem(itemToReselect);
    }
    updateResultsButtons();
}

int MaintenancePanel::selectedResultRowIndex() const
{
    if (!m_resultsTree) {
        return -1;
    }
    QTreeWidgetItem *item = m_resultsTree->currentItem();
    if (!item) {
        const QList<QTreeWidgetItem *> sel = m_resultsTree->selectedItems();
        if (!sel.isEmpty()) {
            item = sel.first();
        }
    }
    if (!item) {
        return -1;
    }
    const QVariant v = item->data(0, kResultRowIdxRole);
    if (!v.isValid()) {
        return -1;
    }
    return v.toInt();
}

QVector<int> MaintenancePanel::selectedResultRowIndices() const
{
    QVector<int> out;
    if (!m_resultsTree) {
        return out;
    }
    const QList<QTreeWidgetItem *> sel = m_resultsTree->selectedItems();
    out.reserve(sel.size());
    QSet<int> seen;
    for (QTreeWidgetItem *item : sel) {
        if (!item) continue;
        const QVariant v = item->data(0, kResultRowIdxRole);
        if (!v.isValid()) continue;
        const int idx = v.toInt();
        if (idx >= 0 && idx < m_resultRows.size() && !seen.contains(idx)) {
            seen.insert(idx);
            out.append(idx);
        }
    }
    if (out.isEmpty()) {
        const int cur = selectedResultRowIndex();
        if (cur >= 0 && cur < m_resultRows.size()) {
            out.append(cur);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

QVector<int> MaintenancePanel::collectSelectedExcludableRowIndices() const
{
    const QVector<int> selected = selectedResultRowIndices();
    QVector<int> merged;
    QSet<int> seen;
    for (int sIdx : selected) {
        for (int tIdx : collectExcludableRowIndices(sIdx)) {
            if (!seen.contains(tIdx)) {
                seen.insert(tIdx);
                merged.append(tIdx);
            }
        }
    }
    std::sort(merged.begin(), merged.end());
    return merged;
}

QVector<int> MaintenancePanel::collectExcludableRowIndices(int selectedIdx) const
{
    QVector<int> indices;
    if (selectedIdx < 0 || selectedIdx >= m_resultRows.size()) {
        return indices;
    }
    const ResultRow &row = m_resultRows[selectedIdx];
    if (row.kind == ResultRow::Detail) {
        if (row.excludable) {
            indices.append(selectedIdx);
        }
        return indices;
    }

    if (row.kind == ResultRow::Entry) {
        for (int i = selectedIdx + 1; i < m_resultRows.size(); ++i) {
            const ResultRow &r = m_resultRows[i];
            if (r.kind == ResultRow::Section || r.kind == ResultRow::Entry) {
                break;
            }
            if (r.kind == ResultRow::Detail && r.parentEntryIdx == selectedIdx && r.excludable) {
                indices.append(i);
            }
        }
        if (indices.isEmpty() && row.excludable) {
            indices.append(selectedIdx);
        }
        return indices;
    }

    // Section row: gather all excludable child findings in a single O(section size) pass
    // (preferring individual Detail items inside collapsible groups over summary headers,
    // plus standalone excludable entries).
    int i = selectedIdx + 1;
    while (i < m_resultRows.size() && m_resultRows[i].kind != ResultRow::Section) {
        const ResultRow &r = m_resultRows[i];
        if (r.parentSectionIdx != selectedIdx) {
            ++i;
            continue;
        }
        if (r.kind == ResultRow::Entry) {
            const int entryIdx = i;
            QVector<int> childDetails;
            ++i;
            while (i < m_resultRows.size() && m_resultRows[i].kind == ResultRow::Detail
                   && m_resultRows[i].parentEntryIdx == entryIdx) {
                if (m_resultRows[i].excludable) {
                    childDetails.append(i);
                }
                ++i;
            }
            if (!childDetails.isEmpty()) {
                indices.append(childDetails);
            } else if (r.excludable) {
                indices.append(entryIdx);
            }
        } else {
            if (r.kind == ResultRow::Detail && r.parentEntryIdx < 0 && r.excludable) {
                indices.append(i);
            }
            ++i;
        }
    }
    return indices;
}

QString MaintenancePanel::formatVisibleResultsAsText() const
{
    if (!m_resultsTree) {
        return {};
    }
    QStringList out;
    for (int i = 0; i < m_resultsTree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *sec = m_resultsTree->topLevelItem(i);
        if (!out.isEmpty()) {
            out << QString();
        }
        out << sec->text(0);
        for (int j = 0; j < sec->childCount(); ++j) {
            QTreeWidgetItem *ent = sec->child(j);
            out << QStringLiteral("  ") + ent->text(0);
            for (int k = 0; k < ent->childCount(); ++k) {
                QTreeWidgetItem *det = ent->child(k);
                out << QStringLiteral("    ") + det->text(0);
            }
        }
    }
    return out.join(QLatin1Char('\n'));
}

void MaintenancePanel::onResultsFilterChanged()
{
    renderResultsView();
}

void MaintenancePanel::onResultsSelectionChanged()
{
    updateResultsButtons();
}

void MaintenancePanel::updateResultsButtons()
{
    const QVector<int> selRows = selectedResultRowIndices();
    const bool hasRow = !selRows.isEmpty();
    const QVector<int> targets = collectSelectedExcludableRowIndices();
    const bool excludable = !targets.isEmpty() && !m_running;

    if (m_copyResultBtn) {
        m_copyResultBtn->setEnabled(hasRow);
        m_copyResultBtn->setText(
            selRows.size() > 1 ? tr("Copy Selected (%1)").arg(selRows.size()) : tr("Copy Line"));
    }
    if (m_excludeSelectedBtn) {
        m_excludeSelectedBtn->setEnabled(excludable);
        m_excludeSelectedBtn->setText(
            targets.size() > 1 ? tr("Exclude All (%1)…").arg(targets.size()) : tr("Exclude Selected…"));
    }
    if (m_resultsHintLabel) {
        const QString levelKey = m_resultsLevelFilter ? m_resultsLevelFilter->currentData().toString() : QStringLiteral("all");
        if (excludable && targets.size() > 1) {
            m_resultsHintLabel->setText(
                tr("Ready to merge and exclude all %1 selected finding(s) as one local rule.")
                    .arg(targets.size()));
        } else if (excludable) {
            m_resultsHintLabel->setText(
                tr("Ready to exclude this %1 item in the local database.")
                    .arg(scopeLabel(m_resultRows[targets.first()].exclusionScope).toLower()));
        } else if (selRows.size() == 1 && !m_resultRows[selRows.first()].matchedExclusionId.isEmpty()) {
            m_resultsHintLabel->setText(tr("This line is already covered by an active exclusion rule."));
        } else if (levelKey == QLatin1String("excluded")
                   && m_resultsTree && m_resultsTree->topLevelItemCount() == 0
                   && m_summary.totalExcludedCount() > 0) {
            m_resultsHintLabel->setText(
                tr("%1 suppressed. Enable 'Show excluded' and re-run to inspect.")
                    .arg(m_summary.totalExcludedCount()));
        } else {
            m_resultsHintLabel->setText(
                tr("Select findings (Ctrl/Shift + click) or a section to exclude locally."));
        }
    }
}

void MaintenancePanel::onResultsContextMenu(const QPoint &pos)
{
    if (!m_resultsTree) {
        return;
    }
    // Preserve multi-selection when right-clicking an already-selected item
    if (QTreeWidgetItem *clicked = m_resultsTree->itemAt(pos)) {
        if (!clicked->isSelected()) {
            m_resultsTree->clearSelection();
            clicked->setSelected(true);
            m_resultsTree->setCurrentItem(clicked);
        }
    }
    updateResultsButtons();

    const QVector<int> selRows = selectedResultRowIndices();
    const bool hasRow = !selRows.isEmpty();
    const QVector<int> targets = collectSelectedExcludableRowIndices();
    const bool excludable = !targets.isEmpty() && !m_running;
    const bool hasItems = m_resultsTree->topLevelItemCount() > 0;

    QMenu menu(this);
    QAction *actExclude = menu.addAction(
        QIcon::fromTheme(QStringLiteral("list-add")),
        targets.size() > 1 ? tr("Merge & Exclude All %1 Items…").arg(targets.size())
                           : tr("Exclude / Ignore Selected…"));
    actExclude->setEnabled(excludable);
    connect(actExclude, &QAction::triggered, this, &MaintenancePanel::onExcludeSelectedClicked);

    QAction *actCopyLine = menu.addAction(
        QIcon::fromTheme(QStringLiteral("edit-copy")),
        selRows.size() > 1 ? tr("Copy Selected (%1)").arg(selRows.size()) : tr("Copy Line"));
    actCopyLine->setEnabled(hasRow);
    connect(actCopyLine, &QAction::triggered, this, &MaintenancePanel::onCopyResultLineClicked);

    QAction *actCopyAll = menu.addAction(QIcon::fromTheme(QStringLiteral("edit-copy")), tr("Copy All Results"));
    actCopyAll->setEnabled(hasItems);
    connect(actCopyAll, &QAction::triggered, this, &MaintenancePanel::onCopyAllResultsClicked);

    menu.addSeparator();

    QAction *actExpandAll = menu.addAction(QIcon::fromTheme(QStringLiteral("view-list-tree")), tr("Expand All"));
    actExpandAll->setEnabled(hasItems);
    connect(actExpandAll, &QAction::triggered, m_resultsTree, &QTreeWidget::expandAll);

    QAction *actCollapseAll = menu.addAction(QIcon::fromTheme(QStringLiteral("view-list-details")), tr("Collapse All"));
    actCollapseAll->setEnabled(hasItems);
    connect(actCollapseAll, &QAction::triggered, m_resultsTree, &QTreeWidget::collapseAll);

    menu.exec(m_resultsTree->viewport()->mapToGlobal(pos));
}

void MaintenancePanel::onCopyResultLineClicked()
{
    const QVector<int> selRows = selectedResultRowIndices();
    if (selRows.isEmpty()) {
        return;
    }
    QStringList lines;
    lines.reserve(selRows.size());
    for (int idx : selRows) {
        lines.append(m_resultRows[idx].text);
    }
    if (QClipboard *cb = QGuiApplication::clipboard()) {
        cb->setText(lines.join(QLatin1Char('\n')));
    }
    emit statusBannerRequested(
        KMessageWidget::Information,
        selRows.size() > 1 ? tr("Copied %1 selected result lines to clipboard.").arg(selRows.size())
                           : tr("Copied selected result line to clipboard."),
        true);
}

void MaintenancePanel::onCopyAllResultsClicked()
{
    const QString text = formatVisibleResultsAsText();
    if (text.trimmed().isEmpty()) {
        return;
    }
    if (QClipboard *cb = QGuiApplication::clipboard()) {
        cb->setText(text);
    }
    emit statusBannerRequested(KMessageWidget::Information, tr("Copied all visible results to clipboard."), true);
}

void MaintenancePanel::onExcludeSelectedClicked()
{
    const QVector<int> targets = collectSelectedExcludableRowIndices();
    if (targets.isEmpty()) {
        return;
    }

    QStringList sampleDisplayItems;
    QStringList sampleRawItems;
    QVector<MaintenanceLevel> sampleLevels;
    sampleDisplayItems.reserve(targets.size());
    sampleRawItems.reserve(targets.size());
    sampleLevels.reserve(targets.size());

    bool mixedScopes = false;
    bool mixedSections = false;
    int critCount = 0;
    int warnCount = 0;
    const ExclusionScope firstScope = m_resultRows[targets.first()].exclusionScope;
    const QString firstSection = m_resultRows[targets.first()].section;
    for (int tIdx : targets) {
        const ResultRow &trRow = m_resultRows[tIdx];
        const QString disp = trRow.text.trimmed().isEmpty() ? trRow.rawText.trimmed() : trRow.text.trimmed();
        const QString raw = trRow.rawText.trimmed().isEmpty() ? disp : trRow.rawText.trimmed();
        sampleDisplayItems.append(disp);
        sampleRawItems.append(raw);
        sampleLevels.append(trRow.level);
        if (trRow.level == MaintenanceLevel::Crit) ++critCount;
        else if (trRow.level == MaintenanceLevel::Warn) ++warnCount;
        if (trRow.exclusionScope != firstScope) {
            mixedScopes = true;
        }
        if (trRow.section != firstSection) {
            mixedSections = true;
        }
    }

    const ExclusionScope unifiedScope = mixedScopes ? ExclusionScope::Any : firstScope;
    const QString secName = (!mixedSections && !firstSection.isEmpty())
        ? firstSection
        : tr("Selected findings");

    MaintenanceExclusion draft;
    draft.scope = unifiedScope;
    draft.sectionHint = mixedSections ? QString() : firstSection;
    draft.excludedItems = sampleDisplayItems;
    draft.sampleLine = sampleDisplayItems.first();
    draft.enabled = true;

    if (targets.size() == 1) {
        draft.matchType = ExclusionMatchType::Contains;
        draft.pattern = MaintenanceDatabase::suggestPatternFromResult(unifiedScope, sampleRawItems.first());
        draft.label = draft.pattern.left(72);
    } else {
        const QString mergedPat = MaintenanceDatabase::buildMergedRegexPattern(unifiedScope, sampleRawItems);
        const bool isRegexMerged = mergedPat.startsWith(QStringLiteral("(?:")) && mergedPat.endsWith(QLatin1Char(')'));
        draft.matchType = isRegexMerged ? ExclusionMatchType::Regex : ExclusionMatchType::Contains;
        draft.pattern = mergedPat;
        QStringList sevParts;
        if (critCount > 0) sevParts << tr("%1 CRIT").arg(critCount);
        if (warnCount > 0) sevParts << tr("%1 WARN").arg(warnCount);
        const QString sevSummary = sevParts.isEmpty()
            ? tr("%1 item(s)").arg(targets.size())
            : sevParts.join(QStringLiteral(" · "));
        draft.label = QStringLiteral("%1 (%2)").arg(secName, sevSummary);
    }

    MaintenanceExclusion created;
    if (!openExclusionDialog(&draft, sampleDisplayItems, sampleLevels, &created)) {
        return;
    }

    QString err;
    const QString newId = m_db.addManualExclusion(created, MaintenanceDatabase::defaultStoragePath(), &err);
    if (newId.isEmpty()) {
        emit statusBannerRequested(KMessageWidget::Warning, tr("Could not add exclusion: %1").arg(err), true);
        return;
    }

    if (const MaintenanceExclusion *saved = m_db.findById(newId)) {
        appendMaintLog(MaintenanceLogLevel::Info,
                       tr("Added manual exclusion [%1]: %2 (%3 item(s))")
                           .arg(MaintenanceDatabase::scopeToKey(saved->scope), saved->label)
                           .arg(qMax(1, static_cast<int>(saved->excludedItems.size()))));
        rebuildResultsFromBaseline(newId);
    }

    populateExclusionsTree(newId);
    updateSummaryPills();
    updateResultsButtons();
    emit statusBannerRequested(
        KMessageWidget::Positive,
        targets.size() > 1
            ? tr("Merged %1 findings into one local exclusion — future maintenance runs will ignore them.").arg(targets.size())
            : tr("Exclusion saved to local database — future maintenance runs will ignore matching items."),
        true);
}

void MaintenancePanel::rebuildResultsFromBaseline(const QString &recordNewRuleId)
{
    if (m_baselineResultRows.isEmpty() || m_running) {
        return;
    }

    const bool spanish = isSpanish();
    MaintenanceSummary proj = m_baselineSummary;

    // 1. Identify baseline suppressed findings whose original exclusion was removed or disabled
    //    (and which are not covered by any other active rule) so they immediately reappear in Results.
    struct RestoredBucket {
        QVector<MaintenanceSuppressedFinding> logCrit;
        QVector<MaintenanceSuppressedFinding> logWarn;
        QVector<MaintenanceSuppressedFinding> xbpsCrit;
        QVector<MaintenanceSuppressedFinding> checkItems;
    };
    QHash<QString, RestoredBucket> restoredBySection;
    QSet<QString> inactiveRuleIds;
    for (const MaintenanceSuppressedFinding &sf : m_baselineSummary.suppressedFindings) {
        const MaintenanceExclusion *origRule = m_db.findById(sf.exclusionId);
        const bool origStillActive = origRule && origRule->enabled;
        if (origStillActive) {
            continue;
        }
        inactiveRuleIds.insert(sf.exclusionId);
        if (m_db.findMatchingExclusion(sf.scope, sf.rawText) != nullptr) {
            continue;
        }
        RestoredBucket &bucket = restoredBySection[sf.section];
        const int dec = qMax(1, sf.hitCount);
        if (sf.scope == ExclusionScope::Log) {
            if (sf.originalLevel == MaintenanceLevel::Crit) bucket.logCrit.append(sf);
            else bucket.logWarn.append(sf);
            proj.excludedLogCount = qMax(0, proj.excludedLogCount - dec);
        } else if (sf.scope == ExclusionScope::Xbps) {
            bucket.xbpsCrit.append(sf);
            proj.excludedXbpsCount = qMax(0, proj.excludedXbpsCount - dec);
        } else {
            bucket.checkItems.append(sf);
            proj.excludedCheckCount = qMax(0, proj.excludedCheckCount - dec);
        }
    }

    // 2. Index baseline rows by section/entry for clean full reconstruction.
    QHash<int, QVector<int>> detailsByEntry;
    QHash<int, QVector<int>> directDetailsBySection;
    QHash<int, QVector<int>> entriesBySection;
    QVector<int> sectionOrder;

    for (int i = 0; i < m_baselineResultRows.size(); ++i) {
        const ResultRow &r = m_baselineResultRows[i];
        if (r.kind == ResultRow::Section) {
            sectionOrder.append(i);
        } else if (r.kind == ResultRow::Entry) {
            entriesBySection[r.parentSectionIdx].append(i);
        } else if (r.kind == ResultRow::Detail) {
            if (r.parentEntryIdx >= 0) {
                detailsByEntry[r.parentEntryIdx].append(i);
            } else {
                directDetailsBySection[r.parentSectionIdx].append(i);
            }
        }
    }

    QVector<ResultRow> rebuilt;
    rebuilt.reserve(m_baselineResultRows.size() + sectionOrder.size() * 2);

    QHash<QString, int> newRuleHits;
    QHash<QString, QStringList> newRuleItems;

    for (int oldSecIdx : sectionOrder) {
        const ResultRow secRow = m_baselineResultRows[oldSecIdx];
        const int newSecIdx = rebuilt.size();
        rebuilt.append(secRow);

        const RestoredBucket restored = restoredBySection.value(secRow.text);
        const bool hasRestoredLogCrit = !restored.logCrit.isEmpty();
        const bool hasRestoredLogWarn = !restored.logWarn.isEmpty();
        const bool hasRestoredXbpsCrit = !restored.xbpsCrit.isEmpty();

        QHash<QString, QVector<ResultRow>> newlyExcludedByRule;
        QStringList newlyExcludedRuleOrder;

        auto trackNewlyExcluded = [&](const MaintenanceExclusion *hit, const ResultRow &srcRow) {
            if (!newlyExcludedByRule.contains(hit->id)) {
                newlyExcludedRuleOrder.append(hit->id);
            }
            ResultRow exclItem = srcRow;
            exclItem.kind = ResultRow::Detail;
            exclItem.level = MaintenanceLevel::Excluded;
            exclItem.excludable = false;
            exclItem.matchedExclusionId = hit->id;
            newlyExcludedByRule[hit->id].append(exclItem);

            if (srcRow.exclusionScope == ExclusionScope::Log) proj.excludedLogCount++;
            else if (srcRow.exclusionScope == ExclusionScope::Xbps) proj.excludedXbpsCount++;
            else proj.excludedCheckCount++;

            if (!recordNewRuleId.isEmpty() && hit->id == recordNewRuleId) {
                newRuleHits[hit->id] = newRuleHits.value(hit->id, 0) + 1;
                const QString cleanDisp = MaintenanceDatabase::cleanDisplayLine(
                    srcRow.text.trimmed().isEmpty() ? srcRow.rawText : srcRow.text);
                if (!cleanDisp.isEmpty() && !newRuleItems[hit->id].contains(cleanDisp)) {
                    newRuleItems[hit->id].append(cleanDisp);
                }
            }
        };

        for (int oldEntryIdx : entriesBySection.value(oldSecIdx)) {
            const ResultRow entRow = m_baselineResultRows[oldEntryIdx];
            const QVector<int> childIdxs = detailsByEntry.value(oldEntryIdx);

            // Drop stale baseline [EXCL] entries if their exclusion was removed/disabled
            if (entRow.level == MaintenanceLevel::Excluded && !entRow.matchedExclusionId.isEmpty()) {
                const MaintenanceExclusion *rule = m_db.findById(entRow.matchedExclusionId);
                if (!rule || !rule->enabled || inactiveRuleIds.contains(entRow.matchedExclusionId)) {
                    continue;
                }
                ResultRow keptEnt = entRow;
                keptEnt.parentSectionIdx = newSecIdx;
                const int newEntIdx = rebuilt.size();
                rebuilt.append(keptEnt);
                for (int dIdx : childIdxs) {
                    ResultRow kd = m_baselineResultRows[dIdx];
                    kd.parentSectionIdx = newSecIdx;
                    kd.parentEntryIdx = newEntIdx;
                    rebuilt.append(kd);
                }
                continue;
            }

            // Drop contradictory baseline [OK] lines if restored errors/warnings now exist in this section
            if (entRow.level == MaintenanceLevel::Ok) {
                const QString raw = entRow.rawText;
                if ((hasRestoredLogCrit && raw.contains(QStringLiteral("No real critical errors"), Qt::CaseInsensitive))
                    || (hasRestoredLogWarn && raw.contains(QStringLiteral("No relevant warnings"), Qt::CaseInsensitive))
                    || (hasRestoredXbpsCrit && raw.contains(QStringLiteral("XBPS package database integrity clean"), Qt::CaseInsensitive))) {
                    if (proj.okCount > 0) proj.okCount--;
                    continue;
                }
            }

            if (!childIdxs.isEmpty()) {
                QVector<ResultRow> keptDetails;
                int excludableKept = 0;
                int matchedHere = 0;
                for (int dIdx : childIdxs) {
                    const ResultRow &dRow = m_baselineResultRows[dIdx];
                    const MaintenanceExclusion *hit = dRow.excludable
                        ? m_db.findMatchingExclusion(dRow.exclusionScope, dRow.rawText)
                        : nullptr;
                    if (hit) {
                        trackNewlyExcluded(hit, dRow);
                        ++matchedHere;
                    } else {
                        keptDetails.append(dRow);
                        if (dRow.excludable) {
                            ++excludableKept;
                        }
                    }
                }

                if (matchedHere > 0 && excludableKept == 0) {
                    if (entRow.level == MaintenanceLevel::Crit && proj.critCount > 0) proj.critCount--;
                    else if (entRow.level == MaintenanceLevel::Warn && proj.warnCount > 0) proj.warnCount--;
                } else {
                    ResultRow keptEnt = entRow;
                    keptEnt.parentSectionIdx = newSecIdx;
                    const int newEntIdx = rebuilt.size();
                    rebuilt.append(keptEnt);
                    for (ResultRow &kd : keptDetails) {
                        kd.parentSectionIdx = newSecIdx;
                        kd.parentEntryIdx = newEntIdx;
                        rebuilt.append(std::move(kd));
                    }
                }
            } else {
                const MaintenanceExclusion *hit = entRow.excludable
                    ? m_db.findMatchingExclusion(entRow.exclusionScope, entRow.rawText)
                    : nullptr;
                if (hit) {
                    if (entRow.level == MaintenanceLevel::Crit && proj.critCount > 0) proj.critCount--;
                    else if (entRow.level == MaintenanceLevel::Warn && proj.warnCount > 0) proj.warnCount--;
                    trackNewlyExcluded(hit, entRow);
                } else {
                    ResultRow keptEnt = entRow;
                    keptEnt.parentSectionIdx = newSecIdx;
                    rebuilt.append(keptEnt);
                }
            }
        }

        for (int dIdx : directDetailsBySection.value(oldSecIdx)) {
            const ResultRow &dRow = m_baselineResultRows[dIdx];
            const MaintenanceExclusion *hit = dRow.excludable
                ? m_db.findMatchingExclusion(dRow.exclusionScope, dRow.rawText)
                : nullptr;
            if (hit) {
                trackNewlyExcluded(hit, dRow);
            } else {
                ResultRow kd = dRow;
                kd.parentSectionIdx = newSecIdx;
                kd.parentEntryIdx = -1;
                rebuilt.append(kd);
            }
        }

        // Inject restored findings from any exclusion that was deleted or disabled since the last run
        auto appendRestoredGroup = [&](MaintenanceLevel lvl,
                                       const QString &headerText,
                                       const QVector<MaintenanceSuppressedFinding> &items) {
            if (items.isEmpty()) {
                return;
            }
            ResultRow ent;
            ent.kind = ResultRow::Entry;
            ent.level = lvl;
            ent.section = secRow.text;
            ent.text = headerText;
            ent.rawText = headerText;
            ent.exclusionScope = items.first().scope;
            ent.excludable = true;
            ent.parentSectionIdx = newSecIdx;
            const int entIdx = rebuilt.size();
            rebuilt.append(ent);
            if (lvl == MaintenanceLevel::Crit) proj.critCount++;
            else if (lvl == MaintenanceLevel::Warn) proj.warnCount++;

            for (const MaintenanceSuppressedFinding &sf : items) {
                ResultRow det;
                det.kind = ResultRow::Detail;
                det.level = lvl;
                det.section = secRow.text;
                det.text = sf.text;
                det.rawText = sf.rawText;
                det.exclusionScope = sf.scope;
                det.excludable = true;
                det.parentSectionIdx = newSecIdx;
                det.parentEntryIdx = entIdx;
                rebuilt.append(det);
            }
        };

        appendRestoredGroup(
            MaintenanceLevel::Crit,
            tr("Found %1 distinct error type(s) in logs:").arg(restored.logCrit.size()),
            restored.logCrit);
        appendRestoredGroup(
            MaintenanceLevel::Warn,
            tr("Found %1 distinct warning type(s) in logs:").arg(restored.logWarn.size()),
            restored.logWarn);
        appendRestoredGroup(
            MaintenanceLevel::Crit,
            tr("xbps-pkgdb -a reported %1 issue(s):").arg(restored.xbpsCrit.size()),
            restored.xbpsCrit);

        for (const MaintenanceSuppressedFinding &sf : restored.checkItems) {
            ResultRow ent;
            ent.kind = ResultRow::Entry;
            ent.level = sf.originalLevel;
            ent.section = secRow.text;
            ent.text = sf.text;
            ent.rawText = sf.rawText;
            ent.exclusionScope = sf.scope;
            ent.excludable = (sf.originalLevel == MaintenanceLevel::Crit || sf.originalLevel == MaintenanceLevel::Warn);
            ent.parentSectionIdx = newSecIdx;
            rebuilt.append(ent);
            if (sf.originalLevel == MaintenanceLevel::Crit) proj.critCount++;
            else if (sf.originalLevel == MaintenanceLevel::Warn) proj.warnCount++;
        }

        // Emit ONE merged collapsible [EXCL] entry per active rule that matched baseline rows
        for (const QString &ruleId : newlyExcludedRuleOrder) {
            QVector<ResultRow> &items = newlyExcludedByRule[ruleId];
            if (items.isEmpty()) {
                continue;
            }
            const MaintenanceExclusion *rule = m_db.findById(ruleId);
            const QString ruleLabel = rule ? rule->displayLabel(spanish) : ruleId;

            ResultRow mergedHeader;
            mergedHeader.kind = ResultRow::Entry;
            mergedHeader.level = MaintenanceLevel::Excluded;
            mergedHeader.section = secRow.text;
            mergedHeader.text = tr("%1 (%2 excluded):").arg(ruleLabel).arg(items.size());
            mergedHeader.rawText = ruleLabel;
            mergedHeader.exclusionScope = rule ? rule->scope : items.first().exclusionScope;
            mergedHeader.excludable = false;
            mergedHeader.matchedExclusionId = ruleId;
            mergedHeader.parentSectionIdx = newSecIdx;
            const int mergedEntIdx = rebuilt.size();
            rebuilt.append(mergedHeader);

            for (ResultRow &item : items) {
                item.parentSectionIdx = newSecIdx;
                item.parentEntryIdx = mergedEntIdx;
                rebuilt.append(std::move(item));
            }
        }
    }

    m_resultRows = std::move(rebuilt);
    m_summary = proj;

    if (!newRuleHits.isEmpty()) {
        for (auto it = newRuleHits.constBegin(); it != newRuleHits.constEnd(); ++it) {
            m_lastRunHits[it.key()] = m_lastRunHits.value(it.key(), 0) + it.value();
        }
        QHash<QString, QString> sampleMap;
        for (auto it = newRuleItems.constBegin(); it != newRuleItems.constEnd(); ++it) {
            if (!it.value().isEmpty()) {
                sampleMap.insert(it.key(), it.value().first());
            }
        }
        m_db.recordMatches(newRuleHits, sampleMap, MaintenanceDatabase::defaultStoragePath(), newRuleItems);
    }

    renderResultsView();
    updateSummaryPills();
    updateResultsButtons();

    if (m_summary.completed) {
        if (m_summary.critCount > 0) {
            setStatusHeader(m_colors.critical, tr("NEEDS ATTENTION"), m_statusSubtitleLabel->text());
        } else if (m_summary.warnCount > 0) {
            setStatusHeader(m_colors.brandAccent, tr("WARNINGS FOUND"), m_statusSubtitleLabel->text());
        } else {
            setStatusHeader(m_colors.positive, tr("SYSTEM HEALTHY"), m_statusSubtitleLabel->text());
        }
    }
}

void MaintenancePanel::handleRunFinished(const MaintenanceSummary &summary)
{
    m_summary = summary;
    m_baselineResultRows = m_resultRows;
    m_baselineSummary = summary;
    m_lastRunHits = summary.exclusionHits;
    setRunningUi(false);

    if (!summary.exclusionHits.isEmpty() || !summary.exclusionSampleLists.isEmpty()) {
        m_db.recordMatches(summary.exclusionHits,
                           summary.exclusionSamples,
                           MaintenanceDatabase::defaultStoragePath(),
                           summary.exclusionSampleLists);
    }
    MaintenanceRunRecord runRec;
    runRec.mode = MaintenanceEngine::modeKey(m_activeMode);
    runRec.status = summary.statusKey;
    runRec.okCount = summary.okCount;
    runRec.warnCount = summary.warnCount;
    runRec.critCount = summary.critCount;
    runRec.excludedCount = summary.totalExcludedCount();
    runRec.freedBytes = summary.freedBytes;
    m_db.recordRun(runRec, summary.detectedProfile);

    populateExclusionsTree();
    updateSummaryPills();
    renderResultsView();
    if (m_emittedLoading) {
        m_emittedLoading = false;
        emit loadingStateChanged(false, QString());
    }
    if (m_resultsStack) {
        m_resultsStack->setCurrentIndex(m_resultRows.isEmpty() ? kResultsPlaceholderPage : kResultsViewPage);
    }
    refreshSystemInfoCard();

    const QString doneLabel = completionLabel(m_activeMode);
    if (summary.canceled) {
        setStatusHeader(m_colors.muted,
                        tr("Run cancelled"),
                        tr("%1 was stopped before finishing.").arg(doneLabel));
        emit statusBannerRequested(
            KMessageWidget::Information,
            tr("Maintenance job stopped. Review Results or Maintenance Logs for details."),
            true);
        return;
    }

    QColor color = m_colors.info;
    KMessageWidget::MessageType msgType = KMessageWidget::Information;
    QString titleText = summary.statusKey;

    if (summary.statusKey == QLatin1String("NEEDS ATTENTION")) {
        color = m_colors.critical;
        msgType = KMessageWidget::Error;
        titleText = tr("NEEDS ATTENTION");
    } else if (summary.statusKey == QLatin1String("WARNINGS FOUND")) {
        color = m_colors.brandAccent;
        msgType = KMessageWidget::Warning;
        titleText = tr("WARNINGS FOUND");
    } else if (summary.statusKey == QLatin1String("SYSTEM HEALTHY")) {
        color = m_colors.positive;
        msgType = KMessageWidget::Positive;
        titleText = tr("SYSTEM HEALTHY");
    }

    const QString doneTime = QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
    m_lastCompletedTime = doneTime;
    setStatusHeader(color, titleText, tr("%1 completed at %2").arg(doneLabel, doneTime));

    QString banner = tr("%1 finished: %2 OK · %3 WARN · %4 CRIT")
                         .arg(doneLabel)
                         .arg(summary.okCount)
                         .arg(summary.warnCount)
                         .arg(summary.critCount);
    if (summary.totalExcludedCount() > 0) {
        banner += tr(" · %1 excluded").arg(summary.totalExcludedCount());
    }
    if (summary.hasFreed) {
        banner += tr(" · %1: %2")
                      .arg(summary.dryRunFreed ? tr("Would free") : tr("Space freed"),
                           MaintenanceEngine::formatBytes(summary.freedBytes));
    }
    emit statusBannerRequested(msgType, banner + QLatin1Char('.'), true);

    if (m_resultsTree) {
        m_resultsTree->verticalScrollBar()->setValue(0);
    }

    if (window() && !window()->isActiveWindow()) {
        emit notificationRequested(tr("Nexoid Maintenance — %1").arg(titleText), banner);
    }
}

// ---------------------------------------------------------------------------
// Dedicated Maintenance Logs Sub-Tab
// ---------------------------------------------------------------------------

QString MaintenancePanel::stripRedundantLogTag(const QString &msg)
{
    static const QStringList prefixes = {
        QStringLiteral("[OK]"),
        QStringLiteral("[INFO]"),
        QStringLiteral("[WARN]"),
        QStringLiteral("[CRIT]"),
        QStringLiteral("[ERR]"),
    };
    const QString trimmed = msg.trimmed();
    for (const QString &prefix : prefixes) {
        if (trimmed.startsWith(prefix, Qt::CaseInsensitive)) {
            const int restPos = prefix.size();
            if (restPos == trimmed.size() || trimmed.at(restPos).isSpace()) {
                return trimmed.mid(restPos).trimmed();
            }
        }
    }
    return msg;
}

void MaintenancePanel::appendMaintLog(MaintenanceLogLevel level, const QString &message)
{
    if (message.trimmed().isEmpty()) {
        return;
    }
    QString cleanMessage = (level == MaintenanceLogLevel::Detail)
        ? message.trimmed()
        : stripRedundantLogTag(message);
    if (cleanMessage.isEmpty()) {
        return;
    }

    MaintLogEntry entry;
    entry.timestamp = QDateTime::currentDateTime();
    entry.timeText = entry.timestamp.toString(QStringLiteral("HH:mm:ss"));
    entry.level = level;
    entry.message = cleanMessage;

    constexpr int kMaxMaintLogs = 5000;
    constexpr int kEvictMaintLogs = 500;
    if (m_maintLogs.size() >= kMaxMaintLogs) {
        m_maintLogs.erase(m_maintLogs.begin(), m_maintLogs.begin() + kEvictMaintLogs);
        m_currentRunLogStartIdx = qMax(0, m_currentRunLogStartIdx - kEvictMaintLogs);
        m_maintLogs.append(entry);
        renderMaintLogs();
        return;
    }

    m_maintLogs.append(entry);

    if (maintLogMatchesFilter(entry)) {
        ++m_maintLogShownCount;
        appendFormattedMaintLog(entry, true);
    }
    updateMaintLogFooterUi();
}

bool MaintenancePanel::maintLogMatchesFilter(const MaintLogEntry &entry) const
{
    if (m_maintLogLevelFilter) {
        const QString lvl = m_maintLogLevelFilter->currentData().toString();
        if (lvl == QLatin1String("success") && entry.level != MaintenanceLogLevel::Success) return false;
        if (lvl == QLatin1String("info") && entry.level != MaintenanceLogLevel::Info
            && entry.level != MaintenanceLogLevel::Detail) return false;
        if (lvl == QLatin1String("warning") && entry.level != MaintenanceLogLevel::Warning) return false;
        if (lvl == QLatin1String("error") && entry.level != MaintenanceLogLevel::Error) return false;
    }
    if (m_maintLogSearchEdit) {
        const QString q = m_maintLogSearchEdit->text().trimmed();
        if (!q.isEmpty()
            && !entry.message.contains(q, Qt::CaseInsensitive)
            && !entry.timeText.contains(q, Qt::CaseInsensitive)) {
            return false;
        }
    }
    return true;
}

void MaintenancePanel::appendFormattedMaintLog(const MaintLogEntry &entry, bool autoScroll)
{
    if (!m_maintLogView) {
        return;
    }
    QTextCursor cursor = m_maintLogView->textCursor();
    cursor.movePosition(QTextCursor::End);
    if (!m_maintLogView->document()->isEmpty()) {
        cursor.insertText(QStringLiteral("\n"));
    }

    QTextCharFormat tsFmt;
    tsFmt.setForeground(m_colors.muted);
    cursor.insertText(entry.timeText + QLatin1Char(' '), tsFmt);

    QString tag = QStringLiteral("[INFO]");
    QColor badgeCol = m_colors.info;
    QColor msgCol = m_colors.normal;
    switch (entry.level) {
    case MaintenanceLogLevel::Info:
        tag = QStringLiteral("[INFO]");
        badgeCol = m_colors.info;
        msgCol = m_colors.normal;
        break;
    case MaintenanceLogLevel::Success:
        tag = QStringLiteral("[OK]");
        badgeCol = m_colors.positive;
        msgCol = m_colors.positive;
        break;
    case MaintenanceLogLevel::Warning:
        tag = QStringLiteral("[WARN]");
        badgeCol = m_colors.brandAccent;
        msgCol = m_colors.brandAccent;
        break;
    case MaintenanceLogLevel::Error:
        tag = QStringLiteral("[ERR]");
        badgeCol = m_colors.critical;
        msgCol = m_colors.critical;
        break;
    case MaintenanceLogLevel::Detail:
        tag = QStringLiteral("[-]");
        badgeCol = m_colors.muted;
        msgCol = m_colors.muted;
        break;
    }

    QTextCharFormat badgeFmt;
    badgeFmt.setForeground(badgeCol);
    badgeFmt.setFontWeight(QFont::DemiBold);
    cursor.insertText(tag + QLatin1Char(' '), badgeFmt);

    QTextCharFormat msgFmt;
    msgFmt.setForeground(msgCol);
    if (entry.level == MaintenanceLogLevel::Error) {
        msgFmt.setFontWeight(QFont::DemiBold);
    }
    cursor.insertText(entry.message, msgFmt);

    if (autoScroll) {
        QScrollBar *sb = m_maintLogView->verticalScrollBar();
        sb->setValue(sb->maximum());
    }
}

void MaintenancePanel::renderMaintLogs()
{
    if (!m_maintLogView) {
        return;
    }
    m_maintLogView->setUpdatesEnabled(false);
    m_maintLogView->clear();
    QTextCursor editCursor = m_maintLogView->textCursor();
    editCursor.beginEditBlock();
    m_maintLogShownCount = 0;
    for (const MaintLogEntry &e : m_maintLogs) {
        if (maintLogMatchesFilter(e)) {
            ++m_maintLogShownCount;
            appendFormattedMaintLog(e, false);
        }
    }
    editCursor.endEditBlock();
    if (QScrollBar *sb = m_maintLogView->verticalScrollBar()) {
        sb->setValue(sb->maximum());
    }
    m_maintLogView->setUpdatesEnabled(true);
    updateMaintLogFooterUi();
}

void MaintenancePanel::updateMaintLogFooterUi()
{
    const int total = m_maintLogs.size();
    if (m_maintLogCountLabel) {
        m_maintLogCountLabel->setText(tr("Showing %1 of %2 log entries").arg(m_maintLogShownCount).arg(total));
    }
    if (m_subTabs) {
        m_subTabs->setTabText(kSubTabLogs, total > 0 ? tr("Logs (%1)").arg(total) : tr("Logs"));
    }
}

void MaintenancePanel::updateMaintLogFooter()
{
    int shown = 0;
    for (const MaintLogEntry &e : m_maintLogs) {
        if (maintLogMatchesFilter(e)) {
            ++shown;
        }
    }
    m_maintLogShownCount = shown;
    updateMaintLogFooterUi();
}

void MaintenancePanel::onMaintLogFilterChanged()
{
    renderMaintLogs();
}

void MaintenancePanel::onMaintLogExportClicked()
{
    if (!m_maintLogView) {
        return;
    }
    const QString defaultName = QDir::homePath()
        + QStringLiteral("/nexoid-maintenance-%1.log")
              .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const QString path = QFileDialog::getSaveFileName(
        window() ? window() : this,
        tr("Export Maintenance Log"),
        defaultName,
        tr("Log files (*.log *.txt);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        emit statusBannerRequested(KMessageWidget::Error,
                                   tr("Could not export Maintenance log: %1").arg(f.errorString()),
                                   true);
        return;
    }
    QTextStream ts(&f);
    ts << m_maintLogView->toPlainText() << '\n';
    f.close();
    emit statusBannerRequested(KMessageWidget::Positive, tr("Maintenance log exported to %1.").arg(path), true);
}

void MaintenancePanel::onMaintLogCopyClicked()
{
    if (!m_maintLogView) {
        return;
    }
    if (QClipboard *cb = QGuiApplication::clipboard()) {
        cb->setText(m_maintLogView->toPlainText());
    }
    emit statusBannerRequested(KMessageWidget::Information, tr("Copied Maintenance log to clipboard."), true);
}

void MaintenancePanel::onMaintLogClearClicked()
{
    m_maintLogs.clear();
    m_maintLogShownCount = 0;
    m_currentRunLogStartIdx = 0;
    if (m_maintLogView) {
        m_maintLogView->clear();
    }
    updateMaintLogFooterUi();
}

// ---------------------------------------------------------------------------
// Exclusions Sub-Tab
// ---------------------------------------------------------------------------

void MaintenancePanel::populateExclusionsTree(const QString &preserveId)
{
    if (!m_exclTree) {
        return;
    }

    const QString query = m_exclSearchEdit ? m_exclSearchEdit->text().trimmed() : QString();
    const QString scopeKey = m_exclScopeFilter ? m_exclScopeFilter->currentData().toString() : QStringLiteral("all");
    const QString stateKey = m_exclStateFilter ? m_exclStateFilter->currentData().toString() : QStringLiteral("all");
    const bool spanish = isSpanish();

    // Preserve user expand/collapse state across tree rebuilds
    QSet<QString> expandedIds;
    for (int i = 0; i < m_exclTree->topLevelItemCount(); ++i) {
        QTreeWidgetItem *top = m_exclTree->topLevelItem(i);
        if (top && top->isExpanded()) {
            expandedIds.insert(top->data(0, kExclIdRole).toString());
        }
    }

    m_updatingExclTree = true;
    m_exclTree->setSortingEnabled(false);
    m_exclTree->clear();

    QTreeWidgetItem *toSelect = nullptr;
    int shown = 0;
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    mono.setPointSizeF(qMax(8.5, mono.pointSizeF() - 0.5));

    for (const MaintenanceExclusion &e : m_db.exclusions()) {
        if (scopeKey != QLatin1String("all") && MaintenanceDatabase::scopeToKey(e.scope) != scopeKey) {
            continue;
        }
        const int lastHits = m_lastRunHits.value(e.id, 0);
        if (stateKey == QLatin1String("manual") && e.builtIn) continue;
        if (stateKey == QLatin1String("builtin") && !e.builtIn) continue;
        if (stateKey == QLatin1String("enabled") && !e.enabled) continue;
        if (stateKey == QLatin1String("disabled") && e.enabled) continue;
        if (stateKey == QLatin1String("matched") && lastHits == 0) continue;

        const QString lbl = e.displayLabel(spanish);
        const QString rsn = e.displayReason(spanish);
        if (!query.isEmpty()) {
            bool matchedText = lbl.contains(query, Qt::CaseInsensitive)
                || rsn.contains(query, Qt::CaseInsensitive)
                || e.pattern.contains(query, Qt::CaseInsensitive)
                || e.sectionHint.contains(query, Qt::CaseInsensitive);
            if (!matchedText) {
                for (const QString &ci : e.excludedItems) {
                    if (ci.contains(query, Qt::CaseInsensitive)) {
                        matchedText = true;
                        break;
                    }
                }
            }
            if (!matchedText) {
                continue;
            }
        }

        auto *item = new ExclusionTreeItem(m_exclTree);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(0, e.enabled ? Qt::Checked : Qt::Unchecked);
        item->setSizeHint(0, QSize(0, 32));
        item->setText(0, lbl);
        item->setToolTip(0, rsn.isEmpty() ? lbl : (lbl + QStringLiteral("\n") + rsn));

        item->setText(1, scopeLabel(e.scope));
        const QColor scopeCol = (e.scope == ExclusionScope::Xbps || e.scope == ExclusionScope::Any)
            ? m_colors.brandAccent
            : m_colors.info;
        item->setForeground(1, QBrush(scopeCol));

        const QString patDisp = (!e.builtIn && e.excludedItems.size() > 1)
            ? tr("[%1 items] %2").arg(e.excludedItems.size()).arg(e.excludedItems.first())
            : QStringLiteral("[%1] %2").arg(matchTypeLabel(e.matchType), e.pattern);
        item->setText(2, patDisp);
        item->setToolTip(2, e.pattern);
        item->setFont(2, mono);

        item->setData(3, kExclBuiltInRole, e.builtIn);
        item->setData(3, kExclEnabledRole, e.enabled);
        if (e.builtIn) {
            item->setText(3, tr("Built-in"));
            item->setToolTip(
                3,
                tr("Universal Void Linux + KDE default rule: locked (cannot be deleted), "
                   "but you can uncheck it to disable it."));
            item->setForeground(3, QBrush(m_colors.critical));
        } else {
            item->setText(3, tr("Manual"));
            item->setToolTip(
                3,
                tr("Manual rule saved in your local database: can be toggled or permanently removed."));
            item->setForeground(3, QBrush(m_colors.positive));
        }

        QString matchText;
        if (lastHits > 0 && e.matchCount > lastHits) {
            matchText = tr("%1 (%2 total)").arg(lastHits).arg(e.matchCount);
        } else if (lastHits > 0) {
            matchText = tr("%1 (last run)").arg(lastHits);
        } else if (e.matchCount > 0) {
            matchText = tr("%1 total").arg(e.matchCount);
        } else {
            matchText = QStringLiteral("0");
        }
        item->setText(4, matchText);
        item->setData(4, kExclMatchesSortRole, lastHits * 100000 + e.matchCount);
        if (lastHits > 0) {
            item->setForeground(4, QBrush(m_colors.info));
            QFont bf = item->font(4);
            bf.setBold(true);
            item->setFont(4, bf);
        } else {
            item->setForeground(4, QBrush(m_colors.muted));
        }

        if (!e.enabled) {
            for (int col = 0; col < 5; ++col) {
                item->setForeground(col, QBrush(m_colors.muted));
            }
        }

        // Collapsible full content underneath EVERY exclusion (manual and built-in alike)
        // mirroring Results' collapsible detail dynamic so users can inspect everything excluded.
        QStringList capturedItems = e.excludedItems;
        if (capturedItems.isEmpty() && !e.sampleLine.trimmed().isEmpty()) {
            capturedItems.append(e.sampleLine.trimmed());
        }

        int childIdx = 0;
        auto addChildLine = [&](const QString &displayText, const QString &rawLine, const QColor &fg) {
            auto *child = new ExclusionTreeItem(item);
            child->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            child->setFirstColumnSpanned(true);
            child->setSizeHint(0, QSize(0, 24));
            child->setText(0, displayText);
            child->setToolTip(0, rawLine);
            child->setFont(0, mono);
            child->setForeground(0, QBrush(e.enabled ? fg : m_colors.muted));
            child->setData(0, kExclChildOrderRole, childIdx++);
            child->setData(0, kExclChildRawLineRole, rawLine);
        };

        if (!capturedItems.isEmpty()) {
            for (const QString &rawLine : capturedItems) {
                const QString line = MaintenanceDatabase::cleanDisplayLine(rawLine);
                if (!line.isEmpty()) {
                    addChildLine(QStringLiteral("• ") + line, line, m_colors.normal);
                }
            }
        } else {
            const QStringList branches = (e.matchType == ExclusionMatchType::Regex)
                ? MaintenanceDatabase::splitRegexBranches(e.pattern)
                : QStringList{};
            if (branches.size() > 1) {
                for (const QString &b : branches) {
                    addChildLine(QStringLiteral("• ") + b, b, m_colors.info);
                }
            } else {
                addChildLine(tr("• Pattern: %1").arg(e.pattern), e.pattern, m_colors.info);
            }
            if (!rsn.isEmpty()) {
                addChildLine(tr("• Reason: %1").arg(rsn), rsn, m_colors.muted);
            }
        }

        item->setData(0, kExclIdRole, e.id);
        item->setExpanded(expandedIds.contains(e.id));
        if (!preserveId.isEmpty() && e.id == preserveId) {
            toSelect = item;
        }
        ++shown;
    }

    m_exclTree->setSortingEnabled(true);
    m_updatingExclTree = false;

    if (toSelect) {
        m_exclTree->setCurrentItem(toSelect);
    }

    updateExclusionsTabTitle();
    if (m_exclSummaryLabel) {
        m_exclSummaryLabel->setText(
            tr("Showing %1 of %2 · %3 enabled · %4 manual · %5 built-in")
                .arg(shown)
                .arg(m_db.exclusions().size())
                .arg(m_db.enabledCount())
                .arg(m_db.manualCount())
                .arg(m_db.builtInCount()));
    }
    updateExclusionsDetails();
    updateExclusionsButtons();
}

void MaintenancePanel::updateExclusionsTabTitle()
{
    if (!m_subTabs) {
        return;
    }
    const int total = m_db.exclusions().size();
    m_subTabs->setTabText(kSubTabExclusions,
                          total > 0 ? tr("Exclusions (%1)").arg(total) : tr("Exclusions"));
}

const MaintenanceExclusion *MaintenancePanel::selectedExclusion() const
{
    QTreeWidgetItem *cur = m_exclTree ? m_exclTree->currentItem() : nullptr;
    if (!cur) {
        return nullptr;
    }
    QTreeWidgetItem *top = cur->parent() ? cur->parent() : cur;
    return m_db.findById(top->data(0, kExclIdRole).toString());
}

void MaintenancePanel::onExclFilterChanged()
{
    if (m_dbLoaded) {
        const MaintenanceExclusion *sel = selectedExclusion();
        populateExclusionsTree(sel ? sel->id : QString());
    }
}

void MaintenancePanel::onExclSelectionChanged()
{
    updateExclusionsDetails();
    updateExclusionsButtons();
}

void MaintenancePanel::onExclItemChanged(QTreeWidgetItem *item, int column)
{
    if (m_updatingExclTree || !item || item->parent() != nullptr || column != 0) {
        return;
    }
    const QString id = item->data(0, kExclIdRole).toString();
    if (m_running) {
        if (const MaintenanceExclusion *e = m_db.findById(id)) {
            m_updatingExclTree = true;
            item->setCheckState(0, e->enabled ? Qt::Checked : Qt::Unchecked);
            m_updatingExclTree = false;
        }
        return;
    }
    const bool enabled = (item->checkState(0) == Qt::Checked);
    if (m_db.setExclusionEnabled(id, enabled)) {
        if (const MaintenanceExclusion *e = m_db.findById(id)) {
            appendMaintLog(MaintenanceLogLevel::Info,
                           enabled ? tr("Enabled exclusion: %1").arg(e->displayLabel(isSpanish()))
                                   : tr("Disabled exclusion: %1").arg(e->displayLabel(isSpanish())));
        }
        // Defer tree rebuild until after QTreeModel::setData() finishes unwinding so
        // clearing the QTreeWidget never destroys the active QTreeWidgetItem mid-signal.
        QMetaObject::invokeMethod(
            this,
            [this, id]() {
                rebuildResultsFromBaseline();
                populateExclusionsTree(id);
            },
            Qt::QueuedConnection);
    }
}

void MaintenancePanel::onExclContextMenu(const QPoint &pos)
{
    QTreeWidgetItem *item = m_exclTree ? m_exclTree->itemAt(pos) : nullptr;
    if (!item) {
        return;
    }
    m_exclTree->setCurrentItem(item);
    const MaintenanceExclusion *e = selectedExclusion();
    if (!e) {
        return;
    }

    const bool isChild = (item->parent() != nullptr);
    const QString childRaw = isChild ? item->data(0, kExclChildRawLineRole).toString() : QString();

    QMenu menu(this);
    if (isChild && !childRaw.isEmpty()) {
        QAction *actCopyLine = menu.addAction(QIcon::fromTheme(QStringLiteral("edit-copy")), tr("Copy Excluded Line"));
        connect(actCopyLine, &QAction::triggered, this, [this, childRaw]() {
            if (QClipboard *cb = QGuiApplication::clipboard()) {
                cb->setText(childRaw);
            }
            emit statusBannerRequested(KMessageWidget::Information, tr("Copied excluded line to clipboard."), true);
        });
    }

    QAction *actToggle = menu.addAction(e->enabled ? tr("Disable Exclusion") : tr("Enable Exclusion"));
    actToggle->setEnabled(!m_running);
    connect(actToggle, &QAction::triggered, this, [this, id = e->id, target = !e->enabled]() {
        if (m_running) {
            return;
        }
        m_db.setExclusionEnabled(id, target);
        rebuildResultsFromBaseline();
        populateExclusionsTree(id);
    });

    QAction *actCopy = menu.addAction(QIcon::fromTheme(QStringLiteral("edit-copy")), tr("Copy Pattern"));
    connect(actCopy, &QAction::triggered, this, [this, pat = e->pattern]() {
        if (QClipboard *cb = QGuiApplication::clipboard()) {
            cb->setText(pat);
        }
        emit statusBannerRequested(KMessageWidget::Information, tr("Copied exclusion pattern to clipboard."), true);
    });

    menu.addSeparator();

    QAction *actExpandAll = menu.addAction(QIcon::fromTheme(QStringLiteral("view-list-tree")), tr("Expand All"));
    connect(actExpandAll, &QAction::triggered, m_exclTree, &QTreeWidget::expandAll);

    QAction *actCollapseAll = menu.addAction(QIcon::fromTheme(QStringLiteral("view-list-details")), tr("Collapse All"));
    connect(actCollapseAll, &QAction::triggered, m_exclTree, &QTreeWidget::collapseAll);

    if (!e->builtIn) {
        menu.addSeparator();
        QAction *actRemove = menu.addAction(QIcon::fromTheme(QStringLiteral("edit-delete")), tr("Remove"));
        actRemove->setEnabled(!m_running);
        connect(actRemove, &QAction::triggered, this, &MaintenancePanel::onRemoveExclusionClicked);
    }

    menu.exec(m_exclTree->viewport()->mapToGlobal(pos));
}

void MaintenancePanel::updateExclusionsDetails()
{
    if (!m_exclDetailsCard) {
        return;
    }
    const MaintenanceExclusion *e = selectedExclusion();
    if (!e) {
        m_exclDetailsCard->hide();
        return;
    }

    const bool spanish = isSpanish();
    m_exclDetailsCard->show();
    if (m_exclDetailsSummary) {
        const int itemCount = !e->excludedItems.isEmpty()
            ? e->excludedItems.size()
            : (e->sampleLine.trimmed().isEmpty() ? 0 : 1);
        const QString previewText = (!e->builtIn && itemCount > 0)
            ? MaintenanceDatabase::cleanDisplayLine(
                  !e->excludedItems.isEmpty() ? e->excludedItems.first() : e->sampleLine)
            : e->pattern;
        m_exclDetailsSummary->setText(
            itemCount > 0 ? tr("%1 excluded item(s) · %2").arg(itemCount).arg(previewText.left(76))
                          : previewText.left(96));
    }
    if (m_exclDetailsReason) {
        const QString rsn = e->displayReason(spanish);
        m_exclDetailsReason->setText(rsn.isEmpty() ? e->displayLabel(spanish) : rsn);
    }
    if (m_exclPillMatch) {
        m_exclPillMatch->setText(tr("Match: %1").arg(matchTypeLabel(e->matchType)));
        m_exclPillMatch->show();
    }
    if (m_exclPillScope) {
        m_exclPillScope->setText(tr("Scope: %1").arg(scopeLabel(e->scope)));
        m_exclPillScope->show();
    }
    if (m_exclPillSource) {
        m_exclPillSource->setText(
            e->builtIn ? tr("Built-in · Locked (uncheck to disable)")
                       : tr("Manual · Removable"));
        NexoidUi::styleSummaryPill(m_exclPillSource, e->builtIn ? m_colors.critical : m_colors.positive);
        m_exclPillSource->show();
    }
    if (m_exclPillHost) {
        if (!e->hostOrigin.isEmpty()) {
            m_exclPillHost->setText(tr("Host: %1").arg(e->hostOrigin));
            m_exclPillHost->show();
        } else {
            m_exclPillHost->hide();
        }
    }
    if (m_exclPillStats) {
        QString stats = tr("Matches: %1").arg(e->matchCount);
        if (!e->lastMatchedAtIso.isEmpty()) {
            stats += tr(" · Last: %1").arg(formatIsoShort(e->lastMatchedAtIso));
        }
        m_exclPillStats->setText(stats);
        m_exclPillStats->show();
    }
    if (m_exclContentHeader && m_exclContentView) {
        QStringList items;
        const QStringList rawList = !e->excludedItems.isEmpty()
            ? e->excludedItems
            : (e->sampleLine.trimmed().isEmpty() ? QStringList{} : QStringList{e->sampleLine});
        for (const QString &rawLine : rawList) {
            const QString clean = MaintenanceDatabase::cleanDisplayLine(rawLine);
            if (!clean.isEmpty() && !items.contains(clean)) {
                items.append(clean);
            }
        }
        QStringList renderedLines;
        if (!items.isEmpty()) {
            m_exclContentHeader->setText(tr("Excluded content (%1):").arg(items.size()));
            renderedLines.reserve(items.size());
            for (const QString &line : items) {
                renderedLines.append(QStringLiteral("• ") + line);
            }
            m_exclContentView->setPlainText(renderedLines.join(QLatin1Char('\n')));
        } else {
            const QStringList branches = (e->matchType == ExclusionMatchType::Regex)
                ? MaintenanceDatabase::splitRegexBranches(e->pattern)
                : QStringList{};
            if (branches.size() > 1) {
                m_exclContentHeader->setText(tr("Matched pattern rules (%1):").arg(branches.size()));
                renderedLines.reserve(branches.size());
                for (const QString &b : branches) {
                    renderedLines.append(QStringLiteral("• ") + b);
                }
                m_exclContentView->setPlainText(renderedLines.join(QLatin1Char('\n')));
            } else {
                m_exclContentHeader->setText(tr("Full pattern:"));
                m_exclContentView->setPlainText(e->pattern);
                renderedLines.append(e->pattern);
            }
        }
        const QFontMetrics fm(m_exclContentView->font());
        int maxLinePx = 0;
        for (const QString &rl : renderedLines) {
            maxLinePx = qMax(maxLinePx, fm.horizontalAdvance(rl));
        }
        const int availW = qMax(320, (m_exclTree ? m_exclTree->width() : 640) - 52);
        const bool needsHScroll = maxLinePx > availW;
        const int hScrollH = needsHScroll ? 9 : 0;
        // Exact vertical height: lines + 8 px docMargin (4 top/bottom) + 4 px padding + 2 px border + optional hscroll
        const int exactH = static_cast<int>(renderedLines.size()) * fm.lineSpacing() + 14 + hScrollH;
        m_exclContentView->setFixedHeight(qBound(28, exactH, 118));
        m_exclContentHeader->show();
        m_exclContentView->show();
    }
    if (m_exclDbPathLabel) {
        m_exclDbPathLabel->setText(tr("Local database: %1").arg(MaintenanceDatabase::defaultStoragePath()));
    }
}

void MaintenancePanel::updateExclusionsButtons()
{
    const MaintenanceExclusion *e = selectedExclusion();
    const bool removableManual = e && !e->builtIn && !m_running;
    if (m_exclRemoveBtn) {
        m_exclRemoveBtn->setEnabled(removableManual);
        m_exclRemoveBtn->setToolTip(
            (e && e->builtIn)
                ? tr("Built-in rules cannot be deleted — uncheck the rule to disable it instead.")
                : tr("Permanently remove the selected manual exclusion from the local database"));
    }
    if (m_exclBackupBtn) m_exclBackupBtn->setEnabled(!m_running);
    if (m_exclRestoreBtn) m_exclRestoreBtn->setEnabled(!m_running);
    if (m_exclResetBtn) m_exclResetBtn->setEnabled(!m_running);
}

void MaintenancePanel::onBackupExclusionsClicked()
{
    const QString host = MaintenanceDatabase::currentHostName();
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    const QString defaultPath = QDir::homePath()
        + QStringLiteral("/nexoid-exclusions-%1-%2.json").arg(host, stamp);

    const QString path = QFileDialog::getSaveFileName(
        window() ? window() : this,
        tr("Backup Exclusions Database"),
        defaultPath,
        tr("JSON files (*.json);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }

    QString err;
    if (!m_db.exportBackup(path, &err)) {
        emit statusBannerRequested(
            KMessageWidget::Error,
            tr("Could not export exclusions backup: %1").arg(err),
            true);
        return;
    }

    appendMaintLog(
        MaintenanceLogLevel::Success,
        tr("Saved exclusions backup to %1 (%2 manual · %3 built-in).")
            .arg(path)
            .arg(m_db.manualCount())
            .arg(m_db.builtInCount()));
    emit statusBannerRequested(
        KMessageWidget::Positive,
        tr("Exclusions backup saved to %1 (%2 manual rule(s)).").arg(path).arg(m_db.manualCount()),
        true);
}

void MaintenancePanel::onRestoreExclusionsClicked()
{
    const QString path = QFileDialog::getOpenFileName(
        window() ? window() : this,
        tr("Restore Exclusions Backup"),
        QDir::homePath(),
        tr("JSON files (*.json);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }

    const MaintenanceBackupInfo info = MaintenanceDatabase::inspectBackup(path);
    if (!info.valid) {
        emit statusBannerRequested(
            KMessageWidget::Warning,
            tr("Invalid exclusions backup: %1").arg(info.error),
            true);
        return;
    }

    bool replaceExisting = true;
    if (!confirmRestoreBackupDialog(path, info, &replaceExisting)) {
        return;
    }

    int importedManual = 0;
    int skippedDup = 0;
    QString err;
    if (!m_db.importBackup(path,
                           replaceExisting,
                           MaintenanceDatabase::defaultStoragePath(),
                           &importedManual,
                           &skippedDup,
                           &err)) {
        emit statusBannerRequested(
            KMessageWidget::Error,
            tr("Could not restore exclusions backup: %1").arg(err),
            true);
        return;
    }

    const QString fileName = QFileInfo(path).fileName();
    appendMaintLog(
        MaintenanceLogLevel::Success,
        replaceExisting
            ? tr("Restored exclusions backup '%1' (%2 manual rule(s)).").arg(fileName).arg(importedManual)
            : tr("Merged exclusions backup '%1' (+%2 manual rule(s), %3 duplicate(s) skipped).")
                  .arg(fileName)
                  .arg(importedManual)
                  .arg(skippedDup));
    rebuildResultsFromBaseline();
    populateExclusionsTree();
    updateSummaryPills();
    updateResultsButtons();
    emit statusBannerRequested(
        KMessageWidget::Positive,
        replaceExisting
            ? tr("Exclusions database restored from '%1' (%2 manual rule(s)).").arg(fileName).arg(importedManual)
            : tr("Merged %1 manual exclusion(s) from '%2' (%3 duplicate(s) skipped).")
                  .arg(importedManual)
                  .arg(fileName)
                  .arg(skippedDup),
        true);
}

void MaintenancePanel::onRemoveExclusionClicked()
{
    const MaintenanceExclusion *sel = selectedExclusion();
    if (!sel || sel->builtIn) {
        return;
    }
    const MaintenanceExclusion snapshot = *sel;
    const QString lbl = snapshot.displayLabel(isSpanish());
    if (!confirmRemoveExclusionDialog(snapshot)) {
        return;
    }
    if (m_db.removeManualExclusion(snapshot.id)) {
        m_lastRunHits.remove(snapshot.id);
        appendMaintLog(MaintenanceLogLevel::Info, tr("Removed manual exclusion: %1").arg(lbl));
        rebuildResultsFromBaseline();
        populateExclusionsTree();
        emit statusBannerRequested(
            KMessageWidget::Positive,
            m_baselineResultRows.isEmpty()
                ? tr("Exclusion removed from local database.")
                : tr("Exclusion removed — matching findings restored in Results."),
            true);
    }
}

void MaintenancePanel::onResetDefaultsClicked()
{
    bool clearManual = false;
    if (!confirmResetDefaultsDialog(&clearManual)) {
        return;
    }
    m_db.resetBuiltInDefaults(clearManual);
    appendMaintLog(MaintenanceLogLevel::Info,
                   clearManual ? tr("Reset built-in exclusions and cleared all manual exclusions.")
                               : tr("Restored built-in Void Linux + KDE exclusions to default state."));
    rebuildResultsFromBaseline();
    populateExclusionsTree();
    emit statusBannerRequested(
        KMessageWidget::Positive,
        clearManual ? tr("Built-in exclusions restored and manual exclusions cleared.")
                    : tr("Built-in exclusions restored to defaults (manual exclusions kept)."),
        true);
}

// ---------------------------------------------------------------------------
// Fixed-Chrome Breeze Modal Dialogs (Kernel Selector, Exclusions, Confirmations)
// ---------------------------------------------------------------------------

QVector<InstalledKernelInfo> MaintenancePanel::selectKernelsForInitramfsDialog(
    const QVector<InstalledKernelInfo> &availableKernels)
{
    if (availableKernels.isEmpty()) {
        return {};
    }

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString baseBg = palette().color(QPalette::Base).name();
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);

    QDialog dialog(window() ? window() : this);
    NexoidUi::configureFixedDialogChrome(dialog);
    dialog.setWindowTitle(tr("Regenerate Initramfs — Select Linux Kernel"));
    dialog.setWindowIcon(window() ? window()->windowIcon() : QApplication::windowIcon());
    UiSound::play(UiSound::Cue::Question);

    int dialogW = 640;
    if (QScreen *scr = screen()) {
        dialogW = qMin(dialogW, qMax(500, static_cast<int>(scr->availableGeometry().width() * 0.86)));
    }
    dialog.setFixedWidth(dialogW);

    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(14, 12, 14, 12);
    outer->setSpacing(10);

    addMaintDialogHeader(
        &dialog,
        outer,
        QStringLiteral("applications-system"),
        tr("Select Linux kernel(s) for initramfs regeneration"),
        m_colors.info,
        tr("Detected %1 installed kernel(s) on this system. Choose which initramfs images to rebuild.")
            .arg(availableKernels.size()),
        mutedCol,
        dialogW);

    // Scrollable kernel list card
    auto *listFrame = new QFrame(&dialog);
    listFrame->setObjectName(QStringLiteral("kernelSelectFrame"));
    listFrame->setStyleSheet(
        QStringLiteral("QFrame#kernelSelectFrame {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(baseBg, borderCol));
    auto *listFrameLayout = new QVBoxLayout(listFrame);
    listFrameLayout->setContentsMargins(8, 8, 8, 8);
    listFrameLayout->setSpacing(0);

    auto *scrollArea = new QScrollArea(listFrame);
    scrollArea->setObjectName(QStringLiteral("kernelSelectScroll"));
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setWidgetResizable(true);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea->setStyleSheet(
        QStringLiteral("QScrollArea#kernelSelectScroll { background: transparent; border: none; }"
                       "QScrollArea#kernelSelectScroll > QWidget > QWidget { background: transparent; }")
        + NexoidUi::buildBreezeScrollbarCss(QString(), accent, false, 22, 3));

    auto *listContainer = new QWidget(scrollArea);
    auto *listLayout = new QVBoxLayout(listContainer);
    listLayout->setContentsMargins(4, 4, 4, 4);
    listLayout->setSpacing(8);

    QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    monoFont.setPointSize(9);
    QFont badgeFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    badgeFont.setPointSize(8);
    badgeFont.setBold(true);

    QVector<QCheckBox *> kernelChecks;
    kernelChecks.reserve(availableKernels.size());

    for (const InstalledKernelInfo &k : availableKernels) {
        auto *rowCard = new QFrame(listContainer);
        rowCard->setObjectName(QStringLiteral("kernelRowCard"));
        rowCard->setStyleSheet(
            QStringLiteral("QFrame#kernelRowCard {"
                           " background-color: %1;"
                           " border: 1px solid %2;"
                           " border-radius: 6px; }")
                .arg(cardBg, borderCol));
        auto *rowLayout = new QVBoxLayout(rowCard);
        rowLayout->setContentsMargins(12, 8, 12, 8);
        rowLayout->setSpacing(4);

        auto *topLine = new QHBoxLayout();
        topLine->setContentsMargins(0, 0, 0, 0);
        topLine->setSpacing(8);

        auto *cb = new QCheckBox(QStringLiteral("Linux %1").arg(k.kver), rowCard);
        QFont cbf = cb->font();
        cbf.setBold(true);
        cb->setFont(cbf);
        cb->setStyleSheet(QStringLiteral("QCheckBox { background: transparent; }"));
        const bool runnable = !k.program.isEmpty();
        cb->setEnabled(runnable);
        cb->setChecked(runnable && (k.isRunning || availableKernels.size() == 1));
        kernelChecks.append(cb);
        topLine->addWidget(cb, 0, Qt::AlignVCenter);

        if (k.isRunning) {
            auto *runPill = new QLabel(tr("Running"), rowCard);
            runPill->setFont(badgeFont);
            NexoidUi::styleSummaryPill(runPill, m_colors.positive);
            topLine->addWidget(runPill, 0, Qt::AlignVCenter);
        }

        auto *pkgPill = new QLabel(
            k.xbpsPackage.isEmpty() ? tr("dracut / unmanaged") : tr("XBPS: %1").arg(k.xbpsPackage),
            rowCard);
        pkgPill->setFont(badgeFont);
        NexoidUi::styleSummaryPill(pkgPill, k.xbpsPackage.isEmpty() ? m_colors.muted : m_colors.info);
        topLine->addWidget(pkgPill, 0, Qt::AlignVCenter);
        topLine->addStretch(1);
        rowLayout->addLayout(topLine);

        cb->ensurePolished();
        QStyleOptionButton cbOpt;
        cbOpt.initFrom(cb);
        const int cbIndent = qBound(
            20,
            cb->style()->subElementRect(QStyle::SE_CheckBoxContents, &cbOpt, cb).left(),
            36);

        auto *cmdLbl = new QLabel(
            runnable ? (QStringLiteral("sudo ") + k.commandDisplay)
                     : tr("Unavailable (neither xbps-reconfigure nor dracut found)"),
            rowCard);
        cmdLbl->setFont(monoFont);
        cmdLbl->setWordWrap(true);
        cmdLbl->setContentsMargins(cbIndent, 0, 0, 0);
        cmdLbl->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }")
                                  .arg(runnable ? mutedCol : m_colors.critical.name()));
        rowLayout->addWidget(cmdLbl);

        listLayout->addWidget(rowCard);
    }

    scrollArea->setWidget(listContainer);
    const int desiredListH = qBound(96, static_cast<int>(availableKernels.size()) * 76 + 16, 300);
    scrollArea->setFixedHeight(desiredListH);
    listFrameLayout->addWidget(scrollArea);
    outer->addWidget(listFrame);

    // Optional quick selection row when > 1 kernel installed
    if (availableKernels.size() > 1) {
        auto *quickRow = new QHBoxLayout();
        quickRow->setContentsMargins(0, 0, 0, 0);
        quickRow->setSpacing(8);

        auto *selAllBtn = new QPushButton(tr("Select All"), &dialog);
        auto *selRunBtn = new QPushButton(tr("Running Only"), &dialog);
        connect(selAllBtn, &QPushButton::clicked, &dialog, [&kernelChecks]() {
            for (QCheckBox *cb : kernelChecks) {
                if (cb->isEnabled()) cb->setChecked(true);
            }
        });
        connect(selRunBtn, &QPushButton::clicked, &dialog, [&kernelChecks, &availableKernels]() {
            for (int i = 0; i < kernelChecks.size(); ++i) {
                if (kernelChecks[i]->isEnabled()) {
                    kernelChecks[i]->setChecked(availableKernels[i].isRunning);
                }
            }
        });
        quickRow->addWidget(selAllBtn);
        quickRow->addWidget(selRunBtn);
        quickRow->addStretch(1);
        outer->addLayout(quickRow);
    }

    // Footer buttons
    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 4, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Skip"), &dialog);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    auto *okBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-ok-apply")),
                                  tr("Regenerate Selected"),
                                  &dialog);
    okBtn->setIconSize(QSize(16, 16));
    okBtn->setMinimumHeight(30);
    okBtn->setDefault(true);
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(okBtn);
    outer->addLayout(btnRow);

    auto syncOkEnabled = [&]() {
        int count = 0;
        for (QCheckBox *cb : kernelChecks) {
            if (cb->isEnabled() && cb->isChecked()) {
                ++count;
            }
        }
        okBtn->setEnabled(count > 0);
        okBtn->setText(count > 1 ? tr("Regenerate Selected (%1)").arg(count) : tr("Regenerate Selected"));
    };
    for (QCheckBox *cb : kernelChecks) {
        connect(cb, &QCheckBox::toggled, &dialog, syncOkEnabled);
    }
    syncOkEnabled();

    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(okBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    dialog.ensurePolished();
    outer->activate();
    dialog.setFixedSize(dialogW, qMax(260, outer->totalSizeHint().height() + 10));

    if (dialog.exec() != QDialog::Accepted) {
        return {};
    }

    QVector<InstalledKernelInfo> chosen;
    for (int i = 0; i < kernelChecks.size(); ++i) {
        if (kernelChecks[i]->isEnabled() && kernelChecks[i]->isChecked()) {
            chosen.append(availableKernels[i]);
        }
    }
    return chosen;
}

bool MaintenancePanel::openExclusionDialog(const MaintenanceExclusion *initial,
                                           const QStringList &sampleDisplayItems,
                                           const QVector<MaintenanceLevel> &sampleLevels,
                                           MaintenanceExclusion *resultOut)
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString baseBg = palette().color(QPalette::Base).name();
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QString fgCol = palette().color(QPalette::WindowText).name();
    const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);
    const bool isMerged = sampleDisplayItems.size() > 1;

    int critCount = 0;
    int warnCount = 0;
    for (MaintenanceLevel lvl : sampleLevels) {
        if (lvl == MaintenanceLevel::Crit) ++critCount;
        else if (lvl == MaintenanceLevel::Warn) ++warnCount;
    }

    QDialog dialog(window() ? window() : this);
    NexoidUi::configureFixedDialogChrome(dialog);
    dialog.setWindowTitle(
        isMerged ? tr("Exclude Maintenance Group") : tr("Exclude Maintenance Finding"));
    dialog.setWindowIcon(window() ? window()->windowIcon() : QApplication::windowIcon());

    int dialogW = isMerged ? 640 : 580;
    if (QScreen *scr = screen()) {
        dialogW = qMin(dialogW, qMax(460, static_cast<int>(scr->availableGeometry().width() * 0.86)));
    }
    dialog.setFixedWidth(dialogW);

    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(14, 12, 14, 12);
    outer->setSpacing(10);

    addMaintDialogHeader(
        &dialog,
        outer,
        QStringLiteral("dialog-information"),
        isMerged ? tr("Exclude %1 findings as one rule?").arg(sampleDisplayItems.size())
                 : tr("Exclude this finding?"),
        m_colors.info,
        isMerged
            ? tr("All selected findings will be merged into one local rule and hidden on future runs. You can toggle or remove it anytime in Exclusions.")
            : tr("This item will be ignored on future maintenance runs. You can toggle or remove it anytime in Exclusions."),
        mutedCol,
        dialogW);

    // Recessed preview card with clear CRITICAL / WARNING badges and color-coded lines
    if (!sampleDisplayItems.isEmpty()) {
        auto *sampleCard = new QFrame(&dialog);
        sampleCard->setObjectName(QStringLiteral("exclSampleCard"));
        sampleCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        sampleCard->setStyleSheet(
            QStringLiteral("QFrame#exclSampleCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
                .arg(baseBg, borderCol));
        auto *scLayout = new QVBoxLayout(sampleCard);
        scLayout->setContentsMargins(12, 9, 12, 9);
        scLayout->setSpacing(7);

        QFont badgeFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        badgeFont.setPointSize(8);
        badgeFont.setBold(true);

        auto makeSevPill = [&](const QString &text, const QColor &col) {
            auto *lbl = new QLabel(text, sampleCard);
            lbl->setFont(badgeFont);
            lbl->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
            NexoidUi::styleSummaryPill(lbl, col);
            return lbl;
        };

        auto *topRow = new QHBoxLayout();
        topRow->setContentsMargins(0, 0, 0, 0);
        topRow->setSpacing(6);

        auto *scHdr = new QLabel(
            isMerged ? tr("Included findings (%1):").arg(sampleDisplayItems.size())
                     : tr("Selected finding:"),
            sampleCard);
        QFont bf = scHdr->font();
        bf.setBold(true);
        scHdr->setFont(bf);
        scHdr->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));
        topRow->addWidget(scHdr, 0, Qt::AlignVCenter);

        if (critCount > 0) {
            topRow->addWidget(
                makeSevPill(isMerged ? tr("%1 CRITICAL").arg(critCount) : tr("CRITICAL"), m_colors.critical),
                0,
                Qt::AlignVCenter);
        }
        if (warnCount > 0) {
            topRow->addWidget(
                makeSevPill(isMerged ? tr("%1 WARNING").arg(warnCount) : tr("WARNING"), m_colors.brandAccent),
                0,
                Qt::AlignVCenter);
        }
        if (initial) {
            const QColor scopeCol = (initial->scope == ExclusionScope::Xbps || initial->scope == ExclusionScope::Any)
                ? m_colors.brandAccent
                : m_colors.info;
            topRow->addWidget(makeSevPill(scopeLabel(initial->scope), scopeCol), 0, Qt::AlignVCenter);
        }
        topRow->addStretch(1);
        scLayout->addLayout(topRow);

        QFont mf = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        mf.setPointSize(9);

        if (!isMerged) {
            const MaintenanceLevel lvl = sampleLevels.isEmpty() ? MaintenanceLevel::Info : sampleLevels.first();
            const QString tag = levelTag(lvl);
            const QColor tagCol = levelColor(lvl);
            auto *scVal = new QLabel(sampleCard);
            scVal->setFont(mf);
            scVal->setTextFormat(Qt::RichText);
            scVal->setText(QStringLiteral("<span style=\"color:%1;font-weight:600;\">%2</span> %3")
                               .arg(tagCol.name(),
                                    tag.toHtmlEscaped(),
                                    sampleDisplayItems.first().trimmed().toHtmlEscaped()));
            scVal->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            scVal->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
            scVal->setTextInteractionFlags(Qt::TextSelectableByMouse);
            NexoidUi::fixWrappedLabelHeight(scVal, dialogW - 54);
            scLayout->addWidget(scVal, 0, Qt::AlignLeft);
        } else {
            auto *listView = new QTextEdit(sampleCard);
            listView->setObjectName(QStringLiteral("exclMergedItemsPreview"));
            listView->setReadOnly(true);
            listView->setLineWrapMode(QTextEdit::NoWrap);
            listView->setFont(mf);
            listView->document()->setDocumentMargin(4);
            listView->setStyleSheet(buildPaddedLogViewStyle(
                QStringLiteral("QTextEdit#exclMergedItemsPreview"), baseBg, borderCol, accent, fgCol));

            const QFontMetrics lfm(mf);
            int maxLinePx = 0;
            QTextCursor cursor = listView->textCursor();
            for (int i = 0; i < sampleDisplayItems.size(); ++i) {
                if (i > 0) {
                    cursor.insertBlock();
                }
                const MaintenanceLevel lvl = (i < sampleLevels.size()) ? sampleLevels[i] : MaintenanceLevel::Info;
                const QString tagPrefix = levelTag(lvl) + QLatin1Char(' ');
                QTextCharFormat tagFmt;
                tagFmt.setForeground(levelColor(lvl));
                tagFmt.setFontWeight(QFont::DemiBold);
                cursor.insertText(tagPrefix, tagFmt);

                QTextCharFormat textFmt;
                textFmt.setForeground(m_colors.normal);
                cursor.insertText(sampleDisplayItems[i], textFmt);

                maxLinePx = qMax(maxLinePx, lfm.horizontalAdvance(tagPrefix + sampleDisplayItems[i]));
            }
            listView->moveCursor(QTextCursor::Start);

            const int availListW = qMax(260, dialogW - 76);
            const int hScrollH = (maxLinePx > availListW) ? 9 : 0;
            const int desiredH = qBound(36, static_cast<int>(sampleDisplayItems.size()) * lfm.lineSpacing() + 14 + hScrollH, 176);
            listView->setFixedHeight(desiredH);
            scLayout->addWidget(listView);
        }
        outer->addWidget(sampleCard);
    }

    // Minimal single-field Name card (no unnecessary Note / technical clutter)
    auto *formCard = new QFrame(&dialog);
    formCard->setObjectName(QStringLiteral("exclFormCard"));
    formCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    formCard->setStyleSheet(
        QStringLiteral("QFrame#exclFormCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
            .arg(cardBg, borderCol));
    auto *form = new QFormLayout(formCard);
    form->setContentsMargins(12, 10, 12, 10);
    form->setSpacing(8);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    auto *labelEdit = new QLineEdit(formCard);
    labelEdit->setPlaceholderText(tr("Short name for this exclusion"));
    if (initial) {
        labelEdit->setText(initial->label);
    }

    form->addRow(tr("Name:"), labelEdit);
    outer->addWidget(formCard);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dialog);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    auto *saveBtn = new QPushButton(
        QIcon::fromTheme(QStringLiteral("dialog-ok-apply")),
        isMerged ? tr("Exclude All (%1)").arg(sampleDisplayItems.size()) : tr("Exclude"),
        &dialog);
    saveBtn->setIconSize(QSize(16, 16));
    saveBtn->setMinimumHeight(30);
    saveBtn->setDefault(true);
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(saveBtn);
    outer->addLayout(btnRow);

    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(saveBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    dialog.ensurePolished();
    outer->activate();
    dialog.setFixedSize(dialogW, qMax(190, outer->totalSizeHint().height() + 4));

    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }

    if (resultOut) {
        MaintenanceExclusion out = initial ? *initial : MaintenanceExclusion();
        const QString customLabel = labelEdit->text().trimmed();
        if (!customLabel.isEmpty()) {
            out.label = customLabel;
        }
        out.reason.clear();
        out.enabled = true;
        if (!sampleDisplayItems.isEmpty()) {
            out.excludedItems = sampleDisplayItems;
            out.sampleLine = sampleDisplayItems.first().trimmed();
        }
        *resultOut = out;
    }
    return true;
}

bool MaintenancePanel::confirmPromptDialog(const QString &question, bool defaultYes)
{
    QDialog dialog(window() ? window() : this);
    NexoidUi::configureFixedDialogChrome(dialog);
    dialog.setWindowTitle(tr("Confirm Maintenance Action"));
    dialog.setWindowIcon(window() ? window()->windowIcon() : QApplication::windowIcon());
    UiSound::play(UiSound::Cue::Question);

    const int dialogW = 520;
    dialog.setFixedWidth(dialogW);

    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(14, 12, 14, 12);
    outer->setSpacing(12);

    auto *row = new QHBoxLayout();
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(10);
    auto *iconLbl = new QLabel(&dialog);
    iconLbl->setFixedSize(40, 40);
    iconLbl->setAlignment(Qt::AlignCenter);
    iconLbl->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
    iconLbl->setPixmap(QIcon::fromTheme(QStringLiteral("dialog-question")).pixmap(QSize(40, 40), devicePixelRatioF()));
    row->addWidget(iconLbl, 0, Qt::AlignLeft | Qt::AlignVCenter);

    auto *msgLbl = new QLabel(question, &dialog);
    msgLbl->setTextFormat(Qt::PlainText);
    msgLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    msgLbl->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
    NexoidUi::fixWrappedLabelHeight(msgLbl, dialogW - 78);
    row->addWidget(msgLbl, 0, Qt::AlignLeft | Qt::AlignVCenter);
    row->addStretch(1);
    outer->addLayout(row);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 0, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);
    auto *noBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("No"), &dialog);
    noBtn->setIconSize(QSize(16, 16));
    noBtn->setMinimumHeight(30);
    auto *yesBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-ok-apply")), tr("Yes"), &dialog);
    yesBtn->setIconSize(QSize(16, 16));
    yesBtn->setMinimumHeight(30);
    if (defaultYes) {
        yesBtn->setDefault(true);
    } else {
        noBtn->setDefault(true);
    }
    btnRow->addWidget(noBtn);
    btnRow->addWidget(yesBtn);
    outer->addLayout(btnRow);

    connect(noBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(yesBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    dialog.ensurePolished();
    outer->activate();
    dialog.setFixedSize(dialogW, qMax(108, outer->totalSizeHint().height() + 8));
    return dialog.exec() == QDialog::Accepted;
}

bool MaintenancePanel::confirmRemoveExclusionDialog(const MaintenanceExclusion &excl)
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString baseBg = palette().color(QPalette::Base).name();
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QString fgCol = palette().color(QPalette::WindowText).name();
    const bool spanish = isSpanish();

    QDialog dialog(window() ? window() : this);
    NexoidUi::configureFixedDialogChrome(dialog);
    dialog.setWindowTitle(tr("Remove Manual Exclusion"));
    dialog.setWindowIcon(window() ? window()->windowIcon() : QApplication::windowIcon());
    UiSound::play(UiSound::Cue::Warning);

    int dialogW = 520;
    if (QScreen *scr = screen()) {
        dialogW = qMin(dialogW, qMax(440, static_cast<int>(scr->availableGeometry().width() * 0.84)));
    }
    dialog.setFixedWidth(dialogW);

    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(14, 12, 14, 12);
    outer->setSpacing(10);

    addMaintDialogHeader(
        &dialog,
        outer,
        QStringLiteral("dialog-warning"),
        tr("Remove manual exclusion?"),
        m_colors.critical,
        tr("Matching findings will be reported again on future maintenance runs."),
        mutedCol,
        dialogW);

    // Clean compact card with only the rule name (full details are visible in the main Exclusions view)
    auto *card = new QFrame(&dialog);
    card->setObjectName(QStringLiteral("removeExclInfoCard"));
    card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    card->setStyleSheet(
        QStringLiteral("QFrame#removeExclInfoCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(baseBg, borderCol));
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(12, 9, 12, 9);
    cardLayout->setSpacing(0);

    const int cardInnerW = dialogW - 52;
    auto *ruleTitle = new QLabel(excl.displayLabel(spanish).simplified(), card);
    QFont ruleFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    ruleFont.setBold(true);
    ruleTitle->setFont(ruleFont);
    ruleTitle->setTextFormat(Qt::PlainText);
    ruleTitle->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    ruleTitle->setTextInteractionFlags(Qt::TextSelectableByMouse);
    ruleTitle->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(fgCol));
    NexoidUi::fixWrappedLabelHeight(ruleTitle, cardInnerW);
    cardLayout->addWidget(ruleTitle, 0, Qt::AlignLeft);

    outer->addWidget(card);

    // Footer buttons: Cancel (default) + Red destructive Remove Exclusion
    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dialog);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    cancelBtn->setDefault(true);

    auto *removeBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")), tr("Remove Exclusion"), &dialog);
    removeBtn->setObjectName(QStringLiteral("maintConfirmRemoveBtn"));
    removeBtn->setIconSize(QSize(16, 16));
    removeBtn->setMinimumHeight(30);
    const QColor redCol = m_colors.critical;
    const QString redText = dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d");
    removeBtn->setStyleSheet(
        QStringLiteral("QPushButton#maintConfirmRemoveBtn {"
                       "  background-color: rgba(%1, %2, %3, 45);"
                       "  color: %4;"
                       "  border: 1px solid rgba(%1, %2, %3, 185);"
                       "  border-radius: 4px;"
                       "  padding: 4px 12px;"
                       "  font-weight: 600;"
                       "}"
                       "QPushButton#maintConfirmRemoveBtn:hover {"
                       "  background-color: rgba(%1, %2, %3, 195);"
                       "  border: 1px solid %5;"
                       "  color: #ffffff;"
                       "}"
                       "QPushButton#maintConfirmRemoveBtn:pressed {"
                       "  background-color: %5;"
                       "  color: #ffffff;"
                       "}")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue())
            .arg(redText, redCol.name()));

    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(removeBtn);
    outer->addLayout(btnRow);

    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(removeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    dialog.ensurePolished();
    outer->activate();
    dialog.setFixedSize(dialogW, qMax(142, outer->totalSizeHint().height() + 6));
    return dialog.exec() == QDialog::Accepted;
}

bool MaintenancePanel::confirmAutoYesDialog()
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");

    QDialog dialog(window() ? window() : this);
    NexoidUi::configureFixedDialogChrome(dialog);
    dialog.setWindowTitle(tr("Auto-confirm Enabled"));
    dialog.setWindowIcon(window() ? window()->windowIcon() : QApplication::windowIcon());
    UiSound::play(UiSound::Cue::Warning);

    const int dialogW = 540;
    dialog.setFixedWidth(dialogW);

    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(14, 12, 14, 12);
    outer->setSpacing(10);

    addMaintDialogHeader(
        &dialog,
        outer,
        QStringLiteral("dialog-warning"),
        tr("Auto-confirm all prompts is enabled."),
        m_colors.brandAccent,
        tr("Every cleanup or update confirmation prompt (XBPS cache, orphans, old kernels, Flatpak runtimes, "
           "Trash, shell histories, KDE refresh, initramfs, GRUB, and fstrim) will be answered \"Yes\" automatically without asking."),
        mutedCol,
        dialogW);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dialog);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    auto *runBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("media-playback-start")), tr("Run Automatically"), &dialog);
    runBtn->setIconSize(QSize(16, 16));
    runBtn->setMinimumHeight(30);
    cancelBtn->setDefault(true);
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(runBtn);
    outer->addLayout(btnRow);

    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(runBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    dialog.ensurePolished();
    outer->activate();
    dialog.setFixedSize(dialogW, qMax(148, outer->totalSizeHint().height() + 8));
    return dialog.exec() == QDialog::Accepted;
}

bool MaintenancePanel::confirmStopDialog()
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");

    QDialog dialog(window() ? window() : this);
    NexoidUi::configureFixedDialogChrome(dialog);
    dialog.setWindowTitle(tr("Stop Running Maintenance Job"));
    dialog.setWindowIcon(window() ? window()->windowIcon() : QApplication::windowIcon());
    UiSound::play(UiSound::Cue::Warning);

    const int dialogW = 500;
    dialog.setFixedWidth(dialogW);

    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(14, 12, 14, 12);
    outer->setSpacing(10);

    addMaintDialogHeader(
        &dialog,
        outer,
        QStringLiteral("dialog-warning"),
        tr("Stop the running maintenance job?"),
        m_colors.brandAccent,
        tr("Stopping a cleanup or system update halfway may leave some steps incomplete."),
        mutedCol,
        dialogW);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *keepBtn = new QPushButton(tr("Keep Running"), &dialog);
    keepBtn->setMinimumHeight(30);
    auto *stopBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("process-stop")), tr("Stop Job"), &dialog);
    stopBtn->setIconSize(QSize(16, 16));
    stopBtn->setMinimumHeight(30);
    keepBtn->setDefault(true);
    btnRow->addWidget(keepBtn);
    btnRow->addWidget(stopBtn);
    outer->addLayout(btnRow);

    connect(keepBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(stopBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    dialog.ensurePolished();
    outer->activate();
    dialog.setFixedSize(dialogW, qMax(130, outer->totalSizeHint().height() + 8));
    return dialog.exec() == QDialog::Accepted;
}

bool MaintenancePanel::confirmResetDefaultsDialog(bool *clearManualOut)
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");

    QDialog dialog(window() ? window() : this);
    NexoidUi::configureFixedDialogChrome(dialog);
    dialog.setWindowTitle(tr("Reset Built-in Exclusions"));
    dialog.setWindowIcon(window() ? window()->windowIcon() : QApplication::windowIcon());
    UiSound::play(UiSound::Cue::Question);

    const QString clearText = tr("Also delete all manually added exclusions from this PC");
    const QFontMetrics fm(dialog.font());
    int dialogW = qMax(520, fm.horizontalAdvance(clearText) + 64);
    if (QScreen *scr = screen()) {
        dialogW = qMin(dialogW, qMax(460, static_cast<int>(scr->availableGeometry().width() * 0.88)));
    }
    dialog.setFixedWidth(dialogW);

    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(14, 12, 14, 12);
    outer->setSpacing(10);

    addMaintDialogHeader(
        &dialog,
        outer,
        QStringLiteral("dialog-question"),
        tr("Restore built-in Void Linux + KDE exclusions?"),
        m_colors.info,
        tr("Re-enables all universal Void Linux + KDE rules. Manual exclusions are kept unless checked below."),
        mutedCol,
        dialogW);

    auto *clearCheck = new QCheckBox(clearText, &dialog);
    clearCheck->setChecked(false);
    clearCheck->setEnabled(m_db.manualCount() > 0);
    outer->addWidget(clearCheck);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dialog);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    auto *resetBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-undo")), tr("Restore Defaults"), &dialog);
    resetBtn->setIconSize(QSize(16, 16));
    resetBtn->setMinimumHeight(30);
    cancelBtn->setDefault(true);
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(resetBtn);
    outer->addLayout(btnRow);

    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(resetBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    dialog.ensurePolished();
    outer->activate();
    dialog.setFixedSize(dialogW, qMax(160, outer->totalSizeHint().height() + 8));
    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    if (clearManualOut) {
        *clearManualOut = clearCheck->isChecked();
    }
    return true;
}

bool MaintenancePanel::confirmRestoreBackupDialog(const QString &filePath,
                                                  const MaintenanceBackupInfo &info,
                                                  bool *replaceExistingOut)
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString baseBg = palette().color(QPalette::Base).name();
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QString fgCol = palette().color(QPalette::WindowText).name();

    QDialog dialog(window() ? window() : this);
    NexoidUi::configureFixedDialogChrome(dialog);
    dialog.setWindowTitle(tr("Restore Exclusions Backup"));
    dialog.setWindowIcon(window() ? window()->windowIcon() : QApplication::windowIcon());
    UiSound::play(UiSound::Cue::Question);

    const QString replaceText =
        tr("Replace current exclusions and built-in states with this backup (recommended)");
    const QString mergeText =
        tr("Merge manual exclusions from this backup into current database (keep existing rules)");
    const QFontMetrics fm(dialog.font());
    int dialogW = qMax(540, qMax(fm.horizontalAdvance(replaceText), fm.horizontalAdvance(mergeText)) + 64);
    if (QScreen *scr = screen()) {
        dialogW = qMin(dialogW, qMax(480, static_cast<int>(scr->availableGeometry().width() * 0.88)));
    }
    dialog.setFixedWidth(dialogW);

    auto *outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(14, 12, 14, 12);
    outer->setSpacing(10);

    addMaintDialogHeader(
        &dialog,
        outer,
        QStringLiteral("document-open"),
        tr("Load exclusions from backup file?"),
        m_colors.info,
        tr("Choose whether to replace your current exclusions with the backup or merge new manual rules."),
        mutedCol,
        dialogW);

    auto *card = new QFrame(&dialog);
    card->setObjectName(QStringLiteral("restoreBackupInfoCard"));
    card->setStyleSheet(
        QStringLiteral("QFrame#restoreBackupInfoCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(baseBg, borderCol));
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(12, 9, 12, 9);
    cardLayout->setSpacing(4);

    const int cardInnerW = dialogW - 52;
    auto *fileLbl = new QLabel(QFileInfo(filePath).fileName(), card);
    QFont bf = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    bf.setBold(true);
    fileLbl->setFont(bf);
    fileLbl->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(fgCol));
    NexoidUi::fixWrappedLabelHeight(fileLbl, cardInnerW);
    cardLayout->addWidget(fileLbl);

    QStringList metaParts;
    metaParts << tr("%1 manual rule(s)").arg(info.manualCount);
    metaParts << tr("%1 built-in rule(s)").arg(info.builtInCount);
    if (info.disabledBuiltInCount > 0) {
        metaParts << tr("%1 disabled").arg(info.disabledBuiltInCount);
    }
    if (!info.hostOrigin.isEmpty()) {
        metaParts << tr("Host: %1").arg(info.hostOrigin);
    }
    if (info.invalidPatternCount > 0) {
        metaParts << tr("%1 invalid skipped").arg(info.invalidPatternCount);
    }
    auto *metaLbl = new QLabel(metaParts.join(QStringLiteral(" · ")), card);
    metaLbl->setStyleSheet(QStringLiteral("QLabel { color: %1; background: transparent; }").arg(mutedCol));
    NexoidUi::fixWrappedLabelHeight(metaLbl, cardInnerW);
    cardLayout->addWidget(metaLbl);
    outer->addWidget(card);

    auto *replaceRadio = new QRadioButton(replaceText, &dialog);
    auto *mergeRadio = new QRadioButton(mergeText, &dialog);
    replaceRadio->setChecked(true);
    outer->addWidget(replaceRadio);
    outer->addWidget(mergeRadio);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dialog);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    auto *restoreBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("document-open")), tr("Restore Backup"), &dialog);
    restoreBtn->setIconSize(QSize(16, 16));
    restoreBtn->setMinimumHeight(30);
    cancelBtn->setDefault(true);
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(restoreBtn);
    outer->addLayout(btnRow);

    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(restoreBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    dialog.ensurePolished();
    outer->activate();
    dialog.setFixedSize(dialogW, qMax(200, outer->totalSizeHint().height() + 8));
    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    if (replaceExistingOut) {
        *replaceExistingOut = replaceRadio->isChecked();
    }
    return true;
}
