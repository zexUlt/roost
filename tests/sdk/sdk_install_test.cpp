// The SDK as a package: `cmake --install --component sdk` gives the header,
// the CMake package and the licence texts and no other file, and the component
// `roost` gives none of them. A plugin outside the tree (projects/hello, C
// only) is configured with find_package(RoostSdk) against that prefix and
// built with the compiler and the generator of this build (so is a tree that
// takes the SDK by add_subdirectory): the library
// exports the three functions of the SDK and nothing else, plugin.json is the
// template with the id, the version and the native key, and a request for
// another minor of the SDK fails the configure.
//
// The test installs by itself (cmake and the build directory come in as
// compile definitions), like tests/install/install_layout_test.cpp.

#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

namespace {

constexpr int INSTALL_TIMEOUT_MS = 120000;
constexpr int BUILD_TIMEOUT_MS = 120000;

#ifdef Q_OS_MACOS
constexpr bool IS_MACOS = true;
#else
constexpr bool IS_MACOS = false;
#endif

struct Result {
    bool Ok = false;
    QString Output;
};

// Runs a program to the end; Output is what it printed, errors included.
Result Run(const QString& program, const QStringList& arguments,
           int timeoutMs = INSTALL_TIMEOUT_MS) {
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

Result Install(const QString& prefix, const QString& component) {
    return Run(CMAKE_COMMAND, {"--install", BUILD_DIR, "--prefix", prefix,
                               "--component", component});
}

// The files under a directory, relative to it.
QSet<QString> FilesIn(const QString& directory) {
    QSet<QString> found;
    QDirIterator iterator(
        directory,
        QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
        QDirIterator::Subdirectories);
    while (iterator.hasNext()) {
        found.insert(QDir(directory).relativeFilePath(iterator.next()));
    }
    return found;
}

QString Sorted(const QSet<QString>& set) {
    QStringList list = set.values();
    list.sort();
    return list.join(", ");
}

// The SDK version as plugin.json spells it, from the macros of the header.
QString SdkVersion() {
    return QStringLiteral("%1.%2")
        .arg(ROOST_SDK_VERSION_MAJOR)
        .arg(ROOST_SDK_VERSION_MINOR);
}

// The files of the component `sdk`.
QSet<QString> ExpectedSdkFiles() {
    return {"include/roost/plugin.h",
            "include/roost/plugin.hpp",
            "include/roost/plugin_qt.hpp",
            "lib/cmake/RoostSdk/RoostSdkConfig.cmake",
            "lib/cmake/RoostSdk/RoostSdkConfigVersion.cmake",
            "lib/cmake/RoostSdk/RoostSdkTargets.cmake",
            "lib/cmake/RoostSdk/RoostSdkFunctions.cmake",
            "lib/cmake/RoostSdk/RoostSdkExports.txt",
            "share/doc/roost-sdk/LICENSE",
            "share/doc/roost-sdk/NOTICE"};
}

}  // namespace

class SdkInstallTest : public QObject {
    Q_OBJECT

    // The configure of projects/hello against the installed SDK, with the
    // compiler and the generator of this build.
    Result Configure(const QString& buildDir,
                     const QStringList& more = {}) const {
        const QStringList arguments{"-S",
                                    HELLO_SOURCE_DIR,
                                    "-B",
                                    buildDir,
                                    "-G",
                                    CMAKE_GENERATOR_NAME,
                                    "-DCMAKE_C_COMPILER=" C_COMPILER,
                                    "-DCMAKE_MAKE_PROGRAM=" MAKE_PROGRAM,
                                    "-DCMAKE_PREFIX_PATH=" + Prefix_.path()};
        return Run(CMAKE_COMMAND, arguments + more);
    }

    // The names a library exports, as the linker made them.
    static QSet<QString> DynamicExports(const QString& library) {
        const Result nm =
            Run("nm", IS_MACOS ? QStringList{"-gU", library}
                               : QStringList{"-D", "--defined-only", library});
        QSet<QString> names;
        if (!nm.Ok) {
            names.insert("nm failed: " + nm.Output);
            return names;
        }
        for (const QString& line : nm.Output.split(u'\n', Qt::SkipEmptyParts)) {
            QString name = line.section(u' ', -1);
            if (IS_MACOS && name.startsWith(u'_')) {
                name.remove(0, 1);
            }
            names.insert(name);
        }
        return names;
    }

    // The library as roost looks for it: .dylib on macOS, .so on Linux.
    static QString LibraryName(const QString& id) {
        return "lib" + id + (IS_MACOS ? ".dylib" : ".so");
    }

