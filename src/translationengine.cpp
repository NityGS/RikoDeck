#include "translationengine.h"

#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <mutex>
#include <utility>

namespace
{
constexpr int kSchemaVersion = 1;
constexpr int kMaxEntries = 2000;

struct CachedDbState {
    QString loadedPath;
    bool loaded = false;
    QHash<QString, TranslationEntry> entries;
};

std::mutex g_dbMutex;
CachedDbState g_dbState;

QString resolvedDbPath(const QString &overridePath)
{
    return overridePath.trimmed().isEmpty()
        ? TranslationEngine::defaultDatabasePath()
        : QDir::cleanPath(overridePath.trimmed());
}

QString nowIsoUtc()
{
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

bool isValidLang(const QString &lang)
{
    return lang == QLatin1String("es") || lang == QLatin1String("en");
}

QHash<QString, TranslationEntry> loadEntriesFromDisk(const QString &path)
{
    QHash<QString, TranslationEntry> map;
    QFile file(path);
    if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
        return map;
    }

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return map;
    }

    const QJsonArray arr = doc.object().value(QStringLiteral("entries")).toArray();
    map.reserve(arr.size());
    for (const QJsonValue &val : arr) {
        if (!val.isObject()) {
            continue;
        }
        const QJsonObject obj = val.toObject();
        TranslationEntry e;
        e.sourceLang = obj.value(QStringLiteral("sourceLang")).toString().trimmed().toLower();
        e.targetLang = obj.value(QStringLiteral("targetLang")).toString().trimmed().toLower();
        e.sourceText = TranslationEngine::sanitizeSingleLine(obj.value(QStringLiteral("source")).toString());
        e.translatedText = TranslationEngine::sanitizeSingleLine(obj.value(QStringLiteral("translated")).toString());
        e.provider = obj.value(QStringLiteral("provider")).toString().trimmed();
        e.createdAtIso = obj.value(QStringLiteral("createdAt")).toString();
        e.lastUsedAtIso = obj.value(QStringLiteral("lastUsedAt")).toString();
        e.hitCount = qMax(1, obj.value(QStringLiteral("hitCount")).toInt(1));

        if (!isValidLang(e.sourceLang) || !isValidLang(e.targetLang) || e.sourceLang == e.targetLang
            || e.sourceText.isEmpty() || e.translatedText.isEmpty()) {
            continue;
        }
        e.key = TranslationEngine::normalizeLookupKey(e.sourceLang, e.targetLang, e.sourceText);
        if (!e.key.isEmpty()) {
            map.insert(e.key, std::move(e));
        }
    }
    return map;
}

bool saveEntriesToDisk(const QString &path, const QHash<QString, TranslationEntry> &entries)
{
    const QFileInfo fi(path);
    if (!QDir().mkpath(fi.absolutePath())) {
        return false;
    }

    QVector<TranslationEntry> list;
    list.reserve(entries.size());
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
        list.append(it.value());
    }
    std::sort(list.begin(), list.end(), [](const TranslationEntry &a, const TranslationEntry &b) {
        if (a.lastUsedAtIso != b.lastUsedAtIso) {
            return a.lastUsedAtIso > b.lastUsedAtIso;
        }
        return a.key < b.key;
    });
    if (list.size() > kMaxEntries) {
        list.resize(kMaxEntries);
    }

    QJsonArray arr;
    for (const TranslationEntry &e : list) {
        QJsonObject obj;
        obj.insert(QStringLiteral("key"), e.key);
        obj.insert(QStringLiteral("sourceLang"), e.sourceLang);
        obj.insert(QStringLiteral("targetLang"), e.targetLang);
        obj.insert(QStringLiteral("source"), e.sourceText);
        obj.insert(QStringLiteral("translated"), e.translatedText);
        obj.insert(QStringLiteral("provider"), e.provider);
        obj.insert(QStringLiteral("createdAt"), e.createdAtIso);
        obj.insert(QStringLiteral("lastUsedAt"), e.lastUsedAtIso);
        obj.insert(QStringLiteral("hitCount"), e.hitCount);
        arr.append(obj);
    }

    QJsonObject root;
    root.insert(QStringLiteral("schemaVersion"), kSchemaVersion);
    root.insert(QStringLiteral("updatedAt"), nowIsoUtc());
    root.insert(QStringLiteral("entries"), arr);

    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        return false;
    }
    const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (out.write(payload) != payload.size()) {
        out.cancelWriting();
        return false;
    }
    return out.commit();
}

