// Plugin manifests: what is accepted and refused, where plugins are looked
// for, and who wins a conflict.

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

// Needed while the SDK is 0.x.
#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include "helpers/scoped_env.hpp"
#include "roostd/manifest.hpp"

using namespace roost;
using roost::testing::ScopedEnv;

namespace {

const QString DIRECTORY = QStringLiteral("/plugins/claude");

// The SDK of this roost, as the header says it.
const QString SDK = QStringLiteral("%1.%2")
                        .arg(ROOST_SDK_VERSION_MAJOR)
                        .arg(ROOST_SDK_VERSION_MINOR);

QJsonObject Library(const QJsonValue& library, const QJsonValue& sdk) {
    QJsonObject native;
    if (!library.isUndefined()) {
        native.insert("library", library);
    }
    if (!sdk.isUndefined()) {
        native.insert("sdk", sdk);
    }
    return native;
}

// The error to show when an expected value is missing. QVERIFY2 computes its
// message before the check, so it must not call error() on a value.
template <typename TExpected>
QString Why(const TExpected& expected) {
    return expected ? QString() : expected.error();
}

QByteArray Json(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QJsonObject Minimal(const QString& id = QStringLiteral("claude")) {
    return {{"id", id}, {"version", "0.1.0"}, {"api", "0"}};
}

QJsonObject With(QJsonObject object, const QString& key,
                 const QJsonValue& value) {
    object.insert(key, value);
    return object;
}

PluginManifest Plugin(const QString& id, const QStringList& commands,
                      const QStringList& keys = {}) {
    PluginManifest manifest;
    manifest.Id = id;
    manifest.Directory = "/plugins/" + id;
    for (const QString& command : commands) {
        manifest.Commands.append(
            {.Id = command, .Title = command, .MenuProblem = {}});
    }
    for (const QString& key : keys) {
        manifest.Keybindings.append(
            {.Command = id + ".x", .Key = key, .Mac = {}, .When = {}});
    }
    return manifest;
}

void WriteFile(const QString& path, const QByteArray& content) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(content);
}

}  // namespace

