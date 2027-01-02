#include "mainwindow.h"

#include "maintenancepanel.h"
#include "runitservicespanel.h"
#include "translationengine.h"
#include "uihelpers.h"
#include "uisound.h"
#include "xbpscatalogmodel.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QEasingCurve>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTabWidget>
#include <QThread>
#include <QTime>
#include <QTimer>
#include <QTreeView>
#include <QTreeWidget>
#include <QUrl>
#include <QVariantAnimation>
#include <QVBoxLayout>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <utility>

using namespace NexoidUi;

void MainWindow::onTabChanged(int /*index*/)
{
    collapseAllDetailsPanels();
    updateRescanButtonContext();
    ensureActiveWorkspaceLoaded();
}

void MainWindow::stopXbpsCatalogWorker()
{
    ++m_xbpsCatalogGeneration;
    if (m_xbpsCatalogCancel) {
        m_xbpsCatalogCancel->store(true, std::memory_order_relaxed);
    }
    if (m_xbpsCatalogThread) {
        QPointer<QThread> thread = m_xbpsCatalogThread;
        m_xbpsCatalogThread = nullptr;
        thread->requestInterruption();
        if (thread->isRunning()) {
            thread->wait(3000);
        }
    }
}

void MainWindow::setXbpsCatalogLoading(bool loading)
{
    m_xbpsCatalogLoading = loading;
    if (loading) {
        beginWindowLoading(QStringLiteral("xbps_catalog"),
                           tr("Reading configured XBPS repositories from this host…"));
        if (m_xbpsDetailsCard) {
            m_xbpsDetailsCard->hide();
        }
    } else {
        endWindowLoading(QStringLiteral("xbps_catalog"));
    }
}

void MainWindow::animateXbpsProgressCard(bool show)
{
    if (!m_xbpsProgressCard) {
        return;
    }

    if (m_xbpsProgressAnim) {
        m_xbpsProgressAnim->stop();
        m_xbpsProgressAnim->deleteLater();
        m_xbpsProgressAnim = nullptr;
    }

    const bool offscreen = (QGuiApplication::platformName() == QLatin1String("offscreen"));
    const bool tabVisible = m_xbpsProgressCard->parentWidget() && m_xbpsProgressCard->parentWidget()->isVisible();
    if (offscreen || !tabVisible) {
        m_xbpsProgressHiding = false;
        m_xbpsProgressCard->setGraphicsEffect(nullptr);
        m_xbpsProgressCard->setMaximumHeight(QWIDGETSIZE_MAX);
        m_xbpsProgressCard->setVisible(show);
        return;
    }

    if (show) {
        if (!m_xbpsProgressCard->isHidden() && !m_xbpsProgressHiding
            && m_xbpsProgressCard->maximumHeight() == QWIDGETSIZE_MAX) {
            return;
        }
        m_xbpsProgressHiding = false;
        m_xbpsProgressCard->setMaximumHeight(QWIDGETSIZE_MAX);
        m_xbpsProgressCard->ensurePolished();
        if (QLayout *l = m_xbpsProgressCard->layout()) {
            l->invalidate();
            l->activate();
        }
        const int targetH = qMax(54, m_xbpsProgressCard->sizeHint().height());
        const int startH = m_xbpsProgressCard->isVisible() ? qBound(0, m_xbpsProgressCard->height(), targetH) : 0;
        const qreal startFrac = (targetH > 0) ? (static_cast<qreal>(startH) / static_cast<qreal>(targetH)) : 0.0;

        auto *opacityFx = new QGraphicsOpacityEffect(m_xbpsProgressCard);
        opacityFx->setOpacity(startFrac);
        m_xbpsProgressCard->setGraphicsEffect(opacityFx);
        m_xbpsProgressCard->setMaximumHeight(startH);
        m_xbpsProgressCard->show();

        auto *anim = new QVariantAnimation(this);
        anim->setDuration(220);
        anim->setStartValue(startFrac);
        anim->setEndValue(1.0);
        anim->setEasingCurve(QEasingCurve::OutCubic);
        m_xbpsProgressAnim = anim;

        QPointer<QFrame> cardGuard(m_xbpsProgressCard);
        QPointer<QGraphicsOpacityEffect> fxGuard(opacityFx);
        connect(anim, &QVariantAnimation::valueChanged, this, [cardGuard, fxGuard, targetH](const QVariant &val) {
            if (!cardGuard) {
                return;
            }
            const qreal t = qBound<qreal>(0.0, val.toReal(), 1.0);
            cardGuard->setMaximumHeight(static_cast<int>(std::lround(targetH * t)));
            if (fxGuard) {
                fxGuard->setOpacity(t);
            }
        });
        connect(anim, &QVariantAnimation::finished, this, [this, anim, cardGuard]() {
            if (m_xbpsProgressAnim == anim) {
                m_xbpsProgressAnim = nullptr;
            }
            anim->deleteLater();
            if (cardGuard && !m_xbpsProgressHiding) {
                cardGuard->setMaximumHeight(QWIDGETSIZE_MAX);
                cardGuard->setGraphicsEffect(nullptr);
            }
        });
        anim->start();
        return;
    }

    // Smooth animated collapse + fade-out
    if (m_xbpsProgressCard->isHidden()) {
        m_xbpsProgressHiding = false;
        return;
    }
    m_xbpsProgressHiding = true;
    const int startH = qMax(1, m_xbpsProgressCard->height() > 0
                                   ? m_xbpsProgressCard->height()
                                   : m_xbpsProgressCard->sizeHint().height());

    auto *opacityFx = new QGraphicsOpacityEffect(m_xbpsProgressCard);
    opacityFx->setOpacity(1.0);
    m_xbpsProgressCard->setGraphicsEffect(opacityFx);
    m_xbpsProgressCard->setMaximumHeight(startH);

    auto *anim = new QVariantAnimation(this);
    anim->setDuration(300);
    anim->setStartValue(1.0);
    anim->setEndValue(0.0);
    anim->setEasingCurve(QEasingCurve::InOutCubic);
    m_xbpsProgressAnim = anim;

    QPointer<QFrame> cardGuard(m_xbpsProgressCard);
    QPointer<QGraphicsOpacityEffect> fxGuard(opacityFx);
    connect(anim, &QVariantAnimation::valueChanged, this, [cardGuard, fxGuard, startH](const QVariant &val) {
        if (!cardGuard) {
            return;
        }
        const qreal t = qBound<qreal>(0.0, val.toReal(), 1.0);
        cardGuard->setMaximumHeight(static_cast<int>(std::lround(startH * t)));
        if (fxGuard) {
            fxGuard->setOpacity(t);
        }
    });
    connect(anim, &QVariantAnimation::finished, this, [this, anim, cardGuard]() {
        if (m_xbpsProgressAnim == anim) {
            m_xbpsProgressAnim = nullptr;
        }
        anim->deleteLater();
        if (cardGuard && m_xbpsProgressHiding) {
            m_xbpsProgressHiding = false;
            cardGuard->hide();
            cardGuard->setMaximumHeight(QWIDGETSIZE_MAX);
            cardGuard->setGraphicsEffect(nullptr);
        }
    });
    anim->start();
}

void MainWindow::showXbpsProgress(const XbpsProgressInfo &info)
{
    if (!m_xbpsProgressCard || !m_xbpsProgressBar || !m_xbpsProgressPhaseLabel
        || !m_xbpsProgressStatusLabel || !m_xbpsProgressPctLabel) {
        return;
    }

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString progTrackBg = dark ? QStringLiteral("#1b1e20") : QStringLiteral("#e3e7ec");
    const QColor breezeBlue = palette().color(QPalette::Active, QPalette::Highlight);

    QColor accent = breezeBlue;
    QString phaseText;
    QString statusText;

    auto withPhase = [&](const QString &label) -> QString {
        if (info.phaseCount > 0 && info.phaseIndex > 0) {
            return tr("Phase %1/%2 · %3").arg(info.phaseIndex).arg(info.phaseCount).arg(label);
        }
        return label;
    };

    switch (info.stage) {
    case XbpsProgressStage::Preparing:
        accent = m_infoColor;
        phaseText = withPhase(tr("Preparing"));
        statusText = info.currentPackage.isEmpty()
            ? tr("Preparing XBPS transaction…")
            : tr("Preparing transaction for %1…").arg(info.currentPackage);
        break;

    case XbpsProgressStage::SyncingRepos:
        accent = m_infoColor;
        phaseText = withPhase(tr("Syncing"));
        if (!info.currentPackage.isEmpty() && info.itemCount > 1) {
            statusText = tr("Synchronizing repository %1 (%2/%3)…")
                             .arg(info.currentPackage)
                             .arg(info.itemIndex)
                             .arg(info.itemCount);
        } else if (!info.currentPackage.isEmpty()) {
            statusText = tr("Synchronizing repository %1…").arg(info.currentPackage);
        } else {
            statusText = tr("Synchronizing host XBPS repositories…");
        }
        break;

    case XbpsProgressStage::Downloading: {
        accent = breezeBlue;
        phaseText = withPhase(tr("Downloading"));
        if (!info.currentPackage.isEmpty()) {
            if (info.itemCount > 1 && info.itemIndex > 0) {
                statusText = tr("Downloading %1 (%2/%3)")
                                 .arg(info.currentPackage)
                                 .arg(info.itemIndex)
                                 .arg(info.itemCount);
            } else {
                statusText = tr("Downloading %1").arg(info.currentPackage);
            }
            if (info.filePercent >= 0 && info.filePercent < 100 && info.itemCount > 1) {
                statusText += QStringLiteral(" (%1%)").arg(info.filePercent);
            }
            if (info.totalDownloadBytes > 0) {
                statusText += QStringLiteral(" · %1 / %2")
                                  .arg(formatSize(info.downloadedBytes),
                                       formatSize(info.totalDownloadBytes));
            }
        } else if (info.totalDownloadBytes > 0) {
            statusText = tr("Downloading packages (%1)…").arg(formatSize(info.totalDownloadBytes));
        } else {
            statusText = tr("Downloading XBPS packages…");
        }
        break;
    }

    case XbpsProgressStage::VerifyingIntegrity:
        accent = m_infoColor;
        phaseText = withPhase(tr("Verifying"));
        statusText = tr("Verifying RSA signatures & package integrity…");
        break;

    case XbpsProgressStage::SecurityAudit:
        accent = m_brandAccent;
        phaseText = withPhase(tr("Security Audit"));
        if (!info.currentPackage.isEmpty() && info.itemCount > 0) {
            statusText = tr("Auditing package %1/%2: %3")
                             .arg(info.itemIndex)
                             .arg(info.itemCount)
                             .arg(info.currentPackage);
        } else {
            statusText = tr("Running pre-install security audit on downloaded archives…");
        }
        break;

    case XbpsProgressStage::Unpacking:
        accent = breezeBlue;
        phaseText = withPhase(tr("Unpacking"));
        if (!info.currentPackage.isEmpty() && info.itemCount > 0) {
            statusText = tr("Unpacking %1/%2: %3")
                             .arg(info.itemIndex)
                             .arg(info.itemCount)
                             .arg(info.currentPackage);
        } else {
            statusText = tr("Unpacking verified packages…");
        }
        break;

    case XbpsProgressStage::Configuring:
        accent = breezeBlue;
        phaseText = withPhase(tr("Configuring"));
        if (!info.currentPackage.isEmpty() && info.itemCount > 0) {
            statusText = tr("Configuring %1/%2: %3")
                             .arg(info.itemIndex)
                             .arg(info.itemCount)
                             .arg(info.currentPackage);
        } else {
            statusText = tr("Configuring installed packages…");
        }
        break;

    case XbpsProgressStage::Removing:
        accent = m_critColor;
        phaseText = tr("Removing");
        if (!info.currentPackage.isEmpty() && info.itemCount > 0) {
            statusText = tr("Removing %1/%2: %3")
                             .arg(info.itemIndex)
                             .arg(info.itemCount)
                             .arg(info.currentPackage);
        } else {
            statusText = tr("Removing selected XBPS packages…");
        }
        break;

    case XbpsProgressStage::CleaningLeftovers:
        accent = m_brandAccent;
        phaseText = tr("Cleaning");
        statusText = tr("Cleaning unused user configs and empty directories…");
        break;

    case XbpsProgressStage::Finished:
        accent = m_posColor;
        phaseText = tr("Completed");
        statusText = info.currentPackage.isEmpty()
            ? tr("XBPS operation completed.")
            : info.currentPackage;
        break;
    }

    m_xbpsProgressPhaseLabel->setText(phaseText);
    m_xbpsProgressStatusLabel->setText(statusText);

    if (m_xbpsProgressMetaLabel) {
        if (!info.speedText.isEmpty() && !info.etaText.isEmpty()) {
            m_xbpsProgressMetaLabel->setText(
                QStringLiteral("%1 · %2 %3").arg(info.speedText, tr("ETA"), info.etaText));
            m_xbpsProgressMetaLabel->show();
        } else if (!info.speedText.isEmpty()) {
            m_xbpsProgressMetaLabel->setText(info.speedText);
            m_xbpsProgressMetaLabel->show();
        } else {
            m_xbpsProgressMetaLabel->hide();
        }
    }

    // Avoid reparsing QSS stylesheets on every stdout tick when the phase accent has not changed.
    if (m_xbpsProgressLastAccent != accent) {
        m_xbpsProgressLastAccent = accent;
        m_xbpsProgressPhaseLabel->setStyleSheet(
            QStringLiteral("background-color: rgba(%1, %2, %3, 38);"
                           " color: %4;"
                           " border: 1px solid rgba(%1, %2, %3, 145);"
                           " padding: 2px 8px;"
                           " border-radius: 5px;")
                .arg(accent.red())
                .arg(accent.green())
                .arg(accent.blue())
                .arg(accent.name()));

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
                .arg(progTrackBg, borderCol, accent.name()));
    }

    if (info.percent < 0) {
        if (m_xbpsProgressBar->maximum() != 0) {
            m_xbpsProgressBar->setRange(0, 0);
        }
        m_xbpsProgressPctLabel->setText(QStringLiteral("…"));
    } else {
        const int pct = qBound(0, info.percent, 100);
        if (m_xbpsProgressBar->maximum() == 0) {
            m_xbpsProgressBar->setRange(0, 100);
        }
        m_xbpsProgressBar->setValue(pct);
        m_xbpsProgressPctLabel->setText(QStringLiteral("%1%").arg(pct));
    }

    if (m_xbpsProgressCard->isHidden() || m_xbpsProgressHiding) {
        animateXbpsProgressCard(true);
    }
}

