#pragma once

#include "nexoid_ffi.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <memory>

namespace NexoidRust
{
using FfiStringPtr = std::unique_ptr<char, decltype(&nexoid_ffi_free_string)>;

inline QJsonDocument callJson(char *(*fn)(const char *), const QJsonObject &req)
{
    const QByteArray payload = QJsonDocument(req).toJson(QJsonDocument::Compact);
    const FfiStringPtr raw(fn(payload.constData()), &nexoid_ffi_free_string);
    if (!raw) {
        return {};
    }
    return QJsonDocument::fromJson(QByteArray(raw.get()));
}

inline QJsonArray callJsonArray(char *(*fn)(const char *), const QJsonObject &req)
{
    return callJson(fn, req).array();
}

inline QJsonObject callJsonObject(char *(*fn)(const char *), const QJsonObject &req)
{
    return callJson(fn, req).object();
}
} // namespace NexoidRust
