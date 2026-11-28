// A native plugin built outside the tree against the installed SDK
// (tests/sdk/projects/fixtures) loads in the real roostd and the window's
// loader, and the ones that do not fit this roost are refused where
// 05-plugins.md says: roostd refuses a manifest whose native.sdk or native.qt
// this roost cannot load, the loader of the window refuses a library whose
// query or symbols do not match the manifest.
//
// The test installs the `sdk` component, configures and builds the project of
// the fixtures with the compiler and the generator of this build, installs the
// plugins and copies them into the plugins directory of roostd. The window is
// the Shell with the real PluginLoader (plugin_template_test pattern). The
// fixtures are C and do not link Qt, so no Qt prefix is passed, and they are
// not built with sanitizers: the plugin of the project is not part of this
// build's flags, so UBSan, which modules cannot load (#452), is not in them.

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <memory>

#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "helpers/roostd_process.hpp"
#include "qml_api/roost_singleton.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/shell.hpp"

using namespace roost;
using namespace roost::api_test;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

constexpr int BUILD_TIMEOUT_MS = 180000;

const QString SDK = QStringLiteral("%1.%2")
                        .arg(ROOST_SDK_VERSION_MAJOR)
                        .arg(ROOST_SDK_VERSION_MINOR);

struct Result {
    bool Ok = false;
    QString Output;
};

// Runs a program to the end; Output is what it printed, errors included.
Result Run(const QString& program, const QStringList& arguments,
           int timeoutMs = BUILD_TIMEOUT_MS) {
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, arguments);
    Result result;
    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        process.waitForFinished();
        result.Output = "timed out\n" + QString::fromUtf8(process.readAll());
        return result;
    }
    result.Output = QString::fromUtf8(process.readAll());
    result.Ok =
        process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    return result;
}

bool CopyTree(const QString& from, const QString& to) {
    QDirIterator files(from, QDir::Files, QDirIterator::Subdirectories);
    const QDir source(from);
    while (files.hasNext()) {
        const QString path = files.next();
        const QString target = to + u'/' + source.relativeFilePath(path);
        if (!QDir().mkpath(QFileInfo(target).absolutePath()) ||
            !QFile::copy(path, target)) {
            return false;
        }
    }
    return true;
}

// The window of the shell's kind, with the properties Shell writes.
QByteArray WindowQml() {
    return QByteArray(R"(
import QtQuick
Window {
    property string connection: "connecting"
    property string connectionMessage: ""
    property var problems: []
    signal retryRequested
    width: 400
    height: 300
    visible: true
}
)");
}

}  // namespace

class SdkOutOfTreeTest : public QObject {
    Q_OBJECT

private:
    // The plugins of the project the build made, installed under Plugins_.
    bool PutIntoRoostd(const QStringList& ids) {
        for (const QString& id : ids) {
            if (!CopyTree(Plugins_.filePath("roost-plugins/" + id),
                          Daemon_->PluginsPath() + "/" + id)) {
                return false;
            }
        }
        return true;
    }

    bool Boot() {
        if (!Daemon_->IsValid() || !Daemon_->Start(ROOSTD_PATH)) {
            return false;
        }
        Api_ = std::make_unique<api::Api>();
        Engine_ = std::make_unique<QQmlApplicationEngine>();
        Singleton_ =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        if (Singleton_ == nullptr) {
            return false;
        }
        Singleton_->setApi(*Api_);
        QQmlComponent window(Engine_.get());
        window.setData(WindowQml(), QUrl());
        Window_.reset(qobject_cast<QQuickWindow*>(window.create()));
        if (!Window_) {
            qWarning("%s", qPrintable(window.errorString()));
            return false;
        }
        Natives_ = std::make_unique<sdk_host::NativePlugins>(*Api_);
        Loader_ = std::make_unique<PluginLoader>(*Engine_, Api_->Plugins(),
                                                 *Singleton_, *Natives_);
        Shell_ = std::make_unique<Shell>(*Window_, *Loader_, *Api_,
                                         Daemon_->SocketPath());
        Api_->Connect(Daemon_->SocketPath());
        return true;
    }

    // The problems of roostd, one string each.
    QStringList DaemonProblems() {
        QStringList lines;
        for (const QJsonValue problem :
             Api_->Plugins().Plugins()["problems"].toArray()) {
            lines.append(problem.toString());
        }
        return lines;
    }