void MainWindow::finishXbpsProgress(bool success, const QString &finalText)
{
    const quint64 gen = ++m_xbpsProgressGeneration;
    if (!success) {
        hideXbpsProgress(true);
        return;
    }

    XbpsProgressInfo done;
    done.stage = XbpsProgressStage::Finished;
    done.percent = 100;
    done.currentPackage = finalText;
    showXbpsProgress(done);

    QPointer<MainWindow> guard(this);
    QTimer::singleShot(1600, this, [guard, gen]() {
        if (guard && gen == guard->m_xbpsProgressGeneration && !guard->m_xbpsActionBusy) {
            guard->hideXbpsProgress(true);
        }
    });
}

void MainWindow::hideXbpsProgress(bool animated)
{
    if (!m_xbpsProgressCard) {
        return;
    }
    if (animated) {
        animateXbpsProgressCard(false);
    } else {
        if (m_xbpsProgressAnim) {
            m_xbpsProgressAnim->stop();
            m_xbpsProgressAnim->deleteLater();
            m_xbpsProgressAnim = nullptr;
        }
        m_xbpsProgressHiding = false;
        m_xbpsProgressCard->setGraphicsEffect(nullptr);
        m_xbpsProgressCard->setMaximumHeight(QWIDGETSIZE_MAX);
        m_xbpsProgressCard->hide();
        if (m_xbpsProgressMetaLabel) {
            m_xbpsProgressMetaLabel->hide();
        }
    }
}

void MainWindow::loadXbpsCatalog(bool forceReload)
{
    if (!forceReload && m_xbpsCatalogLoaded) {
        return;
    }
    stopXbpsCatalogWorker();

    ++m_xbpsCatalogGeneration;
    const quint64 gen = m_xbpsCatalogGeneration;
    auto cancelFlag = std::make_shared<std::atomic_bool>(false);
    m_xbpsCatalogCancel = cancelFlag;

    setXbpsCatalogLoading(true);
    if (m_xbpsTitleLabel) {
        m_xbpsTitleLabel->setText(tr("Loading host XBPS repositories…"));
        styleDynamicTitlePill(m_xbpsTitlePill, m_xbpsTitleLabel, m_infoColor);
    }
    if (m_xbpsSubtitleLabel) {
        m_xbpsSubtitleLabel->setText(tr("Reading configured XBPS repositories from this host…"));
    }

    QPointer<MainWindow> guard(this);
    QThread *catThread = QThread::create([guard, gen, cancelFlag]() {
        XbpsCatalogSnapshot snap = XbpsRepoEngine::loadCatalog(cancelFlag.get());
        if (cancelFlag->load(std::memory_order_relaxed) || !guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard,
            [guard, gen, snap = std::move(snap)]() mutable {
                if (!guard || gen != guard->m_xbpsCatalogGeneration) {
                    return;
                }
                guard->m_xbpsCatalogThread = nullptr;

                guard->setXbpsCatalogLoading(false);

                if (!snap.error.isEmpty()) {
                    guard->m_xbpsTitleLabel->setText(MainWindow::tr("Could not read host XBPS repositories"));
                    styleDynamicTitlePill(guard->m_xbpsTitlePill, guard->m_xbpsTitleLabel, guard->m_critColor);
                    guard->m_xbpsSubtitleLabel->setText(snap.error);
                    guard->showMessage(KMessageWidget::Warning, snap.error, true);
                    return;
                }

                guard->m_xbpsRepos = std::move(snap.repos);
                guard->m_xbpsDetailsCache.clear();
                guard->m_xbpsCatalogLoaded = true;

                QSet<QString> liveInstalled;
                for (const XbpsPackageEntry &e : snap.packages) {
                    if (e.installed) {
                        liveInstalled.insert(e.name);
                    }
                }
                XbpsInstallHistory::pruneMissing(guard->m_nexoidXbpsHistory, liveInstalled);
                guard->m_xbpsModel->setNexoidInstalledRecords(guard->m_nexoidXbpsHistory);
                guard->m_xbpsModel->setPackages(std::move(snap.packages));
                guard->populateXbpsRepoFilter();
                guard->updateXbpsSummary();
                guard->updateXbpsActionButtons();

                guard->appendStructuredLog(
                    LogLevel::Success,
                    QStringLiteral("XBPS"),
                    MainWindow::tr("Loaded %1 XBPS packages across %2 host repositories (%3 installed · %4 installed via Nexoid).")
                        .arg(guard->m_xbpsModel->totalCount())
                        .arg(guard->m_xbpsRepos.size())
                        .arg(liveInstalled.size())
                        .arg(guard->m_xbpsModel->nexoidInstalledCount()));
            },
            Qt::QueuedConnection);
    });
    m_xbpsCatalogThread = catThread;
    connect(catThread, &QThread::finished, catThread, &QObject::deleteLater);
    catThread->start();
}

void MainWindow::populateXbpsRepoFilter()
{
    if (!m_xbpsRepoFilter) {
        return;
    }
    const QString keepRepo = m_xbpsRepoFilter->currentData().toString();
    const QSignalBlocker blocker(m_xbpsRepoFilter);
    m_xbpsRepoFilter->clear();
    m_xbpsRepoFilter->addItem(tr("All Repositories"), QStringLiteral("all"));
    for (const XbpsRepoInfo &repo : m_xbpsRepos) {
        m_xbpsRepoFilter->addItem(
            QStringLiteral("%1 (%2)").arg(repo.label).arg(repo.packageCount),
            repo.url);
    }
    const int restoreIdx = m_xbpsRepoFilter->findData(keepRepo);
    m_xbpsRepoFilter->setCurrentIndex(restoreIdx >= 0 ? restoreIdx : 0);
    m_xbpsRepoFilter->updateGeometry();
}

void MainWindow::updateXbpsSummary()
{
    if (!m_xbpsTitleLabel || !m_xbpsSubtitleLabel || !m_xbpsSelectedLabel || !m_xbpsModel || !m_xbpsProxy || !m_xbpsInstalledProxy) {
        return;
    }

    const int total = m_xbpsModel->totalCount();
    const int availShown = m_xbpsProxy->rowCount();
    const int instShown = m_xbpsInstalledProxy->rowCount();
    const int shownTotal = availShown + instShown;

    if (m_xbpsSubTabs) {
        if (m_xbpsCatalogLoaded) {
            m_xbpsSubTabs->setTabText(0, tr("Available (%1)").arg(QLocale().toString(availShown)));
            m_xbpsSubTabs->setTabText(1, tr("Installed (%1)").arg(QLocale().toString(instShown)));
        } else {
            m_xbpsSubTabs->setTabText(0, tr("Available"));
            m_xbpsSubTabs->setTabText(1, tr("Installed"));
        }
    }

    if (m_xbpsCatalogLoading) {
        m_xbpsTitleLabel->setText(tr("Loading host XBPS repositories…"));
        styleDynamicTitlePill(m_xbpsTitlePill, m_xbpsTitleLabel, m_infoColor);
        m_xbpsSubtitleLabel->setText(tr("Reading configured XBPS repositories from this host…"));
    } else if (!m_xbpsCatalogLoaded) {
        m_xbpsTitleLabel->setText(tr("XBPS host repositories"));
        styleDynamicTitlePill(m_xbpsTitlePill, m_xbpsTitleLabel, m_infoColor);
        m_xbpsSubtitleLabel->setText(
            tr("Open this tab to browse and install packages directly from the XBPS repositories configured on this host."));
    } else {
        if (shownTotal == total) {
            m_xbpsTitleLabel->setText(
                tr("%1 XBPS packages · %2 host %3")
                    .arg(QLocale().toString(total))
                    .arg(m_xbpsRepos.size())
                    .arg(m_xbpsRepos.size() == 1 ? tr("repository") : tr("repositories")));
        } else {
            m_xbpsTitleLabel->setText(
                tr("%1 shown of %2 XBPS packages · %3 host %4")
                    .arg(QLocale().toString(shownTotal), QLocale().toString(total))
                    .arg(m_xbpsRepos.size())
                    .arg(m_xbpsRepos.size() == 1 ? tr("repository") : tr("repositories")));
        }
        styleDynamicTitlePill(m_xbpsTitlePill, m_xbpsTitleLabel, m_posColor);

        QStringList repoParts;
        for (const XbpsRepoInfo &repo : m_xbpsRepos) {
            repoParts.append(QStringLiteral("%1 (%2)").arg(repo.label, QLocale().toString(repo.packageCount)));
        }
        m_xbpsSubtitleLabel->setText(
            repoParts.isEmpty()
                ? tr("No host XBPS repositories detected.")
                : tr("Host repositories: %1").arg(repoParts.join(QStringLiteral(" · "))));
    }

    const bool onInstalled = m_xbpsSubTabs && (m_xbpsSubTabs->currentIndex() == 1);
    if (m_xbpsOnlyNexoidCheck) {
        m_xbpsOnlyNexoidCheck->setVisible(onInstalled);
        const int nexoidCount = m_xbpsModel->nexoidInstalledCount();
        m_xbpsOnlyNexoidCheck->setText(
            nexoidCount > 0
                ? tr("Installed via Nexoid (%1)").arg(nexoidCount)
                : tr("Installed via Nexoid"));
    }

    if (onInstalled) {
        const int remChecked = m_xbpsModel->removeCheckedCount();
        const int remAutoDeps = m_xbpsModel->autoRemoveDependencyCount();
        if (remChecked == 0) {
            styleSummaryPill(m_xbpsSelectedLabel, m_mutedColor);
            m_xbpsSelectedLabel->setText(tr("0 selected"));
        } else if (m_xbpsRemoveDepsResolving) {
            styleSummaryPill(m_xbpsSelectedLabel, m_infoColor);
            m_xbpsSelectedLabel->setText(tr("%1 to remove (checking deps…)").arg(remChecked));
        } else if (m_xbpsRemoveBlocked) {
            styleSummaryPill(m_xbpsSelectedLabel, m_critColor);
            m_xbpsSelectedLabel->setText(tr("Blocked by dependencies"));
        } else if (remAutoDeps > 0) {
            styleSummaryPill(m_xbpsSelectedLabel, m_critColor);
            QString pillText = tr("%1 to remove (+%2 unused deps)").arg(remChecked).arg(remAutoDeps);
            if (m_xbpsQueuedFreedBytes > 0) {
                pillText += QStringLiteral(" · ") + formatSize(m_xbpsQueuedFreedBytes);
            }
            m_xbpsSelectedLabel->setText(pillText);
        } else {
            styleSummaryPill(m_xbpsSelectedLabel, m_critColor);
            QString pillText = tr("%1 to remove").arg(remChecked);
            if (m_xbpsQueuedFreedBytes > 0) {
                pillText += QStringLiteral(" · ") + formatSize(m_xbpsQueuedFreedBytes);
            }
            m_xbpsSelectedLabel->setText(pillText);
        }
    } else {
        const int checked = m_xbpsModel->checkedCount();
        const int autoDeps = m_xbpsModel->autoDependencyCount();
        if (checked == 0) {
            styleSummaryPill(m_xbpsSelectedLabel, m_mutedColor);
            m_xbpsSelectedLabel->setText(tr("0 selected"));
        } else if (m_xbpsDepsResolving) {
            styleSummaryPill(m_xbpsSelectedLabel, m_infoColor);
            m_xbpsSelectedLabel->setText(tr("%1 selected (resolving deps…)").arg(checked));
        } else if (autoDeps > 0) {
            styleSummaryPill(m_xbpsSelectedLabel, m_normalColor);
            QString pillText = tr("%1 selected (+%2 deps)").arg(checked).arg(autoDeps);
            if (m_xbpsQueuedDownloadBytes > 0) {
                pillText += QStringLiteral(" · ") + formatSize(m_xbpsQueuedDownloadBytes);
            }
            m_xbpsSelectedLabel->setText(pillText);
        } else {
            styleSummaryPill(m_xbpsSelectedLabel, m_normalColor);
            QString pillText = tr("%1 selected").arg(checked);
            if (m_xbpsQueuedDownloadBytes > 0) {
                pillText += QStringLiteral(" · ") + formatSize(m_xbpsQueuedDownloadBytes);
            }
            m_xbpsSelectedLabel->setText(pillText);
        }
    }
}

