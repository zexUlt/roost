// The loader of native libraries of the window and the handshake
// (src/sdk_host): real dlopen of the plugins of tests/sdk_host/fixtures, laid
// out as roost_add_plugin does. Each refusal has its message; the log of the
// plugin reaches roost.plugin.<id>.

#include <QDir>
#include <QFileInfo>
#include <QList>
#include <QString>
#include <QTest>
#include <QtLogging>

#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include "sdk_host/native_library.hpp"
#include "sdk_host/plugin_host.hpp"

using roost::sdk_host::NativeLibrary;
using roost::sdk_host::NativeSpec;
using roost::sdk_host::PluginHost;

namespace {

const QString SDK = QStringLiteral("%1.%2")
                        .arg(ROOST_SDK_VERSION_MAJOR)
                        .arg(ROOST_SDK_VERSION_MINOR);

#ifdef Q_OS_MACOS
const QString SUFFIX = QStringLiteral(".dylib");
#else
const QString SUFFIX = QStringLiteral(".so");
#endif

struct LogLine {
    QtMsgType Type;
    QString Category;
    QString Text;
};

// Every message of the log of a plugin, in order: the test reads them to see
// what a plugin said. Messages of other categories go on to the previous
// handler (the one of QTest).
QList<LogLine> LINES;
QtMessageHandler PREVIOUS_HANDLER = nullptr;

void Capture(QtMsgType type, const QMessageLogContext& context,
             const QString& message) {
    if (context.category != nullptr &&
        QByteArrayView(context.category).startsWith("roost.plugin.")) {
        LINES.append({type, QString::fromUtf8(context.category), message});
        return;
    }
    PREVIOUS_HANDLER(type, context, message);
}

QString PluginDirectory(const QString& id) {
    return QDir(QStringLiteral(SDK_HOST_FIXTURES_DIR)).filePath(id);
}

NativeSpec SpecOf(const QString& id) {
    return {.Library = QStringLiteral("lib/lib") + id, .Sdk = SDK, .Qt = {}};
}

std::expected<NativeLibrary, QString> OpenFixture(const QString& id) {
    return NativeLibrary::Open(id, PluginDirectory(id), SpecOf(id));
}

QString CanonicalPath(const QString& id) {
    return QFileInfo(PluginDirectory(id) + QStringLiteral("/lib/lib") + id +
                     SUFFIX)
        .canonicalFilePath();
}

// The error to show when an expected value is missing. QVERIFY2 computes its
// message before the check, so it must not call error() on a value.
template <typename TExpected>
QString Why(const TExpected& expected) {
    return expected ? QString() : expected.error();
}

QStringList TextsOf(const QString& category) {
    QStringList texts;
    for (const LogLine& line : LINES) {
        if (line.Category == category) {
            texts.append(line.Text);
        }
    }
    return texts;
}

// The number n of "init <id> #n".
int InitCountOf(const QString& category, const QString& id) {
    const QString prefix = QStringLiteral("init %1 #").arg(id);
    int count = 0;
    for (const QString& text : TextsOf(category)) {
        if (text.startsWith(prefix)) {
            count = text.mid(prefix.size()).toInt();
        }
    }
    return count;
}

}  // namespace

class NativeLibraryTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { PREVIOUS_HANDLER = qInstallMessageHandler(Capture); }
    void cleanupTestCase() { qInstallMessageHandler(PREVIOUS_HANDLER); }
    void init() { LINES.clear(); }

    void OpenAnswersTheQueryOfTheLibrary() {
        auto library = OpenFixture("ok");
        QVERIFY2(library.has_value(), qPrintable(Why(library)));
        QCOMPARE(QString::fromUtf8(library->Info().id), QStringLiteral("ok"));
        QCOMPARE(library->Info().sdk_major, uint32_t{ROOST_SDK_VERSION_MAJOR});
        QCOMPARE(library->Info().sdk_minor, uint32_t{ROOST_SDK_VERSION_MINOR});
        QVERIFY(!library->IsInitialized());
        // Open does not call init.
        QVERIFY(LINES.isEmpty());
    }

    void InitAndShutdownLogToTheCategoryOfThePlugin() {
        auto library = OpenFixture("ok");
        QVERIFY2(library.has_value(), qPrintable(Why(library)));
        PluginHost host("ok");
        QCOMPARE(host.Table().struct_size, sizeof(roost_host));
        QCOMPARE(host.Table().sdk_minor, uint32_t{ROOST_SDK_VERSION_MINOR});

        const auto init = library->Init(host.Table());
        QVERIFY2(init.has_value(), qPrintable(Why(init)));
        QVERIFY(library->IsInitialized());
        const int count = InitCountOf("roost.plugin.ok", "ok");
        QVERIFY(count >= 1);
        QCOMPARE(LINES.size(), 1);
        QCOMPARE(LINES.at(0).Type, QtInfoMsg);

        library->Shutdown();
        QVERIFY(!library->IsInitialized());
        QCOMPARE(TextsOf("roost.plugin.ok"),
                 (QStringList{QStringLiteral("init ok #%1").arg(count),
                              QStringLiteral("shutdown ok")}));
    }

    void TwoLibrariesWithTheSameExportedNamesKeepApart() {
        auto first = OpenFixture("ok");
        auto second = OpenFixture("twin");
        QVERIFY2(first.has_value(), qPrintable(Why(first)));
        QVERIFY2(second.has_value(), qPrintable(Why(second)));
        QCOMPARE(QString::fromUtf8(first->Info().id), QStringLiteral("ok"));
        QCOMPARE(QString::fromUtf8(second->Info().id), QStringLiteral("twin"));
        QVERIFY(&first->Info() != &second->Info());

        PluginHost firstHost("ok");
        PluginHost secondHost("twin");
        QVERIFY(first->Init(firstHost.Table()).has_value());
        QVERIFY(second->Init(secondHost.Table()).has_value());
        // Each plugin asks its own query for its id and logs to its own table:
        // with the symbols of one bound to the other, an id would be wrong.
        QVERIFY(InitCountOf("roost.plugin.ok", "ok") >= 1);
        QVERIFY(InitCountOf("roost.plugin.twin", "twin") >= 1);
        QCOMPARE(TextsOf("roost.plugin.ok").size(), 1);
        QCOMPARE(TextsOf("roost.plugin.twin").size(), 1);
        second->Shutdown();
        first->Shutdown();
        QCOMPARE(TextsOf("roost.plugin.twin").last(),
                 QStringLiteral("shutdown twin"));
        QCOMPARE(TextsOf("roost.plugin.ok").last(),
                 QStringLiteral("shutdown ok"));
    }

    void OpenAgainAfterShutdownCallsInitOnTheSameImage() {
        auto first = OpenFixture("ok");
        QVERIFY2(first.has_value(), qPrintable(Why(first)));
        PluginHost host("ok");
        QVERIFY(first->Init(host.Table()).has_value());
        const int count = InitCountOf("roost.plugin.ok", "ok");
        first->Shutdown();

        auto again = OpenFixture("ok");
        QVERIFY2(again.has_value(), qPrintable(Why(again)));
        // The same image: the answer of query is the same storage, and the
        // counter of the library goes on.
        QCOMPARE(&again->Info(), &first->Info());
        QVERIFY(again->Init(host.Table()).has_value());
        QCOMPARE(InitCountOf("roost.plugin.ok", "ok"), count + 1);
        again->Shutdown();
        // The handle that was shut down can start again too.
        QVERIFY(first->Init(host.Table()).has_value());
        QCOMPARE(InitCountOf("roost.plugin.ok", "ok"), count + 2);
        first->Shutdown();
    }

    void InitTwiceInARowIsRefused() {
        auto library = OpenFixture("ok");
        QVERIFY2(library.has_value(), qPrintable(Why(library)));
        PluginHost host("ok");
        QVERIFY(library->Init(host.Table()).has_value());
        const auto second = library->Init(host.Table());
        QVERIFY(!second.has_value());
        QCOMPARE(second.error(), QStringLiteral("init was already called"));
        library->Shutdown();
    }

    void InitThatReturnsNonZeroIsARefusalAndShutdownDoesNothing() {
        auto library = OpenFixture("init_fails");
        QVERIFY2(library.has_value(), qPrintable(Why(library)));
        PluginHost host("init_fails");
        const auto init = library->Init(host.Table());
        QVERIFY(!init.has_value());
        QCOMPARE(init.error(), QStringLiteral("init returned 3"));
        QVERIFY(!library->IsInitialized());
        library->Shutdown();
        // The plugin logged in init; its shutdown, which would log too, did not
        // run.
        QCOMPARE(TextsOf("roost.plugin.init_fails"),
                 (QStringList{QStringLiteral("init refuses")}));
    }

    void OpenRefusesWithAMessage_data() {
        QTest::addColumn<QString>("id");
        QTest::addColumn<QString>("library");
        QTest::addColumn<QString>("sdk");
        QTest::addColumn<QString>("qt");
        QTest::addColumn<QString>("message");
        QTest::addColumn<QStringList>("parts");

        const QString none;
        const QString canonical = CanonicalPath("no_query");
        QTest::newRow("no query")
            << "no_query" << "lib/libno_query" << SDK << none << none
            << QStringList{QStringLiteral("plugin no_query: %1 does not "
                                          "export roost_plugin_query: ")
                               .arg(canonical)};
        QTest::newRow("another id")
            << "other_id" << "lib/libother_id" << SDK << none
            << QStringLiteral(
                   "plugin other_id: the library says its id is "
                   "\"somebody_else\", the manifest says "
                   "\"other_id\"")
            << QStringList{};
        QTest::newRow("another minor of the SDK")
            << "other_minor" << "lib/libother_minor" << SDK << none
            << QStringLiteral(
                   "plugin other_minor: the library is built with "
                   "SDK %1.%2, the manifest says %3")
                   .arg(ROOST_SDK_VERSION_MAJOR)
                   .arg(ROOST_SDK_VERSION_MINOR + 1)
                   .arg(SDK)
            << QStringList{};
        QTest::newRow("the manifest names another SDK")
            << "ok" << "lib/libok" << QStringLiteral("0.9") << none
            << QStringLiteral(
                   "plugin ok: the library is built with SDK "
                   "%1, the manifest says 0.9")
                   .arg(SDK)
            << QStringList{};
        QTest::newRow("a Qt the manifest does not name")
            << "qt68" << "lib/libqt68" << SDK << none
            << QStringLiteral(
                   "plugin qt68: the library links Qt 6.8, the "
                   "manifest says native.qt \"\"")
            << QStringList{};
        QTest::newRow("another Qt than the manifest")
            << "qt68" << "lib/libqt68" << SDK << QStringLiteral("6.7")
            << QStringLiteral(
                   "plugin qt68: the library links Qt 6.8, the "
                   "manifest says native.qt \"6.7\"")
            << QStringList{};
        QTest::newRow("an answer too small for the id")
            << "tiny_info" << "lib/libtiny_info" << SDK << none
            << QStringLiteral(
                   "plugin tiny_info: struct_size 8 of the answer "
                   "of query is too small for the id")
            << QStringList{};
        QTest::newRow("an answer that lacks fields of 0.1")
            << "old_info" << "lib/libold_info" << SDK << none
            << QStringLiteral(
                   "plugin old_info: struct_size %1 of the answer "
                   "of query does not cover the fields of SDK "
                   "0.1 (%2)")
                   .arg(offsetof(roost_plugin_info, qt_version))
                   .arg(sizeof(roost_plugin_info))
            << QStringList{};
        QTest::newRow("an unknown encoding")
            << "bad_encoding" << "lib/libbad_encoding" << SDK << none
            << QStringLiteral(
                   "plugin bad_encoding: the library declares "
                   "encoding 2, which this roost does not know")
            << QStringList{};
        QTest::newRow("a missing dependency")
            << "missing_dep" << "lib/libmissing_dep" << SDK << none << none
            << QStringList{QStringLiteral("plugin missing_dep: cannot load "
                                          "%1: ")
                               .arg(CanonicalPath("missing_dep")),
                           QStringLiteral("roost_sdk_host_missing_dependency")};
        QTest::newRow("no such file")
            << "ok" << "lib/libgone" << SDK << none
            << QStringLiteral("plugin ok: native library %1 does not exist")
                   .arg(PluginDirectory("ok") + "/lib/libgone" + SUFFIX)
            << QStringList{};
        QTest::newRow("a library outside the directory")
            << "ok" << "../twin/lib/libtwin" << SDK << none
            << QStringLiteral(
                   "plugin ok: native library "
                   "\"../twin/lib/libtwin\" "
                   "is not a path inside the plugin directory")
            << QStringList{};
        QTest::newRow("an absolute library")
            << "ok" << CanonicalPath("ok").chopped(SUFFIX.size()) << SDK << none
            << QStringLiteral(
                   "plugin ok: native library \"%1\" is not a path "
                   "inside the plugin directory")
                   .arg(CanonicalPath("ok").chopped(SUFFIX.size()))
            << QStringList{};
        QTest::newRow("no library")
            << "ok" << none << SDK << none
            << QStringLiteral(
                   "plugin ok: native library \"\" is not a path "
                   "inside the plugin directory")
            << QStringList{};
        QTest::newRow("an SDK that is not a version")
            << "ok" << "lib/libok" << QStringLiteral("0.1.2") << none
            << QStringLiteral(
                   "plugin ok: native.sdk \"0.1.2\" is not an SDK "
                   "version")
            << QStringList{};
    }

    void OpenRefusesWithAMessage() {
        QFETCH(QString, id);
        QFETCH(QString, library);
        QFETCH(QString, sdk);
        QFETCH(QString, qt);
        QFETCH(QString, message);
        QFETCH(QStringList, parts);

        const auto opened =
            NativeLibrary::Open(id, PluginDirectory(id),
                                {.Library = library, .Sdk = sdk, .Qt = qt});
        QVERIFY(!opened.has_value());
        if (!message.isEmpty()) {
            QCOMPARE(opened.error(), message);
        }
        for (const QString& part : parts) {
            QVERIFY2(opened.error().contains(part),
                     qPrintable(opened.error() + " lacks " + part));
        }
        // The refusal of the dlopen has the text of the loader after the
        // path.
        if (id == "missing_dep" || id == "no_query") {
            QVERIFY(opened.error().size() > parts.first().size());
        }
    }

    void ALibraryThatLinksQtOpensWhenTheManifestNamesIt() {
        auto library = NativeLibrary::Open(
            "qt68", PluginDirectory("qt68"),
            {.Library = "lib/libqt68", .Sdk = SDK, .Qt = "6.8"});
        QVERIFY2(library.has_value(), qPrintable(Why(library)));
        QCOMPARE(QString::fromUtf8(library->Info().qt_version),
                 QStringLiteral("6.8"));
    }

    void ALibraryThatLinksNoQtOpensWhateverTheManifestSaysOfQt() {
        auto library = NativeLibrary::Open(
            "ok", PluginDirectory("ok"),
            {.Library = "lib/libok", .Sdk = SDK, .Qt = "6.8"});
        QVERIFY2(library.has_value(), qPrintable(Why(library)));
    }

    void FunctionsOfTheHostThatAreNotWiredAnswerNotImplemented() {
        PluginHost host("stub");
        const roost_host& table = host.Table();
        QVERIFY(ROOST_HAS_FIELD(&table, roost_host, log));

        QCOMPARE(
            table.call(&table, "sessions.list", nullptr, 0, nullptr, nullptr),
            uint64_t{0});
        QCOMPARE(table.subscribe(&table, "*", nullptr, nullptr), uint64_t{0});
        table.unsubscribe(&table, 1);
        QVERIFY(table.publish(&table, "name", nullptr, 0) != 0);
        QVERIFY(table.post_to_gui(&table, nullptr, nullptr) != 0);
        QCOMPARE(TextsOf("roost.plugin.stub"),
                 (QStringList{"call is not implemented yet",
                              "subscribe is not implemented yet",
                              "unsubscribe is not implemented yet",
                              "publish is not implemented yet",
                              "post_to_gui is not implemented yet"}));
        for (const LogLine& line : LINES) {
            QCOMPARE(line.Type, QtWarningMsg);
        }
    }

    void LogMapsLevelsAndTakesTheLengthOfTheMessage() {
        PluginHost host("levels");
        const roost_host& table = host.Table();
        // Not NUL-terminated at the size.
        table.log(&table, ROOST_LOG_INFO, "kept-and-dropped", 4);
        table.log(&table, ROOST_LOG_WARNING, "w", 1);
        table.log(&table, ROOST_LOG_ERROR, "e", 1);
        table.log(&table, 99, "unknown", 7);
        table.log(&table, ROOST_LOG_INFO, nullptr, 0);
        // Debug is off by default in the category of a plugin.
        table.log(&table, ROOST_LOG_DEBUG, "d", 1);
        QCOMPARE(LINES.size(), 5);
        QCOMPARE(LINES.at(0).Text, QStringLiteral("kept"));
        QCOMPARE(LINES.at(0).Type, QtInfoMsg);
        QCOMPARE(LINES.at(1).Type, QtWarningMsg);
        QCOMPARE(LINES.at(2).Type, QtCriticalMsg);
        QCOMPARE(LINES.at(3).Type, QtWarningMsg);
        QCOMPARE(LINES.at(3).Text, QStringLiteral("unknown"));
        QCOMPARE(LINES.at(4).Text, QString());
        for (const LogLine& line : LINES) {
            QCOMPARE(line.Category, QStringLiteral("roost.plugin.levels"));
        }
    }
};

QTEST_GUILESS_MAIN(NativeLibraryTest)
#include "native_library_test.moc"
