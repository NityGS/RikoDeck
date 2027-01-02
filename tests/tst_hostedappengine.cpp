#include "hostedappengine.h"

#include "apppathresolver.h"
#include "desktopappscanner.h"
#include "processmonitor.h"
#include "uninstallengine.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QTest>

namespace
{
bool writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    return f.write(data) == data.size();
}
} // namespace

class TestHostedAppEngine : public QObject
{
    Q_OBJECT

private slots:
    void testSteamGameDetectionAndDeepProtonStorage()
    {
        QTemporaryDir tempHome;
        QVERIFY(tempHome.isValid());

        // Seed a realistic Steam library with global files + Among Us (945360) + Proton AppData + symlink trap
        QVERIFY(writeFile(tempHome.filePath(QStringLiteral(".steam/registry.vdf")), "global steam\n"));
        QVERIFY(writeFile(
            tempHome.filePath(QStringLiteral(".local/share/Steam/steamapps/libraryfolders.vdf")),
            "\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\""
                + tempHome.filePath(QStringLiteral(".local/share/Steam")).toUtf8()
                + "\"\n\t}\n}\n"));
        QVERIFY(writeFile(
            tempHome.filePath(QStringLiteral(".local/share/Steam/steamapps/appmanifest_945360.acf")),
            "\"AppState\"\n{\n\t\"appid\"\t\"945360\"\n\t\"installdir\"\t\"Among Us\"\n}\n"));
        QVERIFY(writeFile(
            tempHome.filePath(QStringLiteral(".local/share/Steam/steamapps/common/Among Us/Among Us.exe")),
            "gamebin"));
        QVERIFY(writeFile(
            tempHome.filePath(QStringLiteral(".local/share/Steam/steamapps/shadercache/945360/foz.bin")),
            "shaders"));
        QVERIFY(writeFile(
            tempHome.filePath(QStringLiteral(".local/share/Steam/steamapps/compatdata/945360/pfx/drive_c/users/steamuser/AppData/LocalLow/Innersloth/Among Us/settings.amogus")),
            "settings"));
        QVERIFY(writeFile(
            tempHome.filePath(QStringLiteral(".local/share/Steam/steamapps/compatdata/945360/pfx/drive_c/users/steamuser/AppData/Local/dxvk/cache.dxvk.bin")),
            "dxvk"));
        QVERIFY(writeFile(
            tempHome.filePath(QStringLiteral(".local/share/Steam/steamapps/compatdata/945360/pfx/drive_c/users/steamuser/AppData/Local/Temp/vcredist.log")),
            "temp log"));
        QVERIFY(writeFile(
            tempHome.filePath(QStringLiteral(".local/share/Steam/userdata/123456/945360/remotecache.vdf")),
            "saves"));

        // Symlink trap: Proton symlinks drive_c/users/steamuser/Documents/Downloads -> $HOME/Downloads
        QVERIFY(writeFile(tempHome.filePath(QStringLiteral("Downloads/secret.txt")), "keep"));
        QDir().mkpath(tempHome.filePath(
            QStringLiteral(".local/share/Steam/steamapps/compatdata/945360/pfx/drive_c/users/steamuser/Documents/My Games")));
        QVERIFY(QFile::link(
            tempHome.filePath(QStringLiteral("Downloads")),
            tempHome.filePath(QStringLiteral(".local/share/Steam/steamapps/compatdata/945360/pfx/drive_c/users/steamuser/Documents/My Games/EscapedLink"))));

        const QString desktopPath = tempHome.filePath(QStringLiteral(".local/share/applications/Among Us.desktop"));
        QVERIFY(writeFile(
            desktopPath,
            "[Desktop Entry]\n"
            "Name=Among Us\n"
            "Comment=Play this game on Steam\n"
            "Exec=steam steam://rungameid/945360\n"
            "Icon=steam_icon_945360\n"
            "Terminal=false\n"
            "Type=Application\n"
            "Categories=Game;\n"));

        DesktopAppInfo app;
        QVERIFY(DesktopAppScanner::parseDesktopFile(desktopPath, AppOrigin::Local, &app));
        app.origin = AppOrigin::Local;
        app.hostedKind = HostedAppKind::None;
        QVERIFY(HostedAppEngine::detectAndClassify(app, tempHome.path()));
        QCOMPARE(app.origin, AppOrigin::Hosted);
        QCOMPARE(app.hostedKind, HostedAppKind::Steam);
        QCOMPARE(app.hostedPlatform, QStringLiteral("Steam"));
        QCOMPARE(app.hostedAppId, QStringLiteral("945360"));
        QVERIFY(app.xbpsPackage.isEmpty());
        QVERIFY(app.flatpakId.isEmpty());
        QCOMPARE(app.hostedInstallDir,
                 QDir::cleanPath(tempHome.filePath(QStringLiteral(".local/share/Steam/steamapps/common/Among Us"))));

        AppPathResolver resolver(tempHome.path());
        resolver.resolve(app);

        bool hasCommonInstall = false;
        bool hasAppDataGameSaves = false;
        bool hasDxvkCache = false;
        bool hasTempCache = false;
        bool hasShaderCache = false;
        bool hasCompatData = false;
        bool hasUserData = false;
        bool hasGlobalSteam = false;
        bool hasEscapedSymlink = false;
        for (const AppDataPath &p : app.paths) {
            if (p.path.endsWith(QStringLiteral("/steamapps/common/Among Us"))) {
                hasCommonInstall = true;
                QCOMPARE(p.category, EntryCategory::Data);
                QVERIFY(!p.defaultSelected);
            }
            if (p.path.endsWith(QStringLiteral("/AppData/LocalLow/Innersloth/Among Us"))) {
                hasAppDataGameSaves = true;
                QCOMPARE(p.category, EntryCategory::Config);
                QVERIFY(!p.defaultSelected);
            }
            if (p.path.endsWith(QStringLiteral("/AppData/Local/dxvk"))) {
                hasDxvkCache = true;
                QCOMPARE(p.category, EntryCategory::Cache);
                QVERIFY(p.defaultSelected);
            }
            if (p.path.endsWith(QStringLiteral("/AppData/Local/Temp"))) {
                hasTempCache = true;
                QCOMPARE(p.category, EntryCategory::Cache);
                QVERIFY(p.defaultSelected);
            }
            if (p.path.endsWith(QStringLiteral("/shadercache/945360"))) {
                hasShaderCache = true;
                QCOMPARE(p.category, EntryCategory::Cache);
                QVERIFY(p.defaultSelected);
            }
            if (p.path.endsWith(QStringLiteral("/compatdata/945360"))) {
                hasCompatData = true;
                QCOMPARE(p.category, EntryCategory::Data);
                QVERIFY(!p.defaultSelected);
            }
            if (p.path.endsWith(QStringLiteral("/userdata/123456/945360"))) {
                hasUserData = true;
                QCOMPARE(p.category, EntryCategory::Data);
                QVERIFY(!p.defaultSelected);
            }
            if (p.path.endsWith(QStringLiteral("/.steam")) || p.path.endsWith(QStringLiteral("/.local/share/Steam"))) {
                hasGlobalSteam = true;
            }
            if (p.path.contains(QStringLiteral("EscapedLink")) || p.path.contains(QStringLiteral("Downloads"))) {
                hasEscapedSymlink = true;
            }
        }
        QVERIFY(hasCommonInstall);
        QVERIFY(hasAppDataGameSaves);
        QVERIFY(hasDxvkCache);
        QVERIFY(hasTempCache);
        QVERIFY(hasShaderCache);
        QVERIFY(hasCompatData);
        QVERIFY(hasUserData);
        QVERIFY(!hasGlobalSteam);
        QVERIFY(!hasEscapedSymlink);

        // Steam game must NEVER be uninstallable via xbps-remove steam!
        UninstallEngine uninstaller(tempHome.path());
        QString reason;
        QVERIFY(UninstallEngine::isProtectedFromUninstall(app, &reason, true));
        QVERIFY(reason.contains(QStringLiteral("Steam")));
    }