    // The problem roostd lists for a plugin, or nothing.
    QString DaemonProblemOf(const QString& id) {
        for (const QString& line : DaemonProblems()) {
            if (line.contains(id)) {
                return line;
            }
        }
        return {};
    }

    // The problem of the loader of a plugin, or nothing.
    QString LoaderProblemOf(const QString& id) {
        for (const auto& problem : Loader_->Problems()) {
            if (problem.Plugin == id) {
                return problem.Message;
            }
        }
        return {};
    }

    QStringList ListedIds() {
        QStringList ids;
        for (const QJsonValue plugin :
             Api_->Plugins().Plugins()["plugins"].toArray()) {
            ids.append(plugin.toObject()["id"].toString());
        }
        return ids;
    }

    QTemporaryDir Work_;
    // The install of `sdk`, where the project finds RoostSdk.
    QTemporaryDir Sdk_;
    // The install of the plugins of the project: roost-plugins/<id>.
    QTemporaryDir Plugins_;

private slots:
    void initTestCase() {
        QVERIFY(Work_.isValid());
        QVERIFY(Sdk_.isValid());
        QVERIFY(Plugins_.isValid());
        const Result sdk =
            Run(CMAKE_COMMAND, {"--install", BUILD_DIR, "--prefix", Sdk_.path(),
                                "--component", "sdk"});
        QVERIFY2(sdk.Ok, qPrintable(sdk.Output));
        // The compiler, the generator and the make program of this build; the
        // Qt prefix is not needed, the fixtures do not link Qt. A Qt newer
        // than this one is the next minor.
        const QString buildDir = Work_.path() + "/fixtures-build";
        const Result configure =
            Run(CMAKE_COMMAND,
                {"-S", FIXTURES_SOURCE_DIR, "-B", buildDir, "-G",
                 CMAKE_GENERATOR_NAME, "-DCMAKE_C_COMPILER=" C_COMPILER,
                 "-DCMAKE_MAKE_PROGRAM=" MAKE_PROGRAM,
                 "-DCMAKE_PREFIX_PATH=" + Sdk_.path(),
                 QStringLiteral("-DFIXTURES_NEWER_QT=%1.%2")
                     .arg(QT_VERSION_MAJOR)
                     .arg(QT_VERSION_MINOR + 1)});
        QVERIFY2(configure.Ok, qPrintable(configure.Output));
        const Result build = Run(CMAKE_COMMAND, {"--build", buildDir});
        QVERIFY2(build.Ok, qPrintable(build.Output));
        const Result install = Run(
            CMAKE_COMMAND, {"--install", buildDir, "--prefix", Plugins_.path(),
                            "--component", "roost-plugin"});
        QVERIFY2(install.Ok, qPrintable(install.Output));
    }

    void init() { Daemon_ = std::make_unique<roost::testing::RoostdProcess>(); }

    void cleanup() {
        // Before the engine, as documented; the Api outlives the engine.
        Shell_.reset();
        Loader_.reset();
        Natives_.reset();
        Window_.reset();
        Engine_.reset();
        Singleton_ = nullptr;
        Api_.reset();
        Daemon_.reset();
    }

    // The library of a plugin built out of the tree is opened, its init ran
    // (its document is the one it wrote) and nothing is a problem.
    void ABuiltPluginLoadsAndItsInitRuns() {
        QVERIFY(Daemon_->IsValid());
        QVERIFY(PutIntoRoostd({"native-ok"}));
        QVERIFY(Boot());
        QTRY_VERIFY_WITH_TIMEOUT(Natives_->IsLoaded("native-ok"), TIMEOUT_MS);
        QVERIFY2(DaemonProblems().isEmpty(),
                 qPrintable(DaemonProblems().join('\n')));
        QVERIFY(Loader_->Problems().isEmpty());
        QCOMPARE(ListedIds(), QStringList{"native-ok"});

        // The document arrives as an event of the store: warm it, then it is
        // there whether init ran before the read or after.
        const auto read = Api_->Store().Get("native-ok");
        Q_UNUSED(read)
        QTRY_VERIFY_WITH_TIMEOUT(
            Api_->Store()
                    .Cached("native-ok")
                    .value_or(QJsonObject{})
                    .value("initialized") == QJsonValue(true),
            TIMEOUT_MS);
    }

