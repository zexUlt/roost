// templates/plugin-native: the template of the SDK, as installed in the
// component `sdk`, copied with another id (changed in CMakeLists.txt only),
// built against the installed SDK and the Qt of this build, put into the
// plugins directory of the real roostd; the library opens and its panel opens
// in a window with the real PanelSlot, the Shell and the PluginLoader
// (patterns: tests/roost/plugin_template_test.cpp for the template and the
// panel, tests/sdk/sdk_qt_tier_test.cpp for the build of a plugin of the Qt
// tier). The plugin is not built with sanitizers: UBSan, which modules cannot
// load (#452), is not in its flags.
//
// A process takes a QML module once, so the one case that opens the panel is
// the only one here that makes an engine.

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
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

// The id of the copy, not the one the template has.
const QString COPY_ID = QStringLiteral("my-native-notes");
const QString PANEL = COPY_ID + ".hello";
// Where the template is in the installed SDK.
const QString TEMPLATE_IN_SDK =
    QStringLiteral("share/roost-sdk/templates/plugin-native");
// The URI of the QML module of the copy, not the one the template has; the
// module directory follows it.
const QString COPY_URI = QStringLiteral("MyNativeNotes");
const QString MODULE_DIR = "qml/" + COPY_URI;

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

// The prefix of the Qt of this build: Qt6_DIR is <prefix>/lib/cmake/Qt6.
QString QtPrefix() {
    return QDir::cleanPath(QStringLiteral(QT6_DIR "/../../.."));
}

QByteArray ReadFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

bool WriteFile(const QString& path, const QByteArray& content) {
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) &&
           file.write(content) == content.size() && file.commit();
}

// The window of the shell's kind with one slot, for the panel under test. The
// slot is the real PanelSlot; the properties are the ones Shell writes.
QByteArray WindowFor(const QString& panel) {
    return QByteArray(R"(
import QtQuick
import Roost.Shell
Window {
    property string connection: "connecting"
    property string connectionMessage: ""
    property var problems: []
    signal retryRequested
    width: 400
    height: 300
    visible: true
    PanelSlot {
        objectName: "panelSlot"
        panelType: "@PANEL@"
        anchors.fill: parent
    }
}
)")
        .replace("@PANEL@", panel.toUtf8());
}

}  // namespace

