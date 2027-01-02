#include "mainwindow.h"
#include "singleinstance.h"
#include "uihelpers.h"
#include "uisound.h"

#include <QApplication>
#include <QByteArray>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLockFile>
#include <QPalette>
#include <QPixmap>
#include <QPushButton>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QStyleFactory>
#include <QStyleHints>
#include <QTextStream>
#include <QTimer>
#include <QTranslator>
#include <QVBoxLayout>
#include <QWindow>
#include <QtLogging>

#include <KAboutData>
#include <KAboutLicense>
#include <KConfigGroup>
#include <KSharedConfig>

#include <cstdio>

namespace
{
QtMessageHandler g_prevMessageHandler = nullptr;

void filteredMessageHandler(QtMsgType type, const QMessageLogContext &ctx, const QString &msg)
{
    // Void Linux's adwaita-icon-theme declares Inherits=AdwaitaLegacy even when the optional
    // adwaita-icon-theme-legacy package is not installed on XFCE/non-KDE systems.
    if (type == QtWarningMsg
        && ctx.category
        && qstrcmp(ctx.category, "kf.iconthemes") == 0
        && msg.contains(QStringLiteral("AdwaitaLegacy"))) {
        return;
    }
    if (g_prevMessageHandler) {
        g_prevMessageHandler(type, ctx, msg);
    } else {
        fprintf(stderr, "%s\n", msg.toLocal8Bit().constData());
    }
}

// Build a dedicated multi-resolution window/taskbar icon (sent via xdg-toplevel-icon-v1
// in premultiplied ARGB32 so KWin Wayland renders crisp edges with no alpha halo).
QIcon buildWindowIcon(const QIcon &fallbackIcon)
{
    QIcon windowIcon;
    for (int size : {16, 20, 22, 24, 32, 48, 64, 128}) {
        QImage img(QStringLiteral(":/appicon/%1.png").arg(size));
        if (!img.isNull()) {
            windowIcon.addPixmap(
                QPixmap::fromImage(img.convertToFormat(QImage::Format_ARGB32_Premultiplied)));
        }
    }
    return windowIcon.isNull() ? fallbackIcon : windowIcon;
}

bool looksLikeDarkThemeName(const QString &name)
{
    const QString low = name.toLower();
    return low.contains(QStringLiteral("dark"))
        || low.contains(QStringLiteral("noir"))
        || low.contains(QStringLiteral("black"))
        || low.contains(QStringLiteral("dracula"))
        || low.contains(QStringLiteral("mocha"))
        || low.contains(QStringLiteral("macchiato"))
        || low.contains(QStringLiteral("frappe"))
        || low.contains(QStringLiteral("nordic"))
        || low.contains(QStringLiteral("night"));
}

// Detect desktop dark-mode preference on non-KDE desktops (XFCE, GNOME, Sway, etc.).
bool detectNonKdeDarkMode(const QApplication &app)
{
    if (const QStyleHints *hints = QGuiApplication::styleHints()) {
        if (hints->colorScheme() == Qt::ColorScheme::Dark) {
            return true;
        }
        if (hints->colorScheme() == Qt::ColorScheme::Light) {
            return false;
        }
    }

    const QString gtkThemeEnv = qEnvironmentVariable("GTK_THEME");
    if (!gtkThemeEnv.isEmpty() && looksLikeDarkThemeName(gtkThemeEnv)) {
        return true;
    }

    // Check XFCE xfconf xsettings.xml (Net/ThemeName)
    QFile xfceFile(QDir::homePath()
                   + QStringLiteral("/.config/xfce4/xfconf/xfce-perchannel-xml/xsettings.xml"));
    if (xfceFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const QString xml = QString::fromUtf8(xfceFile.readAll());
        const int idx = xml.indexOf(QStringLiteral("name=\"ThemeName\""));
        if (idx >= 0) {
            const int end = xml.indexOf(QLatin1Char('>'), idx);
            if (end > idx && looksLikeDarkThemeName(xml.mid(idx, end - idx))) {
                return true;
            }
        }
    }

    // Check GTK 3 settings.ini
    QFile gtkFile(QDir::homePath() + QStringLiteral("/.config/gtk-3.0/settings.ini"));
    if (gtkFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream ts(&gtkFile);
        while (!ts.atEnd()) {
            const QString line = ts.readLine().trimmed();
            if (line.startsWith(QStringLiteral("gtk-application-prefer-dark-theme"), Qt::CaseInsensitive)) {
                const QString val = line.section(QLatin1Char('='), 1).trimmed().toLower();
                if (val == QLatin1String("1") || val == QLatin1String("true")) {
                    return true;
                }
            } else if (line.startsWith(QStringLiteral("gtk-theme-name"), Qt::CaseInsensitive)) {
                const QString val = line.section(QLatin1Char('='), 1).trimmed();
                if (looksLikeDarkThemeName(val)) {
                    return true;
                }
            }
        }
    }

    return app.palette().color(QPalette::Window).lightness() < 128;
}

QPalette buildBreezeDarkPalette()
{
    QPalette p;
    const QColor window(QStringLiteral("#2a2e32"));
    const QColor base(QStringLiteral("#1b1e20"));
    const QColor altBase(QStringLiteral("#232629"));
    const QColor button(QStringLiteral("#31363b"));
    const QColor text(QStringLiteral("#fcfcfc"));
    const QColor disabledText(QStringLiteral("#7f8c8d"));
    const QColor highlight(QStringLiteral("#3daee9"));
    const QColor link(QStringLiteral("#2980b9"));

    p.setColor(QPalette::Window, window);
    p.setColor(QPalette::WindowText, text);
    p.setColor(QPalette::Base, base);
    p.setColor(QPalette::AlternateBase, altBase);
    p.setColor(QPalette::ToolTipBase, button);
    p.setColor(QPalette::ToolTipText, text);
    p.setColor(QPalette::Text, text);
    p.setColor(QPalette::Button, button);
    p.setColor(QPalette::ButtonText, text);
    p.setColor(QPalette::BrightText, Qt::white);
    p.setColor(QPalette::Link, link);
    p.setColor(QPalette::Highlight, highlight);
    p.setColor(QPalette::HighlightedText, text);
    p.setColor(QPalette::PlaceholderText, disabledText);

    p.setColor(QPalette::Disabled, QPalette::WindowText, disabledText);
    p.setColor(QPalette::Disabled, QPalette::Text, disabledText);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, disabledText);
    p.setColor(QPalette::Disabled, QPalette::Highlight, QColor(QStringLiteral("#3b4045")));
    p.setColor(QPalette::Disabled, QPalette::HighlightedText, disabledText);
    return p;
}

