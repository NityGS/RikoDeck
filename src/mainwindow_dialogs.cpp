#include "mainwindow.h"

#include "desktopappscanner.h"
#include "kderefreshengine.h"
#include "maintenancepanel.h"
#include "runitservicespanel.h"
#include "translationengine.h"
#include "uihelpers.h"
#include "uisound.h"
#include "uninstallengine.h"
#include "xbpscatalogmodel.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFrame>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMimeDatabase>
#include <QProcess>
#include <QProcessEnvironment>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleOptionButton>
#include <QThread>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>

#include <KAboutData>
#include <KNotification>
#include <KSharedConfig>

#include <algorithm>
#include <memory>
#include <utility>

using namespace NexoidUi;

bool MainWindow::confirmKdeRefreshDialog(const QString &contextSummary, const QStringList &desktopFiles) const
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");

    ConfirmDialog dialog(const_cast<MainWindow *>(this));
    dialog.setWindowTitle(tr("Refresh KDE Plasma Desktop"));
    dialog.setWindowIcon(windowIcon());
    UiSound::play(UiSound::Cue::Question);

    const QFont fixedFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    const QFontMetrics fixedFm(fixedFont);
    const QFontMetrics regularFm(dialog.font());
    const QString titleText = tr("Run built-in KDE desktop refresh?");
    QFont titleFont = dialog.font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1.5);
    const QFontMetrics titleFm(titleFont);

    const QString stepsText = tr("• Clear KDE icon caches (icon-cache.kcache & icon-theme.cache)\n"
                                 "• Update desktop database & rebuild kbuildsycoca6 --noincremental\n"
                                 "• Restart kded6 and plasmashell (your desktop/panel will briefly flicker for 1–2 s)");
    QFont boldFont = dialog.font();
    boldFont.setBold(true);
    const QFontMetrics boldFm(boldFont);
    int preferredContentW = qMax(titleFm.horizontalAdvance(titleText) + 4,
                                 regularFm.horizontalAdvance(contextSummary) + 4);
    preferredContentW = qMax(preferredContentW,
                             boldFm.horizontalAdvance(tr("What this built-in function will execute")) + 26);
    for (const QString &line : stepsText.split(QLatin1Char('\n'))) {
        preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(line) + 26);
    }
    preferredContentW = qMax(preferredContentW,
                             boldFm.horizontalAdvance(tr("Detected desktop entries")) + 26);
    for (const QString &path : desktopFiles) {
        preferredContentW = qMax(preferredContentW,
                                 fixedFm.horizontalAdvance(QStringLiteral("• ") + path) + 26);
    }

    int dialogWidth = 0;
    auto *layout = setupConfirmDialog(dialog, dialogWidth, preferredContentW);

    const int contentW = confirmDialogContentWidth(dialogWidth);
    const int cardInnerW = contentW - 22;
    auto fixWrappedHeight = [contentW](QLabel *lbl, int maxW = -1) {
        fixWrappedLabelHeight(lbl, maxW > 0 ? maxW : contentW);
    };

    auto *headerCol = new QVBoxLayout();
    headerCol->setContentsMargins(0, 0, 0, 0);
    headerCol->setSpacing(2);

    auto *title = new QLabel(titleText, &dialog);
    title->setFont(titleFont);
    title->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_infoColor.name()));
    fixWrappedHeight(title);
    headerCol->addWidget(title, 0, Qt::AlignLeft);

    auto *subLabel = new QLabel(contextSummary, &dialog);
    applyMutedPalette(subLabel);
    fixWrappedHeight(subLabel);
    headerCol->addWidget(subLabel, 0, Qt::AlignLeft);
    layout->addLayout(headerCol);

    if (!desktopFiles.isEmpty()) {
        auto *entriesCard = new QFrame(&dialog);
        entriesCard->setObjectName(QStringLiteral("confirmKdeEntriesCard"));
        entriesCard->setStyleSheet(
            QStringLiteral("QFrame#confirmKdeEntriesCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
                .arg(cardBg, borderCol));
        auto *entriesLayout = new QVBoxLayout(entriesCard);
        entriesLayout->setContentsMargins(10, 7, 10, 7);
        entriesLayout->setSpacing(3);

        auto *entriesHdr = new QLabel(tr("Detected desktop entries"), entriesCard);
        entriesHdr->setFont(boldFont);
        entriesHdr->setStyleSheet(QStringLiteral("background: transparent;"));
        entriesLayout->addWidget(entriesHdr);

        for (const QString &path : desktopFiles) {
            auto *rowLbl = new QLabel(QStringLiteral("• %1").arg(path), entriesCard);
            rowLbl->setFont(fixedFont);
            rowLbl->setTextFormat(Qt::PlainText);
            rowLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
            rowLbl->setToolTip(path);
            rowLbl->setStyleSheet(QStringLiteral("background: transparent;"));
            fixWrappedHeight(rowLbl, cardInnerW);
            entriesLayout->addWidget(rowLbl);
        }
        layout->addWidget(entriesCard);
    }

    auto *actionsCard = new QFrame(&dialog);
    actionsCard->setObjectName(QStringLiteral("confirmKdeActionsCard"));
    actionsCard->setStyleSheet(
        QStringLiteral("QFrame#confirmKdeActionsCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
            .arg(cardBg, borderCol));
    auto *actionsLayout = new QVBoxLayout(actionsCard);
    actionsLayout->setContentsMargins(10, 7, 10, 7);
    actionsLayout->setSpacing(3);

    auto *actionsHdr = new QLabel(tr("What this built-in function will execute"), actionsCard);
    actionsHdr->setFont(boldFont);
    actionsHdr->setStyleSheet(QStringLiteral("background: transparent;"));
    actionsLayout->addWidget(actionsHdr);

    auto *stepsLbl = new QLabel(stepsText, actionsCard);
    stepsLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
    fixWrappedHeight(stepsLbl, cardInnerW);
    actionsLayout->addWidget(stepsLbl);
    layout->addWidget(actionsCard);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *skipBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")),
                                    tr("Skip"),
                                    &dialog);
    skipBtn->setIconSize(QSize(16, 16));
    skipBtn->setMinimumHeight(30);
    connect(skipBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    btnRow->addWidget(skipBtn);

    auto *refreshBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("view-refresh")),
                                       tr("Refresh KDE"),
                                       &dialog);
    refreshBtn->setIconSize(QSize(16, 16));
    refreshBtn->setMinimumHeight(30);
    refreshBtn->setDefault(true);
    connect(refreshBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    btnRow->addWidget(refreshBtn);
    pinConfirmDialogButtons(dialog, btnRow);

    fitDialogToContent(dialog, dialogWidth);
    return dialog.exec() == QDialog::Accepted;
}

void MainWindow::promptAndRunKdeRefresh(const QString &contextSummary, const QStringList &desktopFiles)
{
    if (m_kdeRefreshBusy || !KdeRefreshEngine::canRefreshInCurrentSession()) {
        return;
    }

    if (!confirmKdeRefreshDialog(contextSummary, desktopFiles)) {
        appendLog(tr("  KDE desktop refresh skipped by user."));
        return;
    }

    m_kdeRefreshBusy = true;
    beginWindowLoading(QStringLiteral("kde_refresh"), tr("Refreshing KDE Plasma desktop…"));
    showMessage(KMessageWidget::Information, tr("Refreshing KDE Plasma desktop…"), false);
    appendLog(tr("  Running built-in KDE desktop refresh…"));

    QPointer<MainWindow> guard(this);
    QThread *worker = QThread::create([guard]() {
        const KdeRefreshEngine::RefreshResult refresh = KdeRefreshEngine::refreshKdeDesktop();
        if (!guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard,
            [guard, refresh]() {
                if (!guard) {
                    return;
                }
                guard->m_kdeRefreshBusy = false;
                guard->endWindowLoading(QStringLiteral("kde_refresh"));
                for (const QString &line : refresh.logLines) {
                    guard->appendLog(line);
                }
                guard->showMessage(KMessageWidget::Positive, MainWindow::tr("KDE Plasma desktop refreshed."), true);
                guard->rescanAll();
            },
            Qt::QueuedConnection);
    });
    trackWorkerThread(worker);
    worker->start();
}

void MainWindow::showMessage(KMessageWidget::MessageType type, const QString &text, bool closable)
{
    if (m_updateBannerHideTimer) {
        m_updateBannerHideTimer->stop();
    }
    if (m_messageHideTimer) {
        m_messageHideTimer->stop();
    }
    if (m_updateBannerAction) {
        m_messageWidget->removeAction(m_updateBannerAction);
    }
    m_messageWidget->setWordWrap(true);
    m_messageWidget->setMessageType(type);
    m_messageWidget->setText(text);
    m_messageWidget->setCloseButtonVisible(closable);
    if (type == KMessageWidget::Positive) {
        UiSound::play(UiSound::Cue::Success);
    } else if (type == KMessageWidget::Error) {
        UiSound::play(UiSound::Cue::Failure);
    } else if (type == KMessageWidget::Warning) {
        UiSound::play(UiSound::Cue::Warning);
    }
    if (!m_messageWidget->isVisible()) {
        m_messageWidget->animatedShow();
    }
    if (closable && m_messageHideTimer) {
        const int timeoutMs = (type == KMessageWidget::Error || type == KMessageWidget::Warning) ? 8000 : 6000;
        m_messageHideTimer->start(timeoutMs);
    }
}

void MainWindow::checkForUpdates(bool userInitiated)
{
    if (m_updateCheckBusy || m_updateApplyBusy) {
        return;
    }

    m_updateCheckBusy = true;
    if (userInitiated) {
        showMessage(KMessageWidget::Information, tr("Checking GitHub for Nexoid updates…"), false);
    }

    const QString currentVer = QCoreApplication::applicationVersion();
    const bool wantsSpanish = (m_language == QLatin1String("es_ES"));
    QPointer<MainWindow> guard(this);
    QThread *worker = QThread::create([guard, currentVer, userInitiated, wantsSpanish]() {
        const ReleaseUpdateInfo info = SelfUpdateEngine::fetchLatestRelease(
            currentVer,
            QString::fromLatin1(SelfUpdateEngine::kDefaultReleasesApiUrl),
            wantsSpanish);
        if (!guard) {
            return;
        }

        QMetaObject::invokeMethod(
            guard,
            [guard, info, userInitiated]() {
                if (!guard) {
                    return;
                }
                guard->m_updateCheckBusy = false;

                if (!info.ok) {
                    if (userInitiated) {
                        guard->showMessage(KMessageWidget::Warning,
                                           MainWindow::tr("Could not check for updates: %1").arg(info.error),
                                           true);
                    }
                    return;
                }

                if (!info.updateAvailable) {
                    if (userInitiated) {
                        guard->showMessage(KMessageWidget::Positive,
                                           MainWindow::tr("Nexoid v%1 is up to date.").arg(info.currentVersion),
                                           true);
                    }
                    return;
                }

                guard->m_pendingUpdateInfo = info;
                guard->appendLog(MainWindow::tr("[%1] Nexoid update available: v%2 → %3 (%4)")
                                     .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")),
                                          info.currentVersion,
                                          info.latestTag,
                                          info.htmlUrl));

                if (userInitiated) {
                    if (guard->m_updateBannerHideTimer) {
                        guard->m_updateBannerHideTimer->stop();
                    }
                    guard->m_messageWidget->animatedHide();
                    guard->showUpdateDialog(info);
                    return;
                }

                if (!guard->m_updateBannerAction) {
                    guard->m_updateBannerAction = new QAction(
                        QIcon::fromTheme(QStringLiteral("view-refresh")),
                        MainWindow::tr("Update…"),
                        guard);
                    connect(guard->m_updateBannerAction, &QAction::triggered, guard, [guard]() {
                        if (guard && guard->m_pendingUpdateInfo.ok && guard->m_pendingUpdateInfo.updateAvailable) {
                            if (guard->m_updateBannerHideTimer) {
                                guard->m_updateBannerHideTimer->stop();
                            }
                            if (guard->m_messageWidget) {
                                guard->m_messageWidget->animatedHide();
                            }
                            guard->showUpdateDialog(guard->m_pendingUpdateInfo);
                        }
                    });
                }
                guard->m_updateBannerAction->setText(MainWindow::tr("Update to %1…").arg(info.latestTag));
                guard->m_messageWidget->removeAction(guard->m_updateBannerAction);
                guard->m_messageWidget->setWordWrap(false);
                guard->m_messageWidget->setMessageType(KMessageWidget::Information);
                guard->m_messageWidget->setText(
                    MainWindow::tr("A new version of Nexoid (%1) is available (installed: v%2).")
                        .arg(info.latestTag, info.currentVersion));
                guard->m_messageWidget->setCloseButtonVisible(false);
                guard->m_messageWidget->addAction(guard->m_updateBannerAction);
                polishMessageWidgetButtons(guard->m_messageWidget);
                if (!guard->m_messageWidget->isVisible()) {
                    guard->m_messageWidget->animatedShow();
                }
                if (guard->m_messageHideTimer) {
                    guard->m_messageHideTimer->stop();
                }
                if (guard->m_updateBannerHideTimer) {
                    guard->m_updateBannerHideTimer->start(5000);
                }
                UiSound::play(UiSound::Cue::Message);
            },
            Qt::QueuedConnection);
    });
    trackWorkerThread(worker);
    worker->start();
}

