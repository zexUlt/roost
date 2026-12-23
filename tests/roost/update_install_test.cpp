// The installer of macOS (design.md §17): the swap of the running
// bundle for the one in a .dmg, on fixture bundles in a temporary directory;
// never the real /Applications. The images are made with the real hdiutil, the
// copy and the mount are the real ones. The success case and each failure that
// must leave the old bundle in place: the package changed after the check, an
// image without roost.app, a copy of another version or one without its
// executable, a copy whose code signature is missing or broken, a directory
// that is not writable (the parent, the bundle, its Contents), the atomic swap
// and its failure, a volume without it and the renames that fail there (before
// and in the middle of the swap), an image that has a link for roost.app, a
// copy that fails, a bundle with something at its top level besides Contents
// (not .DS_Store) or with a link for Contents. The directory of the
// bundle keeps its identity (device and inode) across a swap and a failed one.
// The Trash that refuses, and where the bundle is that the window may replace.

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

#include <sys/stat.h>
#ifdef Q_OS_MACOS
#include <sys/stdio.h>
#endif
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <memory>
#include <optional>

#include "qml_api/update_install.hpp"

using namespace roost;

namespace {

const QString OFFERED = QStringLiteral("9.9.9");
// The offered beta: the short version of its bundle is 9.9.10, its RoostVersion
// says the rest.
const QString BETA = QStringLiteral("9.9.10-beta.20990101.0000");
#ifdef Q_OS_MACOS
// The limit of a wait for a process or a file, not an estimate of its speed.
constexpr int TIMEOUT_MS = 10'000;
#endif

void Write(const QString& path, const QByteArray& content, bool executable) {
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(content), content.size());
    file.close();
    if (executable) {
        QVERIFY(file.setPermissions(file.permissions() | QFile::ExeOwner |
                                    QFile::ExeGroup | QFile::ExeOther));
    }
}

QByteArray Read(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// A bundle as the package has it, as far as the installer looks: Info.plist
// with a version, the two executables, and a file that says whose it is.
struct BundleSpec {
    QString Version;
    QByteArray Marker;
    bool Daemon = true;
    // Signed ad hoc, inside out as tools/package_macos.sh does (roostd, then
    // the bundle); the installer verifies the copy, whoever signed it.
    bool Signed = true;
    // A file of the bundle changed after it was signed.
    bool Tampered = false;
    // The stamp of the build (CFBundleVersion) and the full version
    // (RoostVersion), as the Info.plist of a stamped build has them; empty:
    // the key is not written, as in a bundle from before the stamp.
    QString BundleVersion = {};
    QString Full = {};
};

QString RunTool(const QString& program, const QStringList& arguments) {
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, arguments);
    if (!process.waitForFinished(120000)) {
        return QStringLiteral("%1 timed out after 120 s: %2")
            .arg(program, QString::fromUtf8(process.readAll()));
    }
    if (process.exitCode() != 0) {
        return QStringLiteral("%1 failed: %2")
            .arg(program, QString::fromUtf8(process.readAll()));
    }
    return {};
}

// hdiutil, and only hdiutil, is run again when it says "Resource busy"
// (EBUSY: "hdiutil: create failed - Resource busy", exit 1; hdiutil(1), ERRORS:
// "Used if necessary exclusive access cannot be obtained"). On a CI runner
// that happens now and then, with nothing wrong in the test (see
// actions/runner-images#7522), and the same goes for attach, detach and
// convert. It is run again until `busyLimitMs` have passed; any other failure
// is returned at once, with the text of the tool. `partial` is the file the
// call writes: it is removed before a new try, since convert does not
// overwrite.
QString RunHdiutil(const QStringList& arguments, const QString& partial = {}) {
    constexpr qint64 busyLimitMs = 60000;
    constexpr int pauseMs = 1000;
    QElapsedTimer clock;
    clock.start();
    for (;;) {
        const QString failed = RunTool("/usr/bin/hdiutil", arguments);
        if (!failed.contains("Resource busy") ||
            clock.elapsed() >= busyLimitMs) {
            return failed;
        }
        if (!partial.isEmpty()) {
            QFile::remove(partial);
        }
        QTest::qWait(pauseMs);
    }
}

void Sign(const QString& path) {
    const QString failed =
        RunTool("/usr/bin/codesign",
                {"--force", "--sign", "-", "--timestamp=none", path});
    QVERIFY2(failed.isEmpty(), qUtf8Printable(failed));
}

void MakeBundle(const QString& path, const BundleSpec& spec) {
    Write(path + "/Contents/Info.plist",
          "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
          "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
          "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
          "<plist version=\"1.0\"><dict>\n"
          "<key>CFBundleExecutable</key><string>roost</string>\n"
          "<key>CFBundleShortVersionString</key><string>" +
              spec.Version.toUtf8() + "</string>\n" +
              (spec.BundleVersion.isEmpty()
                   ? QByteArray()
                   : "<key>CFBundleVersion</key><string>" +
                         spec.BundleVersion.toUtf8() + "</string>\n") +
              (spec.Full.isEmpty() ? QByteArray()
                                   : "<key>RoostVersion</key><string>" +
                                         spec.Full.toUtf8() + "</string>\n") +
              "</dict></plist>\n",
          false);
    Write(path + "/Contents/MacOS/roost", "#!/bin/sh\nexit 0\n", true);
    if (spec.Daemon) {
        Write(path + "/Contents/MacOS/roostd", "#!/bin/sh\nexit 0\n", true);
    }
    Write(path + "/Contents/Resources/marker.txt", spec.Marker, false);
    if (spec.Signed) {
        if (spec.Daemon) {
            Sign(path + "/Contents/MacOS/roostd");
        }
        Sign(path);
    }
    if (spec.Tampered) {
        Write(path + "/Contents/Resources/marker.txt", spec.Marker + "!",
              false);
    }
}

