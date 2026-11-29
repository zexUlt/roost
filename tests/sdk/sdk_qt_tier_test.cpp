// The Qt tier of 05-plugins.md: a native plugin built outside the tree
// (tests/sdk/projects/qml) whose library is also the plugin of its QML module
// with a C++ type, against the installed SDK and the Qt of this build, loaded
// by the real roostd and the window's loader.
//
// What the tier promises, each with the setup that breaks it:
//  - the panel of the plugin reads what the library wrote: the C++ type of the
//    module counts the host callbacks of the library (one library, one state);
//  - one QtCore image in the process, counted by the loader of the OS, not by
//    Qt; the counter is shown to see a second one;
//  - roost (QLibrary) and the QML engine got the same image of the library: the
//    address of one static is the same through both; a library that roost
//    opens from another file than the engine does gives another address;
//  - the installed library has no run path to the Qt of the build machine, and
//    on macOS names every Qt library it links by @rpath, as the Qt of a
//    roost.app does (a Homebrew Qt gives absolute names: a second QtCore);
//  - the module's QML types come from the resources of the library (QTP0001);
//  - a second plugin that ships the same module URI is refused, and the first
//    keeps working;
//  - the library exports the SDK functions and the entry points of a Qt plugin,
//    exactly.
//
// A process takes a QML module once: the types of a module are registered
// process-wide and the library of the plugin stays loaded, so a second engine
// that imports the same module dies with "Cannot add multiple registrations".
// roost has one engine; the cases here that need an engine each run it once,
// the second one in a child process of this binary.
//
// The test installs the `sdk` component, configures and builds the project with
// the compiler and the generator of this build, installs the plugin and copies
// it into the plugins directory of roostd (sdk_out_of_tree_test pattern). The
// plugin is not built with sanitizers: it is not part of this build's flags, so
// UBSan, which modules cannot load (#452), is not in it.

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "helpers/loaded_images.hpp"
#include "helpers/program_run.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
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
// Set in the child process: the install of the parent.
constexpr const char* CHILD_PLUGINS = "ROOST_QT_TIER_PLUGINS";
constexpr const char* CHILD_SPLIT = "ROOST_QT_TIER_SPLIT_LIBRARY";
constexpr const char* CHILD_TWIN = "ROOST_QT_TIER_TWIN_PLUGIN";

const QString PLUGIN = QStringLiteral("native-qml");
const QString PANEL = QStringLiteral("native-qml.counter");
const QString TWIN = QStringLiteral("native-qml-twin");
const QString MODULE_URI = QStringLiteral("NativeQml.Fixture");
// Where the library is in the plugin directory, and its file name.
const QString LIBRARY_DIR = QStringLiteral("qml/NativeQml/Fixture");
#ifdef Q_OS_MACOS
constexpr bool IS_MACOS = true;
const QString LIBRARY_FILE = QStringLiteral("libnative-qml.dylib");
#else
constexpr bool IS_MACOS = false;
const QString LIBRARY_FILE = QStringLiteral("libnative-qml.so");
#endif
const QString LIBRARY_PATH = LIBRARY_DIR + u'/' + LIBRARY_FILE;

using roost::testing::LoadedImagesNamed;
using roost::testing::Result;
using roost::testing::Run;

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

// The images of QtCore the loader of the OS has: Qt on macOS, Qt6 on Linux.
QStringList QtCoreImages() {
    return LoadedImagesNamed("QtCore") + LoadedImagesNamed("Qt6Core");
}

// The directories the run path of a library names, by the tool of the
// platform: LC_RPATH of otool -l, RPATH and RUNPATH of readelf -d.
QStringList RunPathsOf(const QString& library, QString* output) {
    const Result result = IS_MACOS ? Run("otool", {"-l", library})
                                   : Run("readelf", {"-d", "-W", library});
    *output = result.Output;
    QStringList paths;
    if (!result.Ok) {
        paths.append("the tool failed: " + result.Output);
        return paths;
    }
    const QStringList lines = result.Output.split(u'\n');
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QString line = lines[i].trimmed();
        if (IS_MACOS) {
            // "cmd LC_RPATH", "cmdsize N", "path <dir> (offset 12)".
            if (line == "cmd LC_RPATH") {
                for (qsizetype j = i + 1; j < qMin(i + 4, lines.size()); ++j) {
                    if (lines[j].trimmed().startsWith("path ")) {
                        paths.append(lines[j].trimmed());
                        break;
                    }
                }
            }
        } else if (line.contains("(RPATH)") || line.contains("(RUNPATH)")) {
            paths.append(line);
        }
    }
    return paths;
}