    void testSteamClientItselfIsNotClassifiedAsHosted()
    {
        DesktopAppInfo steamClient;
        steamClient.desktopId = QStringLiteral("steam");
        steamClient.name = QStringLiteral("Steam");
        steamClient.binaryName = QStringLiteral("steam");
        steamClient.execRaw = QStringLiteral("/usr/bin/steam %U");
        steamClient.origin = AppOrigin::Native;
        steamClient.xbpsPackage = QStringLiteral("steam");

        QVERIFY(!HostedAppEngine::detectAndClassify(steamClient));
        QCOMPARE(steamClient.origin, AppOrigin::Native);
        QCOMPARE(steamClient.xbpsPackage, QStringLiteral("steam"));
    }

    void testHeroicAndLutrisMetadataParsing()
    {
        QTemporaryDir tempHome;
        QVERIFY(tempHome.isValid());

        const QString heroicInstall = tempHome.filePath(QStringLiteral("Games/Heroic/Rocket"));
        const QString heroicPfx = tempHome.filePath(QStringLiteral("Games/Heroic/Prefixes/Rocket"));
        QVERIFY(writeFile(heroicInstall + QStringLiteral("/Rocket.exe"), "bin"));
        QVERIFY(writeFile(heroicPfx + QStringLiteral("/drive_c/users/steamuser/AppData/Roaming/Rocket/config.ini"), "k=v\n"));
        QVERIFY(writeFile(
            tempHome.filePath(QStringLiteral(".config/heroic/GamesConfig/Sugar.json")),
            "{\"Sugar\":{\"winePrefix\":\"" + heroicPfx.toUtf8() + "\"}}"));
        QVERIFY(writeFile(
            tempHome.filePath(QStringLiteral(".config/heroic/legendaryConfig/legendary/installed.json")),
            "{\"Sugar\":{\"install_path\":\"" + heroicInstall.toUtf8() + "\"}}"));

        DesktopAppInfo heroicApp;
        heroicApp.name = QStringLiteral("Rocket");
        heroicApp.binaryName = QStringLiteral("heroic");
        heroicApp.execRaw = QStringLiteral("xdg-open heroic://launch/legendary/Sugar");
        QVERIFY(HostedAppEngine::detectAndClassify(heroicApp, tempHome.path()));
        QCOMPARE(heroicApp.hostedKind, HostedAppKind::Heroic);
        QCOMPARE(heroicApp.hostedInstallDir, QDir::cleanPath(heroicInstall));

        AppPathResolver resolver(tempHome.path());
        resolver.resolve(heroicApp);
        bool sawInstall = false;
        bool sawJson = false;
        bool sawAppData = false;
        for (const AppDataPath &p : heroicApp.paths) {
            if (p.path == QDir::cleanPath(heroicInstall)) sawInstall = true;
            if (p.path.endsWith(QStringLiteral("/GamesConfig/Sugar.json"))) sawJson = true;
            if (p.path.endsWith(QStringLiteral("/AppData/Roaming/Rocket"))) sawAppData = true;
        }
        QVERIFY(sawInstall);
        QVERIFY(sawJson);
        QVERIFY(sawAppData);

        const auto lutrisMeta = HostedAppEngine::parseLutrisGameYaml(
            QStringLiteral("game:\n  exe: '/home/nity/Games/Foo/foo.exe'\n  prefix: '/home/nity/Games/FooPrefix'\nwine:\n  version: ge-proton\n"),
            QStringLiteral("/tmp/foo.yml"));
        QCOMPARE(lutrisMeta.installDir, QStringLiteral("/home/nity/Games/Foo"));
        QCOMPARE(lutrisMeta.winePrefix, QStringLiteral("/home/nity/Games/FooPrefix"));
    }