void MainWindow::showUpdateDialog(const ReleaseUpdateInfo &info)
{
    const UpdateEnvironment env = SelfUpdateEngine::detectEnvironment();
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString deepBg = dark ? QStringLiteral("#15181b") : QStringLiteral("#ffffff");
    const QString codeBg = dark ? QStringLiteral("#1e2328") : QStringLiteral("#e8edf2");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QColor brandCol = m_brandAccent;
    const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);
    const QString linkCol = accent.name();

    if (m_activeTopDialog) {
        m_activeTopDialog->reject();
    }

    QDialog dialog(this);
    m_activeTopDialog = &dialog;
    configureFixedDialogChrome(dialog);
    dialog.setWindowTitle(tr("Nexoid Update Available"));
    dialog.setWindowIcon(windowIcon());
    int maxAvailWidth = 860;
    int maxAvailHeight = 820;
    if (QScreen *scr = screen()) {
        maxAvailWidth = static_cast<int>(scr->availableGeometry().width() * 0.90);
        maxAvailHeight = static_cast<int>(scr->availableGeometry().height() * 0.88);
    }
    const int targetWidth = qMin(724, qMax(588, maxAvailWidth));
    dialog.setFixedSize(targetWidth, qMin(520, maxAvailHeight));

    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);

    auto makeDivider = [&borderCol](QWidget *parent, const QString &customColor = QString()) {
        auto *div = new QFrame(parent);
        div->setFrameShape(QFrame::NoFrame);
        div->setFixedHeight(1);
        div->setStyleSheet(
            QStringLiteral("background-color: %1; border: none;")
                .arg(customColor.isEmpty() ? borderCol : customColor));
        return div;
    };

    auto escapeMnemonic = [](QString s) {
        return s.replace(QLatin1Char('&'), QStringLiteral("&&"));
    };

    // ---- Compact update header card (pinned above scroll area) ----
    auto *headerCard = new QFrame(&dialog);
    headerCard->setObjectName(QStringLiteral("updateHeaderCard"));
    headerCard->setStyleSheet(
        QStringLiteral("QFrame#updateHeaderCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(cardBg, borderCol));
    auto *headerLayout = new QHBoxLayout(headerCard);
    headerLayout->setContentsMargins(12, 8, 12, 8);
    headerLayout->setSpacing(12);

    QIcon questionIcon = QIcon::fromTheme(QStringLiteral("dialog-question"));
    if (questionIcon.isNull()) {
        questionIcon = QIcon::fromTheme(QStringLiteral("nexoid-brand"), windowIcon());
    }
    auto *logoLabel = new QLabel(headerCard);
    logoLabel->setFixedSize(42, 42);
    logoLabel->setAlignment(Qt::AlignCenter);
    logoLabel->setStyleSheet(QStringLiteral("background: transparent;"));
    logoLabel->setPixmap(questionIcon.pixmap(QSize(42, 42), dialog.devicePixelRatioF()));
    headerLayout->addWidget(logoLabel, 0, Qt::AlignVCenter);

    auto *titleCol = new QVBoxLayout();
    titleCol->setContentsMargins(0, 0, 0, 0);
    titleCol->setSpacing(2);

    auto *titleRow = new QHBoxLayout();
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(8);

    auto *titleLbl = new QLabel(tr("Update Nexoid?"), headerCard);
    QFont titleFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    titleFont.setBold(true);
    titleFont.setPointSizeF((titleFont.pointSizeF() > 0 ? titleFont.pointSizeF() : 9.5) * 1.2);
    titleLbl->setFont(titleFont);
    const QString titleTextCol = palette().color(QPalette::Active, QPalette::WindowText).name();
    titleLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(titleTextCol));
    titleRow->addWidget(titleLbl, 0, Qt::AlignVCenter);

    auto *verPill = new QLabel(
        QStringLiteral("v%1 → %2").arg(info.currentVersion, info.latestTag),
        headerCard);
    QFont pillFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    pillFont.setBold(true);
    pillFont.setPointSize(8);
    verPill->setFont(pillFont);
    verPill->setStyleSheet(
        QStringLiteral("background-color: rgba(%1, %2, %3, 38);"
                       " color: %4;"
                       " border: 1px solid rgba(%1, %2, %3, 145);"
                       " padding: 1px 7px;"
                       " border-radius: 8px;")
            .arg(brandCol.red())
            .arg(brandCol.green())
            .arg(brandCol.blue())
            .arg(brandCol.name()));
    titleRow->addWidget(verPill, 0, Qt::AlignVCenter);
    titleRow->addStretch(1);
    titleCol->addLayout(titleRow);

    QString modeDesc;
    if (env.mode == UpdateInstallMode::AppImage) {
        modeDesc = tr("Mode: AppImage (%1)").arg(QFileInfo(env.appImagePath).fileName());
    } else if (env.mode == UpdateInstallMode::SourceBuild) {
        modeDesc = tr("Mode: Source build (%1 → %2)")
                       .arg(displayHomePath(env.sourceRepoDir), env.installPrefix);
    } else {
        modeDesc = tr("Mode: Standalone binary");
    }

    auto *subLbl = new QLabel(modeDesc, headerCard);
    subLbl->setWordWrap(true);
    subLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    titleCol->addWidget(subLbl);

    auto *titleWrap = new QWidget(headerCard);
    titleWrap->setStyleSheet(QStringLiteral("background: transparent;"));
    titleWrap->setLayout(titleCol);
    headerLayout->addWidget(titleWrap, 1, Qt::AlignVCenter);
    layout->addWidget(headerCard);

    // ---- Scrollable segmented changelog area (original Breeze accent, compact 6 px bar) ----
    auto *scrollArea = new QScrollArea(&dialog);
    scrollArea->setObjectName(QStringLiteral("updateScrollArea"));
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setWidgetResizable(true);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scrollArea->setStyleSheet(buildTransparentScrollAreaCss(QStringLiteral("updateScrollArea"), accent));

    auto *scrollContent = new QWidget(scrollArea);
    auto *contentLayout = new QVBoxLayout(scrollContent);
    contentLayout->setContentsMargins(2, 0, 6, 2);
    contentLayout->setSpacing(10);
    scrollArea->setWidget(scrollContent);
    layout->addWidget(scrollArea, 1);

    // ---- Segmented dark changelog cards (Danger Zone-inspired framed sections) ----
    auto formatInlineMarkdown = [&codeBg, &linkCol](const QString &raw) {
        QString html = raw.toHtmlEscaped();
        static const QRegularExpression linkRe(QStringLiteral("\\[([^\\]]+)\\]\\((https?://[^\\s)]+)\\)"));
        html.replace(linkRe,
                     QStringLiteral("<a href=\"\\2\" style=\"color:%1; text-decoration:none;\">\\1</a>").arg(linkCol));
        static const QRegularExpression codeRe(QStringLiteral("`([^`]+)`"));
        html.replace(codeRe,
                     QStringLiteral("<span style=\"font-family:monospace; background-color:%1; padding:1px 4px;\">\\1</span>")
                         .arg(codeBg));
        static const QRegularExpression boldRe(QStringLiteral("\\*\\*([^*]+)\\*\\*"));
        html.replace(boldRe, QStringLiteral("<b>\\1</b>"));
        return html;
    };

    struct ChangelogBlock
    {
        bool isCode = false;
        QString text;
        QStringList subItems;
    };
    struct ChangelogSection
    {
        QString title;
        QVector<ChangelogBlock> blocks;
    };

    QVector<ChangelogSection> sections;
    QString spanishChangelog = info.spanishChangelog;
    if (spanishChangelog.trimmed().isEmpty()) {
        QFile embeddedChangelog(QStringLiteral(":/i18n/changelog_es_ES.md"));
        if (embeddedChangelog.open(QIODevice::ReadOnly | QIODevice::Text)) {
            spanishChangelog = QString::fromUtf8(embeddedChangelog.readAll());
        }
    }
    const QString rawNotes =
        SelfUpdateEngine::localizedReleaseNotes(info.releaseNotes,
                                                spanishChangelog,
                                                info.latestTag,
                                                m_language)
            .trimmed();
    if (!rawNotes.isEmpty()) {
        const QStringList lines = rawNotes.split(QLatin1Char('\n'));
        bool inCode = false;
        QStringList codeLines;
        ChangelogSection current;
        current.title = tr("What's new in %1").arg(info.latestTag);
        bool hasExplicitHeading = false;

        auto flushCurrent = [&]() {
            if (!current.blocks.isEmpty()) {
                sections.append(current);
            }
            current = ChangelogSection{};
        };

        for (const QString &origLine : lines) {
            const QString trimmed = origLine.trimmed();
            if (trimmed.startsWith(QStringLiteral("```"))) {
                if (inCode) {
                    if (!codeLines.isEmpty()) {
                        ChangelogBlock blk;
                        blk.isCode = true;
                        blk.text = codeLines.join(QLatin1Char('\n'));
                        current.blocks.append(blk);
                        codeLines.clear();
                    }
                    inCode = false;
                } else {
                    inCode = true;
                    codeLines.clear();
                }
                continue;
            }
            if (inCode) {
                codeLines.append(origLine);
                continue;
            }
            if (trimmed.isEmpty()) {
                continue;
            }
            if (trimmed.startsWith(QStringLiteral("##"))) {
                QString heading = trimmed;
                while (heading.startsWith(QLatin1Char('#'))) {
                    heading.remove(0, 1);
                }
                heading = heading.trimmed();
                heading.remove(QLatin1Char('`'));
                if (hasExplicitHeading || !current.blocks.isEmpty()) {
                    flushCurrent();
                }
                current.title = heading.isEmpty() ? tr("What's new in %1").arg(info.latestTag) : heading;
                hasExplicitHeading = true;
                continue;
            }
            const bool isIndentedBullet =
                (origLine.startsWith(QStringLiteral("  - ")) || origLine.startsWith(QStringLiteral("  * "))
                 || origLine.startsWith(QStringLiteral("\t- ")) || origLine.startsWith(QStringLiteral("\t* ")));
            if (isIndentedBullet && !current.blocks.isEmpty() && !current.blocks.last().isCode) {
                current.blocks.last().subItems.append(trimmed.mid(2).trimmed());
                continue;
            }
            if (trimmed.startsWith(QStringLiteral("- ")) || trimmed.startsWith(QStringLiteral("* "))) {
                ChangelogBlock blk;
                blk.text = trimmed.mid(2).trimmed();
                current.blocks.append(blk);
                continue;
            }
            ChangelogBlock blk;
            blk.text = trimmed;
            current.blocks.append(blk);
        }
        if (inCode && !codeLines.isEmpty()) {
            ChangelogBlock blk;
            blk.isCode = true;
            blk.text = codeLines.join(QLatin1Char('\n'));
            current.blocks.append(blk);
        }
        flushCurrent();
    }

    if (sections.isEmpty()) {
        ChangelogSection emptySec;
        emptySec.title = tr("What's new in %1").arg(info.latestTag);
        ChangelogBlock blk;
        blk.text = tr("No release notes provided.");
        emptySec.blocks.append(blk);
        sections.append(emptySec);
    }

    QFont codeFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    codeFont.setPointSize(9);

    for (const ChangelogSection &sec : sections) {
        const QString lowTitle = sec.title.toLower();
        // Only show "Running the AppImage" instructions when running as AppImage or standalone binary.
        if (env.mode == UpdateInstallMode::SourceBuild
            && lowTitle.contains(QStringLiteral("appimage"))) {
            continue;
        }
        QColor secAccent;
        bool useTint = true;
        if (lowTitle.contains(QStringLiteral("added")) || lowTitle.contains(QStringLiteral("new"))
            || lowTitle.contains(QStringLiteral("feature"))
            || lowTitle.contains(QStringLiteral("añadido")) || lowTitle.contains(QStringLiteral("agregado"))
            || lowTitle.contains(QStringLiteral("nuevo")) || lowTitle.contains(QStringLiteral("nueva"))
            || lowTitle.contains(QStringLiteral("nuevas")) || lowTitle.contains(QStringLiteral("novedades"))
            || lowTitle.contains(QStringLiteral("característica"))) {
            secAccent = m_posColor;
        } else if (lowTitle.contains(QStringLiteral("fixed")) || lowTitle.contains(QStringLiteral("fix"))
                   || lowTitle.contains(QStringLiteral("corregido")) || lowTitle.contains(QStringLiteral("corregida"))
                   || lowTitle.contains(QStringLiteral("correcciones")) || lowTitle.contains(QStringLiteral("arreglado"))
                   || lowTitle.contains(QStringLiteral("solucionado"))) {
            secAccent = accent;
        } else if (lowTitle.contains(QStringLiteral("changed")) || lowTitle.contains(QStringLiteral("improved"))
                   || lowTitle.contains(QStringLiteral("updated"))
                   || lowTitle.contains(QStringLiteral("cambiado")) || lowTitle.contains(QStringLiteral("cambios"))
                   || lowTitle.contains(QStringLiteral("mejorado")) || lowTitle.contains(QStringLiteral("mejorada"))
                   || lowTitle.contains(QStringLiteral("actualizado")) || lowTitle.contains(QStringLiteral("modificado"))) {
            secAccent = brandCol;
        } else if (lowTitle.contains(QStringLiteral("removed")) || lowTitle.contains(QStringLiteral("breaking"))
                   || lowTitle.contains(QStringLiteral("security")) || lowTitle.contains(QStringLiteral("danger"))
                   || lowTitle.contains(QStringLiteral("eliminado")) || lowTitle.contains(QStringLiteral("eliminada"))
                   || lowTitle.contains(QStringLiteral("quitado")) || lowTitle.contains(QStringLiteral("seguridad"))
                   || lowTitle.contains(QStringLiteral("peligro"))) {
            secAccent = m_critColor;
        } else {
            useTint = false;
        }

        auto *secBox = new QGroupBox(escapeMnemonic(sec.title), scrollContent);
        secBox->setObjectName(QStringLiteral("changelogCard"));
        // Keep every changelog container neutral gray; only the section title
        // keeps its semantic accent color.
        secBox->setStyleSheet(
            QStringLiteral("QGroupBox#changelogCard {"
                           " background-color: %1;"
                           " border: 1px solid %2;"
                           " border-radius: 6px;"
                           " margin-top: 10px;"
                           " padding-top: 8px;"
                           " font-weight: 600;"
                           "}"
                           "QGroupBox#changelogCard::title {"
                           " subcontrol-origin: margin;"
                           " subcontrol-position: top left;"
                           " left: 12px;"
                           " padding: 0 6px;"
                           "%3"
                           "}"
                           "QGroupBox#changelogCard QLabel {"
                           " font-weight: normal;"
                           " background: transparent;"
                           "}")
                .arg(deepBg, borderCol,
                     useTint ? QStringLiteral(" color: %1;").arg(secAccent.name()) : QString()));

        auto *secLayout = new QVBoxLayout(secBox);
        secLayout->setContentsMargins(12, 8, 12, 12);
        secLayout->setSpacing(8);

        const QString innerDivColor = borderCol;

        for (int i = 0; i < sec.blocks.size(); ++i) {
            if (i > 0 && !sec.blocks.at(i).isCode && !sec.blocks.at(i - 1).isCode) {
                secLayout->addWidget(makeDivider(secBox, innerDivColor));
            }
            const ChangelogBlock &blk = sec.blocks.at(i);
            if (blk.isCode) {
                auto *codeLbl = new QLabel(blk.text, secBox);
                codeLbl->setFont(codeFont);
                codeLbl->setWordWrap(true);
                codeLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
                codeLbl->setStyleSheet(
                    QStringLiteral("background-color: %1; border: 1px solid %2;"
                                   " border-radius: 4px; padding: 6px 8px;")
                        .arg(codeBg, borderCol));
                secLayout->addWidget(codeLbl);
                continue;
            }

            QString html = formatInlineMarkdown(blk.text);
            for (const QString &sub : blk.subItems) {
                html += QStringLiteral("<br>&nbsp;&nbsp;<span style=\"color:%1;\">•</span> %2")
                            .arg(mutedCol, formatInlineMarkdown(sub));
            }
            auto *itemLbl = new QLabel(html, secBox);
            itemLbl->setTextFormat(Qt::RichText);
            itemLbl->setWordWrap(true);
            itemLbl->setOpenExternalLinks(false);
            itemLbl->setTextInteractionFlags(Qt::TextBrowserInteraction);
            connect(itemLbl, &QLabel::linkActivated, this, [this](const QString &href) {
                if (!href.isEmpty()) {
                    openExternalUrl(href);
                }
            });
            secLayout->addWidget(itemLbl);
        }

        contentLayout->addWidget(secBox);
    }

    contentLayout->addStretch(1);

    // ---- Update details banner (blue KMessageWidget matching resultBanner style) ----
    QString howText;
    if (env.mode == UpdateInstallMode::AppImage) {
        howText = tr("Nexoid will download %1 (%2), verify its SHA-256 checksum, atomically replace the current AppImage, and restart.")
                      .arg(info.appImageName.isEmpty() ? QStringLiteral("AppImage") : info.appImageName,
                           info.appImageSize > 0 ? formatSize(info.appImageSize) : tr("AppImage"));
    } else if (env.mode == UpdateInstallMode::SourceBuild) {
        howText = env.requiresSudo
            ? tr("Nexoid will pull %1 from GitHub in %2, compile Release, run all unit tests (CTest), install to %3 (sudo required), and restart.")
                  .arg(info.latestTag, displayHomePath(env.sourceRepoDir), env.installPrefix)
            : tr("Nexoid will pull %1 from GitHub in %2, compile Release, run all unit tests (CTest), install to %3, and restart.")
                  .arg(info.latestTag, displayHomePath(env.sourceRepoDir), env.installPrefix);
    } else {
        howText = tr("No local git repository or AppImage path was detected. Open the GitHub Release page to download or rebuild %1.")
                      .arg(info.latestTag);
    }

    auto *howBanner = new KMessageWidget(&dialog);
    howBanner->setMessageType(KMessageWidget::Information);
    howBanner->setWordWrap(true);
    howBanner->setCloseButtonVisible(false);
    howBanner->setText(howText);
    layout->addWidget(howBanner);

    // ---- Live progress & result area (pinned above footer buttons) ----
    auto *statusLbl = new QLabel(&dialog);
    statusLbl->setWordWrap(true);
    statusLbl->setStyleSheet(QStringLiteral("color: %1;").arg(accent.name()));
    statusLbl->hide();
    layout->addWidget(statusLbl);

    auto *resultBanner = new KMessageWidget(&dialog);
    resultBanner->setWordWrap(true);
    resultBanner->setCloseButtonVisible(false);
    resultBanner->hide();
    layout->addWidget(resultBanner);

    auto *progressWrap = new QWidget(&dialog);
    auto *progressRow = new QHBoxLayout(progressWrap);
    progressRow->setContentsMargins(0, 2, 0, 2);
    progressRow->setSpacing(10);

    auto *progressBar = new QProgressBar(progressWrap);
    progressBar->setRange(0, 100);
    progressBar->setValue(0);
    progressBar->setTextVisible(false);
    progressBar->setFixedHeight(8);
    progressBar->setStyleSheet(
        QStringLiteral("QProgressBar {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 4px;"
                       "}"
                       "QProgressBar::chunk {"
                       " background-color: %3;"
                       " border-radius: 3px;"
                       "}")
            .arg(deepBg, borderCol, accent.name()));
    progressRow->addWidget(progressBar, 1, Qt::AlignVCenter);

    auto *progressPctLbl = new QLabel(QStringLiteral("0%"), progressWrap);
    QFont pctFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    pctFont.setPointSize(9);
    progressPctLbl->setFont(pctFont);
    progressPctLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    progressPctLbl->setMinimumWidth(36);
    progressPctLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    progressRow->addWidget(progressPctLbl, 0, Qt::AlignVCenter);

    progressWrap->hide();
    layout->addWidget(progressWrap);

    layout->addWidget(makeDivider(&dialog));

    // Footer buttons
    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->setSpacing(8);

    auto *openPageBtn = new QPushButton(
        m_browserIcon.isNull() ? QIcon::fromTheme(QStringLiteral("internet-web-browser")) : m_browserIcon,
        tr("Open Release Page"),
        &dialog);
    openPageBtn->setIconSize(QSize(16, 16));
    openPageBtn->setMinimumHeight(30);
    openPageBtn->setEnabled(!info.htmlUrl.isEmpty());
    connect(openPageBtn, &QPushButton::clicked, &dialog, [this, url = info.htmlUrl]() {
        openExternalUrl(url);
    });
    btnRow->addWidget(openPageBtn);

    btnRow->addStretch(1);

    const bool canAutoUpdate =
        (env.mode == UpdateInstallMode::AppImage && !info.appImageUrl.isEmpty() && !info.sha256Url.isEmpty())
        || (env.mode == UpdateInstallMode::SourceBuild);

    auto *closeBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-close")), tr("Later"), &dialog);
    closeBtn->setIconSize(QSize(16, 16));
    closeBtn->setMinimumHeight(30);
    if (!canAutoUpdate) {
        closeBtn->setDefault(true);
    }
    connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    btnRow->addWidget(closeBtn);

    auto *updateBtn = new QPushButton(
        QIcon::fromTheme(QStringLiteral("view-refresh")),
        env.mode == UpdateInstallMode::AppImage ? tr("Download && Update") : tr("Build && Update"),
        &dialog);
    updateBtn->setIconSize(QSize(16, 16));
    updateBtn->setMinimumHeight(30);
    updateBtn->setVisible(canAutoUpdate);
    updateBtn->setDefault(canAutoUpdate);
    btnRow->addWidget(updateBtn);

    auto *restartBtn = new QPushButton(
        QIcon::fromTheme(QStringLiteral("view-refresh")),
        tr("Restart Now"),
        &dialog);
    restartBtn->setIconSize(QSize(16, 16));
    restartBtn->setMinimumHeight(30);
    restartBtn->hide();
    btnRow->addWidget(restartBtn);
    layout->addLayout(btnRow);

    // ---- Dynamic dialog height: fit the actual changelog + live status/result banners ----
    auto refitDialogHeight = std::make_shared<std::function<void()>>();
    *refitDialogHeight = [&dialog, layout, scrollArea, scrollContent, contentLayout, targetWidth, maxAvailHeight]() {
        const QMargins layoutMargins = layout->contentsMargins();
        const QMargins contentMargins = contentLayout->contentsMargins();
        const int pinnedWidth = qMax(320, targetWidth - layoutMargins.left() - layoutMargins.right());
        const int scrollBarReserve = 9;
        const int contentWidth = qMax(320, pinnedWidth - contentMargins.left() - contentMargins.right()
                                               - scrollBarReserve);

        scrollContent->resize(contentWidth, scrollContent->height());
        contentLayout->invalidate();
        contentLayout->activate();
        const int changelogHeight =
            qMax(64, (contentLayout->hasHeightForWidth()
                          ? contentLayout->totalHeightForWidth(contentWidth)
                          : contentLayout->sizeHint().height())
                         + 8);

        layout->invalidate();
        layout->activate();

        int pinnedItemsHeight = 0;
        int visibleTopLevelItems = 0;
        for (int i = 0; i < layout->count(); ++i) {
            QLayoutItem *item = layout->itemAt(i);
            if (QWidget *w = item->widget()) {
                if (w->isHidden()) {
                    continue;
                }
                ++visibleTopLevelItems;
                if (w != scrollArea) {
                    w->ensurePolished();
                    if (QLayout *wl = w->layout()) {
                        wl->invalidate();
                        wl->activate();
                    }
                    int h = w->hasHeightForWidth() ? w->heightForWidth(pinnedWidth) : -1;
                    if (h <= 0) {
                        h = w->sizeHint().height();
                    }
                    if (h <= 0) {
                        h = w->minimumSizeHint().height();
                    }
                    pinnedItemsHeight += h;
                }
            } else if (QLayout *l = item->layout()) {
                ++visibleTopLevelItems;
                int h = l->hasHeightForWidth() ? l->heightForWidth(pinnedWidth) : -1;
                if (h <= 0) {
                    h = l->sizeHint().height();
                }
                pinnedItemsHeight += h;
            }
        }
        const int spacingHeight = layout->spacing() * qMax(0, visibleTopLevelItems - 1);
        const int chromeHeight = layoutMargins.top() + layoutMargins.bottom()
                                 + pinnedItemsHeight + spacingHeight;
        const int maxDialogHeight = qMax(430, maxAvailHeight);
        const int maxScrollHeight = qMax(96, maxDialogHeight - chromeHeight);
        const int fittedScrollHeight = qMin(changelogHeight, maxScrollHeight);
        int dialogHeight = chromeHeight + fittedScrollHeight;
        dialogHeight = qMin(dialogHeight, maxDialogHeight);
        dialogHeight = qMax(dialogHeight, qMin(360, maxDialogHeight));

        dialog.setFixedSize(targetWidth, dialogHeight);
    };

    auto scheduleRefit = [refitDialogHeight, &dialog]() {
        (*refitDialogHeight)();
        QTimer::singleShot(0, &dialog, [refitDialogHeight]() {
            (*refitDialogHeight)();
        });
    };

    auto relaunchTarget = std::make_shared<QString>();
    bool relaunchIsAppImage = (env.mode == UpdateInstallMode::AppImage);

    connect(restartBtn, &QPushButton::clicked, &dialog, [&, relaunchTarget]() {
        if (m_beforeRelaunch) {
            m_beforeRelaunch();
        }
        if (SelfUpdateEngine::relaunchApplication(*relaunchTarget, relaunchIsAppImage)) {
            dialog.accept();
            QCoreApplication::quit();
        } else {
            if (m_afterRelaunchFailed) {
                m_afterRelaunchFailed();
            }
            statusLbl->hide();
            resultBanner->setMessageType(KMessageWidget::Error);
            resultBanner->setText(tr("Could not relaunch automatically. Please reopen Nexoid manually."));
            resultBanner->show();
            scheduleRefit();
            UiSound::play(UiSound::Cue::Failure);
        }
    });

    connect(updateBtn, &QPushButton::clicked, &dialog, [&, relaunchTarget]() {
        if (m_updateApplyBusy) {
            return;
        }

        QString sudoPassword;
        if (env.mode == UpdateInstallMode::SourceBuild && env.requiresSudo) {
            if (!promptSudoPasswordForAction(
                    tr("to install Nexoid %1 to %2").arg(info.latestTag, env.installPrefix),
                    &sudoPassword)) {
                return;
            }
        }

        m_updateApplyBusy = true;
        updateBtn->setEnabled(false);
        closeBtn->setEnabled(false);
        resultBanner->hide();
        statusLbl->setStyleSheet(QStringLiteral("color: %1;").arg(m_infoColor.name()));
        statusLbl->setText(tr("Starting update to %1…").arg(info.latestTag));
        statusLbl->show();
        progressBar->setValue(0);
        progressPctLbl->setText(QStringLiteral("0%"));
        progressWrap->show();
        scheduleRefit();

        appendLog(QStringLiteral(""));
        appendLog(tr("[%1] Updating Nexoid to %2…")
                      .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")), info.latestTag));

        QPointer<MainWindow> winGuard(this);
        QPointer<QDialog> guard(&dialog);
        QThread *worker = QThread::create([winGuard, guard, env, info, sudoPassword = std::move(sudoPassword), statusLbl, resultBanner, progressBar, progressPctLbl, updateBtn, restartBtn, closeBtn, refitDialogHeight, relaunchTarget]() mutable {
            auto onProgress = [winGuard, guard, statusLbl, progressBar, progressPctLbl, refitDialogHeight](int pct, const QString &stage) {
                QMetaObject::invokeMethod(
                    winGuard,
                    [guard, statusLbl, progressBar, progressPctLbl, refitDialogHeight, pct, stage]() {
                        if (!guard) {
                            return;
                        }
                        progressBar->setValue(pct);
                        progressPctLbl->setText(QStringLiteral("%1%").arg(pct));
                        statusLbl->setText(stage);
                        (*refitDialogHeight)();
                    },
                    Qt::QueuedConnection);
            };

            const UpdateApplyResult res = (env.mode == UpdateInstallMode::AppImage)
                ? SelfUpdateEngine::applyAppImageUpdate(env, info, onProgress)
                : SelfUpdateEngine::applySourceBuildUpdate(env, info, sudoPassword, onProgress);
            sudoPassword.fill(QChar::Null);

            QMetaObject::invokeMethod(
                winGuard,
                [winGuard, guard, res, info, statusLbl, resultBanner, progressBar, progressPctLbl, updateBtn, restartBtn, closeBtn, refitDialogHeight, relaunchTarget]() {
                    if (!winGuard) {
                        return;
                    }
                    winGuard->m_updateApplyBusy = false;
                    for (const QString &line : res.logLines) {
                        winGuard->appendLog(line);
                    }

                    if (!guard) {
                        return;
                    }

                    closeBtn->setEnabled(true);
                    statusLbl->hide();
                    if (res.success) {
                        winGuard->appendLog(MainWindow::tr("  Summary: %1").arg(res.summary));
                        *relaunchTarget = res.relaunchExecutable;
                        progressBar->setValue(100);
                        progressPctLbl->setText(QStringLiteral("100%"));
                        const QString unifiedText = !res.summary.isEmpty()
                            ? MainWindow::tr("%1. Click Restart Now to launch the new version.").arg(res.summary)
                            : MainWindow::tr("Nexoid %1 installed successfully! Click Restart Now to launch the new version.")
                                  .arg(info.latestTag);
                        resultBanner->setMessageType(KMessageWidget::Positive);
                        resultBanner->setText(unifiedText);
                        resultBanner->show();
                        updateBtn->hide();
                        restartBtn->show();
                        restartBtn->setDefault(true);
                        closeBtn->setText(MainWindow::tr("Close"));
                        (*refitDialogHeight)();
                        QTimer::singleShot(0, guard.data(), [refitDialogHeight]() {
                            (*refitDialogHeight)();
                        });
                        UiSound::play(UiSound::Cue::Success);
                    } else {
                        winGuard->appendLog(MainWindow::tr("  ERROR: %1").arg(res.error));
                        resultBanner->setMessageType(KMessageWidget::Error);
                        resultBanner->setText(MainWindow::tr("Update failed: %1").arg(res.error));
                        resultBanner->show();
                        updateBtn->setEnabled(true);
                        (*refitDialogHeight)();
                        QTimer::singleShot(0, guard.data(), [refitDialogHeight]() {
                            (*refitDialogHeight)();
                        });
                        UiSound::play(UiSound::Cue::Failure);
                    }
                },
                Qt::QueuedConnection);
        });
        trackWorkerThread(worker);
        worker->start();
        sudoPassword.fill(QChar::Null);
    });

    scheduleRefit();

    UiSound::play(UiSound::Cue::Information);
    dialog.exec();
}

void MainWindow::notify(const QString &title, const QString &body)
{
    // Use Persistent so Plasma does not auto-expire the popup into Notification History
    // (CloseReason::Expired). Instead, our 5.5 s timer explicitly calls close(), sending
    // D-Bus CloseNotification (CloseReason::Revoked) to remove it completely from both
    // the desktop popup and Plasma's Notification History tray.
    auto *notif = new KNotification(QStringLiteral("nexoidFinished"),
                                    KNotification::Persistent,
                                    this);
    notif->setTitle(title);
    notif->setText(body);
    notif->setIconName(QStringLiteral("nexoid-brand"));
    notif->setHint(QStringLiteral("transient"), true);
    notif->setAutoDelete(true);
    QPointer<KNotification> guard(notif);
    QTimer::singleShot(5500, this, [guard]() {
        if (guard) {
            guard->close();
        }
    });
    notif->sendEvent();
}

QString MainWindow::formatSize(qint64 bytes)
{
    return XbpsRepoEngine::formatByteSize(bytes);
}

QString MainWindow::displayHomePath(const QString &absolutePath)
{
    const QString home = QDir::homePath();
    if (absolutePath == home) {
        return QStringLiteral("~");
    }
    if (absolutePath.startsWith(home + QLatin1Char('/'))) {
        return QStringLiteral("~") + absolutePath.mid(home.size());
    }
    return absolutePath;
}

QString MainWindow::binaryLocationTarget(const DesktopAppInfo &app)
{
    if (app.origin == AppOrigin::Hosted && !app.hostedInstallDir.isEmpty() && QFileInfo::exists(app.hostedInstallDir)) {
        return QDir::cleanPath(app.hostedInstallDir);
    }
    if (app.origin == AppOrigin::Flatpak && !app.flatpakId.isEmpty()) {
        const QString base = app.flatpakIsSystem
            ? QStringLiteral("/var/lib/flatpak/app/") + app.flatpakId
            : (QDir::homePath() + QStringLiteral("/.local/share/flatpak/app/") + app.flatpakId);
        const QStringList candidates = {
            base + QStringLiteral("/current/active/files/bin"),
            base + QStringLiteral("/current/active/files"),
            base,
        };
        for (const QString &cand : candidates) {
            if (QFileInfo::exists(cand)) {
                return QDir::cleanPath(cand);
            }
        }
        return {};
    }

    if (!app.resolvedBinaryPath.isEmpty() && QFileInfo::exists(app.resolvedBinaryPath)) {
        return QDir::cleanPath(app.resolvedBinaryPath);
    }
    return {};
}

bool MainWindow::isTextFile(const QString &path)
{
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile() || fi.isSymLink()) {
        return false;
    }
    const QString low = fi.fileName().toLower();
    if (low.endsWith(QStringLiteral(".db"))
        || low.endsWith(QStringLiteral(".sqlite"))
        || low.endsWith(QStringLiteral(".sqlite3"))
        || low.endsWith(QStringLiteral(".kwl"))
        || low.endsWith(QStringLiteral(".salt"))
        || low.endsWith(QStringLiteral(".bin"))
        || low.endsWith(QStringLiteral(".png"))
        || low.endsWith(QStringLiteral(".jpg"))
        || low.endsWith(QStringLiteral(".ogg"))
        || low.endsWith(QStringLiteral(".zst"))
        || low.endsWith(QStringLiteral(".gz"))) {
        return false;
    }

    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray sample = f.read(4096);
    if (sample.isEmpty()) {
        const QMimeType mime = QMimeDatabase().mimeTypeForFile(fi);
        return mime.inherits(QStringLiteral("text/plain"))
               || low.endsWith(QStringLiteral("rc"))
               || low.endsWith(QStringLiteral(".conf"))
               || low.endsWith(QStringLiteral(".ini"))
               || low.endsWith(QStringLiteral(".json"))
               || low.endsWith(QStringLiteral(".jsonc"))
               || low.endsWith(QStringLiteral(".xml"))
               || low.endsWith(QStringLiteral(".toml"))
               || low.endsWith(QStringLiteral(".cfg"))
               || low.endsWith(QStringLiteral(".log"))
               || low.endsWith(QStringLiteral(".txt"));
    }

    int nonPrintable = 0;
    for (int i = 0; i < sample.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(sample.at(i));
        if (c == 0) {
            return false;
        }
        if (c < 0x09 || (c > 0x0d && c < 0x20)) {
            ++nonPrintable;
        }
    }
    return nonPrintable * 10 <= sample.size();
}