// A .dmg of `folder`, made like tools/package_macos.sh makes its.
void MakeImage(const QString& image, const QString& folder) {
    const QString failed =
        RunHdiutil({"create", "-volname", "roost", "-srcfolder", folder, "-fs",
                    "HFS+", "-format", "UDZO", "-ov", image},
                   image);
    QVERIFY2(failed.isEmpty(), qUtf8Printable(failed));
}

// An image whose roost.app has a file that cannot be read (mode 0), which a
// copy cannot do without. hdiutil cannot make an image from such a folder, so
// the image is made writable, filled, locked and converted.
void MakeUnreadableImage(const QString& image, const QString& folder,
                         const QString& scratch) {
    const QString writable = scratch + "/writable.dmg";
    const QString mountPoint = scratch + "/writable-mount";
    QVERIFY(QDir().mkpath(mountPoint));
    QString failed = RunHdiutil({"create", "-size", "8m", "-fs", "HFS+",
                                 "-volname", "roost", "-ov", writable},
                                writable);
    QVERIFY2(failed.isEmpty(), qUtf8Printable(failed));
    failed = RunHdiutil({"attach", "-nobrowse", "-noautoopen", "-mountpoint",
                         mountPoint, writable});
    QVERIFY2(failed.isEmpty(), qUtf8Printable(failed));
    failed = RunTool("/usr/bin/ditto",
                     {folder + "/roost.app", mountPoint + "/roost.app"});
    const QString file =
        mountPoint + "/roost.app/Contents/Resources/marker.txt";
    const bool locked = QFile::setPermissions(file, QFile::Permissions());
    const QString detached = RunHdiutil({"detach", mountPoint});
    QVERIFY2(failed.isEmpty(), qUtf8Printable(failed));
    QVERIFY(locked);
    QVERIFY2(detached.isEmpty(), qUtf8Printable(detached));
    failed = RunHdiutil({"convert", writable, "-format", "UDZO", "-o", image},
                        image);
    QVERIFY2(failed.isEmpty(), qUtf8Printable(failed));
}

// The system's rename, which moves a directory.
QString Rename(const QString& from, const QString& to) {
    return std::rename(from.toLocal8Bit().constData(),
                       to.toLocal8Bit().constData()) == 0
               ? QString()
               : QStringLiteral("rename failed");
}

// The swap of a volume that has none (a non-APFS one), as renamex_np says it.
int NoSwap(const QString&, const QString&) { return ENOTSUP; }

// The system's swap of two directories, atomic; only macOS has it (the test
// is skipped elsewhere).
int SystemSwap(const QString& first, const QString& second) {
#ifdef Q_OS_MACOS
    return ::renamex_np(first.toLocal8Bit().constData(),
                        second.toLocal8Bit().constData(), RENAME_SWAP) == 0
               ? 0
               : errno;
#else
    Q_UNUSED(first);
    Q_UNUSED(second);
    return ENOTSUP;
#endif
}

// The identity of a directory, which a rename of it, or a replacement by
// another one at the same path, would change: device and inode.
struct Identity {
    dev_t Device = 0;
    ino_t Inode = 0;
    bool operator==(const Identity&) const = default;
};

Identity IdentityOf(const QString& path) {
    struct stat info{};
    if (::stat(path.toLocal8Bit().constData(), &info) != 0) {
        return {};
    }
    return {.Device = info.st_dev, .Inode = info.st_ino};
}

QByteArray Digest(const QString& path) {
    return QCryptographicHash::hash(Read(path), QCryptographicHash::Sha256)
        .toHex();
}

// Whether a volume is mounted at a path under `directory`.
bool MountedUnder(const QString& directory) {
    QProcess mount;
    mount.start("/sbin/mount", {});
    mount.waitForFinished(30000);
    return QString::fromUtf8(mount.readAllStandardOutput())
        .contains(QFileInfo(directory).canonicalFilePath());
}

}  // namespace

class UpdateInstallTest : public QObject {
    Q_OBJECT

private:
    // The image of a folder that has roost.app made by `spec`, or, without
    // `app`, other files only.
    QString Image(const QString& name, const std::optional<BundleSpec>& app) {
        const QString folder = Images_->filePath(name + "-folder");
        if (app) {
            MakeBundle(folder + "/roost.app", *app);
        } else {
            Write(folder + "/README.txt", "not an app", false);
        }
        const QString image = Images_->filePath(name + ".dmg");
        MakeImage(image, folder);
        return image;
    }

    QString Target() const { return Dir_->filePath("Applications/roost.app"); }
    QString Applications() const { return Dir_->filePath("Applications"); }

    // The names in the directory of the bundle: nothing but roost.app is left
    // by a failure.
    QStringList Apps() const {
        return QDir(Applications())
            .entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
    }

    // The request for `image` as a case copies it into the cache of its own.
    InstallRequest Request(const QString& image,
                           const QString& version = OFFERED) {
        const QString package =
            Dir_->filePath("cache/" + QFileInfo(image).fileName());
        QDir().mkpath(Dir_->filePath("cache"));
        QFile::copy(image, package);
        return {.Package = package,
                .Digest = Digest(package),
                .Version = version,
                .Target = Target(),
                .Rename = {},
                .Trash = [this](const QString& path) { return ToTrash(path); },
                .Swap = {}};
    }