    void testWebAppFlatpakAndUserDataDirDetection()
    {
        QTemporaryDir tempHome;
        QVERIFY(tempHome.isValid());

        const QString pwaDir = tempHome.filePath(
            QStringLiteral(".var/app/org.chromium.Chromium/config/chromium/Profile 1/Web Applications/_crx_abcdef123456"));
        QVERIFY(writeFile(pwaDir + QStringLiteral("/icon.png"), "png"));

        DesktopAppInfo pwa;
        pwa.desktopId = QStringLiteral("chrome-abcdef123456-Profile_1");
        pwa.desktopFilePath = tempHome.filePath(QStringLiteral(".local/share/applications/chrome-abcdef123456-Profile_1.desktop"));
        pwa.binaryName = QStringLiteral("chromium");
        pwa.execRaw = QStringLiteral("flatpak run org.chromium.Chromium --profile-directory=\"Profile 1\" --app-id=abcdef123456");
        QVERIFY(HostedAppEngine::detectAndClassify(pwa, tempHome.path()));
        QCOMPARE(pwa.origin, AppOrigin::Hosted);
        QCOMPARE(pwa.hostedKind, HostedAppKind::WebApp);
        QCOMPARE(pwa.hostedAppId, QStringLiteral("abcdef123456"));

        AppPathResolver resolver(tempHome.path());
        resolver.resolve(pwa);
        QCOMPARE(pwa.paths.size(), 1);
        QCOMPARE(pwa.paths.first().path, QDir::cleanPath(pwaDir));

        // Real Chromium browser must NOT be classified as Hosted
        DesktopAppInfo browser;
        browser.desktopId = QStringLiteral("chromium");
        browser.desktopFilePath = QStringLiteral("/usr/share/applications/chromium.desktop");
        browser.binaryName = QStringLiteral("chromium");
        browser.execRaw = QStringLiteral("/usr/bin/chromium %U");
        QVERIFY(!HostedAppEngine::detectAndClassify(browser, tempHome.path()));
    }

