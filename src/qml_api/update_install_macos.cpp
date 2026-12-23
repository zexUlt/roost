// The installer of macOS (design.md §17): the .dmg is mounted read-only
// at a directory of ours, roost.app is copied with ditto next to the running
// bundle under a temporary name, the image is detached, the copy is checked,
// and the Contents of the two bundles trade places by rename: the directory of
// the running bundle stays. Every step before the swap leaves the running
// bundle alone; a failed swap puts it back.

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QUuid>
#include <QtLogging>

#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stdio.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>

#include "core/protocol.hpp"
#include "core/update_verify.hpp"
#include "qml_api/update_install.hpp"

namespace roost {

namespace {

constexpr auto HDIUTIL = "/usr/bin/hdiutil";
constexpr auto DITTO = "/usr/bin/ditto";
constexpr auto OPEN = "/usr/bin/open";
constexpr auto CODESIGN = "/usr/bin/codesign";
// The tool tools/package_macos.sh reads Info.plist with.
constexpr auto PLIST_BUDDY = "/usr/libexec/PlistBuddy";
constexpr auto APP_IN_IMAGE = "roost.app";
constexpr int QUICK_MS = 30'000;
constexpr int ATTACH_MS = 120'000;
constexpr int COPY_MS = 600'000;
constexpr qsizetype OUTPUT_TAIL = 400;
// How long the relaunch waits for this window to quit.
constexpr int RELAUNCH_WAIT_MS = 30'000;

// What a failed tool said, short enough for a line.
QString tail(const QByteArray& output) {
    const QString text = QString::fromUtf8(output).trimmed();
    return text.size() > OUTPUT_TAIL
               ? QStringLiteral("...") + text.last(OUTPUT_TAIL)
               : text;
}

// Runs a tool to its end: its output (the error stream too) on success, why
// not otherwise. The tool's stdin is empty: a license prompt of an image is
// answered by the end of input, with a refusal.
std::expected<QByteArray, QString> run(const QString& program,
                                       const QStringList& arguments,
                                       int timeoutMs) {
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.setStandardInputFile(QProcess::nullDevice());
    process.start(program, arguments);
    if (!process.waitForStarted(QUICK_MS)) {
        return std::unexpected(QStringLiteral("cannot run %1: %2")
                                   .arg(program, process.errorString()));
    }
    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        process.waitForFinished(QUICK_MS);
        return std::unexpected(QStringLiteral("%1 did not finish in %2 s")
                                   .arg(QFileInfo(program).fileName())
                                   .arg(timeoutMs / 1000));
    }
    const QByteArray output = process.readAll();
    if (process.exitStatus() != QProcess::NormalExit ||
        process.exitCode() != 0) {
        return std::unexpected(
            QStringLiteral("%1 failed: %2")
                .arg(QFileInfo(program).fileName(), tail(output)));
    }
    return output;
}

QString systemRename(const QString& from, const QString& to) {
    if (std::rename(from.toLocal8Bit().constData(),
                    to.toLocal8Bit().constData()) == 0) {
        return {};
    }
    return QString::fromLocal8Bit(std::strerror(errno));
}

// The two paths trade places in one atomic step (APFS; HFS+ and exFAT answer
// ENOTSUP, FAT ignores the flag and answers ENOTEMPTY, a refusal with nothing
// changed); 0, or the errno.
int systemSwap(const QString& first, const QString& second) {
    return ::renamex_np(first.toLocal8Bit().constData(),
                        second.toLocal8Bit().constData(), RENAME_SWAP) == 0
               ? 0
               : errno;
}

// A volume without the swap says so by one of these; any other failure is a
// failure of the swap itself.
bool swapUnsupported(int error) {
    return error == ENOTSUP || error == EINVAL || error == ENOSYS;
}

// The old bundle goes to the Trash by the system's API, not deleted: the user
// keeps what they had. If the Trash refuses it, it stays where it is: the
// update is in place, which is what counts.
InstallDone trashOld(const InstallRequest& request, const QString& old) {
    const auto trash = request.Trash ? request.Trash : [](const QString& path) {
        QString inTrash;
        return QFile::moveToTrash(path, &inTrash) ? inTrash : QString();
    };
    if (const QString inTrash = trash(old); !inTrash.isEmpty()) {
        return InstallDone{.Old = inTrash};
    }
    qWarning(
        "roost: cannot move the old roost.app to the Trash; it stays at %s",
        qUtf8Printable(old));
    return InstallDone{.Old = old};
}

// The image while it is mounted; always detached, at the latest at the end of
// the scope.
class Mount {
public:
    Mount() = default;
    Mount(const Mount&) = delete;
    Mount& operator=(const Mount&) = delete;
    ~Mount() { detach(); }

