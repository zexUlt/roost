// The SDK as a package: `cmake --install --component sdk` gives the header,
// the CMake package and the licence texts and no other file, and the component
// `roost` gives none of them. A plugin outside the tree (projects/hello, C
// only) is configured with find_package(RoostSdk) against that prefix and
// built with the compiler and the generator of this build: the library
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
    }

    // A plugin outside the tree: find_package, one roost_add_plugin, build,
    // and the layout of the plugin directory.
    void HelloBuildsAgainstTheInstalledSdk() {
        const QString buildDir = Work_.path() + "/hello-build";
        const Result configure = Configure(buildDir);
        QVERIFY2(configure.Ok, qPrintable(configure.Output));
        const Result build =
            Run(CMAKE_COMMAND, {"--build", buildDir}, BUILD_TIMEOUT_MS);
        QVERIFY2(build.Ok, qPrintable(build.Output));

        const QString pluginDir = buildDir + "/hello";
        const QSet<QString> found = FilesIn(pluginDir);
        // CMake names a MODULE library .so on both systems.
        const QString library = QStringLiteral("lib/libhello.so");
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
        QCOMPARE(manifest.value("id").toString(), QString("hello"));
        QCOMPARE(manifest.value("version").toString(), QString("1.2.3"));
        // The rest of the template stays.
        QCOMPARE(manifest.value("api").toString(), QString("0"));
        const QJsonObject native = manifest.value("native").toObject();
        QCOMPARE(native.value("library").toString(), QString("lib/libhello"));
        QCOMPARE(native.value("sdk").toString(), SdkVersion());
        QCOMPARE(native.size(), 2);
    }

    // install() of the plugin directory.
    void HelloInstallsItsDirectory() {
        const QString buildDir = Work_.path() + "/hello-install-build";
        Result step = Configure(buildDir);
        QVERIFY2(step.Ok, qPrintable(step.Output));
        step = Run(CMAKE_COMMAND, {"--build", buildDir}, BUILD_TIMEOUT_MS);
        QVERIFY2(step.Ok, qPrintable(step.Output));
        QTemporaryDir target;
        QVERIFY(target.isValid());
        step = Run(CMAKE_COMMAND,
                   {"--install", buildDir, "--prefix", target.path()});
        QVERIFY2(step.Ok, qPrintable(step.Output));
        const QSet<QString> expected{"roost-plugins/hello/plugin.json",
                                     "roost-plugins/hello/lib/libhello.so"};
        const QSet<QString> found = FilesIn(target.path());
        QVERIFY2(found == expected, qPrintable(Sorted(found)));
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