class ManifestTest : public QObject {
    Q_OBJECT

private slots:
    void TheDesignExampleParses() {
        // docs/design.md §5.
        const QByteArray json = R"({
          "id": "claude",
          "version": "0.1.0",
          "api": "0",
          "backend": { "command": ["backend/claude-adapter"] },
          "contributes": {
            "agents": [{ "id": "claude", "capabilities": ["backgroundDaemon", "nativeTuiAttach"] }],
            "panels": [{ "id": "claude.transcript", "qml": "qml/Transcript.qml",
                         "inputs": { "session": "SessionRef" }, "outputs": {} }],
            "commands": [{ "id": "claude.newSession", "title": "New Claude session" }],
            "keybindings": [{ "command": "claude.newSession", "key": "Ctrl+N" }],
            "settings": "qml/Settings.qml"
          }
        })";
        const auto manifest = ParseManifest(json, DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QCOMPARE(manifest->Id, QString("claude"));
        QCOMPARE(manifest->Version, QString("0.1.0"));
        QCOMPARE(manifest->Directory, DIRECTORY);
        QCOMPARE(manifest->Backend,
                 QStringList{DIRECTORY + "/backend/claude-adapter"});
        QCOMPARE(manifest->Commands.size(), 1);
        QCOMPARE(manifest->Commands.front().Id, QString("claude.newSession"));
        QCOMPARE(manifest->Commands.front().Title,
                 QString("New Claude session"));
        QCOMPARE(manifest->Keybindings.size(), 1);
        QCOMPARE(manifest->Keybindings.front().Command,
                 QString("claude.newSession"));
        QCOMPARE(manifest->Keybindings.front().Key.value_or(QString()),
                 QString("Ctrl+N"));
        QVERIFY(!manifest->Keybindings.front().Mac);
        QVERIFY(manifest->Keybindings.front().When.isEmpty());
        QCOMPARE(manifest->Contributes.value("settings").toString(),
                 QString("qml/Settings.qml"));
        QCOMPARE(manifest->Contributes.value("panels").toArray().size(), 1);
        QCOMPARE(manifest->Agents.size(), 1);
        QCOMPARE(manifest->Agents.front().Id, QString("claude"));
        QCOMPARE(manifest->Agents.front().Capabilities,
                 (QStringList{"backgroundDaemon", "nativeTuiAttach"}));
    }

    void AgentMayLeaveCapabilitiesOut() {
        QJsonObject json = With(Minimal(), "backend",
                                QJsonObject{{"command", QJsonArray{"run"}}});
        json.insert(
            "contributes",
            QJsonObject{{"agents", QJsonArray{QJsonObject{{"id", "codex"}}}}});
        const auto manifest = ParseManifest(Json(json), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QCOMPARE(manifest->Agents.size(), 1);
        QCOMPARE(manifest->Agents.front().Id, QString("codex"));
        QVERIFY(manifest->Agents.front().Capabilities.isEmpty());
    }

    void PreloadIsOffUnlessTheManifestAsksForIt() {
        for (const QJsonObject& json :
             {Minimal(), With(Minimal(), "window", QJsonObject{}),
              With(Minimal(), "window",
                   QJsonObject{{"preload", false}, {"other", 1}})}) {
            const auto manifest = ParseManifest(Json(json), DIRECTORY);
            QVERIFY2(manifest, qPrintable(Why(manifest)));
            QVERIFY(!manifest->Preload);
        }
        const auto manifest = ParseManifest(
            Json(With(Minimal(), "window", QJsonObject{{"preload", true}})),
            DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QVERIFY(manifest->Preload);
    }

    // A library cannot be unloaded, so preload false is the only one that goes
    // with it.
    void PreloadFalseGoesWithANativeLibrary() {
        const auto manifest = ParseManifest(
            Json(With(With(Minimal(), "native", Library("lib/libfoo", SDK)),
                      "window", QJsonObject{{"preload", false}})),
            DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QVERIFY(!manifest->Preload);
    }

    // A backend is roostd's, so a plugin with one may declare preload false.
    void PreloadFalseGoesWithABackend() {
        const auto manifest = ParseManifest(
            Json(With(With(Minimal(), "backend",
                           QJsonObject{{"command", QJsonArray{"run"}}}),
                      "window", QJsonObject{{"preload", false}})),
            DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QVERIFY(!manifest->Preload);
    }

    void ThePluginListEntryHasWhatTheWindowReads() {
        QJsonObject json = With(Minimal(), "name", "Claude Code");
        json.insert("contributes", QJsonObject{{"commands", QJsonArray{}}});
        json.insert("native",
                    QJsonObject{{"qt", "6.9"}, {"qmlImportPath", "qml"}});
        const auto manifest = ParseManifest(Json(json), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        const QJsonObject entry = PluginListEntry(*manifest);
        QCOMPARE(entry.value("id").toString(), QString("claude"));
        QCOMPARE(entry.value("name").toString(), QString("Claude Code"));
        QCOMPARE(entry.value("version").toString(), QString("0.1.0"));
        QCOMPARE(entry.value("directory").toString(), DIRECTORY);
        QCOMPARE(entry.value("contributes").toObject(), manifest->Contributes);
        QCOMPARE(entry.value("native").toObject(),
                 (QJsonObject{{"qt", "6.9"}, {"qmlImportPath", "qml"}}));
        QVERIFY(!PluginListEntry(*ParseManifest(Json(Minimal()), DIRECTORY))
                     .contains("native"));
    }

    // `builtIn` is said when it is true and left out otherwise, as an older
    // roostd leaves it out.
    void ThePluginListEntryHasBuiltInOnlyWhenTrue() {
        auto manifest = ParseManifest(Json(Minimal()), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QVERIFY(!manifest->BuiltIn);
        QVERIFY(!PluginListEntry(*manifest).contains("builtIn"));
        manifest->BuiltIn = true;
        QCOMPARE(PluginListEntry(*manifest).value("builtIn"), QJsonValue(true));
    }

    // `experimental` is a boolean; the list entry says it only when true.
    void TheExperimentalKeyIsABooleanAndTheEntrySaysItOnlyWhenTrue() {
        auto manifest = ParseManifest(Json(Minimal()), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QVERIFY(!manifest->Experimental);
        QVERIFY(!PluginListEntry(*manifest).contains("experimental"));
        manifest = ParseManifest(Json(With(Minimal(), "experimental", false)),
                                 DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QVERIFY(!manifest->Experimental);
        QVERIFY(!PluginListEntry(*manifest).contains("experimental"));
        manifest = ParseManifest(Json(With(Minimal(), "experimental", true)),
                                 DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QVERIFY(manifest->Experimental);
        QCOMPARE(PluginListEntry(*manifest).value("experimental"),
                 QJsonValue(true));
    }

    void TheNameIsKept() {
        const auto manifest = ParseManifest(
            Json(With(Minimal(), "name", "Claude Code")), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QCOMPARE(manifest->Name, QString("Claude Code"));
        QCOMPARE(manifest->Id, QString("claude"));
    }

    // The longest name is as long as the longest plugin id.
    void ANameOfTheLongestLengthIsAccepted() {
        const QString name(64, u'n');
        const auto manifest =
            ParseManifest(Json(With(Minimal(), "name", name)), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QCOMPARE(manifest->Name, name);
    }

    void WithoutANameTheIdIsTheName() {
        const auto manifest = ParseManifest(Json(Minimal("one")), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QCOMPARE(manifest->Name, QString("one"));
    }

    void ANameOfAstralCharactersIsCountedInCharacters() {
        // 64 emoji are 128 UTF-16 units and 64 characters.
        QString name;
        for (int i = 0; i < 64; ++i) {
            name += QString::fromUcs4(U"\U0001F600");
        }
        auto manifest =
            ParseManifest(Json(With(Minimal(), "name", name)), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QCOMPARE(manifest->Name, name);
        QVERIFY(manifest->NameProblem.isEmpty());
        // 65 are one too many.
        manifest =
            ParseManifest(Json(With(Minimal(), "name",
                                    name + QString::fromUcs4(U"\U0001F600"))),
                          DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QCOMPARE(manifest->Name, QString("claude"));
        QVERIFY(!manifest->NameProblem.isEmpty());
    }

    // A name that does not fit does not refuse the plugin: the id is its name
    // and one problem says why, which the registry reports.
    void ABadNameLoadsThePluginAndIsAProblem_data() {
        QTest::addColumn<QJsonValue>("name");
        QTest::newRow("a number") << QJsonValue(1);
        QTest::newRow("null") << QJsonValue(QJsonValue::Null);
        QTest::newRow("empty") << QJsonValue("");
        QTest::newRow("blank") << QJsonValue("  \t");
        QTest::newRow("two lines") << QJsonValue("Claude\nCode");
        QTest::newRow("a carriage return") << QJsonValue("Claude\rCode");
        QTest::newRow("a vertical tab") << QJsonValue("Claude\vCode");
        QTest::newRow("a form feed") << QJsonValue("Claude\fCode");
        QTest::newRow("a next line (U+0085)")
            << QJsonValue(QString::fromUtf16(u"Claude\u0085Code"));
        QTest::newRow("a line separator (U+2028)")
            << QJsonValue(QString::fromUtf16(u"Claude\u2028Code"));
        QTest::newRow("a paragraph separator (U+2029)")
            << QJsonValue(QString::fromUtf16(u"Claude\u2029Code"));
        QTest::newRow("only a zero width space (U+200B)")
            << QJsonValue(QString::fromUtf16(u"\u200B"));
        QTest::newRow("spaces and a zero width space")
            << QJsonValue(QString::fromUtf16(u" \u200B "));
        QTest::newRow("too long") << QJsonValue(QString(65, u'n'));
    }

    void ABadNameLoadsThePluginAndIsAProblem() {
        QFETCH(QJsonValue, name);
        const auto manifest =
            ParseManifest(Json(With(Minimal(), "name", name)), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QCOMPARE(manifest->Name, QString("claude"));
        QVERIFY2(manifest->NameProblem.contains("\"name\" must be"),
                 qPrintable(manifest->NameProblem));
        QVERIFY(manifest->NameProblem.contains("the id is shown"));
        PluginRegistry registry;
        QVERIFY(registry.Add(*manifest));
        QCOMPARE(registry.Problems(),
                 QStringList{"name of plugin claude is ignored: " +
                             manifest->NameProblem});
    }

    void AGoodNameIsNotAProblem() {
        PluginRegistry registry;
        auto manifest = ParseManifest(
            Json(With(Minimal(), "name", "Claude Code")), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QVERIFY(registry.Add(*manifest));
        QVERIFY(registry.Problems().isEmpty());
    }

    // A `menu` that is no menu of the macOS bar does not refuse the plugin or
    // the command: one problem names the plugin, the command and the value,
    // and says where the command is.
    void AnUnknownMenuIsAProblem_data() {
        QTest::addColumn<QJsonValue>("menu");
        QTest::addColumn<QString>("named");
        QTest::newRow("a misspelt menu") << QJsonValue("Veiw") << "\"Veiw\"";
        QTest::newRow("the application menu")
            << QJsonValue("roost") << "\"roost\"";
        QTest::newRow("the case of none") << QJsonValue("None") << "\"None\"";
        QTest::newRow("a number")
            << QJsonValue(1) << "a value that is no string";
    }

    void AnUnknownMenuIsAProblem() {
        QFETCH(QJsonValue, menu);
        QFETCH(QString, named);
        const QJsonObject contributes{
            {"commands",
             QJsonArray{QJsonObject{
                 {"id", "claude.run"}, {"title", "Run"}, {"menu", menu}}}}};
        const auto manifest = ParseManifest(
            Json(With(Minimal(), "contributes", contributes)), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        PluginRegistry registry;
        QVERIFY(registry.Add(*manifest));
        QCOMPARE(registry.CommandOwner("claude.run")->Id, QString("claude"));
        QCOMPARE(registry.Problems(),
                 QStringList{"menu of command claude.run of plugin claude is "
                             "ignored: \"menu\" must be one of Edit, View, "
                             "Session, Window, Help, none, not " +
                             named + "; the command is in Session"});
    }

    void AKnownMenuIsNotAProblem_data() {
        QTest::addColumn<QJsonValue>("menu");
        for (const char* const name :
             {"Edit", "View", "Session", "Window", "Help", "none"}) {
            QTest::newRow(name) << QJsonValue(name);
        }
        QTest::newRow("left out") << QJsonValue(QJsonValue::Undefined);
    }

    void AKnownMenuIsNotAProblem() {
        QFETCH(QJsonValue, menu);
        QJsonObject command{{"id", "claude.run"}, {"title", "Run"}};
        if (!menu.isUndefined()) {
            command.insert("menu", menu);
        }
        const auto manifest = ParseManifest(
            Json(With(Minimal(), "contributes",
                      QJsonObject{{"commands", QJsonArray{command}}})),
            DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        PluginRegistry registry;
        QVERIFY(registry.Add(*manifest));
        QVERIFY2(registry.Problems().isEmpty(),
                 qPrintable(registry.Problems().join('\n')));
    }

    // A command that the registry drops for another owner has no menu: its
    // problem is the owner's only.
    void TheMenuOfADroppedCommandIsNoProblem() {
        const QJsonObject contributes{
            {"commands",
             QJsonArray{QJsonObject{
                 {"id", "one.run"}, {"title", "Run"}, {"menu", "Veiw"}}}}};
        const auto one = ParseManifest(
            Json(With(Minimal("one"), "contributes",
                      QJsonObject{{"commands", QJsonArray{QJsonObject{
                                                   {"id", "one.run"},
                                                   {"title", "Run"}}}}})),
            "/plugins/one");
        const auto two = ParseManifest(
            Json(With(Minimal("two"), "contributes", contributes)),
            "/plugins/two");
        QVERIFY2(one, qPrintable(Why(one)));
        QVERIFY2(two, qPrintable(Why(two)));
        PluginRegistry registry;
        QVERIFY(registry.Add(*one));
        QVERIFY(registry.Add(*two));
        QCOMPARE(registry.Problems(),
                 QStringList{"command one.run of plugin two is ignored: "
                             "plugin one has it"});
    }

    void MinimalManifestHasNothingToRun() {
        const auto manifest = ParseManifest(Json(Minimal()), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QVERIFY(manifest->Backend.isEmpty());
        QVERIFY(manifest->Commands.isEmpty());
        QVERIFY(manifest->Keybindings.isEmpty());
        QVERIFY(manifest->Agents.isEmpty());
        QVERIFY(manifest->Contributes.isEmpty());
    }

    void UnknownKeysAreIgnored() {
        QJsonObject json = With(Minimal(), "future", QJsonObject{{"a", 1}});
        json.insert("contributes", QJsonObject{{"themes", QJsonArray{1}}});
        QVERIFY(ParseManifest(Json(json), DIRECTORY));
    }

    void NativeWithAQtAndAnImportPathParses() {
        const QString qt =
            QStringLiteral("%1.%2").arg(QT_VERSION_MAJOR).arg(QT_VERSION_MINOR);
        const auto manifest = ParseManifest(
            Json(With(Minimal(), "native",
                      QJsonObject{{"qt", qt}, {"qmlImportPath", "qml"}})),
            DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QVERIFY(manifest->Native.has_value());
        QCOMPARE(manifest->Native->Qt, qt);
        QCOMPARE(manifest->Native->QmlImportPath, QString("qml"));
        // An older minor of the same Qt is as good.
        if (QT_VERSION_MINOR > 0) {
            QVERIFY(ParseManifest(
                Json(With(Minimal(), "native",
                          QJsonObject{{"qt", QStringLiteral("%1.0").arg(
                                                 QT_VERSION_MAJOR)}})),
                DIRECTORY));
        }
        const auto without = ParseManifest(Json(Minimal()), DIRECTORY);
        QVERIFY(without);
        QVERIFY(!without->Native.has_value());
    }

    void NativeImportPathMustStayInsideThePlugin_data() {
        QTest::addColumn<QString>("path");
        QTest::newRow("parent") << "../x";
        QTest::newRow("sibling with a common prefix") << "../claude2/qml";
        QTest::newRow("deeper and out") << "qml/../../x";
        QTest::newRow("absolute") << "/abs";
        QTest::newRow("the directory itself") << ".";
        QTest::newRow("empty") << "";
    }

    void NativeImportPathMustStayInsideThePlugin() {
        QFETCH(QString, path);
        const auto manifest =
            ParseManifest(Json(With(Minimal(), "native",
                                    QJsonObject{{"qmlImportPath", path}})),
                          DIRECTORY);
        QVERIFY(!manifest);
        QVERIFY2(manifest.error().contains("native.qmlImportPath"),
                 qPrintable(manifest.error()));
    }

    void NativeQtOfAnotherMajorOrNewerMinorIsRefused_data() {
        QTest::addColumn<QString>("qt");
        QTest::newRow("older major")
            << QStringLiteral("%1.0").arg(QT_VERSION_MAJOR - 1);
        QTest::newRow("newer major")
            << QStringLiteral("%1.0").arg(QT_VERSION_MAJOR + 1);
        QTest::newRow("newer minor") << QStringLiteral("%1.%2")
                                            .arg(QT_VERSION_MAJOR)
                                            .arg(QT_VERSION_MINOR + 1);
        QTest::newRow("a patch is not part of it")
            << QStringLiteral("%1.%2.1")
                   .arg(QT_VERSION_MAJOR)
                   .arg(QT_VERSION_MINOR);
        QTest::newRow("a major alone") << QString::number(QT_VERSION_MAJOR);
        QTest::newRow("text") << "latest";
        // A number that does not fit an int is not read as 0.
        QTest::newRow("major out of range") << "99999999999.1";
        QTest::newRow("minor out of range")
            << QStringLiteral("%1.99999999999").arg(QT_VERSION_MAJOR);
    }

    void NativeQtOfAnotherMajorOrNewerMinorIsRefused() {
        QFETCH(QString, qt);
        const auto manifest = ParseManifest(
            Json(With(Minimal(), "native", QJsonObject{{"qt", qt}})),
            DIRECTORY);
        QVERIFY(!manifest);
        QVERIFY2(manifest.error().contains("native.qt"),
                 qPrintable(manifest.error()));
    }

    void NativeQtOfThisRoostIsAccepted() {
        // The edge of the rule: the same minor passes.
        const QString qt =
            QStringLiteral("%1.%2").arg(QT_VERSION_MAJOR).arg(QT_VERSION_MINOR);
        QVERIFY(ParseManifest(
            Json(With(Minimal(), "native", QJsonObject{{"qt", qt}})),
            DIRECTORY));
    }

    void NativeLibraryAndSdkOfThisRoostParse() {
        const auto manifest =
            ParseManifest(Json(With(Minimal(), "native",
                                    QJsonObject{{"qmlImportPath", "qml"},
                                                {"library", "lib/libfoo"},
                                                {"sdk", SDK}})),
                          DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QVERIFY(manifest->Native.has_value());
        QCOMPARE(manifest->Native->Library, QString("lib/libfoo"));
        QCOMPARE(manifest->Native->Sdk, SDK);
        QCOMPARE(manifest->Native->QmlImportPath, QString("qml"));
        // Left out, they stay empty.
        const auto qmlOnly = ParseManifest(
            Json(With(Minimal(), "native", QJsonObject{{"qt", "6.0"}})),
            DIRECTORY);
        QVERIFY(qmlOnly);
        QVERIFY(qmlOnly->Native->Library.isEmpty());
        QVERIFY(qmlOnly->Native->Sdk.isEmpty());
    }

    void NativeSdkOfAnotherMajorIsRefused_data() {
        QTest::addColumn<QString>("sdk");
        QTest::newRow("newer major")
            << QStringLiteral("%1.0").arg(ROOST_SDK_VERSION_MAJOR + 1);
        QTest::newRow("newer major, same minor")
            << QStringLiteral("%1.%2")
                   .arg(ROOST_SDK_VERSION_MAJOR + 1)
                   .arg(ROOST_SDK_VERSION_MINOR);
        if (ROOST_SDK_VERSION_MAJOR > 0) {
            QTest::newRow("older major")
                << QStringLiteral("%1.0").arg(ROOST_SDK_VERSION_MAJOR - 1);
        }
    }

    void NativeSdkOfAnotherMajorIsRefused() {
        QFETCH(QString, sdk);
        const auto manifest = ParseManifest(
            Json(With(Minimal(), "native", Library("lib/libfoo", sdk))),
            DIRECTORY);
        QVERIFY(!manifest);
        // The message names both versions.
        QVERIFY2(manifest.error().contains("native.sdk") &&
                     manifest.error().contains(sdk) &&
                     manifest.error().contains("SDK " + SDK),
                 qPrintable(manifest.error()));
    }

    void NativeSdkMinorFollowsTheRulesOfItsMajor() {
        const auto parse = [](const QString& sdk) {
            return ParseManifest(
                Json(With(Minimal(), "native", Library("lib/libfoo", sdk))),
                DIRECTORY);
        };
        const QString newer = QStringLiteral("%1.%2")
                                  .arg(ROOST_SDK_VERSION_MAJOR)
                                  .arg(ROOST_SDK_VERSION_MINOR + 1);
        const auto refused = parse(newer);
        QVERIFY(!refused);
        QVERIFY2(refused.error().contains(newer) &&
                     refused.error().contains("SDK " + SDK),
                 qPrintable(refused.error()));
        if (ROOST_SDK_VERSION_MINOR > 0) {
            const QString older = QStringLiteral("%1.%2")
                                      .arg(ROOST_SDK_VERSION_MAJOR)
                                      .arg(ROOST_SDK_VERSION_MINOR - 1);
            // 0.x: the same minor only. From 1.0: a minor not newer.
            QCOMPARE(parse(older).has_value(), ROOST_SDK_VERSION_MAJOR > 0);
        }
    }

    void NativeLibraryAndSdkComeTogether_data() {
        QTest::addColumn<QJsonObject>("native");
        QTest::addColumn<QString>("missing");
        QTest::newRow("library without sdk")
            << Library("lib/libfoo", QJsonValue::Undefined)
            << "native.sdk\" is missing";
        QTest::newRow("sdk without library")
            << Library(QJsonValue::Undefined, SDK)
            << "native.library\" is missing";
    }

    void NativeLibraryAndSdkComeTogether() {
        QFETCH(QJsonObject, native);
        QFETCH(QString, missing);
        const auto manifest =
            ParseManifest(Json(With(Minimal(), "native", native)), DIRECTORY);
        QVERIFY(!manifest);
        QVERIFY2(manifest.error().contains(missing),
                 qPrintable(manifest.error()));
    }

    void NativeLibraryMustStayInsideThePlugin_data() {
        QTest::addColumn<QString>("path");
        QTest::newRow("parent") << "../libfoo";
        QTest::newRow("sibling with a common prefix") << "../claude2/libfoo";
        QTest::newRow("deeper and out") << "lib/../../libfoo";
        QTest::newRow("absolute") << "/usr/lib/libfoo";
        QTest::newRow("the directory itself") << ".";
        QTest::newRow("empty") << "";
    }

    void NativeLibraryMustStayInsideThePlugin() {
        QFETCH(QString, path);
        const auto manifest = ParseManifest(
            Json(With(Minimal(), "native", Library(path, SDK))), DIRECTORY);
        QVERIFY(!manifest);
        QVERIFY2(manifest.error().contains("native.library") &&
                     manifest.error().contains("inside the plugin directory"),
                 qPrintable(manifest.error()));
    }

    void NativeLibraryMustBeAString() {
        const auto manifest = ParseManifest(
            Json(With(Minimal(), "native", Library(1, SDK))), DIRECTORY);
        QVERIFY(!manifest);
        QVERIFY2(manifest.error().contains("native.library") &&
                     manifest.error().contains("must be a string") &&
                     !manifest.error().contains("inside the plugin"),
                 qPrintable(manifest.error()));
    }

    void NativeLibraryWithAnExtensionIsRefused_data() {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("extension");
        QTest::newRow("dylib") << "lib/libfoo.dylib" << ".dylib";
        QTest::newRow("so") << "lib/libfoo.so" << ".so";
        QTest::newRow("dll") << "lib/foo.dll" << ".dll";
        QTest::newRow("upper case") << "lib/libfoo.DYLIB" << ".dylib";
    }

    void NativeLibraryWithAnExtensionIsRefused() {
        QFETCH(QString, path);
        QFETCH(QString, extension);
        const auto manifest = ParseManifest(
            Json(With(Minimal(), "native", Library(path, SDK))), DIRECTORY);
        QVERIFY(!manifest);
        QVERIFY2(manifest.error().contains("native.library") &&
                     manifest.error().contains("without the extension " +
                                               extension) &&
                     manifest.error().contains("roost adds it"),
                 qPrintable(manifest.error()));
    }

    void NativeLibraryNamesThatOnlyLookLikeAnExtensionAreAccepted_data() {
        QTest::addColumn<QString>("path");
        QTest::newRow("a version") << "lib/libfoo.1";
        QTest::newRow("so inside the name") << "lib/libfoo.so.1";
        QTest::newRow("no dot") << "lib/libsodll";
    }

    void NativeLibraryNamesThatOnlyLookLikeAnExtensionAreAccepted() {
        QFETCH(QString, path);
        const auto manifest = ParseManifest(
            Json(With(Minimal(), "native", Library(path, SDK))), DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QCOMPARE(manifest->Native->Library, path);
    }

    void SdkVersionLoadsByTheRulesOfItsMajor_data() {
        QTest::addColumn<int>("hostMajor");
        QTest::addColumn<int>("hostMinor");
        QTest::addColumn<int>("major");
        QTest::addColumn<int>("minor");
        QTest::addColumn<bool>("loads");
        // 0.x: the same minor only.
        QTest::newRow("0.1 on 0.1") << 0 << 1 << 0 << 1 << true;
        QTest::newRow("0.0 on 0.1") << 0 << 1 << 0 << 0 << false;
        QTest::newRow("0.2 on 0.1") << 0 << 1 << 0 << 2 << false;
        QTest::newRow("1.0 on 0.1") << 0 << 1 << 1 << 0 << false;
        // From 1.0: the same major and a minor not newer.
        QTest::newRow("1.0 on 1.2") << 1 << 2 << 1 << 0 << true;
        QTest::newRow("1.1 on 1.2") << 1 << 2 << 1 << 1 << true;
        QTest::newRow("1.2 on 1.2") << 1 << 2 << 1 << 2 << true;
        QTest::newRow("1.3 on 1.2") << 1 << 2 << 1 << 3 << false;
        QTest::newRow("2.0 on 1.2") << 1 << 2 << 2 << 0 << false;
        QTest::newRow("0.9 on 1.2") << 1 << 2 << 0 << 9 << false;
    }

    void SdkVersionLoadsByTheRulesOfItsMajor() {
        QFETCH(int, hostMajor);
        QFETCH(int, hostMinor);
        QFETCH(int, major);
        QFETCH(int, minor);
        QFETCH(bool, loads);
        QCOMPARE(SdkVersionLoads(hostMajor, hostMinor, major, minor), loads);
    }

    void NativeLibraryAndSdkOfTheWrongShapeAreRefused_data() {
        QTest::addColumn<QJsonObject>("native");
        QTest::addColumn<QString>("error");
        QTest::newRow("sdk as a number")
            << Library("lib/libfoo", 0.1) << "native.sdk";
        QTest::newRow("sdk as text")
            << Library("lib/libfoo", "latest") << "native.sdk";
        QTest::newRow("sdk with a patch")
            << Library("lib/libfoo", SDK + ".1") << "native.sdk";
        QTest::newRow("sdk as a major alone")
            << Library("lib/libfoo", QString::number(ROOST_SDK_VERSION_MAJOR))
            << "native.sdk";
        // A number that does not fit an int is not read as 0.
        QTest::newRow("sdk major out of range")
            << Library("lib/libfoo", "99999999999.1") << "native.sdk";
        QTest::newRow("sdk minor out of range")
            << Library("lib/libfoo", "0.99999999999") << "native.sdk";
        QTest::newRow("sdk minor of this major out of range")
            << Library("lib/libfoo", QStringLiteral("%1.99999999999")
                                         .arg(ROOST_SDK_VERSION_MAJOR))
            << "native.sdk";
        QTest::newRow("sdk major out of range, this minor")
            << Library("lib/libfoo", QStringLiteral("99999999999.%1")
                                         .arg(ROOST_SDK_VERSION_MINOR))
            << "native.sdk";
    }

    void NativeLibraryAndSdkOfTheWrongShapeAreRefused() {
        QFETCH(QJsonObject, native);
        QFETCH(QString, error);
        const auto manifest =
            ParseManifest(Json(With(Minimal(), "native", native)), DIRECTORY);
        QVERIFY(!manifest);
        QVERIFY2(manifest.error().contains(error),
                 qPrintable(manifest.error()));
    }

    void NativeOfTheWrongShapeIsRefused_data() {
        QTest::addColumn<QJsonValue>("native");
        QTest::addColumn<QString>("error");
        QTest::newRow("a string") << QJsonValue("qml") << "\"native\"";
        QTest::newRow("an array")
            << QJsonValue(QJsonArray{"qml"}) << "\"native\"";
        QTest::newRow("null") << QJsonValue(QJsonValue::Null) << "\"native\"";
        QTest::newRow("qt as a number")
            << QJsonValue(QJsonObject{{"qt", 6.8}}) << "native.qt";
        QTest::newRow("path as a number")
            << QJsonValue(QJsonObject{{"qmlImportPath", 1}})
            << "native.qmlImportPath";
        QTest::newRow("path as an array")
            << QJsonValue(QJsonObject{{"qmlImportPath", QJsonArray{"qml"}}})
            << "native.qmlImportPath";
    }

    void NativeOfTheWrongShapeIsRefused() {
        QFETCH(QJsonValue, native);
        QFETCH(QString, error);
        const auto manifest =
            ParseManifest(Json(With(Minimal(), "native", native)), DIRECTORY);
        QVERIFY(!manifest);
        QVERIFY2(manifest.error().contains(error),
                 qPrintable(manifest.error()));
    }

    void BackendIsResolvedInsideThePlugin_data() {
        QTest::addColumn<QJsonArray>("command");
        QTest::addColumn<QStringList>("expected");
        QTest::newRow("with arguments")
            << QJsonArray{"backend/run", "--flag", "/abs/arg"}
            << QStringList{DIRECTORY + "/backend/run", "--flag", "/abs/arg"};
        QTest::newRow("dot")
            << QJsonArray{"./run"} << QStringList{DIRECTORY + "/run"};
        QTest::newRow("dot dot that stays inside")
            << QJsonArray{"backend/../run"} << QStringList{DIRECTORY + "/run"};
        QTest::newRow("empty argument")
            << QJsonArray{"run", ""} << QStringList{DIRECTORY + "/run", ""};
    }

    void BackendIsResolvedInsideThePlugin() {
        QFETCH(QJsonArray, command);
        QFETCH(QStringList, expected);
        const auto manifest = ParseManifest(
            Json(With(Minimal(), "backend", QJsonObject{{"command", command}})),
            DIRECTORY);
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QCOMPARE(manifest->Backend, expected);
    }

    void DirectoryIsCleaned() {
        const auto manifest =
            ParseManifest(Json(Minimal()), "/plugins/./claude/");
        QVERIFY(manifest);
        QCOMPARE(manifest->Directory, DIRECTORY);
    }

    void BadManifestsAreRefused_data() {
        QTest::addColumn<QByteArray>("json");
        QTest::addColumn<QString>("error");

        QTest::newRow("not JSON") << QByteArray("{") << "not valid JSON";
        QTest::newRow("array") << QByteArray("[]") << "not a JSON object";

        QTest::newRow("no id")
            << Json(With(Minimal(), "id", QJsonValue())) << "\"id\"";
        for (const char* id : {"Claude", "a/b", "", ".hidden", "a b"}) {
            QTest::addRow("id %s", id)
                << Json(Minimal(QString::fromUtf8(id))) << "\"id\"";
        }
        for (const char* id : {"keymap", "layout", "settings"}) {
            QTest::addRow("reserved id %s", id)
                << Json(Minimal(QString::fromUtf8(id))) << "\"id\"";
        }
        QTest::newRow("id as number")
            << Json(With(Minimal(), "id", 1)) << "\"id\"";

        QTest::newRow("no version")
            << Json(With(Minimal(), "version", QJsonValue())) << "\"version\"";
        QTest::newRow("empty version")
            << Json(With(Minimal(), "version", "")) << "\"version\"";
        QTest::newRow("version as number")
            << Json(With(Minimal(), "version", 1)) << "\"version\"";

        QTest::newRow("no api")
            << Json(With(Minimal(), "api", QJsonValue())) << "\"api\"";
        QTest::newRow("api 1")
            << Json(With(Minimal(), "api", "1")) << "\"api\"";
        QTest::newRow("api as number")
            << Json(With(Minimal(), "api", 0)) << "\"api\"";

        const auto backend = [](const QJsonValue& value) {
            return Json(With(Minimal(), "backend", value));
        };
        QTest::newRow("backend as array")
            << backend(QJsonArray{"run"}) << "\"backend\"";
        QTest::newRow("backend without command")
            << backend(QJsonObject{}) << "\"backend\"";
        QTest::newRow("backend command empty")
            << backend(QJsonObject{{"command", QJsonArray{}}}) << "\"backend\"";
        QTest::newRow("backend command as string")
            << backend(QJsonObject{{"command", "run"}}) << "\"backend\"";
        QTest::newRow("backend argument not a string")
            << backend(QJsonObject{{"command", QJsonArray{"run", 1}}})
            << "must hold strings";
        QTest::newRow("backend program empty")
            << backend(QJsonObject{{"command", QJsonArray{""}}})
            << "inside the plugin directory";
        QTest::newRow("absolute program")
            << backend(QJsonObject{{"command", QJsonArray{"/bin/sh"}}})
            << "inside the plugin directory";
        QTest::newRow("program outside")
            << backend(QJsonObject{{"command", QJsonArray{"../other/run"}}})
            << "inside the plugin directory";
        QTest::newRow("program outside, deeper")
            << backend(
                   QJsonObject{{"command", QJsonArray{"backend/../../x/run"}}})
            << "inside the plugin directory";
        QTest::newRow("program is the directory")
            << backend(QJsonObject{{"command", QJsonArray{"."}}})
            << "inside the plugin directory";
        QTest::newRow("sibling with a common prefix")
            << backend(QJsonObject{{"command", QJsonArray{"../claude2/run"}}})
            << "inside the plugin directory";

        const auto contributes = [](const QString& key,
                                    const QJsonValue& value) {
            return Json(
                With(Minimal(), "contributes", QJsonObject{{key, value}}));
        };
        QTest::newRow("contributes as array")
            << Json(With(Minimal(), "contributes", QJsonArray{}))
            << "\"contributes\"";
        QTest::newRow("commands as object")
            << contributes("commands", QJsonObject{}) << "contributes.commands";
        QTest::newRow("command without title")
            << contributes("commands", QJsonArray{QJsonObject{{"id", "a.b"}}})
            << "a command needs";
        QTest::newRow("command with empty title")
            << contributes("commands", QJsonArray{QJsonObject{{"id", "a.b"},
                                                              {"title", ""}}})
            << "a command needs";
        QTest::newRow("command with a bad id")
            << contributes("commands", QJsonArray{QJsonObject{{"id", "a..b"},
                                                              {"title", "T"}}})
            << "a command needs";
        QTest::newRow("command not an object")
            << contributes("commands", QJsonArray{"a.b"}) << "a command needs";
        QTest::newRow("keybindings as object")
            << contributes("keybindings", QJsonObject{})
            << "contributes.keybindings";
        QTest::newRow("keybinding without key")
            << contributes("keybindings",
                           QJsonArray{QJsonObject{{"command", "a.b"}}})
            << "a keybinding needs";
        QTest::newRow("keybinding without command")
            << contributes("keybindings",
                           QJsonArray{QJsonObject{{"key", "Ctrl+N"}}})
            << "a keybinding needs";
        QTest::newRow("keybinding with a key that is not a string")
            << contributes("keybindings", QJsonArray{QJsonObject{
                                              {"command", "a.b"}, {"key", 5}}})
            << "a keybinding needs";
        QTest::newRow("keybinding with a mac that is not a string")
            << contributes("keybindings",
                           QJsonArray{QJsonObject{{"command", "a.b"},
                                                  {"key", "Ctrl+N"},
                                                  {"mac", QJsonArray{}}}})
            << "a keybinding needs";
        QTest::newRow("keybinding with a when that is not a string")
            << contributes(
                   "keybindings",
                   QJsonArray{QJsonObject{
                       {"command", "a.b"}, {"key", "Ctrl+N"}, {"when", 1}}})
            << "a keybinding needs";
        QTest::newRow("keybinding with a repeat that is not a boolean")
            << contributes("keybindings",
                           QJsonArray{QJsonObject{{"command", "a.b"},
                                                  {"key", "Ctrl+N"},
                                                  {"repeat", "yes"}}})
            << "a keybinding needs";
        QTest::newRow("keybinding to another plugin's command")
            << contributes("keybindings",
                           QJsonArray{QJsonObject{{"command", "a.b"},
                                                  {"key", "Ctrl+N"}}})
            << "key Ctrl+N is bound to a.b, a command the plugin does not "
               "declare";
        QTest::newRow("agents as object")
            << contributes("agents", QJsonObject{}) << "contributes.agents";
        // With a backend, so that the agent itself is what is wrong.
        const auto agents = [](const QJsonValue& value) {
            return Json(With(With(Minimal(), "backend",
                                  QJsonObject{{"command", QJsonArray{"run"}}}),
                             "contributes", QJsonObject{{"agents", value}}));
        };
        QTest::newRow("agent without an id")
            << agents(QJsonArray{QJsonObject{}}) << "an agent needs an id";
        QTest::newRow("agent as string")
            << agents(QJsonArray{"claude"}) << "an agent needs an id";
        QTest::newRow("agent id in capitals")
            << agents(QJsonArray{QJsonObject{{"id", "Claude"}}})
            << "an agent needs an id";
        QTest::newRow("agent shell is reserved")
            << agents(QJsonArray{QJsonObject{{"id", "shell"}}})
            << "the agent \"shell\" is reserved";
        QTest::newRow("capabilities as string")
            << agents(QJsonArray{
                   QJsonObject{{"id", "claude"}, {"capabilities", "all"}}})
            << "the capabilities of agent claude must be an array";
        QTest::newRow("capability as number")
            << agents(QJsonArray{QJsonObject{{"id", "claude"},
                                             {"capabilities", QJsonArray{1}}}})
            << "the capabilities of agent claude must be strings";
        QTest::newRow("agent without a backend")
            << contributes("agents", QJsonArray{QJsonObject{{"id", "claude"}}})
            << "a plugin with agents needs a backend";
        // `window.preload`: the window loads it before roostd answers.
        const auto window = [](const QJsonValue& value, bool backend = false) {
            QJsonObject json = With(Minimal(), "window", value);
            if (backend) {
                json = With(json, "backend",
                            QJsonObject{{"command", QJsonArray{"run"}}});
            }
            return Json(json);
        };
        QTest::newRow("window as array")
            << window(QJsonArray{}) << "\"window\" must be an object";
        QTest::newRow("window as true")
            << window(true) << "\"window\" must be an object";
        QTest::newRow("preload as string")
            << window(QJsonObject{{"preload", "yes"}})
            << "\"window.preload\" must be a boolean";
        QTest::newRow("preload as number")
            << window(QJsonObject{{"preload", 1}})
            << "\"window.preload\" must be a boolean";
        QTest::newRow("preload with a backend")
            << window(QJsonObject{{"preload", true}}, true)
            << "\"window.preload\" is not allowed in a plugin with a backend";
        QTest::newRow("preload with a native library")
            << Json(With(
                   With(Minimal(), "window", QJsonObject{{"preload", true}}),
                   "native", Library("lib/libfoo", SDK)))
            << "\"window.preload\" is not allowed in a plugin with "
               "\"native.library\"";
        QTest::newRow("experimental as string")
            << Json(With(Minimal(), "experimental", "yes"))
            << "\"experimental\" must be a boolean";
        QTest::newRow("experimental as number")
            << Json(With(Minimal(), "experimental", 1))
            << "\"experimental\" must be a boolean";
        QTest::newRow("internal as string")
            << contributes("commands",
                           QJsonArray{QJsonObject{{"id", "claude.chat.send"},
                                                  {"title", "Send"},
                                                  {"internal", "yes"}}})
            << "\"internal\" of command claude.chat.send must be a boolean";
        QTest::newRow("panels as string")
            << contributes("panels", "x") << "contributes.panels";
        QTest::newRow("settings as number")
            << contributes("settings", 1) << "contributes.settings";
        QTest::newRow("settings outside")
            << contributes("settings", "../../etc/passwd")
            << "contributes.settings";
        QTest::newRow("settings absolute")
            << contributes("settings", "/etc/passwd") << "contributes.settings";
        QTest::newRow("settings empty")
            << contributes("settings", "") << "contributes.settings";
        const auto page = [&](const QJsonObject& object) {
            return contributes("settings", object);
        };
        QTest::newRow("settings object without a qml")
            << page(QJsonObject{{"title", "Notifications"}})
            << "contributes.settings.qml";
        QTest::newRow("settings object with an empty qml")
            << page(QJsonObject{{"qml", ""}}) << "contributes.settings.qml";
        QTest::newRow("settings object with a qml that is no string")
            << page(QJsonObject{{"qml", 1}}) << "contributes.settings.qml";
        QTest::newRow("settings object with a qml outside")
            << page(QJsonObject{{"qml", "../../etc/passwd"}})
            << "contributes.settings.qml";
        QTest::newRow("settings object with an absolute qml")
            << page(QJsonObject{{"qml", "/etc/passwd"}})
            << "contributes.settings.qml";
        QTest::newRow("settings object with a title that is no string")
            << page(QJsonObject{{"qml", "qml/Settings.qml"}, {"title", 1}})
            << "contributes.settings.title";
        QTest::newRow("settings object with an icon that is no string")
            << page(QJsonObject{{"qml", "qml/Settings.qml"}, {"icon", 1}})
            << "contributes.settings.icon";
        QTest::newRow("settings object with a null title")
            << page(QJsonObject{{"qml", "qml/Settings.qml"},
                                {"title", QJsonValue::Null}})
            << "contributes.settings.title";
    }

    // `contributes.settings` is a path, or {qml, title}: the title stays in
    // the contributes that plugins.list hands to the window.
    void TheObjectFormOfSettingsParses() {
        const auto titled = ParseManifest(
            Json(With(Minimal(), "contributes",
                      QJsonObject{{"settings",
                                   QJsonObject{{"qml", "qml/Settings.qml"},
                                               {"title", "Notifications"}}}})),
            DIRECTORY);
        QVERIFY2(titled, qPrintable(Why(titled)));
        QCOMPARE(titled->Contributes.value("settings")
                     .toObject()
                     .value("title")
                     .toString(),
                 QString("Notifications"));
        // The icon is a name, and is optional too.
        const auto iconed = ParseManifest(
            Json(With(Minimal(), "contributes",
                      QJsonObject{
                          {"settings", QJsonObject{{"qml", "qml/Settings.qml"},
                                                   {"icon", "bell"}}}})),
            DIRECTORY);
        QVERIFY2(iconed, qPrintable(Why(iconed)));
        QCOMPARE(iconed->Contributes.value("settings")
                     .toObject()
                     .value("icon")
                     .toString(),
                 QString("bell"));
        // The title is optional.
        const auto untitled = ParseManifest(
            Json(With(Minimal(), "contributes",
                      QJsonObject{{"settings",
                                   QJsonObject{{"qml", "qml/Settings.qml"}}}})),
            DIRECTORY);
        QVERIFY2(untitled, qPrintable(Why(untitled)));
    }

    void BadManifestsAreRefused() {
        QFETCH(QByteArray, json);
        QFETCH(QString, error);
        const auto manifest = ParseManifest(json, DIRECTORY);
        QVERIFY(!manifest);
        QVERIFY2(manifest.error().contains(error),
                 qPrintable(manifest.error()));
    }

    void WindowIdIsReservedForTheWindow() {
        const auto refused = ParseManifest(Json(Minimal("window")), DIRECTORY);
        QVERIFY(!refused);
        QVERIFY2(refused.error().contains("\"id\" \"window\" is reserved: "
                                          "the window owns the window.* names"),
                 qPrintable(refused.error()));
        for (const char* id : {"window-tools", "windows"}) {
            const auto manifest =
                ParseManifest(Json(Minimal(QString::fromUtf8(id))), DIRECTORY);
            QVERIFY(manifest);
            QCOMPARE(manifest->Id, QString::fromUtf8(id));
        }
    }

    void RelativeDirectoryIsRefused() {
        const auto manifest = ParseManifest(Json(Minimal()), "plugins/claude");
        QVERIFY(!manifest);
        QVERIFY(manifest.error().contains("not absolute"));
    }

    void LoadReadsPluginJson() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        WriteFile(dir.filePath("plugin.json"), Json(Minimal()));
        const auto manifest = LoadManifest(dir.path());
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QCOMPARE(manifest->Id, QString("claude"));
    }

    void LoadNamesTheFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto missing = LoadManifest(dir.path());
        QVERIFY(!missing);
        QVERIFY2(missing.error().contains(dir.filePath("plugin.json")),
                 qPrintable(missing.error()));

        WriteFile(dir.filePath("plugin.json"), "{");
        const auto broken = LoadManifest(dir.path());
        QVERIFY(!broken);
        QVERIFY2(broken.error().startsWith(dir.filePath("plugin.json")),
                 qPrintable(broken.error()));
    }

    void LoadRefusesAHugeFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        WriteFile(dir.filePath("plugin.json"),
                  QByteArray(2 * 1024 * 1024, ' '));
        const auto manifest = LoadManifest(dir.path());
        QVERIFY(!manifest);
        QVERIFY2(manifest.error().contains("larger than"),
                 qPrintable(manifest.error()));
    }

    // --- where plugins are looked for ------------------------------------

    void SearchPathComesFromTheEnvironment_data() {
        QTest::addColumn<QByteArray>("variable");
        QTest::addColumn<QStringList>("expected");
        const QString config = "/config/plugins";
        QTest::newRow("two")
            << QByteArray("/a:/b/") << QStringList{"/a", "/b", config};
        QTest::newRow("empty entries")
            << QByteArray("::/a::") << QStringList{"/a", config};
        QTest::newRow("relative entries are skipped")
            << QByteArray("rel:/a:./x") << QStringList{"/a", config};
        QTest::newRow("only relative entries act as an unset variable")
            << QByteArray("rel:./x") << QStringList{"/bundled", config};
        QTest::newRow("each directory once")
            << QByteArray("/a:/a/:/config/plugins:/b:/a")
            << QStringList{"/a", config, "/b"};
        // The variable replaces the bundled directory; listing it keeps it.
        QTest::newRow("the bundled directory is not added")
            << QByteArray("/a") << QStringList{"/a", config};
        QTest::newRow("the bundled directory listed by hand")
            << QByteArray("/a:/bundled")
            << QStringList{"/a", "/bundled", config};
    }

    void SearchPathComesFromTheEnvironment() {
        QFETCH(QByteArray, variable);
        QFETCH(QStringList, expected);
        const ScopedEnv path("ROOST_PLUGINS_PATH", variable);
        QCOMPARE(PluginSearchPath("/config", "/bundled"), expected);
    }

    // The same directory named twice is listed once, where it first comes.
    void BuiltInPathListsEachDirectoryOnce() {
        const ScopedEnv path("ROOST_PLUGINS_PATH",
                             QByteArray("/a:/b:/a/:/b/../b:/c:/a"));
        QCOMPARE(BuiltInPluginsPath("/bundled"),
                 (QStringList{"/a", "/b", "/c"}));
    }

    // What the window preloads from: no directory of the user's.
    void BuiltInPathHasNoConfigDirectory() {
        {
            const ScopedEnv path("ROOST_PLUGINS_PATH", QByteArray("/a:/b"));
            QCOMPARE(BuiltInPluginsPath("/bundled"), (QStringList{"/a", "/b"}));
        }
        const ScopedEnv path("ROOST_PLUGINS_PATH", std::nullopt);
        QCOMPARE(BuiltInPluginsPath("/bundled/"), QStringList{"/bundled"});
        QVERIFY(BuiltInPluginsPath(QString()).isEmpty());
    }

    // The user's directory is taken out of the built-in directories, whichever
    // way ROOST_PLUGINS_PATH writes it, so that a plugin in it is the user's
    // and never built-in; the others stay in their order.
    void TheUsersDirectoryIsTakenOutOfTheBuiltInPath() {
        const ScopedEnv path("ROOST_PLUGINS_PATH",
                             QByteArray("/a:/config/plugins/:/b"));
        QStringList builtIn = BuiltInPluginsPath("/bundled");
        QCOMPARE(builtIn, (QStringList{"/a", "/config/plugins", "/b"}));

        QCOMPARE(RemoveUserPluginsDirectory(builtIn, "/config/"),
                 QString("/config/plugins"));
        QCOMPARE(builtIn, (QStringList{"/a", "/b"}));
    }

    // Nothing to take out: the path is as it was, and the answer says so.
    void ABuiltInPathWithoutTheUsersDirectoryIsLeftAlone() {
        QStringList builtIn{"/a", "/config/plugins-other", "/config"};
        QVERIFY(RemoveUserPluginsDirectory(builtIn, "/config").isEmpty());
        QCOMPARE(builtIn,
                 (QStringList{"/a", "/config/plugins-other", "/config"}));

        QStringList none;
        QVERIFY(RemoveUserPluginsDirectory(none, "/config").isEmpty());
        QVERIFY(none.isEmpty());
    }

    void SearchPathStartsWithTheBundledDirectoryWithoutTheVariable_data() {
        QTest::addColumn<std::optional<QByteArray>>("variable");
        QTest::newRow("unset") << std::optional<QByteArray>();
        QTest::newRow("empty") << std::optional<QByteArray>(QByteArray());
    }

    void SearchPathStartsWithTheBundledDirectoryWithoutTheVariable() {
        QFETCH(std::optional<QByteArray>, variable);
        const ScopedEnv path("ROOST_PLUGINS_PATH", variable);
        QCOMPARE(PluginSearchPath("/config", "/bundled/"),
                 (QStringList{"/bundled", "/config/plugins"}));
    }

    void SearchPathWithoutTheVariableAndTheBundledDirectory() {
        const ScopedEnv path("ROOST_PLUGINS_PATH", std::nullopt);
        QCOMPARE(PluginSearchPath("/config", QString()),
                 QStringList{"/config/plugins"});
    }

    void BundledDirectoryIsThatOfThePackage_data() {
        QTest::addColumn<QString>("layout");
        QTest::newRow(".app") << "Resources/roost-plugins";
        QTest::newRow("AppImage") << "lib/roost/plugins";
        QTest::newRow("build tree") << "roost-plugins";
    }

    void BundledDirectoryIsThatOfThePackage() {
        QFETCH(QString, layout);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir root(dir.path());
        QVERIFY(root.mkpath("bin"));
        QVERIFY(root.mkpath(layout));
        QCOMPARE(BundledPluginsDirectory(root.filePath("bin")),
                 QDir::cleanPath(root.filePath(layout)));
    }

    void BundledDirectoryIsTheFirstThatExists() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir root(dir.path());
        const QString applicationDirectory = root.filePath("bin");
        QVERIFY(root.mkpath("bin"));
        QCOMPARE(BundledPluginsDirectory(applicationDirectory), QString());

        QVERIFY(root.mkpath("roost-plugins"));
        QCOMPARE(BundledPluginsDirectory(applicationDirectory),
                 root.filePath("roost-plugins"));
        QVERIFY(root.mkpath("lib/roost/plugins"));
        QCOMPARE(BundledPluginsDirectory(applicationDirectory),
                 root.filePath("lib/roost/plugins"));
        QVERIFY(root.mkpath("Resources/roost-plugins"));
        QCOMPARE(BundledPluginsDirectory(applicationDirectory),
                 root.filePath("Resources/roost-plugins"));
    }

    void BundledDirectoryIsADirectory() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir root(dir.path());
        QVERIFY(root.mkpath("bin"));
        // A file at a candidate path is not a plugins directory; the next
        // candidate is.
        QVERIFY(root.mkpath("Resources"));
        WriteFile(root.filePath("Resources/roost-plugins"), "");
        QVERIFY(root.mkpath("roost-plugins"));
        QCOMPARE(BundledPluginsDirectory(root.filePath("bin")),
                 root.filePath("roost-plugins"));
    }

    // The earlier directory wins a plugin id, so a plugin of the user with
    // the id of a built-in one is not loaded and the user is told.
    void BuiltInPluginBeatsOneOfTheUserWithTheSameId() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir root(dir.path());
        for (const char* path :
             {"bundled/same", "bundled/own", "config/plugins/same",
              "config/plugins/mine"}) {
            QVERIFY(root.mkpath(path));
        }
        WriteFile(root.filePath("bundled/same/plugin.json"),
                  Json(Minimal("same")));
        WriteFile(root.filePath("bundled/own/plugin.json"),
                  Json(Minimal("own")));
        WriteFile(root.filePath("config/plugins/same/plugin.json"),
                  Json(Minimal("same")));
        WriteFile(root.filePath("config/plugins/mine/plugin.json"),
                  Json(Minimal("mine")));

        const ScopedEnv path("ROOST_PLUGINS_PATH", std::nullopt);
        PluginRegistry registry;
        for (const QString& directory : FindPluginDirectories(PluginSearchPath(
                 root.filePath("config"), root.filePath("bundled")))) {
            auto manifest = LoadManifest(directory);
            QVERIFY2(manifest, qPrintable(Why(manifest)));
            registry.Add(*std::move(manifest));
        }
        QStringList ids;
        for (const PluginManifest& plugin : registry.Plugins()) {
            ids.append(plugin.Id);
        }
        QCOMPARE(ids, (QStringList{"own", "same", "mine"}));
        QCOMPARE(registry.Find("same")->Directory,
                 root.filePath("bundled/same"));
        QCOMPARE(registry.Problems().size(), 1);
        QVERIFY2(
            registry.Problems().front().contains(
                "in " + root.filePath("config/plugins/same") + " is ignored"),
            qPrintable(registry.Problems().front()));
    }

    void PluginsAreFoundInOrder() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir root(dir.path());
        for (const char* path : {"first/b", "first/a", "first/Zed",
                                 "first/empty", "second/c", "second/a"}) {
            QVERIFY(root.mkpath(path));
        }
        for (const char* path :
             {"first/b/plugin.json", "first/a/plugin.json",
              "first/Zed/plugin.json", "second/c/plugin.json",
              "second/a/plugin.json"}) {
            WriteFile(root.filePath(path), "{}");
        }
        // A file named like a manifest is not a plugin directory.
        WriteFile(root.filePath("first/plugin.json"), "{}");
        QVERIFY(root.mkpath("first/dir/plugin.json"));

        const QStringList found = FindPluginDirectories(
            {root.filePath("first"), root.filePath("missing"),
             root.filePath("second")});
        // Case first: Z before a.
        QCOMPARE(found, (QStringList{
                            root.filePath("first/Zed"),
                            root.filePath("first/a"),
                            root.filePath("first/b"),
                            root.filePath("second/a"),
                            root.filePath("second/c"),
                        }));
    }

    // --- the registry ----------------------------------------------------

    void PluginsAreFoundById() {
        PluginRegistry registry;
        QVERIFY(registry.Add(Plugin("one", {"one.run"})));
        QVERIFY(registry.Add(Plugin("two", {"two.run"})));
        QCOMPARE(registry.Plugins().size(), size_t{2});
        QCOMPARE(registry.Plugins()[0].Id, QString("one"));
        QVERIFY(registry.Find("two"));
        QCOMPARE(registry.Find("two")->Directory, QString("/plugins/two"));
        QVERIFY(!registry.Find("three"));
        QCOMPARE(registry.CommandOwner("two.run")->Id, QString("two"));
        QVERIFY(!registry.CommandOwner("three.run"));
        QVERIFY(registry.Problems().isEmpty());
    }

    void FirstPluginWithAnIdWins() {
        PluginRegistry registry;
        QVERIFY(registry.Add(Plugin("one", {"one.run"})));
        PluginManifest again = Plugin("one", {"one.other"});
        again.Directory = "/elsewhere/one";
        QVERIFY(!registry.Add(again));
        QCOMPARE(registry.Plugins().size(), size_t{1});
        QCOMPARE(registry.Find("one")->Directory, QString("/plugins/one"));
        // Nothing of the refused plugin is registered.
        QVERIFY(!registry.CommandOwner("one.other"));
        QCOMPARE(registry.Problems().size(), 1);
        QVERIFY2(registry.Problems().front().contains("/elsewhere/one"),
                 qPrintable(registry.Problems().front()));
    }

    void FirstOwnerOfACommandWins() {
        PluginRegistry registry;
        QVERIFY(registry.Add(Plugin("one", {"shared.run", "one.run"})));
        QVERIFY(registry.Add(Plugin("two", {"shared.run", "two.run"})));
        QCOMPARE(registry.CommandOwner("shared.run")->Id, QString("one"));
        QCOMPARE(registry.CommandOwner("two.run")->Id, QString("two"));
        QCOMPARE(registry.Problems(),
                 QStringList{"command shared.run of plugin two is ignored: "
                             "plugin one has it"});
    }

    void CommandDeclaredTwiceIsAProblem() {
        PluginRegistry registry;
        QVERIFY(registry.Add(Plugin("one", {"one.run", "one.run"})));
        QCOMPARE(registry.CommandOwner("one.run")->Id, QString("one"));
        QCOMPARE(registry.Problems(),
                 QStringList{"command one.run of plugin one is ignored: "
                             "plugin one has it"});
    }

    void FirstBindingOfAKeyWins() {
        PluginRegistry registry;
        QVERIFY(registry.Add(Plugin("one", {"one.x"}, {"Ctrl+N"})));
        QVERIFY(registry.Add(Plugin("two", {"two.x"}, {"ctrl+n", "Ctrl+M"})));
        QCOMPARE(registry.KeyOwner("CTRL+N")->Id, QString("one"));
        QCOMPARE(registry.KeyOwner("Ctrl+M")->Id, QString("two"));
        QVERIFY(!registry.KeyOwner("Ctrl+K"));
        QCOMPARE(registry.Problems(),
                 QStringList{"key Ctrl+N of plugin two is ignored: plugin one "
                             "binds it"});
    }

    void KeysAreComparedParsed() {
        PluginRegistry registry;
        QVERIFY(registry.Add(Plugin("one", {"one.x"}, {"Ctrl+Shift+K"})));
        QVERIFY(registry.Add(Plugin("two", {"two.x"}, {"shift+CTRL+k"})));
        QCOMPARE(registry.KeyOwner("Shift+Ctrl+K")->Id, QString("one"));
        QCOMPARE(registry.Problems(),
                 QStringList{"key Ctrl+Shift+K of plugin two is ignored: "
                             "plugin one binds it"});
    }

    void KeyBoundTwiceInOnePluginIsAProblem() {
        PluginRegistry registry;
        QVERIFY(registry.Add(Plugin("one", {"one.x"}, {"Ctrl+N", "ctrl+N"})));
        QCOMPARE(registry.KeyOwner("Ctrl+N")->Id, QString("one"));
        QCOMPARE(registry.Problems(),
                 QStringList{"key Ctrl+N of plugin one is ignored: plugin one "
                             "binds it"});
    }

    void SameKeyInDifferentPanelsBothRegister() {
        PluginRegistry registry;
        PluginManifest one = Plugin("one", {"one.x"});
        one.Keybindings.append({.Command = "one.x",
                                .Key = "J",
                                .Mac = {},
                                .When = "sessions.list"});
        PluginManifest two = Plugin("two", {"two.x"});
        two.Keybindings.append({.Command = "two.x",
                                .Key = "J",
                                .Mac = {},
                                .When = "claude.transcript"});
        PluginManifest three = Plugin("three", {"three.x"}, {"Ctrl+J"});
        QVERIFY(registry.Add(one));
        QVERIFY(registry.Add(two));
        QVERIFY(registry.Add(three));
        QCOMPARE(registry.KeyOwner("j", "sessions.list")->Id, QString("one"));
        QCOMPARE(registry.KeyOwner("J", "claude.transcript")->Id,
                 QString("two"));
        QCOMPARE(registry.KeyOwner("Ctrl+J")->Id, QString("three"));
        QVERIFY(!registry.KeyOwner("J", "other.panel"));
        QVERIFY(registry.Problems().isEmpty());
    }

    void SamePairGoesToTheFirstPlugin() {
        PluginRegistry registry;
        const auto bind = [](const QString& id) {
            PluginManifest plugin = Plugin(id, {id + ".x"});
            plugin.Keybindings.append({.Command = id + ".x",
                                       .Key = "J",
                                       .Mac = {},
                                       .When = "sessions.list"});
            return plugin;
        };
        QVERIFY(registry.Add(bind("one")));
        QVERIFY(registry.Add(bind("two")));
        QCOMPARE(registry.KeyOwner("J", "sessions.list")->Id, QString("one"));
        QCOMPARE(registry.Problems(),
                 QStringList{"key J (when sessions.list) of plugin two is "
                             "ignored: plugin one binds it"});
    }

    // A contribution without Cmd, Ctrl or Alt, other than F1 to F24, and
    // without `when`, would take the text typed into any panel: a problem, the
    // contribution does not act, the rest of the manifest loads.
    void BareKeyWithoutWhenIsAProblem() {
        PluginRegistry registry(EPlatform::Linux);
        PluginManifest plugin = Plugin("one", {"one.x"}, {"J", "Shift+K"});
        plugin.Keybindings.append(
            {.Command = "one.x", .Key = "Ctrl+M", .Mac = {}, .When = {}});
        QVERIFY(registry.Add(plugin));
        QVERIFY(registry.Find("one"));
        QVERIFY(!registry.KeyOwner("J"));
        QVERIFY(!registry.KeyOwner("Shift+K"));
        QCOMPARE(registry.KeyOwner("Ctrl+M")->Id, QString("one"));
        const char* const reason =
            "has no Cmd, Ctrl or Alt: without \"when\" it would take the text "
            "typed into any panel";
        QCOMPARE(registry.Problems(),
                 (QStringList{
                     QStringLiteral("keybinding 0 of plugin one is ignored: J "
                                    "%1")
                         .arg(reason),
                     QStringLiteral("keybinding 1 of plugin one is ignored: "
                                    "Shift+K %1")
                         .arg(reason)}));
        // The problem is also one of the keys.
        QCOMPARE(registry.KeyProblems(), registry.Problems());
    }

    void BareKeyIsFineWithAWhenOrAsAFunctionKey() {
        PluginRegistry registry(EPlatform::Linux);
        PluginManifest plugin =
            Plugin("one", {"one.x"}, {"F5", "f24", "Alt+J"});
        plugin.Keybindings.append({.Command = "one.x",
                                   .Key = "J",
                                   .Mac = {},
                                   .When = "sessions.list"});
        // F25 is not a function key: it does not even parse.
        plugin.Keybindings.append(
            {.Command = "one.x", .Key = "F25", .Mac = {}, .When = {}});
        QVERIFY(registry.Add(plugin));
        QVERIFY(registry.KeyOwner("F5"));
        QVERIFY(registry.KeyOwner("F24"));
        QVERIFY(registry.KeyOwner("Alt+J"));
        QVERIFY(registry.KeyOwner("J", "sessions.list"));
        QCOMPARE(registry.Problems().size(), 1);
        QVERIFY2(registry.Problems()[0].contains("unknown key name \"F25\""),
                 qPrintable(registry.Problems()[0]));
    }

    void BareMacKeyIsAProblemOnMacOnly() {
        PluginManifest plugin = Plugin("one", {"one.x"});
        plugin.Keybindings.append(
            {.Command = "one.x", .Key = std::nullopt, .Mac = "J", .When = {}});
        PluginRegistry mac(EPlatform::Mac);
        QVERIFY(mac.Add(plugin));
        QCOMPARE(mac.Problems().size(), 1);
        // For the other platform, so no concern of this one.
        PluginRegistry linux(EPlatform::Linux);
        QVERIFY(linux.Add(plugin));
        QVERIFY(linux.Problems().isEmpty());
    }

    void MacReplacesKeyOnMacOnly() {
        PluginManifest plugin = Plugin("one", {"one.x"});
        plugin.Keybindings.append({.Command = "one.x",
                                   .Key = "Ctrl+Shift+N",
                                   .Mac = "Cmd+N",
                                   .When = {}});
        plugin.Keybindings.append({.Command = "one.x",
                                   .Key = std::nullopt,
                                   .Mac = "Cmd+W",
                                   .When = {}});

        PluginRegistry mac(EPlatform::Mac);
        QVERIFY(mac.Add(plugin));
        QCOMPARE(mac.KeyOwner("Cmd+N")->Id, QString("one"));
        QCOMPARE(mac.KeyOwner("Cmd+W")->Id, QString("one"));
        QVERIFY(!mac.KeyOwner("Ctrl+Shift+N"));
        QVERIFY(mac.Problems().isEmpty());

        PluginRegistry linux(EPlatform::Linux);
        QVERIFY(linux.Add(plugin));
        QCOMPARE(linux.KeyOwner("Ctrl+Shift+N")->Id, QString("one"));
        // Only `mac`: not for this platform, and not a problem.
        QVERIFY(!linux.KeyOwner("Cmd+W"));
        QVERIFY(linux.Problems().isEmpty());
    }

    void UnparsableKeyIsAProblemAndTheRestLoads() {
        PluginRegistry registry(EPlatform::Linux);
        PluginManifest plugin = Plugin("one", {"one.x"}, {"Ctrl+N"});
        plugin.Keybindings.append(
            {.Command = "one.x", .Key = "Ctrl+Nope", .Mac = {}, .When = {}});
        plugin.Keybindings.append(
            {.Command = "one.x", .Key = "Cmd+K", .Mac = {}, .When = {}});
        plugin.Keybindings.append(
            {.Command = "one.x", .Key = " ", .Mac = {}, .When = {}});
        plugin.Keybindings.append(
            {.Command = "one.x", .Key = "Ctrl+M", .Mac = {}, .When = {}});
        QVERIFY(registry.Add(plugin));
        QVERIFY(registry.Find("one"));
        QCOMPARE(registry.KeyOwner("Ctrl+N")->Id, QString("one"));
        QCOMPARE(registry.KeyOwner("Ctrl+M")->Id, QString("one"));
        QCOMPARE(registry.Problems().size(), 3);
        QCOMPARE(registry.Problems()[0],
                 QString("keybinding 1 of plugin one is ignored: \"key\": "
                         "unknown key name \"Nope\" in \"Ctrl+Nope\""));
        QVERIFY2(registry.Problems()[1].startsWith(
                     "keybinding 2 of plugin one is ignored: \"key\": Cmd "
                     "works on macOS only"),
                 qPrintable(registry.Problems()[1]));
        QCOMPARE(registry.Problems()[2],
                 QString("keybinding 3 of plugin one is ignored: \"key\": "
                         "the key is empty"));
    }

    void ManifestWithMacAndWhenIsReadAndRegistered() {
        const QByteArray json = R"({
          "id": "one", "version": "0.1.0", "api": "0",
          "contributes": {
            "commands": [{ "id": "one.x", "title": "X" }],
            "keybindings": [
              { "command": "one.x", "key": "Ctrl+Shift+N", "mac": "Cmd+N" },
              { "command": "one.x", "key": "J", "when": "sessions.list" },
              { "command": "one.x", "key": "Cmd+Oops" },
              { "command": "one.x", "mac": "Cmd+W" }
            ]
          }
        })";
        const auto manifest = ParseManifest(json, "/plugins/one");
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QCOMPARE(manifest->Keybindings.size(), 4);
        QCOMPARE(manifest->Keybindings[0].Key.value_or(QString()),
                 QString("Ctrl+Shift+N"));
        QCOMPARE(manifest->Keybindings[0].Mac.value_or(QString()),
                 QString("Cmd+N"));
        QVERIFY(manifest->Keybindings[0].When.isEmpty());
        QCOMPARE(manifest->Keybindings[1].When, QString("sessions.list"));
        QVERIFY(!manifest->Keybindings[1].Mac);
        QVERIFY(!manifest->Keybindings[3].Key);
        QCOMPARE(manifest->Keybindings[3].Mac.value_or(QString()),
                 QString("Cmd+W"));

        PluginRegistry registry(EPlatform::Mac);
        QVERIFY(registry.Add(*manifest));
        QCOMPARE(registry.KeyOwner("Cmd+N")->Id, QString("one"));
        QCOMPARE(registry.KeyOwner("J", "sessions.list")->Id, QString("one"));
        QCOMPARE(registry.KeyOwner("Cmd+W")->Id, QString("one"));
        QCOMPARE(registry.Problems().size(), 1);
        QVERIFY(registry.Problems().front().startsWith(
            "keybinding 2 of plugin one is ignored:"));
    }

    // `repeat` is the plugin's wish that a held key runs the command again:
    // read from the manifest and carried to the contribution of the registry.
    void RepeatOfAKeybindingReachesTheContribution() {
        const QByteArray json = R"({
          "id": "one", "version": "0.1.0", "api": "0",
          "contributes": {
            "commands": [{ "id": "one.x", "title": "X" }],
            "keybindings": [
              { "command": "one.x", "key": "Ctrl+Shift+N", "repeat": true },
              { "command": "one.x", "key": "Ctrl+Shift+M" }
            ]
          }
        })";
        const auto manifest = ParseManifest(json, "/plugins/one");
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        QVERIFY(manifest->Keybindings[0].Repeat);
        QVERIFY(!manifest->Keybindings[1].Repeat);
        PluginRegistry registry(EPlatform::Linux);
        QVERIFY(registry.Add(*manifest));
        QCOMPARE(registry.KeyContributions().size(), 2);
        QVERIFY(registry.KeyContributions()[0].Repeat);
        QVERIFY(!registry.KeyContributions()[1].Repeat);
    }

    void KeyOfALostCommandIsIgnored() {
        PluginRegistry registry;
        QVERIFY(registry.Add(Plugin("one", {"shared.run"})));
        PluginManifest two = Plugin("two", {"shared.run"});
        two.Keybindings.append(
            {.Command = "shared.run", .Key = "Ctrl+Q", .Mac = {}, .When = {}});
        QVERIFY(registry.Add(two));
        // Ctrl+Q would run plugin one's command.
        QVERIFY(!registry.KeyOwner("Ctrl+Q"));
        QCOMPARE(registry.Problems(),
                 (QStringList{
                     "command shared.run of plugin two is ignored: plugin one "
                     "has it",
                     "key Ctrl+Q of plugin two is ignored: its command "
                     "shared.run belongs to plugin one",
                 }));
    }

    // A key on an internal command does not act; the command stays in the
    // list for `commands.run` and for the window to hide.
    void KeyOfAnInternalCommandIsIgnored() {
        const QJsonObject contributes{
            {"commands",
             QJsonArray{QJsonObject{
                 {"id", "a.send"}, {"title", "Send"}, {"internal", true}}}},
            {"keybindings", QJsonArray{QJsonObject{{"command", "a.send"},
                                                   {"key", "Ctrl+J"}}}}};
        const auto a = ParseManifest(
            Json(With(Minimal("a"), "contributes", contributes)), "/plugins/a");
        QVERIFY2(a, qPrintable(Why(a)));
        PluginRegistry registry(EPlatform::Linux);
        QVERIFY(registry.Add(*a));
        QVERIFY(registry.IsInternalCommand("a.send"));
        QVERIFY(!registry.IsInternalCommand("a.nothing"));
        QVERIFY(!registry.KeyOwner("Ctrl+J"));
        QCOMPARE(registry.Problems(),
                 QStringList{"key Ctrl+J of plugin a is ignored: its command "
                             "a.send is internal"});
        const QJsonObject listed = registry.ListEntry(registry.Plugins()[0])
                                       .value("contributes")
                                       .toObject();
        QCOMPARE(listed.value("commands").toArray().size(), 1);
        QCOMPARE(
            listed.value("commands").toArray()[0].toObject().value("internal"),
            QJsonValue(true));
        QVERIFY(listed.value("keybindings").toArray().isEmpty());
    }

    // The registry keeps the first declaration of an id: a later internal
    // one is dropped, so the command is not internal and its key acts.
    void OnlyTheFirstDeclarationDecidesInternal() {
        const QJsonObject contributes{
            {"commands", QJsonArray{QJsonObject{{"id", "a.x"}, {"title", "X"}},
                                    QJsonObject{{"id", "a.x"},
                                                {"title", "X again"},
                                                {"internal", true}}}},
            {"keybindings",
             QJsonArray{QJsonObject{{"command", "a.x"}, {"key", "Ctrl+J"}}}}};
        const auto a = ParseManifest(
            Json(With(Minimal("a"), "contributes", contributes)), "/plugins/a");
        QVERIFY2(a, qPrintable(Why(a)));
        PluginRegistry registry(EPlatform::Linux);
        QVERIFY(registry.Add(*a));
        QVERIFY(!registry.IsInternalCommand("a.x"));
        QVERIFY(registry.KeyOwner("Ctrl+J"));
        QCOMPARE(registry.Problems(),
                 QStringList{"command a.x of plugin a is ignored: plugin a "
                             "has it"});
    }

    // An internal command is in no menu: a bad `menu` is not a problem.
    void BadMenuOfAnInternalCommandIsNotAProblem() {
        const QJsonObject contributes{
            {"commands", QJsonArray{QJsonObject{{"id", "a.send"},
                                                {"title", "Send"},
                                                {"internal", true},
                                                {"menu", "Chat"}}}}};
        const auto a = ParseManifest(
            Json(With(Minimal("a"), "contributes", contributes)), "/plugins/a");
        QVERIFY2(a, qPrintable(Why(a)));
        PluginRegistry registry(EPlatform::Linux);
        QVERIFY(registry.Add(*a));
        QVERIFY(registry.Problems().isEmpty());
    }

    void KeyOfAnUndeclaredCommandIsIgnored() {
        PluginRegistry registry;
        QVERIFY(registry.Add(Plugin("one", {"one.run"})));
        QVERIFY(registry.Add(Plugin("two", {}, {"Ctrl+Q"})));
        QVERIFY(!registry.KeyOwner("Ctrl+Q"));
        QCOMPARE(registry.Problems(),
                 QStringList{"key Ctrl+Q of plugin two is ignored: the plugin "
                             "has no command two.x"});
    }

    void FirstOwnerOfAnAgentWins() {
        PluginRegistry registry;
        PluginManifest one = Plugin("one", {});
        one.Agents = {{.Id = "claude", .Capabilities = {}},
                      {.Id = "one", .Capabilities = {}}};
        PluginManifest two = Plugin("two", {});
        two.Agents = {{.Id = "claude", .Capabilities = {}},
                      {.Id = "two", .Capabilities = {}}};
        QVERIFY(registry.Add(one));
        QVERIFY(registry.Add(two));
        QCOMPARE(registry.AgentOwner("claude")->Id, QString("one"));
        QCOMPARE(registry.AgentOwner("two")->Id, QString("two"));
        QVERIFY(!registry.AgentOwner("codex"));
        QCOMPARE(registry.Problems(),
                 QStringList{"agent claude of plugin two is ignored: plugin "
                             "one serves it"});
    }

    void AgentDeclaredTwiceIsAProblem() {
        PluginRegistry registry;
        PluginManifest one = Plugin("one", {});
        one.Agents = {{.Id = "claude", .Capabilities = {}},
                      {.Id = "claude", .Capabilities = {}}};
        QVERIFY(registry.Add(one));
        QCOMPARE(registry.AgentOwner("claude")->Id, QString("one"));
        QCOMPARE(registry.Problems(),
                 QStringList{"agent claude of plugin one is ignored: plugin "
                             "one serves it"});
    }

    void ARefusedPluginServesNoAgent() {
        PluginRegistry registry;
        QVERIFY(registry.Add(Plugin("one", {})));
        PluginManifest again = Plugin("one", {});
        again.Agents = {{.Id = "claude", .Capabilities = {}}};
        QVERIFY(!registry.Add(again));
        QVERIFY(!registry.AgentOwner("claude"));
    }

    void TheListEntryHasOnlyWhatTheRegistryKept() {
        const QJsonObject aContributes{
            {"commands",
             QJsonArray{QJsonObject{{"id", "a.run"}, {"title", "Run"}}}},
            {"keybindings",
             QJsonArray{QJsonObject{{"command", "a.run"}, {"key", "Ctrl+J"}}}},
            {"settings", "qml/Settings.qml"}};
        // B declares the id of A's command, binds a key to it, binds a key
        // that A binds (for its own command), and has a command and a key of
        // its own. Only the first two are dropped from B's entry.
        const QJsonObject bContributes{
            {"commands",
             QJsonArray{QJsonObject{{"id", "a.run"}, {"title", "Taken"}},
                        QJsonObject{{"id", "b.run"}, {"title", "Mine"}}}},
            {"keybindings",
             QJsonArray{QJsonObject{{"command", "a.run"}, {"key", "Ctrl+K"}},
                        QJsonObject{{"command", "b.run"}, {"key", "Ctrl+J"}},
                        QJsonObject{{"command", "b.run"}, {"key", "Ctrl+M"}}}},
            {"panels", QJsonArray{QJsonObject{{"id", "b.panel"}}}}};
        const auto a =
            ParseManifest(Json(With(Minimal("a"), "contributes", aContributes)),
                          "/plugins/a");
        const auto b =
            ParseManifest(Json(With(Minimal("b"), "contributes", bContributes)),
                          "/plugins/b");
        QVERIFY2(a, qPrintable(Why(a)));
        QVERIFY2(b, qPrintable(Why(b)));
        PluginRegistry registry(EPlatform::Linux);
        QVERIFY(registry.Add(*a));
        QVERIFY(registry.Add(*b));
        QCOMPARE(registry.Problems().size(), 3);

        // A lost nothing: its entry is the one without a registry.
        QCOMPARE(registry.ListEntry(registry.Plugins()[0]),
                 PluginListEntry(registry.Plugins()[0]));

        const QJsonObject contributes =
            registry.ListEntry(registry.Plugins()[1])
                .value("contributes")
                .toObject();
        const QJsonArray commands{
            QJsonObject{{"id", "b.run"}, {"title", "Mine"}}};
        QCOMPARE(contributes.value("commands").toArray(), commands);
        // The key that A binds stays: the window explains that itself.
        const QJsonArray keys{
            QJsonObject{{"command", "b.run"}, {"key", "Ctrl+J"}},
            QJsonObject{{"command", "b.run"}, {"key", "Ctrl+M"}}};
        QCOMPARE(contributes.value("keybindings").toArray(), keys);
        // The rest is as written.
        QCOMPARE(contributes.value("panels"), bContributes.value("panels"));
        QCOMPARE(contributes.size(), bContributes.size());
    }

    void TheListEntryDoesNotAddWhatTheManifestDoesNotDeclare() {
        const auto manifest =
            ParseManifest(Json(With(Minimal("a"), "contributes",
                                    QJsonObject{{"panels", QJsonArray{}}})),
                          "/plugins/a");
        QVERIFY2(manifest, qPrintable(Why(manifest)));
        PluginRegistry registry;
        QVERIFY(registry.Add(*manifest));
        const QJsonObject contributes =
            registry.ListEntry(registry.Plugins()[0])
                .value("contributes")
                .toObject();
        QVERIFY(!contributes.contains("commands"));
        QVERIFY(!contributes.contains("keybindings"));
    }

    void ProblemsKeepTheirOrder() {
        PluginRegistry registry;
        registry.AddProblem("broken manifest");
        QVERIFY(registry.Add(Plugin("one", {})));
        QVERIFY(!registry.Add(Plugin("one", {})));
        QCOMPARE(registry.Problems().size(), 2);
        QCOMPARE(registry.Problems().front(), QString("broken manifest"));
    }
};

QTEST_GUILESS_MAIN(ManifestTest)
#include "manifest_test.moc"