void MainWindow::updateXbpsActionButtons()
{
    if (!m_xbpsModel) {
        return;
    }
    const bool onInstalled = m_xbpsSubTabs && (m_xbpsSubTabs->currentIndex() == 1);
    const int checked = m_xbpsModel->checkedCount();
    const int totalQueued = m_xbpsModel->totalSelectedCount();
    const int remChecked = m_xbpsModel->removeCheckedCount();
    const int totalRemQueued = m_xbpsModel->totalRemoveSelectedCount();
    const XbpsPackageEntry *cur = currentXbpsEntry();

    m_xbpsClearButton->setEnabled((onInstalled ? remChecked > 0 : checked > 0) && !m_xbpsActionBusy);
    m_xbpsCopyCmdButton->setEnabled((onInstalled ? remChecked > 0 : checked > 0) || cur != nullptr);
    m_xbpsCopyCmdButton->setToolTip(
        onInstalled
            ? tr("Copy the xbps-remove command to the clipboard")
            : tr("Copy the xbps-install command to the clipboard"));

    m_xbpsSyncButton->setVisible(!onInstalled);
    m_xbpsSyncButton->setEnabled(!m_xbpsActionBusy);
    m_xbpsInstallButton->setVisible(!onInstalled);
    m_xbpsInstallButton->setEnabled(checked > 0 && !m_xbpsActionBusy);
    m_xbpsInstallButton->setText(
        totalQueued > 0
            ? tr("Install Selected (%1)").arg(totalQueued)
            : tr("Install Selected"));

    m_xbpsRemoveDepsCheck->setVisible(onInstalled);
    m_xbpsRemoveDepsCheck->setEnabled(!m_xbpsActionBusy);
    m_xbpsRemoveButton->setVisible(onInstalled);
    m_xbpsRemoveButton->setEnabled(remChecked > 0 && !m_xbpsActionBusy);
    m_xbpsRemoveButton->setText(
        totalRemQueued > 0
            ? tr("Remove Selected (%1)").arg(totalRemQueued)
            : tr("Remove Selected"));

    const bool hasHome = !m_xbpsCurrentHomepage.isEmpty()
        && (m_xbpsCurrentHomepage.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)
            || m_xbpsCurrentHomepage.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive));
    m_xbpsHomepageButton->setVisible(hasHome);
    m_xbpsHomepageButton->setEnabled(hasHome);
    if (hasHome) {
        m_xbpsHomepageButton->setToolTip(
            m_browserName.isEmpty()
                ? tr("Open the selected package's homepage in your web browser:\n%1").arg(m_xbpsCurrentHomepage)
                : tr("Open in %1:\n%2").arg(m_browserName, m_xbpsCurrentHomepage));
    }
}

const XbpsPackageEntry *MainWindow::currentXbpsEntry() const
{
    if (!m_xbpsSubTabs || !m_xbpsModel) {
        return nullptr;
    }
    const bool onInstalled = (m_xbpsSubTabs->currentIndex() == 1);
    QTreeView *view = onInstalled ? m_xbpsInstalledTree : m_xbpsTree;
    XbpsFilterProxyModel *proxy = onInstalled ? m_xbpsInstalledProxy : m_xbpsProxy;
    if (!view || !proxy) {
        return nullptr;
    }
    const QModelIndex proxyIdx = view->currentIndex();
    if (!proxyIdx.isValid()) {
        return nullptr;
    }
    const QModelIndex srcIdx = proxy->mapToSource(proxyIdx);
    return m_xbpsModel->entryAt(srcIdx.row());
}

void MainWindow::onXbpsSubTabChanged(int index)
{
    Q_UNUSED(index);
    onXbpsFilterChanged();
    updateXbpsSummary();
    updateXbpsActionButtons();
}

void MainWindow::onXbpsFilterChanged()
{
    if (!m_xbpsProxy || !m_xbpsInstalledProxy) {
        return;
    }
    const QString search = m_xbpsSearchEdit->text();
    const QString repoUrl = m_xbpsRepoFilter->currentData().toString();
    const bool onlySelected = m_xbpsOnlySelectedCheck && m_xbpsOnlySelectedCheck->isChecked();
    const bool onlyNexoid = m_xbpsOnlyNexoidCheck && m_xbpsOnlyNexoidCheck->isChecked();
    const bool onInstalled = m_xbpsSubTabs && (m_xbpsSubTabs->currentIndex() == 1);

    m_xbpsProxy->setSearchText(search);
    m_xbpsProxy->setRepoUrlFilter(repoUrl);
    m_xbpsProxy->setStatusFilter((onlySelected && !onInstalled) ? QStringLiteral("selected") : QStringLiteral("available"));
    m_xbpsProxy->setOnlyNexoidInstalled(false);

    m_xbpsInstalledProxy->setSearchText(search);
    m_xbpsInstalledProxy->setRepoUrlFilter(repoUrl);
    m_xbpsInstalledProxy->setStatusFilter((onlySelected && onInstalled) ? QStringLiteral("installed_selected") : QStringLiteral("installed"));
    m_xbpsInstalledProxy->setOnlyNexoidInstalled(onInstalled && onlyNexoid);

    updateXbpsSummary();
    onXbpsCurrentRowChanged();
}

void MainWindow::applyHideDevLibFilter(bool hide)
{
    m_hideDevLibPackages = hide;
    if (m_xbpsProxy) {
        m_xbpsProxy->setHideDevLib(hide);
    }
    if (m_xbpsInstalledProxy) {
        m_xbpsInstalledProxy->setHideDevLib(hide);
    }
    savePreferences();
    updateXbpsSummary();
    onXbpsCurrentRowChanged();
}

void MainWindow::onXbpsSelectionChanged()
{
    resolveXbpsDependencies();
    if (m_xbpsOnlySelectedCheck && m_xbpsOnlySelectedCheck->isChecked() && m_xbpsProxy) {
        m_xbpsProxy->refreshFilter();
    }
    updateXbpsSummary();
    updateXbpsActionButtons();
}

void MainWindow::onXbpsRemoveSelectionChanged()
{
    resolveXbpsRemoveDependencies();
    if (m_xbpsOnlySelectedCheck && m_xbpsOnlySelectedCheck->isChecked() && m_xbpsInstalledProxy) {
        m_xbpsInstalledProxy->refreshFilter();
    }
    updateXbpsSummary();
    updateXbpsActionButtons();
}

void MainWindow::resolveXbpsRemoveDependencies()
{
    ++m_xbpsRemoveDepsGeneration;
    const quint64 gen = m_xbpsRemoveDepsGeneration;

    const QStringList selected = m_xbpsModel ? m_xbpsModel->removeCheckedPackages() : QStringList();
    if (selected.isEmpty()) {
        m_xbpsRemoveDepsResolving = false;
        m_xbpsRemoveBlocked = false;
        m_xbpsQueuedFreedBytes = 0;
        if (m_xbpsModel) {
            m_xbpsModel->setAutoRemoveDependencies({});
        }
        return;
    }

    const bool removeDeps = m_xbpsRemoveDepsCheck ? m_xbpsRemoveDepsCheck->isChecked() : true;
    const bool allowProtected = m_includeDangerousSystem;
    m_xbpsRemoveDepsResolving = true;
    m_xbpsRemoveBlocked = false;

    QPointer<MainWindow> guard(this);
    QThread *worker = QThread::create([guard, gen, selected, removeDeps, allowProtected]() {
        const XbpsRemovePlan plan = XbpsRepoEngine::buildRemovePlan(selected, removeDeps, allowProtected);
        QSet<QString> deps;
        if (plan.allowed && !plan.blockedByDeps) {
            QSet<QString> explicitSet(selected.begin(), selected.end());
            for (const XbpsInstallPreviewItem &it : plan.items) {
                QString depName;
                XbpsRepoEngine::splitPkgVer(it.pkgver, &depName, nullptr);
                if (!depName.isEmpty() && !explicitSet.contains(depName)) {
                    deps.insert(depName);
                }
            }
        }
        const bool blocked = plan.blockedByDeps || !plan.allowed;
        const qint64 freedBytes = plan.allowed ? plan.totalFreedBytes : 0;

        if (!guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard,
            [guard, gen, deps = std::move(deps), blocked, freedBytes]() {
                if (!guard || gen != guard->m_xbpsRemoveDepsGeneration) {
                    return;
                }
                guard->m_xbpsRemoveDepsResolving = false;
                guard->m_xbpsRemoveBlocked = blocked;
                guard->m_xbpsQueuedFreedBytes = freedBytes;
                if (guard->m_xbpsModel) {
                    guard->m_xbpsModel->setAutoRemoveDependencies(deps);
                }
                if (guard->m_xbpsOnlySelectedCheck && guard->m_xbpsOnlySelectedCheck->isChecked() && guard->m_xbpsInstalledProxy) {
                    guard->m_xbpsInstalledProxy->refreshFilter();
                }
                guard->updateXbpsSummary();
                guard->updateXbpsActionButtons();
            },
            Qt::QueuedConnection);
    });
    trackWorkerThread(worker);
    worker->start();
}

void MainWindow::resolveXbpsDependencies()
{
    ++m_xbpsDepsGeneration;
    const quint64 gen = m_xbpsDepsGeneration;

    const QStringList selected = m_xbpsModel ? m_xbpsModel->checkedPackages() : QStringList();
    if (selected.isEmpty()) {
        m_xbpsDepsResolving = false;
        m_xbpsQueuedDownloadBytes = 0;
        if (m_xbpsModel) {
            m_xbpsModel->setAutoDependencies({});
        }
        return;
    }

    m_xbpsDepsResolving = true;
    QPointer<MainWindow> guard(this);
    QThread *worker = QThread::create([guard, gen, selected]() {
        const XbpsInstallPlan plan = XbpsRepoEngine::buildInstallPlan(selected, false);
        QSet<QString> deps;
        if (plan.allowed && !plan.blockedByError) {
            QSet<QString> explicitSet(selected.begin(), selected.end());
            for (const XbpsInstallPreviewItem &it : plan.items) {
                QString depName;
                XbpsRepoEngine::splitPkgVer(it.pkgver, &depName, nullptr);
                if (!depName.isEmpty() && !explicitSet.contains(depName)) {
                    deps.insert(depName);
                }
            }
        }
        const qint64 dlBytes = plan.allowed ? plan.totalDownloadBytes : 0;

        if (!guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard,
            [guard, gen, deps = std::move(deps), dlBytes]() {
                if (!guard || gen != guard->m_xbpsDepsGeneration) {
                    return;
                }
                guard->m_xbpsDepsResolving = false;
                guard->m_xbpsQueuedDownloadBytes = dlBytes;
                if (guard->m_xbpsModel) {
                    guard->m_xbpsModel->setAutoDependencies(deps);
                }
                if (guard->m_xbpsOnlySelectedCheck && guard->m_xbpsOnlySelectedCheck->isChecked() && guard->m_xbpsProxy) {
                    guard->m_xbpsProxy->refreshFilter();
                }
                guard->updateXbpsSummary();
                guard->updateXbpsActionButtons();
            },
            Qt::QueuedConnection);
    });
    trackWorkerThread(worker);
    worker->start();
}

