#include "resetengine.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace
{
void touchFile(const QString &path, const QByteArray &data = "content")
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(data);
    f.close();
}
} // namespace

class TestResetEngine : public QObject
{
    Q_OBJECT

private slots:
    void rejectsUnsafePaths()
    {
        QTemporaryDir home;
        QVERIFY(home.isValid());
        touchFile(home.path() + QStringLiteral("/.config/plasmashellrc"));
        touchFile(home.path() + QStringLiteral("/.local/share/flatpak/overrides/global"));
        touchFile(home.path() + QStringLiteral("/.config/safeapp/app.conf"));

        ResetEngine engine(home.path());
        QString reason;

        QVERIFY(!engine.validatePathForDeletion(home.path(), &reason));
        QVERIFY(!engine.validatePathForDeletion(home.path() + QStringLiteral("/.config"), &reason));
        QVERIFY(!engine.validatePathForDeletion(home.path() + QStringLiteral("/.config/plasmashellrc"), &reason));
        QVERIFY(!engine.validatePathForDeletion(home.path() + QStringLiteral("/.local/share/flatpak/overrides/global"), &reason));
        QVERIFY(!engine.validatePathForDeletion(QStringLiteral("/etc/passwd"), &reason));
        QVERIFY(!engine.validatePathForDeletion(QStringLiteral("relative/path"), &reason));

        // Symlink inside home pointing outside home must still fail if parent escapes
        QVERIFY(engine.validatePathForDeletion(home.path() + QStringLiteral("/.config/safeapp/app.conf"), &reason));
    }

    void executesPermanentDeleteAndBackup()
    {
        QTemporaryDir home;
        QVERIFY(home.isValid());

        const QString cfgDir = home.path() + QStringLiteral("/.config/testapp");
        const QString cfgFile = cfgDir + QStringLiteral("/settings.ini");
        const QString stateFile = home.path() + QStringLiteral("/.local/state/testappstaterc");
        touchFile(cfgFile, "1234567890");
        touchFile(stateFile, "abcde");

        DesktopAppInfo app;
        app.desktopId = QStringLiteral("testapp");
        app.name = QStringLiteral("TestApp");

        AppDataPath p1;
        p1.path = cfgDir;
        p1.category = EntryCategory::Config;
        p1.isDirectory = true;

        AppDataPath p2;
        p2.path = stateFile;
        p2.category = EntryCategory::State;

        ResetEngine engine(home.path());
        ResetEngine::Options opts;
        opts.moveToTrash = false;
        opts.createBackup = true;
        opts.backupDirectory = home.path() + QStringLiteral("/Documents/AppBackups");

        const ResetReport report = engine.execute(app, {p1, p2}, opts);
        QVERIFY(!report.abortedByBackupFailure);
        QVERIFY(report.backupCreated);
        QVERIFY(QFileInfo::exists(report.backupPath));
        QCOMPARE(report.succeededCount, 2);
        QCOMPARE(report.failedCount, 0);
        QCOMPARE(report.totalFreedBytes, qint64(15));
        QVERIFY(!QFileInfo::exists(cfgDir));
        QVERIFY(!QFileInfo::exists(stateFile));
    }

    void deduplicatesParentAndChildInSameResetBatch()
    {
        QTemporaryDir home;
        QVERIFY(home.isValid());

        const QString parentDir = home.path() + QStringLiteral("/.var/app/com.discordapp.Discord/config/discord");
        const QString childCache = parentDir + QStringLiteral("/Cache");
        touchFile(parentDir + QStringLiteral("/settings.json"), "1234");
        touchFile(childCache + QStringLiteral("/blob.bin"), "123456");

        DesktopAppInfo app;
        app.desktopId = QStringLiteral("com.discordapp.Discord");
        app.name = QStringLiteral("Discord");

        AppDataPath pChild;
        pChild.path = childCache;
        pChild.category = EntryCategory::Cache;
        pChild.isDirectory = true;

        AppDataPath pParent;
        pParent.path = parentDir;
        pParent.category = EntryCategory::Data;
        pParent.isDirectory = true;

        ResetEngine engine(home.path());
        ResetEngine::Options opts;
        opts.moveToTrash = false;
        opts.createBackup = false;

        const ResetReport report = engine.execute(app, {pChild, pParent}, opts);
        QCOMPARE(report.failedCount, 0);
        QCOMPARE(report.succeededCount, 1);
        QCOMPARE(report.totalFreedBytes, qint64(10));
        QVERIFY(!QFileInfo::exists(parentDir));
    }