class PluginNativeTemplateTest : public QObject {
    Q_OBJECT

private:
    QString Library() const {
        return Plugins_.filePath("roost-plugins/" + COPY_ID + "/" + MODULE_DIR +
                                 "/lib" + COPY_ID +
#ifdef Q_OS_MACOS
                                 ".dylib"
#else
                                 ".so"
#endif
        );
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
        window.setData(WindowFor(PANEL), QUrl());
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

    QQuickItem* Slot() { return Window_->findChild<QQuickItem*>("panelSlot"); }

    QQuickItem* Panel() {
        return Slot()->property("panel").value<QQuickItem*>();
    }

    QString TextOf(const char* name) {
        auto* text = Panel() == nullptr ? nullptr
                                        : Panel()->findChild<QQuickItem*>(name);
        return text == nullptr ? QStringLiteral("(none)")
                               : text->property("text").toString();
    }

    QJsonArray Listed() {
        return Api_->Plugins().Plugins()["plugins"].toArray();
    }

    QTemporaryDir Work_;
    // The install of `sdk`, where the copy finds RoostSdk and the template is.
    QTemporaryDir Sdk_;
    // The install of the copy: roost-plugins/<COPY_ID>.
    QTemporaryDir Plugins_;
    // The old id and the old module URI, read from the template.
    QString TemplateId_;
    QString TemplateUri_;

private slots:
    void initTestCase() {
        QVERIFY(Work_.isValid());
        QVERIFY(Sdk_.isValid());
        QVERIFY(Plugins_.isValid());
        const Result sdk = Run(CMAKE_COMMAND,
                               {"--install", BUILD_DIR, "--prefix", Sdk_.path(),
                                "--component", "sdk"},
                               BUILD_TIMEOUT_MS);
        QVERIFY2(sdk.Ok, qPrintable(sdk.Output));

        // The copy of the installed template; the id is changed in
        // CMakeLists.txt only.
        const QString copy = Work_.path() + "/copy";
        QVERIFY(CopyTree(Sdk_.filePath(TEMPLATE_IN_SDK), copy));
        const QString cmakeLists = copy + "/CMakeLists.txt";
        QString text = QString::fromUtf8(ReadFile(cmakeLists));
        const QRegularExpression setId(
            QStringLiteral(R"(^set\(PLUGIN_ID ([a-z][a-z0-9_-]*)\)$)"),
            QRegularExpression::MultilineOption);
        const QRegularExpressionMatch match = setId.match(text);
        QVERIFY2(match.hasMatch(), "the template has no set(PLUGIN_ID <id>)");
        TemplateId_ = match.captured(1);
        QVERIFY(TemplateId_ != COPY_ID);
        QCOMPARE(text.count(TemplateId_), 1);
        text.replace(match.captured(0), "set(PLUGIN_ID " + COPY_ID + ")");
        QVERIFY(WriteFile(cmakeLists, text.toUtf8()));

        // The module URI, as README says: in CMakeLists.txt (QML_MODULE) and
        // in the import of HelloPanel.qml.
        const QRegularExpression moduleUri(
            QStringLiteral(R"(QML_MODULE ([A-Za-z][A-Za-z0-9_.]*))"));
        const QRegularExpressionMatch uriMatch = moduleUri.match(text);
        QVERIFY2(uriMatch.hasMatch(), "the template has no QML_MODULE <URI>");
        TemplateUri_ = uriMatch.captured(1);
        QVERIFY(TemplateUri_ != COPY_URI);
        text.replace(uriMatch.captured(0), "QML_MODULE " + COPY_URI);
        QVERIFY(WriteFile(cmakeLists, text.toUtf8()));
        const QString panelFile = copy + "/qml/HelloPanel.qml";
        QString panel = QString::fromUtf8(ReadFile(panelFile));
        const QString oldImport = "import " + TemplateUri_ + "\n";
        QCOMPARE(panel.count(oldImport), 1);
        panel.replace(oldImport, "import " + COPY_URI + "\n");
        QVERIFY(WriteFile(panelFile, panel.toUtf8()));

        // Nothing else in the copy names the old id; the old URI is named
        // nowhere but the READMEs, which say where it is.
        QDirIterator files(copy, QDir::Files, QDirIterator::Subdirectories);
        QStringList named;
        while (files.hasNext()) {
            const QString path = files.next();
            const QByteArray content = ReadFile(path);
            if (content.contains(TemplateId_.toUtf8())) {
                named.append(path);
            }
            if (!QFileInfo(path).fileName().startsWith("README") &&
                content.contains(TemplateUri_.toUtf8())) {
                named.append(path);
            }
        }
        QVERIFY2(named.isEmpty(),
                 qPrintable("the id or the URI of the template is in " +
                            named.join(", ")));

        const QString buildDir = Work_.path() + "/build";
        QStringList arguments{
            "-S", copy, "-B", buildDir, "-G", CMAKE_GENERATOR_NAME,
            "-DCMAKE_C_COMPILER=" C_COMPILER,
            "-DCMAKE_CXX_COMPILER=" CXX_COMPILER,
            "-DCMAKE_MAKE_PROGRAM=" MAKE_PROGRAM,
            // As README step 3: the SDK and the Qt.
            "-DCMAKE_PREFIX_PATH=" + Sdk_.path() + ";" + QtPrefix(),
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

    // What roost_add_plugin wrote for the copy: its id, the panel of the
    // template and the library in the directory of the module.
    void TheInstalledManifestHasTheIdOfTheCopy() {
        const QJsonObject manifest =
            QJsonDocument::fromJson(
                ReadFile(Plugins_.filePath("roost-plugins/" + COPY_ID +
                                           "/plugin.json")))
                .object();
        QCOMPARE(manifest["id"].toString(), COPY_ID);
        QCOMPARE(manifest["native"].toObject()["library"].toString(),
                 MODULE_DIR + "/lib" + COPY_ID);
        QVERIFY(QFileInfo::exists(Library()));
        QVERIFY(QFileInfo::exists(Plugins_.filePath("roost-plugins/" + COPY_ID +
                                                    "/qml/HelloPanel.qml")));
    }

    void CopyWithAnotherIdLoadsAndItsPanelOpens() {
        QVERIFY(Daemon_->IsValid());
        QVERIFY(CopyTree(Plugins_.filePath("roost-plugins/" + COPY_ID),
                         Daemon_->PluginsPath() + "/" + COPY_ID));
        QVERIFY(Boot());
        QTRY_VERIFY_WITH_TIMEOUT(Api_->Plugins().IsLoaded(), TIMEOUT_MS);

        // roostd: the copy is there under its id, alone, and nothing is wrong.
        QCOMPARE(Listed().size(), 1);
        QCOMPARE(Listed().first().toObject()["id"].toString(), COPY_ID);
        const QJsonArray problems =
            Api_->Plugins().Plugins()["problems"].toArray();
        QVERIFY2(problems.isEmpty(),
                 qPrintable(QJsonDocument(problems).toJson()));

        // The window: the library is open, the panel is in the slot, and it
        // shows what the window gave it. The panel imports the module of the
        // library and makes its C++ type, so a missing module is no panel.
        QTRY_VERIFY_WITH_TIMEOUT(Natives_->IsLoaded(COPY_ID), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Panel() != nullptr, TIMEOUT_MS);
        QVERIFY(Loader_->Problems().isEmpty());
        QCOMPARE(Slot()->property("error").toString(), QString());
        QVERIFY(QTest::qWaitForWindowExposed(Window_.get()));
        QVERIFY(Panel()->isVisible());
        QVERIFY(Panel()->width() > 0 && Panel()->height() > 0);
        QCOMPARE(TextOf("pluginIdText"), "Plugin " + COPY_ID);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("connectionText"),
                                  QString("connected to roostd"), TIMEOUT_MS);

        // The text follows the connection: it is not a constant.
        QVERIFY(Daemon_->Stop());
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("connectionText"),
                                  QString("not connected"), TIMEOUT_MS);
    }

private:
    std::unique_ptr<roost::testing::RoostdProcess> Daemon_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    RoostSingleton* Singleton_ = nullptr;
    std::unique_ptr<QQuickWindow> Window_;
    std::unique_ptr<sdk_host::NativePlugins> Natives_;
    std::unique_ptr<PluginLoader> Loader_;
    std::unique_ptr<Shell> Shell_;
};

QTEST_MAIN(PluginNativeTemplateTest)
#include "plugin_native_template_test.moc"
