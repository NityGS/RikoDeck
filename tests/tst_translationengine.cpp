#include <QtTest/QTest>

#include "translationengine.h"

#include <QFileInfo>
#include <QTemporaryDir>

class TestTranslationEngine : public QObject
{
    Q_OBJECT

private slots:
    void detectsEnglishAndSpanishAccurately();
    void decodesNamedAndNumericHtmlEntities();
    void parsesGoogleAndMyMemoryResponses();
    void cachesBidirectionallyAndPersistsToLocalDatabase();
    void populateBilingualUsesLocalDbOfflineAndLearnsPairs();
    void clearsLocalDatabaseAndStats();
};

void TestTranslationEngine::detectsEnglishAndSpanishAccurately()
{
    QCOMPARE(TranslationEngine::detectLanguage(QStringLiteral("Fast and lightweight native video player")),
             QStringLiteral("en"));
    QCOMPARE(TranslationEngine::detectLanguage(QStringLiteral("Reproductor de vídeo nativo ligero y rápido")),
             QStringLiteral("es"));
    QCOMPARE(TranslationEngine::detectLanguage(QStringLiteral("Herramienta multiplataforma para gestionar archivos")),
             QStringLiteral("es"));
    QCOMPARE(TranslationEngine::detectLanguage(QStringLiteral("Cross-platform workspace for organizing your notes")),
             QStringLiteral("en"));
    // Morphological suffix hints
    QCOMPARE(TranslationEngine::detectLanguage(QStringLiteral("Optimización y administración")),
             QStringLiteral("es"));
}

void TestTranslationEngine::decodesNamedAndNumericHtmlEntities()
{
    QCOMPARE(TranslationEngine::decodeHtmlEntities(
                 QStringLiteral("Fast &amp; simple &quot;client&quot; &#39;v2&#39; &#x2014; ready")),
             QStringLiteral("Fast & simple \"client\" 'v2' — ready"));
}

void TestTranslationEngine::parsesGoogleAndMyMemoryResponses()
{
    const QByteArray googleJson = QByteArrayLiteral(
        "[[[\"Cliente ligero \",\"Lightweight client \",null,null,10],"
        "[\"para escritorio\",\"for desktop\",null,null,10]],null,\"en\"]");
    const TranslationOutcome g = TranslationEngine::parseGoogleTranslateResponse(
        googleJson, QStringLiteral("en"), QStringLiteral("es"));
    QVERIFY(g.ok);
    QCOMPARE(g.text, QStringLiteral("Cliente ligero para escritorio"));
    QCOMPARE(g.sourceLang, QStringLiteral("en"));
    QCOMPARE(g.targetLang, QStringLiteral("es"));
    QCOMPARE(g.provider, QStringLiteral("google"));

    const QByteArray myMemJson = QByteArrayLiteral(
        "{\"responseData\":{\"translatedText\":\"Lightweight &amp; fast native YouTube client\",\"match\":0.85},"
        "\"responseStatus\":200,\"quotaFinished\":false}");
    const TranslationOutcome m = TranslationEngine::parseMyMemoryResponse(
        myMemJson, QStringLiteral("es"), QStringLiteral("en"));
    QVERIFY(m.ok);
    QCOMPARE(m.text, QStringLiteral("Lightweight & fast native YouTube client"));
    QCOMPARE(m.provider, QStringLiteral("mymemory"));

    const QByteArray quotaJson = QByteArrayLiteral(
        "{\"responseData\":{\"translatedText\":\"MYMEMORY WARNING: QUOTA EXCEEDED\"},"
        "\"responseStatus\":200,\"quotaFinished\":true}");
    QVERIFY(!TranslationEngine::parseMyMemoryResponse(quotaJson, QStringLiteral("en"), QStringLiteral("es")).ok);
}