    // The plugin directory <pluginDir>: its files, the three exports and
    // plugin.json (the template with id, version and native).
    void CheckPlugin(const QString& pluginDir, const QString& id,
                     const QString& version) const {
        const QSet<QString> found = FilesIn(pluginDir);
        const QString library = "lib/" + LibraryName(id);
        const QSet<QString> expected{"plugin.json", library};
        QVERIFY2(found == expected,
                 qPrintable("missing: " + Sorted(expected - found) +
                            "; unexpected: " + Sorted(found - expected)));

        // Only the three functions of the SDK are exported.
        const QSet<QString> exports = DynamicExports(pluginDir + "/" + library);
        const QSet<QString> functions{"roost_plugin_query", "roost_plugin_init",
                                      "roost_plugin_shutdown"};
        QVERIFY2(exports == functions, qPrintable(Sorted(exports)));

        QFile manifestFile(pluginDir + "/plugin.json");
        QVERIFY(manifestFile.open(QIODevice::ReadOnly));
        QJsonParseError error;
        const QJsonObject manifest =
            QJsonDocument::fromJson(manifestFile.readAll(), &error).object();
        QCOMPARE(error.error, QJsonParseError::NoError);
        QCOMPARE(manifest.value("id").toString(), id);
        QCOMPARE(manifest.value("version").toString(), version);
        // The rest of the template stays, a `$<` and a ${} in it as text.
        QCOMPARE(manifest.value("api").toString(), QString("0"));
        QCOMPARE(manifest.value("description").toString(),
                 QString("text with $<1:a generator expression> and "
                         "${a_variable}"));
        const QJsonObject native = manifest.value("native").toObject();
        QCOMPARE(native.value("library").toString(), "lib/lib" + id);
        QCOMPARE(native.value("sdk").toString(), SdkVersion());
        QCOMPARE(native.size(), 2);
    }

    QTemporaryDir Prefix_;
    QTemporaryDir Work_;

private slots:
    void initTestCase() {
        QVERIFY(Prefix_.isValid());
        QVERIFY(Work_.isValid());
        const Result install = Install(Prefix_.path(), "sdk");
        QVERIFY2(install.Ok, qPrintable(install.Output));
    }

    void SdkComponentHasExactlyTheFilesOfTheSdk() {
        const QSet<QString> found = FilesIn(Prefix_.path());
        const QSet<QString> expected = ExpectedSdkFiles();
        QVERIFY2(found == expected,
                 qPrintable("missing: " + Sorted(expected - found) +
                            "; unexpected: " + Sorted(found - expected)));
    }

    void RoostComponentHasNoneOfThem() {
        QTemporaryDir other;
        QVERIFY(other.isValid());
        const Result install = Install(other.path(), "roost");
        QVERIFY2(install.Ok, qPrintable(install.Output));
        const QSet<QString> found = FilesIn(other.path());
        QVERIFY(!found.isEmpty());
        QSet<QString> leaked;
        for (const QString& file : ExpectedSdkFiles()) {
            for (const QString& name : found) {
                if (name == file || name.endsWith("/" + file)) {
                    leaked.insert(name);
                }
            }
        }
        QVERIFY2(leaked.isEmpty(), qPrintable("in roost: " + Sorted(leaked)));

        // Nor does a file of the SDK sit in the unnamed component, which
        // every install() without COMPONENT lands in.
        QTemporaryDir unnamed;
        QVERIFY(unnamed.isValid());
        const Result none = Install(unnamed.path(), "Unspecified");
        QVERIFY2(none.Ok, qPrintable(none.Output));
        QVERIFY2(
            FilesIn(unnamed.path()).isEmpty(),
            qPrintable("in Unspecified: " + Sorted(FilesIn(unnamed.path()))));
    }