void MainWindow::showWelcomeDialog()
{
    if (m_welcomeShown) {
        return;
    }

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QColor accentColor = m_brandAccent;

    if (m_activeTopDialog) {
        m_activeTopDialog->reject();
    }

    QDialog dialog(this);
    m_activeTopDialog = &dialog;
    configureFixedDialogChrome(dialog);
    dialog.setWindowIcon(windowIcon());
    int dialogWidth = 0;
    auto *layout = setupConfirmDialog(dialog, dialogWidth);

    // ---- Welcome brand header ----
    auto *headerFrame = new QFrame(&dialog);
    headerFrame->setObjectName(QStringLiteral("welcomeHeader"));
    headerFrame->setStyleSheet(
        QStringLiteral("QFrame#welcomeHeader {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(cardBg, borderCol));
    auto *headerLayout = new QHBoxLayout(headerFrame);
    headerLayout->setContentsMargins(14, 12, 14, 12);
    headerLayout->setSpacing(12);

    auto *logoLabel = new QLabel(headerFrame);
    logoLabel->setFixedSize(64, 64);
    logoLabel->setAlignment(Qt::AlignCenter);
    QIcon brandIcon = QIcon::fromTheme(QStringLiteral("nexoid-brand"));
    if (brandIcon.isNull()) {
        brandIcon = windowIcon();
    }
    logoLabel->setPixmap(brandIcon.pixmap(QSize(64, 64), dialog.devicePixelRatioF()));
    headerLayout->addWidget(logoLabel, 0, Qt::AlignVCenter);

    auto *titleCol = new QVBoxLayout();
    titleCol->setContentsMargins(0, 0, 0, 0);
    titleCol->setSpacing(2);
    titleCol->addStretch();

    auto *titleRow = new QHBoxLayout();
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(8);

    auto *titleLabel = new QLabel(headerFrame);
    QFont titleFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    titleFont.setBold(true);
    titleFont.setPointSizeF((titleFont.pointSizeF() > 0 ? titleFont.pointSizeF() : 9.5) * 1.45);
    titleLabel->setFont(titleFont);
    titleLabel->setStyleSheet(QStringLiteral("background: transparent;"));
    titleRow->addWidget(titleLabel, 0, Qt::AlignVCenter);

    auto *versionPill = new QLabel(QStringLiteral("v") + QCoreApplication::applicationVersion(), headerFrame);
    QFont badgeFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    badgeFont.setBold(true);
    badgeFont.setPointSize(8);
    versionPill->setFont(badgeFont);
    versionPill->setStyleSheet(
        QStringLiteral("background-color: rgba(%1, %2, %3, 38);"
                       " color: %4;"
                       " border: 1px solid rgba(%1, %2, %3, 145);"
                       " padding: 2px 8px;"
                       " border-radius: 9px;")
            .arg(accentColor.red())
            .arg(accentColor.green())
            .arg(accentColor.blue())
            .arg(accentColor.name()));
    titleRow->addWidget(versionPill, 0, Qt::AlignVCenter);
    titleRow->addStretch();
    titleCol->addLayout(titleRow);

    auto *subtitleLabel = new QLabel(headerFrame);
    QFont subFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    subFont.setPointSize(9);
    subtitleLabel->setFont(subFont);
    subtitleLabel->setWordWrap(true);
    subtitleLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    titleCol->addWidget(subtitleLabel);
    titleCol->addStretch();

    headerLayout->addLayout(titleCol, 1);
    layout->addWidget(headerFrame);

    const QString cardStyle =
        QStringLiteral("QGroupBox#welcomeCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px;"
                       " margin-top: 10px;"
                       " padding-top: 8px;"
                       " font-weight: 600;"
                       "}"
                       "QGroupBox#welcomeCard::title {"
                       " subcontrol-origin: margin;"
                       " subcontrol-position: top left;"
                       " left: 12px;"
                       " padding: 0 6px;"
                       "}"
                       "QGroupBox#welcomeCard QLabel {"
                       " font-weight: normal;"
                       " background: transparent;"
                       "}")
            .arg(cardBg, borderCol);

    // ---- What is Nexoid card ----
    auto *aboutBox = new QGroupBox(&dialog);
    aboutBox->setObjectName(QStringLiteral("welcomeCard"));
    aboutBox->setStyleSheet(cardStyle);
    auto *aboutLayout = new QVBoxLayout(aboutBox);
    aboutLayout->setContentsMargins(12, 8, 12, 12);
    aboutLayout->setSpacing(8);

    auto *introLabel = new QLabel(aboutBox);
    introLabel->setWordWrap(true);
    aboutLayout->addWidget(introLabel);

    auto *highlightsLabel = new QLabel(aboutBox);
    highlightsLabel->setTextFormat(Qt::RichText);
    highlightsLabel->setWordWrap(true);
    aboutLayout->addWidget(highlightsLabel);

    layout->addWidget(aboutBox);

    // ---- Language card ----
    auto *langBox = new QGroupBox(&dialog);
    langBox->setObjectName(QStringLiteral("welcomeCard"));
    langBox->setStyleSheet(cardStyle);
    auto *langBoxLayout = new QHBoxLayout(langBox);
    langBoxLayout->setContentsMargins(12, 8, 12, 12);
    langBoxLayout->setSpacing(12);

    auto *langLabel = new QLabel(langBox);
    langBoxLayout->addWidget(langLabel, 1, Qt::AlignVCenter);

    auto *langCombo = new QComboBox(langBox);
    langCombo->addItem(QIcon::fromTheme(QStringLiteral("preferences-desktop-locale")),
                       QStringLiteral("English (US)"),
                       QStringLiteral("en_US"));
    langCombo->addItem(QIcon::fromTheme(QStringLiteral("preferences-desktop-locale")),
                       QStringLiteral("Español (España)"),
                       QStringLiteral("es_ES"));
    langCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    langCombo->setMinimumWidth(180);
    langCombo->setFixedHeight(32);
    langCombo->setFocusPolicy(Qt::NoFocus);
    const int langIdx = langCombo->findData(m_language);
    if (langIdx >= 0) {
        langCombo->setCurrentIndex(langIdx);
    }
    langBoxLayout->addWidget(langCombo, 0, Qt::AlignVCenter);

    layout->addWidget(langBox);

    // ---- Action buttons ----
    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->setSpacing(8);

    auto *openSettingsBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("configure")), QString(), &dialog);
    openSettingsBtn->setIconSize(QSize(16, 16));
    openSettingsBtn->setMinimumHeight(30);
    btnRow->addWidget(openSettingsBtn);

    btnRow->addStretch(1);

    auto *startBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-ok-apply")), QString(), &dialog);
    startBtn->setIconSize(QSize(16, 16));
    startBtn->setMinimumHeight(30);
    startBtn->setDefault(true);
    btnRow->addWidget(startBtn);

    layout->addLayout(btnRow);

    const int kCardTextW = dialogWidth - 32 - 26;
    auto fixHeight = [](QLabel *lbl, int width) {
        fixWrappedLabelHeight(lbl, width);
    };

    auto retranslateWelcome = [&]() {
        dialog.setWindowTitle(tr("Welcome to Nexoid"));
        titleLabel->setText(
            tr("Welcome to Nexoid"));
        subtitleLabel->setText(tr("Multi-purpose tool for Void Linux with KDE Plasma"));
        aboutBox->setTitle(tr("What is Nexoid?"));
        introLabel->setText(
            tr("Nexoid is a native Qt 6 / KDE Plasma multi-purpose tool for Void Linux. Inspect and clean installed apps, manage XBPS packages, isolated AppImages, and runit services, remove orphan leftovers, run full Void Linux + KDE system maintenance, and keep everything up to date from one place."));
        fixHeight(introLabel, kCardTextW);
        highlightsLabel->setText(
            QStringLiteral("<b>• %1:</b> %2<br><b>• %3:</b> %4<br><b>• %5:</b> %6")
                .arg(tr("Applications").toHtmlEscaped(),
                     tr("Inspect, reset, or uninstall installed apps, manage Void Linux XBPS packages with 3-phase security checks, and install isolated AppImages.").toHtmlEscaped(),
                     tr("Cleanup").toHtmlEscaped(),
                     tr("Run Void Linux + KDE health audits, safe/deep cleanups, Quick Updates with dynamic kernel initramfs selection, and clean orphan leftovers.").toHtmlEscaped(),
                     tr("System").toHtmlEscaped(),
                     tr("Manage Void Linux runit services in /etc/sv and /var/service with live /proc telemetry, conflict guards, socklog logs, and Session Log.").toHtmlEscaped()));
        fixHeight(highlightsLabel, kCardTextW);
        langBox->setTitle(tr("Language"));
        langLabel->setText(tr("Interface language"));
        langCombo->setToolTip(tr("Interface language"));
        openSettingsBtn->setText(tr("Open Settings"));
        startBtn->setText(tr("Get Started"));
        fitDialogToContent(dialog, dialogWidth);
    };
    retranslateWelcome();

    bool launchSettingsAfter = false;
    connect(openSettingsBtn, &QPushButton::clicked, &dialog, [&]() {
        launchSettingsAfter = true;
        dialog.accept();
    });
    connect(startBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    connect(langCombo, &QComboBox::currentIndexChanged, &dialog, [&](int index) {
        if (index < 0) {
            return;
        }
        const QString code = langCombo->itemData(index).toString();
        if (code.isEmpty() || code == m_language) {
            return;
        }
        applyLanguage(code, true);
        retranslateWelcome();
        const QString keepId = currentApp() ? currentApp()->desktopId : QString();
        rescanAll(keepId, false);
    });

    if (!m_muteUiSounds
        && QGuiApplication::platformName() != QLatin1String("offscreen")
        && (!qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") || !qEnvironmentVariableIsEmpty("DISPLAY"))) {
        // Trigger after the Qt event loop is running and the window/dialog has mapped so
        // PipeWire/paplay wakes a suspended sink reliably without racing startup initialization.
        QTimer::singleShot(120, this, []() {
            UiSound::play(UiSound::Cue::Login);
        });
    }

    dialog.exec();

    m_welcomeShown = true;
    savePreferences();

    if (launchSettingsAfter) {
        onSettings();
    }
}

void MainWindow::onSettings()
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString mutedCol = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QColor redCol = m_critColor;
    const QString redText = dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d");

    const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);

    if (m_activeTopDialog) {
        m_activeTopDialog->reject();
    }

    QDialog dialog(this);
    m_activeTopDialog = &dialog;
    configureFixedDialogChrome(dialog);
    dialog.setWindowIcon(windowIcon());
    int maxAvailWidth = 1040;
    int maxAvailHeight = 820;
    if (QScreen *scr = screen()) {
        maxAvailWidth = static_cast<int>(scr->availableGeometry().width() * 0.88);
        maxAvailHeight = static_cast<int>(scr->availableGeometry().height() * 0.86);
    }
    const int targetWidth = qMin(860, qMax(640, maxAvailWidth));
    const int targetHeight = qMin(720, qMax(540, maxAvailHeight));
    dialog.setFixedSize(targetWidth, targetHeight);

    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);

    auto *scrollArea = new QScrollArea(&dialog);
    scrollArea->setObjectName(QStringLiteral("settingsScrollArea"));
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setWidgetResizable(true);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scrollArea->setStyleSheet(buildTransparentScrollAreaCss(QStringLiteral("settingsScrollArea"), accent));

    auto *scrollContent = new QWidget(scrollArea);
    auto *contentLayout = new QVBoxLayout(scrollContent);
    contentLayout->setContentsMargins(2, 0, 6, 2);
    contentLayout->setSpacing(12);
    scrollArea->setWidget(scrollContent);
    layout->addWidget(scrollArea, 1);

    const QString cardStyle =
        QStringLiteral("QGroupBox#settingsCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px;"
                       " margin-top: 10px;"
                       " padding-top: 8px;"
                       " font-weight: 600;"
                       "}"
                       "QGroupBox#settingsCard::title {"
                       " subcontrol-origin: margin;"
                       " subcontrol-position: top left;"
                       " left: 12px;"
                       " padding: 0 6px;"
                       "}"
                       "QGroupBox#settingsCard QCheckBox, QGroupBox#settingsCard QLabel {"
                       " font-weight: normal;"
                       " background: transparent;"
                       "}"
                       "QGroupBox#settingsCard QLabel:disabled {"
                       " color: %3;"
                       "}")
            .arg(cardBg, borderCol, mutedCol);

    QFont hintFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    hintFont.setPointSize(9);

    // ---- General card (Language + Automatic refresh & analysis) ----
    auto *generalBox = new QGroupBox(scrollContent);
    generalBox->setObjectName(QStringLiteral("settingsCard"));
    generalBox->setStyleSheet(cardStyle);
    auto *generalLayout = new QVBoxLayout(generalBox);
    generalLayout->setContentsMargins(14, 10, 14, 12);
    generalLayout->setSpacing(10);

    auto *langRow = new QHBoxLayout();
    langRow->setContentsMargins(0, 0, 0, 0);
    langRow->setSpacing(12);

    auto *langLabel = new QLabel(generalBox);
    langRow->addWidget(langLabel, 1, Qt::AlignVCenter);

    auto *langCombo = new QComboBox(generalBox);
    langCombo->addItem(QIcon::fromTheme(QStringLiteral("preferences-desktop-locale")),
                       QStringLiteral("English (US)"),
                       QStringLiteral("en_US"));
    langCombo->addItem(QIcon::fromTheme(QStringLiteral("preferences-desktop-locale")),
                       QStringLiteral("Español (España)"),
                       QStringLiteral("es_ES"));
    langCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    langCombo->setMinimumWidth(180);
    langCombo->setFixedHeight(32);
    langCombo->setFocusPolicy(Qt::NoFocus);
    const int langIdx = langCombo->findData(m_language);
    if (langIdx >= 0) {
        langCombo->setCurrentIndex(langIdx);
    }
    langRow->addWidget(langCombo, 0, Qt::AlignVCenter);
    generalLayout->addLayout(langRow);

    auto *generalDivider = new QFrame(generalBox);
    generalDivider->setFrameShape(QFrame::NoFrame);
    generalDivider->setFixedHeight(1);
    generalDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    generalLayout->addWidget(generalDivider);

    auto *autoRefreshCheck = new QCheckBox(generalBox);
    autoRefreshCheck->setChecked(m_autoRefreshEnabled);

    // Measure exact Breeze checkbox text X-offset so every hint & nested control aligns to the pixel.
    autoRefreshCheck->ensurePolished();
    QStyleOptionButton cbMeasureOpt;
    cbMeasureOpt.initFrom(autoRefreshCheck);
    const int checkIndent = qBound(
        20,
        autoRefreshCheck->style()->subElementRect(QStyle::SE_CheckBoxContents, &cbMeasureOpt, autoRefreshCheck).left(),
        36);

    auto addSettingPair = [](QVBoxLayout *parentLayout, QWidget *primary, QLabel *hint) {
        auto *pair = new QVBoxLayout();
        pair->setContentsMargins(0, 0, 0, 0);
        pair->setSpacing(4);
        pair->addWidget(primary);
        pair->addWidget(hint);
        parentLayout->addLayout(pair);
    };

    auto *autoRefreshHint = new QLabel(generalBox);
    autoRefreshHint->setFont(hintFont);
    autoRefreshHint->setWordWrap(true);
    autoRefreshHint->setContentsMargins(checkIndent, 0, 0, 0);
    autoRefreshHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));

    auto *intervalRow = new QHBoxLayout();
    intervalRow->setContentsMargins(checkIndent, 4, 0, 0);
    intervalRow->setSpacing(8);

    auto *intervalLabel = new QLabel(generalBox);
    intervalRow->addWidget(intervalLabel, 0, Qt::AlignVCenter);

    const bool useMinutes = (m_autoRefreshIntervalSec >= 60 && m_autoRefreshIntervalSec % 60 == 0);
    auto *intervalSpin = new QSpinBox(generalBox);
    intervalSpin->setFixedHeight(30);
    intervalSpin->setMinimumWidth(84);
    intervalSpin->setRange(useMinutes ? 1 : 5, useMinutes ? 60 : 3600);
    intervalSpin->setSingleStep(useMinutes ? 1 : 5);
    intervalSpin->setValue(useMinutes ? (m_autoRefreshIntervalSec / 60) : m_autoRefreshIntervalSec);
    intervalRow->addWidget(intervalSpin, 0, Qt::AlignVCenter);

    auto *intervalUnitCombo = new QComboBox(generalBox);
    intervalUnitCombo->addItem(QString(), QStringLiteral("sec"));
    intervalUnitCombo->addItem(QString(), QStringLiteral("min"));
    intervalUnitCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    intervalUnitCombo->setFixedHeight(30);
    intervalUnitCombo->setMinimumWidth(112);
    intervalUnitCombo->setFocusPolicy(Qt::NoFocus);
    intervalUnitCombo->setCurrentIndex(useMinutes ? 1 : 0);
    intervalRow->addWidget(intervalUnitCombo, 0, Qt::AlignVCenter);
    intervalRow->addStretch(1);

    auto syncIntervalEnabled = [&](bool enabled) {
        intervalLabel->setEnabled(enabled);
        intervalSpin->setEnabled(enabled);
        intervalUnitCombo->setEnabled(enabled);
    };
    syncIntervalEnabled(m_autoRefreshEnabled);

    auto *autoRefreshGroup = new QVBoxLayout();
    autoRefreshGroup->setContentsMargins(0, 0, 0, 0);
    autoRefreshGroup->setSpacing(4);
    autoRefreshGroup->addWidget(autoRefreshCheck);
    autoRefreshGroup->addWidget(autoRefreshHint);
    autoRefreshGroup->addLayout(intervalRow);
    generalLayout->addLayout(autoRefreshGroup);

    auto *hoverMenuDivider = new QFrame(generalBox);
    hoverMenuDivider->setFrameShape(QFrame::NoFrame);
    hoverMenuDivider->setFixedHeight(1);
    hoverMenuDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    generalLayout->addWidget(hoverMenuDivider);

    auto *openTabMenuOnHoverCheck = new QCheckBox(generalBox);
    openTabMenuOnHoverCheck->setChecked(m_openTabMenuOnHover);

    auto *openTabMenuOnHoverHint = new QLabel(generalBox);
    openTabMenuOnHoverHint->setFont(hintFont);
    openTabMenuOnHoverHint->setWordWrap(true);
    openTabMenuOnHoverHint->setContentsMargins(checkIndent, 0, 0, 0);
    openTabMenuOnHoverHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    addSettingPair(generalLayout, openTabMenuOnHoverCheck, openTabMenuOnHoverHint);

    auto *terminalDivider = new QFrame(generalBox);
    terminalDivider->setFrameShape(QFrame::NoFrame);
    terminalDivider->setFixedHeight(1);
    terminalDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    generalLayout->addWidget(terminalDivider);

    auto *showTerminalCheck = new QCheckBox(generalBox);
    showTerminalCheck->setChecked(m_showTerminalApps);

    auto *showTerminalHint = new QLabel(generalBox);
    showTerminalHint->setFont(hintFont);
    showTerminalHint->setWordWrap(true);
    showTerminalHint->setContentsMargins(checkIndent, 0, 0, 0);
    showTerminalHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    addSettingPair(generalLayout, showTerminalCheck, showTerminalHint);

    auto *hostedDivider = new QFrame(generalBox);
    hostedDivider->setFrameShape(QFrame::NoFrame);
    hostedDivider->setFixedHeight(1);
    hostedDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    generalLayout->addWidget(hostedDivider);

    auto *hideHostedCheck = new QCheckBox(generalBox);
    hideHostedCheck->setChecked(m_hideHostedApps);

    auto *hideHostedHint = new QLabel(generalBox);
    hideHostedHint->setFont(hintFont);
    hideHostedHint->setWordWrap(true);
    hideHostedHint->setContentsMargins(checkIndent, 0, 0, 0);
    hideHostedHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    addSettingPair(generalLayout, hideHostedCheck, hideHostedHint);

    auto *xbpsFilterDivider = new QFrame(generalBox);
    xbpsFilterDivider->setFrameShape(QFrame::NoFrame);
    xbpsFilterDivider->setFixedHeight(1);
    xbpsFilterDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    generalLayout->addWidget(xbpsFilterDivider);

    auto *hideDevLibCheck = new QCheckBox(generalBox);
    hideDevLibCheck->setChecked(m_hideDevLibPackages);

    auto *hideDevLibHint = new QLabel(generalBox);
    hideDevLibHint->setFont(hintFont);
    hideDevLibHint->setWordWrap(true);
    hideDevLibHint->setContentsMargins(checkIndent, 0, 0, 0);
    hideDevLibHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    addSettingPair(generalLayout, hideDevLibCheck, hideDevLibHint);

    auto *runitFilterDivider = new QFrame(generalBox);
    runitFilterDivider->setFrameShape(QFrame::NoFrame);
    runitFilterDivider->setFixedHeight(1);
    runitFilterDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    generalLayout->addWidget(runitFilterDivider);

    auto *hideRunitTemplatesCheck = new QCheckBox(generalBox);
    hideRunitTemplatesCheck->setChecked(m_hideRunitTemplates);

    auto *hideRunitTemplatesHint = new QLabel(generalBox);
    hideRunitTemplatesHint->setFont(hintFont);
    hideRunitTemplatesHint->setWordWrap(true);
    hideRunitTemplatesHint->setContentsMargins(checkIndent, 0, 0, 0);
    hideRunitTemplatesHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    addSettingPair(generalLayout, hideRunitTemplatesCheck, hideRunitTemplatesHint);

    auto *muteSoundsDivider = new QFrame(generalBox);
    muteSoundsDivider->setFrameShape(QFrame::NoFrame);
    muteSoundsDivider->setFixedHeight(1);
    muteSoundsDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    generalLayout->addWidget(muteSoundsDivider);

    auto *muteUiSoundsCheck = new QCheckBox(generalBox);
    muteUiSoundsCheck->setChecked(m_muteUiSounds);

    auto *muteUiSoundsHint = new QLabel(generalBox);
    muteUiSoundsHint->setFont(hintFont);
    muteUiSoundsHint->setWordWrap(true);
    muteUiSoundsHint->setContentsMargins(checkIndent, 0, 0, 0);
    muteUiSoundsHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    addSettingPair(generalLayout, muteUiSoundsCheck, muteUiSoundsHint);

    auto *resetSettingsDivider = new QFrame(generalBox);
    resetSettingsDivider->setFrameShape(QFrame::NoFrame);
    resetSettingsDivider->setFixedHeight(1);
    resetSettingsDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    generalLayout->addWidget(resetSettingsDivider);

    auto *resetSettingsRow = new QHBoxLayout();
    resetSettingsRow->setContentsMargins(0, 0, 0, 0);
    resetSettingsRow->setSpacing(12);

    auto *resetSettingsTextCol = new QVBoxLayout();
    resetSettingsTextCol->setContentsMargins(0, 0, 0, 0);
    resetSettingsTextCol->setSpacing(4);

    auto *resetSettingsLabel = new QLabel(generalBox);
    resetSettingsTextCol->addWidget(resetSettingsLabel);

    auto *resetSettingsHint = new QLabel(generalBox);
    resetSettingsHint->setFont(hintFont);
    resetSettingsHint->setWordWrap(true);
    resetSettingsHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    resetSettingsTextCol->addWidget(resetSettingsHint);

    resetSettingsRow->addLayout(resetSettingsTextCol, 1);

    auto *resetSettingsBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-undo")), QString(), generalBox);
    resetSettingsBtn->setIconSize(QSize(16, 16));
    resetSettingsBtn->setMinimumHeight(28);
    resetSettingsRow->addWidget(resetSettingsBtn, 0, Qt::AlignRight | Qt::AlignVCenter);

    generalLayout->addLayout(resetSettingsRow);

    contentLayout->addWidget(generalBox);

    // ---- AppImages card (Auto-delete source .AppImage + Auto-translate descriptions) ----
    auto *appImagesBox = new QGroupBox(scrollContent);
    appImagesBox->setObjectName(QStringLiteral("settingsCard"));
    appImagesBox->setStyleSheet(cardStyle);
    auto *appImagesLayout = new QVBoxLayout(appImagesBox);
    appImagesLayout->setContentsMargins(14, 10, 14, 12);
    appImagesLayout->setSpacing(10);

    auto *autoDeleteAppImgSrcCheck = new QCheckBox(appImagesBox);
    autoDeleteAppImgSrcCheck->setChecked(m_deleteAppImageSourceByDefault);

    auto *autoDeleteAppImgSrcHint = new QLabel(appImagesBox);
    autoDeleteAppImgSrcHint->setFont(hintFont);
    autoDeleteAppImgSrcHint->setWordWrap(true);
    autoDeleteAppImgSrcHint->setContentsMargins(checkIndent, 0, 0, 0);
    autoDeleteAppImgSrcHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    addSettingPair(appImagesLayout, autoDeleteAppImgSrcCheck, autoDeleteAppImgSrcHint);

    auto *appImgDivider = new QFrame(appImagesBox);
    appImgDivider->setFrameShape(QFrame::NoFrame);
    appImgDivider->setFixedHeight(1);
    appImgDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    appImagesLayout->addWidget(appImgDivider);

    auto *autoTranslateAppImgCheck = new QCheckBox(appImagesBox);
    autoTranslateAppImgCheck->setChecked(m_autoTranslateAppImages);

    auto *autoTranslateAppImgHint = new QLabel(appImagesBox);
    autoTranslateAppImgHint->setFont(hintFont);
    autoTranslateAppImgHint->setWordWrap(true);
    autoTranslateAppImgHint->setContentsMargins(checkIndent, 0, 0, 0);
    autoTranslateAppImgHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    addSettingPair(appImagesLayout, autoTranslateAppImgCheck, autoTranslateAppImgHint);

    auto *transDbStatusLabel = new QLabel(appImagesBox);
    transDbStatusLabel->setFont(hintFont);
    transDbStatusLabel->setWordWrap(true);
    transDbStatusLabel->setContentsMargins(checkIndent, 0, 0, 0);
    transDbStatusLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    appImagesLayout->addWidget(transDbStatusLabel);

    auto refreshTransDbStatusLabel = [transDbStatusLabel]() {
        const TranslationDbStats st = TranslationEngine::databaseStats();
        if (st.entryCount > 0) {
            transDbStatusLabel->setText(
                MainWindow::tr("Local translation database: %1 cached EN ↔ ES %2 (%3) — clearable from Factory Reset Nexoid.")
                    .arg(st.entryCount)
                    .arg(st.entryCount == 1 ? MainWindow::tr("entry") : MainWindow::tr("entries"))
                    .arg(MainWindow::formatSize(st.sizeBytes)));
        } else {
            transDbStatusLabel->setText(
                MainWindow::tr("Local translation database: empty (translations are saved automatically to translations-db.json)."));
        }
    };

    contentLayout->addWidget(appImagesBox);

    // ---- Deletion card (Always permanently delete) ----
    auto *deletionBox = new QGroupBox(scrollContent);
    deletionBox->setObjectName(QStringLiteral("settingsCard"));
    deletionBox->setStyleSheet(cardStyle);
    auto *deletionLayout = new QVBoxLayout(deletionBox);
    deletionLayout->setContentsMargins(14, 10, 14, 12);
    deletionLayout->setSpacing(10);

    auto *alwaysPermCheck = new QCheckBox(deletionBox);
    alwaysPermCheck->setChecked(m_alwaysPermanentDelete);

    auto *alwaysPermHint = new QLabel(deletionBox);
    alwaysPermHint->setFont(hintFont);
    alwaysPermHint->setWordWrap(true);
    alwaysPermHint->setContentsMargins(checkIndent, 0, 0, 0);
    alwaysPermHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    addSettingPair(deletionLayout, alwaysPermCheck, alwaysPermHint);

    contentLayout->addWidget(deletionBox);

    // ---- Updates card (Automatic update check + inline status banner) ----
    auto *updatesBox = new QGroupBox(scrollContent);
    updatesBox->setObjectName(QStringLiteral("settingsCard"));
    updatesBox->setStyleSheet(cardStyle);
    auto *updatesLayout = new QVBoxLayout(updatesBox);
    updatesLayout->setContentsMargins(14, 10, 14, 12);
    updatesLayout->setSpacing(10);

    auto *updatesRow = new QHBoxLayout();
    updatesRow->setContentsMargins(0, 0, 0, 0);
    updatesRow->setSpacing(12);

    auto *updatesTextCol = new QVBoxLayout();
    updatesTextCol->setContentsMargins(0, 0, 0, 0);
    updatesTextCol->setSpacing(4);

    auto *autoUpdateCheck = new QCheckBox(updatesBox);
    autoUpdateCheck->setChecked(m_autoCheckUpdates);
    updatesTextCol->addWidget(autoUpdateCheck);

    auto *autoUpdateHint = new QLabel(updatesBox);
    autoUpdateHint->setFont(hintFont);
    autoUpdateHint->setWordWrap(true);
    autoUpdateHint->setContentsMargins(checkIndent, 0, 0, 0);
    autoUpdateHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(mutedCol));
    updatesTextCol->addWidget(autoUpdateHint);

    updatesRow->addLayout(updatesTextCol, 1);

    auto *checkNowBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("view-refresh")), QString(), updatesBox);
    checkNowBtn->setIconSize(QSize(16, 16));
    checkNowBtn->setMinimumHeight(28);
    updatesRow->addWidget(checkNowBtn, 0, Qt::AlignRight | Qt::AlignVCenter);

    updatesLayout->addLayout(updatesRow);

    auto *updateStatusWidget = new KMessageWidget(updatesBox);
    updateStatusWidget->setWordWrap(true);
    updateStatusWidget->setCloseButtonVisible(false);
    updateStatusWidget->setVisible(false);
    updatesLayout->addWidget(updateStatusWidget);

    auto *updateInlineAction = new QAction(QIcon::fromTheme(QStringLiteral("view-refresh")), QString(), &dialog);

    struct SettingsUpdateState
    {
        enum Mode { Idle, Checking, UpToDate, Available, Error } mode = Idle;
        ReleaseUpdateInfo info;
    };
    auto updateState = std::make_shared<SettingsUpdateState>();
    if (m_pendingUpdateInfo.ok && m_pendingUpdateInfo.updateAvailable) {
        updateState->mode = SettingsUpdateState::Available;
        updateState->info = m_pendingUpdateInfo;
    }

    contentLayout->addWidget(updatesBox);

    // ---- Danger Zone card (Red-highlighted: Disable confirmation dialogs) ----
    auto *dangerBox = new QGroupBox(scrollContent);
    dangerBox->setObjectName(QStringLiteral("dangerCard"));
    dangerBox->setStyleSheet(
        QStringLiteral("QGroupBox#dangerCard {"
                       " background-color: rgba(%1, %2, %3, 30);"
                       " border: 1px solid rgba(%1, %2, %3, 195);"
                       " border-radius: 6px;"
                       " margin-top: 10px;"
                       " padding-top: 8px;"
                       " font-weight: 600;"
                       "}"
                       "QGroupBox#dangerCard::title {"
                       " subcontrol-origin: margin;"
                       " subcontrol-position: top left;"
                       " left: 12px;"
                       " padding: 0 6px;"
                       " color: %4;"
                       "}"
                       "QGroupBox#dangerCard QCheckBox {"
                       " font-weight: 600;"
                       " color: %4;"
                       " background: transparent;"
                       "}"
                       "QGroupBox#dangerCard QLabel {"
                       " font-weight: normal;"
                       " background: transparent;"
                       "}")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue())
            .arg(redText));
    auto *dangerLayout = new QVBoxLayout(dangerBox);
    dangerLayout->setContentsMargins(14, 10, 14, 12);
    dangerLayout->setSpacing(10);

    auto addDangerPair = [](QVBoxLayout *parentLayout, QHBoxLayout *headerRow, QLabel *hint) {
        auto *pair = new QVBoxLayout();
        pair->setContentsMargins(0, 0, 0, 0);
        pair->setSpacing(4);
        pair->addLayout(headerRow);
        pair->addWidget(hint);
        parentLayout->addLayout(pair);
    };

    auto *dangerCheckRow = new QHBoxLayout();
    dangerCheckRow->setContentsMargins(0, 0, 0, 0);
    dangerCheckRow->setSpacing(8);

    auto *dangerIcon = new QLabel(dangerBox);
    dangerIcon->setFixedSize(20, 20);
    dangerIcon->setAlignment(Qt::AlignCenter);
    dangerIcon->setPixmap(QIcon::fromTheme(QStringLiteral("dialog-warning"))
                              .pixmap(QSize(20, 20), dialog.devicePixelRatioF()));
    dangerCheckRow->addWidget(dangerIcon, 0, Qt::AlignVCenter);

    auto *skipConfirmCheck = new QCheckBox(dangerBox);
    skipConfirmCheck->setChecked(m_skipConfirmDialogs);
    dangerCheckRow->addWidget(skipConfirmCheck, 1, Qt::AlignVCenter);

    const int dangerCheckIndent = 28 + checkIndent;

    auto *skipConfirmHint = new QLabel(dangerBox);
    skipConfirmHint->setFont(hintFont);
    skipConfirmHint->setWordWrap(true);
    skipConfirmHint->setContentsMargins(dangerCheckIndent, 0, 0, 0);
    skipConfirmHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(redText));
    addDangerPair(dangerLayout, dangerCheckRow, skipConfirmHint);

    auto *dangerDivider = new QFrame(dangerBox);
    dangerDivider->setFrameShape(QFrame::NoFrame);
    dangerDivider->setFixedHeight(1);
    dangerDivider->setStyleSheet(
        QStringLiteral("background-color: rgba(%1, %2, %3, 95); border: none;")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue()));
    dangerLayout->addWidget(dangerDivider);

    auto *dangerSysRow = new QHBoxLayout();
    dangerSysRow->setContentsMargins(0, 0, 0, 0);
    dangerSysRow->setSpacing(8);

    auto *dangerSysIcon = new QLabel(dangerBox);
    dangerSysIcon->setFixedSize(20, 20);
    dangerSysIcon->setAlignment(Qt::AlignCenter);
    dangerSysIcon->setPixmap(QIcon::fromTheme(QStringLiteral("dialog-warning"))
                                 .pixmap(QSize(20, 20), dialog.devicePixelRatioF()));
    dangerSysRow->addWidget(dangerSysIcon, 0, Qt::AlignVCenter);

    auto *dangerSysCheck = new QCheckBox(dangerBox);
    dangerSysCheck->setChecked(m_includeDangerousSystem);
    dangerSysRow->addWidget(dangerSysCheck, 1, Qt::AlignVCenter);

    auto *dangerSysHint = new QLabel(dangerBox);
    dangerSysHint->setFont(hintFont);
    dangerSysHint->setWordWrap(true);
    dangerSysHint->setContentsMargins(dangerCheckIndent, 0, 0, 0);
    dangerSysHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(redText));
    addDangerPair(dangerLayout, dangerSysRow, dangerSysHint);

    auto *dangerSecDivider = new QFrame(dangerBox);
    dangerSecDivider->setFrameShape(QFrame::NoFrame);
    dangerSecDivider->setFixedHeight(1);
    dangerSecDivider->setStyleSheet(
        QStringLiteral("background-color: rgba(%1, %2, %3, 95); border: none;")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue()));
    dangerLayout->addWidget(dangerSecDivider);

    auto *dangerSecRow = new QHBoxLayout();
    dangerSecRow->setContentsMargins(0, 0, 0, 0);
    dangerSecRow->setSpacing(8);

    auto *dangerSecIcon = new QLabel(dangerBox);
    dangerSecIcon->setFixedSize(20, 20);
    dangerSecIcon->setAlignment(Qt::AlignCenter);
    dangerSecIcon->setPixmap(QIcon::fromTheme(QStringLiteral("dialog-warning"))
                                 .pixmap(QSize(20, 20), dialog.devicePixelRatioF()));
    dangerSecRow->addWidget(dangerSecIcon, 0, Qt::AlignVCenter);

    auto *disableXbpsSecCheck = new QCheckBox(dangerBox);
    disableXbpsSecCheck->setChecked(!m_xbpsSecurityAuditEnabled);
    dangerSecRow->addWidget(disableXbpsSecCheck, 1, Qt::AlignVCenter);

    auto *disableXbpsSecHint = new QLabel(dangerBox);
    disableXbpsSecHint->setFont(hintFont);
    disableXbpsSecHint->setWordWrap(true);
    disableXbpsSecHint->setContentsMargins(dangerCheckIndent, 0, 0, 0);
    disableXbpsSecHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(redText));
    addDangerPair(dangerLayout, dangerSecRow, disableXbpsSecHint);

    auto *dangerSvcDivider = new QFrame(dangerBox);
    dangerSvcDivider->setFrameShape(QFrame::NoFrame);
    dangerSvcDivider->setFixedHeight(1);
    dangerSvcDivider->setStyleSheet(
        QStringLiteral("background-color: rgba(%1, %2, %3, 95); border: none;")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue()));
    dangerLayout->addWidget(dangerSvcDivider);

    auto *dangerSvcRow = new QHBoxLayout();
    dangerSvcRow->setContentsMargins(0, 0, 0, 0);
    dangerSvcRow->setSpacing(8);

    auto *dangerSvcIcon = new QLabel(dangerBox);
    dangerSvcIcon->setFixedSize(20, 20);
    dangerSvcIcon->setAlignment(Qt::AlignCenter);
    dangerSvcIcon->setPixmap(QIcon::fromTheme(QStringLiteral("dialog-warning"))
                                 .pixmap(QSize(20, 20), dialog.devicePixelRatioF()));
    dangerSvcRow->addWidget(dangerSvcIcon, 0, Qt::AlignVCenter);

    auto *allowProtectedSvcCheck = new QCheckBox(dangerBox);
    allowProtectedSvcCheck->setChecked(m_allowProtectedRunitServices);
    dangerSvcRow->addWidget(allowProtectedSvcCheck, 1, Qt::AlignVCenter);

    auto *allowProtectedSvcHint = new QLabel(dangerBox);
    allowProtectedSvcHint->setFont(hintFont);
    allowProtectedSvcHint->setWordWrap(true);
    allowProtectedSvcHint->setContentsMargins(dangerCheckIndent, 0, 0, 0);
    allowProtectedSvcHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(redText));
    addDangerPair(dangerLayout, dangerSvcRow, allowProtectedSvcHint);

    auto *dangerCloseDivider = new QFrame(dangerBox);
    dangerCloseDivider->setFrameShape(QFrame::NoFrame);
    dangerCloseDivider->setFixedHeight(1);
    dangerCloseDivider->setStyleSheet(
        QStringLiteral("background-color: rgba(%1, %2, %3, 95); border: none;")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue()));
    dangerLayout->addWidget(dangerCloseDivider);

    auto *dangerCloseRow = new QHBoxLayout();
    dangerCloseRow->setContentsMargins(0, 0, 0, 0);
    dangerCloseRow->setSpacing(8);

    auto *dangerCloseIcon = new QLabel(dangerBox);
    dangerCloseIcon->setFixedSize(20, 20);
    dangerCloseIcon->setAlignment(Qt::AlignCenter);
    dangerCloseIcon->setPixmap(QIcon::fromTheme(QStringLiteral("dialog-warning"))
                                   .pixmap(QSize(20, 20), dialog.devicePixelRatioF()));
    dangerCloseRow->addWidget(dangerCloseIcon, 0, Qt::AlignVCenter);

    auto *allowCloseWhileBusyCheck = new QCheckBox(dangerBox);
    allowCloseWhileBusyCheck->setChecked(!m_blockCloseWhileBusy);
    dangerCloseRow->addWidget(allowCloseWhileBusyCheck, 1, Qt::AlignVCenter);

    auto *allowCloseWhileBusyHint = new QLabel(dangerBox);
    allowCloseWhileBusyHint->setFont(hintFont);
    allowCloseWhileBusyHint->setWordWrap(true);
    allowCloseWhileBusyHint->setContentsMargins(dangerCheckIndent, 0, 0, 0);
    allowCloseWhileBusyHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(redText));
    addDangerPair(dangerLayout, dangerCloseRow, allowCloseWhileBusyHint);

    auto *dangerFactoryDivider = new QFrame(dangerBox);
    dangerFactoryDivider->setFrameShape(QFrame::NoFrame);
    dangerFactoryDivider->setFixedHeight(1);
    dangerFactoryDivider->setStyleSheet(
        QStringLiteral("background-color: rgba(%1, %2, %3, 95); border: none;")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue()));
    dangerLayout->addWidget(dangerFactoryDivider);

    auto *dangerFactoryRow = new QHBoxLayout();
    dangerFactoryRow->setContentsMargins(0, 0, 0, 0);
    dangerFactoryRow->setSpacing(8);

    auto *dangerFactoryIcon = new QLabel(dangerBox);
    dangerFactoryIcon->setFixedSize(20, 20);
    dangerFactoryIcon->setAlignment(Qt::AlignCenter);
    dangerFactoryIcon->setPixmap(QIcon::fromTheme(QStringLiteral("dialog-warning"))
                                     .pixmap(QSize(20, 20), dialog.devicePixelRatioF()));
    dangerFactoryRow->addWidget(dangerFactoryIcon, 0, Qt::AlignVCenter);

    auto *dangerFactoryTitle = new QLabel(dangerBox);
    dangerFactoryTitle->setObjectName(QStringLiteral("dangerFactoryTitle"));
    dangerFactoryTitle->setStyleSheet(
        QStringLiteral("QLabel#dangerFactoryTitle { color: %1; font-weight: 600; background: transparent; }")
            .arg(redText));
    dangerFactoryRow->addWidget(dangerFactoryTitle, 1, Qt::AlignVCenter);

    auto *dangerFactoryHint = new QLabel(dangerBox);
    dangerFactoryHint->setFont(hintFont);
    dangerFactoryHint->setWordWrap(true);
    dangerFactoryHint->setContentsMargins(28, 0, 0, 0);
    dangerFactoryHint->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(redText));
    addDangerPair(dangerLayout, dangerFactoryRow, dangerFactoryHint);

    auto *dangerFactoryBtnRow = new QHBoxLayout();
    dangerFactoryBtnRow->setContentsMargins(28, 4, 0, 0);
    dangerFactoryBtnRow->setSpacing(8);

    auto *factoryResetBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")), QString(), dangerBox);
    factoryResetBtn->setObjectName(QStringLiteral("dangerFactoryResetBtn"));
    factoryResetBtn->setIconSize(QSize(16, 16));
    factoryResetBtn->setMinimumHeight(28);
    factoryResetBtn->setStyleSheet(
        QStringLiteral("QPushButton#dangerFactoryResetBtn {"
                       "  background-color: rgba(%1, %2, %3, 45);"
                       "  color: %4;"
                       "  border: 1px solid rgba(%1, %2, %3, 185);"
                       "  border-radius: 4px;"
                       "  padding: 4px 12px;"
                       "  font-weight: 600;"
                       "}"
                       "QPushButton#dangerFactoryResetBtn:hover {"
                       "  background-color: rgba(%1, %2, %3, 195);"
                       "  border: 1px solid %5;"
                       "  color: #ffffff;"
                       "}"
                       "QPushButton#dangerFactoryResetBtn:pressed {"
                       "  background-color: %5;"
                       "  color: #ffffff;"
                       "}")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue())
            .arg(redText, redCol.name()));
    dangerFactoryBtnRow->addWidget(factoryResetBtn, 0, Qt::AlignLeft | Qt::AlignVCenter);
    dangerFactoryBtnRow->addStretch(1);
    dangerLayout->addLayout(dangerFactoryBtnRow);

    contentLayout->addWidget(dangerBox);
    contentLayout->addStretch(1);

    auto *footerDivider = new QFrame(&dialog);
    footerDivider->setFrameShape(QFrame::NoFrame);
    footerDivider->setFixedHeight(1);
    footerDivider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    layout->addWidget(footerDivider);

    // ---- Footer button row ----
    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->addStretch(1);

    auto *closeBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-close")), QString(), &dialog);
    closeBtn->setIconSize(QSize(16, 16));
    closeBtn->setMinimumHeight(30);
    closeBtn->setDefault(true);
    connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    btnRow->addWidget(closeBtn);
    layout->addLayout(btnRow);

    auto applyUpdateStatusBanner = [this, scrollArea, updateStatusWidget, updateInlineAction, updateState](bool scrollIntoView = false) {
        updateStatusWidget->removeAction(updateInlineAction);
        switch (updateState->mode) {
        case SettingsUpdateState::Idle:
            updateStatusWidget->setVisible(false);
            break;
        case SettingsUpdateState::Checking:
            updateStatusWidget->setWordWrap(true);
            updateStatusWidget->setMessageType(KMessageWidget::Information);
            updateStatusWidget->setText(tr("Checking GitHub for Nexoid updates…"));
            updateStatusWidget->setVisible(true);
            break;
        case SettingsUpdateState::UpToDate:
            updateStatusWidget->setWordWrap(true);
            updateStatusWidget->setMessageType(KMessageWidget::Positive);
            updateStatusWidget->setText(
                tr("Nexoid v%1 is up to date.").arg(updateState->info.currentVersion));
            updateStatusWidget->setVisible(true);
            break;
        case SettingsUpdateState::Error:
            updateStatusWidget->setWordWrap(true);
            updateStatusWidget->setMessageType(KMessageWidget::Warning);
            updateStatusWidget->setText(
                tr("Could not check for updates: %1").arg(updateState->info.error));
            updateStatusWidget->setVisible(true);
            break;
        case SettingsUpdateState::Available:
            updateInlineAction->setText(tr("Update to %1…").arg(updateState->info.latestTag));
            updateStatusWidget->setWordWrap(true);
            updateStatusWidget->setMessageType(KMessageWidget::Information);
            updateStatusWidget->setText(
                tr("A new version of Nexoid (%1) is available (installed: v%2).")
                    .arg(updateState->info.latestTag, updateState->info.currentVersion));
            updateStatusWidget->addAction(updateInlineAction);
            updateStatusWidget->setVisible(true);
            break;
        }
        if (scrollIntoView && updateStatusWidget->isVisible()) {
            QTimer::singleShot(0, scrollArea, [scrollArea, updateStatusWidget]() {
                scrollArea->ensureWidgetVisible(updateStatusWidget, 0, 16);
            });
        }
    };

    auto retranslateDialog = [&]() {
        dialog.setWindowTitle(tr("Settings"));
        generalBox->setTitle(tr("General"));
        langLabel->setText(tr("Interface language"));
        langCombo->setToolTip(tr("Interface language"));
        autoRefreshCheck->setText(tr("Automatic refresh && analysis"));
        intervalLabel->setText(tr("Refresh interval:"));
        {
            const QSignalBlocker unitBlocker(intervalUnitCombo);
            intervalUnitCombo->setItemText(0, tr("Seconds"));
            intervalUnitCombo->setItemText(1, tr("Minutes"));
        }
        autoRefreshHint->setText(
            tr("Automatically re-analyze installed apps, running processes, and orphan leftovers at the selected interval. When disabled, refresh manually with Analyze & Refresh (F5)."));
        openTabMenuOnHoverCheck->setText(tr("Open category menus on hover"));
        openTabMenuOnHoverHint->setText(
            tr("Automatically open the Applications, Cleanup, and System sub-view selector when hovering over a tab. Disable to open category menus only on click."));
        showTerminalCheck->setText(tr("Show terminal apps"));
        showTerminalHint->setText(
            tr("Include Terminal=true apps (btop++, nvtop, htop, and other CLI tools). Hidden by default."));
        hideHostedCheck->setText(tr("Hide hosted sub-apps (Steam, Lutris, Web Apps)"));
        hideHostedHint->setText(
            tr("Automatically hide games and sub-apps launched through Steam, Lutris, Heroic, Bottles, Wine, or browser Web Apps/PWAs in Installed Apps."));
        hideDevLibCheck->setText(tr("Hide development, 32-bit && library packages in XBPS Manager"));
        hideDevLibHint->setText(
            tr("Filter out -devel, -dbg, -32bit, -doc, and lib* packages (keeps apps like LibreOffice and LibreWolf)."));
        hideRunitTemplatesCheck->setText(tr("Hide agetty-* && template services in Services"));
        hideRunitTemplatesHint->setText(
            tr("Hide TTY console services (agetty-*) and helper templates unless they have active warnings or issues."));
        muteUiSoundsCheck->setText(tr("Mute internal UI sounds"));
        muteUiSoundsHint->setText(
            tr("Disable KDE Ocean notification, confirmation, and startup sounds inside Nexoid."));
        resetSettingsLabel->setText(tr("Reset settings to defaults"));
        resetSettingsBtn->setText(tr("Reset Defaults…"));
        resetSettingsHint->setText(
            tr("Restore all Nexoid settings to their default values without changing your interface language or deleting any apps, AppImages, backups, exclusions, or history."));
        const bool canResetDefaults = hasNonDefaultPreferences();
        resetSettingsBtn->setEnabled(canResetDefaults);
        resetSettingsBtn->setToolTip(
            canResetDefaults
                ? tr("Restore all Nexoid settings to their default values")
                : tr("All settings are already at their default values"));
        appImagesBox->setTitle(tr("AppImages && Dynamic Translation"));
        autoDeleteAppImgSrcCheck->setText(tr("Always delete original .AppImage after installing or updating"));
        autoDeleteAppImgSrcHint->setText(
            tr("Keeps the delete-source option locked on when installing or updating AppImages inside /nexoidappimg. Disable this to unlock the checkbox and keep original downloads by default."));
        autoTranslateAppImgCheck->setText(tr("Automatically translate app descriptions (EN ↔ ES)"));
        autoTranslateAppImgHint->setText(
            tr("Automatically detects and translates app and AppImage descriptions in both directions (English ↔ Spanish), saving every translation into a local database for instant offline reuse."));
        refreshTransDbStatusLabel();
        deletionBox->setTitle(tr("Deletion"));
        alwaysPermCheck->setText(tr("Always delete permanently (skip Trash)"));
        alwaysPermHint->setText(
            tr("Keep permanent deletion locked on every time Nexoid runs, preventing accidental switch back to Trash."));
        updatesBox->setTitle(tr("Updates"));
        autoUpdateCheck->setText(tr("Check for Nexoid updates automatically on startup"));
        checkNowBtn->setText(tr("Check Now"));
        autoUpdateHint->setText(
            tr("Checks GitHub Releases for new versions and supports in-app updates for both AppImage (with SHA-256 verification) and compiled source installations."));
        dangerBox->setTitle(tr("Danger Zone"));
        skipConfirmCheck->setText(tr("Disable confirmation dialogs"));
        skipConfirmHint->setText(
            tr("Dangerous: Resets, orphan cleanups, and app uninstalls will execute immediately without asking for confirmation. Combined with permanent deletion, files are destroyed instantly and cannot be recovered."));
        dangerSysCheck->setText(tr("Include dangerous system apps && packages"));
        dangerSysHint->setText(
            tr("Dangerous: Shows hidden system services and core XBPS packages with analyzable user files (Plasma, KWin, Fish, Bash, PipeWire, SSH, GPG, GPU drivers), reveals protected dotfiles, and unlocks uninstalling protected system packages. Modifying or deleting them can break your desktop or system."));
        disableXbpsSecCheck->setText(tr("Disable pre-install XBPS security verification"));
        disableXbpsSecHint->setText(
            tr("Dangerous: Installs XBPS packages directly without auditing their scripts or file permissions for destructive commands (such as rm --no-preserve-root), backdoors, or remote code execution."));
        allowProtectedSvcCheck->setText(tr("Allow modifying protected core runit services"));
        allowProtectedSvcHint->setText(
            tr("Dangerous: Unlocks Stop, Restart, Disable, and Manual Start (down) actions for protected core runit services (dbus, udevd, active display manager, and last active TTY). Modifying them can immediately terminate your KDE Plasma session or break boot."));
        allowCloseWhileBusyCheck->setText(tr("Allow closing Nexoid while an action is running"));
        allowCloseWhileBusyHint->setText(
            tr("Dangerous: Lets you close Nexoid (× or Ctrl+Q) while XBPS, Maintenance, Uninstall, AppImage, Services, KDE refresh, or Update operations are actively running. Interrupting an active transaction can leave packages, AppImages, or cleanup jobs half-finished."));
        dangerFactoryTitle->setText(tr("Factory Reset Nexoid"));
        factoryResetBtn->setText(tr("Delete All Nexoid Data…"));
        dangerFactoryHint->setText(
            tr("Dangerous: Permanently deletes all Nexoid settings, databases (Maintenance exclusions, XBPS history, and dynamic EN ↔ ES translations), caches, installed AppImages in /nexoidappimg, desktop launchers, and reset backups — restoring Nexoid to its default state."));
        closeBtn->setText(tr("Close"));
        applyUpdateStatusBanner(false);
        langCombo->updateGeometry();
        intervalUnitCombo->updateGeometry();
        for (QGroupBox *gb : {generalBox, appImagesBox, deletionBox, updatesBox, dangerBox}) {
            if (gb && gb->layout()) {
                gb->layout()->invalidate();
                gb->layout()->activate();
                gb->updateGeometry();
            }
        }
        contentLayout->invalidate();
        contentLayout->activate();
        scrollContent->updateGeometry();
    };
    retranslateDialog();

    connect(langCombo, &QComboBox::currentIndexChanged, &dialog, [&](int index) {
        if (index < 0) {
            return;
        }
        const QString code = langCombo->itemData(index).toString();
        if (code.isEmpty() || code == m_language) {
            return;
        }
        applyLanguage(code, true);
        retranslateDialog();
        const QString keepId = currentApp() ? currentApp()->desktopId : QString();
        rescanAll(keepId, false);
    });

    auto updateResetDefaultsBtnState = [this, resetSettingsBtn, refreshTransDbStatusLabel]() {
        const bool canReset = hasNonDefaultPreferences();
        resetSettingsBtn->setEnabled(canReset);
        resetSettingsBtn->setToolTip(
            canReset
                ? tr("Restore all Nexoid settings to their default values")
                : tr("All settings are already at their default values"));
        refreshTransDbStatusLabel();
    };

    auto applyIntervalFromUi = [&]() {
        const bool mins = intervalUnitCombo->currentData().toString() == QLatin1String("min");
        m_autoRefreshIntervalSec = mins
            ? qBound(60, intervalSpin->value() * 60, 3600)
            : qBound(5, intervalSpin->value(), 3600);
        updateAutoRefreshTimer();
        savePreferences();
        updateResetDefaultsBtnState();
    };

    connect(autoRefreshCheck, &QCheckBox::toggled, &dialog, [&](bool checked) {
        m_autoRefreshEnabled = checked;
        syncIntervalEnabled(checked);
        updateAutoRefreshTimer();
        savePreferences();
        updateResetDefaultsBtnState();
    });

    connect(intervalSpin, &QSpinBox::valueChanged, &dialog, [&](int) {
        applyIntervalFromUi();
    });

    connect(intervalUnitCombo, &QComboBox::currentIndexChanged, &dialog, [&](int) {
        const bool mins = intervalUnitCombo->currentData().toString() == QLatin1String("min");
        const QSignalBlocker spinBlocker(intervalSpin);
        if (mins) {
            const int converted = qBound(1, (m_autoRefreshIntervalSec + 30) / 60, 60);
            intervalSpin->setRange(1, 60);
            intervalSpin->setSingleStep(1);
            intervalSpin->setValue(converted);
        } else {
            const int converted = qBound(5, m_autoRefreshIntervalSec, 3600);
            intervalSpin->setRange(5, 3600);
            intervalSpin->setSingleStep(5);
            intervalSpin->setValue(converted);
        }
        applyIntervalFromUi();
    });

    connect(openTabMenuOnHoverCheck, &QCheckBox::toggled, &dialog, [this, updateResetDefaultsBtnState](bool checked) {
        m_openTabMenuOnHover = checked;
        if (!checked) {
            hideCategoryTabMenu();
        }
        savePreferences();
        updateResetDefaultsBtnState();
    });

    connect(showTerminalCheck, &QCheckBox::toggled, &dialog, [this, updateResetDefaultsBtnState](bool checked) {
        m_showTerminalApps = checked;
        syncOriginFilterOptions();
        rebuildAppList();
        savePreferences();
        updateResetDefaultsBtnState();
    });

    connect(hideHostedCheck, &QCheckBox::toggled, &dialog, [this, updateResetDefaultsBtnState](bool checked) {
        m_hideHostedApps = checked;
        syncOriginFilterOptions();
        rebuildAppList();
        savePreferences();
        updateResetDefaultsBtnState();
    });

    connect(hideDevLibCheck, &QCheckBox::toggled, &dialog, [this, updateResetDefaultsBtnState](bool checked) {
        applyHideDevLibFilter(checked);
        updateResetDefaultsBtnState();
    });

    connect(hideRunitTemplatesCheck, &QCheckBox::toggled, &dialog, [this, updateResetDefaultsBtnState](bool checked) {
        m_hideRunitTemplates = checked;
        if (m_servicesPanel) {
            m_servicesPanel->setHideTemplates(checked);
        }
        savePreferences();
        updateResetDefaultsBtnState();
    });

    connect(muteUiSoundsCheck, &QCheckBox::toggled, &dialog, [this, updateResetDefaultsBtnState](bool checked) {
        m_muteUiSounds = checked;
        UiSound::setMuted(checked);
        savePreferences();
        updateResetDefaultsBtnState();
        appendStructuredLog(LogLevel::Info,
                            QStringLiteral("SYSTEM"),
                            checked ? tr("Internal UI sounds muted.") : tr("Internal UI sounds enabled."));
    });

    connect(resetSettingsBtn, &QPushButton::clicked, &dialog, [&]() {
        if (!confirmResetSettingsDefaultsDialog(&dialog)) {
            return;
        }
        resetPreferencesToDefaults();

        const QSignalBlocker b1(autoRefreshCheck);
        const QSignalBlocker b2(intervalSpin);
        const QSignalBlocker b3(intervalUnitCombo);
        const QSignalBlocker bHover(openTabMenuOnHoverCheck);
        const QSignalBlocker bAllowClose(allowCloseWhileBusyCheck);
        const QSignalBlocker b4(showTerminalCheck);
        const QSignalBlocker bHosted(hideHostedCheck);
        const QSignalBlocker b5(hideDevLibCheck);
        const QSignalBlocker b6(hideRunitTemplatesCheck);
        const QSignalBlocker b7(muteUiSoundsCheck);
        const QSignalBlocker b8(autoDeleteAppImgSrcCheck);
        const QSignalBlocker b9(autoTranslateAppImgCheck);
        const QSignalBlocker b10(alwaysPermCheck);
        const QSignalBlocker b11(autoUpdateCheck);
        const QSignalBlocker b12(skipConfirmCheck);
        const QSignalBlocker b13(dangerSysCheck);
        const QSignalBlocker b14(disableXbpsSecCheck);
        const QSignalBlocker b15(allowProtectedSvcCheck);

        autoRefreshCheck->setChecked(m_autoRefreshEnabled);
        intervalUnitCombo->setCurrentIndex(1); // Minutes (default 60s = 1 min)
        intervalSpin->setRange(1, 60);
        intervalSpin->setSingleStep(1);
        intervalSpin->setValue(1);
        syncIntervalEnabled(m_autoRefreshEnabled);
        openTabMenuOnHoverCheck->setChecked(m_openTabMenuOnHover);
        allowCloseWhileBusyCheck->setChecked(!m_blockCloseWhileBusy);
        showTerminalCheck->setChecked(m_showTerminalApps);
        hideHostedCheck->setChecked(m_hideHostedApps);
        hideDevLibCheck->setChecked(m_hideDevLibPackages);
        hideRunitTemplatesCheck->setChecked(m_hideRunitTemplates);
        muteUiSoundsCheck->setChecked(m_muteUiSounds);
        autoDeleteAppImgSrcCheck->setChecked(m_deleteAppImageSourceByDefault);
        autoTranslateAppImgCheck->setChecked(m_autoTranslateAppImages);
        alwaysPermCheck->setChecked(m_alwaysPermanentDelete);
        autoUpdateCheck->setChecked(m_autoCheckUpdates);
        skipConfirmCheck->setChecked(m_skipConfirmDialogs);
        dangerSysCheck->setChecked(m_includeDangerousSystem);
        disableXbpsSecCheck->setChecked(!m_xbpsSecurityAuditEnabled);
        allowProtectedSvcCheck->setChecked(m_allowProtectedRunitServices);
        updateResetDefaultsBtnState();
    });

    connect(autoDeleteAppImgSrcCheck, &QCheckBox::toggled, &dialog, [this, updateResetDefaultsBtnState](bool checked) {
        m_deleteAppImageSourceByDefault = checked;
        savePreferences();
        updateResetDefaultsBtnState();
    });

    connect(autoTranslateAppImgCheck, &QCheckBox::toggled, &dialog, [this, updateResetDefaultsBtnState](bool checked) {
        m_autoTranslateAppImages = checked;
        savePreferences();
        updateResetDefaultsBtnState();
        if (checked) {
            backfillMissingAppImageTranslations();
        }
    });

    connect(autoUpdateCheck, &QCheckBox::toggled, &dialog, [this, updateResetDefaultsBtnState](bool checked) {
        m_autoCheckUpdates = checked;
        savePreferences();
        updateResetDefaultsBtnState();
    });

    auto pendingUpdaterToOpen = std::make_shared<ReleaseUpdateInfo>();

    connect(updateInlineAction, &QAction::triggered, &dialog, [&dialog, updateState, pendingUpdaterToOpen]() {
        if (updateState->info.ok && updateState->info.updateAvailable) {
            *pendingUpdaterToOpen = updateState->info;
            dialog.accept();
        }
    });

    connect(checkNowBtn, &QPushButton::clicked, &dialog,
            [this, &dialog, scrollArea, checkNowBtn, updateStatusWidget, updateInlineAction, updateState, applyUpdateStatusBanner, pendingUpdaterToOpen]() {
                if (m_updateCheckBusy || m_updateApplyBusy) {
                    return;
                }
                m_updateCheckBusy = true;
                checkNowBtn->setEnabled(false);
                updateState->mode = SettingsUpdateState::Checking;
                applyUpdateStatusBanner(true);

                QPointer<QDialog> dlgPtr(&dialog);
                QPointer<QScrollArea> scrollPtr(scrollArea);
                QPointer<QPushButton> btnPtr(checkNowBtn);
                QPointer<KMessageWidget> statusPtr(updateStatusWidget);
                QPointer<QAction> actionPtr(updateInlineAction);
                const QString currentVer = QCoreApplication::applicationVersion();
                const bool wantsSpanish = (m_language == QLatin1String("es_ES"));
                QPointer<MainWindow> winGuard(this);

                QThread *worker = QThread::create([winGuard, currentVer, wantsSpanish, dlgPtr, scrollPtr, btnPtr, statusPtr, actionPtr, updateState, pendingUpdaterToOpen]() {
                    const ReleaseUpdateInfo info = SelfUpdateEngine::fetchLatestRelease(
                        currentVer,
                        QString::fromLatin1(SelfUpdateEngine::kDefaultReleasesApiUrl),
                        wantsSpanish);

                    QMetaObject::invokeMethod(
                        winGuard,
                        [winGuard, info, dlgPtr, scrollPtr, btnPtr, statusPtr, actionPtr, updateState, pendingUpdaterToOpen]() {
                            if (!winGuard) {
                                return;
                            }
                            winGuard->m_updateCheckBusy = false;

                            if (info.ok && info.updateAvailable) {
                                winGuard->m_pendingUpdateInfo = info;
                                winGuard->appendLog(MainWindow::tr("[%1] Nexoid update available: v%2 → %3 (%4)")
                                              .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")),
                                                   info.currentVersion,
                                                   info.latestTag,
                                                   info.htmlUrl));
                            }

                            if (!dlgPtr || !statusPtr) {
                                return;
                            }

                            if (btnPtr) {
                                btnPtr->setEnabled(true);
                            }

                            updateState->info = info;
                            statusPtr->removeAction(actionPtr);

                            if (!info.ok) {
                                updateState->mode = SettingsUpdateState::Error;
                                statusPtr->setWordWrap(true);
                                statusPtr->setMessageType(KMessageWidget::Warning);
                                statusPtr->setText(tr("Could not check for updates: %1").arg(info.error));
                                statusPtr->setVisible(true);
                                if (scrollPtr) {
                                    QTimer::singleShot(0, scrollPtr, [scrollPtr, statusPtr]() {
                                        if (scrollPtr && statusPtr) {
                                            scrollPtr->ensureWidgetVisible(statusPtr, 0, 16);
                                        }
                                    });
                                }
                                return;
                            }

                            if (!info.updateAvailable) {
                                updateState->mode = SettingsUpdateState::UpToDate;
                                statusPtr->setWordWrap(true);
                                statusPtr->setMessageType(KMessageWidget::Positive);
                                statusPtr->setText(tr("Nexoid v%1 is up to date.").arg(info.currentVersion));
                                statusPtr->setVisible(true);
                                if (scrollPtr) {
                                    QTimer::singleShot(0, scrollPtr, [scrollPtr, statusPtr]() {
                                        if (scrollPtr && statusPtr) {
                                            scrollPtr->ensureWidgetVisible(statusPtr, 0, 16);
                                        }
                                    });
                                }
                                return;
                            }

                            updateState->mode = SettingsUpdateState::Available;
                            statusPtr->setWordWrap(true);
                            if (actionPtr) {
                                actionPtr->setText(tr("Update to %1…").arg(info.latestTag));
                                statusPtr->addAction(actionPtr);
                            }
                            statusPtr->setMessageType(KMessageWidget::Information);
                            statusPtr->setText(
                                tr("A new version of Nexoid (%1) is available (installed: v%2).")
                                    .arg(info.latestTag, info.currentVersion));
                            statusPtr->setVisible(true);
                            *pendingUpdaterToOpen = info;
                            dlgPtr->accept();
                        },
                        Qt::QueuedConnection);
                });
                trackWorkerThread(worker);
                worker->start();
            });

    connect(alwaysPermCheck, &QCheckBox::toggled, &dialog, [this, updateResetDefaultsBtnState](bool checked) {
        m_alwaysPermanentDelete = checked;
        if (!checked) {
            onPermanentDeleteToggled(false);
        }
        syncPermanentDeleteLock();
        savePreferences();
        updateResetDefaultsBtnState();
    });

    connect(skipConfirmCheck, &QCheckBox::toggled, &dialog, [this, &dialog, skipConfirmCheck, updateResetDefaultsBtnState](bool checked) {
        if (checked
            && !confirmDangerZoneToggle(
                &dialog,
                tr("Disable confirmation dialogs"),
                tr("All safety confirmation prompts for resets, orphan cleanups, app uninstalls, and XBPS package actions will be bypassed immediately."),
                {
                    tr("Accidental clicks execute immediately: clicking Reset, Clean Orphans, Uninstall App, or Install/Remove XBPS will modify files or packages right away without showing a preview of what will be deleted or changed."),
                    tr("Irreversible data loss with permanent deletion: if \"Always delete permanently\" is enabled, user configs, app databases, browser profiles, or saved projects will be destroyed instantly instead of going to the Trash."),
                    tr("Unreviewed package & dependency changes: XBPS installs and removals will run with their current checkbox state without letting you verify pulled-in or removed dependencies first."),
                    tr("No warning for running applications: open apps may lose unsaved work if their configs are reset or they are closed during an immediate uninstall."),
                })) {
            const QSignalBlocker b(skipConfirmCheck);
            skipConfirmCheck->setChecked(false);
            return;
        }
        m_skipConfirmDialogs = checked;
        if (m_servicesPanel) {
            m_servicesPanel->setSkipConfirmDialogs(checked);
        }
        savePreferences();
        updateResetDefaultsBtnState();
    });

    connect(dangerSysCheck, &QCheckBox::toggled, &dialog, [this, &dialog, dangerSysCheck, updateResetDefaultsBtnState](bool checked) {
        if (checked
            && !confirmDangerZoneToggle(
                &dialog,
                tr("Include dangerous system apps & packages"),
                tr("Critical Void Linux, KDE Plasma 6, shell, audio, credential, and GPU driver components will become visible and modifiable across Nexoid."),
                {
                    tr("Desktop & Wayland session breakage: resetting or uninstalling Plasma, KWin, Breeze, SDDM, or XDG portals can leave you with a black screen, broken login, or lost desktop panels, shortcuts, and window rules."),
                    tr("Loss of terminal & shell environment: resetting Fish, Bash, or Konsole can erase your shell history, custom functions, aliases, and PATH configuration."),
                    tr("Permanent loss of keys & credentials: protected dotfiles such as SSH keys (~/.ssh), GPG keys (~/.gnupg), and KWallet keyrings become exposed — deleting them can permanently lock you out of remote servers, Git repos, or encrypted data."),
                    tr("Broken or unbootable OS packages: unlocking protected XBPS packages allows removing core audio (PipeWire/WirePlumber), networking, GPU drivers (NVIDIA/Mesa/Intel), or base system libraries."),
                })) {
            const QSignalBlocker b(dangerSysCheck);
            dangerSysCheck->setChecked(false);
            return;
        }
        m_includeDangerousSystem = checked;
        if (m_xbpsModel) {
            m_xbpsModel->setAllowProtectedRemoval(checked);
        }
        syncOriginFilterOptions();
        savePreferences();
        updateResetDefaultsBtnState();
        const QString keepId = currentApp() ? currentApp()->desktopId : QString();
        rescanAll(keepId, false);
    });

    connect(disableXbpsSecCheck,
            &QCheckBox::toggled,
            &dialog,
            [this, &dialog, disableXbpsSecCheck, updateResetDefaultsBtnState](bool checked) {
                if (checked
                    && !confirmDangerZoneToggle(
                        &dialog,
                        tr("Disable pre-install XBPS security verification"),
                        tr("Nexoid will stop downloading and auditing .xbps archives before installing — packages will be unpacked and their root install scripts executed directly."),
                        {
                            tr("Unchecked root install/remove scripts: malicious or compromised ./INSTALL and ./REMOVE scripts run as root and will no longer be blocked if they execute destructive commands such as \"rm -rf --no-preserve-root /\", root filesystem wipes, or raw disk overwrites (mkfs/dd)."),
                            tr("Undetected OS backdoors & privilege escalation: scripts or payloads tampering with /etc/sudoers (NOPASSWD), /etc/passwd, /etc/shadow, SSH authorized_keys, /etc/ld.so.preload, or disabling firewall rules will not be stopped."),
                            tr("Remote code execution & reverse shells: scripts piping remote downloads into a shell (curl | sh, wget | bash), decoding obfuscated base64 payloads, or opening reverse shells (/dev/tcp, nc -e) will execute unchecked."),
                            tr("Unsafe archive payloads & unsigned repos: path-traversal entries (\"..\"), world-writable system binaries (777), unexpected SUID/SGID binaries, and unsigned/HTTP repositories will no longer be audited before installation."),
                        })) {
                    const QSignalBlocker b(disableXbpsSecCheck);
                    disableXbpsSecCheck->setChecked(false);
                    return;
                }
                m_xbpsSecurityAuditEnabled = !checked;
                savePreferences();
                updateResetDefaultsBtnState();
                appendStructuredLog(
                    checked ? LogLevel::Warning : LogLevel::Info,
                    QStringLiteral("XBPS"),
                    checked ? tr("Pre-install XBPS security verification disabled via Danger Zone.")
                            : tr("Pre-install XBPS security verification re-enabled."));
            });

    connect(allowProtectedSvcCheck,
            &QCheckBox::toggled,
            &dialog,
            [this, &dialog, allowProtectedSvcCheck, updateResetDefaultsBtnState](bool checked) {
                if (checked
                    && !confirmDangerZoneToggle(
                        &dialog,
                        tr("Allow modifying protected core runit services"),
                        tr("Stop, Restart, Disable, and Manual Start (down) controls will be unlocked for essential Void Linux runit services."),
                        {
                            tr("Immediate KDE Plasma session loss: stopping or disabling dbus or your active display manager (such as sddm) can instantly terminate your graphical session and close open applications without saving."),
                            tr("Hardware & input failure: stopping or disabling udevd breaks device hotplugging, USB detection, GPU nodes, and input peripherals."),
                            tr("Unbootable or unreachable system: disabling core services or setting a manual-start 'down' file on dbus, udevd, or your last enabled agetty TTY can prevent Plasma or emergency console login from starting on next boot."),
                            tr("Direct root execution: privileged sv and /var/service symlink changes take effect immediately on the running system."),
                        })) {
                    const QSignalBlocker b(allowProtectedSvcCheck);
                    allowProtectedSvcCheck->setChecked(false);
                    return;
                }
                m_allowProtectedRunitServices = checked;
                if (m_servicesPanel) {
                    m_servicesPanel->setAllowProtectedServices(checked);
                }
                savePreferences();
                updateResetDefaultsBtnState();
                appendStructuredLog(
                    checked ? LogLevel::Warning : LogLevel::Info,
                    QStringLiteral("SERVICES"),
                    checked ? tr("Protected core runit service modification unlocked via Danger Zone.")
                            : tr("Protected core runit service protection re-enabled."));
            });

    connect(allowCloseWhileBusyCheck,
            &QCheckBox::toggled,
            &dialog,
            [this, &dialog, allowCloseWhileBusyCheck, updateResetDefaultsBtnState](bool checked) {
                if (checked
                    && !confirmDangerZoneToggle(
                        &dialog,
                        tr("Allow closing Nexoid while an action is running"),
                        tr("Nexoid will no longer block closing the window (×, Alt+F4, or Ctrl+Q) while privileged or long-running actions are in progress."),
                        {
                            tr("Interrupted XBPS transactions: closing Nexoid during a package install, removal, or repository sync can leave XBPS locks or partially configured packages on Void Linux."),
                            tr("Incomplete AppImage & Maintenance operations: closing midway can abort active cleanups, AppImage extractions, or KDE Plasma cache rebuilds."),
                            tr("Terminated background workers: active worker threads are forcefully stopped on window close without waiting for clean rollback or completion logs."),
                        })) {
                    const QSignalBlocker b(allowCloseWhileBusyCheck);
                    allowCloseWhileBusyCheck->setChecked(false);
                    return;
                }
                m_blockCloseWhileBusy = !checked;
                savePreferences();
                updateResetDefaultsBtnState();
                appendStructuredLog(
                    checked ? LogLevel::Warning : LogLevel::Info,
                    QStringLiteral("SYSTEM"),
                    checked ? tr("Close-while-busy protection disabled via Danger Zone.")
                            : tr("Close-while-busy protection re-enabled."));
            });

    connect(factoryResetBtn, &QPushButton::clicked, &dialog, [this, &dialog]() {
        if (performFactoryResetNexoid(&dialog)) {
            dialog.accept();
        }
    });

    dialog.exec();

    if (pendingUpdaterToOpen->ok && pendingUpdaterToOpen->updateAvailable) {
        showUpdateDialog(*pendingUpdaterToOpen);
    }
}