void MainWindow::onXbpsCurrentRowChanged()
{
    const XbpsPackageEntry *cur = currentXbpsEntry();
    m_xbpsCurrentHomepage.clear();
    if (!cur) {
        if (m_xbpsDetailsBody) {
            m_xbpsDetailsBody->hide();
        }
        m_xbpsDetailsCard->hide();
        updateXbpsActionButtons();
        return;
    }

    const QString cacheKey = cur->name + QLatin1Char('|') + cur->repoUrl;
    if (m_xbpsDetailsCache.contains(cacheKey)) {
        renderXbpsDetails(*cur, m_xbpsDetailsCache.value(cacheKey));
    } else {
        if (m_xbpsDetailsSummaryLabel) {
            m_xbpsDetailsSummaryLabel->setText(QStringLiteral("%1 · %2").arg(cur->pkgver, cur->repoLabel));
            m_xbpsDetailsSummaryLabel->setToolTip(cur->repoUrl);
        }
        QString previewDesc = cur->shortDesc;
        QString previewTip;
        if (m_autoTranslateAppImages && !previewDesc.trimmed().isEmpty()) {
            const bool wantEs = (m_language == QLatin1String("es_ES"));
            const QString targetLang = wantEs ? QStringLiteral("es") : QStringLiteral("en");
            const QString srcLang = TranslationEngine::detectLanguage(
                previewDesc, wantEs ? QStringLiteral("en") : QStringLiteral("es"));
            if (srcLang != targetLang) {
                const TranslationOutcome cached = TranslationEngine::lookupCached(previewDesc, srcLang, targetLang);
                if (cached.ok && !cached.text.isEmpty()) {
                    if (cached.text.compare(previewDesc, Qt::CaseInsensitive) != 0) {
                        previewTip = previewDesc;
                    }
                    previewDesc = cached.text;
                }
            }
        }
        m_xbpsDetailsDescLabel->setText(previewDesc);
        m_xbpsDetailsDescLabel->setToolTip(previewTip);
        if (m_xbpsPillOrigin) {
            m_xbpsPillOrigin->hide();
        }
        if (m_xbpsPillRequiredBy) {
            m_xbpsPillRequiredBy->hide();
        }
        m_xbpsPillDownload->hide();
        m_xbpsPillInstalled->hide();
        m_xbpsPillLicense->hide();
        m_xbpsPillArch->hide();
        m_xbpsPillDeps->hide();
        styleSummaryPill(m_xbpsPillRepo, m_mutedColor);
        m_xbpsPillRepo->setText(tr("Loading metadata…"));
        m_xbpsPillRepo->setToolTip(QString());
        m_xbpsPillRepo->show();
        if (m_xbpsDetailsBody) {
            m_xbpsDetailsBody->setVisible(m_xbpsDetailsExpanded);
        }
        m_xbpsDetailsCard->show();
        requestXbpsDetails(*cur);
    }
    updateXbpsActionButtons();
}

void MainWindow::requestXbpsDetails(const XbpsPackageEntry &entry)
{
    ++m_xbpsDetailsGeneration;
    const quint64 gen = m_xbpsDetailsGeneration;
    const XbpsPackageEntry entryCopy = entry;

    QPointer<MainWindow> guard(this);
    QThread *worker = QThread::create([guard, gen, entryCopy]() {
        const XbpsPackageDetails details = XbpsRepoEngine::queryPackageDetails(entryCopy.name, entryCopy.repoUrl);
        QMetaObject::invokeMethod(
            guard,
            [guard, gen, entryCopy, details]() {
                if (!guard) {
                    return;
                }
                const QString cacheKey = entryCopy.name + QLatin1Char('|') + entryCopy.repoUrl;
                if (details.valid) {
                    if (guard->m_xbpsDetailsCache.size() >= 256) {
                        guard->m_xbpsDetailsCache.clear();
                    }
                    guard->m_xbpsDetailsCache.insert(cacheKey, details);
                }
                if (gen != guard->m_xbpsDetailsGeneration) {
                    return;
                }
                const XbpsPackageEntry *cur = guard->currentXbpsEntry();
                if (!cur || cur->name != entryCopy.name || cur->repoUrl != entryCopy.repoUrl) {
                    return;
                }
                guard->renderXbpsDetails(*cur, details);
                guard->updateXbpsActionButtons();
            },
            Qt::QueuedConnection);
    });
    trackWorkerThread(worker);
    worker->start();
}