    // A plugin outside the tree: find_package, one roost_add_plugin, build,
    // the layout of the plugin directory, plugin.json, and install().
    void HelloBuildsAgainstTheInstalledSdk() {
        const QString buildDir = Work_.path() + "/hello-build";
        const Result configure = Configure(buildDir);
        QVERIFY2(configure.Ok, qPrintable(configure.Output));
        const Result build =
            Run(CMAKE_COMMAND, {"--build", buildDir}, BUILD_TIMEOUT_MS);
        QVERIFY2(build.Ok, qPrintable(build.Output));
        CheckPlugin(buildDir + "/hello", "hello", "1.2.3");

        // The version file is for a package of a header and CMake code: it
        // does not look at the pointer size of the project.
        QFile versionFile(Prefix_.path() +
                          "/lib/cmake/RoostSdk/RoostSdkConfigVersion.cmake");
        QVERIFY(versionFile.open(QIODevice::ReadOnly));
        QVERIFY(!versionFile.readAll().contains("CMAKE_SIZEOF_VOID_P"));

        // install() of the plugin directory: all of it is in roost-plugin,
        // none in the unnamed component.
        QTemporaryDir target;
        QVERIFY(target.isValid());
        const QSet<QString> expected{
            "roost-plugins/hello/plugin.json",
            "roost-plugins/hello/lib/" + LibraryName("hello")};
        for (const QString& component : {QString("roost-plugin"), QString()}) {
            QStringList arguments{"--install", buildDir, "--prefix",
                                  target.path()};
            if (!component.isEmpty()) {
                arguments << "--component" << component;
            }
            const Result install = Run(CMAKE_COMMAND, arguments);
            QVERIFY2(install.Ok, qPrintable(install.Output));
            const QSet<QString> found = FilesIn(target.path());
            QVERIFY2(found == expected, qPrintable(Sorted(found)));
        }
        QTemporaryDir unnamed;
        QVERIFY(unnamed.isValid());
        const Result none =
            Run(CMAKE_COMMAND, {"--install", buildDir, "--prefix",
                                unnamed.path(), "--component", "Unspecified"});
        QVERIFY2(none.Ok, qPrintable(none.Output));
        QVERIFY2(FilesIn(unnamed.path()).isEmpty(),
                 qPrintable(Sorted(FilesIn(unnamed.path()))));

        // COMPONENT names the one install() of the plugin goes to.
        const Result other = Configure(Work_.path() + "/hello-component",
                                       {"-DHELLO_COMPONENT=elsewhere"});
        QVERIFY2(other.Ok, qPrintable(other.Output));
        const Result otherBuild =
            Run(CMAKE_COMMAND, {"--build", Work_.path() + "/hello-component"},
                BUILD_TIMEOUT_MS);
        QVERIFY2(otherBuild.Ok, qPrintable(otherBuild.Output));
        QTemporaryDir chosen;
        QVERIFY(chosen.isValid());
        const Result chosenInstall =
            Run(CMAKE_COMMAND,
                {"--install", Work_.path() + "/hello-component", "--prefix",
                 chosen.path(), "--component", "roost-plugin"});
        QVERIFY2(chosenInstall.Ok, qPrintable(chosenInstall.Output));
        QVERIFY2(FilesIn(chosen.path()).isEmpty(),
                 qPrintable(Sorted(FilesIn(chosen.path()))));
        const Result chosenInstall2 =
            Run(CMAKE_COMMAND,
                {"--install", Work_.path() + "/hello-component", "--prefix",
                 chosen.path(), "--component", "elsewhere"});
        QVERIFY2(chosenInstall2.Ok, qPrintable(chosenInstall2.Output));
        QCOMPARE(FilesIn(chosen.path()).size(), 2);
    }

    // The tree that takes the SDK by add_subdirectory(sdk): the same layout,
    // exports and manifest, and the install of the SDK stays in `sdk`.
    void InTreeBuildsWithAddSubdirectory() {
        const QString buildDir = Work_.path() + "/intree-build";
        const Result configure =
            Run(CMAKE_COMMAND,
                {"-S", INTREE_SOURCE_DIR, "-B", buildDir, "-G",
                 CMAKE_GENERATOR_NAME, "-DCMAKE_C_COMPILER=" C_COMPILER,
                 "-DCMAKE_MAKE_PROGRAM=" MAKE_PROGRAM,
                 "-DINTREE_SDK_SOURCE_DIR=" SDK_SOURCE_DIR,
                 "-DINTREE_SDK_PREFIX=" + Prefix_.path()});
        QVERIFY2(configure.Ok, qPrintable(configure.Output));
        const Result build =
            Run(CMAKE_COMMAND, {"--build", buildDir}, BUILD_TIMEOUT_MS);
        QVERIFY2(build.Ok, qPrintable(build.Output));
        CheckPlugin(buildDir + "/intree", "intree", "4.5.6");

        QTemporaryDir target;
        QVERIFY(target.isValid());
        const Result install =
            Run(CMAKE_COMMAND, {"--install", buildDir, "--prefix",
                                target.path(), "--component", "roost-plugin"});
        QVERIFY2(install.Ok, qPrintable(install.Output));
        const QSet<QString> expected{
            "roost-plugins/intree/plugin.json",
            "roost-plugins/intree/lib/" + LibraryName("intree")};
        QVERIFY2(FilesIn(target.path()) == expected,
                 qPrintable(Sorted(FilesIn(target.path()))));
        QTemporaryDir sdk;
        QVERIFY(sdk.isValid());
        const Result sdkInstall =
            Run(CMAKE_COMMAND, {"--install", buildDir, "--prefix", sdk.path(),
                                "--component", "sdk"});
        QVERIFY2(sdkInstall.Ok, qPrintable(sdkInstall.Output));
        QVERIFY2(FilesIn(sdk.path()) == ExpectedSdkFiles(),
                 qPrintable(Sorted(FilesIn(sdk.path()))));
    }

    // 0.x: the minor is the ABI, so 0.2 does not match an SDK of 0.1, and the
    // message says which version is installed.
    void OtherMinorFailsTheConfigure() {
        const Result configure =
            Configure(Work_.path() + "/hello-0.2", {"-DHELLO_SDK_VERSION=0.2"});
        QVERIFY2(!configure.Ok, qPrintable(configure.Output));
        QVERIFY2(configure.Output.contains("requested version \"0.2\""),
                 qPrintable(configure.Output));
        QVERIFY2(configure.Output.contains("version: " + SdkVersion()),
                 qPrintable(configure.Output));
    }
};

QTEST_MAIN(SdkInstallTest)
#include "sdk_install_test.moc"
