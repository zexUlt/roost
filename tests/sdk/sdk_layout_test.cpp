// The C ABI of roost/plugin.h: the layout of its structs against the file that
// pins it (tests/fixtures/sdk/layout-0.1.txt), and a plugin written with
// ROOST_PLUGIN, loaded as roost loads one.
//
// A change of the layout is an ABI break. The fixture of a version never
// changes: a new SDK version adds its own file.

#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include <QFile>
#include <QHash>
#include <QLibrary>
#include <QProcess>
#include <QStringList>
#include <QTest>

namespace {

// "roost_host.log offset=48 size=8" becomes {"roost_host.log", "offset=48
// size=8"}.
QHash<QString, QString> ParseFacts(const QString& text) {
    QHash<QString, QString> facts;
    for (const QString& line : text.split('\n', Qt::SkipEmptyParts)) {
        const qsizetype space = line.indexOf(' ');
        facts.insert(line.left(space), line.mid(space + 1));
    }
    return facts;
}

QString ReadFixture() {
    QFile file(QStringLiteral(LAYOUT_FIXTURE_PATH));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    return QString::fromUtf8(file.readAll());
}

// What the C compiler says about the header, from layout.c.
QString ReadLayout() {
    QProcess process;
    process.start(QStringLiteral(LAYOUT_PROGRAM_PATH), {});
    if (!process.waitForFinished(30000) ||
        process.exitStatus() != QProcess::NormalExit ||
        process.exitCode() != 0) {
        return {};
    }
    return QString::fromUtf8(process.readAllStandardOutput());
}

// A host that records what the plugin did. The table is the first member, so
// the pointer the plugin passes back identifies the recorder.
struct RecordingHost {
    roost_host Table{};
    mutable QStringList Lines;
};

void RecordLog(const roost_host* host, int32_t level, const char* message,
               size_t messageSize) {
    const auto* recorder =
        static_cast<const RecordingHost*>(static_cast<const void*>(host));
    recorder->Lines.append(QStringLiteral("%1:%2").arg(level).arg(
        QString::fromUtf8(message, static_cast<qsizetype>(messageSize))));
}

}  // namespace

class SdkLayoutTest : public QObject {
    Q_OBJECT

private slots:
    void EveryFactOfTheFixtureHolds_data() {
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("actual");
        const QHash<QString, QString> pinned = ParseFacts(ReadFixture());
        const QHash<QString, QString> current = ParseFacts(ReadLayout());
        QVERIFY2(!pinned.isEmpty(), "the fixture is empty or unreadable");
        QVERIFY2(!current.isEmpty(), "layout.c printed nothing");
        QStringList names = pinned.keys();
        names.sort();
        for (const QString& name : names) {
            QTest::newRow(qPrintable(name))
                << pinned.value(name) << current.value(name);
        }
    }

    void EveryFactOfTheFixtureHolds() {
        QFETCH(QString, expected);
        QFETCH(QString, actual);
        QCOMPARE(actual, expected);
    }

    // A field or a struct added to the header must be pinned too.
    void NothingIsLeftOutOfTheFixture() {
        const QHash<QString, QString> pinned = ParseFacts(ReadFixture());
        const QHash<QString, QString> current = ParseFacts(ReadLayout());
        QStringList unpinned;
        for (const QString& name : current.keys()) {
            if (!pinned.contains(name)) {
                unpinned.append(name);
            }
        }
        unpinned.sort();
        QVERIFY2(unpinned.isEmpty(), qPrintable(unpinned.join(' ')));
    }

    void TheHeaderSeenAsCppHasTheSameSizes() {
        // The C++ view of the same structs: sizeof and offsetof agree with C.
        const QHash<QString, QString> pinned = ParseFacts(ReadFixture());
        QCOMPARE(pinned.value("roost_plugin_info"),
                 QStringLiteral("size=%1 align=%2")
                     .arg(sizeof(roost_plugin_info))
                     .arg(alignof(roost_plugin_info)));
        QCOMPARE(pinned.value("roost_host"), QStringLiteral("size=%1 align=%2")
                                                 .arg(sizeof(roost_host))
                                                 .arg(alignof(roost_host)));
        QCOMPARE(pinned.value("roost_error"), QStringLiteral("size=%1 align=%2")
                                                  .arg(sizeof(roost_error))
                                                  .arg(alignof(roost_error)));
    }

    void ThePluginExportsTheThreeFunctionsAndAnswersTheHandshake() {
        QLibrary library(QStringLiteral(SAMPLE_PLUGIN_PATH));
        QVERIFY2(library.load(), qPrintable(library.errorString()));

        using Query = const roost_plugin_info* (*)();
        using Init = int32_t (*)(const roost_host*, void**);
        using Shutdown = void (*)(void*);
        const auto query =
            reinterpret_cast<Query>(library.resolve("roost_plugin_query"));
        const auto init =
            reinterpret_cast<Init>(library.resolve("roost_plugin_init"));
        const auto shutdown = reinterpret_cast<Shutdown>(
            library.resolve("roost_plugin_shutdown"));
        QVERIFY(query != nullptr);
        QVERIFY(init != nullptr);
        QVERIFY(shutdown != nullptr);

        const roost_plugin_info* info = query();
        QVERIFY(info != nullptr);
        QCOMPARE(info->struct_size, sizeof(roost_plugin_info));
        QCOMPARE(info->sdk_major, uint32_t{ROOST_SDK_VERSION_MAJOR});
        QCOMPARE(info->sdk_minor, uint32_t{ROOST_SDK_VERSION_MINOR});
        QCOMPARE(QString::fromUtf8(info->id), QStringLiteral("sample"));
        QCOMPARE(QString::fromUtf8(info->qt_version), QStringLiteral("6.8"));
        QCOMPARE(info->encoding, ROOST_ENCODING_JSON);

        RecordingHost host;
        host.Table.struct_size = sizeof(roost_host);
        host.Table.sdk_minor = ROOST_SDK_VERSION_MINOR;
        host.Table.log = &RecordLog;
        void* context = nullptr;
        QCOMPARE(init(&host.Table, &context), 0);
        QVERIFY(context != nullptr);
        shutdown(context);
        // The plugin used the table it was given, for both calls.
        QCOMPARE(host.Lines, (QStringList{"1:init", "1:shutdown"}));
    }
};

QTEST_GUILESS_MAIN(SdkLayoutTest)
#include "sdk_layout_test.moc"