    // The Trash of the case, not the user's.
    QString Trash() const { return Dir_->filePath("Trash"); }
    QString ToTrash(const QString& path) const {
        const QString to = Trash() + "/" + QFileInfo(path).fileName();
        return QDir().mkpath(Trash()) && QDir().rename(path, to) ? to
                                                                 : QString();
    }

    void CheckUnchanged() {
        QCOMPARE(Apps(), QStringList{"roost.app"});
        // The same directory, not another one at the same path.
        QVERIFY(TargetId_ == IdentityOf(Target()));
        QCOMPARE(Read(Target() + "/Contents/Resources/marker.txt"),
                 QByteArray("old"));
        // The image is detached and its mount point is gone.
        QVERIFY(!MountedUnder(Dir_->path()));
        QVERIFY(QDir(Dir_->filePath("cache"))
                    .entryList({"mount-*"}, QDir::Dirs)
                    .isEmpty());
    }

    std::unique_ptr<QTemporaryDir> Images_;
    std::unique_ptr<QTemporaryDir> Dir_;
    Identity TargetId_;
    // ROOST_SOCKET as it was before a relaunch case set it.
    std::optional<QByteArray> SocketBefore_;

private slots:
    void initTestCase() {
#ifndef Q_OS_MACOS
        QSKIP("macOS only");
#endif
        Images_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Images_->isValid());
        QVERIFY(!Image("good", BundleSpec{OFFERED, "new"}).isEmpty());
        // A good image of the offered version, but not the one that was
        // checked: what a swap of the file in the cache would put there.
        QVERIFY(!Image("swapped", BundleSpec{OFFERED, "evil"}).isEmpty());
        QVERIFY(!Image("old-version", BundleSpec{"1.2.3", "new"}).isEmpty());
        QVERIFY(
            !Image("no-daemon", BundleSpec{OFFERED, "new", false}).isEmpty());
        // The bundle of a beta says its full version in RoostVersion and has
        // the stamp as CFBundleVersion; one of another stamp is another beta.
        QVERIFY(!Image("beta", BundleSpec{"9.9.10", "new", true, true, false,
                                          "20990101.0000", BETA})
                     .isEmpty());
        QVERIFY(!Image("beta-other-stamp",
                       BundleSpec{"9.9.10", "new", true, true, false,
                                  "20990101.0001", "9.9.10-beta.20990101.0001"})
                     .isEmpty());
        // A stable of a stamped build is the version of its RoostVersion.
        QVERIFY(!Image("stamped", BundleSpec{OFFERED, "new", true, true, false,
                                             "20990101.0000", OFFERED})
                     .isEmpty());
        QVERIFY(!Image("no-app", std::nullopt).isEmpty());
        QVERIFY(!Image("unsigned", BundleSpec{OFFERED, "new", true, false})
                     .isEmpty());
        QVERIFY(!Image("tampered", BundleSpec{OFFERED, "new", true, true, true})
                     .isEmpty());
        // roost.app is a link to a good bundle in the image: not accepted.
        const QString linked = Images_->filePath("linked-folder");
        MakeBundle(linked + "/real.app", BundleSpec{OFFERED, "new"});
        QVERIFY(QFile::link("real.app", linked + "/roost.app"));
        MakeImage(Images_->filePath("linked.dmg"), linked);
        if (::geteuid() != 0) {
            const QString folder = Images_->filePath("unreadable-folder");
            MakeBundle(folder + "/roost.app", BundleSpec{OFFERED, "new"});
            MakeUnreadableImage(Images_->filePath("unreadable.dmg"), folder,
                                Images_->path());
        }
    }

    void init() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
        MakeBundle(Target(), BundleSpec{"0.0.1", "old", true, false});
        TargetId_ = IdentityOf(Target());
        QVERIFY(TargetId_.Inode != 0);
    }

    void cleanup() {
        // A case may have made the directories read-only.
        for (const QString& path :
             {Applications(), Target(), Target() + "/Contents"}) {
            QFile::setPermissions(
                path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        }
        // Set by the relaunch cases to a directory of their own.
        if (SocketBefore_) {
            qputenv("ROOST_SOCKET", *SocketBefore_);
        } else {
            qunsetenv("ROOST_SOCKET");
        }
        SocketBefore_.reset();
        Dir_.reset();
    }

    void ThisRunIsNoInstalledCopy() {
        // The test binary is in a build tree, not in a roost.app.
        QCOMPARE(installTarget(), QString());
    }

    void TheBundleIsReplaced() {
        const InstallRequest request = Request(Images_->filePath("good.dmg"));
        const auto done = installPackage(request);
        QVERIFY2(done.has_value(),
                 qUtf8Printable(done ? QString() : done.error()));
        // The new bundle is in place, whole.
        QCOMPARE(Read(Target() + "/Contents/Resources/marker.txt"),
                 QByteArray("new"));
        QVERIFY(QFileInfo(Target() + "/Contents/MacOS/roostd").isExecutable());
        // Nothing of the swap is left next to it, and the image is detached.
        QCOMPARE(Apps(), QStringList{"roost.app"});
        QVERIFY(!MountedUnder(Dir_->path()));
        QVERIFY(QDir(Dir_->filePath("cache"))
                    .entryList({"mount-*"}, QDir::Dirs)
                    .isEmpty());
        // The directory is the one the Dock holds, with the new Contents in it.
        QVERIFY(TargetId_ == IdentityOf(Target()));
        QCOMPARE(QDir(Target()).entryList(QDir::AllEntries | QDir::Hidden |
                                          QDir::NoDotAndDotDot),
                 QStringList{"Contents"});
        // The old bundle is in the Trash, whole, not deleted.
        QVERIFY(!done->Old.startsWith(Applications()));
        QVERIFY(done->Old.startsWith(Trash() + "/"));
        QCOMPARE(Read(done->Old + "/Contents/Resources/marker.txt"),
                 QByteArray("old"));
    }

    void ACopyThatIsNotValidlySignedIsNotInstalled_data() {
        QTest::addColumn<QString>("image");
        QTest::newRow("unsigned") << "unsigned.dmg";
        QTest::newRow("changed after signing") << "tampered.dmg";
    }

    void ACopyThatIsNotValidlySignedIsNotInstalled() {
        QFETCH(QString, image);
        const auto done = installPackage(Request(Images_->filePath(image)));
        QVERIFY(!done);
        // What failed, where the copy was, and that the old bundle is as it
        // was; the copy is gone.
        QVERIFY2(done.error().contains("no valid code signature"),
                 qUtf8Printable(done.error()));
        QVERIFY2(done.error().contains(Applications() + "/roost-new-"),
                 qUtf8Printable(done.error()));
        QVERIFY2(done.error().contains(Target() + " is unchanged"),
                 qUtf8Printable(done.error()));
        CheckUnchanged();
    }

    void ALinkInsteadOfTheAppIsNotInstalled() {
        const auto done =
            installPackage(Request(Images_->filePath("linked.dmg")));
        QVERIFY(!done);
        QVERIFY2(done.error().contains("has no roost.app"),
                 qUtf8Printable(done.error()));
        CheckUnchanged();
    }

    void ACopyThatFailsLeavesNothingOfTheCopy() {
        if (::geteuid() == 0) {
            QSKIP("root reads a file of mode 0");
        }
        const auto done =
            installPackage(Request(Images_->filePath("unreadable.dmg")));
        QVERIFY(!done);
        QVERIFY2(done.error().contains("cannot copy roost.app to " +
                                       Applications() + "/roost-new-"),
                 qUtf8Printable(done.error()));
        QVERIFY2(done.error().contains("ditto failed"),
                 qUtf8Printable(done.error()));
        // The half copy is removed, and the image is detached.
        CheckUnchanged();
    }

    void ATrashThatRefusesLeavesTheOldBundleBesideTheNewOne() {
        InstallRequest request = Request(Images_->filePath("good.dmg"));
        request.Trash = [](const QString&) { return QString(); };
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("roost: cannot move the old roost.app to the "
                               "Trash; it stays at .*/roost-old-"));
        const auto done = installPackage(request);
        // The update is in place, which is what counts.
        QVERIFY2(done.has_value(),
                 qUtf8Printable(done ? QString() : done.error()));
        QCOMPARE(Read(Target() + "/Contents/Resources/marker.txt"),
                 QByteArray("new"));
        QVERIFY(done->Old.startsWith(Applications() + "/roost-old-"));
        QCOMPARE(Read(done->Old + "/Contents/Resources/marker.txt"),
                 QByteArray("old"));
        QVERIFY(TargetId_ == IdentityOf(Target()));
        QCOMPARE(Apps().size(), 2);
        QVERIFY(!MountedUnder(Dir_->path()));
    }

    void APackageChangedAfterTheCheckIsNotInstalled() {
        const InstallRequest request = Request(Images_->filePath("good.dmg"));
        // The file in the cache is swapped for another image, a good one.
        QVERIFY(QFile::remove(request.Package));
        QVERIFY(QFile::copy(Images_->filePath("swapped.dmg"), request.Package));
        const auto done = installPackage(request);
        QVERIFY(!done);
        QVERIFY2(done.error().contains("does not match its line"),
                 qUtf8Printable(done.error()));
        QVERIFY2(done.error().contains(request.Package),
                 qUtf8Printable(done.error()));
        CheckUnchanged();
    }

    void AnImageWithoutTheAppIsNotInstalled() {
        const auto done =
            installPackage(Request(Images_->filePath("no-app.dmg")));
        QVERIFY(!done);
        QVERIFY2(done.error().contains("has no roost.app"),
                 qUtf8Printable(done.error()));
        CheckUnchanged();
    }

    void ACopyOfAnotherVersionIsNotInstalled() {
        const auto done =
            installPackage(Request(Images_->filePath("old-version.dmg")));
        QVERIFY(!done);
        QVERIFY2(
            done.error().contains("is version 1.2.3, not the offered 9.9.9"),
            qUtf8Printable(done.error()));
        CheckUnchanged();
    }

    // The full version of a beta is in RoostVersion: its short version, 9.9.10,
    // is not the offered 9.9.10-beta.D.T.
    void ABetaIsInstalledByItsFullVersion() {
        const auto done =
            installPackage(Request(Images_->filePath("beta.dmg"), BETA));
        QVERIFY2(done.has_value(),
                 qUtf8Printable(done ? QString() : done.error()));
        QCOMPARE(Read(Target() + "/Contents/Resources/marker.txt"),
                 QByteArray("new"));
    }

    void ABundleOfAnotherStampIsNotInstalled() {
        const auto done = installPackage(
            Request(Images_->filePath("beta-other-stamp.dmg"), BETA));
        QVERIFY(!done);
        QVERIFY2(
            done.error().contains("is version 9.9.10-beta.20990101.0001, not "
                                  "the offered 9.9.10-beta.20990101.0000"),
            qUtf8Printable(done.error()));
        CheckUnchanged();
    }

    // A bundle without RoostVersion is of its short version: that of a stable
    // is what is offered, and not that of a beta.
    void ABundleWithoutRoostVersionIsOfItsShortVersion() {
        const auto refused =
            installPackage(Request(Images_->filePath("good.dmg"), BETA));
        QVERIFY(!refused);
        QVERIFY2(refused.error().contains("is version 9.9.9, not the offered"),
                 qUtf8Printable(refused.error()));
        CheckUnchanged();
    }

    // A stable of a stamped build has the stamp as CFBundleVersion and its
    // version in RoostVersion, which is what is compared.
    void AStampedStableIsInstalledByItsRoostVersion() {
        const auto done =
            installPackage(Request(Images_->filePath("stamped.dmg")));
        QVERIFY2(done.has_value(),
                 qUtf8Printable(done ? QString() : done.error()));
    }

    // The short version of a beta bundle is the X.Y.Z of the stable that is
    // offered: only RoostVersion tells them apart. Installed by the short
    // version, a beta would take the place of the stable.
    void ABetaIsNotInstalledAsTheStableOfItsShortVersion() {
        const auto done =
            installPackage(Request(Images_->filePath("beta.dmg"), "9.9.10"));
        QVERIFY(!done);
        QVERIFY2(done.error().contains("is version " + BETA +
                                       ", not the offered 9.9.10"),
                 qUtf8Printable(done.error()));
        CheckUnchanged();
    }

    void ACopyWithoutTheDaemonIsNotInstalled() {
        const auto done =
            installPackage(Request(Images_->filePath("no-daemon.dmg")));
        QVERIFY(!done);
        QVERIFY2(done.error().contains("Contents/MacOS/roostd"),
                 qUtf8Printable(done.error()));
        CheckUnchanged();
    }

    void ADirectoryThatIsNotWritableChangesNothing() {
        if (::geteuid() == 0) {
            QSKIP("root writes through directory permissions");
        }
        const InstallRequest request = Request(Images_->filePath("good.dmg"));
        QVERIFY(QFile::setPermissions(Applications(),
                                      QFile::ReadOwner | QFile::ExeOwner));
        const auto done = installPackage(request);
        QVERIFY(!done);
        // The path, and the steps to take by hand.
        QVERIFY2(done.error().contains(Applications() + " is not writable"),
                 qUtf8Printable(done.error()));
        QVERIFY2(done.error().contains("drag roost.app into " + Applications()),
                 qUtf8Printable(done.error()));
        QVERIFY(QFile::setPermissions(Applications(), QFile::ReadOwner |
                                                          QFile::WriteOwner |
                                                          QFile::ExeOwner));
        CheckUnchanged();
    }

    void ATargetThatIsNoBundleIsRefused() {
        InstallRequest request = Request(Images_->filePath("good.dmg"));
        request.Target = Applications();
        const auto done = installPackage(request);
        QVERIFY(!done);
        QVERIFY2(done.error().contains("is not an application bundle"),
                 qUtf8Printable(done.error()));
        CheckUnchanged();
    }

    void ATopLevelEntryBesidesContentsIsRefused_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("file") << "stray.txt";
        QTest::newRow("hidden") << ".stray";
    }

    void ATopLevelEntryBesidesContentsIsRefused() {
        // A bundle of ours has only Contents; what else is there is not ours
        // to drop, and nothing is changed.
        QFETCH(QString, name);
        Write(Target() + "/" + name, "mine", false);
        const InstallRequest request = Request(Images_->filePath("good.dmg"));
        const auto done = installPackage(request);
        QVERIFY(!done);
        QVERIFY2(done.error().contains("more than a Contents directory") &&
                     done.error().contains(name) &&
                     done.error().contains("drag roost.app into"),
                 qUtf8Printable(done.error()));
        QVERIFY(QFileInfo::exists(Target() + "/" + name));
        QCOMPARE(Read(Target() + "/Contents/Resources/marker.txt"),
                 QByteArray("old"));
        QVERIFY(TargetId_ == IdentityOf(Target()));
        QVERIFY(!MountedUnder(Dir_->path()));
        QCOMPARE(Apps(), QStringList{"roost.app"});
    }

    void ARenameThatFailsLeavesTheOldBundle_data() {
        QTest::addColumn<int>("failFrom");
        QTest::addColumn<QString>("message");
        // The bundle cannot be moved aside: nothing has moved.
        QTest::newRow("first") << 1 << "is unchanged";
        // The new bundle cannot take its place, the old one is put back.
        QTest::newRow("second") << 2 << "the old";
    }

    void ARenameThatFailsLeavesTheOldBundle() {
        QFETCH(int, failFrom);
        QFETCH(QString, message);
        InstallRequest request = Request(Images_->filePath("good.dmg"));
        int calls = 0;
        // On a volume without the swap, the two renames are the way.
        request.Swap = NoSwap;
        // The renames fail from the numbered one on, one after the other,
        // except the put-back of the old bundle (the third), which works.
        request.Rename = [&](const QString& from,
                             const QString& to) -> QString {
            ++calls;
            if (calls >= failFrom && calls != 3) {
                return "forced";
            }
            return Rename(from, to);
        };
        const auto done = installPackage(request);
        QVERIFY(!done);
        QVERIFY2(
            done.error().contains("forced") && done.error().contains(message),
            qUtf8Printable(done.error()));
        CheckUnchanged();
    }

    void ARenameThatFailsAndCannotBePutBackSaysWhereTheOldBundleIs() {
        InstallRequest request = Request(Images_->filePath("good.dmg"));
        int calls = 0;
        request.Swap = NoSwap;
        request.Rename = [&](const QString& from,
                             const QString& to) -> QString {
            ++calls;
            if (calls >= 2) {
                return "forced";
            }
            return Rename(from, to);
        };
        const auto done = installPackage(request);
        QVERIFY(!done);
        QVERIFY2(done.error().contains("could not be put back"),
                 qUtf8Printable(done.error()));
        // The old Contents is where the message says, whole; the new one is
        // gone. The directory of the target is the same, without a Contents.
        QVERIFY(TargetId_ == IdentityOf(Target()));
        QVERIFY(!QFileInfo::exists(Target() + "/Contents"));
        const QStringList left =
            QDir(Applications())
                .entryList({"roost-old-*"}, QDir::Dirs | QDir::NoDotAndDotDot);
        QCOMPARE(left.size(), 1);
        const QString old = Applications() + "/" + left.first();
        QVERIFY2(done.error().contains(old + "/Contents"),
                 qUtf8Printable(done.error()));
        QCOMPARE(Read(old + "/Contents/Resources/marker.txt"),
                 QByteArray("old"));
        QVERIFY(QDir(Applications())
                    .entryList({"roost-new-*"}, QDir::Dirs)
                    .isEmpty());
    }

    // The swap is one step: the directory of the bundle and the Contents of
    // the copy keep their identity, the old Contents is whole in the Trash, and
    // the only rename is the one of the copy to roost-old-<id>.app.
    void TheSwapKeepsTheDirectoryAndTheNewContents() {
        InstallRequest request = Request(Images_->filePath("good.dmg"));
        const Identity oldContents = IdentityOf(Target() + "/Contents");
        Identity newContents;
        int swaps = 0;
        QString first;
        request.Swap = [&](const QString& a, const QString& b) {
            ++swaps;
            first = a;
            newContents = IdentityOf(b);
            return SystemSwap(a, b);
        };
        QStringList renames;
        request.Rename = [&](const QString& from, const QString& to) {
            renames.append(QFileInfo(from).fileName() + " -> " +
                           QFileInfo(to).fileName());
            return Rename(from, to);
        };
        const auto done = installPackage(request);
        QVERIFY2(done.has_value(),
                 qUtf8Printable(done ? QString() : done.error()));
        QCOMPARE(swaps, 1);
        QCOMPARE(renames.size(), 1);
        QVERIFY2(QRegularExpression(
                     "^roost-new-[^/]+\\.app -> roost-old-[^/]+\\.app$")
                     .match(renames.first())
                     .hasMatch(),
                 qUtf8Printable(renames.first()));
        QCOMPARE(first, Target() + "/Contents");
        QVERIFY(newContents.Inode != 0);
        QVERIFY(TargetId_ == IdentityOf(Target()));
        // The new Contents is the very directory of the copy, now in place;
        // the old one is the one that was.
        QVERIFY(newContents == IdentityOf(Target() + "/Contents"));
        QVERIFY(oldContents == IdentityOf(done->Old + "/Contents"));
        QCOMPARE(Read(Target() + "/Contents/Resources/marker.txt"),
                 QByteArray("new"));
        QCOMPARE(Read(done->Old + "/Contents/Resources/marker.txt"),
                 QByteArray("old"));
        QVERIFY(done->Old.startsWith(Trash() + "/"));
        QCOMPARE(Apps(), QStringList{"roost.app"});
    }

    // A volume without the swap says so by ENOTSUP or EINVAL: the two renames
    // do the same.
    void AVolumeWithoutTheSwapIsInstalledByTwoRenames_data() {
        QTest::addColumn<int>("error");
        QTest::newRow("ENOTSUP") << static_cast<int>(ENOTSUP);
        QTest::newRow("EINVAL") << static_cast<int>(EINVAL);
    }

    void AVolumeWithoutTheSwapIsInstalledByTwoRenames() {
        QFETCH(int, error);
        InstallRequest request = Request(Images_->filePath("good.dmg"));
        request.Swap = [error](const QString&, const QString&) {
            return error;
        };
        int renames = 0;
        request.Rename = [&](const QString& from, const QString& to) {
            ++renames;
            return Rename(from, to);
        };
        const auto done = installPackage(request);
        QVERIFY2(done.has_value(),
                 qUtf8Printable(done ? QString() : done.error()));
        QCOMPARE(renames, 2);
        QVERIFY(TargetId_ == IdentityOf(Target()));
        QCOMPARE(Read(Target() + "/Contents/Resources/marker.txt"),
                 QByteArray("new"));
        QCOMPARE(Read(done->Old + "/Contents/Resources/marker.txt"),
                 QByteArray("old"));
        QCOMPARE(Apps(), QStringList{"roost.app"});
    }

    // Any other failure of the swap is a failure of the swap: nothing moved,
    // and the two renames are not tried.
    void ASwapThatFailsChangesNothing() {
        InstallRequest request = Request(Images_->filePath("good.dmg"));
        request.Swap = [](const QString&, const QString&) { return EIO; };
        request.Rename = [](const QString&, const QString&) -> QString {
            return "must not be used";
        };
        const auto done = installPackage(request);
        QVERIFY(!done);
        QVERIFY2(done.error().contains("cannot swap") &&
                     done.error().contains(Target() + " is unchanged"),
                 qUtf8Printable(done.error()));
        CheckUnchanged();
    }

    void ABundleThatIsNotWritableChangesNothing_data() {
        QTest::addColumn<QString>("relative");
        QTest::newRow("bundle") << "";
        QTest::newRow("Contents") << "/Contents";
    }

    // A directory moved to another parent needs write permission itself: what
    // /Applications alone allows is not enough. The refusal comes before
    // anything is touched, and says what to do.
    void ABundleThatIsNotWritableChangesNothing() {
        if (::geteuid() == 0) {
            QSKIP("root writes through directory permissions");
        }
        QFETCH(QString, relative);
        const InstallRequest request = Request(Images_->filePath("good.dmg"));
        const QString path = Target() + relative;
        QVERIFY(
            QFile::setPermissions(path, QFile::ReadOwner | QFile::ExeOwner));
        const auto done = installPackage(request);
        QVERIFY(!done);
        QVERIFY2(
            done.error().contains(path + " is not writable by you") &&
                done.error().contains("chown") &&
                done.error().contains("drag roost.app into " + Applications()),
            qUtf8Printable(done.error()));
        CheckUnchanged();
    }

    // The Finder may write its .DS_Store into the bundle: it is not a reason to
    // refuse, and it stays.
    void ADsStoreBesideContentsIsKept() {
        Write(Target() + "/.DS_Store", "finder", false);
        const auto done =
            installPackage(Request(Images_->filePath("good.dmg")));
        QVERIFY2(done.has_value(),
                 qUtf8Printable(done ? QString() : done.error()));
        QCOMPARE(Read(Target() + "/Contents/Resources/marker.txt"),
                 QByteArray("new"));
        QCOMPARE(Read(Target() + "/.DS_Store"), QByteArray("finder"));
        QVERIFY(TargetId_ == IdentityOf(Target()));
        QCOMPARE(Apps(), QStringList{"roost.app"});
    }

    // Anything else beside the .DS_Store is still a refusal, and the message
    // lists the other thing only.
    void ADsStoreDoesNotExcuseAnotherEntry() {
        Write(Target() + "/.DS_Store", "finder", false);
        Write(Target() + "/stray.txt", "mine", false);
        const auto done =
            installPackage(Request(Images_->filePath("good.dmg")));
        QVERIFY(!done);
        QVERIFY2(done.error().contains("more than a Contents directory") &&
                     done.error().contains("(Contents, stray.txt)"),
                 qUtf8Printable(done.error()));
        QCOMPARE(Read(Target() + "/Contents/Resources/marker.txt"),
                 QByteArray("old"));
        QVERIFY(QFileInfo::exists(Target() + "/stray.txt"));
    }

    // A link for Contents is not a directory of the bundle: its own message,
    // not the one of a stray entry.
    void AContentsThatIsALinkIsRefused() {
        const QString real = Dir_->filePath("real-contents");
        QVERIFY(QDir().rename(Target() + "/Contents", real));
        QVERIFY(QFile::link(real, Target() + "/Contents"));
        const auto done =
            installPackage(Request(Images_->filePath("good.dmg")));
        QVERIFY(!done);
        QVERIFY2(done.error().contains("Contents is a symbolic link") &&
                     !done.error().contains("more than a Contents"),
                 qUtf8Printable(done.error()));
        QVERIFY(QFileInfo(Target() + "/Contents").isSymLink());
        QCOMPARE(Read(real + "/Resources/marker.txt"), QByteArray("old"));
        QVERIFY(TargetId_ == IdentityOf(Target()));
        QVERIFY(!MountedUnder(Dir_->path()));
        QCOMPARE(Apps(), QStringList{"roost.app"});
    }

    void OnlyAnInstalledCopyThatCanBeReplacedIsATarget_data() {
        QTest::addColumn<QString>("directory");
        QTest::addColumn<bool>("readOnly");
        QTest::addColumn<QString>("target");
        const QString applications = "/Applications/roost.app";
        QTest::newRow("installed")
            << applications + "/Contents/MacOS" << false << applications;
        QTest::newRow("renamed bundle")
            << "/Users/a/Apps/roost beta.app/Contents/MacOS" << false
            << "/Users/a/Apps/roost beta.app";
        QTest::newRow("build tree")
            << "/Users/a/roost/build/dev/bin" << false << QString();
        QTest::newRow("not the executable directory")
            << applications + "/Contents/Resources" << false << QString();
        QTest::newRow("no bundle")
            << "/opt/roost/Contents/MacOS" << false << QString();
        QTest::newRow("translocated")
            << "/private/var/folders/ab/xyz/AppTranslocation/"
               "5E3C9A8B-1D2F-4B7A-9C10-0123456789AB/d/roost.app/Contents/"
               "MacOS"
            << false << QString();
        QTest::newRow("read-only volume")
            << "/Volumes/roost/roost.app/Contents/MacOS" << true << QString();
        QTest::newRow("read-only even in Applications")
            << applications + "/Contents/MacOS" << true << QString();
    }

    void OnlyAnInstalledCopyThatCanBeReplacedIsATarget() {
#ifdef Q_OS_MACOS
        QFETCH(QString, directory);
        QFETCH(bool, readOnly);
        QFETCH(QString, target);
        QCOMPARE(installTargetOf(directory, readOnly), target);
#endif
    }

    // The flag the target is judged by comes from the volume itself: the
    // mounted .dmg is read-only, a directory of the case is not.
    void AMountedImageIsAReadOnlyVolume() {
#ifdef Q_OS_MACOS
        QVERIFY(!onReadOnlyVolume(Applications()));
        QTemporaryDir mountPoint;
        QVERIFY(mountPoint.isValid());
        const QString failed = RunHdiutil(
            {"attach", "-nobrowse", "-readonly", "-noautoopen", "-mountpoint",
             mountPoint.path(), Images_->filePath("good.dmg")});
        QVERIFY2(failed.isEmpty(), qUtf8Printable(failed));
        const bool readOnly =
            onReadOnlyVolume(mountPoint.path() + "/roost.app");
        const QString target = installTargetOf(
            mountPoint.path() + "/roost.app/Contents/MacOS", readOnly);
        const QString detached = RunHdiutil({"detach", mountPoint.path()});
        QVERIFY(readOnly);
        QCOMPARE(target, QString());
        QVERIFY2(detached.isEmpty(), qUtf8Printable(detached));
#endif
    }

    void ABundleThatCannotBeStartedIsReported() {
        const auto started = relaunch(Dir_->filePath("nothing/roost.app"));
        QVERIFY(!started);
        QVERIFY2(started.error().contains(Dir_->filePath("nothing/roost.app")),
                 qUtf8Printable(started.error()));
    }