void ensureLoadedLocked(const QString &path)
{
    if (g_dbState.loaded && g_dbState.loadedPath == path) {
        return;
    }
    g_dbState.entries = loadEntriesFromDisk(path);
    g_dbState.loadedPath = path;
    g_dbState.loaded = true;
}

QByteArray fetchHttpGet(const QUrl &url, int timeoutMs, bool *okOut)
{
    if (okOut) {
        *okOut = false;
    }
    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "Nexoid/" NEXOID_VERSION);
    req.setRawHeader("Accept", "application/json");
    req.setTransferTimeout(timeoutMs);

    QNetworkReply *reply = nam.get(req);
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() {
        reply->abort();
        loop.quit();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);

    if (!reply->isFinished()) {
        timer.start(timeoutMs);
        loop.exec();
        timer.stop();
    }

    QByteArray body;
    if (reply->error() == QNetworkReply::NoError) {
        body = reply->readAll();
        if (okOut) {
            *okOut = !body.isEmpty();
        }
    }
    reply->deleteLater();
    return body;
}
} // namespace

QString TranslationEngine::defaultDatabasePath()
{
    QString dataBase = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (dataBase.isEmpty()) {
        dataBase = QDir::homePath() + QStringLiteral("/.local/share");
    }
    return QDir::cleanPath(dataBase + QStringLiteral("/nexoid/translations-db.json"));
}

QString TranslationEngine::sanitizeSingleLine(const QString &raw)
{
    QString s = raw;
    s.replace(QLatin1Char('\r'), QLatin1Char(' '));
    s.replace(QLatin1Char('\n'), QLatin1Char(' '));
    s.replace(QLatin1Char('\t'), QLatin1Char(' '));
    return s.simplified();
}

QString TranslationEngine::normalizeLookupKey(const QString &sourceLang,
                                              const QString &targetLang,
                                              const QString &text)
{
    const QString src = sourceLang.trimmed().toLower();
    const QString tgt = targetLang.trimmed().toLower();
    const QString cleaned = sanitizeSingleLine(text).toLower();
    if (!isValidLang(src) || !isValidLang(tgt) || src == tgt || cleaned.isEmpty()) {
        return {};
    }
    return src + QLatin1Char('|') + tgt + QLatin1Char('|') + cleaned;
}

QString TranslationEngine::decodeHtmlEntities(const QString &raw)
{
    QString text = raw;
    text.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    text.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
    text.replace(QStringLiteral("&#39;"), QStringLiteral("'"));
    text.replace(QStringLiteral("&#x27;"), QStringLiteral("'"));
    text.replace(QStringLiteral("&apos;"), QStringLiteral("'"));
    text.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
    text.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
    text.replace(QStringLiteral("&nbsp;"), QStringLiteral(" "));

    if (text.contains(QStringLiteral("&#"))) {
        static const QRegularExpression numEntityRe(QStringLiteral("&#(x?[0-9A-Fa-f]+);"));
        QRegularExpressionMatchIterator it = numEntityRe.globalMatch(text);
        struct Repl {
            qsizetype start;
            qsizetype len;
            QString val;
        };
        QVector<Repl> repls;
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            const QString tok = m.captured(1);
            bool ok = false;
            const uint cp = tok.startsWith(QLatin1Char('x'), Qt::CaseInsensitive)
                ? tok.mid(1).toUInt(&ok, 16)
                : tok.toUInt(&ok, 10);
            if (ok && cp >= 0x20 && cp <= 0x10FFFF) {
                repls.append({m.capturedStart(0), m.capturedLength(0), QString::fromUcs4(reinterpret_cast<const char32_t *>(&cp), 1)});
            }
        }
        for (int i = repls.size() - 1; i >= 0; --i) {
            text.replace(repls[i].start, repls[i].len, repls[i].val);
        }
    }

    return sanitizeSingleLine(text);
}