// The install names of the libraries a Mach-O file links, by otool -L.
QStringList InstallNamesOf(const QString& library, QString* output) {
    const Result result = Run("otool", {"-L", library});
    *output = result.Output;
    QStringList names;
    if (!result.Ok) {
        return names;
    }
    // "\t<install name> (compatibility version ..., current version ...)"; the
    // first line is the file itself.
    const QStringList lines = result.Output.split(u'\n');
    for (qsizetype i = 1; i < lines.size(); ++i) {
        const qsizetype end = lines[i].indexOf(" (compatibility version");
        if (end > 0) {
            names.append(lines[i].left(end).trimmed());
        }
    }
    return names;
}

}  // namespace

class SdkQtTierTest : public QObject {
    Q_OBJECT

private:
    // The plugin the build made, installed under Plugins_, into roostd.
    bool PutIntoRoostd() {
        return CopyTree(PluginsDir_ + "/roost-plugins/" + PLUGIN,
                        Daemon_->PluginsPath() + "/" + PLUGIN);
    }

    QString InstalledLibrary() const {
        return PluginsDir_ + "/roost-plugins/" + PLUGIN + "/" + LIBRARY_PATH;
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

    // The plugin is in roostd and in the window: its library is open and its
    // panel exists, with the module imported by the engine.
    bool LoadPanel() {
        if (!PutIntoRoostd() || !Boot()) {
            return false;
        }
        if (!QTest::qWaitFor([&] { return Natives_->IsLoaded(PLUGIN); },
                             TIMEOUT_MS) ||
            !QTest::qWaitFor(
                [&] { return Loader_->PanelTypes().contains(PANEL); },
                TIMEOUT_MS)) {
            return false;
        }
        Panel_ = Loader_->CreatePanel(PANEL);
        return Panel_ != nullptr;
    }

    QStringList Problems() {
        QStringList lines;
        for (const QJsonValue problem :
             Api_->Plugins().Plugins()["problems"].toArray()) {
            lines.append(problem.toString());
        }
        for (const auto& problem : Loader_->Problems()) {
            lines.append(problem.Plugin + ": " + problem.Message);
        }
        return lines;
    }

    // What the library wrote with the host's store: the address of its state.
    QString WrittenAddress() {
        const auto read = Api_->Store().Get(PLUGIN);
        Q_UNUSED(read)
        QString address;
        static_cast<void>(QTest::qWaitFor(
            [&] {
                address = Api_->Store()
                              .Cached(PLUGIN)
                              .value_or(QJsonObject{})
                              .value("stateAddress")
                              .toString();
                return !address.isEmpty();
            },
            TIMEOUT_MS));
        return address;
    }

    QTemporaryDir Work_;
    // The install of `sdk`, where the project finds RoostSdk.
    QTemporaryDir Sdk_;
    // The install of the plugin: roost-plugins/native-qml.
    QTemporaryDir Plugins_;
    // Where the plugin is installed: Plugins_, or the one of the parent
    // process in the child.
    QString PluginsDir_;

private slots:
    void initTestCase() {
        if (qEnvironmentVariableIsSet(CHILD_PLUGINS)) {
            PluginsDir_ = qEnvironmentVariable(CHILD_PLUGINS);
            return;
        }
        PluginsDir_ = Plugins_.path();
        QVERIFY(Work_.isValid());
        QVERIFY(Sdk_.isValid());
        QVERIFY(Plugins_.isValid());
        const Result sdk = Run(CMAKE_COMMAND,
                               {"--install", BUILD_DIR, "--prefix", Sdk_.path(),
                                "--component", "sdk"},
                               BUILD_TIMEOUT_MS);
        QVERIFY2(sdk.Ok, qPrintable(sdk.Output));
        // The compilers, the generator, the make program and the build type of
        // this build, and the Qt of this build (Qt6_DIR): the project asks for
        // Qt, and the SDK does not provide it. The SDK is found at the prefix
        // of the install and nowhere else: no package registry, no
        // CMAKE_PREFIX_PATH from the environment.
        const QString buildDir = Work_.path() + "/qml-build";
        QStringList arguments{"-S",
                              QML_SOURCE_DIR,
                              "-B",
                              buildDir,
                              "-G",
                              CMAKE_GENERATOR_NAME,
                              "-DCMAKE_C_COMPILER=" C_COMPILER,
                              "-DCMAKE_CXX_COMPILER=" CXX_COMPILER,
                              "-DCMAKE_MAKE_PROGRAM=" MAKE_PROGRAM,
                              "-DCMAKE_PREFIX_PATH=" + Sdk_.path(),
                              "-DQt6_DIR=" QT6_DIR,
                              "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
                              "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF"};
        for (const auto& [name, value] :
             {std::pair<const char*, const char*>{"CMAKE_BUILD_TYPE",
                                                  BUILD_TYPE},
              {"CMAKE_OSX_ARCHITECTURES", OSX_ARCHITECTURES},
              {"CMAKE_OSX_DEPLOYMENT_TARGET", OSX_DEPLOYMENT_TARGET}}) {
            if (qstrlen(value) != 0) {
                arguments.append(QStringLiteral("-D%1=%2").arg(
                    QLatin1String(name), QLatin1String(value)));
            }
        }
        const roost::testing::ScopedEnv noPrefixPath("CMAKE_PREFIX_PATH",
                                                     std::nullopt);
        const Result configure =
            Run(CMAKE_COMMAND, arguments, BUILD_TIMEOUT_MS);
        QVERIFY2(configure.Ok, qPrintable(configure.Output));
        // find_package took the install, not the build tree or a registry.
        QFile cache(buildDir + "/CMakeCache.txt");
        QVERIFY(cache.open(QIODevice::ReadOnly));
        QString found;
        for (const QString& line :
             QString::fromUtf8(cache.readAll()).split(u'\n')) {
            if (line.startsWith("RoostSdk_DIR:")) {
                found = line.section(u'=', 1);
            }
        }
        const QString prefix = QFileInfo(Sdk_.path()).canonicalFilePath();
        QVERIFY2(
            !found.isEmpty() &&
                QFileInfo(found).canonicalFilePath().startsWith(prefix + u'/'),
            qPrintable("RoostSdk_DIR is \"" + found + "\", not under " +
                       prefix));
        const Result build =
            Run(CMAKE_COMMAND, {"--build", buildDir}, BUILD_TIMEOUT_MS);
        QVERIFY2(build.Ok, qPrintable(build.Output));
        const Result install =
            Run(CMAKE_COMMAND,
                {"--install", buildDir, "--prefix", Plugins_.path(),
                 "--component", "roost-plugin"},
                BUILD_TIMEOUT_MS);
        QVERIFY2(install.Ok, qPrintable(install.Output));
    }

    void init() { Daemon_ = std::make_unique<roost::testing::RoostdProcess>(); }

    void cleanup() {
        if (Panel_ && Loader_) {
            Loader_->DestroyPanel(Panel_);
        }
        Panel_ = nullptr;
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

    // The installed library has no run path: Qt of the build machine is not
    // where it looks; the Qt of the process is where it finds it. (The build
    // copy has one where CMake adds it for the build tree: not every platform
    // does, so that is not asserted.)
    void TheInstalledLibraryHasNoRunPath() {
        const QString installed = InstalledLibrary();
        QVERIFY(QFileInfo::exists(installed));
        QString output;
        const QStringList paths = RunPathsOf(installed, &output);
        QVERIFY2(paths.isEmpty(), qPrintable(paths.join('\n')));
    }

    // macOS: the installed library names Qt the way the Qt of a roost.app is
    // named, by @rpath, whatever the Qt of the build machine was called (a
    // Homebrew Qt: an absolute path of every library, which dyld takes for
    // another file than the QtCore of the app, #415). And it still loads: the
    // loader resolves the names against the Qt of this process, and the
    // process has one QtCore after it. Loading the library registers its QML
    // module, which a process takes once: the load is in a child process.
    void TheInstalledLibraryNamesQtByRpathAndLoads() {
        if (!IS_MACOS) {
            QSKIP("install names are a macOS matter");
        }
        if (qEnvironmentVariableIsSet(CHILD_PLUGINS)) {
            QLibrary library(InstalledLibrary());
            library.setLoadHints(QLibrary::PreventUnloadHint);
            QVERIFY2(library.load(), qPrintable(library.errorString()));
            const QStringList qtCore = QtCoreImages();
            QVERIFY2(qtCore.size() == 1, qPrintable(qtCore.join('\n')));
            return;
        }
        QString output;
        const QStringList names = InstallNamesOf(InstalledLibrary(), &output);
        QVERIFY2(!names.isEmpty(), qPrintable(output));
        qsizetype qtNames = 0;
        for (const QString& name : names) {
            if (QFileInfo(name).fileName().startsWith("Qt")) {
                ++qtNames;
                QVERIFY2(name.startsWith("@rpath/"), qPrintable(output));
            }
        }
        // The check sees Qt in the file: QtCore and QtQml at least.
        QVERIFY2(qtNames >= 2, qPrintable(output));

        const roost::testing::ScopedEnv installed(CHILD_PLUGINS,
                                                  PluginsDir_.toUtf8());
        const Result child = Run(QCoreApplication::applicationFilePath(),
                                 {"TheInstalledLibraryNamesQtByRpathAndLoads"},
                                 BUILD_TIMEOUT_MS);
        QVERIFY2(child.Ok, qPrintable(child.Output));
    }

    // Exactly the SDK functions and the entry points of a Qt plugin, by the
    // script of the exports check, on the installed library and the installed
    // lists. Without the list of Qt's entry points the same library is not
    // what it says.
    void TheLibraryExportsTheSdkAndQtEntryPointsOnly() {
        const QString library = InstalledLibrary();
        const QString cmakeDir = Sdk_.filePath("lib/cmake/RoostSdk");
        const QString exports = cmakeDir + "/RoostSdkExports.txt";
        const QString qtExports = cmakeDir + "/RoostSdkQtExports.txt";
        const Result ok =
            Run(CMAKE_COMMAND,
                {"-DLIBRARY=" + library, "-DEXPORTS=" + exports,
                 "-DQT_EXPORTS=" + qtExports, "-P", CHECK_EXPORTS_SCRIPT});
        QVERIFY2(ok.Ok, qPrintable(ok.Output));
        const Result withoutQt =
            Run(CMAKE_COMMAND, {"-DLIBRARY=" + library, "-DEXPORTS=" + exports,
                                "-P", CHECK_EXPORTS_SCRIPT});
        QVERIFY2(!withoutQt.Ok && withoutQt.Output.contains("qt_plugin"),
                 qPrintable(withoutQt.Output));
    }

    // The manifest roost_add_plugin wrote: the library in the module's
    // directory, Qt's version and the import path.
    void TheManifestNamesTheLibraryOfTheModule() {
        QFile file(
            Plugins_.filePath("roost-plugins/" + PLUGIN + "/plugin.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonObject native = QJsonDocument::fromJson(file.readAll())
                                       .object()["native"]
                                       .toObject();
        QCOMPARE(native["library"].toString(), LIBRARY_DIR + "/libnative-qml");
        QCOMPARE(native["qmlImportPath"].toString(), QString("qml"));
        QCOMPARE(native["qt"].toString(), QStringLiteral("%1.%2")
                                              .arg(QT_VERSION_MAJOR)
                                              .arg(QT_VERSION_MINOR));
        // The qmldir names the same library, next to itself.
        QFile qmldir(Plugins_.filePath("roost-plugins/" + PLUGIN + "/" +
                                       LIBRARY_DIR + "/qmldir"));
        QVERIFY(qmldir.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(qmldir.readAll())
                    .contains("\nplugin native-qml\n"));
        // And no artefact of the build is installed.
        QDirIterator files(Plugins_.filePath("roost-plugins/" + PLUGIN),
                           QDir::Files, QDirIterator::Subdirectories);
        while (files.hasNext()) {
            QVERIFY2(!files.next().endsWith(".qrc"),
                     qPrintable(files.filePath()));
        }
    }

    // The module is imported by the panel and its type counts what the library
    // got from the host: one library, one state. In the same process: one
    // QtCore by the loader of the OS, and one image of the library for QLibrary
    // of roost and for the engine, which the address of the static of the
    // library shows: the library wrote its own through the host (init), the
    // type of the module reads its own.
    void TheModuleLoadsInOneQtAndOneImageOfTheLibrary() {
        QVERIFY(LoadPanel());
        QVERIFY2(Problems().isEmpty(), qPrintable(Problems().join('\n')));
        QTRY_COMPARE_WITH_TIMEOUT(Panel_->property("count").toInt(), 1,
                                  TIMEOUT_MS);

        const QStringList qtCore = QtCoreImages();
        QVERIFY2(qtCore.size() == 1, qPrintable(qtCore.join('\n')));

        const QString written = WrittenAddress();
        QVERIFY(!written.isEmpty());
        QCOMPARE(Panel_->property("stateAddress").toString(), written);
        const QStringList library = LoadedImagesNamed("libnative-qml");
        QVERIFY2(library.size() == 1, qPrintable(library.join('\n')));

        // A QML file of the module (QML_FILES) is read from the resources of
        // the library, at the default prefix of a module (QTP0001): the type
        // Greeting of the panel is qrc:/qt/qml/NativeQml/Fixture/Greeting.qml,
        // not the copy of the file that lies in the installed module's
        // directory (the `prefer` line of qmldir). (Here, not in a case of
        // its own: a process takes the module once.)
        QCOMPARE(Panel_->property("greeting").toString(),
                 QStringLiteral("hello from the module"));
        QCOMPARE(Panel_->property("greetingOrigin").toUrl(),
                 QUrl("qrc:/qt/qml/NativeQml/Fixture/Greeting.qml"));
    }

    // Two plugins that ship the same module URI: Qt aborts on the second
    // registration, so the window refuses the second plugin (the one that
    // comes later in the list) before it opens its library, with a problem
    // that names the URI and the first plugin. The first plugin loads and its
    // type works. In a child process: the case above took the module here.
    void TheSecondPluginOfOneModuleIsRefused() {
        if (!qEnvironmentVariableIsSet(CHILD_PLUGINS)) {
            const roost::testing::ScopedEnv installed(CHILD_PLUGINS,
                                                      PluginsDir_.toUtf8());
            const roost::testing::ScopedEnv twin(
                CHILD_TWIN, (Work_.path() + "/qml-build/twin").toUtf8());
            const Result child =
                Run(QCoreApplication::applicationFilePath(),
                    {"TheSecondPluginOfOneModuleIsRefused"}, BUILD_TIMEOUT_MS);
            QVERIFY2(child.Ok, qPrintable(child.Output));
            return;
        }
        QVERIFY(PutIntoRoostd());
        QVERIFY(CopyTree(qEnvironmentVariable(CHILD_TWIN),
                         Daemon_->PluginsPath() + "/" + TWIN));
        QVERIFY(Boot());
        QTRY_VERIFY_WITH_TIMEOUT(Natives_->IsLoaded(PLUGIN), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Loader_->PanelTypes().contains(PANEL),
                                 TIMEOUT_MS);
        // The refusal is a problem of the loader of the window; the plugin
        // after the first in the list is the one it names.
        QTRY_VERIFY_WITH_TIMEOUT(
            Problems().filter(TWIN).filter(MODULE_URI).size() == 1, TIMEOUT_MS);
        QVERIFY2(Problems().size() == 1, qPrintable(Problems().join('\n')));
        QVERIFY(!Natives_->IsLoaded(TWIN));
        Panel_ = Loader_->CreatePanel(PANEL);
        QVERIFY(Panel_ != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(Panel_->property("count").toInt(), 1,
                                  TIMEOUT_MS);
        QVERIFY(!Loader_->PanelTypes().contains(TWIN + ".counter"));
    }

    // The same, with the library roost opens not being the one the engine
    // loads: roost opens the library of the split build (another module URI,
    // the same plugin id), the module the panel imports is the installed one.
    // Two images, two statics: the addresses differ, the type of the module has
    // seen no callback, and the counter of images, which found one image of the
    // library above, finds two.
    void ALibraryOpenedFromAnotherFileIsAnotherImage() {
        if (!qEnvironmentVariableIsSet(CHILD_PLUGINS)) {
            // The engine of the case above took the module in this process.
            const roost::testing::ScopedEnv installed(CHILD_PLUGINS,
                                                      PluginsDir_.toUtf8());
            const roost::testing::ScopedEnv split(
                CHILD_SPLIT,
                (Work_.path() + "/qml-build/split/qml/NativeQml/Split/" +
                 LIBRARY_FILE)
                    .toUtf8());
            const Result child =
                Run(QCoreApplication::applicationFilePath(),
                    {"ALibraryOpenedFromAnotherFileIsAnotherImage"},
                    BUILD_TIMEOUT_MS);
            QVERIFY2(child.Ok, qPrintable(child.Output));
            return;
        }
        QVERIFY(PutIntoRoostd());
        const QString dir = Daemon_->PluginsPath() + "/" + PLUGIN;
        QVERIFY(QDir().mkpath(dir + "/lib"));
        QVERIFY(QFile::copy(qEnvironmentVariable(CHILD_SPLIT),
                            dir + "/lib/" + LIBRARY_FILE));
        QFile manifest(dir + "/plugin.json");
        QVERIFY(manifest.open(QIODevice::ReadOnly));
        QJsonObject json = QJsonDocument::fromJson(manifest.readAll()).object();
        manifest.close();
        QJsonObject native = json["native"].toObject();
        native["library"] = "lib/libnative-qml";
        json["native"] = native;
        QSaveFile out(dir + "/plugin.json");
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write(QJsonDocument(json).toJson());
        QVERIFY(out.commit());

        QVERIFY(Boot());
        QTRY_VERIFY_WITH_TIMEOUT(Natives_->IsLoaded(PLUGIN), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Loader_->PanelTypes().contains(PANEL),
                                 TIMEOUT_MS);
        Panel_ = Loader_->CreatePanel(PANEL);
        QVERIFY(Panel_ != nullptr);
        const QString written = WrittenAddress();
        QVERIFY(!written.isEmpty());
        QVERIFY2(Panel_->property("stateAddress").toString() != written,
                 qPrintable(written));
        const QStringList images = LoadedImagesNamed("libnative-qml");
        QVERIFY2(images.size() == 2, qPrintable(images.join('\n')));
    }

#ifdef Q_OS_MACOS
    // The counter of images is not blind to a second QtCore, the deliberate one
    // as #415 made it: a copy of QtCore under another install name, loaded next
    // to the one of the process. The counter finds two, so the check of
    // TheModuleLoadsInOneQtAndOneImageOfTheLibrary can fail. It stays
    // loaded to the end of the process: this case is the last.
    void TheCounterSeesASecondQtCore() {
        const QStringList before = QtCoreImages();
        QCOMPARE(before.size(), 1);
        QVERIFY(QDir().mkpath(Work_.filePath("second")));
        const QString copy = Work_.filePath("second/QtCore");
        QVERIFY(QFile::copy(before.first(), copy));
        const Result rename = Run("install_name_tool", {"-id", copy, copy});
        QVERIFY2(rename.Ok, qPrintable(rename.Output));
        const Result sign = Run("codesign", {"-f", "-s", "-", copy});
        QVERIFY2(sign.Ok, qPrintable(sign.Output));
        QLibrary library(copy);
        library.setLoadHints(QLibrary::PreventUnloadHint);
        QVERIFY2(library.load(), qPrintable(library.errorString()));
        const QStringList images = QtCoreImages();
        QVERIFY2(images.size() == 2, qPrintable(images.join('\n')));
    }
#endif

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
    QPointer<QQuickItem> Panel_;
};

QTEST_MAIN(SdkQtTierTest)
#include "sdk_qt_tier_test.moc"