private:
#ifdef Q_OS_MACOS
    // A fake `open` that writes its arguments and whether the waited process
    // still runs at the moment it is called; a running `sleep` stands for the
    // window that quits. The relaunch log goes into this case's directory.
    struct Relaunch {
        QString Open;
        QString Opened;
        QString Log;
        std::unique_ptr<QProcess> Window;
    };

    Relaunch StartFakeWindow() {
        Relaunch fake;
        const QString run = Dir_->filePath("run");
        QDir().mkpath(run);
        if (qEnvironmentVariableIsSet("ROOST_SOCKET")) {
            SocketBefore_ = qgetenv("ROOST_SOCKET");
        }
        qputenv("ROOST_SOCKET", (run + "/roostd.sock").toLocal8Bit());
        fake.Log = run + "/roost.relaunch.log";
        fake.Window = std::make_unique<QProcess>();
        fake.Window->start("/bin/sleep", {"600"});
        fake.Window->waitForStarted(TIMEOUT_MS);
        fake.Opened = Dir_->filePath("opened.txt");
        fake.Open = Dir_->filePath("open");
        QFile script(fake.Open);
        if (script.open(QIODevice::WriteOnly)) {
            script.write(QStringLiteral(
                             "#!/bin/sh\n"
                             "if kill -0 %1 2>/dev/null; then s=alive; "
                             "else s=gone; fi\n"
                             "echo \"$s $*\" > '%2.tmp' && mv '%2.tmp' '%2'\n")
                             .arg(fake.Window->processId())
                             .arg(fake.Opened)
                             .toUtf8());
            script.close();
            script.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                                  QFile::ExeOwner);
        }
        return fake;
    }

    static QString ReadAll(const QString& path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly)
                   ? QString::fromUtf8(file.readAll()).trimmed()
                   : QString();
    }
