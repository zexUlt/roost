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

#include <cstddef>
#include <cstdint>
#include <type_traits>

// The types of the header, spelled out: a parameter that changes type, a
// typedef that is edited, a prototype that drifts from its typedef stops the
// build here, where the layout facts do not see it.
static_assert(std::is_same_v<roost_call_callback,
                             void (*)(void*, const char*, std::size_t,
                                      const roost_error*)>);
static_assert(
    std::is_same_v<roost_event_callback,
                   void (*)(void*, const char*, const char*, std::size_t)>);
static_assert(std::is_same_v<roost_gui_callback, void (*)(void*)>);
static_assert(
    std::is_same_v<roost_plugin_query_fn, const roost_plugin_info* (*)()>);
static_assert(std::is_same_v<roost_plugin_init_fn,
                             std::int32_t (*)(const roost_host*, void**)>);
static_assert(std::is_same_v<roost_plugin_shutdown_fn, void (*)(void*)>);

static_assert(
    std::is_same_v<decltype(roost_plugin_info::struct_size), std::uint32_t>);
static_assert(
    std::is_same_v<decltype(roost_plugin_info::sdk_major), std::uint32_t>);
static_assert(
    std::is_same_v<decltype(roost_plugin_info::sdk_minor), std::uint32_t>);
static_assert(std::is_same_v<decltype(roost_plugin_info::id), const char*>);
static_assert(
    std::is_same_v<decltype(roost_plugin_info::qt_version), const char*>);
static_assert(
    std::is_same_v<decltype(roost_plugin_info::encoding), std::uint32_t>);
static_assert(
    std::is_same_v<decltype(roost_plugin_info::reserved), std::uint32_t>);

static_assert(std::is_same_v<decltype(roost_error::code), std::int32_t>);
static_assert(std::is_same_v<decltype(roost_error::message), const char*>);
static_assert(std::is_same_v<decltype(roost_error::data), const char*>);
static_assert(std::is_same_v<decltype(roost_error::data_size), std::size_t>);

static_assert(std::is_same_v<decltype(roost_host::struct_size), std::uint32_t>);
static_assert(std::is_same_v<decltype(roost_host::sdk_minor), std::uint32_t>);
static_assert(std::is_same_v<decltype(roost_host::call),
                             std::uint64_t (*)(const roost_host*, const char*,
                                               const char*, std::size_t,
                                               roost_call_callback, void*)>);
static_assert(std::is_same_v<decltype(roost_host::subscribe),
                             std::uint64_t (*)(const roost_host*, const char*,
                                               roost_event_callback, void*)>);
static_assert(std::is_same_v<decltype(roost_host::unsubscribe),
                             void (*)(const roost_host*, std::uint64_t)>);
static_assert(std::is_same_v<decltype(roost_host::publish),
                             std::int32_t (*)(const roost_host*, const char*,
                                              const char*, std::size_t)>);
static_assert(std::is_same_v<decltype(roost_host::post_to_gui),
                             std::int32_t (*)(const roost_host*,
                                              roost_gui_callback, void*)>);
static_assert(std::is_same_v<decltype(roost_host::log),
                             void (*)(const roost_host*, std::int32_t,
                                      const char*, std::size_t)>);

// The three exported functions: the prototypes of the header are noexcept and
// fit the typedefs.
static_assert(noexcept(roost_plugin_query()));
static_assert(noexcept(roost_plugin_init(nullptr, nullptr)));
static_assert(noexcept(roost_plugin_shutdown(nullptr)));
static_assert(std::is_same_v<decltype(&roost_plugin_query),
                             const roost_plugin_info* (*)() noexcept>);
static_assert(
    std::is_same_v<decltype(&roost_plugin_init),
                   std::int32_t (*)(const roost_host*, void**) noexcept>);
static_assert(
    std::is_same_v<decltype(&roost_plugin_shutdown), void (*)(void*) noexcept>);
static_assert(std::is_convertible_v<decltype(&roost_plugin_query),
                                    roost_plugin_query_fn>);
static_assert(
    std::is_convertible_v<decltype(&roost_plugin_init), roost_plugin_init_fn>);
