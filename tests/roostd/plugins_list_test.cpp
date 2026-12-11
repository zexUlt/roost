#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <memory>

// Needed while the SDK is 0.x.
#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include "core/rpc_client.hpp"
#include "roostd/plugins.hpp"
#include "roostd/server.hpp"

using namespace roost;

namespace {

constexpr int TIMEOUT_MS = 5000;

// The SDK of this roost, as the header says it.
const QString SDK = QStringLiteral("%1.%2")
                        .arg(ROOST_SDK_VERSION_MAJOR)
                        .arg(ROOST_SDK_VERSION_MINOR);
// One of the next major: no roost loads it.
const QString NEWER_SDK =
    QStringLiteral("%1.0").arg(ROOST_SDK_VERSION_MAJOR + 1);

template <typename TValue>
bool WaitFor(const QFuture<TValue>& future) {
    if (future.isFinished()) {
        return true;
    }
    QEventLoop loop;
    QFutureWatcher<TValue> watcher;
    QObject::connect(&watcher, &QFutureWatcherBase::finished, &loop,
                     &QEventLoop::quit);
    QTimer::singleShot(TIMEOUT_MS, &loop, &QEventLoop::quit);
    watcher.setFuture(future);
    loop.exec();
    return future.isFinished();
}

}  // namespace

class PluginsListTest : public QObject {
    Q_OBJECT

private:
    QString PluginsPath() const { return Dir_->filePath("plugins"); }

    // A plugin without a backend, with the given contributions.
    void AddPlugin(const QString& id, const QString& version,
                   const QJsonObject& contributes) {
        WriteManifest(id, QJsonDocument(QJsonObject{
                                            {"id", id},
                                            {"version", version},
                                            {"api", PLUGIN_API},
                                            {"contributes", contributes},
                                        })
                              .toJson());
    }

