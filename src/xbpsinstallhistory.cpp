#include "xbpsinstallhistory.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

QString XbpsInstallHistory::defaultStoragePath()
{
    const QString dataBase = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (dataBase.isEmpty()) {
        return {};
    }
    return dataBase + QStringLiteral("/nexoid/xbps-installed.json");
}

QHash<QString, NexoidInstalledRecord> XbpsInstallHistory::load(const QString &filePath)
{
    QHash<QString, NexoidInstalledRecord> out;
    if (filePath.isEmpty()) {
        return out;
    }
    QFile file(filePath);
    if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
        return out;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return out;
    }
    const QJsonObject root = doc.object();
    const QJsonObject pkgs = root.value(QStringLiteral("packages")).toObject();
    for (auto it = pkgs.constBegin(); it != pkgs.constEnd(); ++it) {
        const QString name = it.key().trimmed();
        if (name.isEmpty()) {
            continue;
        }
        NexoidInstalledRecord rec;
        rec.packageName = name;
        if (it.value().isObject()) {
            rec.installedAtIso = it.value().toObject().value(QStringLiteral("installedAt")).toString().trimmed();
        } else if (it.value().isString()) {
            rec.installedAtIso = it.value().toString().trimmed();
        }
        out.insert(name, rec);
    }
    return out;
}

bool XbpsInstallHistory::save(const QHash<QString, NexoidInstalledRecord> &records,
                              const QString &filePath)
{
    if (filePath.isEmpty()) {
        return false;
    }
    const QFileInfo fi(filePath);
    if (!QDir().mkpath(fi.absolutePath())) {
        return false;
    }

    QJsonObject pkgs;
    for (auto it = records.constBegin(); it != records.constEnd(); ++it) {
        const QString name = it.key().trimmed();
        if (name.isEmpty()) {
            continue;
        }
        QJsonObject entry;
        entry.insert(QStringLiteral("installedAt"), it.value().installedAtIso);
        pkgs.insert(name, entry);
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("packages"), pkgs);

    QSaveFile out(filePath);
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

bool XbpsInstallHistory::recordInstalled(QHash<QString, NexoidInstalledRecord> &records,
                                         const QStringList &packageNames,
                                         const QString &filePath,
                                         const QDateTime &timestamp)
{
    const QString iso = timestamp.isValid()
        ? timestamp.toString(Qt::ISODate)
        : QDateTime::currentDateTime().toString(Qt::ISODate);
    bool changed = false;
    for (const QString &rawName : packageNames) {
        const QString name = rawName.trimmed();
        if (name.isEmpty()) {
            continue;
        }
        NexoidInstalledRecord rec;
        rec.packageName = name;
        rec.installedAtIso = iso;
        records.insert(name, rec);
        changed = true;
    }
    if (!changed) {
        return true;
    }
    return save(records, filePath);
}

bool XbpsInstallHistory::removePackages(QHash<QString, NexoidInstalledRecord> &records,
                                        const QStringList &packageNames,
                                        const QString &filePath)
{
    bool changed = false;
    for (const QString &rawName : packageNames) {
        const QString name = rawName.trimmed();
        if (!name.isEmpty() && records.remove(name) > 0) {
            changed = true;
        }
    }
    if (!changed) {
        return true;
    }
    return save(records, filePath);
}

bool XbpsInstallHistory::pruneMissing(QHash<QString, NexoidInstalledRecord> &records,
                                      const QSet<QString> &currentlyInstalled,
                                      const QString &filePath)
{
    bool changed = false;
    for (auto it = records.begin(); it != records.end();) {
        if (!currentlyInstalled.contains(it.key())) {
            it = records.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (!changed) {
        return false;
    }
    save(records, filePath);
    return true;
}

QString XbpsInstallHistory::formatDisplayDate(const QString &isoTimestamp)
{
    if (isoTimestamp.trimmed().isEmpty()) {
        return {};
    }
    const QDateTime dt = QDateTime::fromString(isoTimestamp, Qt::ISODate);
    if (!dt.isValid()) {
        return isoTimestamp;
    }
    return QLocale().toString(dt.toLocalTime(), QLocale::ShortFormat);
}