void MainWindow::renderXbpsDetails(const XbpsPackageEntry &entry, const XbpsPackageDetails &details)
{
    if (m_xbpsDetailsSummaryLabel) {
        m_xbpsDetailsSummaryLabel->setText(QStringLiteral("%1 · %2").arg(entry.pkgver, entry.repoLabel));
        m_xbpsDetailsSummaryLabel->setToolTip(!details.repository.isEmpty() ? details.repository : entry.repoUrl);
    }
    m_xbpsCurrentHomepage = details.homepage.trimmed();

    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QColor dlCol = m_infoColor;
    const QColor instCol = m_posColor;
    const QColor licCol = m_brandAccent;
    const QColor archCol(dark ? QStringLiteral("#c58af9") : QStringLiteral("#6f42c1"));
    const QColor depCol(dark ? QStringLiteral("#4fd1c5") : QStringLiteral("#0d7c74"));

    QColor repoCol = m_posColor;
    if (entry.repoLabel == QLatin1String("current")) {
        repoCol = m_infoColor;
    } else if (entry.repoLabel == QLatin1String("nonfree")) {
        repoCol = m_brandAccent;
    } else if (entry.repoLabel == QLatin1String("multilib")) {
        repoCol = archCol;
    } else if (entry.repoLabel == QLatin1String("multilib/nonfree")) {
        repoCol = dark ? QColor(QStringLiteral("#ff7b86")) : m_critColor;
    }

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

    const QString rawDesc = !details.shortDesc.isEmpty() ? details.shortDesc : entry.shortDesc;
    QString displayedDesc = rawDesc;
    QString descTooltip;

    // Dynamic bidirectional EN <-> ES package description translation with local DB caching.
    if (m_autoTranslateAppImages && !rawDesc.trimmed().isEmpty()) {
        const bool wantEs = (m_language == QLatin1String("es_ES"));
        const QString targetLang = wantEs ? QStringLiteral("es") : QStringLiteral("en");
        const QString srcLang = TranslationEngine::detectLanguage(
            rawDesc, wantEs ? QStringLiteral("en") : QStringLiteral("es"));
        if (srcLang != targetLang) {
            const TranslationOutcome cached = TranslationEngine::lookupCached(rawDesc, srcLang, targetLang);
            if (cached.ok && !cached.text.isEmpty()) {
                displayedDesc = cached.text;
                if (displayedDesc.compare(rawDesc, Qt::CaseInsensitive) != 0) {
                    descTooltip = rawDesc;
                }
            } else if (QGuiApplication::platformName() != QLatin1String("offscreen")) {
                const QString reqKey = entry.name + QLatin1Char('|') + entry.repoUrl + QLatin1Char('|') + targetLang;
                if (!m_xbpsDescTranslatingKeys.contains(reqKey)) {
                    m_xbpsDescTranslatingKeys.insert(reqKey);
                    const QString pkgName = entry.name;
                    const QString repoUrl = entry.repoUrl;
                    const QString srcText = rawDesc;
                    QPointer<MainWindow> guard(this);
                    QThread *worker = QThread::create(
                        [guard, reqKey, pkgName, repoUrl, srcText, srcLang, targetLang]() {
                            const TranslationOutcome translated = TranslationEngine::translate(
                                srcText, srcLang, targetLang, true);
                            if (!guard) {
                                return;
                            }
                            QMetaObject::invokeMethod(
                                guard,
                                [guard, reqKey, pkgName, repoUrl, srcText, targetLang, translated]() {
                                    if (!guard) {
                                        return;
                                    }
                                    guard->m_xbpsDescTranslatingKeys.remove(reqKey);
                                    if (!translated.ok || translated.text.isEmpty()) {
                                        return;
                                    }
                                    const QString curTarget = (guard->m_language == QLatin1String("es_ES"))
                                        ? QStringLiteral("es")
                                        : QStringLiteral("en");
                                    if (curTarget != targetLang) {
                                        return;
                                    }
                                    const XbpsPackageEntry *cur = guard->currentXbpsEntry();
                                    if (!cur || cur->name != pkgName || cur->repoUrl != repoUrl) {
                                        return;
                                    }
                                    if (guard->m_xbpsDetailsDescLabel) {
                                        guard->m_xbpsDetailsDescLabel->setText(translated.text);
                                        if (translated.text.compare(srcText, Qt::CaseInsensitive) != 0) {
                                            guard->m_xbpsDetailsDescLabel->setToolTip(srcText);
                                        }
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

    m_xbpsDetailsDescLabel->setText(displayedDesc);
    m_xbpsDetailsDescLabel->setToolTip(descTooltip);

    if (m_xbpsPillOrigin) {
        if (entry.installed && m_xbpsModel && m_xbpsModel->isInstalledByNexoid(entry.name)) {
            setPill(m_xbpsPillOrigin, m_brandAccent, tr("Installed via Nexoid"));
        } else {
            m_xbpsPillOrigin->hide();
        }
    }

    if (m_xbpsPillRequiredBy) {
        if (entry.installed && !entry.requiredBy.isEmpty()) {
            const QStringList shown = entry.requiredBy.mid(0, 2);
            QString reqText = shown.join(QStringLiteral(", "));
            if (entry.requiredBy.size() > 2) {
                reqText += tr(" (+%1 more)").arg(entry.requiredBy.size() - 2);
            }
            setPill(m_xbpsPillRequiredBy, m_critColor, tr("Required by: %1").arg(reqText));
        } else {
            m_xbpsPillRequiredBy->hide();
        }
    }

    setPill(m_xbpsPillDownload,
            dlCol,
            details.downloadSize.isEmpty() ? QString() : tr("Download: %1").arg(details.downloadSize));
    setPill(m_xbpsPillInstalled,
            instCol,
            details.installedSize.isEmpty() ? QString() : tr("Installed: %1").arg(details.installedSize));
    QString licDisplay = details.license;
    if (licDisplay.size() > 28) {
        licDisplay = licDisplay.left(27).trimmed() + QStringLiteral("…");
    }
    setPill(m_xbpsPillLicense,
            licCol,
            licDisplay.isEmpty() ? QString() : tr("License: %1").arg(licDisplay));
    setPill(m_xbpsPillArch,
            archCol,
            details.architecture.isEmpty() ? QString() : tr("Arch: %1").arg(details.architecture));

    setPill(m_xbpsPillRepo, repoCol, tr("Repository: %1").arg(entry.repoLabel));

    if (!details.runDepends.isEmpty()) {
        constexpr int kMaxDepsPillWidth = 300;
        constexpr int kDepsPillPadding = 18;
        QStringList shownDeps = details.runDepends.mid(0, 2);
        QString depText = shownDeps.join(QStringLiteral(", "));
        if (details.runDepends.size() > 2) {
            depText += tr(" (+%1 more)").arg(details.runDepends.size() - 2);
        }
        const QFontMetrics fm(m_xbpsPillDeps->font());
        const QString elidedText = fm.elidedText(tr("Dependencies: %1").arg(depText),
                                                 Qt::ElideRight,
                                                 kMaxDepsPillWidth - kDepsPillPadding);
        m_xbpsPillDeps->setMaximumWidth(kMaxDepsPillWidth);
        setPill(m_xbpsPillDeps, depCol, elidedText);
    } else {
        m_xbpsPillDeps->hide();
    }

    if (m_xbpsDetailsBody) {
        m_xbpsDetailsBody->setVisible(m_xbpsDetailsExpanded);
    }
    m_xbpsDetailsCard->show();
}

void MainWindow::onXbpsClearSelection()
{
    if (!m_xbpsModel) {
        return;
    }
    if (m_xbpsSubTabs && m_xbpsSubTabs->currentIndex() == 1) {
        m_xbpsModel->clearRemoveChecked();
    } else {
        m_xbpsModel->clearChecked();
    }
}

void MainWindow::onXbpsCopyCommand()
{
    const bool onInstalled = m_xbpsSubTabs && (m_xbpsSubTabs->currentIndex() == 1);
    QStringList pkgs = onInstalled
        ? (m_xbpsModel ? m_xbpsModel->removeCheckedPackages() : QStringList())
        : (m_xbpsModel ? m_xbpsModel->checkedPackages() : QStringList());
    if (pkgs.isEmpty()) {
        if (const XbpsPackageEntry *cur = currentXbpsEntry()) {
            pkgs.append(cur->name);
        }
    }
    if (pkgs.isEmpty()) {
        return;
    }
    const QString cmd = onInstalled
        ? QStringLiteral("sudo xbps-remove %1%2")
              .arg((m_xbpsRemoveDepsCheck && m_xbpsRemoveDepsCheck->isChecked()) ? QStringLiteral("-R ") : QString(),
                   pkgs.join(QLatin1Char(' ')))
        : (QStringLiteral("sudo xbps-install -S ") + pkgs.join(QLatin1Char(' ')));
    QGuiApplication::clipboard()->setText(cmd);
    showMessage(KMessageWidget::Information, tr("Command copied: %1").arg(cmd), true);
}

void MainWindow::openExternalUrl(const QString &url)
{
    const QString trimmed = url.trimmed();
    const QUrl parsed(trimmed);
    if (!parsed.isValid()
        || (parsed.scheme().compare(QStringLiteral("http"), Qt::CaseInsensitive) != 0
            && parsed.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0)) {
        return;
    }

    auto launchDetached = [](const QString &program, const QStringList &args) -> bool {
        QProcess proc;
        proc.setProgram(program);
        proc.setArguments(args);
        proc.setStandardInputFile(QProcess::nullDevice());
        proc.setStandardOutputFile(QProcess::nullDevice());
        proc.setStandardErrorFile(QProcess::nullDevice());
        return proc.startDetached();
    };

    // Prefer launching the detected default browser directly (avoids KDE/portal OpenURI
    // indirection issues with Flatpak browsers and decoupled Wayland app_ids).
    if (!m_browserFlatpakId.isEmpty()) {
        const QString flatpakBin = QStandardPaths::findExecutable(QStringLiteral("flatpak"));
        if (!flatpakBin.isEmpty()
            && launchDetached(flatpakBin, {QStringLiteral("run"), m_browserFlatpakId, trimmed})) {
            return;
        }
    } else if (!m_browserExecPath.isEmpty() && QFileInfo::exists(m_browserExecPath)) {
        if (launchDetached(m_browserExecPath, {trimmed})) {
            return;
        }
    }

    const QString kdeOpen = QStandardPaths::findExecutable(QStringLiteral("kde-open"));
    if (!kdeOpen.isEmpty() && launchDetached(kdeOpen, {trimmed})) {
        return;
    }
    const QString kioClient = QStandardPaths::findExecutable(QStringLiteral("kioclient"));
    if (!kioClient.isEmpty() && launchDetached(kioClient, {QStringLiteral("exec"), trimmed})) {
        return;
    }
    const QString xdgOpen = QStandardPaths::findExecutable(QStringLiteral("xdg-open"));
    if (!xdgOpen.isEmpty() && launchDetached(xdgOpen, {trimmed})) {
        return;
    }
    if (!QDesktopServices::openUrl(parsed)) {
        showMessage(KMessageWidget::Warning,
                    tr("Could not open homepage URL: %1").arg(trimmed),
                    true);
    }
}

void MainWindow::onXbpsOpenHomepage()
{
    if (!m_xbpsCurrentHomepage.isEmpty()) {
        openExternalUrl(m_xbpsCurrentHomepage);
    }
}

void MainWindow::onXbpsContextMenu(const QPoint &pos)
{
    auto *view = qobject_cast<QTreeView *>(sender());
    if (!view) {
        view = (m_xbpsSubTabs && m_xbpsSubTabs->currentIndex() == 1) ? m_xbpsInstalledTree : m_xbpsTree;
    }
    XbpsFilterProxyModel *proxy = (view == m_xbpsInstalledTree) ? m_xbpsInstalledProxy : m_xbpsProxy;
    if (!view || !proxy) {
        return;
    }
    const QModelIndex idx = view->indexAt(pos);
    if (!idx.isValid()) {
        return;
    }
    const QModelIndex srcIdx = proxy->mapToSource(idx);
    const XbpsPackageEntry *entry = m_xbpsModel->entryAt(srcIdx.row());
    if (!entry) {
        return;
    }

    QMenu menu(this);
    if (!entry->installed && !m_xbpsModel->isAutoDependency(entry->name)) {
        const bool isChecked = m_xbpsModel->isExplicitlyChecked(entry->name);
        menu.addAction(QIcon::fromTheme(isChecked ? QStringLiteral("edit-select-none") : QStringLiteral("list-add")),
                       isChecked ? tr("Uncheck Package") : tr("Select for Installation"),
                       this,
                       [this, srcIdx, isChecked] {
                           m_xbpsModel->setData(m_xbpsModel->index(srcIdx.row(), XbpsCatalogModel::ColPackage),
                                                isChecked ? Qt::Unchecked : Qt::Checked,
                                                Qt::CheckStateRole);
                       });
    } else if (entry->installed
               && !m_xbpsModel->isPackageProtected(entry->name)
               && !m_xbpsModel->isAutoRemoveDependency(entry->name)) {
        const bool isRemChecked = m_xbpsModel->isExplicitlyMarkedForRemoval(entry->name);
        menu.addAction(QIcon::fromTheme(isRemChecked ? QStringLiteral("edit-select-none") : QStringLiteral("edit-delete")),
                       isRemChecked ? tr("Uncheck Package") : tr("Select for Removal"),
                       this,
                       [this, srcIdx, isRemChecked] {
                           m_xbpsModel->setData(m_xbpsModel->index(srcIdx.row(), XbpsCatalogModel::ColPackage),
                                                isRemChecked ? Qt::Unchecked : Qt::Checked,
                                                Qt::CheckStateRole);
                       });
    }
    menu.addAction(QIcon::fromTheme(QStringLiteral("edit-copy")),
                   entry->installed ? tr("Copy Remove Command") : tr("Copy Install Command"),
                   this,
                   &MainWindow::onXbpsCopyCommand);
    if (!m_xbpsCurrentHomepage.isEmpty()) {
        menu.addAction(m_browserIcon,
                       m_browserName.isEmpty()
                           ? tr("Open Homepage Domain")
                           : tr("Open Homepage Domain in %1").arg(m_browserName),
                       this,
                       &MainWindow::onXbpsOpenHomepage);
    }
    menu.exec(view->viewport()->mapToGlobal(pos));
}

bool MainWindow::confirmXbpsInstallDialog(const XbpsInstallPlan &plan, bool *syncFirstOut) const
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");

    ConfirmDialog dialog(const_cast<MainWindow *>(this));
    dialog.setWindowTitle(tr("Confirm XBPS Installation"));
    dialog.setWindowIcon(windowIcon());
    UiSound::play(UiSound::Cue::Question);

    const QFont fixedFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    QFont boldFont = dialog.font();
    boldFont.setBold(true);
    const QFontMetrics fixedFm(fixedFont);
    const QFontMetrics regularFm(dialog.font());
    const QFontMetrics boldFm(boldFont);
    const QString titleText = plan.requestedPackages.size() == 1
        ? tr("Install XBPS package %1?").arg(plan.requestedPackages.first())
        : tr("Install %1 XBPS packages?").arg(plan.requestedPackages.size());
    QFont titleFont = dialog.font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1.5);
    const QFontMetrics titleFm(titleFont);

    const QString subText = plan.items.isEmpty()
        ? tr("Packages will be installed from your configured host XBPS repositories.")
        : tr("%1 %2 in transaction (including dependencies).")
              .arg(plan.items.size())
              .arg(plan.items.size() == 1 ? tr("package") : tr("packages"));
    const QString sudoNoteText = tr("Administrator password (sudo) will be requested inside Nexoid.");
    const QString secNoteText = m_xbpsSecurityAuditEnabled
        ? tr("Pre-install security check active: packages are downloaded first and audited for destructive commands, suspicious scripts, backdoors, and unsafe permissions before installation.")
        : tr("Pre-install security check is disabled in Settings — packages will be installed directly without script auditing.");
    const QString syncCheckText = tr("Synchronize remote repositories before installing (-S)");
    const QString syncCmdText = QStringLiteral("$ sudo xbps-install -Sy ")
        + plan.requestedPackages.join(QLatin1Char(' '));

    int preferredContentW = qMax(regularFm.horizontalAdvance(syncCheckText) + 32,
                                 titleFm.horizontalAdvance(titleText) + 50 + 4);
    preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(subText) + 50 + 4);
    preferredContentW = qMax(preferredContentW,
                             fixedFm.horizontalAdvance(QStringLiteral("$ ") + plan.commandDisplay) + 26);
    preferredContentW = qMax(preferredContentW, fixedFm.horizontalAdvance(syncCmdText) + 26);
    preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(sudoNoteText) + 26);
    if (!m_xbpsSecurityAuditEnabled) {
        preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(secNoteText) + 26);
    }
    if (plan.blockedByError) {
        for (const QString &line : plan.errorText.split(QLatin1Char('\n'))) {
            preferredContentW = qMax(preferredContentW, qMin(fixedFm.horizontalAdvance(line) + 26, 680));
        }
    } else if (!plan.items.isEmpty()) {
        for (const XbpsInstallPreviewItem &it : plan.items) {
            const QString leftText = QStringLiteral("%1 [%2]").arg(it.pkgver, it.repoLabel);
            const QString rightText = QStringLiteral("%1 · %2")
                                          .arg(it.action, formatSize(it.downloadBytes));
            preferredContentW = qMax(preferredContentW,
                                     fixedFm.horizontalAdvance(leftText) + 10
                                         + regularFm.horizontalAdvance(rightText) + 26);
        }
        preferredContentW = qMax(
            preferredContentW,
            boldFm.horizontalAdvance(tr("Total download / installed size")) + 10
                + boldFm.horizontalAdvance(
                    QStringLiteral("%1 / %2").arg(formatSize(plan.totalDownloadBytes),
                                                  formatSize(plan.totalInstalledBytes)))
                + 26);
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
        makeDialogHeaderIcon(&dialog, QStringLiteral("dialog-question"), dialog.devicePixelRatioF()),
        0,
        Qt::AlignLeft | Qt::AlignTop);

    auto *headerCol = new QVBoxLayout();
    headerCol->setContentsMargins(0, 0, 0, 0);
    headerCol->setSpacing(2);

    auto *title = new QLabel(titleText, &dialog);
    title->setFont(titleFont);
    title->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_infoColor.name()));
    fixWrappedHeight(title, headerTextW);
    headerCol->addWidget(title, 0, Qt::AlignLeft);

    auto *sub = new QLabel(subText, &dialog);
    applyMutedPalette(sub);
    fixWrappedHeight(sub, headerTextW);
    headerCol->addWidget(sub, 0, Qt::AlignLeft);

    headerRow->addLayout(headerCol);
    headerRow->addStretch(1);
    layout->addLayout(headerRow);

    // Command card
    auto *cmdCard = new QFrame(&dialog);
    cmdCard->setObjectName(QStringLiteral("confirmXbpsCmdCard"));
    cmdCard->setStyleSheet(
        QStringLiteral("QFrame#confirmXbpsCmdCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
            .arg(cardBg, borderCol));
    auto *cmdLayout = new QVBoxLayout(cmdCard);
    cmdLayout->setContentsMargins(10, 7, 10, 7);
    cmdLayout->setSpacing(3);

    auto *cmdTitle = new QLabel(tr("Command"), cmdCard);
    cmdTitle->setFont(boldFont);
    cmdTitle->setStyleSheet(QStringLiteral("background: transparent;"));
    cmdLayout->addWidget(cmdTitle);

    auto *cmdLine = new QLabel(QStringLiteral("$ ") + plan.commandDisplay, cmdCard);
    cmdLine->setFont(fixedFont);
    cmdLine->setTextInteractionFlags(Qt::TextSelectableByMouse);
    cmdLine->setStyleSheet(QStringLiteral("background: transparent;"));
    fixWrappedHeight(cmdLine, cardInnerW);
    cmdLayout->addWidget(cmdLine);

    auto *sudoNote = new QLabel(sudoNoteText, cmdCard);
    sudoNote->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
    fixWrappedHeight(sudoNote, cardInnerW);
    cmdLayout->addWidget(sudoNote);

    auto *secNote = new QLabel(secNoteText, cmdCard);
    secNote->setStyleSheet(QStringLiteral("color: %1; background: transparent;")
                               .arg((m_xbpsSecurityAuditEnabled ? m_posColor : m_warnColor).name()));
    fixWrappedHeight(secNote, cardInnerW);
    cmdLayout->addWidget(secNote);
    layout->addWidget(cmdCard);

    // Dry-run package & dependency preview card
    if (!plan.items.isEmpty() || plan.blockedByError) {
        auto *pkgCard = new QFrame(&dialog);
        pkgCard->setObjectName(QStringLiteral("confirmXbpsPkgCard"));
        pkgCard->setStyleSheet(
            QStringLiteral("QFrame#confirmXbpsPkgCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
                .arg(cardBg, borderCol));
        auto *pl = new QVBoxLayout(pkgCard);
        pl->setContentsMargins(10, 7, 10, 7);
        pl->setSpacing(3);

        auto *hdr = new QLabel(
            plan.blockedByError
                ? tr("Transaction error — installation blocked:")
                : tr("Packages to install / update"),
            pkgCard);
        hdr->setFont(boldFont);
        hdr->setStyleSheet(plan.blockedByError
                               ? QStringLiteral("color: %1; background: transparent;").arg(m_critColor.name())
                               : QStringLiteral("background: transparent;"));
        pl->addWidget(hdr);

        if (plan.blockedByError) {
            auto *errLbl = new QLabel(plan.errorText, pkgCard);
            errLbl->setFont(fixedFont);
            errLbl->setStyleSheet(QStringLiteral("background: transparent;"));
            fixWrappedHeight(errLbl, cardInnerW);
            pl->addWidget(errLbl);
        } else {
            for (const XbpsInstallPreviewItem &it : plan.items) {
                auto *row = new QHBoxLayout();
                row->setContentsMargins(0, 0, 0, 0);
                row->setSpacing(10);

                auto *left = new QLabel(
                    QStringLiteral("%1 <span style=\"color:%2;\">[%3]</span>")
                        .arg(it.pkgver.toHtmlEscaped(), m_mutedColor.name(), it.repoLabel.toHtmlEscaped()),
                    pkgCard);
                left->setTextFormat(Qt::RichText);
                left->setFont(fixedFont);
                left->setStyleSheet(QStringLiteral("background: transparent;"));
                row->addWidget(left, 1);

                auto *right = new QLabel(
                    QStringLiteral("%1 · %2").arg(it.action, formatSize(it.downloadBytes)),
                    pkgCard);
                right->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
                right->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
                row->addWidget(right, 0);
                pl->addLayout(row);
            }

            auto *div = new QFrame(pkgCard);
            div->setFrameShape(QFrame::NoFrame);
            div->setFixedHeight(1);
            div->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
            pl->addWidget(div);

            auto *totRow = new QHBoxLayout();
            totRow->setContentsMargins(0, 0, 0, 0);
            auto *totLbl = new QLabel(tr("Total download / installed size"), pkgCard);
            totLbl->setFont(boldFont);
            totLbl->setStyleSheet(QStringLiteral("background: transparent;"));
            totRow->addWidget(totLbl, 1);

            auto *totVal = new QLabel(
                QStringLiteral("%1 / %2").arg(formatSize(plan.totalDownloadBytes), formatSize(plan.totalInstalledBytes)),
                pkgCard);
            totVal->setFont(boldFont);
            totVal->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            totVal->setStyleSheet(QStringLiteral("background: transparent;"));
            totRow->addWidget(totVal, 0);
            pl->addLayout(totRow);
        }
        layout->addWidget(pkgCard);
    }

    auto *syncCheck = new QCheckBox(syncCheckText, &dialog);
    syncCheck->setChecked(false);
    connect(syncCheck, &QCheckBox::toggled, &dialog, [&](bool syncChecked) {
        const QString updatedCmd = QStringLiteral("$ sudo xbps-install %1 %2")
                                       .arg(syncChecked ? QStringLiteral("-Sy") : QStringLiteral("-y"),
                                            plan.requestedPackages.join(QLatin1Char(' ')));
        cmdLine->setText(updatedCmd);
        fixWrappedHeight(cmdLine, cardInnerW);
        fitDialogToContent(dialog, dialogWidth);
    });
    layout->addWidget(syncCheck);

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

    auto *confirmBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("list-add")),
                                       tr("Install"),
                                       &dialog);
    confirmBtn->setIconSize(QSize(16, 16));
    confirmBtn->setMinimumHeight(30);
    confirmBtn->setEnabled(!plan.blockedByError);
    connect(confirmBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    btnRow->addWidget(confirmBtn);

    pinConfirmDialogButtons(dialog, btnRow);
    fitDialogToContent(dialog, dialogWidth);
    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    if (syncFirstOut) {
        *syncFirstOut = syncCheck->isChecked();
    }
    return true;
}

void MainWindow::onXbpsSyncClicked()
{
    if (m_xbpsActionBusy) {
        return;
    }

    QString sudoPassword;
    if (!promptSudoPasswordForAction(tr("to synchronize XBPS repositories"), &sudoPassword)) {
        showMessage(KMessageWidget::Information, tr("Repository synchronization cancelled."), true);
        return;
    }

    m_xbpsActionBusy = true;
    ++m_xbpsProgressGeneration;
    updateXbpsActionButtons();
    {
        XbpsProgressInfo init;
        init.stage = XbpsProgressStage::SyncingRepos;
        init.percent = m_xbpsRepos.isEmpty() ? -1 : 0;
        init.itemCount = m_xbpsRepos.size();
        showXbpsProgress(init);
    }
    showMessage(KMessageWidget::Information, tr("Synchronizing host XBPS repositories…"), false);
    appendLog(QStringLiteral(""));
    appendLog(tr("[%1] Synchronizing host XBPS repositories (sudo xbps-install -S)…")
                  .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))));

    const quint64 progGen = m_xbpsProgressGeneration;
    QPointer<MainWindow> guard(this);
    QThread *worker = QThread::create([guard, progGen, sudoPassword = std::move(sudoPassword)]() mutable {
        QElapsedTimer throttleTimer;
        XbpsProgressStage lastStage = XbpsProgressStage::Preparing;
        QString lastPkg;
        auto onProg = [guard, progGen, &throttleTimer, &lastStage, &lastPkg](const XbpsProgressInfo &info) {
            const bool urgent = (info.stage != lastStage || info.currentPackage != lastPkg
                                 || info.percent >= 100 || info.filePercent >= 100 || !throttleTimer.isValid());
            if (!urgent && throttleTimer.elapsed() < 50) {
                return;
            }
            throttleTimer.restart();
            lastStage = info.stage;
            lastPkg = info.currentPackage;
            if (!guard) {
                return;
            }
            QMetaObject::invokeMethod(
                guard,
                [guard, progGen, info]() {
                    if (guard && guard->m_xbpsActionBusy && guard->m_xbpsProgressGeneration == progGen) {
                        guard->showXbpsProgress(info);
                    }
                },
                Qt::QueuedConnection);
        };
        const XbpsActionResult res = XbpsRepoEngine::syncRepositories(sudoPassword, onProg);
        sudoPassword.fill(QChar::Null);

        QMetaObject::invokeMethod(
            guard,
            [guard, res]() {
                if (!guard) {
                    return;
                }
                guard->m_xbpsActionBusy = false;
                for (const QString &line : res.logLines) {
                    guard->appendLog(line);
                }
                if (res.success) {
                    guard->appendLog(MainWindow::tr("  Summary: %1").arg(res.summary));
                    guard->finishXbpsProgress(true, MainWindow::tr("Host XBPS repositories synchronized."));
                    guard->showMessage(KMessageWidget::Positive, MainWindow::tr("Host XBPS repositories synchronized."), true);
                    guard->loadXbpsCatalog(true);
                } else {
                    guard->appendLog(MainWindow::tr("  ERROR: %1").arg(res.error));
                    guard->finishXbpsProgress(false);
                    guard->showMessage(KMessageWidget::Error,
                                       MainWindow::tr("Failed to synchronize repositories: %1").arg(res.error),
                                       true);
                }
                guard->updateXbpsActionButtons();
            },
            Qt::QueuedConnection);
    });
    trackWorkerThread(worker);
    worker->start();
    sudoPassword.fill(QChar::Null);
}