QPalette buildBreezeLightPalette()
{
    QPalette p;
    const QColor window(QStringLiteral("#eff0f1"));
    const QColor base(QStringLiteral("#ffffff"));
    const QColor altBase(QStringLiteral("#f7f7f7"));
    const QColor button(QStringLiteral("#fcfcfc"));
    const QColor text(QStringLiteral("#232629"));
    const QColor disabledText(QStringLiteral("#7f8c8d"));
    const QColor highlight(QStringLiteral("#3daee9"));
    const QColor link(QStringLiteral("#2980b9"));

    p.setColor(QPalette::Window, window);
    p.setColor(QPalette::WindowText, text);
    p.setColor(QPalette::Base, base);
    p.setColor(QPalette::AlternateBase, altBase);
    p.setColor(QPalette::ToolTipBase, base);
    p.setColor(QPalette::ToolTipText, text);
    p.setColor(QPalette::Text, text);
    p.setColor(QPalette::Button, button);
    p.setColor(QPalette::ButtonText, text);
    p.setColor(QPalette::BrightText, Qt::white);
    p.setColor(QPalette::Link, link);
    p.setColor(QPalette::Highlight, highlight);
    p.setColor(QPalette::HighlightedText, Qt::white);
    p.setColor(QPalette::PlaceholderText, disabledText);

    p.setColor(QPalette::Disabled, QPalette::WindowText, disabledText);
    p.setColor(QPalette::Disabled, QPalette::Text, disabledText);
    p.setColor(QPalette::Disabled, QPalette::ButtonText, disabledText);
    return p;
}