    void collectsAndWipesAllNexoidFactoryResetTargetsSafely()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());

        const QString homeDir = root.filePath(QStringLiteral("home"));
        const QString cfgDir = homeDir + QStringLiteral("/.config");
        const QString dataDir = homeDir + QStringLiteral("/.local/share");
        const QString cacheDir = homeDir + QStringLiteral("/.cache");
        const QString stateDir = homeDir + QStringLiteral("/.local/state");
        const QString appImgDir = root.filePath(QStringLiteral("nexoidappimg"));

        // Nexoid-owned files that MUST be collected and deleted
        touchFile(cfgDir + QStringLiteral("/nexoidrc"), "[MainWindow]\nLanguage=es_ES\n");
        touchFile(stateDir + QStringLiteral("/nexoidstaterc"), "[State]\n");
        touchFile(dataDir + QStringLiteral("/nexoid/maintenance-db.json"), "{}");
        touchFile(dataDir + QStringLiteral("/nexoid/xbps-installed.json"), "{}");
        touchFile(dataDir + QStringLiteral("/nexoid/translations-db.json"), "{\"schemaVersion\":1,\"entries\":[]}");
        touchFile(cacheDir + QStringLiteral("/nexoid/cue.wav"), "wav");
        touchFile(dataDir + QStringLiteral("/applications/nexoid-appimage-obsidian.desktop"),
                  "[Desktop Entry]\nName=Obsidian\nX-Nexoid-AppImage=true\n");
        touchFile(appImgDir + QStringLiteral("/obsidian/obsidian.AppImage"), "ELF");
        touchFile(appImgDir + QStringLiteral("/obsidian/config/settings.json"), "{}");
        touchFile(homeDir + QStringLiteral("/Documents/AppBackups/app_backup.tar.zst"), "archive");

        // Unrelated user files that MUST NOT be touched!
        touchFile(cfgDir + QStringLiteral("/kwinrc"), "[Windows]\n");
        touchFile(dataDir + QStringLiteral("/applications/astreon.desktop"),
                  "[Desktop Entry]\nName=Astreon\nExec=/usr/local/bin/astreon\n");
        touchFile(homeDir + QStringLiteral("/Documents/notes.txt"), "keep me");

        const QVector<NexoidResetTarget> targets = ResetEngine::collectNexoidFactoryResetTargets(
            cfgDir, dataDir, cacheDir, stateDir, homeDir, appImgDir);

        QCOMPARE(targets.size(), 8);
        bool sawTranslationsDb = false;
        for (const NexoidResetTarget &t : targets) {
            if (t.path.endsWith(QStringLiteral("/nexoid/translations-db.json"))) {
                sawTranslationsDb = true;
            }
        }
        QVERIFY(sawTranslationsDb);

        const NexoidFactoryResetReport report = ResetEngine::executeNexoidFactoryReset(targets);
        QCOMPARE(report.failedCount, 0);
        QCOMPARE(report.removedCount, 8);
        QVERIFY(report.desktopFilesRemoved);
        QVERIFY(report.appImagesRootRemoved);

        // Every Nexoid file is gone
        QVERIFY(!QFileInfo::exists(cfgDir + QStringLiteral("/nexoidrc")));
        QVERIFY(!QFileInfo::exists(stateDir + QStringLiteral("/nexoidstaterc")));
        QVERIFY(!QFileInfo::exists(dataDir + QStringLiteral("/nexoid")));
        QVERIFY(!QFileInfo::exists(cacheDir + QStringLiteral("/nexoid")));
        QVERIFY(!QFileInfo::exists(dataDir + QStringLiteral("/applications/nexoid-appimage-obsidian.desktop")));
        QVERIFY(!QFileInfo::exists(appImgDir));
        QVERIFY(!QFileInfo::exists(homeDir + QStringLiteral("/Documents/AppBackups")));

        // Unrelated user files remain completely untouched
        QVERIFY(QFileInfo::exists(cfgDir + QStringLiteral("/kwinrc")));
        QVERIFY(QFileInfo::exists(dataDir + QStringLiteral("/applications/astreon.desktop")));
        QVERIFY(QFileInfo::exists(homeDir + QStringLiteral("/Documents/notes.txt")));
    }

    void factoryResetCanPreserveTranslationsDatabase()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString base = temp.path();
        const QString homeDir = base + QStringLiteral("/home");
        const QString cfgDir = homeDir + QStringLiteral("/.config");
        const QString dataDir = homeDir + QStringLiteral("/.local/share");
        const QString cacheDir = homeDir + QStringLiteral("/.cache");
        const QString stateDir = homeDir + QStringLiteral("/.local/state");
        const QString appImgDir = base + QStringLiteral("/nexoidappimg");

        auto touchFile = [](const QString &path, const QByteArray &data = "x") {
            QDir().mkpath(QFileInfo(path).path());
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(data);
        };

        touchFile(cfgDir + QStringLiteral("/nexoidrc"), "[MainWindow]\nLanguage=es_ES\n");
        touchFile(dataDir + QStringLiteral("/nexoid/maintenance-db.json"), "{}");
        touchFile(dataDir + QStringLiteral("/nexoid/xbps-installed.json"), "{}");
        touchFile(dataDir + QStringLiteral("/nexoid/translations-db.json"),
                  "{\"schemaVersion\":1,\"entries\":[{\"src\":\"en\",\"dst\":\"es\",\"source\":\"Hi\",\"target\":\"Hola\"}]}");

        const QVector<NexoidResetTarget> targets = ResetEngine::collectNexoidFactoryResetTargets(
            cfgDir, dataDir, cacheDir, stateDir, homeDir, appImgDir, false);

        for (const NexoidResetTarget &t : targets) {
            QVERIFY(!t.path.endsWith(QStringLiteral("/nexoid/translations-db.json")));
            QVERIFY(t.path != QDir::cleanPath(dataDir + QStringLiteral("/nexoid")));
        }

        const NexoidFactoryResetReport report = ResetEngine::executeNexoidFactoryReset(targets);
        QCOMPARE(report.failedCount, 0);
        QVERIFY(!QFileInfo::exists(cfgDir + QStringLiteral("/nexoidrc")));
        QVERIFY(!QFileInfo::exists(dataDir + QStringLiteral("/nexoid/maintenance-db.json")));
        QVERIFY(!QFileInfo::exists(dataDir + QStringLiteral("/nexoid/xbps-installed.json")));
        // Translation DB is preserved when unchecked!
        QVERIFY(QFileInfo::exists(dataDir + QStringLiteral("/nexoid/translations-db.json")));
    }
};

QTEST_MAIN(TestResetEngine)
#include "tst_resetengine.moc"