void MainWindow::onXbpsInstallClicked()
{
    if (m_xbpsActionBusy || !m_xbpsModel) {
        return;
    }
    const QStringList selected = m_xbpsModel->checkedPackages();
    if (selected.isEmpty()) {
        return;
    }

    const XbpsInstallPlan plan = XbpsRepoEngine::buildInstallPlan(selected, false);
    bool syncFirst = false;

    if (m_skipConfirmDialogs) {
        if (plan.blockedByError || !plan.allowed) {
            showMessage(KMessageWidget::Warning,
                        tr("Cannot install selected packages:\n%1").arg(plan.errorText),
                        true);
            return;
        }
    } else if (!confirmXbpsInstallDialog(plan, &syncFirst)) {
        return;
    }

    const QString actionDesc = selected.size() == 1
        ? tr("to install %1").arg(selected.first())
        : tr("to install %1 XBPS packages").arg(selected.size());

    QString sudoPassword;
    if (!promptSudoPasswordForAction(actionDesc, &sudoPassword)) {
        showMessage(KMessageWidget::Information, tr("Installation cancelled."), true);
        return;
    }

    m_xbpsActionBusy = true;
    ++m_xbpsProgressGeneration;
    updateXbpsActionButtons();
    const bool verifySecurity = m_xbpsSecurityAuditEnabled;
    {
        XbpsProgressInfo init;
        init.stage = syncFirst ? XbpsProgressStage::SyncingRepos : XbpsProgressStage::Preparing;
        init.percent = 0;
        init.phaseIndex = verifySecurity ? 1 : 0;
        init.phaseCount = verifySecurity ? 3 : 0;
        init.currentPackage = selected.size() == 1 ? selected.first() : QString();
        init.totalDownloadBytes = plan.totalDownloadBytes;
        init.itemCount = plan.items.size();
        showXbpsProgress(init);
    }
    showMessage(KMessageWidget::Information,
                verifySecurity
                    ? (selected.size() == 1
                           ? tr("Downloading, verifying security & installing %1…").arg(selected.first())
                           : tr("Downloading, verifying security & installing %1 XBPS packages…").arg(selected.size()))
                    : (selected.size() == 1
                           ? tr("Installing %1…").arg(selected.first())
                           : tr("Installing %1 XBPS packages…").arg(selected.size())),
                false);
    appendLog(QStringLiteral(""));
    appendLog(tr("[%1] Installing XBPS packages: %2…")
                  .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")),
                       selected.join(QStringLiteral(", "))));

    const quint64 progGen = m_xbpsProgressGeneration;
    QPointer<MainWindow> guard(this);
    QThread *worker = QThread::create([guard, progGen, selected, syncFirst, sudoPassword = std::move(sudoPassword), verifySecurity]() mutable {
        QElapsedTimer throttleTimer;
        XbpsProgressStage lastStage = XbpsProgressStage::Preparing;
        QString lastPkg;
        auto onProg = [guard, progGen, &throttleTimer, &lastStage, &lastPkg](const XbpsProgressInfo &info) {
            const bool urgent = (info.stage != lastStage || info.currentPackage != lastPkg
                                 || info.percent >= 100 || info.filePercent >= 100 || !throttleTimer.isValid());
            if (!urgent && throttleTimer.elapsed() < 50) {
                return;
            }
            throttleTimer.restart();
            lastStage = info.stage;
            lastPkg = info.currentPackage;
            if (!guard) {
                return;
            }
            QMetaObject::invokeMethod(
                guard,
                [guard, progGen, info]() {
                    if (guard && guard->m_xbpsActionBusy && guard->m_xbpsProgressGeneration == progGen) {
                        guard->showXbpsProgress(info);
                    }
                },
                Qt::QueuedConnection);
        };
        const XbpsActionResult res = XbpsRepoEngine::installPackages(
            selected, syncFirst, sudoPassword, false, verifySecurity, onProg);
        sudoPassword.fill(QChar::Null);

        QMetaObject::invokeMethod(
            guard,
            [guard, selected, res]() {
                if (!guard) {
                    return;
                }
                guard->m_xbpsActionBusy = false;
                for (const QString &line : res.logLines) {
                    guard->appendLog(line);
                }
                if (res.success) {
                    XbpsInstallHistory::recordInstalled(guard->m_nexoidXbpsHistory, selected);
                    if (guard->m_xbpsModel) {
                        guard->m_xbpsModel->setNexoidInstalledRecords(guard->m_nexoidXbpsHistory);
                    }
                    guard->appendLog(MainWindow::tr("  Summary: %1").arg(res.summary));
                    guard->finishXbpsProgress(true, res.summary);
                    if (res.securityAuditRan) {
                        const int warnCount = res.securityReport.warningCount();
                        const QString bannerMsg = warnCount > 0
                            ? MainWindow::tr("%1. Security audit passed with %2 warning(s) (see Log).").arg(res.summary).arg(warnCount)
                            : MainWindow::tr("%1. Security audit passed (%2 packages verified).")
                                  .arg(res.summary)
                                  .arg(res.securityReport.packagesScanned);
                        guard->showMessage(warnCount > 0 ? KMessageWidget::Warning : KMessageWidget::Positive, bannerMsg, true);
                    } else {
                        guard->showMessage(KMessageWidget::Positive, res.summary + QLatin1Char('.'), true);
                    }
                    if (!guard->isActiveWindow()) {
                        guard->notify(MainWindow::tr("Nexoid — XBPS Install"), res.summary);
                    }
                    guard->m_xbpsModel->clearChecked();
                    guard->loadXbpsCatalog(true);
                    guard->rescanAll();
                } else if (res.blockedBySecurity) {
                    guard->appendLog(MainWindow::tr("  BLOCKED: %1").arg(res.error));
                    guard->finishXbpsProgress(false);
                    guard->showMessage(KMessageWidget::Error,
                                       MainWindow::tr("Installation blocked by security verification (%1 critical threats detected). No packages were installed.")
                                           .arg(res.securityReport.criticalCount()),
                                       true);
                    guard->showXbpsSecurityBlockedDialog(res.securityReport);
                } else {
                    guard->appendLog(MainWindow::tr("  ERROR: %1").arg(res.error));
                    guard->finishXbpsProgress(false);
                    guard->showMessage(KMessageWidget::Error,
                                       MainWindow::tr("Failed to install XBPS packages: %1").arg(res.error),
                                       true);
                }
                guard->updateXbpsActionButtons();

                if (res.success && res.desktopRefreshRecommended) {
                    const int count = res.detectedDesktopFiles.size();
                    guard->promptAndRunKdeRefresh(
                        count == 1
                            ? MainWindow::tr("1 new or updated desktop entry was detected. Refresh KDE Plasma so it appears immediately in the launcher?")
                            : MainWindow::tr("%1 new or updated desktop entries were detected. Refresh KDE Plasma so they appear immediately in the launcher?").arg(count),
                        res.detectedDesktopFiles);
                }
            },
            Qt::QueuedConnection);
    });
    trackWorkerThread(worker);
    worker->start();
    sudoPassword.fill(QChar::Null);
}