bool MainWindow::confirmResetSettingsDefaultsDialog(QWidget *parent) const
{
    ConfirmDialog dlg(parent ? parent : const_cast<MainWindow *>(this));
    dlg.setWindowTitle(tr("Reset Settings to Defaults"));
    dlg.setWindowIcon(windowIcon());
    UiSound::play(UiSound::Cue::Question);

    QFont titleFont = dlg.font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1.5);

    int dialogWidth = 0;
    auto *layout = setupConfirmDialog(dlg, dialogWidth, 560);
    const int contentW = confirmDialogContentWidth(dialogWidth);
    const int headerTextW = contentW - 50;

    auto *hdrRow = new QHBoxLayout();
    hdrRow->setContentsMargins(0, 0, 0, 0);
    hdrRow->setSpacing(10);
    hdrRow->addWidget(
        makeDialogHeaderIcon(&dlg, QStringLiteral("dialog-question"), dlg.devicePixelRatioF()),
        0,
        Qt::AlignLeft | Qt::AlignTop);

    auto *hdrCol = new QVBoxLayout();
    hdrCol->setContentsMargins(0, 0, 0, 0);
    hdrCol->setSpacing(5);

    auto *title = new QLabel(tr("Reset Nexoid settings to defaults?"), &dlg);
    title->setFont(titleFont);
    title->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_infoColor.name()));
    fixWrappedLabelHeight(title, headerTextW);
    hdrCol->addWidget(title, 0, Qt::AlignLeft);

    auto *bodyPrimary = new QLabel(
        tr("All preferences in Settings (auto-refresh, app & package filters, UI sounds, AppImage behavior, deletion options, automatic updates, and Danger Zone toggles) will be restored to their default values."),
        &dlg);
    applyMutedPalette(bodyPrimary);
    fixWrappedLabelHeight(bodyPrimary, headerTextW);
    hdrCol->addWidget(bodyPrimary, 0, Qt::AlignLeft);

    hdrCol->addSpacing(3);

    auto *bodyNote = new QLabel(
        tr("Your interface language, window layout, installed AppImages, XBPS history, Maintenance exclusions, and backups will not be touched."),
        &dlg);
    applyMutedPalette(bodyNote);
    fixWrappedLabelHeight(bodyNote, headerTextW);
    hdrCol->addWidget(bodyNote, 0, Qt::AlignLeft);

    hdrRow->addLayout(hdrCol);
    hdrRow->addStretch(1);
    layout->addLayout(hdrRow);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 4, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dlg);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    cancelBtn->setDefault(true);

    auto *resetBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-undo")), tr("Reset Defaults"), &dlg);
    resetBtn->setIconSize(QSize(16, 16));
    resetBtn->setMinimumHeight(30);

    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(resetBtn, &QPushButton::clicked, &dlg, &QDialog::accept);

    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(resetBtn);
    pinConfirmDialogButtons(dlg, btnRow);

    fitDialogToContent(dlg, dialogWidth);
    return dlg.exec() == QDialog::Accepted;
}