    // `directory` is made by the caller and is ours.
    std::expected<void, QString> attach(const QString& package,
                                        const QString& directory) {
        Directory_ = directory;
        const auto attached =
            run(HDIUTIL,
                {QStringLiteral("attach"), QStringLiteral("-nobrowse"),
                 QStringLiteral("-readonly"), QStringLiteral("-noautoopen"),
                 QStringLiteral("-mountpoint"), directory, package},
                ATTACH_MS);
        if (!attached) {
            // Nothing is mounted by a failed attach.
            QDir().rmdir(directory);
            Directory_.clear();
            return std::unexpected(attached.error());
        }
        Mounted_ = true;
        return {};
    }

    // Detaches, forced if it must be, and removes the directory. A mount that
    // stays is a warning: it does not undo a good install.
    void detach() {
        if (!Mounted_) {
            return;
        }
        Mounted_ = false;
        auto detached =
            run(HDIUTIL, {QStringLiteral("detach"), Directory_}, QUICK_MS);
        if (!detached) {
            detached = run(HDIUTIL,
                           {QStringLiteral("detach"), QStringLiteral("-force"),
                            Directory_},
                           QUICK_MS);
        }
        if (!detached) {
            qWarning(
                "roost: cannot detach the image mounted at %s: %s; it stays "
                "mounted",
                qUtf8Printable(Directory_), qUtf8Printable(detached.error()));
            return;
        }
        // rmdir, never a recursive delete: if the volume were still there,
        // this would be its files.
        QDir().rmdir(Directory_);
    }

private:
    QString Directory_;
    bool Mounted_ = false;
};

// Whether the bundle at `path` is a roost.app of `version`: the plist, the
// executables of the window and the daemon, and the version the plist says.
std::expected<void, QString> checkBundle(const QString& path,
                                         const QString& version) {
    const QString plist = path + QStringLiteral("/Contents/Info.plist");
    if (!QFileInfo(plist).isFile()) {
        return std::unexpected(
            QStringLiteral("the copy of roost.app has no Contents/Info.plist"));
    }
    for (const QString& name :
         {QStringLiteral("roost"), QStringLiteral("roostd")}) {
        const QFileInfo file(path + QStringLiteral("/Contents/MacOS/") + name);
        if (!file.isFile() || !file.isExecutable()) {
            return std::unexpected(
                QStringLiteral("the copy of roost.app has no executable "
                               "Contents/MacOS/%1")
                    .arg(name));
        }
    }
    // The full version, a beta's too, is RoostVersion; a bundle of a release
    // from before that key has only the short version, which is its version.
    auto said = run(
        PLIST_BUDDY,
        {QStringLiteral("-c"), QStringLiteral("Print :RoostVersion"), plist},
        QUICK_MS);
    if (!said) {
        said = run(PLIST_BUDDY,
                   {QStringLiteral("-c"),
                    QStringLiteral("Print :CFBundleShortVersionString"), plist},
                   QUICK_MS);
    }
    if (!said) {
        return std::unexpected(
            QStringLiteral("cannot read the version of the copy of roost.app: "
                           "%1")
                .arg(said.error()));
    }
    const QString found = QString::fromUtf8(*said).trimmed();
    if (found != version) {
        return std::unexpected(
            QStringLiteral("the roost.app in the package is version %1, not "
                           "the offered %2")
                .arg(found, version));
    }
    return {};
}

QString manualSteps(const QString& directory) {
    return QStringLiteral(
               "Nothing was changed. To update by hand: download the .dmg from "
               "the release page, open it and drag roost.app into %1, "
               "replacing the old one.")
        .arg(directory);
}

}  // namespace