static_assert(std::is_convertible_v<decltype(&roost_plugin_shutdown),
                                    roost_plugin_shutdown_fn>);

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

// The three functions of a loaded library, by the typedefs of the header.
struct Exports {
    roost_plugin_query_fn Query = nullptr;
    roost_plugin_init_fn Init = nullptr;
    roost_plugin_shutdown_fn Shutdown = nullptr;
};

Exports ResolveExports(QLibrary& library) {
    Exports exports;
    exports.Query = reinterpret_cast<roost_plugin_query_fn>(
        library.resolve("roost_plugin_query"));
    exports.Init = reinterpret_cast<roost_plugin_init_fn>(
        library.resolve("roost_plugin_init"));
    exports.Shutdown = reinterpret_cast<roost_plugin_shutdown_fn>(
        library.resolve("roost_plugin_shutdown"));
    return exports;
}

RecordingHost MakeHost() {
    RecordingHost host;
    host.Table.struct_size = sizeof(roost_host);
    host.Table.sdk_minor = ROOST_SDK_VERSION_MINOR;
    host.Table.log = &RecordLog;
    return host;
}

void AddFact(QHash<QString, QString>& facts, const char* name,
             const QString& value) {
    facts.insert(QString::fromLatin1(name), value);
}

}  // namespace

#define CPP_TYPE(type)                         \
    AddFact(facts, #type,                      \
            QStringLiteral("size=%1 align=%2") \
                .arg(sizeof(type))             \
                .arg(alignof(type)))