QString TranslationEngine::detectLanguage(const QString &text, const QString &fallbackLang)
{
    const QString cleaned = sanitizeSingleLine(text);
    if (cleaned.isEmpty()) {
        return (fallbackLang == QLatin1String("es")) ? QStringLiteral("es") : QStringLiteral("en");
    }

    int esScore = 0;
    int enScore = 0;

    // Strong Spanish character markers (accents, ñ, inverted punctuation).
    static const QString esChars = QStringLiteral("áéíóúñüÁÉÍÓÚÑÜ¿¡");
    for (const QChar c : cleaned) {
        if (esChars.contains(c)) {
            esScore += 3;
        }
    }

    static const QSet<QString> esWords = {
        QStringLiteral("de"), QStringLiteral("del"), QStringLiteral("la"), QStringLiteral("las"),
        QStringLiteral("el"), QStringLiteral("los"), QStringLiteral("un"), QStringLiteral("una"),
        QStringLiteral("unos"), QStringLiteral("unas"), QStringLiteral("y"), QStringLiteral("o"),
        QStringLiteral("en"), QStringLiteral("para"), QStringLiteral("por"), QStringLiteral("con"),
        QStringLiteral("sin"), QStringLiteral("sobre"), QStringLiteral("entre"), QStringLiteral("desde"),
        QStringLiteral("hasta"), QStringLiteral("hacia"), QStringLiteral("según"), QStringLiteral("segun"),
        QStringLiteral("su"), QStringLiteral("sus"), QStringLiteral("tu"), QStringLiteral("tus"),
        QStringLiteral("mi"), QStringLiteral("mis"), QStringLiteral("nuestro"), QStringLiteral("nuestra"),
        QStringLiteral("más"), QStringLiteral("mas"), QStringLiteral("menos"), QStringLiteral("muy"),
        QStringLiteral("como"), QStringLiteral("que"), QStringLiteral("es"), QStringLiteral("son"),
        QStringLiteral("esta"), QStringLiteral("este"), QStringLiteral("estos"), QStringLiteral("estas"),
        QStringLiteral("todo"), QStringLiteral("todos"), QStringLiteral("todas"), QStringLiteral("cada"),
        QStringLiteral("permite"), QStringLiteral("ayuda"), QStringLiteral("ofrece"), QStringLiteral("incluye"),
        QStringLiteral("cliente"), QStringLiteral("nativo"), QStringLiteral("nativa"),
        QStringLiteral("ligero"), QStringLiteral("ligera"), QStringLiteral("rápido"), QStringLiteral("rapido"),
        QStringLiteral("rápida"), QStringLiteral("rapida"), QStringLiteral("aplicación"), QStringLiteral("aplicacion"),
        QStringLiteral("aplicaciones"), QStringLiteral("programa"), QStringLiteral("utilidad"),
        QStringLiteral("gestor"), QStringLiteral("administrador"), QStringLiteral("navegador"),
        QStringLiteral("reproductor"), QStringLiteral("grabador"), QStringLiteral("descargador"),
        QStringLiteral("lanzador"), QStringLiteral("herramienta"), QStringLiteral("herramientas"),
        QStringLiteral("visor"), QStringLiteral("editor"), QStringLiteral("entorno"),
        QStringLiteral("sistema"), QStringLiteral("escritorio"), QStringLiteral("equipo"),
        QStringLiteral("archivo"), QStringLiteral("archivos"), QStringLiteral("carpeta"), QStringLiteral("carpetas"),
        QStringLiteral("documento"), QStringLiteral("documentos"), QStringLiteral("ventana"), QStringLiteral("pantalla"),
        QStringLiteral("configuración"), QStringLiteral("configuracion"), QStringLiteral("ajustes"),
        QStringLiteral("preferencias"), QStringLiteral("datos"), QStringLiteral("copia"), QStringLiteral("respaldo"),
        QStringLiteral("código"), QStringLiteral("codigo"), QStringLiteral("fuente"), QStringLiteral("texto"),
        QStringLiteral("imagen"), QStringLiteral("imágenes"), QStringLiteral("imagenes"), QStringLiteral("fotos"),
        QStringLiteral("vídeo"), QStringLiteral("videos"), QStringLiteral("música"), QStringLiteral("musica"),
        QStringLiteral("sonido"), QStringLiteral("juegos"), QStringLiteral("notas"), QStringLiteral("tareas"),
        QStringLiteral("mensajería"), QStringLiteral("mensajeria"), QStringLiteral("correo"), QStringLiteral("red"),
        QStringLiteral("contraseña"), QStringLiteral("contraseñas"), QStringLiteral("privacidad"),
        QStringLiteral("seguro"), QStringLiteral("segura"), QStringLiteral("privado"), QStringLiteral("privada"),
        QStringLiteral("gratuito"), QStringLiteral("gratuita"), QStringLiteral("libre"), QStringLiteral("abierto"),
        QStringLiteral("sencillo"), QStringLiteral("sencilla"), QStringLiteral("potente"), QStringLiteral("moderno"),
        QStringLiteral("moderna"), QStringLiteral("completo"), QStringLiteral("completa"),
        QStringLiteral("fácil"), QStringLiteral("facil"), QStringLiteral("multiplataforma"), QStringLiteral("diseñado"),
        QStringLiteral("usar"), QStringLiteral("ver"), QStringLiteral("crear"), QStringLiteral("editar"),
        QStringLiteral("administrar"), QStringLiteral("gestionar"), QStringLiteral("organizar"),
        QStringLiteral("descargar"), QStringLiteral("limpiar"), QStringLiteral("instalar"),
        QStringLiteral("actualizar"), QStringLiteral("buscar"), QStringLiteral("compartir"),
        QStringLiteral("sincronizar"), QStringLiteral("ejecutar"), QStringLiteral("personalizar"),
        QStringLiteral("paquetes"), QStringLiteral("servicios"), QStringLiteral("registros"), QStringLiteral("búsqueda"),
    };

    static const QSet<QString> enWords = {
        QStringLiteral("the"), QStringLiteral("a"), QStringLiteral("an"), QStringLiteral("and"),
        QStringLiteral("or"), QStringLiteral("of"), QStringLiteral("for"), QStringLiteral("with"),
        QStringLiteral("without"), QStringLiteral("to"), QStringLiteral("in"), QStringLiteral("on"),
        QStringLiteral("from"), QStringLiteral("by"), QStringLiteral("at"), QStringLiteral("as"),
        QStringLiteral("your"), QStringLiteral("our"), QStringLiteral("its"), QStringLiteral("their"),
        QStringLiteral("this"), QStringLiteral("that"), QStringLiteral("these"), QStringLiteral("those"),
        QStringLiteral("which"), QStringLiteral("all"), QStringLiteral("every"), QStringLiteral("into"),
        QStringLiteral("is"), QStringLiteral("are"), QStringLiteral("be"), QStringLiteral("can"),
        QStringLiteral("fast"), QStringLiteral("lightweight"), QStringLiteral("native"),
        QStringLiteral("client"), QStringLiteral("app"), QStringLiteral("apps"), QStringLiteral("application"),
        QStringLiteral("applications"), QStringLiteral("program"), QStringLiteral("utility"), QStringLiteral("toolkit"),
        QStringLiteral("manager"), QStringLiteral("browser"), QStringLiteral("player"), QStringLiteral("recorder"),
        QStringLiteral("downloader"), QStringLiteral("launcher"), QStringLiteral("messenger"),
        QStringLiteral("tool"), QStringLiteral("tools"), QStringLiteral("viewer"), QStringLiteral("editor"),
        QStringLiteral("system"), QStringLiteral("desktop"), QStringLiteral("workspace"), QStringLiteral("dashboard"),
        QStringLiteral("file"), QStringLiteral("files"), QStringLiteral("folder"), QStringLiteral("folders"),
        QStringLiteral("document"), QStringLiteral("documents"), QStringLiteral("window"), QStringLiteral("screen"),
        QStringLiteral("config"), QStringLiteral("settings"), QStringLiteral("preferences"), QStringLiteral("data"),
        QStringLiteral("backup"), QStringLiteral("backups"), QStringLiteral("code"), QStringLiteral("text"),
        QStringLiteral("image"), QStringLiteral("images"), QStringLiteral("photos"), QStringLiteral("video"),
        QStringLiteral("music"), QStringLiteral("sound"), QStringLiteral("games"), QStringLiteral("notes"),
        QStringLiteral("tasks"), QStringLiteral("messaging"), QStringLiteral("mail"), QStringLiteral("email"),
        QStringLiteral("password"), QStringLiteral("passwords"), QStringLiteral("privacy"), QStringLiteral("network"),
        QStringLiteral("secure"), QStringLiteral("private"), QStringLiteral("free"), QStringLiteral("open"),
        QStringLiteral("source"), QStringLiteral("simple"), QStringLiteral("powerful"), QStringLiteral("modern"),
        QStringLiteral("easy"), QStringLiteral("clean"), QStringLiteral("complete"), QStringLiteral("smart"),
        QStringLiteral("use"), QStringLiteral("view"), QStringLiteral("create"), QStringLiteral("edit"),
        QStringLiteral("manage"), QStringLiteral("organize"), QStringLiteral("download"), QStringLiteral("install"),
        QStringLiteral("update"), QStringLiteral("search"), QStringLiteral("browse"), QStringLiteral("share"),
        QStringLiteral("sync"), QStringLiteral("stream"), QStringLiteral("record"), QStringLiteral("capture"),
        QStringLiteral("customize"), QStringLiteral("launch"), QStringLiteral("built"), QStringLiteral("based"),
        QStringLiteral("cross"), QStringLiteral("platform"), QStringLiteral("powered"), QStringLiteral("designed"),
        QStringLiteral("written"), QStringLiteral("supports"), QStringLiteral("allows"), QStringLiteral("enables"),
        QStringLiteral("helps"), QStringLiteral("packages"), QStringLiteral("services"), QStringLiteral("logs"),
    };

    static const QRegularExpression wordRe(QStringLiteral("[\\p{L}]+"));
    QRegularExpressionMatchIterator it = wordRe.globalMatch(cleaned);
    while (it.hasNext()) {
        const QString w = it.next().captured(0).toLower();
        if (esWords.contains(w)) {
            esScore += 2;
        }
        if (enWords.contains(w)) {
            enScore += 2;
        }

        // Morphological suffix hints for words outside the fixed vocabulary.
        if (w.size() >= 6) {
            if (w.endsWith(QLatin1String("ción")) || w.endsWith(QLatin1String("sión"))
                || w.endsWith(QLatin1String("miento")) || w.endsWith(QLatin1String("mente"))
                || w.endsWith(QLatin1String("idad"))) {
                esScore += 2;
            } else if (w.endsWith(QLatin1String("tion")) || w.endsWith(QLatin1String("sion"))
                       || w.endsWith(QLatin1String("ness")) || w.endsWith(QLatin1String("less"))
                       || w.endsWith(QLatin1String("ship")) || w.endsWith(QLatin1String("ing"))) {
                enScore += 1;
            }
        }
    }

    if (esScore > enScore) {
        return QStringLiteral("es");
    }
    if (enScore > esScore) {
        return QStringLiteral("en");
    }
    return (fallbackLang == QLatin1String("es")) ? QStringLiteral("es") : QStringLiteral("en");
}