void MainWindow::showXbpsSecurityBlockedDialog(const XbpsSecurityReport &report) const
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QString dangerBg = dark ? QStringLiteral("rgba(218, 68, 83, 28)") : QStringLiteral("rgba(218, 68, 83, 18)");
    const QString dangerBorder = m_critColor.name();

    ConfirmDialog dialog(const_cast<MainWindow *>(this));
    dialog.setWindowTitle(tr("XBPS Installation Blocked — Security Threat Detected"));
    dialog.setWindowIcon(windowIcon());
    UiSound::play(UiSound::Cue::Error);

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

    const QString titleText = tr("Installation Blocked for OS Protection");
    const QString subText = tr("Nexoid detected %1 critical security threat(s) while auditing the downloaded XBPS packages. Installation was aborted automatically — zero packages were unpacked or installed.")
                                .arg(report.criticalCount());
    const QString hdrText = tr("Blocked threats");
    const QString noteText = tr("The full audit output has been saved to the Log tab. Do not install untrusted or tampered packages.");

    int preferredContentW = titleFm.horizontalAdvance(titleText) + 4;
    preferredContentW = qMax(preferredContentW, boldFm.horizontalAdvance(hdrText) + 26);
    preferredContentW = qMax(preferredContentW, qMin(regularFm.horizontalAdvance(noteText) + 26, 700));
    for (const XbpsSecurityFinding &f : report.findings) {
        if (f.severity != XbpsSecuritySeverity::Critical) {
            continue;
        }
        const QString loc = f.lineNumber > 0
            ? QStringLiteral("%1:%2").arg(f.sourceFile).arg(f.lineNumber)
            : f.sourceFile;
        const QString itemLine = QStringLiteral("• %1 (%2) — %3").arg(f.pkgver, loc, f.title);
        preferredContentW = qMax(preferredContentW, qMin(boldFm.horizontalAdvance(itemLine) + 26, 780));
        if (!f.detail.isEmpty()) {
            for (const QString &detailLine : f.detail.split(QLatin1Char('\n'))) {
                preferredContentW = qMax(preferredContentW, qMin(fixedFm.horizontalAdvance(detailLine) + 26, 780));
            }
        }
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
    title->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_critColor.name()));
    fixWrappedHeight(title);
    headerCol->addWidget(title, 0, Qt::AlignLeft);

    auto *sub = new QLabel(subText, &dialog);
    applyMutedPalette(sub);
    fixWrappedHeight(sub);
    headerCol->addWidget(sub, 0, Qt::AlignLeft);
    layout->addLayout(headerCol);

    auto *findingsCard = new QFrame(&dialog);
    findingsCard->setObjectName(QStringLiteral("secBlockedCard"));
    findingsCard->setStyleSheet(
        QStringLiteral("QFrame#secBlockedCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
            .arg(dangerBg, dangerBorder));
    auto *fl = new QVBoxLayout(findingsCard);
    fl->setContentsMargins(10, 7, 10, 7);
    fl->setSpacing(3);

    auto *hdr = new QLabel(hdrText, findingsCard);
    hdr->setFont(boldFont);
    hdr->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_critColor.name()));
    fl->addWidget(hdr);

    for (const XbpsSecurityFinding &f : report.findings) {
        if (f.severity != XbpsSecuritySeverity::Critical) {
            continue;
        }
        const QString loc = f.lineNumber > 0
            ? QStringLiteral("%1:%2").arg(f.sourceFile).arg(f.lineNumber)
            : f.sourceFile;

        auto *itemHdr = new QLabel(QStringLiteral("• %1 (%2) — %3").arg(f.pkgver, loc, f.title), findingsCard);
        itemHdr->setFont(boldFont);
        itemHdr->setTextFormat(Qt::PlainText);
        itemHdr->setTextInteractionFlags(Qt::TextSelectableByMouse);
        itemHdr->setStyleSheet(QStringLiteral("background: transparent;"));
        fixWrappedHeight(itemHdr, cardInnerW);
        fl->addWidget(itemHdr);

        if (!f.detail.isEmpty()) {
            auto *detailLbl = new QLabel(f.detail, findingsCard);
            detailLbl->setFont(fixedFont);
            detailLbl->setTextFormat(Qt::PlainText);
            detailLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
            detailLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
            fixWrappedHeight(detailLbl, cardInnerW);
            fl->addWidget(detailLbl);
        }
    }
    layout->addWidget(findingsCard);

    auto *noteCard = new QFrame(&dialog);
    noteCard->setObjectName(QStringLiteral("secBlockedNoteCard"));
    noteCard->setStyleSheet(
        QStringLiteral("QFrame#secBlockedNoteCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
            .arg(cardBg, borderCol));
    auto *nl = new QVBoxLayout(noteCard);
    nl->setContentsMargins(10, 7, 10, 7);
    auto *noteLbl = new QLabel(noteText, noteCard);
    noteLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
    fixWrappedHeight(noteLbl, cardInnerW);
    nl->addWidget(noteLbl);
    layout->addWidget(noteCard);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->addStretch(1);
    auto *closeBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-close")), tr("Close"), &dialog);
    closeBtn->setIconSize(QSize(16, 16));
    closeBtn->setMinimumHeight(30);
    closeBtn->setDefault(true);
    connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    btnRow->addWidget(closeBtn);
    pinConfirmDialogButtons(dialog, btnRow);

    fitDialogToContent(dialog, dialogWidth);
    dialog.exec();
}