QIcon configureAppAppearance(QApplication &app, QIcon *appIconOut = nullptr)
{
    const QString desktopEnv = qEnvironmentVariable("XDG_CURRENT_DESKTOP").toLower();
    const bool isKdeSession = desktopEnv.contains(QStringLiteral("kde"))
        || !qEnvironmentVariableIsEmpty("KDE_FULL_SESSION");

    // On non-KDE desktops (XFCE, GNOME, Sway, etc.), activate the bundled Breeze style
    // and matching Breeze Dark/Light palette so checkboxes, buttons, and cards render cleanly.
    if (!isKdeSession) {
        const QStringList styles = QStyleFactory::keys();
        for (const QString &s : styles) {
            if (s.compare(QStringLiteral("breeze"), Qt::CaseInsensitive) == 0) {
                QApplication::setStyle(s);
                break;
            }
        }
        const bool wantDark = detectNonKdeDarkMode(app);
        app.setPalette(wantDark ? buildBreezeDarkPalette() : buildBreezeLightPalette());
    }

    // Support portable/AppImage launches by searching bundled icons next to the executable.
    const QString bundledIcons =
        QDir(QCoreApplication::applicationDirPath() + QStringLiteral("/../share/icons")).canonicalPath();
    if (!bundledIcons.isEmpty()) {
        QStringList searchPaths = QIcon::themeSearchPaths();
        if (!searchPaths.contains(bundledIcons)) {
            searchPaths.prepend(bundledIcons);
            QIcon::setThemeSearchPaths(searchPaths);
        }
    }

    const bool dark = app.palette().color(QPalette::Window).lightness() < 128;
    const QString breezeIcons = dark ? QStringLiteral("breeze-dark") : QStringLiteral("breeze");
    if (!isKdeSession) {
        const QString hostTheme = QIcon::themeName();
        QIcon::setThemeName(breezeIcons);
        if (!hostTheme.isEmpty() && hostTheme.compare(QStringLiteral("Adwaita"), Qt::CaseInsensitive) != 0) {
            QIcon::setFallbackThemeName(hostTheme);
        } else {
            QIcon::setFallbackThemeName(QStringLiteral("hicolor"));
        }
    } else if (QIcon::fallbackThemeName().isEmpty()) {
        QIcon::setFallbackThemeName(breezeIcons);
    }

    const QIcon appIcon = QIcon::fromTheme(
        QStringLiteral("nexoid"),
        QIcon::fromTheme(QStringLiteral("edit-clear")));
    if (appIconOut) {
        *appIconOut = appIcon;
    }
    const QIcon windowIcon = buildWindowIcon(appIcon);
    app.setWindowIcon(windowIcon);
    return windowIcon;
}