TranslationOutcome TranslationEngine::parseGoogleTranslateResponse(const QByteArray &json,
                                                                   const QString &requestedSourceLang,
                                                                   const QString &targetLang)
{
    TranslationOutcome out;
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isArray()) {
        return out;
    }

    const QJsonArray root = doc.array();
    if (root.isEmpty() || !root.at(0).isArray()) {
        return out;
    }

    QString combined;
    const QJsonArray segments = root.at(0).toArray();
    for (const QJsonValue &segVal : segments) {
        if (!segVal.isArray()) {
            continue;
        }
        const QJsonArray seg = segVal.toArray();
        if (!seg.isEmpty() && seg.at(0).isString()) {
            combined += seg.at(0).toString();
        }
    }

    const QString decoded = decodeHtmlEntities(combined);
    if (decoded.isEmpty()) {
        return out;
    }

    QString detectedSrc = requestedSourceLang;
    if (root.size() >= 3 && root.at(2).isString()) {
        const QString d = root.at(2).toString().trimmed().toLower().section(QLatin1Char('-'), 0, 0);
        if (isValidLang(d)) {
            detectedSrc = d;
        }
    }

    out.ok = true;
    out.text = decoded;
    out.sourceLang = detectedSrc;
    out.targetLang = targetLang;
    out.provider = QStringLiteral("google");
    return out;
}