QString installTargetOf(const QString& executableDirectory, bool readOnly) {
    // <name>.app/Contents/MacOS/<executable>: the window of an installed copy.
    // A build tree's roost/bin/roost is not one.
    // Text only: the directory need not exist.
    const QString clean = QDir::cleanPath(executableDirectory);
    const QStringList parts = clean.split(QLatin1Char('/'));
    if (parts.size() < 3 || parts.last() != QStringLiteral("MacOS") ||
        parts.at(parts.size() - 2) != QStringLiteral("Contents") ||
        !parts.at(parts.size() - 3).endsWith(QStringLiteral(".app"))) {
        return {};
    }
    const QString bundle =
        QStringList(parts.first(parts.size() - 2)).join(QLatin1Char('/'));
    // A bundle started from a downloaded .dmg or a quarantined download is run
    // by the system from a randomized read-only copy: the path is not where the
    // user keeps it, and a swap there replaces nothing they have.
    if (readOnly || bundle.contains(QStringLiteral("/AppTranslocation/"))) {
        return {};
    }
    return bundle;
}

bool onReadOnlyVolume(const QString& path) {
    struct statfs volume{};
    if (::statfs(path.toLocal8Bit().constData(), &volume) != 0) {
        return false;
    }
    return (volume.f_flags & MNT_RDONLY) != 0;
}

QString installTarget() {
    const QString directory = QCoreApplication::applicationDirPath();
    return installTargetOf(directory, onReadOnlyVolume(directory));
}