void TestTranslationEngine::cachesBidirectionallyAndPersistsToLocalDatabase()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dbPath = tmp.filePath(QStringLiteral("translations-db.json"));

    QVERIFY(TranslationEngine::storeTranslation(
        QStringLiteral("Fast native music player"),
        QStringLiteral("Reproductor de música nativo rápido"),
        QStringLiteral("en"),
        QStringLiteral("es"),
        QStringLiteral("google"),
        true,
        dbPath));
    QVERIFY(QFileInfo::exists(dbPath));

    // Drop in-memory cache to verify full reload from disk.
    TranslationEngine::clearMemoryCache();

    // Forward lookup (EN -> ES)
    const TranslationOutcome enToEs = TranslationEngine::translate(
        QStringLiteral("  fast   native music player "),
        QStringLiteral("en"),
        QStringLiteral("es"),
        false,
        1000,
        dbPath);
    QVERIFY(enToEs.ok);
    QVERIFY(enToEs.fromCache);
    QCOMPARE(enToEs.text, QStringLiteral("Reproductor de música nativo rápido"));

    // Automatic reverse lookup (ES -> EN)
    const TranslationOutcome esToEn = TranslationEngine::translate(
        QStringLiteral("Reproductor de música nativo rápido"),
        QStringLiteral("es"),
        QStringLiteral("en"),
        false,
        1000,
        dbPath);
    QVERIFY(esToEn.ok);
    QVERIFY(esToEn.fromCache);
    QCOMPARE(esToEn.text, QStringLiteral("Fast native music player"));

    const TranslationDbStats stats = TranslationEngine::databaseStats(dbPath);
    QCOMPARE(stats.entryCount, 2);
    QVERIFY(stats.sizeBytes > 0);
}

void TestTranslationEngine::populateBilingualUsesLocalDbOfflineAndLearnsPairs()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dbPath = tmp.filePath(QStringLiteral("translations-db.json"));

    // 1) Learn an explicit embedded bilingual pair.
    QString en = QStringLiteral("Open-source note-taking app");
    QString es = QStringLiteral("Aplicación de notas de código abierto");
    TranslationEngine::populateBilingual(en, es, QStringLiteral("en"), false, dbPath);
    QCOMPARE(en, QStringLiteral("Open-source note-taking app"));
    QCOMPARE(es, QStringLiteral("Aplicación de notas de código abierto"));

    // 2) Translating only the Spanish text offline now recovers the English text from local DB!
    QString en2;
    QString es2 = QStringLiteral("Aplicación de notas de código abierto");
    TranslationEngine::populateBilingual(en2, es2, QStringLiteral("es"), false, dbPath);
    QCOMPARE(en2, QStringLiteral("Open-source note-taking app"));
    QCOMPARE(es2, QStringLiteral("Aplicación de notas de código abierto"));

    // 3) Translating only the English text offline recovers the Spanish text from local DB!
    QString en3 = QStringLiteral("Open-source note-taking app");
    QString es3;
    TranslationEngine::populateBilingual(en3, es3, QStringLiteral("en"), false, dbPath);
    QCOMPARE(en3, QStringLiteral("Open-source note-taking app"));
    QCOMPARE(es3, QStringLiteral("Aplicación de notas de código abierto"));
}

void TestTranslationEngine::clearsLocalDatabaseAndStats()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dbPath = tmp.filePath(QStringLiteral("translations-db.json"));

    QVERIFY(TranslationEngine::storeTranslation(
        QStringLiteral("Simple editor"),
        QStringLiteral("Editor sencillo"),
        QStringLiteral("en"),
        QStringLiteral("es"),
        QStringLiteral("google"),
        true,
        dbPath));
    QCOMPARE(TranslationEngine::databaseStats(dbPath).entryCount, 2);

    QVERIFY(TranslationEngine::clearDatabase(dbPath));
    QVERIFY(!QFileInfo::exists(dbPath));
    QCOMPARE(TranslationEngine::databaseStats(dbPath).entryCount, 0);
    QVERIFY(!TranslationEngine::lookupCached(
                 QStringLiteral("Simple editor"), QStringLiteral("en"), QStringLiteral("es"), dbPath)
                 .ok);
}

QTEST_MAIN(TestTranslationEngine)
#include "tst_translationengine.moc"