    void WriteManifest(const QString& directoryName, const QByteArray& json) {
        const QDir directory(PluginsPath() + u'/' + directoryName);
        QVERIFY(directory.mkpath("."));
        QFile file(directory.filePath("plugin.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(json);
    }

    // The fixture backend, as the plugin's backend program.
    void LinkBackend(const QString& directoryName) {
        QVERIFY(QFile::link(
            FIXTURE_BACKEND_PATH,
            PluginsPath() + u'/' + directoryName + QStringLiteral("/backend")));
    }

    // `searchPath` empty is the plugins directory alone; `builtIn` names the
    // search directories that are built-in.
    bool Start(const QStringList& searchPath = {},
               const QStringList& builtIn = {}) {
        Server_ = std::make_unique<Server>();
        if (!Server_->Listen(Dir_->filePath("roostd.sock"))) {
            return false;
        }
        Host_ = std::make_unique<PluginHost>(*Server_);
        Host_->Load(
            searchPath.isEmpty() ? QStringList{PluginsPath()} : searchPath, {},
            builtIn);
        Client_ = std::make_unique<RpcClient>();
        const QFuture<rpc::Result> hello =
            Client_->Connect(Dir_->filePath("roostd.sock"));
        return WaitFor(hello) && hello.result();
    }

    rpc::Result List() {
        const QFuture<rpc::Result> future =
            Client_->Request("plugins.list", QJsonValue::Undefined);
        if (!WaitFor(future)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    std::unique_ptr<QTemporaryDir> Dir_;
    std::unique_ptr<Server> Server_;
    std::unique_ptr<PluginHost> Host_;
    std::unique_ptr<RpcClient> Client_;

private slots:
    void init() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
    }

    void cleanup() {
        Client_.reset();
        Host_.reset();
        Server_.reset();
    }

    void NoPluginsIsEmpty() {
        QVERIFY(Start());
        const rpc::Result result = List();
        QVERIFY(result);
        QCOMPARE(*result, QJsonValue(QJsonObject{
                              {"plugins", QJsonArray()},
                              {"problems", QJsonArray()},
                              {"disabled", QJsonArray()},
                              {"disabledNames", QJsonObject()},
                              {"disabledExperimental", QJsonArray()}}));
    }

    void ListsPluginsInLoadOrder() {
        const QJsonObject first{
            {"commands",
             QJsonArray{QJsonObject{{"id", "b.run"}, {"title", "Run"}}}}};
        const QJsonObject second{{"panels", QJsonArray{"x"}}};
        // Loaded by directory name, not by id.
        AddPlugin("a-dir", "2", QJsonObject{});
        AddPlugin("b-dir", "7", first);
        AddPlugin("c-dir", "1.5", second);
        QVERIFY(Start());
        const rpc::Result result = List();
        QVERIFY2(result, qPrintable(result ? "" : result.error().Message));
        const QJsonObject answer = result->toObject();
        QCOMPARE(answer.value("problems"), QJsonValue(QJsonArray()));
        const QJsonArray plugins = answer.value("plugins").toArray();
        QCOMPARE(plugins.size(), 3);
        const std::vector<PluginManifest>& loaded = Host_->Registry().Plugins();
        QCOMPARE(loaded.size(), size_t{3});
        const QStringList versions{"2", "7", "1.5"};
        const QList<QJsonObject> contributes{QJsonObject{}, first, second};
        for (qsizetype i = 0; i < 3; ++i) {
            const QJsonObject plugin = plugins.at(i).toObject();
            QCOMPARE(plugin.value("id").toString(),
                     loaded[static_cast<size_t>(i)].Id);
            QCOMPARE(plugin.value("version").toString(), versions[i]);
            QCOMPARE(plugin.value("directory").toString(),
                     loaded[static_cast<size_t>(i)].Directory);
            QVERIFY(QDir(plugin.value("directory").toString()).exists());
            QCOMPARE(plugin.value("contributes").toObject(), contributes[i]);
        }
        QCOMPARE(plugins.at(0).toObject().value("id").toString(),
                 QString("a-dir"));
        QCOMPARE(plugins.at(1).toObject().value("id").toString(),
                 QString("b-dir"));
        QCOMPARE(plugins.at(2).toObject().value("id").toString(),
                 QString("c-dir"));
    }

    // A plugin of a built-in directory says `builtIn: true`; one of any other
    // directory does not say it at all.
    void PluginsListSaysBuiltInOnlyOfTheBuiltInDirectories() {
        AddPlugin("a-shipped", "1", QJsonObject{});
        const QString user = Dir_->filePath("user-plugins");
        const QDir directory(user + "/b-mine");
        QVERIFY(directory.mkpath("."));
        QFile file(directory.filePath("plugin.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(QJsonObject{{"id", "b-mine"},
                                             {"version", "1"},
                                             {"api", PLUGIN_API}})
                       .toJson());
        file.close();
        QVERIFY(Start({PluginsPath(), user}, {PluginsPath()}));
        const rpc::Result result = List();
        QVERIFY2(result, qPrintable(result ? "" : result.error().Message));
        const QJsonArray plugins =
            result->toObject().value("plugins").toArray();
        QCOMPARE(plugins.size(), 2);
        const QJsonObject shipped = plugins.at(0).toObject();
        QCOMPARE(shipped.value("id").toString(), QString("a-shipped"));
        QCOMPARE(shipped.value("builtIn"), QJsonValue(true));
        const QJsonObject mine = plugins.at(1).toObject();
        QCOMPARE(mine.value("id").toString(), QString("b-mine"));
        QVERIFY(!mine.contains("builtIn"));
    }

    void PluginsListCarriesNativeOnlyWhenDeclared() {
        AddPlugin("a-plain", "1", QJsonObject{});
        WriteManifest(
            "b-native",
            QJsonDocument(QJsonObject{
                              {"id", "b-native"},
                              {"version", "1"},
                              {"api", PLUGIN_API},
                              {"native", QJsonObject{{"qt", "6.0"},
                                                     {"qmlImportPath", "qml"}}},
                          })
                .toJson());
        // Declared and empty is not the same as not declared.
        WriteManifest("c-empty", QJsonDocument(QJsonObject{
                                                   {"id", "c-empty"},
                                                   {"version", "1"},
                                                   {"api", PLUGIN_API},
                                                   {"native", QJsonObject{}},
                                               })
                                     .toJson());
        // A library of this roost's SDK: both keys are carried, and the
        // backend starts.
        const QJsonObject backend{
            {"command", QJsonArray{"backend"}},
        };
        WriteManifest(
            "d-library",
            QJsonDocument(
                QJsonObject{
                    {"id", "d-library"},
                    {"version", "1"},
                    {"api", PLUGIN_API},
                    {"backend", backend},
                    {"native", QJsonObject{{"library", "lib/x"}, {"sdk", SDK}}},
                })
                .toJson());
        LinkBackend("d-library");
        // Refused: not in the list, its backend does not start, and the
        // reason, naming both versions, is a problem.
        WriteManifest(
            "e-newer-sdk",
            QJsonDocument(QJsonObject{
                              {"id", "e-newer-sdk"},
                              {"version", "1"},
                              {"api", PLUGIN_API},
                              {"backend", backend},
                              {"native", QJsonObject{{"library", "lib/x"},
                                                     {"sdk", NEWER_SDK}}},
                          })
                .toJson());
        LinkBackend("e-newer-sdk");
        QVERIFY(Start());
        const rpc::Result result = List();
        QVERIFY2(result, qPrintable(result ? "" : result.error().Message));
        const QJsonObject answer = result->toObject();
        const QJsonArray plugins = answer.value("plugins").toArray();
        QCOMPARE(plugins.size(), 4);
        const QJsonObject plain = plugins.at(0).toObject();
        QCOMPARE(plain.value("id").toString(), QString("a-plain"));
        QVERIFY(!plain.contains("native"));
        const QJsonObject declared = plugins.at(1).toObject();
        QCOMPARE(declared.value("native").toObject(),
                 (QJsonObject{{"qt", "6.0"}, {"qmlImportPath", "qml"}}));
        const QJsonObject empty = plugins.at(2).toObject();
        QVERIFY(empty.contains("native"));
        QCOMPARE(empty.value("native"), QJsonValue(QJsonObject{}));
        const QJsonObject library = plugins.at(3).toObject();
        QCOMPARE(library.value("id").toString(), QString("d-library"));
        QCOMPARE(library.value("native").toObject(),
                 (QJsonObject{{"library", "lib/x"}, {"sdk", SDK}}));
        const QJsonArray problems = answer.value("problems").toArray();
        QCOMPARE(problems.size(), 1);
        const QString problem = problems.at(0).toString();
        QVERIFY2(
            problem.contains("e-newer-sdk") && problem.contains("native.sdk") &&
                problem.contains(NEWER_SDK) && problem.contains("SDK " + SDK),
            qPrintable(problem));
        QVERIFY(Host_->BackendOf("d-library") != nullptr);
        QVERIFY(Host_->BackendOf("e-newer-sdk") == nullptr);
    }

    void BrokenManifestIsAProblem() {
        AddPlugin("good", "1", QJsonObject{});
        WriteManifest("broken", "{ not json");
        QVERIFY(Start());
        const rpc::Result result = List();
        QVERIFY(result);
        const QJsonObject answer = result->toObject();
        const QJsonArray plugins = answer.value("plugins").toArray();
        QCOMPARE(plugins.size(), 1);
        QCOMPARE(plugins.at(0).toObject().value("id").toString(),
                 QString("good"));
        const QJsonArray problems = answer.value("problems").toArray();
        QCOMPARE(problems.size(), 1);
        QCOMPARE(problems.at(0).toString(), Host_->Registry().Problems().at(0));
        QVERIFY(problems.at(0).toString().contains("broken"));
    }

    // A name that does not fit does not keep the plugin from loading: it is
    // listed by its id, and one problem says why.
    void ABadNameLoadsThePluginAndIsAProblem() {
        WriteManifest("odd", QJsonDocument(QJsonObject{
                                               {"id", "odd"},
                                               {"name", "Odd\nName"},
                                               {"version", "1"},
                                               {"api", PLUGIN_API},
                                           })
                                 .toJson());
        QVERIFY(Start());
        const rpc::Result result = List();
        QVERIFY(result);
        const QJsonObject answer = result->toObject();
        const QJsonArray plugins = answer.value("plugins").toArray();
        QCOMPARE(plugins.size(), 1);
        QCOMPARE(plugins.at(0).toObject().value("name").toString(),
                 QString("odd"));
        const QJsonArray problems = answer.value("problems").toArray();
        QCOMPARE(problems.size(), 1);
        QVERIFY2(problems.at(0).toString().contains(
                     "name of plugin odd is ignored: \"name\""),
                 qPrintable(problems.at(0).toString()));
    }
};

QTEST_GUILESS_MAIN(PluginsListTest)
#include "plugins_list_test.moc"
