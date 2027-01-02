#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>
#include <QtGlobal>

struct TranslationEntry {
    QString key;
    QString sourceLang;
    QString targetLang;
    QString sourceText;
    QString translatedText;
    QString provider;
    QString createdAtIso;
    QString lastUsedAtIso;
    int hitCount = 1;
};

struct TranslationOutcome {
    bool ok = false;
    bool fromCache = false;
    QString text;
    QString sourceLang;
    QString targetLang;
    QString provider;
};

struct TranslationDbStats {
    int entryCount = 0;
    qint64 sizeBytes = 0;
    QString path;
};

class TranslationEngine
{
public:
    static QString defaultDatabasePath();
    static QString sanitizeSingleLine(const QString &raw);
    static QString normalizeLookupKey(const QString &sourceLang,
                                      const QString &targetLang,
                                      const QString &text);
    static QString decodeHtmlEntities(const QString &raw);

    static QString detectLanguage(const QString &text,
                                  const QString &fallbackLang = QStringLiteral("en"));

    static TranslationOutcome parseGoogleTranslateResponse(const QByteArray &json,
                                                           const QString &requestedSourceLang,
                                                           const QString &targetLang);
    static TranslationOutcome parseMyMemoryResponse(const QByteArray &json,
                                                    const QString &requestedSourceLang,
                                                    const QString &targetLang);

    static TranslationOutcome lookupCached(const QString &text,
                                           const QString &sourceLang,
                                           const QString &targetLang,
                                           const QString &dbPath = QString());

    static bool storeTranslation(const QString &sourceText,
                                 const QString &translatedText,
                                 const QString &sourceLang,
                                 const QString &targetLang,
                                 const QString &provider = QStringLiteral("online"),
                                 bool storeReverse = true,
                                 const QString &dbPath = QString());

    static TranslationOutcome translate(const QString &text,
                                        const QString &sourceLang,
                                        const QString &targetLang,
                                        bool allowNetwork = true,
                                        int timeoutMs = 5000,
                                        const QString &dbPath = QString());

    static void populateBilingual(QString &textEn,
                                  QString &textEs,
                                  const QString &authorLang = QString(),
                                  bool allowNetwork = true,
                                  const QString &dbPath = QString());

    static TranslationDbStats databaseStats(const QString &dbPath = QString());
    static bool clearDatabase(const QString &dbPath = QString());
    static void clearMemoryCache();
};