bool MainWindow::confirmFactoryResetNexoidDialog(QWidget *parent,
                                                 const QVector<NexoidResetTarget> &targets,
                                                 const QStringList &nexoidXbpsPackages,
                                                 bool *removeXbpsPackagesOut,
                                                 bool *clearTranslationsOut) const
{
    if (removeXbpsPackagesOut) {
        *removeXbpsPackagesOut = false;
    }
    if (clearTranslationsOut) {
        *clearTranslationsOut = false;
    }

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QColor redCol = m_critColor;
    const QString redText = dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d");
    const QString baseBg = palette().color(QPalette::Base).name();
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");

    ConfirmDialog dlg(parent ? parent : const_cast<MainWindow *>(this));
    dlg.setWindowTitle(tr("Factory Reset Nexoid"));
    dlg.setWindowIcon(windowIcon());
    UiSound::play(UiSound::Cue::Warning);

    QFont titleFont = dlg.font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1.5);
    QFont boldFont = dlg.font();
    boldFont.setBold(true);
    QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    monoFont.setPointSizeF(qMax(8.5, monoFont.pointSizeF() - 0.5));

    // Collect display lines up front and size dynamically so every inventory entry
    // fits cleanly on a single line without awkward mid-sentence wrapping.
    qint64 totalBytes = 0;
    bool needsSudoForAppImg = false;
    QStringList lines;
    lines.reserve(targets.size());
    const QFontMetrics monoFm(monoFont);
    int maxLinePx = 0;
    for (const NexoidResetTarget &t : targets) {
        totalBytes += t.sizeBytes;
        if (t.requiresRoot) {
            needsSudoForAppImg = true;
        }
        const QString line = QStringLiteral("• %1 (%2) — %3")
                                 .arg(displayHomePath(t.path), formatSize(t.sizeBytes), t.label);
        maxLinePx = qMax(maxLinePx, monoFm.horizontalAdvance(line));
        lines.append(line);
    }

    const QFontMetrics regFm(dlg.font());
    const int sudoNoteMaxPx = qMax(
        regFm.horizontalAdvance(tr("Note: Removing /nexoidappimg and uninstalling XBPS packages requires your sudo password after confirming.")),
        regFm.horizontalAdvance(tr("Note: Removing /nexoidappimg requires your sudo password after confirming.")));
    const int preferredContentW = qBound(680, qMax(maxLinePx + 52, sudoNoteMaxPx + 12), 980);
    int dialogWidth = 0;
    auto *layout = setupConfirmDialog(dlg, dialogWidth, preferredContentW);
    const int contentW = confirmDialogContentWidth(dialogWidth);
    const int headerTextW = contentW - 50;

    auto *hdrRow = new QHBoxLayout();
    hdrRow->setContentsMargins(0, 0, 0, 0);
    hdrRow->setSpacing(10);
    hdrRow->addWidget(
        makeDialogHeaderIcon(&dlg, QStringLiteral("dialog-warning"), dlg.devicePixelRatioF()),
        0,
        Qt::AlignLeft | Qt::AlignTop);

    auto *hdrCol = new QVBoxLayout();
    hdrCol->setContentsMargins(0, 0, 0, 0);
    hdrCol->setSpacing(4);

    auto *title = new QLabel(tr("Delete ALL Nexoid data and restore factory defaults?"), &dlg);
    title->setFont(titleFont);
    title->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(redText));
    fixWrappedLabelHeight(title, headerTextW);
    hdrCol->addWidget(title, 0, Qt::AlignLeft);

    auto *sub = new QLabel(
        tr("This permanently erases all Nexoid settings, databases, caches, backups, desktop launchers, and installed AppImages, then refreshes KDE Plasma and closes Nexoid. The Nexoid program itself remains installed."),
        &dlg);
    applyMutedPalette(sub);
    fixWrappedLabelHeight(sub, headerTextW);
    hdrCol->addWidget(sub, 0, Qt::AlignLeft);

    hdrRow->addLayout(hdrCol);
    hdrRow->addStretch(1);
    layout->addLayout(hdrRow);

    // Live non-scrollable inventory card that fits every item on one crisp line
    auto *listHeader = new QLabel(
        targets.isEmpty()
            ? tr("No Nexoid files found on disk — only in-memory settings will be reset:")
            : tr("Items that will be permanently deleted (%1 · %2 total):")
                  .arg(targets.size())
                  .arg(formatSize(totalBytes)),
        &dlg);
    listHeader->setFont(boldFont);
    listHeader->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(redText));
    fixWrappedLabelHeight(listHeader, contentW);
    layout->addWidget(listHeader);

    auto *listBox = new QFrame(&dlg);
    listBox->setObjectName(QStringLiteral("factoryResetInventoryBox"));
    listBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    listBox->setStyleSheet(
        QStringLiteral("QFrame#factoryResetInventoryBox {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 5px;"
                       "}")
            .arg(baseBg, borderCol));
    auto *boxLayout = new QVBoxLayout(listBox);
    boxLayout->setContentsMargins(12, 8, 12, 8);
    boxLayout->setSpacing(4);

    const int cardInnerW = qMax(260, contentW - 26);
    const QStringList displayLines = lines.isEmpty() ? QStringList{tr("(None found on disk)")} : lines;
    for (const QString &ln : displayLines) {
        auto *itemLbl = new QLabel(ln, listBox);
        itemLbl->setFont(monoFont);
        itemLbl->setTextFormat(Qt::PlainText);
        itemLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        itemLbl->setStyleSheet(QStringLiteral("QLabel { background: transparent; }"));
        if (lines.isEmpty()) {
            applyMutedPalette(itemLbl);
        }
        fixWrappedLabelHeight(itemLbl, cardInnerW);
        boxLayout->addWidget(itemLbl);
    }
    layout->addWidget(listBox);

    // Optional: also uninstall XBPS packages that were installed through Nexoid
    auto *xbpsCard = new QFrame(&dlg);
    xbpsCard->setObjectName(QStringLiteral("factoryResetXbpsCard"));
    xbpsCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    xbpsCard->setStyleSheet(
        QStringLiteral("QFrame#factoryResetXbpsCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 5px;"
                       "}")
            .arg(cardBg, borderCol));
    auto *xbpsLayout = new QVBoxLayout(xbpsCard);
    xbpsLayout->setContentsMargins(12, 8, 12, 8);
    xbpsLayout->setSpacing(4);

    const bool hasXbpsPkgs = !nexoidXbpsPackages.isEmpty();
    auto *removeXbpsCheck = new QCheckBox(
        hasXbpsPkgs
            ? tr("Also uninstall %1 XBPS package(s) installed via Nexoid (xbps-remove -Ry)")
                  .arg(nexoidXbpsPackages.size())
            : tr("Also uninstall XBPS packages installed via Nexoid"),
        xbpsCard);
    removeXbpsCheck->setChecked(false);
    removeXbpsCheck->setEnabled(hasXbpsPkgs);
    removeXbpsCheck->setStyleSheet(QStringLiteral("QCheckBox { background: transparent; font-weight: 600; }"));
    xbpsLayout->addWidget(removeXbpsCheck);

    removeXbpsCheck->ensurePolished();
    QStyleOptionButton cbOpt;
    cbOpt.initFrom(removeXbpsCheck);
    const int xbpsIndent = qBound(
        20,
        removeXbpsCheck->style()->subElementRect(QStyle::SE_CheckBoxContents, &cbOpt, removeXbpsCheck).left(),
        36);

    if (hasXbpsPkgs) {
        const QString fullList = nexoidXbpsPackages.join(QStringLiteral(", "));
        const QString previewList = nexoidXbpsPackages.size() > 12
            ? tr("%1, +%2 more").arg(nexoidXbpsPackages.mid(0, 12).join(QStringLiteral(", "))).arg(nexoidXbpsPackages.size() - 12)
            : fullList;
        auto *pkgsLbl = new QLabel(tr("Packages: %1").arg(previewList), xbpsCard);
        pkgsLbl->setFont(monoFont);
        pkgsLbl->setTextFormat(Qt::PlainText);
        pkgsLbl->setToolTip(fullList);
        pkgsLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        pkgsLbl->setContentsMargins(xbpsIndent, 0, 0, 0);
        applyMutedPalette(pkgsLbl);
        fixWrappedLabelHeight(pkgsLbl, cardInnerW);
        xbpsLayout->addWidget(pkgsLbl);
    } else {
        auto *noneLbl = new QLabel(
            tr("No removable XBPS packages installed via Nexoid were detected."),
            xbpsCard);
        noneLbl->setContentsMargins(xbpsIndent, 0, 0, 0);
        applyMutedPalette(noneLbl);
        fixWrappedLabelHeight(noneLbl, cardInnerW);
        xbpsLayout->addWidget(noneLbl);
    }

    layout->addWidget(xbpsCard);

    // Optional: also clear the local dynamic translation database (translations-db.json)
    auto *transCard = new QFrame(&dlg);
    transCard->setObjectName(QStringLiteral("factoryResetTransCard"));
    transCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    transCard->setStyleSheet(
        QStringLiteral("QFrame#factoryResetTransCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 5px;"
                       "}")
            .arg(cardBg, borderCol));
    auto *transLayout = new QVBoxLayout(transCard);
    transLayout->setContentsMargins(12, 8, 12, 8);
    transLayout->setSpacing(4);

    const TranslationDbStats transStats = TranslationEngine::databaseStats();
    const bool hasTransDb = (transStats.entryCount > 0 || QFileInfo::exists(transStats.path));
    auto *clearTransCheck = new QCheckBox(
        hasTransDb
            ? tr("Also clear local translation database (%1 cached %2 · %3)")
                  .arg(transStats.entryCount)
                  .arg(transStats.entryCount == 1 ? tr("entry") : tr("entries"))
                  .arg(formatSize(transStats.sizeBytes))
            : tr("Also clear local translation database"),
        transCard);
    clearTransCheck->setChecked(false);
    clearTransCheck->setEnabled(hasTransDb);
    clearTransCheck->setStyleSheet(QStringLiteral("QCheckBox { background: transparent; font-weight: 600; }"));
    transLayout->addWidget(clearTransCheck);

    auto *transNote = new QLabel(
        hasTransDb
            ? tr("Deletes %1 so future EN ↔ ES translations are fetched fresh.").arg(displayHomePath(transStats.path))
            : tr("No cached local EN ↔ ES translations were detected."),
        transCard);
    transNote->setContentsMargins(xbpsIndent, 0, 0, 0);
    applyMutedPalette(transNote);
    fixWrappedLabelHeight(transNote, cardInnerW);
    transLayout->addWidget(transNote);

    layout->addWidget(transCard);

    auto *sudoNote = new QLabel(&dlg);
    applyMutedPalette(sudoNote);
    auto updateSudoNote = [&]() {
        const bool xbpsSelected = removeXbpsCheck && removeXbpsCheck->isChecked();
        if (needsSudoForAppImg && xbpsSelected) {
            sudoNote->setText(tr("Note: Removing /nexoidappimg and uninstalling XBPS packages requires your sudo password after confirming."));
            sudoNote->setVisible(true);
        } else if (needsSudoForAppImg) {
            sudoNote->setText(tr("Note: Removing /nexoidappimg requires your sudo password after confirming."));
            sudoNote->setVisible(true);
        } else if (xbpsSelected) {
            sudoNote->setText(tr("Note: Uninstalling XBPS packages requires your sudo password after confirming."));
            sudoNote->setVisible(true);
        } else {
            sudoNote->setVisible(false);
        }
        if (sudoNote->isVisible()) {
            fixWrappedLabelHeight(sudoNote, contentW);
        }
    };
    updateSudoNote();
    layout->addWidget(sudoNote);
    if (removeXbpsCheck) {
        connect(removeXbpsCheck, &QCheckBox::toggled, &dlg, [&]() {
            updateSudoNote();
            fitDialogToContent(dlg, dialogWidth);
        });
    }

    // Explicit typed confirmation guard (never bypassed even if Skip Confirmations is active)
    auto *typeRow = new QHBoxLayout();
    typeRow->setContentsMargins(0, 2, 0, 0);
    typeRow->setSpacing(8);

    auto *typeLabel = new QLabel(tr("Type RESET to confirm:"), &dlg);
    typeLabel->setFont(boldFont);
    typeRow->addWidget(typeLabel, 0, Qt::AlignVCenter);

    auto *typeEdit = new QLineEdit(&dlg);
    typeEdit->setPlaceholderText(QStringLiteral("RESET"));
    typeEdit->setClearButtonEnabled(true);
    typeRow->addWidget(typeEdit, 1, Qt::AlignVCenter);
    layout->addLayout(typeRow);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 4, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dlg);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    cancelBtn->setDefault(true);

    auto *confirmBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")), tr("Delete Everything && Reset"), &dlg);
    confirmBtn->setObjectName(QStringLiteral("factoryResetConfirmBtn"));
    confirmBtn->setIconSize(QSize(16, 16));
    confirmBtn->setMinimumHeight(30);
    confirmBtn->setEnabled(false);
    confirmBtn->setStyleSheet(
        QStringLiteral("QPushButton#factoryResetConfirmBtn {"
                       "  background-color: rgba(%1, %2, %3, 55);"
                       "  color: %4;"
                       "  border: 1px solid rgba(%1, %2, %3, 195);"
                       "  border-radius: 4px;"
                       "  padding: 4px 12px;"
                       "  font-weight: 600;"
                       "}"
                       "QPushButton#factoryResetConfirmBtn:hover {"
                       "  background-color: rgba(%1, %2, %3, 205);"
                       "  border: 1px solid %5;"
                       "  color: #ffffff;"
                       "}"
                       "QPushButton#factoryResetConfirmBtn:pressed {"
                       "  background-color: %5;"
                       "  color: #ffffff;"
                       "}"
                       "QPushButton#factoryResetConfirmBtn:disabled {"
                       "  background-color: transparent;"
                       "  color: rgba(154, 164, 174, 115);"
                       "  border: 1px solid %6;"
                       "}")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue())
            .arg(redText, redCol.name(), borderCol));

    connect(typeEdit, &QLineEdit::textChanged, &dlg, [confirmBtn](const QString &txt) {
        confirmBtn->setEnabled(txt.trimmed().compare(QLatin1String("RESET"), Qt::CaseInsensitive) == 0);
    });
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(confirmBtn, &QPushButton::clicked, &dlg, &QDialog::accept);

    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(confirmBtn);
    pinConfirmDialogButtons(dlg, btnRow);

    fitDialogToContent(dlg, dialogWidth);
    typeEdit->setFocus();
    if (dlg.exec() != QDialog::Accepted) {
        return false;
    }
    if (removeXbpsPackagesOut) {
        *removeXbpsPackagesOut = (removeXbpsCheck && removeXbpsCheck->isChecked());
    }
    if (clearTranslationsOut) {
        *clearTranslationsOut = (clearTransCheck && clearTransCheck->isChecked());
    }
    return true;
}