void showAlreadyRunningDialog(QApplication &app, const SingleInstanceGuard &guard)
{
    if (QGuiApplication::platformName() == QLatin1String("offscreen")) {
        return;
    }

    // Prevent stacking multiple "Already Running" dialogs if the user clicks
    // the launcher repeatedly while the notice is already visible.
    QLockFile noticeLock(QDir(QDir::tempPath()).filePath(guard.serverName() + QStringLiteral("-notice.lock")));
    noticeLock.setStaleLockTime(0);
    if (!noticeLock.tryLock(0)) {
        guard.notifyRunningInstance();
        return;
    }

    QString savedLang = QStringLiteral("en_US");
    const QString configBase = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    if (!configBase.isEmpty() && QFileInfo::exists(configBase + QStringLiteral("/nexoidrc"))) {
        KSharedConfigPtr cfg = KSharedConfig::openConfig(QStringLiteral("nexoidrc"));
        const KConfigGroup grp = cfg->group(QStringLiteral("MainWindow"));
        UiSound::setMuted(grp.readEntry("MuteUiSounds", false));
        savedLang = grp.readEntry("Language", QStringLiteral("en_US"));
    }

    QTranslator translator;
    if (savedLang == QLatin1String("es_ES") && translator.load(QStringLiteral(":/i18n/nexoid_es_ES.qm"))) {
        app.installTranslator(&translator);
    }

    const QIcon windowIcon = configureAppAppearance(app);
    const bool dark = app.palette().color(QPalette::Window).lightness() < 128;
    const QColor accent = app.palette().color(QPalette::Active, QPalette::Highlight);
    const QString cardBg = dark ? QStringLiteral("#232629") : QStringLiteral("#eef1f4");
    const QString borderCol = dark ? QStringLiteral("#3b4045") : QStringLiteral("#c4cbd2");
    const QColor mutedCol(dark ? QStringLiteral("#9aa4ae") : QStringLiteral("#55606c"));

    NexoidUi::ConfirmDialog dialog(nullptr);
    dialog.setWindowTitle(QApplication::translate("main", "Nexoid Already Running"));
    dialog.setWindowIcon(windowIcon);

    const QString titleText = QApplication::translate("main", "Nexoid is already running");
    const QString subtitleText = QApplication::translate("main", "Only one Nexoid window can be open at a time.");
    const QString cardBodyText = QApplication::translate(
        "main",
        "Single-instance protection prevents conflicting disk scans, backups, XBPS package transactions, and runit service changes.");
    const QString cardHintText = QApplication::translate(
        "main",
        "Switch to the open window from your Plasma taskbar, or click \"Focus Existing Window\" below.");
    const qint64 pid = guard.existingPid();

    QFont titleFont = dialog.font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() + 2.0);
    const QFontMetrics titleFm(titleFont);
    const int preferredContentW = qMax(480, titleFm.horizontalAdvance(titleText) + 170);

    int dialogWidth = 0;
    auto *layout = NexoidUi::setupConfirmDialog(dialog, dialogWidth, preferredContentW);
    const int contentW = NexoidUi::confirmDialogContentWidth(dialogWidth);
    const int headerTextW = contentW - 56;
    const int cardInnerTextW = contentW - 24 - 28;

    // ---- Branded Header Row ----
    auto *headerRow = new QHBoxLayout();
    headerRow->setContentsMargins(0, 0, 0, 2);
    headerRow->setSpacing(12);

    headerRow->addWidget(
        NexoidUi::makeDialogHeaderIcon(&dialog, QStringLiteral("dialog-information"), dialog.devicePixelRatioF()),
        0,
        Qt::AlignLeft | Qt::AlignVCenter);

    auto *headerCol = new QVBoxLayout();
    headerCol->setContentsMargins(0, 0, 0, 0);
    headerCol->setSpacing(3);

    auto *titleLine = new QHBoxLayout();
    titleLine->setContentsMargins(0, 0, 0, 0);
    titleLine->setSpacing(8);

    auto *titleLbl = new QLabel(titleText, &dialog);
    titleLbl->setFont(titleFont);
    titleLbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(accent.name()));
    titleLine->addWidget(titleLbl, 0, Qt::AlignVCenter);

    if (pid > 0) {
        auto *pidPill = new QLabel(QApplication::translate("main", "PID %1").arg(pid), &dialog);
        QFont pillFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        pillFont.setPointSizeF(8.5);
        pillFont.setWeight(QFont::DemiBold);
        pidPill->setFont(pillFont);
        pidPill->setStyleSheet(
            QStringLiteral("QLabel {"
                           " background-color: rgba(%1, %2, %3, %4);"
                           " border: 1px solid rgba(%1, %2, %3, 145);"
                           " border-radius: 4px;"
                           " color: %5;"
                           " padding: 1px 7px;"
                           "}")
                .arg(accent.red())
                .arg(accent.green())
                .arg(accent.blue())
                .arg(dark ? 34 : 24)
                .arg(accent.name()));
        titleLine->addWidget(pidPill, 0, Qt::AlignVCenter);
    }
    titleLine->addStretch(1);
    headerCol->addLayout(titleLine);

    auto *subLbl = new QLabel(subtitleText, &dialog);
    {
        QPalette mp = subLbl->palette();
        mp.setColor(QPalette::WindowText, mutedCol);
        subLbl->setPalette(mp);
    }
    NexoidUi::fixWrappedLabelHeight(subLbl, headerTextW);
    headerCol->addWidget(subLbl, 0, Qt::AlignLeft);

    headerRow->addLayout(headerCol, 1);
    layout->addLayout(headerRow);

    // ---- Recessed Breeze Info Card ----
    auto *infoCard = new QFrame(&dialog);
    infoCard->setObjectName(QStringLiteral("alreadyRunningCard"));
    infoCard->setStyleSheet(
        QStringLiteral("QFrame#alreadyRunningCard {"
                       " background-color: %1;"
                       " border: 1px solid %2;"
                       " border-radius: 6px;"
                       "}")
            .arg(cardBg, borderCol));
    auto *cardLay = new QVBoxLayout(infoCard);
    cardLay->setContentsMargins(12, 10, 12, 10);
    cardLay->setSpacing(8);

    auto *protRow = new QHBoxLayout();
    protRow->setContentsMargins(0, 0, 0, 0);
    protRow->setSpacing(10);

    auto *protIcon = new QLabel(infoCard);
    protIcon->setFixedSize(16, 16);
    protIcon->setAlignment(Qt::AlignCenter);
    const QIcon lockIc = QIcon::fromTheme(QStringLiteral("object-locked-symbolic"),
                                          QIcon::fromTheme(QStringLiteral("object-locked")));
    protIcon->setPixmap(lockIc.pixmap(QSize(16, 16), dialog.devicePixelRatioF()));
    protRow->addWidget(protIcon, 0, Qt::AlignTop);

    auto *bodyLbl = new QLabel(cardBodyText, infoCard);
    bodyLbl->setStyleSheet(QStringLiteral("background: transparent;"));
    NexoidUi::fixWrappedLabelHeight(bodyLbl, cardInnerTextW);
    protRow->addWidget(bodyLbl, 1);
    cardLay->addLayout(protRow);

    auto *divider = new QFrame(infoCard);
    divider->setFrameShape(QFrame::NoFrame);
    divider->setFixedHeight(1);
    divider->setStyleSheet(QStringLiteral("background-color: %1; border: none;").arg(borderCol));
    cardLay->addWidget(divider);

    auto *hintRow = new QHBoxLayout();
    hintRow->setContentsMargins(0, 0, 0, 0);
    hintRow->setSpacing(10);

    auto *hintIcon = new QLabel(infoCard);
    hintIcon->setFixedSize(16, 16);
    hintIcon->setAlignment(Qt::AlignCenter);
    const QIcon infoActionIc = QIcon::fromTheme(QStringLiteral("info-symbolic"),
                                                QIcon::fromTheme(QStringLiteral("help-about-symbolic")));
    hintIcon->setPixmap(infoActionIc.pixmap(QSize(16, 16), dialog.devicePixelRatioF()));
    hintRow->addWidget(hintIcon, 0, Qt::AlignTop);

    auto *hintLbl = new QLabel(cardHintText, infoCard);
    hintLbl->setStyleSheet(QStringLiteral("background: transparent;"));
    NexoidUi::fixWrappedLabelHeight(hintLbl, cardInnerTextW);
    hintRow->addWidget(hintLbl, 1);
    cardLay->addLayout(hintRow);

    layout->addWidget(infoCard);

    // ---- Footer Row ----
    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 0, 0, 0);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);

    auto *closeBtn = new QPushButton(QIcon::fromTheme(QStringLiteral("dialog-close")),
                                     QApplication::translate("main", "Close"),
                                     &dialog);
    closeBtn->setMinimumHeight(30);
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    btnRow->addWidget(closeBtn);

    auto *focusBtn = new QPushButton(
        QIcon::fromTheme(QStringLiteral("window-duplicate"),
                         QIcon::fromTheme(QStringLiteral("dialog-ok-apply"))),
        QApplication::translate("main", "Focus Existing Window"),
        &dialog);
    focusBtn->setMinimumHeight(30);
    focusBtn->setDefault(true);
    QObject::connect(focusBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    btnRow->addWidget(focusBtn);

    NexoidUi::pinConfirmDialogButtons(dialog, btnRow);
    NexoidUi::fitDialogToContent(dialog, dialogWidth);

    UiSound::play(UiSound::Cue::Warning, false);
    const int execResult = dialog.exec();
    UiSound::shutdown();
    if (execResult == QDialog::Accepted) {
        guard.notifyRunningInstance();
    }
}
} // namespace