TranslationOutcome TranslationEngine::parseMyMemoryResponse(const QByteArray &json,
                                                            const QString &requestedSourceLang,
                                                            const QString &targetLang)
{
    TranslationOutcome out;
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isObject()) {
        return out;
    }

    const QJsonObject root = doc.object();
    const int status = root.value(QStringLiteral("responseStatus")).toInt(0);
    if (status != 200 || root.value(QStringLiteral("quotaFinished")).toBool(false)) {
        return out;
    }

    const QJsonObject dataObj = root.value(QStringLiteral("responseData")).toObject();
    const QString rawText = sanitizeSingleLine(dataObj.value(QStringLiteral("translatedText")).toString());
    if (rawText.isEmpty()
        || rawText.startsWith(QStringLiteral("MYMEMORY WARNING"), Qt::CaseInsensitive)
        || rawText.startsWith(QStringLiteral("INVALID LANGUAGE"), Qt::CaseInsensitive)
        || rawText.startsWith(QStringLiteral("QUERY LENGTH LIMIT"), Qt::CaseInsensitive)) {
        return out;
    }

    const QString decoded = decodeHtmlEntities(rawText);
    if (decoded.isEmpty()) {
        return out;
    }

    QString detectedSrc = requestedSourceLang;
    const QString d = dataObj.value(QStringLiteral("detectedLanguage")).toString().trimmed().toLower();
    if (!d.isEmpty()) {
        const QString shortLang = d.section(QLatin1Char('-'), 0, 0);
        if (isValidLang(shortLang)) {
            detectedSrc = shortLang;
        }
    }

    out.ok = true;
    out.text = decoded;
    out.sourceLang = detectedSrc;
    out.targetLang = targetLang;
    out.provider = QStringLiteral("mymemory");
    return out;
}