bool MainWindow::confirmXbpsRemoveDialog(const XbpsRemovePlan &initialPlan, XbpsRemoveOptions *optionsOut) const
{
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");

    ConfirmDialog dialog(const_cast<MainWindow *>(this));
    dialog.setWindowTitle(tr("Confirm XBPS Package Removal"));
    dialog.setWindowIcon(windowIcon());
    UiSound::play(UiSound::Cue::Warning);

    const QFont fixedFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    QFont boldFont = dialog.font();
    boldFont.setBold(true);
    const QFontMetrics fixedFm(fixedFont);
    const QFontMetrics regularFm(dialog.font());
    const QFontMetrics boldFm(boldFont);
    const QString titleText =
        initialPlan.requestedPackages.size() == 1
            ? tr("Remove XBPS package %1?").arg(initialPlan.requestedPackages.first())
            : tr("Remove %1 XBPS packages?").arg(initialPlan.requestedPackages.size());
    QFont titleFont = dialog.font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 1.5);
    const QFontMetrics titleFm(titleFont);

    const QString sudoNoteText = tr("Administrator password (sudo) will be requested inside Nexoid.");
    const QString depsText = tr("Also remove unused dependencies (-R)");
    const QString configsText = tr("Remove unused user configs, caches && data");
    const QString emptyDirsText = tr("Remove genuinely empty, unowned folders left behind");
    const QString conflictSubText = tr("Dependency conflict detected — removal cannot proceed safely.");
    const QString normalSubText = tr("%1 %2 will be removed (%3 freed).")
                                      .arg(initialPlan.items.size())
                                      .arg(initialPlan.items.size() == 1 ? tr("package") : tr("packages"),
                                           formatSize(initialPlan.totalFreedBytes));
    const QString cmdWithDepsText = QStringLiteral("$ sudo xbps-remove -Ry ")
        + initialPlan.requestedPackages.join(QLatin1Char(' '));

    int preferredContentW = qMax(titleFm.horizontalAdvance(titleText) + 50 + 4,
                                 fixedFm.horizontalAdvance(QStringLiteral("$ ") + initialPlan.commandDisplay) + 26);
    preferredContentW = qMax(preferredContentW, fixedFm.horizontalAdvance(cmdWithDepsText) + 26);
    preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(conflictSubText) + 50 + 4);
    preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(normalSubText) + 50 + 4);
    preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(sudoNoteText) + 26);
    preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(depsText) + 32);
    preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(configsText) + 32);
    preferredContentW = qMax(preferredContentW, regularFm.horizontalAdvance(emptyDirsText) + 32);
    if (initialPlan.blockedByDeps) {
        for (const QString &line : initialPlan.errorText.split(QLatin1Char('\n'))) {
            preferredContentW = qMax(preferredContentW, qMin(fixedFm.horizontalAdvance(line) + 26, 680));
        }
    } else {
        for (const XbpsInstallPreviewItem &it : initialPlan.items) {
            preferredContentW = qMax(preferredContentW,
                                     fixedFm.horizontalAdvance(it.pkgver) + 10
                                         + regularFm.horizontalAdvance(formatSize(it.installedBytes)) + 26);
        }
        preferredContentW = qMax(preferredContentW,
                                 boldFm.horizontalAdvance(tr("Total freed disk space")) + 10
                                     + boldFm.horizontalAdvance(formatSize(initialPlan.totalFreedBytes)) + 26);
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

    auto *subLabel = new QLabel(&dialog);
    applyMutedPalette(subLabel);
    fixWrappedHeight(subLabel, headerTextW);
    headerCol->addWidget(subLabel, 0, Qt::AlignLeft);

    headerRow->addLayout(headerCol);
    headerRow->addStretch(1);
    layout->addLayout(headerRow);

    // Command card
    auto *cmdCard = new QFrame(&dialog);
    cmdCard->setObjectName(QStringLiteral("confirmXbpsRmCmdCard"));
    cmdCard->setStyleSheet(
        QStringLiteral("QFrame#confirmXbpsRmCmdCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
            .arg(cardBg, borderCol));
    auto *cmdLayout = new QVBoxLayout(cmdCard);
    cmdLayout->setContentsMargins(10, 7, 10, 7);
    cmdLayout->setSpacing(3);

    auto *cmdTitle = new QLabel(tr("Command"), cmdCard);
    cmdTitle->setFont(boldFont);
    cmdTitle->setStyleSheet(QStringLiteral("background: transparent;"));
    cmdLayout->addWidget(cmdTitle);

    auto *cmdLine = new QLabel(cmdCard);
    cmdLine->setFont(fixedFont);
    cmdLine->setTextFormat(Qt::PlainText);
    cmdLine->setTextInteractionFlags(Qt::TextSelectableByMouse);
    cmdLine->setStyleSheet(QStringLiteral("background: transparent;"));
    cmdLayout->addWidget(cmdLine);

    auto *sudoNote = new QLabel(sudoNoteText, cmdCard);
    sudoNote->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));
    fixWrappedHeight(sudoNote, cardInnerW);
    cmdLayout->addWidget(sudoNote);
    layout->addWidget(cmdCard);

    // Dynamic package preview card
    auto *pkgCard = new QFrame(&dialog);
    pkgCard->setObjectName(QStringLiteral("confirmXbpsRmPkgCard"));
    pkgCard->setStyleSheet(
        QStringLiteral("QFrame#confirmXbpsRmPkgCard { background-color: %1; border: 1px solid %2; border-radius: 6px; }")
            .arg(cardBg, borderCol));
    auto *pkgLayout = new QVBoxLayout(pkgCard);
    pkgLayout->setContentsMargins(10, 7, 10, 7);
    pkgLayout->setSpacing(3);
    layout->addWidget(pkgCard);

    // Removal options checkboxes
    auto *optDepsCheck = new QCheckBox(depsText, &dialog);
    optDepsCheck->setChecked(initialPlan.removeUnusedDeps);
    layout->addWidget(optDepsCheck);

    auto *optConfigsCheck = new QCheckBox(configsText, &dialog);
    optConfigsCheck->setChecked(true);
    optConfigsCheck->setToolTip(
        tr("Also remove unused user configs, caches and data no longer needed by any installed app."));
    layout->addWidget(optConfigsCheck);

    auto *optEmptyDirsCheck = new QCheckBox(emptyDirsText, &dialog);
    optEmptyDirsCheck->setChecked(true);
    optEmptyDirsCheck->setToolTip(
        tr("Only folders verified as genuinely empty and not owned by any XBPS package are removed."));
    layout->addWidget(optEmptyDirsCheck);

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
                                       tr("Remove"),
                                       &dialog);
    confirmBtn->setIconSize(QSize(16, 16));
    confirmBtn->setMinimumHeight(30);
    connect(confirmBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    btnRow->addWidget(confirmBtn);
    pinConfirmDialogButtons(dialog, btnRow);

    auto populatePreview = [&](const XbpsRemovePlan &plan) {
        while (QLayoutItem *child = pkgLayout->takeAt(0)) {
            if (QWidget *w = child->widget()) {
                delete w;
            } else if (QLayout *l = child->layout()) {
                while (QLayoutItem *sub = l->takeAt(0)) {
                    if (QWidget *sw = sub->widget()) {
                        delete sw;
                    }
                    delete sub;
                }
            }
            delete child;
        }

        cmdLine->setText(QStringLiteral("$ ") + plan.commandDisplay);
        fixWrappedHeight(cmdLine, cardInnerW);

        if (plan.blockedByDeps) {
            subLabel->setText(tr("Dependency conflict detected — removal cannot proceed safely."));
        } else {
            subLabel->setText(
                tr("%1 %2 will be removed (%3 freed).")
                    .arg(plan.items.size())
                    .arg(plan.items.size() == 1 ? tr("package") : tr("packages"),
                         formatSize(plan.totalFreedBytes)));
        }
        fixWrappedHeight(subLabel, headerTextW);

        auto *hdr = new QLabel(
            plan.blockedByDeps
                ? tr("Dependency conflict — removal blocked:")
                : tr("Packages to remove"),
            pkgCard);
        hdr->setFont(boldFont);
        hdr->setStyleSheet(plan.blockedByDeps
                               ? QStringLiteral("color: %1; background: transparent;").arg(m_critColor.name())
                               : QStringLiteral("background: transparent;"));
        pkgLayout->addWidget(hdr);

        if (plan.blockedByDeps) {
            auto *errLbl = new QLabel(plan.errorText, pkgCard);
            errLbl->setFont(fixedFont);
            errLbl->setTextFormat(Qt::PlainText);
            errLbl->setStyleSheet(QStringLiteral("background: transparent;"));
            fixWrappedHeight(errLbl, cardInnerW);
            pkgLayout->addWidget(errLbl);
        } else {
            for (const XbpsInstallPreviewItem &it : plan.items) {
                auto *row = new QHBoxLayout();
                row->setContentsMargins(0, 0, 0, 0);
                row->setSpacing(10);

                const QString rightText = formatSize(it.installedBytes);
                auto *right = new QLabel(rightText, pkgCard);
                right->ensurePolished();
                const int rightW = qMax(right->sizeHint().width(),
                                        regularFm.horizontalAdvance(rightText));
                right->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
                right->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(m_mutedColor.name()));

                auto *left = new QLabel(it.pkgver, pkgCard);
                left->setFont(fixedFont);
                left->setTextFormat(Qt::PlainText);
                left->setTextInteractionFlags(Qt::TextSelectableByMouse);
                left->setStyleSheet(QStringLiteral("background: transparent;"));
                fixWrappedHeight(left, qMax(120, cardInnerW - rightW - 10));
                row->addWidget(left, 0, Qt::AlignLeft | Qt::AlignVCenter);
                row->addStretch(1);
                row->addWidget(right, 0, Qt::AlignRight | Qt::AlignVCenter);
                pkgLayout->addLayout(row);
            }

            auto *div = new QFrame(pkgCard);
            div->setFrameShape(QFrame::NoFrame);
            div->setFixedHeight(1);
            div->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
            pkgLayout->addWidget(div);

            auto *totRow = new QHBoxLayout();
            totRow->setContentsMargins(0, 0, 0, 0);
            auto *totLbl = new QLabel(tr("Total freed disk space"), pkgCard);
            totLbl->setFont(boldFont);
            totLbl->setStyleSheet(QStringLiteral("background: transparent;"));
            totRow->addWidget(totLbl, 1);

            auto *totVal = new QLabel(formatSize(plan.totalFreedBytes), pkgCard);
            totVal->setFont(boldFont);
            totVal->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            totVal->setStyleSheet(QStringLiteral("background: transparent;"));
            totRow->addWidget(totVal, 0);
            pkgLayout->addLayout(totRow);
        }

        confirmBtn->setEnabled(!plan.blockedByDeps && plan.allowed);
        fitDialogToContent(dialog, dialogWidth);
    };

    populatePreview(initialPlan);

    connect(optDepsCheck, &QCheckBox::toggled, &dialog, [&](bool removeDeps) {
        const XbpsRemovePlan updated = XbpsRepoEngine::buildRemovePlan(
            initialPlan.requestedPackages, removeDeps, m_includeDangerousSystem);
        populatePreview(updated);
    });

    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    if (optionsOut) {
        optionsOut->removeUnusedDeps = optDepsCheck->isChecked();
        optionsOut->removeUserConfigs = optConfigsCheck->isChecked();
        optionsOut->cleanEmptyDirs = optEmptyDirsCheck->isChecked();
    }
    return true;
}

void MainWindow::onXbpsRemoveClicked()
{
    if (m_xbpsActionBusy || !m_xbpsModel) {
        return;
    }
    const QStringList selected = m_xbpsModel->removeCheckedPackages();
    if (selected.isEmpty()) {
        return;
    }

    const bool defaultDeps = m_xbpsRemoveDepsCheck ? m_xbpsRemoveDepsCheck->isChecked() : true;
    const XbpsRemovePlan plan = XbpsRepoEngine::buildRemovePlan(selected, defaultDeps, m_includeDangerousSystem);

    XbpsRemoveOptions opts;
    opts.removeUnusedDeps = defaultDeps;
    opts.removeUserConfigs = true;
    opts.cleanEmptyDirs = true;
    opts.createBackupBeforeConfigDelete = m_optCreateBackup->isChecked();
    opts.moveUserConfigsToTrash = !m_optDeletePermanent->isChecked();
    opts.allowProtectedSystem = m_includeDangerousSystem;
    opts.triggerRefreshApps = false;

    if (m_skipConfirmDialogs) {
        if (plan.blockedByDeps || !plan.allowed) {
            showMessage(KMessageWidget::Warning,
                        tr("Cannot remove selected packages:\n%1").arg(plan.errorText),
                        true);
            return;
        }
    } else if (!confirmXbpsRemoveDialog(plan, &opts)) {
        return;
    }

    // Keep action bar checkbox synced with what user confirmed in dialog.
    if (m_xbpsRemoveDepsCheck && m_xbpsRemoveDepsCheck->isChecked() != opts.removeUnusedDeps) {
        const QSignalBlocker blocker(m_xbpsRemoveDepsCheck);
        m_xbpsRemoveDepsCheck->setChecked(opts.removeUnusedDeps);
    }

    const QString actionDesc = selected.size() == 1
        ? tr("to remove %1").arg(selected.first())
        : tr("to remove %1 XBPS packages").arg(selected.size());

    QString sudoPassword;
    if (!promptSudoPasswordForAction(actionDesc, &sudoPassword)) {
        showMessage(KMessageWidget::Information, tr("Removal cancelled."), true);
        return;
    }

    m_xbpsActionBusy = true;
    ++m_xbpsProgressGeneration;
    updateXbpsActionButtons();
    {
        XbpsProgressInfo init;
        init.stage = XbpsProgressStage::Removing;
        init.percent = 0;
        init.itemCount = qMax(selected.size(), plan.items.size());
        init.currentPackage = selected.first();
        showXbpsProgress(init);
    }
    showMessage(KMessageWidget::Information,
                selected.size() == 1
                    ? tr("Removing %1…").arg(selected.first())
                    : tr("Removing %1 XBPS packages…").arg(selected.size()),
                false);
    appendLog(QStringLiteral(""));
    appendLog(tr("[%1] Removing XBPS packages: %2…")
                  .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")),
                       selected.join(QStringLiteral(", "))));

    const quint64 progGen = m_xbpsProgressGeneration;
    QPointer<MainWindow> guard(this);
    QThread *worker = QThread::create([guard, progGen, selected, opts, sudoPassword = std::move(sudoPassword)]() mutable {
        QElapsedTimer throttleTimer;
        XbpsProgressStage lastStage = XbpsProgressStage::Preparing;
        QString lastPkg;
        auto onProg = [guard, progGen, &throttleTimer, &lastStage, &lastPkg](const XbpsProgressInfo &info) {
            const bool urgent = (info.stage != lastStage || info.currentPackage != lastPkg
                                 || info.percent >= 100 || info.filePercent >= 100 || !throttleTimer.isValid());
            if (!urgent && throttleTimer.elapsed() < 50) {
                return;
            }
            throttleTimer.restart();
            lastStage = info.stage;
            lastPkg = info.currentPackage;
            if (!guard) {
                return;
            }
            QMetaObject::invokeMethod(
                guard,
                [guard, progGen, info]() {
                    if (guard && guard->m_xbpsActionBusy && guard->m_xbpsProgressGeneration == progGen) {
                        guard->showXbpsProgress(info);
                    }
                },
                Qt::QueuedConnection);
        };
        const XbpsActionResult res = XbpsRepoEngine::removePackages(selected, opts, sudoPassword, QString(), onProg);
        sudoPassword.fill(QChar::Null);

        QMetaObject::invokeMethod(
            guard,
            [guard, selected, res]() {
                if (!guard) {
                    return;
                }
                guard->m_xbpsActionBusy = false;
                for (const QString &line : res.logLines) {
                    guard->appendLog(line);
                }
                if (res.success) {
                    XbpsInstallHistory::removePackages(guard->m_nexoidXbpsHistory, selected);
                    if (guard->m_xbpsModel) {
                        guard->m_xbpsModel->setNexoidInstalledRecords(guard->m_nexoidXbpsHistory);
                    }
                    guard->appendLog(MainWindow::tr("  Summary: %1").arg(res.summary));
                    guard->finishXbpsProgress(true, res.summary);
                    guard->showMessage(KMessageWidget::Positive, res.summary + QLatin1Char('.'), true);
                    if (!guard->isActiveWindow()) {
                        guard->notify(MainWindow::tr("Nexoid — XBPS Removal"), res.summary);
                    }
                    guard->m_xbpsModel->clearRemoveChecked();
                    guard->loadXbpsCatalog(true);
                    guard->rescanAll();
                } else {
                    guard->appendLog(MainWindow::tr("  ERROR: %1").arg(res.error));
                    guard->finishXbpsProgress(false);
                    guard->showMessage(KMessageWidget::Error,
                                       MainWindow::tr("Failed to remove XBPS packages: %1").arg(res.error),
                                       true);
                }
                guard->updateXbpsActionButtons();

                if (res.success && res.desktopRefreshRecommended) {
                    const int count = res.detectedDesktopFiles.size();
                    guard->promptAndRunKdeRefresh(
                        count == 1
                            ? MainWindow::tr("1 removed desktop entry was detected. Refresh KDE Plasma to clear it from the launcher and icon caches?")
                            : MainWindow::tr("%1 removed desktop entries were detected. Refresh KDE Plasma to clear them from the launcher and icon caches?").arg(count),
                        res.detectedDesktopFiles);
                }
            },
            Qt::QueuedConnection);
    });
    trackWorkerThread(worker);
    worker->start();
    sudoPassword.fill(QChar::Null);
}