    // Each incompatible plugin is refused by the one that owns the check, with
    // the versions in the message. native-ok is the barrier: it is loaded in
    // the same pass of the loader over the list that roostd sent, so when it
    // is there, whatever the loader would do with the others it has done.
    void IncompatiblePluginsAreRefusedAndTheGoodOneLoads() {
        const QStringList refused{"native-major", "native-minor", "native-qt"};
        const QStringList broken{"native-lies", "native-nosym"};
        QVERIFY(PutIntoRoostd(QStringList{"native-ok"} + refused + broken));
        QVERIFY(Boot());
        QTRY_VERIFY_WITH_TIMEOUT(
            Natives_->IsLoaded("native-ok") &&
                !LoaderProblemOf("native-lies").isEmpty() &&
                !LoaderProblemOf("native-nosym").isEmpty(),
            TIMEOUT_MS);

        // roostd: the manifest.
        const QString qt =
            QStringLiteral("%1.%2").arg(QT_VERSION_MAJOR).arg(QT_VERSION_MINOR);
        const QString newerQt = QStringLiteral("%1.%2")
                                    .arg(QT_VERSION_MAJOR)
                                    .arg(QT_VERSION_MINOR + 1);
        const QString major = DaemonProblemOf("native-major");
        QVERIFY2(major.contains("\"native.sdk\" is 1.0") &&
                     major.contains("SDK " + SDK),
                 qPrintable(DaemonProblems().join('\n')));
        const QString minor = DaemonProblemOf("native-minor");
        QVERIFY2(minor.contains(QString("\"native.sdk\" is %1.%2")
                                    .arg(ROOST_SDK_VERSION_MAJOR)
                                    .arg(ROOST_SDK_VERSION_MINOR + 1)) &&
                     minor.contains("SDK " + SDK),
                 qPrintable(DaemonProblems().join('\n')));
        const QString qtProblem = DaemonProblemOf("native-qt");
        QVERIFY2(qtProblem.contains("\"native.qt\" is " + newerQt) &&
                     qtProblem.contains("Qt " + qt),
                 qPrintable(DaemonProblems().join('\n')));
        QCOMPARE(DaemonProblems().size(), 3);

        // roostd listed neither of them, so the window never saw them: no
        // problem of the loader, nothing loaded.
        QVERIFY2(ListedIds().contains("native-ok") &&
                     ListedIds().contains("native-lies") &&
                     ListedIds().contains("native-nosym"),
                 qPrintable(ListedIds().join(',')));
        for (const QString& id : refused) {
            QVERIFY2(!ListedIds().contains(id), qPrintable(id));
            QVERIFY2(LoaderProblemOf(id).isEmpty(), qPrintable(id));
            QVERIFY2(!Natives_->IsLoaded(id), qPrintable(id));
        }

        // The window: the library is opened and asked.
        QCOMPARE(LoaderProblemOf("native-lies"),
                 QString("the library is built with SDK 0.0, the manifest "
                         "says %1")
                     .arg(SDK));
        const QString noSymbol = LoaderProblemOf("native-nosym");
        QVERIFY2(noSymbol.contains("does not export roost_plugin_query"),
                 qPrintable(noSymbol));
        for (const QString& id : broken) {
            QVERIFY2(!Natives_->IsLoaded(id), qPrintable(id));
        }
        QCOMPARE(Loader_->Problems().size(), 2);
        // What the user sees: the problem strip of the window.
        QTRY_VERIFY_WITH_TIMEOUT(Window_->property("problems")
                                     .toStringList()
                                     .contains("plugin native-lies: " +
                                               LoaderProblemOf("native-lies")),
                                 TIMEOUT_MS);
    }

private:
    std::unique_ptr<roost::testing::RoostdProcess> Daemon_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    RoostSingleton* Singleton_ = nullptr;
    std::unique_ptr<QQuickWindow> Window_;
    // Before the loader: it goes after it.
    std::unique_ptr<sdk_host::NativePlugins> Natives_;
    std::unique_ptr<PluginLoader> Loader_;
    std::unique_ptr<Shell> Shell_;
};

QTEST_MAIN(SdkOutOfTreeTest)
#include "sdk_out_of_tree_test.moc"
