#pragma once

#include <QAbstractButton>
#include <QColor>
#include <QDialog>
#include <QFont>
#include <QHash>
#include <QIcon>
#include <QLabel>
#include <QLayout>
#include <QList>
#include <QPushButton>
#include <QString>
#include <QStringList>
#include <QStyledItemDelegate>
#include <QTreeWidgetItem>
#include <QVector>
#include <QWidget>

#include <functional>

class KMessageWidget;
class QCheckBox;
class QDragEnterEvent;
class QDropEvent;
class QEnterEvent;
class QFrame;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QScrollArea;
class QVBoxLayout;

namespace NexoidUi
{
inline constexpr int kPathsEmptyPage = 0;
inline constexpr int kPathsTreePage = 1;

inline constexpr int kTabApplications = 0;
inline constexpr int kTabCleanup = 1;
inline constexpr int kTabSystem = 2;

inline constexpr int kSubAppsInstalled = 0;
inline constexpr int kSubAppsXbps = 1;
inline constexpr int kSubAppsAppImages = 2;

inline constexpr int kSubCleanupMaintenance = 0;
inline constexpr int kSubCleanupOrphans = 1;

inline constexpr int kSubSystemServices = 0;
inline constexpr int kSubSystemLog = 1;

inline constexpr int kAppIndexRole = Qt::UserRole + 1;
inline constexpr int kAppSubtitleRole = Qt::UserRole + 2;
inline constexpr int kAppRunningRole = Qt::UserRole + 3;
inline constexpr int kAppSensitiveRole = Qt::UserRole + 4;
inline constexpr int kAppDangerousRole = Qt::UserRole + 5;
inline constexpr int kPathIndexRole = Qt::UserRole + 10;
inline constexpr int kSizeBytesRole = Qt::UserRole + 11;
inline constexpr int kAppImageSlugRole = Qt::UserRole + 12;

inline constexpr int kConfirmDialogWidth = 560;
inline constexpr int kConfirmDialogMinWidth = 520;
inline constexpr int kConfirmDialogMaxWidth = 1160;

QIcon iconFromRawBytes(const QByteArray &bytes, const QString &ext);

class AppImageDropPage final : public QWidget
{
public:
    explicit AppImageDropPage(std::function<void(const QString &)> onDropped, QWidget *parent = nullptr);

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    std::function<void(const QString &)> m_onDropped;
};

class SizeTreeWidgetItem : public QTreeWidgetItem
{
public:
    explicit SizeTreeWidgetItem(QTreeWidget *parent);
    bool operator<(const QTreeWidgetItem &other) const override;
};

void addBreezeSearchIcon(QLineEdit *edit);
void styleDynamicTitlePill(QFrame *pill, QLabel *label, const QColor &col);
void styleSummaryPill(QLabel *label, const QColor &col);
QFont brandWordmarkFont(qreal scaleFactor = 1.75);

QString buildBreezeScrollbarCss(const QString &prefix,
                                const QColor &accent,
                                bool includeHorizontal = false,
                                int minHandle = 26,
                                int padV = 3);
QString buildTransparentScrollAreaCss(const QString &objectName, const QColor &accent);
QString buildIntegratedTableStyle(const QString &selector,
                                  const QString &baseBg,
                                  const QString &borderCol,
                                  const QColor &accent,
                                  const QString &fgCol,
                                  const QString &mutedCol,
                                  bool dark,
                                  bool includeHorizontalScrollbar = false,
                                  int itemHeightPx = 34);

class ElidedLabel final : public QLabel
{
public:
    explicit ElidedLabel(QWidget *parent = nullptr);
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
};

class CenteredIconPushButton final : public QPushButton
{
public:
    using QPushButton::QPushButton;

protected:
    void paintEvent(QPaintEvent *event) override;
};

class CollapsibleHeaderButton final : public QAbstractButton
{
public:
    CollapsibleHeaderButton(const QColor &normalColor,
                            const QColor &hoverColor,
                            const QColor &mutedColor,
                            QWidget *parent = nullptr);

    QLabel *iconLabel() const { return m_iconLabel; }
    QLabel *titleLabel() const { return m_titleLabel; }
    QLabel *summaryLabel() const { return m_summaryLabel; }
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *) override {}
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    QColor m_normalColor;
    QColor m_hoverColor;
    QLabel *m_iconLabel = nullptr;
    QLabel *m_titleLabel = nullptr;
    QLabel *m_summaryLabel = nullptr;
};

void setCollapsibleHeaderArrow(QLabel *iconLabel, bool expanded);

class FlowLayout final : public QLayout
{
public:
    explicit FlowLayout(QWidget *parent = nullptr, int margin = 0, int hSpacing = 6, int vSpacing = 6);
    ~FlowLayout() override;