TranslationOutcome TranslationEngine::lookupCached(const QString &text,
                                                   const QString &sourceLang,
                                                   const QString &targetLang,
                                                   const QString &dbPath)
{
    TranslationOutcome out;
    const QString key = normalizeLookupKey(sourceLang, targetLang, text);
    if (key.isEmpty()) {
        return out;
    }

    const QString path = resolvedDbPath(dbPath);
    std::lock_guard<std::mutex> lock(g_dbMutex);
    ensureLoadedLocked(path);

    auto it = g_dbState.entries.find(key);
    if (it == g_dbState.entries.end()) {
        return out;
    }

    it->hitCount += 1;
    it->lastUsedAtIso = nowIsoUtc();

    out.ok = true;
    out.fromCache = true;
    out.text = it->translatedText;
    out.sourceLang = it->sourceLang;
    out.targetLang = it->targetLang;
    out.provider = it->provider;
    return out;
}

bool TranslationEngine::storeTranslation(const QString &sourceText,
                                         const QString &translatedText,
                                         const QString &sourceLang,
                                         const QString &targetLang,
                                         const QString &provider,
                                         bool storeReverse,
                                         const QString &dbPath)
{
    const QString srcClean = sanitizeSingleLine(sourceText);
    const QString tgtClean = sanitizeSingleLine(translatedText);
    const QString srcLang = sourceLang.trimmed().toLower();
    const QString tgtLang = targetLang.trimmed().toLower();
    const QString fwdKey = normalizeLookupKey(srcLang, tgtLang, srcClean);
    if (fwdKey.isEmpty() || tgtClean.isEmpty()) {
        return false;
    }

    const QString path = resolvedDbPath(dbPath);
    const QString nowIso = nowIsoUtc();

    std::lock_guard<std::mutex> lock(g_dbMutex);
    ensureLoadedLocked(path);

    auto upsert = [&](const QString &k,
                      const QString &sLang,
                      const QString &tLang,
                      const QString &sTxt,
                      const QString &tTxt,
                      bool overwriteExisting) -> bool {
        auto it = g_dbState.entries.find(k);
        if (it != g_dbState.entries.end()) {
            if (!overwriteExisting) {
                return false;
            }
            if (it->translatedText == tTxt && it->sourceText == sTxt) {
                it->lastUsedAtIso = nowIso;
                return false;
            }
            it->sourceText = sTxt;
            it->translatedText = tTxt;
            it->provider = provider;
            it->lastUsedAtIso = nowIso;
            it->hitCount += 1;
            return true;
        }
        TranslationEntry e;
        e.key = k;
        e.sourceLang = sLang;
        e.targetLang = tLang;
        e.sourceText = sTxt;
        e.translatedText = tTxt;
        e.provider = provider;
        e.createdAtIso = nowIso;
        e.lastUsedAtIso = nowIso;
        e.hitCount = 1;
        g_dbState.entries.insert(k, std::move(e));
        return true;
    };

    bool changed = upsert(fwdKey, srcLang, tgtLang, srcClean, tgtClean, true);

    if (storeReverse && srcClean.compare(tgtClean, Qt::CaseInsensitive) != 0) {
        const QString revKey = normalizeLookupKey(tgtLang, srcLang, tgtClean);
        if (!revKey.isEmpty()) {
            if (upsert(revKey, tgtLang, srcLang, tgtClean, srcClean, false)) {
                changed = true;
            }
        }
    }

    if (!changed && QFileInfo::exists(path)) {
        return true;
    }
    return saveEntriesToDisk(path, g_dbState.entries);
}