std::expected<InstallDone, QString> installPackage(
    const InstallRequest& request) {
    const QString target = QDir::cleanPath(request.Target);
    const QFileInfo targetInfo(target);
    if (!target.endsWith(QStringLiteral(".app")) || !targetInfo.isDir()) {
        return std::unexpected(
            QStringLiteral("%1 is not an application bundle").arg(target));
    }
    const QString directory = targetInfo.absolutePath();
    if (!QFileInfo(directory).isWritable()) {
        return std::unexpected(
            QStringLiteral("cannot update %1: %2 is not writable by you. %3")
                .arg(target, directory, manualSteps(directory)));
    }
    // The swap moves the old Contents out of the bundle, and moving a
    // directory to another parent needs write permission on the directory
    // itself, which /Applications alone does not give: a bundle of another
    // user fails here, with nothing changed, not in the middle of the swap.
    for (const QString& path : {target, target + QStringLiteral("/Contents")}) {
        const QFileInfo info(path);
        if (info.exists() && !info.isWritable()) {
            return std::unexpected(
                QStringLiteral("cannot update %1: %2 is not writable by you, "
                               "the bundle probably belongs to another user. "
                               "Take it over with: sudo chown -R \"$USER\" "
                               "\"%1\" (if it is yours: chmod -R u+w \"%1\"), "
                               "or update by hand. %3")
                    .arg(target, path, manualSteps(directory)));
        }
    }

    // The package sat in the cache since it was verified: once more against
    // its signed line, now that it is about to be used.
    if (const auto same = VerifyFileDigest(request.Package, request.Digest);
        !same) {
        return std::unexpected(
            QStringLiteral("cannot install %1: %2; %3 is unchanged")
                .arg(request.Package, same.error(), target));
    }

    const auto rename = request.Rename ? request.Rename : systemRename;
    const QString id = QUuid::createUuid().toString(QUuid::Id128).left(8);
    const QString base = targetInfo.completeBaseName();
    const QString fresh =
        QStringLiteral("%1/%2-new-%3.app").arg(directory, base, id);
    const QString old =
        QStringLiteral("%1/%2-old-%3.app").arg(directory, base, id);
    const auto dropFresh = [&] { QDir(fresh).removeRecursively(); };

    {
        QTemporaryDir mountDirectory(QFileInfo(request.Package).absolutePath() +
                                     QStringLiteral("/mount-XXXXXX"));
        mountDirectory.setAutoRemove(false);
        if (!mountDirectory.isValid()) {
            return std::unexpected(
                QStringLiteral("cannot make a mount point next to %1: %2; %3 "
                               "is unchanged")
                    .arg(request.Package, mountDirectory.errorString(),
                         target));
        }
        Mount image;
        if (const auto attached =
                image.attach(request.Package, mountDirectory.path());
            !attached) {
            return std::unexpected(
                QStringLiteral("cannot open %1: %2; %3 is unchanged")
                    .arg(request.Package, attached.error(), target));
        }
        const QString source = mountDirectory.path() + QLatin1Char('/') +
                               QLatin1String(APP_IN_IMAGE);
        const QFileInfo sourceInfo(source);
        if (sourceInfo.isSymLink() || !sourceInfo.isDir()) {
            return std::unexpected(
                QStringLiteral("the image %1 has no roost.app; %2 is "
                               "unchanged")
                    .arg(request.Package, target));
        }
        if (const auto copied = run(DITTO, {source, fresh}, COPY_MS); !copied) {
            dropFresh();
            return std::unexpected(
                QStringLiteral("cannot copy roost.app to %1: %2; %3 is "
                               "unchanged")
                    .arg(fresh, copied.error(), target));
        }
        // The copy is on disk: the image is not needed any more.
        image.detach();
    }

    if (const auto good = checkBundle(fresh, request.Version); !good) {
        dropFresh();
        return std::unexpected(QStringLiteral("%1 (%2); %3 is unchanged")
                                   .arg(good.error(), fresh, target));
    }

    // What the system will run: the signature of every part of the copy, and
    // that nothing in it changed since it was signed (tools/package_macos.sh
    // verifies the same way; the self-signed certificate of a release need not
    // be trusted here). A copy that does not pass would not start after the
    // swap.
    if (const auto signature =
            run(CODESIGN,
                {QStringLiteral("--verify"), QStringLiteral("--deep"),
                 QStringLiteral("--strict"), fresh},
                COPY_MS);
        !signature) {
        dropFresh();
        return std::unexpected(
            QStringLiteral("the copy of roost.app at %1 has no valid code "
                           "signature: %2; %3 is unchanged")
                .arg(fresh, signature.error(), target));
    }

    // The swap keeps the directory `target` itself (the Dock holds its item as
    // a reference to that directory, so a new directory at the same path would
    // split the item in two) and trades only what is inside it. A bundle made
    // by us has nothing at its top level but Contents, and so has the copy;
    // anything else there is not ours to drop or to carry over: refuse, with
    // nothing changed. The Finder may write a .DS_Store there: it stays.
    QStringList topLevel = QDir(target).entryList(
        QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    topLevel.removeAll(QStringLiteral(".DS_Store"));
    const QFileInfo contentsInfo(target + QStringLiteral("/Contents"));
    if (contentsInfo.isSymLink()) {
        dropFresh();
        return std::unexpected(
            QStringLiteral("cannot update %1: its Contents is a symbolic link, "
                           "not a directory. %2")
                .arg(target, manualSteps(directory)));
    }
    if (!contentsInfo.isDir()) {
        dropFresh();
        return std::unexpected(
            QStringLiteral("cannot update %1: it has no Contents directory. %2")
                .arg(target, manualSteps(directory)));
    }
    if (topLevel != QStringList{QStringLiteral("Contents")}) {
        dropFresh();
        return std::unexpected(
            QStringLiteral("cannot update %1: it has more than a Contents "
                           "directory (%2). %3")
                .arg(target, topLevel.join(QStringLiteral(", ")),
                     manualSteps(directory)));
    }

    const QString contents = target + QStringLiteral("/Contents");
    const QString freshContents = fresh + QStringLiteral("/Contents");

    // One atomic step: the two Contents trade places, so that `target` has a
    // Contents at every moment, a crash or a power loss included (the Dock
    // item of a bundle without one is dead). The old Contents is then in the
    // directory of the copy.
    const auto swap = request.Swap ? request.Swap : systemSwap;
    const int swapped = swap(contents, freshContents);
    if (swapped == 0) {
        // The directory of the copy holds the old Contents now: it is the old
        // bundle, named so. A rename that fails leaves it under its name.
        const QString oldName = rename(fresh, old);
        return trashOld(request, oldName.isEmpty() ? old : fresh);
    }
    if (!swapUnsupported(swapped)) {
        dropFresh();
        return std::unexpected(
            QStringLiteral("cannot swap %1 with %2: %3; %4 is unchanged")
                .arg(contents, freshContents,
                     QString::fromLocal8Bit(std::strerror(swapped)), target));
    }

    // The volume cannot swap: two renames, the old Contents out and the new one
    // in, with the old one put back if the second fails.
    const QString oldContents = old + QStringLiteral("/Contents");
    // The old bundle: a directory of its own, made empty, that the old Contents
    // is moved into, and that goes to the Trash.
    if (!QDir().mkdir(old)) {
        dropFresh();
        return std::unexpected(
            QStringLiteral("cannot make %1; %2 is unchanged").arg(old, target));
    }
    if (const QString why = rename(contents, oldContents); !why.isEmpty()) {
        QDir().rmdir(old);
        dropFresh();
        return std::unexpected(
            QStringLiteral("cannot move %1 to %2: %3; %4 is unchanged")
                .arg(contents, oldContents, why, target));
    }
    if (const QString why = rename(freshContents, contents); !why.isEmpty()) {
        const QString back = rename(oldContents, contents);
        dropFresh();
        if (back.isEmpty()) {
            // Nothing is in `old` any more: rmdir, never a recursive delete.
            QDir().rmdir(old);
            return std::unexpected(
                QStringLiteral("cannot move the new Contents to %1: %2; the "
                               "old %1 is back in place")
                    .arg(contents, why));
        }
        return std::unexpected(
            QStringLiteral("cannot move the new Contents to %1: %2, and the "
                           "old version could not be put back (%3): it is at "
                           "%4, move it to %1 by hand")
                .arg(contents, why, back, oldContents));
    }
    // What is left of the copy is its empty directory.
    dropFresh();
    return trashOld(request, old);
}

std::expected<void, QString> relaunchAfterExit(const QString& target,
                                               qint64 waitedPid,
                                               const QString& open,
                                               int waitMs) {
    // What the helper cannot report once this window is gone is checked here.
    if (!QFileInfo(target).isDir()) {
        return std::unexpected(
            QStringLiteral("cannot start %1: no such bundle").arg(target));
    }
    // The shell waits in steps of 0.1 s, then opens. `open -n` only when this
    // window has not quit in time: a second instance gets a Dock item of its
    // own, which the Dock records among recent apps (#728). The first two
    // steps say in the log that the window was seen running.
    static constexpr auto SCRIPT =
        "pid=$1; target=$2; open=$3; steps=$4; step=0\n"
        "while kill -0 \"$pid\" 2>/dev/null; do\n"
        "  step=$((step + 1))\n"
        "  if [ \"$step\" -le 2 ]; then\n"
        "    echo \"roost-relaunch: waiting for $pid to exit ($step)\"\n"
        "  fi\n"
        "  steps=$((steps - 1))\n"
        "  if [ \"$steps\" -le 0 ]; then exec \"$open\" -n \"$target\"; fi\n"
        "  sleep 0.1\n"
        "done\n"
        "exec \"$open\" \"$target\"\n";
    QProcess process;
    process.setProgram(QStringLiteral("/bin/sh"));
    process.setArguments({QStringLiteral("-c"), QString::fromLatin1(SCRIPT),
                          QStringLiteral("roost-relaunch"),
                          QString::number(waitedPid), target, open,
                          QString::number(std::max(1, waitMs / 100))});
    process.setStandardInputFile(QProcess::nullDevice());
    // What open says when it fails goes beside the other logs, as on Linux
    // (update_install_appimage.cpp), truncated per start. Without the
    // directory: /dev/null.
    const QString log = protocol::LogDirectory(protocol::SocketPath()) +
                        QStringLiteral("/roost.relaunch.log");
    if (QFileInfo(log).dir().exists() &&
        QFile(log).open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        process.setStandardOutputFile(log, QIODevice::Append);
        process.setStandardErrorFile(log, QIODevice::Append);
    } else {
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());
    }
    // Its own session: it outlives this window.
    QProcess::UnixProcessParameters parameters;
    parameters.flags = QProcess::UnixProcessFlag::CreateNewSession |
                       QProcess::UnixProcessFlag::CloseFileDescriptors |
                       QProcess::UnixProcessFlag::ResetSignalHandlers;
    process.setUnixProcessParameters(parameters);
    if (!process.startDetached()) {
        return std::unexpected(QStringLiteral("cannot start %1: %2")
                                   .arg(target, process.errorString()));
    }
    return {};
}

std::expected<void, QString> relaunch(const QString& target) {
    // LaunchServices starts the bundle at this path with the environment of a
    // launch from the Finder, as the window is made to run in
    // (login_environment.hpp). Only after this window exits: `open` without -n
    // would bring this window forward instead.
    return relaunchAfterExit(target, QCoreApplication::applicationPid(), OPEN,
                             RELAUNCH_WAIT_MS);
}

}  // namespace roost
