// roost/plugin_qt.hpp: JSON text of the wrapper to Qt's classes and back.

#define ROOST_SDK_UNSTABLE_API
#include <QJsonObject>
#include <QTest>

#include <roost/plugin_qt.hpp>

using roost::sdk::qt::ParseJson;
using roost::sdk::qt::ToJson;

class PluginQtTest : public QObject {
    Q_OBJECT

private slots:
    void ScalarsObjectsAndArraysRoundTrip_data() {
        QTest::addColumn<QByteArray>("text");
        for (const char* text : {"null", "true", "42", "1.5", "\"a\\\"b\"",
                                 "{\"a\":[1,2],\"b\":{}}", "[]"}) {
            QTest::newRow(text) << QByteArray(text);
        }
    }

    void ScalarsObjectsAndArraysRoundTrip() {
        QFETCH(QByteArray, text);
        const QJsonValue value = ParseJson(text.toStdString());
        QVERIFY(!value.isUndefined());
        QCOMPARE(ToJson(value), text.toStdString());
    }

    void EmptyIsNullAndNotOneValueIsUndefined() {
        QVERIFY(ParseJson("").isNull());
        QVERIFY(ParseJson("{bad").isUndefined());
        QVERIFY(ParseJson("1,2").isUndefined());
        QCOMPARE(ToJson(QJsonValue::Undefined), std::string("null"));
        QCOMPARE(ToJson(QJsonObject{{"n", 1}}), std::string("{\"n\":1}"));
    }
};

QTEST_MAIN(PluginQtTest)
#include "plugin_qt_test.moc"