TranslationOutcome TranslationEngine::translate(const QString &text,
                                                const QString &sourceLang,
                                                const QString &targetLang,
                                                bool allowNetwork,
                                                int timeoutMs,
                                                const QString &dbPath)
{
    TranslationOutcome res;
    const QString cleaned = sanitizeSingleLine(text);
    const QString tgt = targetLang.trimmed().toLower();
    if (cleaned.isEmpty() || !isValidLang(tgt)) {
        return res;
    }

    QString src = sourceLang.trimmed().toLower();
    if (src.isEmpty() || src == QLatin1String("auto")) {
        const QString fallback = (tgt == QLatin1String("es")) ? QStringLiteral("en") : QStringLiteral("es");
        src = detectLanguage(cleaned, fallback);
    }
    if (!isValidLang(src) || src == tgt) {
        return res;
    }

    // 1. Always consult the local persistent database first (works 100% offline).
    const TranslationOutcome cached = lookupCached(cleaned, src, tgt, dbPath);
    if (cached.ok) {
        return cached;
    }

    if (!allowNetwork) {
        return res;
    }

    // 2. Primary online provider: Google GTX public endpoint (fast & accurate for EN <-> ES software descriptions).
    TranslationOutcome best;
    {
        QUrl url(QStringLiteral("https://translate.googleapis.com/translate_a/single"));
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("client"), QStringLiteral("gtx"));
        query.addQueryItem(QStringLiteral("sl"), src);
        query.addQueryItem(QStringLiteral("tl"), tgt);
        query.addQueryItem(QStringLiteral("dt"), QStringLiteral("t"));
        query.addQueryItem(QStringLiteral("q"), cleaned);
        url.setQuery(query);

        bool httpOk = false;
        const QByteArray payload = fetchHttpGet(url, timeoutMs, &httpOk);
        if (httpOk) {
            const TranslationOutcome parsed = parseGoogleTranslateResponse(payload, src, tgt);
            if (parsed.ok) {
                best = parsed;
            }
        }
    }

    // 3. Fallback provider: MyMemory REST API (if Google failed or echoed input verbatim).
    if (!best.ok || best.text.compare(cleaned, Qt::CaseInsensitive) == 0) {
        QUrl url(QStringLiteral("https://api.mymemory.translated.net/get"));
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("q"), cleaned);
        query.addQueryItem(QStringLiteral("langpair"), src + QLatin1Char('|') + tgt);
        url.setQuery(query);

        bool httpOk = false;
        const QByteArray payload = fetchHttpGet(url, timeoutMs, &httpOk);
        if (httpOk) {
            const TranslationOutcome parsed = parseMyMemoryResponse(payload, src, tgt);
            if (parsed.ok && (!best.ok || parsed.text.compare(cleaned, Qt::CaseInsensitive) != 0)) {
                best = parsed;
            }
        }
    }

    if (best.ok && !best.text.isEmpty()) {
        storeTranslation(cleaned, best.text, src, tgt, best.provider, true, dbPath);
        return best;
    }

    return res;
}