    void addItem(QLayoutItem *item) override;
    int count() const override;
    QLayoutItem *itemAt(int index) const override;
    QLayoutItem *takeAt(int index) override;
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override;
    void setGeometry(const QRect &rect) override;
    QSize sizeHint() const override;
    QSize minimumSize() const override;

private:
    int doLayout(const QRect &rect, bool testOnly) const;

    QList<QLayoutItem *> m_items;
    int m_hSpace = 6;
    int m_vSpace = 6;
};

struct KdeCategorySpec {
    const char *token;
    const char *iconName;
    const char *labelEn;
};

QVector<KdeCategorySpec> kdePlasmaCategorySpecs();
QString kdeCategoryLabel(const QString &token);
QIcon kdeCategoryIcon(const QString &token);

class KdeCategoryPickerWidget final : public QWidget
{
public:
    KdeCategoryPickerWidget(const QColor &normalColor,
                            const QColor &accentColor,
                            const QColor &mutedColor,
                            const QString &baseBg,
                            const QString &borderCol,
                            bool dark,
                            QWidget *parent = nullptr);

    void setCategoriesString(const QString &raw);
    QString categoriesString() const;

protected:
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    void relayoutAncestors();
    void updateTagsBoxHeight();
    void rebuildTags();

    QColor m_normalColor;
    QColor m_accentColor;
    QColor m_mutedColor;
    bool m_dark = true;
    bool m_syncing = false;
    QFrame *m_tagsBox = nullptr;
    FlowLayout *m_tagsLayout = nullptr;
    QFrame *m_toggleFrame = nullptr;
    CollapsibleHeaderButton *m_headerBtn = nullptr;
    QWidget *m_menuBody = nullptr;
    QHash<QString, QCheckBox *> m_checks;
    QStringList m_selected;
};

QLabel *makeDialogHeaderIcon(QWidget *parent, const QString &iconName, qreal dpr);
int confirmDialogMaxWidth(const QWidget *parent, bool confirmation);
void configureFixedDialogChrome(QDialog &dialog);

class ConfirmDialog : public QDialog
{
public:
    explicit ConfirmDialog(QWidget *parent);

    QScrollArea *scrollArea() const { return m_scrollArea; }
    QWidget *contentWidget() const { return m_contentWidget; }
    QWidget *footerWidget() const { return m_footerWidget; }
    void setScrollWidgets(QScrollArea *scrollArea, QWidget *contentWidget)
    {
        m_scrollArea = scrollArea;
        m_contentWidget = contentWidget;
    }
    void setFooterWidget(QWidget *footerWidget) { m_footerWidget = footerWidget; }

private:
    QScrollArea *m_scrollArea = nullptr;
    QWidget *m_contentWidget = nullptr;
    QWidget *m_footerWidget = nullptr;
};

void fixWrappedLabelHeight(QLabel *label, int width);
int confirmDialogContentWidth(int dialogWidth);
QVBoxLayout *setupConfirmDialog(QDialog &dialog, int &dialogWidth, int preferredContentWidth = 0);
void pinConfirmDialogButtons(ConfirmDialog &dialog, QHBoxLayout *buttonRow);
void fitDialogToContent(QDialog &dialog, int width);
void polishMessageWidgetButtons(KMessageWidget *widget);

class AppListDelegate final : public QStyledItemDelegate
{
public:
    AppListDelegate(QColor mutedColor,
                    QColor runningColor,
                    QColor warnColor,
                    QColor critColor,
                    QObject *parent = nullptr);

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    void paint(QPainter *painter,
               const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;

private:
    QColor m_muted;
    QColor m_running;
    QColor m_warn;
    QColor m_crit;
};

class LoadingOverlay final : public QDialog
{
public:
    explicit LoadingOverlay(QWidget *host);
    ~LoadingOverlay() override;

    void setMessage(const QString &title, const QString &subtitle = QString());
    void startLoading(const QString &title, const QString &subtitle = QString());
    void stopLoading(bool immediate = false);
    bool isLoading() const { return m_loading; }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private:
    void presentIfReady();
    void updateCardGeometry();
    void registerTick();
    void unregisterTick();

    friend class LoadingOverlayClock;

    QWidget *m_host = nullptr;
    QString m_title;
    QString m_elidedTitle;
    QString m_subtitle;
    QFont m_titleFont;
    QFont m_subFont;
    bool m_loading = false;
    bool m_registered = false;
    bool m_presentScheduled = false;
    int m_cardW = 300;
    int m_cardH = 72;
    int m_titleH = 18;
    int m_subH = 0;
};
} // namespace NexoidUi