#endif

private slots:

    // The new window starts after the old one exits, without -n: a second
    // instance beside the old one gets a Dock item of its own (#728).
    void TheRelaunchOpensTheBundleAfterThisWindowExits() {
#ifdef Q_OS_MACOS
        Relaunch fake = StartFakeWindow();
        QCOMPARE(fake.Window->state(), QProcess::Running);
        const auto started = relaunchAfterExit(
            Target(), fake.Window->processId(), fake.Open, 10 * TIMEOUT_MS);
        QVERIFY2(started, qUtf8Printable(started.error_or(QString())));
        // The second step of the helper's wait is in the log only after the
        // first one ended without open: by then a helper that did not wait
        // would have run it.
        QTRY_VERIFY_WITH_TIMEOUT(
            ReadAll(fake.Log).contains(
                QStringLiteral("roost-relaunch: waiting for %1 to exit (2)")
                    .arg(fake.Window->processId())),
            TIMEOUT_MS);
        QVERIFY(!QFile::exists(fake.Opened));
        // Killed and reaped: a zombie still answers kill -0.
        fake.Window->kill();
        QVERIFY(fake.Window->waitForFinished(TIMEOUT_MS));
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(fake.Opened), TIMEOUT_MS);
        QCOMPARE(ReadAll(fake.Opened), "gone " + Target());
#endif
    }

    // A window that does not quit in time: open -n, so that the new version
    // starts all the same.
    void AWindowThatDoesNotQuitGetsANewInstance() {
#ifdef Q_OS_MACOS
        Relaunch fake = StartFakeWindow();
        QCOMPARE(fake.Window->state(), QProcess::Running);
        // Three steps of the wait, so that the helper polls before it gives up.
        const auto started = relaunchAfterExit(
            Target(), fake.Window->processId(), fake.Open, 300);
        QVERIFY2(started, qUtf8Printable(started.error_or(QString())));
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(fake.Opened), TIMEOUT_MS);
        QCOMPARE(ReadAll(fake.Opened), "alive -n " + Target());
        fake.Window->kill();
        fake.Window->waitForFinished(TIMEOUT_MS);
#endif
    }
};

QTEST_MAIN(UpdateInstallTest)
#include "update_install_test.moc"