void TranslationEngine::populateBilingual(QString &textEn,
                                          QString &textEs,
                                          const QString &authorLang,
                                          bool allowNetwork,
                                          const QString &dbPath)
{
    textEn = sanitizeSingleLine(textEn);
    textEs = sanitizeSingleLine(textEs);
    if (textEn.isEmpty() && textEs.isEmpty()) {
        return;
    }

    // If both EN and ES were explicitly provided and already differ, learn the verified
    // pair in the local database (if not yet cached) and keep both untouched.
    if (!textEn.isEmpty() && !textEs.isEmpty()
        && textEn.compare(textEs, Qt::CaseInsensitive) != 0) {
        if (!lookupCached(textEn, QStringLiteral("en"), QStringLiteral("es"), dbPath).ok) {
            storeTranslation(textEn,
                             textEs,
                             QStringLiteral("en"),
                             QStringLiteral("es"),
                             QStringLiteral("embedded"),
                             true,
                             dbPath);
        }
        return;
    }

    const QString sourceText = !textEn.isEmpty() ? textEn : textEs;
    const QString fallbackLang = (authorLang == QLatin1String("es")) ? QStringLiteral("es") : QStringLiteral("en");
    const QString detectedLang = detectLanguage(sourceText, fallbackLang);

    if (detectedLang == QLatin1String("es")) {
        textEs = sourceText;
        const TranslationOutcome toEn = translate(
            sourceText, QStringLiteral("es"), QStringLiteral("en"), allowNetwork, 5000, dbPath);
        textEn = (toEn.ok && !toEn.text.isEmpty()) ? toEn.text : sourceText;
    } else {
        textEn = sourceText;
        const TranslationOutcome toEs = translate(
            sourceText, QStringLiteral("en"), QStringLiteral("es"), allowNetwork, 5000, dbPath);
        textEs = (toEs.ok && !toEs.text.isEmpty()) ? toEs.text : sourceText;
    }

    if (textEn.isEmpty()) {
        textEn = sourceText;
    }
    if (textEs.isEmpty()) {
        textEs = sourceText;
    }
}

TranslationDbStats TranslationEngine::databaseStats(const QString &dbPath)
{
    TranslationDbStats stats;
    stats.path = resolvedDbPath(dbPath);

    std::lock_guard<std::mutex> lock(g_dbMutex);
    const QFileInfo fi(stats.path);
    if (fi.exists()) {
        ensureLoadedLocked(stats.path);
        stats.entryCount = g_dbState.entries.size();
        stats.sizeBytes = fi.size();
    } else if (g_dbState.loaded && g_dbState.loadedPath == stats.path) {
        stats.entryCount = g_dbState.entries.size();
        stats.sizeBytes = 0;
    }
    return stats;
}

bool TranslationEngine::clearDatabase(const QString &dbPath)
{
    const QString path = resolvedDbPath(dbPath);
    std::lock_guard<std::mutex> lock(g_dbMutex);
    if (g_dbState.loadedPath == path) {
        g_dbState.entries.clear();
        g_dbState.loaded = false;
        g_dbState.loadedPath.clear();
    }
    if (!QFileInfo::exists(path)) {
        return true;
    }
    return QFile::remove(path);
}

void TranslationEngine::clearMemoryCache()
{
    std::lock_guard<std::mutex> lock(g_dbMutex);
    g_dbState.entries.clear();
    g_dbState.loaded = false;
    g_dbState.loadedPath.clear();
}