#define CPP_FIELD(type, field)                  \
    AddFact(facts, #type "." #field,            \
            QStringLiteral("offset=%1 size=%2") \
                .arg(offsetof(type, field))     \
                .arg(sizeof(type::field)))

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

    // The C++ view of the same structs: sizeof, alignof and the offset and
    // size of every field agree with what the C compiler said.
    void TheHeaderSeenAsCppHasTheSameLayout() {
        QHash<QString, QString> facts;
        CPP_TYPE(roost_plugin_info);
        CPP_FIELD(roost_plugin_info, struct_size);
        CPP_FIELD(roost_plugin_info, sdk_major);
        CPP_FIELD(roost_plugin_info, sdk_minor);
        CPP_FIELD(roost_plugin_info, id);
        CPP_FIELD(roost_plugin_info, qt_version);
        CPP_FIELD(roost_plugin_info, encoding);
        CPP_FIELD(roost_plugin_info, reserved);
        CPP_TYPE(roost_error);
        CPP_FIELD(roost_error, code);
        CPP_FIELD(roost_error, message);
        CPP_FIELD(roost_error, data);
        CPP_FIELD(roost_error, data_size);
        CPP_TYPE(roost_host);
        CPP_FIELD(roost_host, struct_size);
        CPP_FIELD(roost_host, sdk_minor);
        CPP_FIELD(roost_host, call);
        CPP_FIELD(roost_host, subscribe);
        CPP_FIELD(roost_host, unsubscribe);
        CPP_FIELD(roost_host, publish);
        CPP_FIELD(roost_host, post_to_gui);
        CPP_FIELD(roost_host, log);

        const QHash<QString, QString> pinned = ParseFacts(ReadFixture());
        QVERIFY2(!pinned.isEmpty(), "the fixture is empty or unreadable");
        for (auto it = pinned.cbegin(); it != pinned.cend(); ++it) {
            if (!it.key().startsWith(QStringLiteral("roost_"))) {
                continue;  // the constants are not a layout
            }
            QVERIFY2(facts.contains(it.key()),
                     qPrintable(it.key() + " is not checked as C++"));
            QVERIFY2(
                facts.value(it.key()) == it.value(),
                qPrintable(it.key() + ": C++ says " + facts.value(it.key()) +
                           ", the fixture " + it.value()));
        }
        for (const QString& name : facts.keys()) {
            QVERIFY2(pinned.contains(name),
                     qPrintable(name + " is not in the fixture"));
        }
    }

    // ROOST_HAS_FIELD is offsetof + sizeof against struct_size.
    void AFieldIsThereWhenStructSizeCoversIt() {
        roost_host host{};
        host.struct_size = static_cast<uint32_t>(offsetof(roost_host, log));
        QVERIFY(ROOST_HAS_FIELD(&host, roost_host, post_to_gui));
        QVERIFY(!ROOST_HAS_FIELD(&host, roost_host, log));
        host.struct_size =
            static_cast<uint32_t>(offsetof(roost_host, log) + sizeof(host.log));
        QVERIFY(ROOST_HAS_FIELD(&host, roost_host, log));
        host.struct_size = static_cast<uint32_t>(offsetof(roost_host, log) +
                                                 sizeof(host.log) - 1);
        QVERIFY(!ROOST_HAS_FIELD(&host, roost_host, log));

        roost_plugin_info info{};
        info.struct_size = static_cast<uint32_t>(
            offsetof(roost_plugin_info, encoding) + sizeof(info.encoding));
        QVERIFY(ROOST_HAS_FIELD(&info, roost_plugin_info, encoding));
        QVERIFY(!ROOST_HAS_FIELD(&info, roost_plugin_info, reserved));
    }

    // C (sample, sample_two) and C++ (header_cxx17, header_cxx23) libraries
    // built with hidden visibility: they export what ROOST_PLUGIN defines, and
    // no helper of their own.
    void EveryPluginExportsTheThreeFunctionsAndAnswersTheHandshake_data() {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("id");
        QTest::addColumn<QString>("qtVersion");
        QTest::addColumn<QString>("helper");
        const QString cHelper = QStringLiteral("sample_hidden_helper");
        const QString cppHelper = QStringLiteral("HeaderCppHiddenHelper");
        QTest::newRow("sample") << QStringLiteral(SAMPLE_PLUGIN_PATH)
                                << "sample" << "6.8" << cHelper;
        QTest::newRow("sample_two") << QStringLiteral(SAMPLE_PLUGIN_TWO_PATH)
                                    << "sample_two" << "6.8" << cHelper;
        QTest::newRow("header_cxx17")
            << QStringLiteral(HEADER_CXX17_PLUGIN_PATH) << "header_cpp" << ""
            << cppHelper;
        QTest::newRow("header_cxx23")
            << QStringLiteral(HEADER_CXX23_PLUGIN_PATH) << "header_cpp" << ""
            << cppHelper;
        // The C++ wrapper: the same three exports and no symbol of its own.
        const QString hppHelper = QStringLiteral("HeaderHppHiddenHelper");
        QTest::newRow("header_hpp17")
            << QStringLiteral(HEADER_HPP17_PLUGIN_PATH) << "header_hpp" << ""
            << hppHelper;
        QTest::newRow("header_hpp23")
            << QStringLiteral(HEADER_HPP23_PLUGIN_PATH) << "header_hpp" << ""
            << hppHelper;
    }

    void EveryPluginExportsTheThreeFunctionsAndAnswersTheHandshake() {
        QFETCH(QString, path);
        QFETCH(QString, id);
        QFETCH(QString, qtVersion);
        QFETCH(QString, helper);
        QLibrary library(path);
        QVERIFY2(library.load(), qPrintable(library.errorString()));

        const Exports exports = ResolveExports(library);
        QVERIFY(exports.Query != nullptr);
        QVERIFY(exports.Init != nullptr);
        QVERIFY(exports.Shutdown != nullptr);
        QVERIFY2(library.resolve(qPrintable(helper)) == nullptr,
                 "a helper of the plugin is exported");

        const roost_plugin_info* info = exports.Query();
        QVERIFY(info != nullptr);
        QCOMPARE(info->struct_size, sizeof(roost_plugin_info));
        QCOMPARE(info->sdk_major, uint32_t{ROOST_SDK_VERSION_MAJOR});
        QCOMPARE(info->sdk_minor, uint32_t{ROOST_SDK_VERSION_MINOR});
        QCOMPARE(QString::fromUtf8(info->id), id);
        QCOMPARE(QString::fromUtf8(info->qt_version), qtVersion);
        QCOMPARE(info->encoding, ROOST_ENCODING_JSON);
        QCOMPARE(info->reserved, uint32_t{0});

        RecordingHost host = MakeHost();
        void* context = nullptr;
        QCOMPARE(exports.Init(&host.Table, &context), 0);
        QVERIFY(context != nullptr);
        exports.Shutdown(context);
        // The plugin used the table it was given, for both calls.
        QCOMPARE(host.Lines, (QStringList{"1:init", "1:shutdown"}));
    }

    void TheWrapperRefusesATableShorterThanSdk01_data() {
        QTest::addColumn<QString>("path");
        QTest::newRow("header_hpp17")
            << QStringLiteral(HEADER_HPP17_PLUGIN_PATH);
        QTest::newRow("header_hpp23")
            << QStringLiteral(HEADER_HPP23_PLUGIN_PATH);
    }

    // A roost older than the plugin hands over a smaller table: the wrapper
    // checks struct_size against the last field of 0.1 (log) before it makes
    // the plugin class, and init returns 1 without a call of it.
    void TheWrapperRefusesATableShorterThanSdk01() {
        QFETCH(QString, path);
        QLibrary library(path);
        QVERIFY2(library.load(), qPrintable(library.errorString()));
        const Exports exports = ResolveExports(library);
        QVERIFY(exports.Init != nullptr);

        RecordingHost host = MakeHost();
        host.Table.struct_size = static_cast<uint32_t>(
            offsetof(roost_host, log) + sizeof(host.Table.log) - 1);
        void* context = nullptr;
        QCOMPARE(exports.Init(&host.Table, &context), 1);
        QVERIFY(context == nullptr);
        QVERIFY(host.Lines.isEmpty());

        // One byte more covers log: the same table is taken.
        host.Table.struct_size += 1;
        QCOMPARE(exports.Init(&host.Table, &context), 0);
        QVERIFY(context != nullptr);
        exports.Shutdown(context);
        QCOMPARE(host.Lines, (QStringList{"1:init", "1:shutdown"}));
    }

    // The same code under two ids in one process: each library has its own
    // three functions, its own answer and its own state.
    void TwoPluginsInOneProcessKeepTheirOwnIds() {
        QLibrary first(QStringLiteral(SAMPLE_PLUGIN_PATH));
        QLibrary second(QStringLiteral(SAMPLE_PLUGIN_TWO_PATH));
        QVERIFY2(first.load(), qPrintable(first.errorString()));
        QVERIFY2(second.load(), qPrintable(second.errorString()));
        const Exports firstExports = ResolveExports(first);
        const Exports secondExports = ResolveExports(second);
        QVERIFY(firstExports.Query != nullptr);
        QVERIFY(secondExports.Query != nullptr);
        QVERIFY(firstExports.Query != secondExports.Query);
        QCOMPARE(QString::fromUtf8(firstExports.Query()->id),
                 QStringLiteral("sample"));
        QCOMPARE(QString::fromUtf8(secondExports.Query()->id),
                 QStringLiteral("sample_two"));

        RecordingHost firstHost = MakeHost();
        RecordingHost secondHost = MakeHost();
        void* firstContext = nullptr;
        void* secondContext = nullptr;
        QCOMPARE(firstExports.Init(&firstHost.Table, &firstContext), 0);
        QCOMPARE(secondExports.Init(&secondHost.Table, &secondContext), 0);
        QVERIFY(firstContext != secondContext);
        // Each one has logged to its own table only.
        QCOMPARE(firstHost.Lines, (QStringList{"1:init"}));
        QCOMPARE(secondHost.Lines, (QStringList{"1:init"}));
        secondExports.Shutdown(secondContext);
        QCOMPARE(firstHost.Lines, (QStringList{"1:init"}));
        firstExports.Shutdown(firstContext);
        QCOMPARE(firstHost.Lines, (QStringList{"1:init", "1:shutdown"}));
        QCOMPARE(secondHost.Lines, (QStringList{"1:init", "1:shutdown"}));
    }
};

QTEST_GUILESS_MAIN(SdkLayoutTest)
#include "sdk_layout_test.moc"