bool MainWindow::confirmFactoryResetFinalDialog(QWidget *parent,
                                                int targetCount,
                                                const QStringList &xbpsPackagesToRemove) const
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QColor redCol = m_critColor;
    const QString redText = dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d");

    ConfirmDialog dlg(parent ? parent : const_cast<MainWindow *>(this));
    dlg.setWindowTitle(tr("Final Confirmation"));
    dlg.setWindowIcon(windowIcon());
    UiSound::play(UiSound::Cue::Warning);

    QFont titleFont = dlg.font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1.5);

    int dialogWidth = 0;
    auto *layout = setupConfirmDialog(dlg, dialogWidth, 560);
    const int contentW = confirmDialogContentWidth(dialogWidth);
    const int headerTextW = contentW - 50;

    auto *hdrRow = new QHBoxLayout();
    hdrRow->setContentsMargins(0, 0, 0, 0);
    hdrRow->setSpacing(10);
    hdrRow->addWidget(
        makeDialogHeaderIcon(&dlg, QStringLiteral("dialog-warning"), dlg.devicePixelRatioF()),
        0,
        Qt::AlignLeft | Qt::AlignTop);

    auto *hdrCol = new QVBoxLayout();
    hdrCol->setContentsMargins(0, 0, 0, 0);
    hdrCol->setSpacing(5);

    auto *title = new QLabel(tr("Are you really sure you want to reset Nexoid?"), &dlg);
    title->setFont(titleFont);
    title->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(redText));
    fixWrappedLabelHeight(title, headerTextW);
    hdrCol->addWidget(title, 0, Qt::AlignLeft);

    QString bodyText;
    if (!xbpsPackagesToRemove.isEmpty()) {
        const QString pkgPreview = xbpsPackagesToRemove.size() > 8
            ? tr("%1, +%2 more").arg(xbpsPackagesToRemove.mid(0, 8).join(QStringLiteral(", "))).arg(xbpsPackagesToRemove.size() - 8)
            : xbpsPackagesToRemove.join(QStringLiteral(", "));
        bodyText = tr("This action cannot be undone: %1 Nexoid item(s) and %2 XBPS package(s) installed via Nexoid (%3) will be permanently removed, then KDE Plasma will refresh and Nexoid will close.")
                       .arg(targetCount)
                       .arg(xbpsPackagesToRemove.size())
                       .arg(pkgPreview);
    } else {
        bodyText = tr("This action cannot be undone: all %1 Nexoid item(s) listed previously will be permanently erased, then KDE Plasma will refresh and Nexoid will close.")
                       .arg(targetCount);
    }
    auto *body = new QLabel(bodyText, &dlg);
    applyMutedPalette(body);
    fixWrappedLabelHeight(body, headerTextW);
    hdrCol->addWidget(body, 0, Qt::AlignLeft);

    hdrRow->addLayout(hdrCol);
    hdrRow->addStretch(1);
    layout->addLayout(hdrRow);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 4, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")), tr("Cancel"), &dlg);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    cancelBtn->setDefault(true);

    auto *yesBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")), tr("Yes, Reset Nexoid"), &dlg);
    yesBtn->setObjectName(QStringLiteral("factoryResetFinalBtn"));
    yesBtn->setIconSize(QSize(16, 16));
    yesBtn->setMinimumHeight(30);
    yesBtn->setStyleSheet(
        QStringLiteral("QPushButton#factoryResetFinalBtn {"
                       "  background-color: rgba(%1, %2, %3, 55);"
                       "  color: %4;"
                       "  border: 1px solid rgba(%1, %2, %3, 195);"
                       "  border-radius: 4px;"
                       "  padding: 4px 12px;"
                       "  font-weight: 600;"
                       "}"
                       "QPushButton#factoryResetFinalBtn:hover {"
                       "  background-color: rgba(%1, %2, %3, 205);"
                       "  border: 1px solid %5;"
                       "  color: #ffffff;"
                       "}"
                       "QPushButton#factoryResetFinalBtn:pressed {"
                       "  background-color: %5;"
                       "  color: #ffffff;"
                       "}")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue())
            .arg(redText, redCol.name()));

    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(yesBtn, &QPushButton::clicked, &dlg, &QDialog::accept);

    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(yesBtn);
    pinConfirmDialogButtons(dlg, btnRow);

    fitDialogToContent(dlg, dialogWidth);
    return dlg.exec() == QDialog::Accepted;
}

