/*
 * roost/plugin_qt.hpp: helpers between the JSON text of roost/plugin.hpp and
 * Qt's JSON classes, for a plugin that links QtCore. Optional: plugin.hpp
 * itself needs no Qt, and nothing here is part of the C ABI.
 *
 *     const QJsonValue plugins = roost::sdk::qt::ParseJson(reply.Result);
 *     host.Publish("hello.done", roost::sdk::qt::ToJson(QJsonObject{{"n",
 * 1}}));
 */
#ifndef ROOST_PLUGIN_QT_HPP
#define ROOST_PLUGIN_QT_HPP

#include <roost/plugin.hpp>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

#include <string>
#include <string_view>

namespace roost::sdk::qt {

// One JSON value of any kind (a scalar too) as a QJsonValue; empty text is
// null, text that is not exactly one JSON value is QJsonValue::Undefined.
inline QJsonValue ParseJson(std::string_view text) {
    if (text.empty()) {
        return QJsonValue::Null;
    }
    // QJsonDocument takes an object or an array only: wrap the value.
    QByteArray wrapped = "[";
    wrapped.append(text.data(), static_cast<qsizetype>(text.size()));
    wrapped.append(']');
    const QJsonDocument document = QJsonDocument::fromJson(wrapped);
    if (!document.isArray() || document.array().size() != 1) {
        return QJsonValue::Undefined;
    }
    return document.array().at(0);
}

// A QJsonValue as compact JSON text, for Call, Publish and the like; Undefined
// is "null".
inline std::string ToJson(const QJsonValue& value) {
    const QByteArray wrapped =
        QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    // "[<value>]" without the brackets.
    return std::string(wrapped.constData() + 1,
                       static_cast<std::size_t>(wrapped.size()) - 2);
}

}  // namespace roost::sdk::qt

#endif /* ROOST_PLUGIN_QT_HPP */