    void testSteamProcessDetectionIgnoresDolphinAndSteamHelpers()
    {
        DesktopAppInfo amongUs;
        amongUs.name = QStringLiteral("Among Us");
        amongUs.origin = AppOrigin::Hosted;
        amongUs.hostedKind = HostedAppKind::Steam;
        amongUs.hostedPlatform = QStringLiteral("Steam");
        amongUs.hostedAppId = QStringLiteral("945360");
        amongUs.hostedInstallDir = QStringLiteral("/home/nity/.local/share/Steam/steamapps/common/Among Us");

        ProcessMonitor::ProcEntry dolphin;
        dolphin.pid = 5651;
        dolphin.commLower = QStringLiteral("dolphin");
        dolphin.exeBaseLower = QStringLiteral("dolphin");
        dolphin.exePathClean = QStringLiteral("/usr/bin/dolphin");
        dolphin.cmdline = QStringLiteral("dolphin /home/nity/.local/share/Steam/steamapps/common/Among Us");

        ProcessMonitor::ProcEntry steamClient;
        steamClient.pid = 1001;
        steamClient.commLower = QStringLiteral("steam");
        steamClient.exeBaseLower = QStringLiteral("steam");
        steamClient.exePathClean = QStringLiteral("/usr/lib32/steam/steam");

        ProcessMonitor::ProcEntry fossilize;
        fossilize.pid = 1002;
        fossilize.commLower = QStringLiteral("fossilize_replay");
        fossilize.exeBaseLower = QStringLiteral("fossilize_replay");
        fossilize.steamAppId = QStringLiteral("945360");

        ProcessMonitor::ProcEntry wineserver;
        wineserver.pid = 1003;
        wineserver.commLower = QStringLiteral("wineserver");
        wineserver.exeBaseLower = QStringLiteral("wineserver");
        wineserver.steamAppId = QStringLiteral("945360");

        ProcessMonitor pm;
        pm.setProcessesForTest({dolphin, steamClient, fossilize, wineserver});
        QVERIFY(!pm.statusForApp(amongUs).running);

        // Now add the actual Proton game process -> MUST be detected as running!
        ProcessMonitor::ProcEntry realGame;
        realGame.pid = 7777;
        realGame.commLower = QStringLiteral("among us.exe");
        realGame.exeBaseLower = QStringLiteral("wine64-preloader");
        realGame.exePathClean = QStringLiteral("/home/nity/.local/share/Steam/steamapps/common/Proton/files/bin/wine64-preloader");
        realGame.steamAppId = QStringLiteral("945360");

        pm.setProcessesForTest({dolphin, steamClient, fossilize, wineserver, realGame});
        const auto st = pm.statusForApp(amongUs);
        QVERIFY(st.running);
        QCOMPARE(st.pids, QVector<qint64>{7777});
    }
};

QTEST_MAIN(TestHostedAppEngine)
#include "tst_hostedappengine.moc"