bool MainWindow::performFactoryResetNexoid(QWidget *parent)
{
    if (m_maintenancePanel && m_maintenancePanel->isRunning()) {
        showMessage(KMessageWidget::Warning,
                    tr("Stop the running Maintenance job before performing a factory reset."),
                    true);
        return false;
    }
    if (m_servicesPanel && m_servicesPanel->isBusy()) {
        showMessage(KMessageWidget::Warning,
                    tr("Wait for the active Services operation to finish before performing a factory reset."),
                    true);
        return false;
    }
    if (m_xbpsActionBusy || m_uninstallBusy || m_appImageActionBusy || m_kdeRefreshBusy || m_updateApplyBusy) {
        showMessage(KMessageWidget::Warning,
                    tr("Wait for the active Nexoid operation to finish before performing a factory reset."),
                    true);
        return false;
    }

    const QVector<NexoidResetTarget> baseTargets =
        ResetEngine::collectNexoidFactoryResetTargets({}, {}, {}, {}, {}, {}, false);

    // Detect currently installed, removable XBPS packages tracked in Nexoid's install history
    QStringList nexoidXbpsPackages;
    const QHash<QString, NexoidInstalledRecord> history = XbpsInstallHistory::load();
    if (!history.isEmpty()) {
        QSet<QString> installedSet;
        const QString xbpsQuery = QStandardPaths::findExecutable(QStringLiteral("xbps-query"));
        if (!xbpsQuery.isEmpty()) {
            QProcess proc;
            proc.start(xbpsQuery, {QStringLiteral("-l")});
            if (proc.waitForFinished(8000) && proc.exitCode() == 0) {
                const QString out = QString::fromUtf8(proc.readAllStandardOutput());
                for (const QString &raw : out.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                    const QStringList cols = raw.simplified().split(QLatin1Char(' '));
                    if (cols.size() >= 2 && cols[0] == QLatin1String("ii")) {
                        QString pkgName, pkgVer;
                        XbpsRepoEngine::splitPkgVer(cols[1], &pkgName, &pkgVer);
                        if (!pkgName.isEmpty()) {
                            installedSet.insert(pkgName);
                        }
                    }
                }
            }
        }
        for (auto it = history.constBegin(); it != history.constEnd(); ++it) {
            const QString &pkg = it.key();
            if (!installedSet.contains(pkg)) {
                continue;
            }
            DesktopAppInfo probe;
            probe.desktopId = pkg;
            probe.name = pkg;
            probe.xbpsPackage = pkg;
            probe.origin = AppOrigin::Native;
            if (!UninstallEngine::isProtectedFromUninstall(probe, nullptr, false)) {
                nexoidXbpsPackages.append(pkg);
            }
        }
        nexoidXbpsPackages.sort(Qt::CaseInsensitive);
    }

    bool removeXbpsPackages = false;
    bool clearTranslationsDb = false;
    if (!confirmFactoryResetNexoidDialog(
            parent, baseTargets, nexoidXbpsPackages, &removeXbpsPackages, &clearTranslationsDb)) {
        return false;
    }

    const QVector<NexoidResetTarget> targets = clearTranslationsDb
        ? ResetEngine::collectNexoidFactoryResetTargets({}, {}, {}, {}, {}, {}, true)
        : baseTargets;

    const QStringList xbpsToRemove = removeXbpsPackages ? nexoidXbpsPackages : QStringList();

    // Second final confirmation guard before executing any deletion or sudo prompt
    if (!confirmFactoryResetFinalDialog(parent, targets.size(), xbpsToRemove)) {
        return false;
    }

    // Request sudo up front if /nexoidappimg or XBPS package removal requires root
    bool needsSudoForAppImg = false;
    for (const NexoidResetTarget &t : targets) {
        if (t.requiresRoot) {
            needsSudoForAppImg = true;
            break;
        }
    }
    const bool needsSudo = needsSudoForAppImg || !xbpsToRemove.isEmpty();

    QString sudoPassword;
    if (needsSudo) {
        QString sudoAction;
        if (needsSudoForAppImg && !xbpsToRemove.isEmpty()) {
            sudoAction = tr("to remove /nexoidappimg and uninstall %1 XBPS package(s)").arg(xbpsToRemove.size());
        } else if (!xbpsToRemove.isEmpty()) {
            sudoAction = tr("to uninstall %1 XBPS package(s) installed via Nexoid").arg(xbpsToRemove.size());
        } else {
            sudoAction = tr("to completely remove /nexoidappimg");
        }
        if (!promptSudoPasswordForAction(sudoAction, &sudoPassword)) {
            showMessage(KMessageWidget::Information,
                        tr("Factory reset cancelled — no Nexoid files were deleted."),
                        true);
            return false;
        }
    }

    // Stop active background workers before deleting data files
    stopRescanWorker();
    stopSizeWorker();
    stopXbpsCatalogWorker();
    if (m_servicesPanel) {
        m_servicesPanel->stopWorkers();
    }
    if (m_maintenancePanel) {
        m_maintenancePanel->stopIfRunning(true);
    }

    QApplication::setOverrideCursor(Qt::WaitCursor);
    if (parent) {
        parent->setEnabled(false);
    }

    bool xbpsDesktopRemoved = false;
    if (!xbpsToRemove.isEmpty()) {
        QEventLoop xbpsLoop;
        XbpsActionResult xbpsResult;
        QString pwCopy = sudoPassword;
        QThread *xbpsThread = QThread::create([xbpsToRemove, pwCopy, &xbpsResult]() mutable {
            XbpsRemoveOptions rmOpts;
            rmOpts.removeUnusedDeps = true;
            rmOpts.removeUserConfigs = false;
            rmOpts.cleanEmptyDirs = true;
            rmOpts.allowProtectedSystem = false;
            rmOpts.triggerRefreshApps = false;
            xbpsResult = XbpsRepoEngine::removePackages(xbpsToRemove, rmOpts, pwCopy);
            pwCopy.fill(QChar::Null);
        });
        pwCopy.fill(QChar::Null);
        connect(xbpsThread, &QThread::finished, &xbpsLoop, &QEventLoop::quit);
        connect(xbpsThread, &QThread::finished, xbpsThread, &QObject::deleteLater);
        xbpsThread->start();
        xbpsLoop.exec();
        xbpsDesktopRemoved = xbpsResult.desktopRefreshRecommended || !xbpsResult.detectedDesktopFiles.isEmpty();
    }

    const NexoidFactoryResetReport report =
        ResetEngine::executeNexoidFactoryReset(targets, sudoPassword);
    sudoPassword.fill(QChar::Null);

    // Wipe cached audio paths, translation DB cache & KSharedConfig in-memory state and prevent recreating nexoidrc on exit
    m_skipSaveSettingsOnClose = true;
    UiSound::clearCachedPaths();
    if (clearTranslationsDb) {
        TranslationEngine::clearMemoryCache();
    }
    KSharedConfig::openConfig(QStringLiteral("nexoidrc"))->reparseConfiguration();

    // Run full built-in KDE Plasma refresh (icon caches, desktop DB, ksycoca6, kded6 & plasmashell)
    // on a worker thread while keeping the Wayland event loop alive, then close Nexoid automatically.
    const bool desktopFilesRemoved = report.desktopFilesRemoved || xbpsDesktopRemoved;
    QEventLoop refreshLoop;
    QThread *refreshThread = QThread::create([desktopFilesRemoved]() {
        if (KdeRefreshEngine::canRefreshInCurrentSession()) {
            KdeRefreshEngine::refreshKdeDesktop();
        } else if (desktopFilesRemoved) {
            const QString appsDir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                + QStringLiteral("/applications");
            const QString updBin = QStandardPaths::findExecutable(QStringLiteral("update-desktop-database"));
            if (!updBin.isEmpty() && QDir(appsDir).exists()) {
                QProcess::execute(updBin, {appsDir});
            }
            const QString sycocaBin = QStandardPaths::findExecutable(QStringLiteral("kbuildsycoca6"));
            if (!sycocaBin.isEmpty()) {
                QProcess p;
                QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
                env.insert(QStringLiteral("XDG_MENU_PREFIX"), QStringLiteral("plasma-"));
                p.setProcessEnvironment(env);
                p.start(sycocaBin, {QStringLiteral("--noincremental")});
                p.waitForFinished(15000);
            }
        }
    });
    connect(refreshThread, &QThread::finished, &refreshLoop, &QEventLoop::quit);
    connect(refreshThread, &QThread::finished, refreshThread, &QObject::deleteLater);
    refreshThread->start();
    refreshLoop.exec();

    if (parent) {
        parent->setEnabled(true);
    }
    QApplication::restoreOverrideCursor();

    // Close Nexoid cleanly right after the Settings dialog unwinds (with m_skipSaveSettingsOnClose = true)
    QTimer::singleShot(0, this, &QWidget::close);
    return true;
}