int main(int argc, char **argv)
{
    g_prevMessageHandler = qInstallMessageHandler(filteredMessageHandler);

    // When running from an AppImage, append bundled usr/share to XDG_DATA_DIRS so KF6
    // (KIconTheme, KNotifications) discovers the bundled breeze/breeze-dark icon themes cleanly.
    const QByteArray appDirEnv = qgetenv("APPDIR");
    if (!appDirEnv.isEmpty()) {
        const QByteArray bundledShare = appDirEnv + "/usr/share";
        const QByteArray curXdg = qgetenv("XDG_DATA_DIRS");
        if (curXdg.isEmpty()) {
            qputenv("XDG_DATA_DIRS", "/usr/local/share:/usr/share:" + bundledShare);
        } else if (!curXdg.split(':').contains(bundledShare)) {
            qputenv("XDG_DATA_DIRS", curXdg + ":" + bundledShare);
        }
    }

    QApplication app(argc, argv);

    SingleInstanceGuard instanceGuard;
    if (!instanceGuard.tryAcquire()) {
        showAlreadyRunningDialog(app, instanceGuard);
        return 0;
    }

    const QString configBase = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    if (!configBase.isEmpty() && QFileInfo::exists(configBase + QStringLiteral("/nexoidrc"))) {
        KSharedConfigPtr cfg = KSharedConfig::openConfig(QStringLiteral("nexoidrc"));
        const bool muteUiSounds = cfg->group(QStringLiteral("MainWindow")).readEntry("MuteUiSounds", false);
        UiSound::setMuted(muteUiSounds);
    }

    QIcon appIcon;
    const QIcon windowIcon = configureAppAppearance(app, &appIcon);

    // Distinct Wayland app_id so Plasma Task Manager uses the live xdg-toplevel-icon-v1
    // window/taskbar emblem instead of overriding it with nexoid.desktop's launcher icon.
    // Set it only via KAboutData::setApplicationData() so Qt 6.11 registers with
    // org.freedesktop.host.portal.Registry exactly once (avoiding duplicate-ID D-Bus errors).
    KAboutData aboutData(QStringLiteral("nexoid"),
                         QStringLiteral("Nexoid"),
                         QStringLiteral(NEXOID_VERSION));
    aboutData.setDesktopFileName(QStringLiteral("nexoid-live"));
    aboutData.setOrganizationDomain(QByteArrayLiteral("github.com/NityGS"));
    aboutData.setShortDescription(
        QApplication::translate("main", "Multi-purpose tool for Void Linux with KDE Plasma"));
    aboutData.setLicense(KAboutLicense::GPL_V3);
    aboutData.setCopyrightStatement(
        QApplication::translate("main", "© 2026 NityGS & Nexoid contributors"));
    aboutData.setHomepage(QStringLiteral("https://github.com/NityGS/Nexoid"));
    aboutData.addAuthor(QStringLiteral("NityGS"),
                        QApplication::translate("main", "Developer"));

    const QIcon brandIcon = QIcon::fromTheme(
        QStringLiteral("nexoid-brand"), appIcon);
    aboutData.setProgramLogo(brandIcon);
    KAboutData::setApplicationData(aboutData);

    MainWindow window;
    window.setWindowIcon(windowIcon);
    window.setRelaunchHooks(
        [&instanceGuard]() { instanceGuard.release(); },
        [&instanceGuard]() { instanceGuard.tryAcquire(); });
    QObject::connect(&instanceGuard,
                     &SingleInstanceGuard::activationRequested,
                     &window,
                     [&window](const QString &activationToken) {
        if (!activationToken.isEmpty()) {
            qputenv("XDG_ACTIVATION_TOKEN", activationToken.toUtf8());
        }
        QWidget *target = QApplication::activeModalWidget();
        if (!target) {
            target = &window;
        }
        if (target->isMinimized()) {
            target->showNormal();
        } else {
            target->show();
        }
        if (QWindow *wh = target->windowHandle()) {
            wh->requestActivate();
        }
        target->raise();
        target->activateWindow();
    });
    if (window.shouldStartMaximized()) {
        window.showMaximized();
    } else {
        window.show();
    }
    if (QWindow *wh = window.windowHandle()) {
        wh->setIcon(windowIcon);
    }
    if (!UiSound::isMuted() && QGuiApplication::platformName() != QLatin1String("offscreen")) {
        QTimer::singleShot(0, &window, []() { UiSound::preload(); });
    }

    return app.exec();
}