bool MainWindow::confirmDangerZoneToggle(QWidget *parent,
                                         const QString &optionTitle,
                                         const QString &summary,
                                         const QStringList &riskBullets) const
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QColor redCol = m_critColor;
    const QString redText = dark ? QStringLiteral("#ff7b86") : QStringLiteral("#b51f2d");

    ConfirmDialog dlg(parent ? parent : const_cast<MainWindow *>(this));
    dlg.setWindowTitle(tr("Danger Zone Confirmation"));
    dlg.setWindowIcon(windowIcon());
    UiSound::play(UiSound::Cue::Warning);

    const QFontMetrics regularFm(dlg.font());
    QFont titleFont = dlg.font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1.5);
    const QFontMetrics titleFm(titleFont);
    QFont boldFont = dlg.font();
    boldFont.setBold(true);
    const QFontMetrics boldFm(boldFont);

    // Keep Danger Zone confirmations compact (~580–620 px) so multi-sentence
    // risk bullets wrap neatly into readable paragraphs instead of stretching
    // across the screen.
    int preferredContentW = qMax(560, titleFm.horizontalAdvance(tr("Enable dangerous setting?")) + 50 + 4);
    preferredContentW = qMax(preferredContentW, boldFm.horizontalAdvance(optionTitle) + 50 + 4);
    preferredContentW = qMax(preferredContentW,
                             boldFm.horizontalAdvance(tr("Specific risks if you enable this:")) + 26);
    preferredContentW = qMin(preferredContentW, 620);

    int dialogWidth = 0;
    auto *layout = setupConfirmDialog(dlg, dialogWidth, preferredContentW);

    const int contentW = confirmDialogContentWidth(dialogWidth);
    const int cardInnerW = contentW - 22;
    const int headerTextW = contentW - 50;
    auto fixWrappedHeight = [contentW](QLabel *lbl, int maxW = -1) {
        fixWrappedLabelHeight(lbl, maxW > 0 ? maxW : contentW);
    };

    auto *hdrRow = new QHBoxLayout();
    hdrRow->setContentsMargins(0, 0, 0, 0);
    hdrRow->setSpacing(10);
    hdrRow->addWidget(
        makeDialogHeaderIcon(&dlg, QStringLiteral("dialog-warning"), dlg.devicePixelRatioF()),
        0,
        Qt::AlignLeft | Qt::AlignTop);

    auto *hdrCol = new QVBoxLayout();
    hdrCol->setContentsMargins(0, 0, 0, 0);
    hdrCol->setSpacing(2);

    auto *title = new QLabel(tr("Enable dangerous setting?"), &dlg);
    title->setFont(titleFont);
    title->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(redText));
    fixWrappedHeight(title, headerTextW);
    hdrCol->addWidget(title, 0, Qt::AlignLeft);

    auto *optLabel = new QLabel(optionTitle, &dlg);
    optLabel->setFont(boldFont);
    fixWrappedHeight(optLabel, headerTextW);
    hdrCol->addWidget(optLabel, 0, Qt::AlignLeft);

    auto *sumLabel = new QLabel(summary, &dlg);
    applyMutedPalette(sumLabel);
    fixWrappedHeight(sumLabel, headerTextW);
    hdrCol->addWidget(sumLabel, 0, Qt::AlignLeft);

    hdrRow->addLayout(hdrCol);
    hdrRow->addStretch(1);
    layout->addLayout(hdrRow);

    auto *riskCard = new QFrame(&dlg);
    riskCard->setObjectName(QStringLiteral("dangerConfirmCard"));
    riskCard->setStyleSheet(
        QStringLiteral("QFrame#dangerConfirmCard {"
                       " background-color: rgba(%1, %2, %3, 30);"
                       " border: 1px solid rgba(%1, %2, %3, 195);"
                       " border-radius: 6px;"
                       "}")
            .arg(redCol.red())
            .arg(redCol.green())
            .arg(redCol.blue()));
    auto *riskLayout = new QVBoxLayout(riskCard);
    riskLayout->setContentsMargins(10, 7, 10, 7);
    riskLayout->setSpacing(3);

    auto *riskHdr = new QLabel(tr("Specific risks if you enable this:"), riskCard);
    riskHdr->setFont(boldFont);
    riskHdr->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(redText));
    fixWrappedHeight(riskHdr, cardInnerW);
    riskLayout->addWidget(riskHdr);

    for (const QString &bullet : riskBullets) {
        auto *bulletLbl = new QLabel(QStringLiteral("• ") + bullet, riskCard);
        bulletLbl->setTextFormat(Qt::PlainText);
        bulletLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(redText));
        fixWrappedHeight(bulletLbl, cardInnerW);
        riskLayout->addWidget(bulletLbl);
    }
    layout->addWidget(riskCard);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *cancelBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-cancel")),
                                      tr("Cancel"),
                                      &dlg);
    cancelBtn->setIconSize(QSize(16, 16));
    cancelBtn->setMinimumHeight(30);
    cancelBtn->setDefault(true);
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    btnRow->addWidget(cancelBtn);

    auto *enableBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-warning")),
                                      tr("Enable Anyway"),
                                      &dlg);
    enableBtn->setIconSize(QSize(16, 16));
    enableBtn->setMinimumHeight(30);
    connect(enableBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    btnRow->addWidget(enableBtn);
    pinConfirmDialogButtons(dlg, btnRow);

    fitDialogToContent(dlg, dialogWidth);
    return dlg.exec() == QDialog::Accepted;
}

void MainWindow::onAbout()
{
    const KAboutData about = KAboutData::applicationData();
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString muted = dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c");
    const QColor brandCol = m_brandAccent;
    const QColor accent = palette().color(QPalette::Active, QPalette::Highlight);
    const QString linkCol = accent.name();

    if (m_activeTopDialog) {
        m_activeTopDialog->reject();
    }

    QDialog dialog(this);
    m_activeTopDialog = &dialog;
    configureFixedDialogChrome(dialog);
    dialog.setWindowTitle(tr("About Nexoid"));
    dialog.setWindowIcon(windowIcon());
    int targetWidth = 588;
    int targetHeight = 560;
    if (QScreen *scr = screen()) {
        const QRect avail = scr->availableGeometry();
        targetWidth = qMin(targetWidth, qMax(480, static_cast<int>(avail.width() * 0.88)));
        targetHeight = qMin(targetHeight, static_cast<int>(avail.height() * 0.82));
    }
    targetHeight = qMax(440, targetHeight);
    dialog.setFixedSize(targetWidth, targetHeight);

    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);

    // ---- Scrollable Breeze card area (matches Settings) ----
    auto *scrollArea = new QScrollArea(&dialog);
    scrollArea->setObjectName(QStringLiteral("aboutScrollArea"));
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setWidgetResizable(true);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scrollArea->setStyleSheet(buildTransparentScrollAreaCss(QStringLiteral("aboutScrollArea"), accent));

    auto *scrollContent = new QWidget(scrollArea);
    auto *contentLayout = new QVBoxLayout(scrollContent);
    contentLayout->setContentsMargins(2, 0, 6, 2);
    contentLayout->setSpacing(10);
    scrollArea->setWidget(scrollContent);
    layout->addWidget(scrollArea, 1);

    // ---- Brand header card (inside scroll area) ----
    auto *headerCard = new QFrame(scrollContent);
    headerCard->setObjectName(QStringLiteral("aboutHeader"));
    headerCard->setStyleSheet(
        QStringLiteral("QFrame#aboutHeader {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px; }")
            .arg(cardBg, borderCol));
    auto *headerLayout = new QHBoxLayout(headerCard);
    headerLayout->setContentsMargins(14, 12, 14, 12);
    headerLayout->setSpacing(14);

    QIcon logo = about.programLogo().value<QIcon>();
    if (logo.isNull()) {
        logo = QIcon::fromTheme(QStringLiteral("nexoid-brand"), windowIcon());
    }
    auto *logoLabel = new QLabel(headerCard);
    logoLabel->setFixedSize(76, 76);
    logoLabel->setAlignment(Qt::AlignCenter);
    logoLabel->setStyleSheet(QStringLiteral("background: transparent;"));
    logoLabel->setPixmap(logo.pixmap(QSize(76, 76), dialog.devicePixelRatioF()));
    headerLayout->addWidget(logoLabel, 0, Qt::AlignVCenter);

    auto *titleWrap = new QWidget(headerCard);
    titleWrap->setStyleSheet(QStringLiteral("background: transparent;"));
    auto *titleCol = new QVBoxLayout(titleWrap);
    titleCol->setContentsMargins(0, 0, 0, 0);
    titleCol->setSpacing(2);

    auto *titleRow = new QHBoxLayout();
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(10);

    auto *titleLabel = new QLabel(QStringLiteral("Nexoid"), titleWrap);
    titleLabel->setFont(brandWordmarkFont(1.75));
    titleLabel->setStyleSheet(QStringLiteral("background: transparent;"));
    titleRow->addWidget(titleLabel, 0, Qt::AlignVCenter);

    auto *versionPill = new QLabel(QStringLiteral("v") + about.version(), titleWrap);
    QFont pillFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    pillFont.setBold(true);
    pillFont.setPointSize(8);
    versionPill->setFont(pillFont);
    versionPill->setStyleSheet(
        QStringLiteral("background-color: rgba(%1, %2, %3, 38);"
                       " color: %4;"
                       " border: 1px solid rgba(%1, %2, %3, 145);"
                       " padding: 2px 9px;"
                       " border-radius: 9px;")
            .arg(brandCol.red())
            .arg(brandCol.green())
            .arg(brandCol.blue())
            .arg(brandCol.name()));
    titleRow->addWidget(versionPill, 0, Qt::AlignVCenter);
    titleRow->addStretch(1);
    titleCol->addLayout(titleRow);

    auto *subtitleLabel = new QLabel(
        tr("Multi-purpose tool for Void Linux with KDE Plasma"),
        titleWrap);
    QFont subtitleFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    subtitleFont.setPointSize(9);
    subtitleLabel->setFont(subtitleFont);
    subtitleLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(muted));
    const int aboutHeaderTextW = qMax(220, targetWidth - 28 - 8 - 9 - 28 - 76 - 14 - 4);
    fixWrappedLabelHeight(subtitleLabel, aboutHeaderTextW);
    titleCol->addWidget(subtitleLabel);

    headerLayout->addWidget(titleWrap, 1, Qt::AlignVCenter);
    contentLayout->addWidget(headerCard);

    const QString cardStyle =
        QStringLiteral("QGroupBox#aboutCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px;"
                       " margin-top: 10px;"
                       " padding-top: 8px;"
                       " font-weight: 600;"
                       "}"
                       "QGroupBox#aboutCard::title {"
                       " subcontrol-origin: margin;"
                       " subcontrol-position: top left;"
                       " left: 12px;"
                       " padding: 0 6px;"
                       "}"
                       "QGroupBox#aboutCard QLabel {"
                       " font-weight: normal;"
                       " background: transparent;"
                       "}")
            .arg(cardBg, borderCol);

    auto makeDivider = [&borderCol](QWidget *parent) {
        auto *div = new QFrame(parent);
        div->setFrameShape(QFrame::NoFrame);
        div->setFixedHeight(1);
        div->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
        return div;
    };

    auto makeLinkLabel = [this, &linkCol](const QString &url, const QString &label, QWidget *parent) {
        auto *lbl = new QLabel(
            QStringLiteral("<a href=\"%1\" style=\"color:%2; text-decoration:none;\">%3</a>")
                .arg(url, linkCol, label.isEmpty() ? url : label),
            parent);
        lbl->setTextFormat(Qt::RichText);
        lbl->setTextInteractionFlags(Qt::TextBrowserInteraction);
        lbl->setOpenExternalLinks(false);
        lbl->setCursor(Qt::PointingHandCursor);
        lbl->setStyleSheet(QStringLiteral("background: transparent;"));
        connect(lbl, &QLabel::linkActivated, this, [this](const QString &href) {
            if (!href.isEmpty()) {
                openExternalUrl(href);
            }
        });
        return lbl;
    };

    auto escapeMnemonic = [](QString s) {
        return s.replace(QLatin1Char('&'), QStringLiteral("&&"));
    };

    // ---- Card 1: Author & Repository ----
    auto *authorBox = new QGroupBox(escapeMnemonic(tr("Author & Repository")), scrollContent);
    authorBox->setObjectName(QStringLiteral("aboutCard"));
    authorBox->setStyleSheet(cardStyle);
    auto *authorLayout = new QVBoxLayout(authorBox);
    authorLayout->setContentsMargins(12, 8, 12, 12);
    authorLayout->setSpacing(8);

    const QString authorName = about.authors().isEmpty()
        ? QStringLiteral("NityGS")
        : about.authors().first().name();

    auto *devRow = new QHBoxLayout();
    devRow->setContentsMargins(0, 0, 0, 0);
    devRow->setSpacing(10);
    auto *devKey = new QLabel(tr("Developer"), authorBox);
    devKey->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(muted));
    devRow->addWidget(devKey, 0, Qt::AlignVCenter);
    devRow->addStretch(1);
    devRow->addWidget(makeLinkLabel(QStringLiteral("https://github.com/NityGS"), authorName, authorBox),
                      0, Qt::AlignVCenter);
    authorLayout->addLayout(devRow);

    if (!about.homepage().isEmpty()) {
        authorLayout->addWidget(makeDivider(authorBox));
        auto *repoRow = new QHBoxLayout();
        repoRow->setContentsMargins(0, 0, 0, 0);
        repoRow->setSpacing(10);
        auto *repoKey = new QLabel(tr("GitHub"), authorBox);
        repoKey->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(muted));
        repoRow->addWidget(repoKey, 0, Qt::AlignVCenter);
        repoRow->addStretch(1);
        repoRow->addWidget(makeLinkLabel(about.homepage(), about.homepage(), authorBox),
                           0, Qt::AlignVCenter);
        authorLayout->addLayout(repoRow);
    }
    contentLayout->addWidget(authorBox);

    // ---- Card 2: Overview ----
    auto *overviewBox = new QGroupBox(escapeMnemonic(tr("Overview")), scrollContent);
    overviewBox->setObjectName(QStringLiteral("aboutCard"));
    overviewBox->setStyleSheet(cardStyle);
    auto *overviewLayout = new QVBoxLayout(overviewBox);
    overviewLayout->setContentsMargins(12, 8, 12, 12);
    overviewLayout->setSpacing(6);

    auto *overviewLbl = new QLabel(
        tr("Nexoid is a native Qt 6 / KDE Frameworks 6 (Breeze) multi-purpose tool for Void Linux with KDE Plasma 6. "
           "It inspects and resets installed applications (XBPS, Flatpak, local builds, and AppImages), manages host XBPS "
           "repositories with 3-phase pre-install security verification and reverse-dependency conflict detection, installs "
           "and updates isolated AppImages under /nexoidappimg, cleans orphan leftovers, broken launchers, and dangling symlinks, "
           "manages Void Linux runit services with live /proc telemetry and conflict guards, runs full native Void Linux + KDE "
           "system maintenance with local exclusions and dynamic multi-kernel initramfs regeneration, and includes built-in "
           "KDE Plasma refresh and in-app updates."),
        overviewBox);
    overviewLbl->setWordWrap(true);
    overviewLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
    overviewLayout->addWidget(overviewLbl);
    contentLayout->addWidget(overviewBox);

    // ---- Card 3: Third-party components ----
    auto *thirdBox = new QGroupBox(escapeMnemonic(tr("Third-party components")), scrollContent);
    thirdBox->setObjectName(QStringLiteral("aboutCard"));
    thirdBox->setStyleSheet(cardStyle);
    auto *thirdLayout = new QVBoxLayout(thirdBox);
    thirdLayout->setContentsMargins(12, 8, 12, 12);
    thirdLayout->setSpacing(8);

    QFont smallFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    smallFont.setPointSize(9);
    QFont licFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    licFont.setPointSize(8);

    struct ComponentSpec
    {
        QString name;
        QString who;
        QString license;
        QString url;
    };
    const QVector<ComponentSpec> components = {
        {QStringLiteral("Qt 6"), QStringLiteral("The Qt Company"),
         QStringLiteral("LGPLv3"), QStringLiteral("https://www.qt.io")},
        {QStringLiteral("KDE Frameworks 6"), QStringLiteral("KDE Community"),
         QStringLiteral("LGPLv2.1+"), QStringLiteral("https://develop.kde.org/products/frameworks/")},
        {QStringLiteral("Breeze icons"), QStringLiteral("KDE"),
         QStringLiteral("LGPLv3"), QStringLiteral("https://develop.kde.org/frameworks/breeze-icons/")},
        {QStringLiteral("Zstandard (libzstd)"), QStringLiteral("Meta / Facebook"),
         QStringLiteral("BSD-3-Clause / GPLv2"), QStringLiteral("https://facebook.github.io/zstd/")},
        {QStringLiteral("Sora Font"), QStringLiteral("Jonathan Barnbrook & Julián Moncada"),
         QStringLiteral("SIL OFL 1.1"), QStringLiteral("https://github.com/sora-xor/sora-font")},
    };

    for (int i = 0; i < components.size(); ++i) {
        if (i > 0) {
            thirdLayout->addWidget(makeDivider(thirdBox));
        }
        const auto &c = components.at(i);

        auto *topRow = new QHBoxLayout();
        topRow->setContentsMargins(0, 0, 0, 0);
        topRow->setSpacing(8);

        auto *nameLbl = new QLabel(
            QStringLiteral("<b>%1</b> <span style=\"color:%2;\">— %3</span>")
                .arg(c.name.toHtmlEscaped(), muted, c.who.toHtmlEscaped()),
            thirdBox);
        nameLbl->setWordWrap(true);
        topRow->addWidget(nameLbl, 1, Qt::AlignVCenter);

        auto *licPill = new QLabel(c.license, thirdBox);
        licPill->setFont(licFont);
        licPill->setStyleSheet(
            QStringLiteral("color: %1; border: 1px solid %2; border-radius: 4px;"
                           " padding: 1px 6px; background: transparent;")
                .arg(muted, borderCol));
        topRow->addWidget(licPill, 0, Qt::AlignVCenter);
        thirdLayout->addLayout(topRow);

        auto *urlLbl = makeLinkLabel(c.url, c.url, thirdBox);
        urlLbl->setFont(smallFont);
        thirdLayout->addWidget(urlLbl);
    }
    contentLayout->addWidget(thirdBox);

    // ---- Card 4: License ----
    auto *licenseBox = new QGroupBox(escapeMnemonic(tr("License")), scrollContent);
    licenseBox->setObjectName(QStringLiteral("aboutCard"));
    licenseBox->setStyleSheet(cardStyle);
    auto *licenseLayout = new QVBoxLayout(licenseBox);
    licenseLayout->setContentsMargins(12, 8, 12, 12);
    licenseLayout->setSpacing(6);

    auto *copyLbl = new QLabel(tr("© 2026 NityGS & Nexoid contributors."), licenseBox);
    QFont copyFont = copyLbl->font();
    copyFont.setBold(true);
    copyLbl->setFont(copyFont);
    licenseLayout->addWidget(copyLbl);

    auto *gplLbl = new QLabel(
        tr("This program is free software: you can redistribute it and/or modify it "
           "under the terms of the GNU General Public License, version 3 (GPLv3)."),
        licenseBox);
    gplLbl->setWordWrap(true);
    gplLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(muted));
    licenseLayout->addWidget(gplLbl);

    auto *gplLink = makeLinkLabel(
        QStringLiteral("https://www.gnu.org/licenses/gpl-3.0.html"),
        QStringLiteral("https://www.gnu.org/licenses/gpl-3.0.html"),
        licenseBox);
    gplLink->setFont(smallFont);
    licenseLayout->addWidget(gplLink);
    contentLayout->addWidget(licenseBox);

    contentLayout->addStretch(1);

    // ---- Footer button row (pinned below scroll area) ----
    layout->addWidget(makeDivider(&dialog));

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->addStretch(1);

    auto *closeBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-close")), tr("Close"), &dialog);
    closeBtn->setIconSize(QSize(16, 16));
    closeBtn->setMinimumHeight(30);
    closeBtn->setDefault(true);
    connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    btnRow->addWidget(closeBtn);
    layout->addLayout(btnRow);

    dialog.exec();
}


// ============================================================================
// AppImage Manager tab, actions & Install / Update dialogs
// ============================================================================

