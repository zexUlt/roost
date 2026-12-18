// The check for a newer release (design.md §17): the real window, the
// real roostd and the real store; only GitHub is replaced, by a server on the
// loopback that answers what a case says, and ROOST_TEST_UPDATES_URL points the
// check at it. The cases: a newer release is offered, what is not newer or not
// a release is not, a failed request shows nothing and is warned of once,
// settings.updates.check turns the check off, and Dismiss lasts until a newer
// version comes. Then the download of the package of an offered release and its
// check: the same server serves the assets of release v9.9.9 (SHA256SUMS signed
// by the real minisign, tests/fixtures/updates) and a case changes one thing
// in what it serves.

#include <QAccessible>
#include <QColor>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QProcess>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSemaphore>
#include <QSignalSpy>
#include <QSysInfo>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QUrl>

#include <unistd.h>

#include <atomic>
#include <expected>
#include <memory>
#include <optional>

#include "core/version.hpp"
#include "helpers/announcements.hpp"
#include "helpers/release_server.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "helpers/snapshot.hpp"
#include "qml_api/theme.hpp"
#include "qml_api/updates.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

#ifdef Q_OS_MACOS
// The limit for a wait that the macOS install has to end first. The install
// runs the real hdiutil (attach, detach) of the system, and each of the two
// takes from a fraction of a second to several seconds when the machine is
// loaded (10.6 s together was seen at load 60; every other step is under 20
// ms), so TIMEOUT_MS is too short for it. 60 s bounds a hang of these tool
// steps together; the product gives the attach alone 120 s and a detach 30 s
// (update_install_macos.cpp). Only the macOS install cases use it.
constexpr int INSTALL_TIMEOUT_MS = 60000;
#endif

const QRegularExpression FAILED_WARNING(
    QStringLiteral("the check for a newer release failed"));

// The version of this build, the start of VersionString(): "X.Y.Z", or
// "X.Y.Z-beta.YYYYMMDD.HHMM" in a beta build (-DROOST_BETA=ON).
ReleaseVersion Running() {
    const QString text = QString::fromStdString(VersionString());
    return parseReleaseVersion(text.section(u' ', 0, 0)).value();
}

// The release of the X.Y.Z of a version: the running beta's own release.
ReleaseVersion Core(ReleaseVersion version) {
    return {version.Major, version.Minor, version.Patch};
}

QString Text(const ReleaseVersion& version) {
    QString text = QStringLiteral("%1.%2.%3")
                       .arg(version.Major)
                       .arg(version.Minor)
                       .arg(version.Patch);
    if (version.Beta) {
        text += QStringLiteral("-beta.%1.%2")
                    .arg(version.BetaDate, 8, 10, QLatin1Char('0'))
                    .arg(version.BetaTime, 4, 10, QLatin1Char('0'));
    }
    return text;
}

// The rolling prerelease `beta`: its page, and a version of the fixtures.
const QString BETA_PAGE =
    QStringLiteral("https://github.com/zexUlt/roost/releases/tag/beta");
const QString BETA_BUILD = QStringLiteral("9.9.10-beta.20990101.0000");

// The answer of `releases/tags/beta` as CI makes the release: a prerelease of
// the tag `beta` named "roost v<version>", with the assets under the tag. A
// case spoils one thing.
struct BetaSpec {
    QString Version = BETA_BUILD;
    bool Prerelease = true;
    bool Draft = false;
    QString Tag = "beta";
    QString Name = {};  // empty: "roost v<Version>"
    QString Page = BETA_PAGE;
    QString Without = {};  // an asset that is missing
};

}  // namespace

class UpdatesTest : public SessionsWindow {
    Q_OBJECT

private:
    // The server and the variable that points the check at it, for a case.
    void Serve(int status, const QByteArray& body) {
        Server_ = std::make_unique<ReleaseServer>();
        QVERIFY(Server_->Listening());
        Server_->Answer(status, body);
        Url_.emplace("ROOST_TEST_UPDATES_URL", Server_->Url().toUtf8());
    }

    void WriteSettings(const QJsonObject& settings) {
        const QString path = Dir_->filePath("config/settings.json");
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QSaveFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(settings).toJson());
        QVERIFY(file.commit());
    }

    void PatchSettings(const QJsonObject& patch) {
        const QFuture<rpc::Result> writing =
            Api_->Store().Patch(QStringLiteral("settings"), patch);
        QTRY_VERIFY_WITH_TIMEOUT(writing.isFinished(), TIMEOUT_MS);
        QVERIFY(writing.result());
    }

    // The window has read the `updates` document: its own read went out at
    // the connection, and the answers of one connection come in order, so the
    // answer to a read of the test comes after it.
    void WaitUntilUpdatesDocumentIsRead() {
        const QFuture<rpc::Result> reading =
            Api_->Store().Get(QStringLiteral("updates"));
        QTRY_VERIFY_WITH_TIMEOUT(reading.isFinished(), TIMEOUT_MS);
        QVERIFY(reading.result());
    }

    QJsonObject StoredUpdates() {
        return QJsonDocument::fromJson(
                   ReadFile(Dir_->filePath("config/updates.json")))
            .object();
    }

    QQuickItem* Strip() {
        return Root()->findChild<QQuickItem*>("updateStrip");
    }
    bool StripShown() { return Strip() != nullptr && Strip()->isVisible(); }
    QString Available() {
        return Singleton_->updates()->property("available").toString();
    }

    // The window with the request of the check held at the server: the check
    // is in flight, and `checked` is spied on before its answer.
    // Calls `release()` and waits for the end of the check.
    void BootAndAnswer() {
        Server_->Hold(true);
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        AnswerHeld();
    }

    void AnswerHeld() {
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        QSignalSpy checked(Singleton_->updates(), &Updates::checked);
        Server_->Hold(false);
        Server_->ReleaseHeld();
        QVERIFY(checked.wait(TIMEOUT_MS) || !checked.isEmpty());
    }

    // The strip has its final row and the layout sits below it. The layout
    // gives them their places over more than one polish, so the first pass is
    // not the end: the strip has its height, and the layout starts after it.
    bool StripIsLaidOutAboveLayout() {
        const auto* strip = Strip();
        const auto* layout = Root()->findChild<QQuickItem*>("layoutView");
        return strip != nullptr && layout != nullptr && strip->isVisible() &&
               strip->width() > 0 && strip->height() > 0 &&
               strip->height() == strip->implicitHeight() &&
               layout->height() > 0 &&
               layout->y() >= strip->y() + strip->height();
    }

    // Whether the item under the point of its window is `item` or its child.
    bool PointBelongsTo(const QQuickItem* item, const QPointF& scenePoint) {
        QQuickItem* under = item->window()->contentItem();
        while (true) {
            const QPointF local = under->mapFromScene(scenePoint);
            QQuickItem* child = under->childAt(local.x(), local.y());
            if (child == nullptr) {
                break;
            }
            under = child;
        }
        return under == item || item->isAncestorOf(under);
    }

    void ClickItem(QQuickItem* item) {
        QVERIFY(item != nullptr);
        const auto centre = [item] {
            return item->mapToScene(
                QPointF(item->width() / 2, item->height() / 2));
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            StripIsLaidOutAboveLayout() && item->isVisible() &&
                item->width() > 0 && item->height() > 0 &&
                Strip()->width() >= Window()->width() &&
                QRectF(QPointF(0, 0), QSizeF(Window()->size()))
                    .contains(centre()) &&
                PointBelongsTo(item, centre()),
            TIMEOUT_MS);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          centre().toPoint());
    }

    // ---- the download of a package ------------------------------------

    static QByteArray Fixture(const QString& name) {
        return ReadFile(QStringLiteral(FIXTURES_DIR "/updates/") + name);
    }

    // The assets a release v9.9.9 has: the packages of both platforms and both
    // archs, and the signed sums.
    static QStringList AssetNames() {
        return {"roost-9.9.9-macos-arm64.dmg",
                "roost-9.9.9-macos-x86_64.dmg",
                "roost-x86_64.AppImage",
                "roost-aarch64.AppImage",
                "SHA256SUMS",
                "SHA256SUMS.minisig"};
    }

    // The answer of the releases API: the assets at `base`, which is where the
    // repository's are, unless a case says another.
    QByteArray ReleaseOf(const QString& tag, const QString& base = {},
                         const QStringList& names = AssetNames()) {
        const QString at =
            (base.isEmpty()
                 ? Server_->Origin() + "/releases/download/" + tag + "/"
                 : base);
        QJsonArray assets;
        for (const QString& name : names) {
            assets.append(QJsonObject{{"name", name},
                                      {"browser_download_url", at + name}});
        }
        return QJsonDocument(QJsonObject{{"tag_name", tag},
                                         {"html_url", RELEASE_PAGE},
                                         {"draft", false},
                                         {"prerelease", false},
                                         {"assets", assets}})
            .toJson(QJsonDocument::Compact);
    }

    // What the server serves as the asset `name`: the signed sums and their
    // signature (`signature` is the file of the fixtures), or the package.
    static QByteArray FileOf(const QString& name,
                             const QString& signature = "SHA256SUMS.minisig") {
        if (name == "SHA256SUMS") {
            return Fixture("SHA256SUMS");
        }
        return name == "SHA256SUMS.minisig" ? Fixture(signature)
                                            : PackageFixture(name);
    }

    // The bytes of a package: the .dmg that has a bundle in it for macOS, any
    // bytes for the AppImages (SHA256SUMS lists each by its digest).
    static QByteArray PackageFixture(const QString& name) {
        return Fixture(name.endsWith(".dmg") ? "package-macos.bin"
                                             : "asset.bin");
    }

    // The path of an asset of the release `tag` on the server.
    static QByteArray AssetPath(const QString& tag, const QString& name) {
        return ("/releases/download/" + tag + "/" + name).toUtf8();
    }

    QString PackageName() { return packageAssetName("9.9.9"); }

    // The server with the release v9.9.9 and its files as the release workflow
    // makes them, the key that checks them, and the directory of the download
    // inside the directory of the case. `signature` is the file served as
    // SHA256SUMS.minisig.
    void ServeRelease(const QString& tag = "v9.9.9",
                      const QString& signature = "SHA256SUMS.minisig") {
        Serve(200, {});
        Server_->Answer(200, ReleaseOf(tag));
        Key_.emplace("ROOST_TEST_UPDATES_PUBLIC_KEY", Fixture("test.pub"));
        Cache_.emplace("ROOST_CACHE", Dir_->filePath("cache").toUtf8());
        for (const QString& name : AssetNames()) {
            Server_->Serve(AssetPath(tag, name), ReleaseServer::Route::Serving(
                                                     FileOf(name, signature)));
        }
    }

    // ---- the beta channel ---------------------------------------------

    static QStringList BetaAssetNames(const QString& version) {
        return {QString("roost-%1-macos-arm64.dmg").arg(version),
                QString("roost-%1-macos-x86_64.dmg").arg(version),
                "roost-x86_64.AppImage",
                "roost-aarch64.AppImage",
                "SHA256SUMS",
                "SHA256SUMS.minisig"};
    }

    QByteArray BetaRelease(const BetaSpec& spec = BetaSpec()) {
        QJsonArray assets;
        for (const QString& name : BetaAssetNames(spec.Version)) {
            if (name == spec.Without) {
                continue;
            }
            assets.append(QJsonObject{
                {"name", name},
                {"browser_download_url",
                 Server_->Origin() + "/releases/download/beta/" + name}});
        }
        return QJsonDocument(QJsonObject{{"tag_name", spec.Tag},
                                         {"name", spec.Name.isEmpty()
                                                      ? "roost v" + spec.Version
                                                      : spec.Name},
                                         {"html_url", spec.Page},
                                         {"draft", spec.Draft},
                                         {"prerelease", spec.Prerelease},
                                         {"assets", assets}})
            .toJson(QJsonDocument::Compact);
    }

    static QJsonObject BetaOn(bool on = true) {
        return {{"updates", QJsonObject{{"beta", on}}}};
    }

    // Serves the beta release and its files; `latest` is not newer than any
    // build. With `replay` the files are those of v9.9.9 (SHA256SUMS and its
    // signature), as if the sums of another release were served under `beta`.
    void ServeBeta(bool replay = false) {
        Serve(200, Release("v0.0.1"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Serving(BetaRelease()));
        Key_.emplace("ROOST_TEST_UPDATES_PUBLIC_KEY", Fixture("test.pub"));
        Cache_.emplace("ROOST_CACHE", Dir_->filePath("cache").toUtf8());
        const QString kind = replay ? "" : ".beta";
        for (const QString& name : BetaAssetNames(BETA_BUILD)) {
            const QByteArray body =
                name == "SHA256SUMS" ? Fixture("SHA256SUMS" + kind)
                : name == "SHA256SUMS.minisig"
                    ? Fixture("SHA256SUMS" + kind + ".minisig")
                : name.endsWith(".dmg") ? Fixture("package-macos-beta.bin")
                                        : Fixture("asset.bin");
            Server_->Serve(AssetPath("beta", name),
                           ReleaseServer::Route::Serving(body));
        }
        WriteSettings(BetaOn());
    }

    // A check of a standalone Updates that thinks it is `running`; waits for
    // the end of the round.
    void CheckAs(Updates& updates, const QString& running,
                 const QJsonObject& settings) {
        updates.setRunningVersion(running);
        updates.followState({});
        QSignalSpy checked(&updates, &Updates::checked);
        updates.follow(settings);
        QVERIFY(checked.wait(TIMEOUT_MS) || !checked.isEmpty());
    }

    // The directories of the attempts of downloads.
    QStringList Attempts() {
        return QDir(Dir_->filePath("cache/updates"))
            .entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    }

    // The window is up and the offer of the release is there.
    void BootWithOffer() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Singleton_->updates()->canDownload(),
                                 TIMEOUT_MS);
    }

    QString DownloadState() const {
        return Singleton_->updates()->property("downloadState").toString();
    }
    QString DownloadError() const {
        return Singleton_->updates()->property("downloadError").toString();
    }

    // A beta request that meets the API limit says so in the log, once.
    static void IgnoreBetaLimitWarning() {
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("roost: the check for a beta build is "
                               "rate-limited"));
    }

    // A download that fails says so in the log, once.
    static void ExpectFailure(const QString& reason) {
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("roost: the download of the update failed: " +
                               QRegularExpression::escape(reason)));
    }

    // ---- install and restart ------------------------------------------

    // A bundle as far as the installer looks at one: the plist with a
    // version, the two executables, and a file that says whose it is.
    static void MakeBundle(const QString& path, const QString& version,
                           const QByteArray& marker) {
        const auto write = [&](const QString& name, const QByteArray& content,
                               bool executable) {
            const QString file = path + "/" + name;
            QVERIFY(QDir().mkpath(QFileInfo(file).absolutePath()));
            QFile out(file);
            QVERIFY(out.open(QIODevice::WriteOnly));
            out.write(content);
            out.close();
            if (executable) {
                QVERIFY(out.setPermissions(out.permissions() | QFile::ExeOwner |
                                           QFile::ExeGroup | QFile::ExeOther));
            }
        };
        write("Contents/Info.plist",
              "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist "
              "version=\"1.0\"><dict><key>CFBundleShortVersionString</key>"
              "<string>" +
                  version.toUtf8() + "</string></dict></plist>\n",
              false);
        write("Contents/MacOS/roost", "#!/bin/sh\nexit 0\n", true);
        write("Contents/MacOS/roostd", "#!/bin/sh\nexit 0\n", true);
        write("Contents/Resources/marker.txt", marker, false);
    }

    // `xattr -lr` of a path: the attributes of its files.
    static QString Attributes(const QString& path) {
        QProcess xattr;
        xattr.setProcessChannelMode(QProcess::MergedChannels);
        xattr.start("/usr/bin/xattr", {"-lr", path});
        xattr.waitForFinished(30000);
        return QString::fromUtf8(xattr.readAll());
    }

    QString Installed() const {
        return Dir_->filePath("Applications/roost.app");
    }
    QByteArray InstalledMarker() const {
        return ReadFile(Installed() + "/Contents/Resources/marker.txt");
    }

    // The window with the offer, a bundle "installed" in the directory of the
    // case that the window is told to replace, and the start of the new
    // version and the quit recorded instead of done.
    void BootToInstall() {
        MakeBundle(Installed(), "0.0.1", "old");
        BootToInstallAt(Installed());
    }

    // The same for an AppImage: a file that says whose it is, not yet
    // executable (the install gives it the mode).
    QString InstalledAppImage() const {
        return Dir_->filePath("Applications/roost.AppImage");
    }
    void BootToInstallAppImage() {
        QVERIFY(QDir().mkpath(Dir_->filePath("Applications")));
        QSaveFile file(InstalledAppImage());
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("old appimage\n");
        QVERIFY(file.commit());
        QVERIFY(QFile::setPermissions(InstalledAppImage(),
                                      QFile::ReadOwner | QFile::WriteOwner));
        BootToInstallAt(InstalledAppImage());
    }

    // The window that can install, on whatever this platform installs: the
    // bundle of macOS, the AppImage of Linux.
    void BootToInstallHere() {
#ifdef Q_OS_MACOS
        BootToInstall();
#else
        BootToInstallAppImage();
#endif
    }

    // The limit of a wait for the end of an install on this platform.
    static int InstallWaitMs() {
#ifdef Q_OS_MACOS
        return INSTALL_TIMEOUT_MS;
#else
        return TIMEOUT_MS;
#endif
    }

    // The page of the Updates category of the settings window, open; the
    // window does not open a browser (releaseOpened is still said).
    QQuickItem* OpenUpdatesPage() {
        QMetaObject::invokeMethod(
            Root(), "openSettings",
            Q_ARG(QVariant, QVariant(QVariantMap{{"category", "updates"}})));
        QQuickItem* const page = Root()->findChild<QQuickItem*>("updatesPage");
        if (page == nullptr || page->window() == nullptr) {
            return nullptr;
        }
        page->window()->setProperty("opensUrls", false);
        return page;
    }

    // A click on the item of the settings window, once the item is shown and
    // inside the window.
    void ClickInSettings(QQuickItem* item) {
        QVERIFY(item != nullptr);
        QQuickWindow* const window = item->window();
        QVERIFY(window != nullptr);
        const auto centre = [item] {
            return item->mapToScene(
                QPointF(item->width() / 2, item->height() / 2));
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            window->isExposed() && item->isVisible() && item->width() > 0 &&
                item->height() > 0 &&
                QRectF(QPointF(0, 0), QSizeF(window->size()))
                    .contains(centre()) &&
                PointBelongsTo(item, centre()),
            TIMEOUT_MS);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          centre().toPoint());
    }

    // The parts of the check of the Updates page.
    static QQuickItem* CheckNowButton(QQuickItem* page) {
        return page->findChild<QQuickItem*>("updatesCheckNowButton");
    }
    static QString CheckResultText(QQuickItem* page) {
        const QQuickItem* const line =
            page->findChild<QQuickItem*>("updatesCheckResult");
        return line != nullptr && line->isVisible()
                   ? line->property("text").toString()
                   : QString();
    }
    bool Checking() const {
        return Singleton_->updates()->property("checking").toBool();
    }
    // The window is up and the round of its start has ended: its request was
    // asked and answered.
    void BootAndWaitForTheFirstRound() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Server_->AskedFor("/releases/latest") == 1,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Checking(), TIMEOUT_MS);
    }

    void BootToInstallAt(const QString& target) {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Updates& updates = *Singleton_->updates();
        updates.setInstallTarget(target);
        updates.setRelaunch([this](const QString& target) {
            Relaunched_.append(target);
            return RelaunchResult_;
        });
        updates.setQuit([this] { ++Quits_; });
        // The old version goes to a Trash of the case, not the user's.
        updates.setTrash([this](const QString& path) {
            const QString trash = Dir_->filePath("Trash");
            const QString to = trash + "/" + QFileInfo(path).fileName();
            return QDir().mkpath(trash) && QDir().rename(path, to) ? to
                                                                   : QString();
        });
        connect(&updates, &Updates::installed, this,
                [this](const QString& old) { Trashed_.append(old); });
        QTRY_VERIFY_WITH_TIMEOUT(updates.canDownload(), TIMEOUT_MS);
    }

    // The Trash of the window held shut: the install stops after the swap and
    // before it ends, so that a case can change things while it "runs".
    // `Reached` is set when the install is there; `Open` lets it go on (it
    // lets any number of Trash moves through).
    struct TrashGate {
        std::atomic<bool> Reached{false};
        QSemaphore Open{0};
        void Let() { Open.release(100); }
    };

    // Lets the install go on when the case ends, however it ends: a stopped
    // install would hold the end of the window.
    struct HeldTrash {
        std::shared_ptr<TrashGate> Gate;
        HeldTrash(const HeldTrash&) = delete;
        HeldTrash& operator=(const HeldTrash&) = delete;
        explicit HeldTrash(std::shared_ptr<TrashGate> gate)
            : Gate(std::move(gate)) {}
        ~HeldTrash() { Gate->Let(); }
        TrashGate* operator->() const { return Gate.get(); }
    };

    HeldTrash HoldTrash() {
        auto gate = std::make_shared<TrashGate>();
        Singleton_->updates()->setTrash([this, gate](const QString& path) {
            gate->Reached.store(true);
            gate->Open.acquire();
            const QString trash = Dir_->filePath("Trash");
            const QString to = trash + "/" + QFileInfo(path).fileName();
            return QDir().mkpath(trash) && QDir().rename(path, to) ? to
                                                                   : QString();
        });
        return HeldTrash(gate);
    }

    void SetCheck(bool on) {
        PatchSettings({{"updates", QJsonObject{{"check", on}}}});
    }

    QQuickItem* InstallButton() {
        return Root()->findChild<QQuickItem*>("updateInstallButton");
    }
    QString StripText() {
        return Root()
            ->findChild<QQuickItem*>("updateText")
            ->property("text")
            .toString();
    }
    QString InstallState() const {
        return Singleton_->updates()->property("installState").toString();
    }

    QStringList Relaunched_;
    std::expected<void, QString> RelaunchResult_;
    int Quits_ = 0;
    QStringList Trashed_;

    std::optional<ScopedEnv> Key_;
    std::optional<ScopedEnv> Cache_;

    std::unique_ptr<ReleaseServer> Server_;
    std::optional<ScopedEnv> Url_;

private slots:
    void init() {
        Prepare();
        FailOnWarnings();
    }

    void cleanup() {
        Trashed_.clear();
        Relaunched_.clear();
        RelaunchResult_ = {};
        Quits_ = 0;
        Teardown();
        Url_.reset();
        Key_.reset();
        Cache_.reset();
        Server_.reset();
    }

    // A tag is vX.Y.Z; the versions are numbers, so 0.10.0 is above 0.9.0.
    void VersionsAreCompared() {
        const auto v = [](const char* text, bool tagged = false) {
            return parseReleaseVersion(QString::fromLatin1(text), tagged);
        };
        QVERIFY(v("0.10.0") > v("0.9.0"));
        QVERIFY(v("1.0.0") > v("0.99.99"));
        QVERIFY(v("0.3.2") > v("0.3.1"));
        QVERIFY(!(v("0.3.1") > v("0.3.1")));
        // A beta is below the release of its X.Y.Z, above the one before, and
        // betas go by date, then time, as numbers (0105 is below 2105).
        QVERIFY(v("0.8.1-beta.20261130.2105") < v("0.8.1"));
        QVERIFY(v("0.8.1-beta.20261130.2105") > v("0.8.0"));
        QVERIFY(v("0.8.2-beta.20261130.2105") > v("0.8.1"));
        QVERIFY(v("0.8.1-beta.20261130.2105") < v("0.8.1-beta.20261201.0005"));
        QVERIFY(v("0.8.1-beta.20261130.0105") < v("0.8.1-beta.20261130.2105"));
        QVERIFY(v("0.8.1-beta.20261130.2105") == v("0.8.1-beta.20261130.2105"));
        QVERIFY(
            !(v("0.8.1-beta.20261130.2105") > v("0.8.1-beta.20261130.2105")));
        QVERIFY(v("0.8.1-beta.20261130.2105").has_value());
        QVERIFY(v("0.8.1-beta.20261130.2105")->Beta);
        QVERIFY(!v("0.8.1")->Beta);
        // The tag of a release is never a beta.
        QVERIFY(!v("v1.2.3-beta.20261130.2105", true));
        QVERIFY(v("v1.2.3", true).has_value());
        QVERIFY(!v("1.2.3", true));
        QVERIFY(!v("v1.2.3"));
        for (const char* bad :
             {"", "1.2", "1.2.3.4", "1.2.3-rc1", "v1.2.3 ", "1.2.3-beta",
              "1.2.3-beta.1.2", "1.2.3-beta.20261130.2105.1",
              "1.2.3-beta.20261130.210", "1.2.3-beta.2026113.2105",
              "1.2.3-rc.20261130.2105", "v1.2.3-beta.20261130.2105", "1.2.x",
              "-1.2.3", "99999999999.0.0"}) {
            QVERIFY2(!v(bad), bad);
            QVERIFY2(!v(bad, true), bad);
        }
    }

    void ANewerReleaseIsOffered_data() {
        const ReleaseVersion now = Running();
        QTest::addColumn<QString>("tag");
        QTest::addColumn<QString>("shown");
        const auto row = [](const char* name, ReleaseVersion next) {
            QTest::newRow(name) << ("v" + Text(next)) << Text(next);
        };
        row("patch", {now.Major, now.Minor, now.Patch + 1});
        row("minor", {now.Major, now.Minor + 1, 0});
        row("major", {now.Major + 1, 0, 0});
        // A number, not a text: 10 is above 9.
        row("two digits", {now.Major, now.Minor, now.Patch + 10});
        // A beta is below the release of its X.Y.Z: the release is the offer
        // (the decided "Beta off" behaviour).
        if (now.Beta) {
            row("the release of the running beta", Core(now));
        }
    }

    void ANewerReleaseIsOffered() {
        QFETCH(QString, tag);
        QFETCH(QString, shown);
        Serve(200, Release(tag));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QCOMPARE(Strip()
                     ->findChild<QQuickItem*>("updateText")
                     ->property("text")
                     .toString(),
                 QString("roost v%1 is out").arg(shown));
        QCOMPARE(Available(), shown);
        QCOMPARE(Singleton_->updates()->property("url").toString(),
                 RELEASE_PAGE);
        // An offer, not a problem: the strip of problems stays away.
        QVERIFY(Root()->property("shownProblems").toStringList().isEmpty());
        // The way the check asks.
        const QByteArray head = Server_->FirstRequest();
        QVERIFY(head.startsWith("GET /releases/latest "));
        QVERIFY(head.toLower().contains("user-agent: roost/"));
        QVERIFY(head.toLower().contains("accept: application/vnd.github+json"));
    }

    // The strip is at the top of the window: above the layout, and below the
    // strip of the connection when both are shown (a lost roostd is more
    // urgent than an offer).
    void TheStripIsAboveTheLayoutAndBelowTheConnectionBanner() {
        Serve(200, Release("v9.9.9"));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        const auto* layout = Root()->findChild<QQuickItem*>("layoutView");
        const auto* banner = Root()->findChild<QQuickItem*>("connectionBanner");
        QVERIFY(layout != nullptr && banner != nullptr);
        QCOMPARE(Strip()->parentItem(), layout->parentItem());
        QCOMPARE(banner->parentItem(), layout->parentItem());
        // The roostd connection is up: the banner is away.
        QTRY_VERIFY_WITH_TIMEOUT(!banner->isVisible(), TIMEOUT_MS);
        // The layout gives the strip its place over more than one polish.
        QTRY_VERIFY_WITH_TIMEOUT(StripIsLaidOutAboveLayout(), TIMEOUT_MS);
        // A lost connection shows the banner, and it stays first.
        Root()->setProperty("connection", "refused");
        QTRY_VERIFY_WITH_TIMEOUT(
            banner->isVisible() && banner->height() > 0 &&
                StripIsLaidOutAboveLayout() &&
                banner->y() + banner->height() <= Strip()->y(),
            TIMEOUT_MS);
    }

    // The offer waits for the user: its text is in `attention` (derived, no
    // mockup: design.md §18).
    void TheTextOfTheOfferIsInAttention() {
        Serve(200, Release("v9.9.9"));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        const auto* text = Strip()->findChild<QQuickItem*>("updateText");
        QVERIFY(text != nullptr);
        QCOMPARE(text->property("color").value<QColor>(),
                 Singleton_->theme()->attention());
        // The share of a download changes in place: tabular figures.
        QCOMPARE(text->property("font").value<QFont>().featureValue(
                     QFont::Tag("tnum")),
                 1U);
        QCOMPARE(Strip()->property("color").value<QColor>(),
                 Singleton_->theme()->controlBackground());
        QVERIFY(testing::SaveSnapshot(Window(), "offer"));
    }

    // The link goes to the page of the release; the browser is not started.
    void TheLinkOpensTheReleasePage() {
        Serve(200, Release("v" + Text({Running().Major + 1, 0, 0})));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        Root()->setProperty("opensUrls", false);
        QSignalSpy opened(Root(), SIGNAL(releaseOpened(QUrl)));
        ClickItem(Strip()->findChild<QQuickItem*>("updateLinkButton"));
        QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, TIMEOUT_MS);
        QCOMPARE(opened.first().at(0).toUrl(), QUrl(RELEASE_PAGE));
    }

    // The buttons of the strip are FormButton, not the Button of Fusion: the
    // keyboard (Tab) on the link or on Dismiss draws the ring of `focus`, the
    // main one is `primary`, and the two quiet ones have no frame of their own.
    void TheStripButtonsAreFormButtonsWithTheRingOfTheFocus() {
        Serve(200, Release("v" + Text({Running().Major + 1, 0, 0})));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QVERIFY(InstallButton() != nullptr);
        QVERIFY2(QByteArray(InstallButton()->metaObject()->className())
                     .contains("FormButton"),
                 InstallButton()->metaObject()->className());
        QVERIFY(InstallButton()->property("primary").toBool());
        const Theme* theme = Singleton_->theme();
        for (const char* name : {"updateLinkButton", "updateDismissButton"}) {
            auto* button = Strip()->findChild<QQuickItem*>(name);
            QVERIFY(button != nullptr);
            QVERIFY2(QByteArray(button->metaObject()->className())
                         .contains("FormButton"),
                     button->metaObject()->className());
            QVERIFY(button->property("flat").toBool());
            QTRY_VERIFY_WITH_TIMEOUT(button->isVisible(), TIMEOUT_MS);
            for (int step = 0; step < 300 && !button->hasActiveFocus();
                 ++step) {
                QTest::keyClick(Window(), Qt::Key_Tab);
            }
            QTRY_VERIFY_WITH_TIMEOUT(button->hasActiveFocus(), TIMEOUT_MS);
            auto* ring = button->findChild<QQuickItem*>("focusRing");
            QVERIFY2(ring != nullptr, name);
            QTRY_VERIFY_WITH_TIMEOUT(ring->isVisible(), TIMEOUT_MS);
            QCOMPARE(QQmlProperty(ring, "border.width").read().toInt(),
                     theme->cursorRingWidth());
            QCOMPARE(QQmlProperty(ring, "border.color").read().value<QColor>(),
                     theme->focus());
        }
    }

    void NothingIsOffered_data() {
        const ReleaseVersion now = Running();
        const QString next = "v" + Text({now.Major + 1, 0, 0});
        QTest::addColumn<QByteArray>("body");
        // The release of a running beta is newer than it (a row of
        // ANewerReleaseIsOffered): the same X.Y.Z is the same only in a
        // release build.
        if (!now.Beta) {
            QTest::newRow("the same") << Release("v" + Text(now));
        }
        QTest::newRow("older") << Release("v0.0.1");
        QTest::newRow("draft") << Release(next, true, false);
        QTest::newRow("prerelease") << Release(next, false, true);
        QTest::newRow("a tag that is no version")
            << Release("nightly-" + Text({now.Major + 1, 0, 0}));
        QTest::newRow("a tag with a suffix") << Release(next + "-rc1");
        QTest::newRow("a tag with two numbers")
            << Release("v" + QString::number(now.Major + 1) + ".0");
        QTest::newRow("a tag without v")
            << Release(Text({now.Major + 1, 0, 0}));
    }

    void NothingIsOffered() {
        QFETCH(QByteArray, body);
        Serve(200, body);
        BootAndAnswer();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!StripShown());
        QCOMPARE(Available(), QString());
        QCOMPARE(Server_->Requests(), 1);
    }

    void AFailureShowsNothingAndIsWarnedOnce_data() {
        QTest::addColumn<int>("status");
        QTest::addColumn<QByteArray>("body");
        QTest::addColumn<QString>("reason");
        QTest::newRow("HTTP 500") << 500 << QByteArray("oops") << "HTTP 500";
        QTest::newRow("HTTP 404")
            << 404 << QByteArray("{\"message\": \"Not Found\"}") << "HTTP 404";
        QTest::newRow("not JSON")
            << 200 << QByteArray("<html>") << "the answer is not a JSON object";
        QTest::newRow("not an object")
            << 200 << QByteArray("[1, 2]") << "the answer is not a JSON object";
        QTest::newRow("no page")
            << 200 << QByteArray("{\"tag_name\": \"v99.0.0\"}")
            << "the answer has no tag_name and html_url";
        QTest::newRow("tag is a number")
            << 200 << QByteArray("{\"tag_name\": 5, \"html_url\": \"x\"}")
            << "the answer has no tag_name and html_url";
        // The page is opened by the system: only the repository's releases.
        const QString next = "v" + Text({Running().Major + 1, 0, 0});
        const char* outside =
            "the answer has a release page outside the "
            "repository";
        QTest::newRow("a file page")
            << 200 << Release(next, false, false, "file:///etc/passwd")
            << outside;
        QTest::newRow("another host")
            << 200 << Release(next, false, false, "https://example.com/x")
            << outside;
        QTest::newRow("a look-alike host")
            << 200
            << Release(next, false, false,
                       "https://github.com.example.com/zexUlt/roost/releases/")
            << outside;
    }

    void AFailureShowsNothingAndIsWarnedOnce() {
        QFETCH(int, status);
        QFETCH(QByteArray, body);
        QFETCH(QString, reason);
        Serve(status, body);
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(FAILED_WARNING.pattern() + ": " +
                               QRegularExpression::escape(reason)));
        BootAndAnswer();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!StripShown());
        QCOMPARE(Available(), QString());
        QVERIFY(Root()->property("shownProblems").toStringList().isEmpty());
    }

    void AConnectionRefusedIsWarnedOnce() {
        Url_.emplace("ROOST_TEST_UPDATES_URL",
                     ReleaseServer::RefusedUrl().toUtf8());
        Updates updates;
        QSignalSpy checked(&updates, &Updates::checked);
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(FAILED_WARNING.pattern() + ": network error"));
        updates.follow({});
        QVERIFY(checked.wait(TIMEOUT_MS));
        QCOMPARE(updates.available(), QString());
        QVERIFY(updates.url().isEmpty());
    }

    // A check cut after the head of a 200 is the network's failure, not
    // "HTTP 200": the stable round and the beta round.
    void ACheckCutAfterTheHeadNamesTheNetworkError() {
        Serve(200, {});
        Server_->Serve("/releases/latest",
                       ReleaseServer::Route::Cutting(Release("v9.9.9")));
        Updates updates;
        QSignalSpy checked(&updates, &Updates::checked);
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression(FAILED_WARNING.pattern() +
                                                ": network error: .*closed"));
        updates.follow({});
        QVERIFY(checked.wait(TIMEOUT_MS) || !checked.isEmpty());
        QVERIFY(updates.available().isEmpty());
    }

    void ABetaCheckCutAfterTheHeadNamesTheNetworkError() {
        Serve(200, Release("v0.0.1"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Cutting(BetaRelease()));
        Updates updates;
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("roost: the check for a beta build failed: "
                               "network error: .*closed"));
        CheckAs(updates, "0.8.0", BetaOn());
    }

    // The same failure each time is one warning; another reason, or the same
    // after an answer that was good, is another. The check runs again by
    // itself at the interval.
    void ARepeatedFailureIsWarnedOnceAndAGoodAnswerResetsIt() {
        Serve(500, "oops");
        Updates updates;
        updates.setInterval(std::chrono::milliseconds(20));
        QSignalSpy checked(&updates, &Updates::checked);
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(": HTTP 500; the offer stays as it was and the "
                               "check runs again on its timer$"));
        updates.follow({});
        QTRY_VERIFY_WITH_TIMEOUT(checked.size() >= 4, TIMEOUT_MS);

        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(": HTTP 503; the offer stays as it was and the "
                               "check runs again on its timer$"));
        Server_->Answer(503, "later");
        QTRY_VERIFY_WITH_TIMEOUT(checked.size() >= 8, TIMEOUT_MS);

        Server_->Answer(200, Release("v0.0.1"));
        const qsizetype good = checked.size();
        QTRY_VERIFY_WITH_TIMEOUT(checked.size() >= good + 2, TIMEOUT_MS);
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(": HTTP 503; the offer stays as it was and the "
                               "check runs again on its timer$"));
        Server_->Answer(503, "later");
        QTRY_VERIFY_WITH_TIMEOUT(checked.size() >= good + 6, TIMEOUT_MS);
        QVERIFY(Server_->Requests() >= 10);
    }

    // `false` makes no request at all; turning it on makes one.
    void ACheckThatIsOffMakesNoRequest() {
        // uiFontSize is read by the window in the same step as the check: when
        // the font is there, so is the decision about the request.
        constexpr double size = 20;
        WriteSettings(
            {{"updates", QJsonObject{{"check", false}}}, {"uiFontSize", size}});
        Serve(200, Release("v" + Text({Running().Major + 1, 0, 0})));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            Singleton_->theme()->property("uiFont").value<QFont>().pointSizeF(),
            size, TIMEOUT_MS);
        QVERIFY(!Singleton_->updates()->property("enabled").toBool());
        QCOMPARE(Server_->Requests(), 0);
        QVERIFY(!StripShown());

        PatchSettings({{"updates", QJsonObject{{"check", true}}}});
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QCOMPARE(Server_->Requests(), 1);
    }

    // With an offer shown, `false` hides it and `true` shows it again.
    void TurningTheCheckOffHidesTheOffer() {
        Serve(200, Release("v" + Text({Running().Major + 1, 0, 0})));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        PatchSettings({{"updates", QJsonObject{{"check", false}}}});
        QTRY_VERIFY_WITH_TIMEOUT(!StripShown(), TIMEOUT_MS);
        QCOMPARE(Available(), QString());

        QSignalSpy checked(Singleton_->updates(), &Updates::checked);
        PatchSettings({{"updates", QJsonObject{{"check", true}}}});
        QVERIFY(checked.wait(TIMEOUT_MS) || !checked.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QCOMPARE(Server_->Requests(), 2);
    }

    // "Check now" asks at once, without the timer (24 hours here): a release
    // that came after the check of the start is offered in the strip and in the
    // page, by the offer row; the line of the result does not say it again.
    void CheckNowFindsARelease() {
        Serve(200, Release("v0.0.1"));
        BootAndWaitForTheFirstRound();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        QQuickItem* const button = CheckNowButton(page);
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(button->isEnabled(), TIMEOUT_MS);
        QVERIFY(!StripShown());

        Server_->Answer(200, Release("v9.9.9"));
        QSignalSpy checked(Singleton_->updates(), &Updates::checked);
        ClickInSettings(button);
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QCOMPARE(Available(), QString("9.9.9"));
        QCOMPARE(StripText(), QString("roost v9.9.9 is out"));
        // The round has ended, and the page says it once: in the offer row.
        QTRY_COMPARE_WITH_TIMEOUT(checked.count(), 1, TIMEOUT_MS);
        QVERIFY(!Checking());
        QQuickItem* const row = page->findChild<QQuickItem*>("updatesOfferRow");
        QVERIFY(row != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(row->isVisible(), TIMEOUT_MS);
        QCOMPARE(page->findChild<QQuickItem*>("updatesOfferText")
                     ->property("text")
                     .toString(),
                 QString("roost v9.9.9 is out"));
        QCOMPARE(CheckResultText(page), QString());
        QCOMPARE(Server_->Requests(), 2);

        // Dismiss in the window leaves the row, and the line stays empty.
        ClickItem(Strip()->findChild<QQuickItem*>("updateDismissButton"));
        QTRY_VERIFY_WITH_TIMEOUT(!StripShown(), TIMEOUT_MS);
        QVERIFY(row->isVisible());
        QCOMPARE(CheckResultText(page), QString());
    }

    // With nothing newer the page says so, and says "Checking…" while the
    // request is out; the button stays on for that time (a press then asks for
    // nothing), so that it keeps the keyboard focus.
    void CheckNowSaysUpToDate() {
        Serve(200, Release("v0.0.1"));
        BootAndWaitForTheFirstRound();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        QQuickItem* const button = CheckNowButton(page);
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(button->isEnabled(), TIMEOUT_MS);
        // The round of the start already said it.
        QTRY_COMPARE_WITH_TIMEOUT(CheckResultText(page), QString("Up to date"),
                                  TIMEOUT_MS);

        Server_->Hold(true);
        ClickInSettings(button);
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(CheckResultText(page), QString("Checking…"),
                                  TIMEOUT_MS);
        QVERIFY(button->isEnabled());

        QSignalSpy checked(Singleton_->updates(), &Updates::checked);
        Server_->Hold(false);
        Server_->ReleaseHeld();
        QVERIFY(checked.wait(TIMEOUT_MS) || !checked.isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(CheckResultText(page), QString("Up to date"),
                                  TIMEOUT_MS);
        QVERIFY(button->isEnabled());
        QVERIFY(!StripShown());
        QCOMPARE(Server_->Requests(), 2);
    }

    // The page says why a round failed.
    void CheckNowSaysTheFailure() {
        Serve(200, Release("v0.0.1"));
        BootAndWaitForTheFirstRound();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        QQuickItem* const button = CheckNowButton(page);
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(button->isEnabled(), TIMEOUT_MS);

        Server_->Answer(503, "later");
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(FAILED_WARNING.pattern() + ": HTTP 503"));
        ClickInSettings(button);
        QTRY_COMPARE_WITH_TIMEOUT(CheckResultText(page),
                                  QString("Check failed: HTTP 503"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(button->isEnabled(), TIMEOUT_MS);
    }

    // The button is off while the check is off, and a click or a call of it
    // then starts no round.
    void CheckNowIsOffWhileTheCheckIsOff() {
        Serve(200, Release("v0.0.1"));
        BootAndWaitForTheFirstRound();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        QQuickItem* const button = CheckNowButton(page);
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(button->isEnabled(), TIMEOUT_MS);

        SetCheck(false);
        QTRY_VERIFY_WITH_TIMEOUT(!button->isEnabled(), TIMEOUT_MS);
        QCOMPARE(CheckResultText(page), QString());
        // A round starts in the call itself (its request is made there, so
        // `checking` is true on return): that it is not is read at once, with
        // nothing to wait for.
        ClickInSettings(button);
        QVERIFY(!Checking());
        QMetaObject::invokeMethod(Singleton_->updates(), "checkNow");
        QVERIFY(!Checking());
        QCOMPARE(CheckResultText(page), QString());

        // Turned on, the check runs a round of its own and the button is on.
        QSignalSpy checked(Singleton_->updates(), &Updates::checked);
        SetCheck(true);
        QVERIFY(checked.wait(TIMEOUT_MS) || !checked.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(button->isEnabled(), TIMEOUT_MS);
        QCOMPARE(checked.count(), 1);
    }

    // A click or a call in the middle of a round starts no second one.
    void CheckNowInAFlightRoundStartsNoSecond() {
        Serve(200, Release("v0.0.1"));
        Server_->Hold(true);
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        QVERIFY(Checking());
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        QQuickItem* const button = CheckNowButton(page);
        QVERIFY(button != nullptr);
        // The button is on while the round runs: a press is ignored.
        QTRY_VERIFY_WITH_TIMEOUT(button->isEnabled(), TIMEOUT_MS);
        QVERIFY(Checking());
        ClickInSettings(button);
        QMetaObject::invokeMethod(Singleton_->updates(), "checkNow");
        QMetaObject::invokeMethod(Singleton_->updates(), "checkNow");

        QSignalSpy checked(Singleton_->updates(), &Updates::checked);
        Server_->Hold(false);
        Server_->ReleaseHeld();
        QVERIFY(checked.wait(TIMEOUT_MS) || !checked.isEmpty());
        QVERIFY(button->isEnabled());
        // A call after the round is a round: after it the server has seen two
        // requests, and no more (a second one of the calls above would be the
        // third).
        QMetaObject::invokeMethod(Singleton_->updates(), "checkNow");
        QTRY_COMPARE_WITH_TIMEOUT(Server_->AskedFor("/releases/latest"), 2,
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Checking(), TIMEOUT_MS);
        QCOMPARE(Server_->Requests(), 2);
    }

    // With the beta channel on, a round of "Check now" asks for the beta too,
    // and the beta that came since is offered.
    void CheckNowAsksForTheBetaToo() {
        Serve(200, Release("v0.0.1"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Failing(404, "{}"));
        WriteSettings(BetaOn());
        BootAndWaitForTheFirstRound();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 1);
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        QQuickItem* const button = CheckNowButton(page);
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(button->isEnabled(), TIMEOUT_MS);
        QVERIFY(!StripShown());

        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Serving(BetaRelease()));
        ClickInSettings(button);
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QCOMPARE(Available(), BETA_BUILD);
        QCOMPARE(Server_->AskedFor("/releases/latest"), 2);
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 2);
        // The offer row names it; the line of the result does not.
        QQuickItem* const row = page->findChild<QQuickItem*>("updatesOfferRow");
        QVERIFY(row != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(row->isVisible() && !Checking(), TIMEOUT_MS);
        QCOMPARE(page->findChild<QQuickItem*>("updatesOfferText")
                     ->property("text")
                     .toString(),
                 QString("roost v%1 is out").arg(BETA_BUILD));
        QCOMPARE(CheckResultText(page), QString());
    }

    // The button that has the keyboard keeps it through the round it starts: a
    // button that is off for the round would lose the focus, and the focus
    // would not come back.
    void CheckNowKeepsTheKeyboardFocusThroughTheRound() {
        Serve(200, Release("v0.0.1"));
        BootAndWaitForTheFirstRound();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        QQuickItem* const button = CheckNowButton(page);
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(button->isEnabled(), TIMEOUT_MS);

        // What Tab does: the focus comes to the button.
        button->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(button->hasActiveFocus(), TIMEOUT_MS);

        Server_->Hold(true);
        QTest::keyClick(button->window(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        QVERIFY(Checking());
        QVERIFY(button->hasActiveFocus());

        QSignalSpy checked(Singleton_->updates(), &Updates::checked);
        Server_->Hold(false);
        Server_->ReleaseHeld();
        QVERIFY(checked.wait(TIMEOUT_MS) || !checked.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!Checking(), TIMEOUT_MS);
        QVERIFY(button->hasActiveFocus());
        QCOMPARE(Server_->AskedFor("/releases/latest"), 2);
    }

    // The line of the result stays in the layout, empty, so that the page does
    // not jump when it fills and empties; a screen reader reads its text.
    void TheCheckResultLineKeepsItsPlaceAndIsRead() {
        Serve(200, Release("v0.0.1"));
        BootAndWaitForTheFirstRound();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        QQuickItem* const line =
            page->findChild<QQuickItem*>("updatesCheckResult");
        QVERIFY(line != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(CheckResultText(page), QString("Up to date"),
                                  TIMEOUT_MS);

        const auto pageHeight = [page] {
            return page->property("implicitHeight").toReal();
        };
        // The layout has caught up with the page: the rows have its width less
        // the hairline of their card on each side.
        QQuickItem* const checkRow =
            page->findChild<QQuickItem*>("updatesCheckRow");
        QVERIFY(checkRow != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(checkRow->width() == page->width() - 2,
                                 TIMEOUT_MS);
        const qreal filledPageHeight = pageHeight();
        const qreal filledHeight = line->height();
        QVERIFY(filledHeight > 0);
        QAccessibleInterface* const reader =
            QAccessible::queryAccessibleInterface(line);
        QVERIFY(reader != nullptr);
        QCOMPARE(reader->role(), QAccessible::StaticText);
        QCOMPARE(reader->text(QAccessible::Name), QString("Up to date"));

        // Off: the line is empty and keeps its place.
        QSignalSpy frames(page->window(), &QQuickWindow::frameSwapped);
        SetCheck(false);
        QTRY_COMPARE_WITH_TIMEOUT(line->property("text").toString(), QString(),
                                  TIMEOUT_MS);
        // Two frames after the change: the layout has been polished.
        QTRY_VERIFY_WITH_TIMEOUT(frames.count() >= 2, TIMEOUT_MS);
        QVERIFY(line->isVisible());
        QCOMPARE(line->height(), filledHeight);
        QCOMPARE(pageHeight(), filledPageHeight);
        QCOMPARE(reader->text(QAccessible::Name), QString());
    }

    // The beta channel turned off while its request is the last of the round
    // ends the round (the request is dropped, nothing else will end it).
    void TurningTheBetaOffInTheMiddleOfARoundEndsTheRound() {
        Serve(200, Release("v9.9.9"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Waiting(BetaRelease()));
        WriteSettings(BetaOn());
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        // The beta request waits; the strip is shown, so the answer of the
        // latest release has been read: the beta request is the last one out.
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QVERIFY(Checking());

        QSignalSpy checked(Singleton_->updates(), &Updates::checked);
        PatchSettings({{"updates", QJsonObject{{"beta", false}}}});
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Abandoned(), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(checked.count(), 1, TIMEOUT_MS);
        QVERIFY(!Checking());
        QCOMPARE(Available(), QString("9.9.9"));
    }

    // A round found a beta; the beta is turned off with no round running: the
    // line of the result does not name the beta that is no longer offered.
    void TurningTheBetaOffAfterARoundThatFoundItSaysUpToDate() {
        Serve(200, Release("v0.0.1"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Serving(BetaRelease()));
        WriteSettings(BetaOn());
        BootAndWaitForTheFirstRound();
        if (QTest::currentTestFailed()) {
            return;
        }
        Updates* const updates = Singleton_->updates();
        QTRY_VERIFY_WITH_TIMEOUT(StripShown() && !Checking(), TIMEOUT_MS);
        QCOMPARE(Available(), BETA_BUILD);
        // Shown by the offer, not by the line of the result.
        QCOMPARE(updates->checkResult(), QString());

        PatchSettings({{"updates", QJsonObject{{"beta", false}}}});
        QTRY_COMPARE_WITH_TIMEOUT(updates->newest(), QString(), TIMEOUT_MS);
        QVERIFY(!Checking());
        QCOMPARE(updates->checkResult(), QString("Up to date"));
    }

    // The beta turned off while the request for the latest release is still
    // out drops the beta request only: the round ends with the other one.
    void TurningTheBetaOffWhileTheLatestIsOutDoesNotEndTheRound() {
        Serve(200, Release("v0.0.1"));
        Server_->Hold(true);
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Waiting(BetaRelease()));
        WriteSettings(BetaOn());
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 2, TIMEOUT_MS);

        QSignalSpy checked(Singleton_->updates(), &Updates::checked);
        PatchSettings({{"updates", QJsonObject{{"beta", false}}}});
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Abandoned(), 1, TIMEOUT_MS);
        QVERIFY(Checking());
        QCOMPARE(checked.count(), 0);

        Server_->Hold(false);
        Server_->ReleaseHeld();
        QTRY_COMPARE_WITH_TIMEOUT(checked.count(), 1, TIMEOUT_MS);
        QVERIFY(!Checking());
    }

    // The beta turned on while the request for the latest release is out asks
    // for the beta, and the round ends once, with both answers.
    void TurningTheBetaOnInTheMiddleOfARoundAsksForItAndEndsOnce() {
        Serve(200, Release("v0.0.1"));
        Server_->Hold(true);
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Serving(BetaRelease()));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 0);

        QSignalSpy checked(Singleton_->updates(), &Updates::checked);
        PatchSettings({{"updates", QJsonObject{{"beta", true}}}});
        QTRY_COMPARE_WITH_TIMEOUT(Server_->AskedFor("/releases/tags/beta"), 1,
                                  TIMEOUT_MS);
        // The beta answer is read (the strip offers it); the round is not over.
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QVERIFY(Checking());
        QCOMPARE(checked.count(), 0);

        Server_->Hold(false);
        Server_->ReleaseHeld();
        QTRY_COMPARE_WITH_TIMEOUT(checked.count(), 1, TIMEOUT_MS);
        QVERIFY(!Checking());
        QCOMPARE(Available(), BETA_BUILD);
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 1);
    }

    // The check turned off in the middle of a round drops both requests and
    // leaves no line behind: the round does not end, no result comes.
    void TurningTheCheckOffInTheMiddleOfARoundLeavesNoResult() {
        Serve(200, Release("v0.0.1"));
        Server_->Hold(true);
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Waiting(BetaRelease()));
        WriteSettings(BetaOn());
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 2, TIMEOUT_MS);
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(CheckResultText(page), QString("Checking…"),
                                  TIMEOUT_MS);

        QSignalSpy checked(Singleton_->updates(), &Updates::checked);
        SetCheck(false);
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Abandoned(), 2, TIMEOUT_MS);
        QVERIFY(!Checking());
        QCOMPARE(CheckResultText(page), QString());
        QCOMPARE(checked.count(), 0);

        // On again: a round of its own, and its result.
        Server_->Hold(false);
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Failing(404, "{}"));
        SetCheck(true);
        QTRY_COMPARE_WITH_TIMEOUT(CheckResultText(page), QString("Up to date"),
                                  TIMEOUT_MS);
        QCOMPARE(checked.count(), 1);
    }

    // A settings document that cannot be read leaves the check on.
    void ASettingsThatCannotBeReadLeavesTheCheckOn() {
        const QString path = Dir_->filePath("config/settings.json");
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QSaveFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("{not json");
        QVERIFY(file.commit());
        Serve(200, Release("v" + Text({Running().Major + 1, 0, 0})));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QVERIFY(Singleton_->updates()->property("enabled").toBool());
        QCOMPARE(Server_->Requests(), 1);
    }

    void TurningTheCheckOffCancelsTheRequestInFlight() {
        Serve(200, Release("v" + Text({Running().Major + 1, 0, 0})));
        Server_->Hold(true);
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        PatchSettings({{"updates", QJsonObject{{"check", false}}}});
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Abandoned(), 1, TIMEOUT_MS);
        QVERIFY(!StripShown());
        // Off: the window keeps quiet.
        QCOMPARE(Server_->Requests(), 1);
        QVERIFY(!Singleton_->updates()->property("enabled").toBool());
    }

    // A value that is no bool is the default, and a problem the window says.
    void ACheckThatIsNoBoolIsOnAndAProblem_data() {
        QTest::addColumn<QJsonValue>("value");
        QTest::addColumn<bool>("isSection");
        QTest::addColumn<QString>("problem");
        QTest::newRow("a string")
            << QJsonValue("no") << false
            << "settings.updates.check is ignored: it must be true or false; "
               "the check is on";
        QTest::newRow("a number")
            << QJsonValue(0) << false
            << "settings.updates.check is ignored: it must be true or false; "
               "the check is on";
        QTest::newRow("the section is no object")
            << QJsonValue("off") << true
            << "settings.updates is ignored: it must be an object with "
               "check; the check is on";
    }

    void ACheckThatIsNoBoolIsOnAndAProblem() {
        QFETCH(QJsonValue, value);
        QFETCH(bool, isSection);
        QFETCH(QString, problem);
        WriteSettings(
            {{"updates",
              isSection ? value : QJsonValue(QJsonObject{{"check", value}})}});
        Serve(200, Release("v" + Text({Running().Major + 1, 0, 0})));
        QTest::ignoreMessage(
            QtWarningMsg, QRegularExpression(
                              QRegularExpression::escape("roost: " + problem)));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QCOMPARE(Server_->Requests(), 1);
        QCOMPARE(Root()->property("shownProblems").toStringList(),
                 QStringList{problem});
    }

    // Dismiss hides the version; it stays hidden after the window and its
    // check start again, and a newer version is offered anew.
    void DismissLastsUntilANewerVersionComes() {
        const ReleaseVersion now = Running();
        const ReleaseVersion first{now.Major + 1, 0, 0};
        const ReleaseVersion second{now.Major + 1, 0, 1};
        Serve(200, Release("v" + Text(first)));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        ClickItem(Strip()->findChild<QQuickItem*>("updateDismissButton"));
        QTRY_VERIFY_WITH_TIMEOUT(!StripShown(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(StoredUpdates(),
                                  (QJsonObject{{"dismissed", Text(first)}}),
                                  TIMEOUT_MS);

        // The window starts again: the check finds the same version.
        CloseWindow();
        Server_->Hold(true);
        OpenWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        AnswerHeld();
        QVERIFY(!StripShown());
        QCOMPARE(Server_->Requests(), 2);

        // A newer one is out.
        CloseWindow();
        Server_->Answer(200, Release("v" + Text(second)));
        Server_->Hold(true);
        OpenWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        AnswerHeld();
        QVERIFY(StripShown());
        QCOMPARE(Strip()
                     ->findChild<QQuickItem*>("updateText")
                     ->property("text")
                     .toString(),
                 QString("roost v%1 is out").arg(Text(second)));
        // The dismissal of the older one is not touched until it is made.
        QCOMPARE(StoredUpdates(), (QJsonObject{{"dismissed", Text(first)}}));
    }

    // The document `updates` is what the window follows: a dismissal written
    // by another window hides the offer here.
    void ADismissalWrittenElsewhereHidesTheOffer() {
        Serve(200, Release("v" + Text({Running().Major + 1, 0, 0})));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        const QFuture<rpc::Result> writing = Api_->Store().Patch(
            QStringLiteral("updates"),
            QJsonObject{{"dismissed", Text({Running().Major + 1, 0, 0})}});
        QTRY_VERIFY_WITH_TIMEOUT(writing.isFinished(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!StripShown(), TIMEOUT_MS);
    }

    // Dismiss hides the strip, not the update: `available` is empty, `newest`
    // is still the version, and the page, the download and the install go on
    // following it.
    void ADismissedUpdateCanStillBeInstalled() {
        ServeRelease();
        BootToInstallHere();
        if (QTest::currentTestFailed()) {
            return;
        }
        Updates& updates = *Singleton_->updates();
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QCOMPARE(Available(), QString("9.9.9"));
        QCOMPARE(updates.property("newest").toString(), QString("9.9.9"));
        QVERIFY(updates.canInstall());

        ClickItem(Strip()->findChild<QQuickItem*>("updateDismissButton"));
        QTRY_VERIFY_WITH_TIMEOUT(!StripShown(), TIMEOUT_MS);
        QCOMPARE(Available(), QString());
        QCOMPARE(updates.property("newest").toString(), QString("9.9.9"));
        QCOMPARE(updates.url(), RELEASE_PAGE);
        QVERIFY(updates.canDownload());
        QVERIFY(updates.canInstall());

        // The installer sees the install: nothing was fetched before it.
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 0);
        updates.install();
        QTRY_COMPARE_WITH_TIMEOUT(Quits_, 1, InstallWaitMs());
        QCOMPARE(Relaunched_.size(), 1);
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 1);
    }

    // `newest` follows the check and the state of dismissals, not Dismiss: it
    // is empty while the check is off and while there is nothing newer.
    void TheNewestIsEmptyWithoutANewerReleaseOrACheck() {
        ServeRelease();
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        Updates& updates = *Singleton_->updates();
        QCOMPARE(updates.property("newest").toString(), QString("9.9.9"));
        SetCheck(false);
        QTRY_VERIFY_WITH_TIMEOUT(!updates.enabled(), TIMEOUT_MS);
        QCOMPARE(updates.property("newest").toString(), QString());
        QVERIFY(updates.url().isEmpty());
        QVERIFY(!updates.canDownload());
        QVERIFY(!updates.canInstall());
    }

    // The other case: the check is on and the document is read, and the
    // release is not newer than this build.
    void TheNewestIsEmptyWithoutANewerRelease() {
        Serve(200, Release("v0.0.1"));
        BootAndAnswer();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitUntilUpdatesDocumentIsRead();
        if (QTest::currentTestFailed()) {
            return;
        }
        Updates& updates = *Singleton_->updates();
        QVERIFY(updates.enabled());
        QCOMPARE(updates.property("newest").toString(), QString());
        QVERIFY(updates.url().isEmpty());
        QVERIFY(!updates.canDownload());
        QVERIFY(!updates.canInstall());
    }

    // The Updates page offers the install of a newer release, with the text of
    // the strip, and keeps doing so after the strip is dismissed; its button
    // installs.
    void TheUpdatesPageOffersTheInstallAlsoAfterDismiss() {
        ServeRelease();
        BootToInstallHere();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        const auto find = [page](const char* name) {
            return page->findChild<QQuickItem*>(name);
        };
        QQuickItem* const row = find("updatesOfferRow");
        QVERIFY(row != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(row->isVisible(), TIMEOUT_MS);
        QCOMPARE(find("updatesOfferText")->property("text").toString(),
                 QString("roost v9.9.9 is out"));
        QCOMPARE(
            find("updatesOfferText")->property("text"),
            Strip()->findChild<QQuickItem*>("updateText")->property("text"));
        QTRY_VERIFY_WITH_TIMEOUT(find("updatesInstallButton")->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(find("updatesInstallButton")->isEnabled());
        QCOMPARE(find("updatesInstallButton")->property("text").toString(),
                 QString("Install and restart"));
        QVERIFY(find("updatesReleaseButton")->isVisible());

        // Dismiss in the window hides the strip, and the row stays.
        ClickItem(Strip()->findChild<QQuickItem*>("updateDismissButton"));
        QTRY_VERIFY_WITH_TIMEOUT(!StripShown(), TIMEOUT_MS);
        QVERIFY(row->isVisible());
        QCOMPARE(find("updatesOfferText")->property("text").toString(),
                 QString("roost v9.9.9 is out"));
        QVERIFY(find("updatesInstallButton")->isVisible());

        // The release page goes out by the window's signal, no browser.
        QSignalSpy opened(page->window(), SIGNAL(releaseOpened(QUrl)));
        ClickInSettings(find("updatesReleaseButton"));
        QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, TIMEOUT_MS);
        QCOMPARE(opened.first().at(0).toUrl(), QUrl(RELEASE_PAGE));

        // The button installs: the installer of the case sees it.
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 0);
        ClickInSettings(find("updatesInstallButton"));
        QTRY_COMPARE_WITH_TIMEOUT(Quits_, 1, InstallWaitMs());
        QCOMPARE(Relaunched_.size(), 1);
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 1);
        // The install ended the window: the row says so, as the strip does.
        QCOMPARE(find("updatesOfferText")->property("text").toString(),
                 QString("Installing roost v9.9.9…"));
        // The button stays on while the install runs (a disabled one would
        // drop the keyboard); a press is ignored by install().
        QVERIFY(find("updatesInstallButton")->isEnabled());
    }

    // The text of the offer has the width of its column to itself: the buttons
    // are under it, so it is one line, not elided, and nothing covers it, at
    // the size the window opens with and at the least width it allows.
    void TheOfferTextIsNotSqueezedByItsButtons() {
        ServeRelease();
        BootToInstallHere();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        const auto find = [page](const char* name) {
            return page->findChild<QQuickItem*>(name);
        };
        QQuickItem* const text = find("updatesOfferText");
        QQuickItem* const install = find("updatesInstallButton");
        QQuickItem* const release = find("updatesReleaseButton");
        QVERIFY(text != nullptr);
        QVERIFY(install != nullptr);
        QVERIFY(release != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(text->isVisible(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(install->isVisible(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(release->isVisible(), TIMEOUT_MS);
        QQuickWindow* const window = page->window();
        QVERIFY(window != nullptr);

        QQuickItem* const row = find("updatesOfferRow");
        QVERIFY(row != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(window->isExposed(), TIMEOUT_MS);

        const auto check = [&](const char* where) {
            // The layout has caught up with the window: the row has the
            // width of the page less the hairline of its card on each side.
            QTRY_VERIFY2_WITH_TIMEOUT(row->width() == page->width() - 2 &&
                                          text->width() > 0 &&
                                          install->width() > 0,
                                      where, TIMEOUT_MS);
            QCOMPARE(text->property("lineCount").toInt(), 1);
            QVERIFY2(!text->property("truncated").toBool(), where);
            // Wide enough for the one line it has.
            QVERIFY2(text->width() >= text->implicitWidth(), where);
            const auto box = [](QQuickItem* item) {
                return QRectF(item->mapToScene(QPointF(0, 0)),
                              QSizeF(item->width(), item->height()));
            };
            QVERIFY2(!box(text).intersects(box(install)), where);
            QVERIFY2(!box(text).intersects(box(release)), where);
            QVERIFY2(!box(install).intersects(box(release)), where);
        };
        check("default size");
        QVERIFY(testing::SaveSnapshot(window, "default"));
        // The least width: the window can be no narrower.
        window->setWidth(window->minimumWidth());
        QTRY_COMPARE_WITH_TIMEOUT(window->width(), window->minimumWidth(),
                                  TIMEOUT_MS);
        check("least width");
        QVERIFY(testing::SaveSnapshot(window, "least"));
    }

    // The same for the strip of the main window (#682): its text is whole
    // (not truncated, as wide as its words need) and the buttons do not cover
    // it, at the default and at the least width of the window.
    void TheStripTextIsNotSqueezedByItsButtons() {
        ServeRelease();
        BootToInstallHere();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        const auto find = [this](const char* name) {
            return Strip()->findChild<QQuickItem*>(name);
        };
        QQuickItem* const text = find("updateText");
        QQuickItem* const install = find("updateInstallButton");
        QQuickItem* const link = find("updateLinkButton");
        QQuickItem* const dismiss = find("updateDismissButton");
        QVERIFY(text != nullptr);
        QVERIFY(install != nullptr);
        QVERIFY(link != nullptr);
        QVERIFY(dismiss != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(install->isVisible() && link->isVisible(),
                                 TIMEOUT_MS);
        QQuickWindow* const window = Window();
        QTRY_VERIFY_WITH_TIMEOUT(window->isExposed(), TIMEOUT_MS);

        const auto box = [](QQuickItem* item) {
            return QRectF(item->mapToScene(QPointF(0, 0)),
                          QSizeF(item->width(), item->height()));
        };
        const auto check = [&](const char* where) {
            QTRY_VERIFY2_WITH_TIMEOUT(Strip()->width() == window->width() &&
                                          text->width() > 0 &&
                                          install->width() > 0,
                                      where, TIMEOUT_MS);
            QVERIFY2(!text->property("truncated").toBool(), where);
            QVERIFY2(text->width() >= text->implicitWidth() ||
                         text->property("lineCount").toInt() > 1,
                     where);
            // The text is not squeezed to a few letters.
            QVERIFY2(text->width() >= 100, where);
            for (QQuickItem* button : {install, link, dismiss}) {
                QVERIFY2(!box(text).intersects(box(button)), where);
                QVERIFY2(box(Strip()).contains(box(button)), where);
            }
        };
        check("default size");
        window->setWidth(window->minimumWidth());
        QTRY_COMPARE_WITH_TIMEOUT(window->width(), window->minimumWidth(),
                                  TIMEOUT_MS);
        check("least width");
    }

    // No newer release: the row is not there.
    void TheUpdatesPageHasNoOfferWithoutANewerRelease() {
        Serve(200, Release("v0.0.1"));
        BootAndAnswer();
        if (QTest::currentTestFailed()) {
            return;
        }
        // The document is read, so the empty `newest` is "nothing newer", not
        // "not read yet".
        WaitUntilUpdatesDocumentIsRead();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(page->isVisible(), TIMEOUT_MS);
        const QQuickItem* const row =
            page->findChild<QQuickItem*>("updatesOfferRow");
        QVERIFY(row != nullptr && !row->isVisible());
        QCOMPARE(Singleton_->updates()->property("newest").toString(),
                 QString());
    }

    // ---- the download of a package --------------------------------------

    // The name of the package of this platform and arch, as the package scripts
    // name it; and where the files of the repository are.
    void ThePackageAndTheRepositoryAreNamed() {
#if defined(Q_OS_MACOS)
        const QString arch = QSysInfo::buildCpuArchitecture();
        QVERIFY(arch == "arm64" || arch == "x86_64");
        QCOMPARE(packageAssetName("1.2.3"),
                 QString("roost-1.2.3-macos-%1.dmg").arg(arch));
#elif defined(Q_OS_LINUX)
        QCOMPARE(packageAssetName("1.2.3"),
                 QSysInfo::buildCpuArchitecture() == "x86_64"
                     ? QString("roost-x86_64.AppImage")
                     : QString("roost-aarch64.AppImage"));
#endif
        const ScopedEnv noServer("ROOST_TEST_UPDATES_URL", QByteArray());
        QCOMPARE(assetUrlPrefix("v1.2.3"),
                 QString("https://github.com/zexUlt/roost/releases/download/"
                         "v1.2.3/"));
        const ScopedEnv server(
            "ROOST_TEST_UPDATES_URL",
            QByteArray("http://127.0.0.1:8/releases/latest"));
        QCOMPARE(assetUrlPrefix("v1.2.3"),
                 QString("http://127.0.0.1:8/releases/download/v1.2.3/"));
    }

    // The names of the packages and the beta package of every platform and
    // arch, on whichever runner: the platform and the arch are arguments.
    void ThePackageNameIsChosenByThePlatformAndTheArch_data() {
        QTest::addColumn<int>("platform");
        QTest::addColumn<QString>("arch");
        QTest::addColumn<QString>("package");
        QTest::addColumn<bool>("beta");
        const int mac = static_cast<int>(EPlatform::Mac);
        const int linux = static_cast<int>(EPlatform::Linux);
        QTest::newRow("mac arm64")
            << mac << "arm64" << "roost-1.2.3-macos-arm64.dmg" << true;
        QTest::newRow("mac x86_64")
            << mac << "x86_64" << "roost-1.2.3-macos-x86_64.dmg" << false;
        QTest::newRow("mac other")
            << mac << "riscv64" << "roost-1.2.3-macos-riscv64.dmg" << false;
        QTest::newRow("linux x86_64")
            << linux << "x86_64" << "roost-x86_64.AppImage" << false;
        QTest::newRow("linux arm64")
            << linux << "arm64" << "roost-aarch64.AppImage" << false;
        QTest::newRow("linux other") << linux << "riscv64" << "" << false;
    }

    void ThePackageNameIsChosenByThePlatformAndTheArch() {
        QFETCH(int, platform);
        QFETCH(QString, arch);
        QFETCH(QString, package);
        QFETCH(bool, beta);
        const auto host = static_cast<EPlatform>(platform);
        QCOMPARE(packageAssetName("1.2.3", host, arch), package);
        QCOMPARE(betaPackageExists(host, arch), beta);
    }

    // ---- the beta channel: the check ----------------------------------

    // With the switch off only `latest` is asked, and a beta is not offered;
    // a running beta is offered the release of its own X.Y.Z, not an older one.
    void WithoutTheSwitchOnlyTheLatestReleaseIsAsked_data() {
        QTest::addColumn<QString>("stable");
        QTest::addColumn<QString>("shown");
        QTest::newRow("the release of the running beta") << "v0.8.1"
                                                         << "0.8.1";
        QTest::newRow("an older release") << "v0.8.0" << "";
    }

    void WithoutTheSwitchOnlyTheLatestReleaseIsAsked() {
        QFETCH(QString, stable);
        QFETCH(QString, shown);
        Serve(200, Release(stable));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Serving(BetaRelease(
                           {.Version = "0.8.2-beta.20261201.0005"})));
        Updates updates;
        CheckAs(updates, "0.8.1-beta.20261130.2105", {});
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 0);
        QCOMPARE(Server_->AskedFor("/releases/latest"), 1);
        QVERIFY(!updates.beta());
        QCOMPARE(updates.available(), shown);
    }

    void TheOfferIsTheHighestNewerVersion_data() {
        QTest::addColumn<QString>("running");
        QTest::addColumn<QString>("stable");
        QTest::addColumn<QString>("beta");
        QTest::addColumn<QString>("shown");
        const auto row = [](const char* name, const char* running,
                            const char* stable, const char* beta,
                            const char* shown) {
            QTest::newRow(name) << running << stable << beta << shown;
        };
        row("a beta over the release it is above", "0.8.0", "v0.8.0",
            "0.8.1-beta.20261130.2105", "0.8.1-beta.20261130.2105");
        row("a newer beta for a running beta", "0.8.1-beta.20261130.2105",
            "v0.8.0", "0.8.1-beta.20261201.0005", "0.8.1-beta.20261201.0005");
        row("the release of the X.Y.Z of the beta, which is above it",
            "0.8.1-beta.20261130.2105", "v0.8.1", "0.8.1-beta.20261201.0005",
            "0.8.1");
        row("a beta above an older release", "0.8.0", "v0.8.1",
            "0.8.2-beta.20261201.0005", "0.8.2-beta.20261201.0005");
        row("a release above a beta", "0.8.0", "v0.8.2",
            "0.8.1-beta.20261201.0005", "0.8.2");
        row("an older beta", "0.8.1-beta.20261201.0005", "v0.8.0",
            "0.8.1-beta.20261130.2105", "");
        row("the beta that runs", "0.8.1-beta.20261130.2105", "v0.8.0",
            "0.8.1-beta.20261130.2105", "");
        row("a beta below the running release", "0.8.1", "v0.8.0",
            "0.8.1-beta.20261201.0005", "");
        row("no beta, a release", "0.8.0", "v0.8.1", "", "0.8.1");
        row("no beta, no release", "0.8.0", "v0.8.0", "", "");
    }

    void TheOfferIsTheHighestNewerVersion() {
        QFETCH(QString, running);
        QFETCH(QString, stable);
        QFETCH(QString, beta);
        QFETCH(QString, shown);
        Serve(200, Release(stable));
        // A 404 is "there is no beta": no warning (the case fails on one).
        Server_->Serve("/releases/tags/beta",
                       beta.isEmpty() ? ReleaseServer::Route::Failing(
                                            404, R"({"message":"Not Found"})")
                                      : ReleaseServer::Route::Serving(
                                            BetaRelease({.Version = beta})));
        Updates updates;
        CheckAs(updates, running, BetaOn());
        QVERIFY(updates.beta());
        QCOMPARE(Server_->AskedFor("/releases/latest"), 1);
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 1);
        QCOMPARE(updates.available(), shown);
        QCOMPARE(updates.url(), shown.isEmpty()          ? QString()
                                : shown.contains("beta") ? BETA_PAGE
                                                         : RELEASE_PAGE);
    }

    // The offer in the strip of the window, the way the beta is asked.
    void ABetaIsOfferedInTheStrip() {
        Serve(200, Release("v0.0.1"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Serving(BetaRelease()));
        WriteSettings(BetaOn());
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QCOMPARE(StripText(), QString("roost v%1 is out").arg(BETA_BUILD));
        QCOMPARE(Available(), BETA_BUILD);
        QCOMPARE(Singleton_->updates()->property("url").toString(), BETA_PAGE);
        QVERIFY(Singleton_->updates()->property("beta").toBool());
        QVERIFY(Root()->property("shownProblems").toStringList().isEmpty());
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 1);
        // The same way as the check of releases asks.
        QVERIFY(Server_->FirstRequest().startsWith("GET /releases/"));
    }

    // ---- the REST limit of the IP is used up -----------------------------

    // The API answers 403 or 429 with no requests left: the release is found
    // by the redirect of the page `releases/latest`, nothing is warned of, and
    // the files are the ones under the tag.
    void AnExhaustedApiLimitFallsBackToTheLatestPage_data() {
        QTest::addColumn<int>("status");
        QTest::newRow("403") << 403;
        QTest::newRow("429") << 429;
    }

    void AnExhaustedApiLimitFallsBackToTheLatestPage() {
        QFETCH(int, status);
        Serve(200, {});
        Server_->Serve("/releases/latest",
                       ReleaseServer::Route::RateLimited(status));
        Server_->Serve("/github/releases/latest",
                       ReleaseServer::Route::Redirecting(
                           "https://github.com/zexUlt/roost/releases/tag/"
                           "v9.9.9"));
        Updates updates;
        // A warning of the check fails the case.
        CheckAs(updates, "0.8.0", {});
        QCOMPARE(Server_->AskedFor("/releases/latest"), 1);
        QCOMPARE(Server_->AskedFor("/github/releases/latest"), 1);
        QCOMPARE(updates.available(), QString("9.9.9"));
        QCOMPARE(updates.url(),
                 QString("https://github.com/zexUlt/roost/releases/tag/"
                         "v9.9.9"));
        QVERIFY(updates.canDownload() || packageAssetName("9.9.9").isEmpty());
    }

    // The page does not name a release of this repository: one failure, said
    // once, and nothing is offered.
    void ALatestPageWithoutATagIsAFailure_data() {
        QTest::addColumn<int>("pageStatus");
        QTest::addColumn<QByteArray>("location");
        QTest::addColumn<QString>("failure");
        const QString noTag = "no redirect to a release tag";
        QTest::newRow("tag that is not a version")
            << 302
            << QByteArray(
                   "https://github.com/zexUlt/roost/releases/tag/nightly")
            << QString();
        QTest::newRow("Location outside the repository")
            << 302
            << QByteArray(
                   "https://github.com/other/roost/releases/tag/"
                   "v9.9.9")
            << noTag;
        QTest::newRow("no releases yet")
            << 302 << QByteArray("https://github.com/zexUlt/roost/releases")
            << noTag;
        QTest::newRow("429 of the page") << 429 << QByteArray() << "HTTP 429";
        QTest::newRow("200 and no redirect") << 200 << QByteArray() << noTag;
    }

    void ALatestPageWithoutATagIsAFailure() {
        QFETCH(int, pageStatus);
        QFETCH(QByteArray, location);
        QFETCH(QString, failure);
        Serve(200, {});
        Server_->Serve("/releases/latest", ReleaseServer::Route::RateLimited());
        Server_->Serve("/github/releases/latest",
                       pageStatus == 302
                           ? ReleaseServer::Route::Redirecting(location)
                           : ReleaseServer::Route::Failing(pageStatus, {}));
        if (!failure.isEmpty()) {
            QTest::ignoreMessage(
                QtWarningMsg,
                QRegularExpression(FAILED_WARNING.pattern() + ": " +
                                   QRegularExpression::escape(failure)));
        }
        Updates updates;
        CheckAs(updates, "0.8.0", {});
        QCOMPARE(Server_->AskedFor("/github/releases/latest"), 1);
        QCOMPARE(updates.available(), QString());
        QCOMPARE(updates.checkResult(), failure.isEmpty()
                                            ? QString("Up to date")
                                            : "Check failed: " + failure);
    }

    // A relative Location is the page of github.com's repository, in a test
    // as in production.
    void ARelativeLocationOfTheLatestPageIsAccepted() {
        Serve(200, {});
        Server_->Serve("/releases/latest", ReleaseServer::Route::RateLimited());
        Server_->Serve("/github/releases/latest",
                       ReleaseServer::Route::Redirecting(
                           "/zexUlt/roost/releases/tag/v9.9.9"));
        Updates updates;
        CheckAs(updates, "0.8.0", {});
        QCOMPARE(updates.available(), QString("9.9.9"));
    }

    // The text of a round that ended with "Beta not checked" does not outlive
    // the beta: switched off, the round says what is left.
    void ABetaSwitchedOffDropsTheBetaNotCheckedText() {
        Serve(200, {});
        Server_->Serve("/releases/latest", ReleaseServer::Route::RateLimited());
        Server_->Serve("/github/releases/latest",
                       ReleaseServer::Route::Redirecting(
                           "https://github.com/zexUlt/roost/releases/tag/"
                           "v0.8.0"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::RateLimited());
        Updates updates;
        IgnoreBetaLimitWarning();
        CheckAs(updates, "0.8.0", BetaOn());
        QCOMPARE(updates.checkResult(),
                 QString("Beta not checked: GitHub API rate limit, try later"));
        updates.follow(BetaOn(false));
        QCOMPARE(updates.checkResult(), QString("Up to date"));
    }

    // With the beta on and the limit used up on the first check there is no
    // answer of the beta: the round does not say "Up to date".
    void ABetaNeverCheckedForTheLimitIsNotUpToDate() {
        Serve(200, {});
        Server_->Serve("/releases/latest", ReleaseServer::Route::RateLimited());
        Server_->Serve("/github/releases/latest",
                       ReleaseServer::Route::Redirecting(
                           "https://github.com/zexUlt/roost/releases/tag/"
                           "v0.8.0"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::RateLimited());
        Updates updates;
        IgnoreBetaLimitWarning();
        CheckAs(updates, "0.8.0", BetaOn());
        QCOMPARE(updates.available(), QString());
        QCOMPARE(updates.checkResult(),
                 QString("Beta not checked: GitHub API rate limit, try later"));
    }

    // A 403 that is not the limit stays a failure.
    void AForbiddenWithoutTheLimitIsStillAFailure() {
        Serve(403, "{}");
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(FAILED_WARNING.pattern() + ": HTTP 403"));
        Updates updates;
        CheckAs(updates, "0.8.0", {});
        QCOMPARE(Server_->AskedFor("/github/releases/latest"), 0);
        QCOMPARE(updates.available(), QString());
    }

    // The beta is only in the API: with the limit used up it is not
    // asked again (one warning), while the release is found by the page.
    void ABetaWithAnExhaustedLimitKeepsItsAnswer() {
        Serve(200, {});
        Server_->Serve("/releases/latest", ReleaseServer::Route::RateLimited());
        Server_->Serve("/github/releases/latest",
                       ReleaseServer::Route::Redirecting(
                           "https://github.com/zexUlt/roost/releases/tag/"
                           "v0.8.1"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Serving(BetaRelease(
                           {.Version = "0.8.2-beta.20261130.2105"})));
        Updates updates;
        updates.setInterval(std::chrono::milliseconds(20));
        QSignalSpy checked(&updates, &Updates::checked);
        updates.setRunningVersion("0.8.0");
        updates.followState({});
        updates.follow(BetaOn());
        QTRY_VERIFY_WITH_TIMEOUT(checked.size() >= 1, TIMEOUT_MS);
        // The beta channel works beside the fallback.
        QCOMPARE(updates.available(), QString("0.8.2-beta.20261130.2105"));

        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::RateLimited());
        IgnoreBetaLimitWarning();
        const qsizetype before = checked.size();
        QTRY_VERIFY_WITH_TIMEOUT(checked.size() >= before + 1, TIMEOUT_MS);
        // The first limited round has said it; any further one is a failure.
        QTest::failOnWarning(QRegularExpression("rate-limited"));
        QTRY_VERIFY_WITH_TIMEOUT(checked.size() >= before + 3, TIMEOUT_MS);
        QCOMPARE(updates.available(), QString("0.8.2-beta.20261130.2105"));
    }

    // Not the beta of this repository's CI: nothing is offered, and nothing is
    // said, since the answer is fine and there is only nothing to offer.
    void AReleaseThatIsNoValidBetaIsNotOffered_data() {
        QTest::addColumn<QString>("without");
        QTest::addColumn<bool>("prerelease");
        QTest::addColumn<bool>("draft");
        QTest::addColumn<QString>("tag");
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("page");
        const QString good = BETA_PAGE;
        QTest::newRow("no package of this platform")
            << packageAssetName(BETA_BUILD) << true << false << "beta" << ""
            << good;
        QTest::newRow("no SHA256SUMS")
            << "SHA256SUMS" << true << false << "beta" << "" << good;
        QTest::newRow("no signature")
            << "SHA256SUMS.minisig" << true << false << "beta" << "" << good;
        QTest::newRow("not a prerelease")
            << "" << false << false << "beta" << "" << good;
        QTest::newRow("a draft") << "" << true << true << "beta" << "" << good;
        QTest::newRow("another tag")
            << "" << true << false << "v9.9.10" << "" << good;
        QTest::newRow("a name that is no version")
            << "" << true << false << "beta" << "roost beta" << good;
        QTest::newRow("the name of a release")
            << "" << true << false << "beta" << "roost v9.9.10" << good;
        QTest::newRow("a page outside the repository")
            << "" << true << false << "beta" << ""
            << "https://example.com/beta";
    }

    void AReleaseThatIsNoValidBetaIsNotOffered() {
        QFETCH(QString, without);
        QFETCH(bool, prerelease);
        QFETCH(bool, draft);
        QFETCH(QString, tag);
        QFETCH(QString, name);
        QFETCH(QString, page);
        Serve(200, Release("v0.0.1"));
        Server_->Serve(
            "/releases/tags/beta",
            ReleaseServer::Route::Serving(BetaRelease({.Prerelease = prerelease,
                                                       .Draft = draft,
                                                       .Tag = tag,
                                                       .Name = name,
                                                       .Page = page,
                                                       .Without = without})));
        Updates updates;
        CheckAs(updates, "0.8.0", BetaOn());
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 1);
        QCOMPARE(updates.available(), QString());
        QVERIFY(updates.url().isEmpty());
    }

    // A beta request that fails is warned of once, as the other is, and the
    // answer the channel had stays; the other channel is not touched.
    void AFailedBetaRequestKeepsTheLastAnswerAndIsWarnedOnce() {
        Serve(200, Release("v0.0.1"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Serving(BetaRelease(
                           {.Version = "0.8.1-beta.20261130.2105"})));
        Updates updates;
        updates.setInterval(std::chrono::milliseconds(20));
        QSignalSpy checked(&updates, &Updates::checked);
        updates.setRunningVersion("0.8.0");
        updates.followState({});
        updates.follow(BetaOn());
        QTRY_VERIFY_WITH_TIMEOUT(checked.size() >= 2, TIMEOUT_MS);
        QCOMPARE(updates.available(), QString("0.8.1-beta.20261130.2105"));

        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(
                "roost: the check for a beta build failed: HTTP 500; the "
                "offer stays as it was and the check runs again on its "
                "timer$"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Failing(500, "oops"));
        const qsizetype before = checked.size();
        QTRY_VERIFY_WITH_TIMEOUT(checked.size() >= before + 4, TIMEOUT_MS);
        QCOMPARE(updates.available(), QString("0.8.1-beta.20261130.2105"));
    }

    // The key is read on every platform and is a bool or it is off, with a
    // problem that the window shows.
    void ABetaThatIsNoBoolIsOffAndAProblem() {
        Serve(200, Release("v0.0.1"));
        Updates updates;
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(QRegularExpression::escape(
                "roost: settings.updates.beta is ignored: it must be true or "
                "false; beta builds are off")));
        CheckAs(updates, "0.8.0", {{"updates", QJsonObject{{"beta", "yes"}}}});
        QVERIFY(!updates.beta());
        QCOMPARE(updates.problems(),
                 QStringList{"settings.updates.beta is ignored: it must be "
                             "true or false; beta builds are off"});
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 0);
    }

    // Turning it on asks now, even in a round that is under way; turning it
    // off drops the beta, and the offer falls back to the release.
    void TurningTheSwitchOnAsksAndOffDropsTheBeta() {
        Serve(200, Release("v0.8.1"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Serving(BetaRelease(
                           {.Version = "0.8.2-beta.20261130.2105"})));
        Updates updates;
        CheckAs(updates, "0.8.0", {});
        QCOMPARE(updates.available(), QString("0.8.1"));
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 0);

        QSignalSpy checked(&updates, &Updates::checked);
        updates.follow(BetaOn());
        QTRY_COMPARE_WITH_TIMEOUT(updates.available(),
                                  QString("0.8.2-beta.20261130.2105"),
                                  TIMEOUT_MS);
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 1);
        QCOMPARE(updates.url(), BETA_PAGE);

        updates.follow(BetaOn(false));
        QCOMPARE(updates.available(), QString("0.8.1"));
        QCOMPARE(updates.url(), RELEASE_PAGE);
        QVERIFY(!updates.beta());
        // Nothing asks for the beta again.
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 1);
    }

    // The switch is turned off while the request of the beta is in flight and
    // the one of the release has answered: the beta request was the last of
    // the round, and its end is the end of the round.
    void TurningTheSwitchOffInTheLastRequestOfTheRoundEndsTheRound() {
        Serve(200, Release("v0.8.1"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Waiting(BetaRelease(
                           {.Version = "0.8.2-beta.20261130.2105"})));
        Updates updates;
        updates.setRunningVersion("0.8.0");
        updates.followState({});
        QSignalSpy checked(&updates, &Updates::checked);
        updates.follow(BetaOn());
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        // The release has answered (a barrier), the beta has not.
        QTRY_COMPARE_WITH_TIMEOUT(updates.available(), QString("0.8.1"),
                                  TIMEOUT_MS);
        QVERIFY(checked.isEmpty());
        updates.follow(BetaOn(false));
        QCOMPARE(checked.size(), 1);
        QCOMPARE(updates.available(), QString("0.8.1"));
    }

    // The package is named by the normalized version, as the download names it
    // from the offer: a name with a zero in front of a part is the same
    // version.
    void TheBetaPackageIsNamedByTheNormalizedVersion() {
        Serve(200, Release("v0.0.1"));
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Serving(BetaRelease(
                           {.Name = "roost v9.9.010-beta.20990101.0000"})));
        Updates updates;
        CheckAs(updates, "0.8.0", BetaOn());
        QCOMPARE(updates.available(), BETA_BUILD);
        QVERIFY(updates.canDownload());
    }

    // ---- the beta channel: the download -------------------------------

    // The files of a beta are under the tag `beta`, and the signed comment
    // names its version: the package is ready, and each file asked once.
    void TheFilesOfABetaAreFetchedFromTheBetaTag() {
        ServeBeta();
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(Available(), BETA_BUILD);
        Updates& updates = *Singleton_->updates();
        QSignalSpy ready(&updates, &Updates::packageReady);
        updates.download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("ready"),
                                  TIMEOUT_MS);
        QCOMPARE(ready.size(), 1);
        const QString package = packageAssetName(BETA_BUILD);
        QCOMPARE(QFileInfo(updates.downloadedPackage()).fileName(), package);
        QCOMPARE(ReadFile(updates.downloadedPackage()),
                 package.endsWith(".dmg") ? Fixture("package-macos-beta.bin")
                                          : Fixture("asset.bin"));
        QCOMPARE(Server_->AskedFor(AssetPath("beta", package)), 1);
        QCOMPARE(Server_->AskedFor(AssetPath("beta", "SHA256SUMS")), 1);
        QCOMPARE(Server_->AskedFor(AssetPath("beta", "SHA256SUMS.minisig")), 1);
        QVERIFY(DownloadError().isEmpty());
    }

    // The sums and the signature of v9.9.9, served under `beta` for the beta
    // that is offered: the signature is good, and it says another version.
    void TheSignedFilesOfAnotherReleaseServedAsABetaFail() {
        ServeBeta(true);
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectFailure("the signed comment is");
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY(DownloadError().contains("roost v9.9.9 SHA256SUMS"));
        QVERIFY(
            DownloadError().contains("roost v" + BETA_BUILD + " SHA256SUMS"));
        QVERIFY(Attempts().isEmpty());
    }

    // `beta` is a rolling tag: the offer was A, a push has made the release B,
    // and the files under `beta` are B's. The download of A fails on the
    // signature; the offer moves to B without a request to the API, and B
    // downloads.
    void AFailedDownloadOfAStaleBetaMovesTheOffer() {
        ServeBeta();
        const QString stale = "9.9.10-beta.20980101.0000";
        Server_->Serve(
            "/releases/tags/beta",
            ReleaseServer::Route::Serving(BetaRelease({.Version = stale})));
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(Available(), stale);
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 1);
        // The push of trunk: the release is B now.
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::Serving(BetaRelease()));
        Updates& updates = *Singleton_->updates();
        ExpectFailure("the signed comment is");
        updates.download();
        QTRY_COMPARE_WITH_TIMEOUT(Available(), BETA_BUILD, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(updates.canDownload(), TIMEOUT_MS);
        QSignalSpy ready(&updates, &Updates::packageReady);
        updates.download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("ready"),
                                  TIMEOUT_MS);
        QCOMPARE(ready.size(), 1);
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 1);
    }

    // The offer is beta A, the files under `beta` are signed for the newer B,
    // and the API is rate-limited: the click fails verification, the offer
    // becomes B with no request to the API, and the next click installs B.
    void AClickOnAStaleBetaMovesTheOfferWithoutTheApi() {
        ServeBeta();
        const QString stale = "9.9.10-beta.20980101.0000";
        Server_->Serve(
            "/releases/tags/beta",
            ReleaseServer::Route::Serving(BetaRelease({.Version = stale})));
        BootToInstallHere();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        QCOMPARE(Available(), stale);
        Server_->Serve("/releases/tags/beta",
                       ReleaseServer::Route::RateLimited());
        Updates& updates = *Singleton_->updates();
        QStringList said;
        connect(&updates, &Updates::changed, this, [&] {
            if (!updates.installError().isEmpty()) {
                said.append(updates.installError());
            }
        });
        ExpectFailure("the signed comment is");
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(Available(), BETA_BUILD, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            said.contains(QString("A newer build was found: roost v%1. Click "
                                  "again to install it")
                              .arg(BETA_BUILD)),
            TIMEOUT_MS);
        QVERIFY(!said.join('\n').contains("the signed comment is"));
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(Quits_, 1, InstallWaitMs());
        QCOMPARE(StripText(), QString("Installing roost v%1…").arg(BETA_BUILD));
        // Neither click asked the API.
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 1);
    }

    // The offer was moved to B by the signed files; the API still answers the
    // old beta A (lagging, or a stale cache): the offer stays B, and the
    // download of B that runs is not cancelled.
    void AnOlderBetaFromTheApiDoesNotTakeTheMovedOfferBack() {
        ServeBeta();
        const QString stale = "9.9.10-beta.20980101.0000";
        Server_->Serve(
            "/releases/tags/beta",
            ReleaseServer::Route::Serving(BetaRelease({.Version = stale})));
        const QString package = packageAssetName(BETA_BUILD);
        Server_->Serve(AssetPath("beta", package),
                       ReleaseServer::Route::Waiting(Fixture(
                           package.endsWith(".dmg") ? "package-macos-beta.bin"
                                                    : "asset.bin")));
        BootToInstallHere();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        QCOMPARE(Available(), stale);
        Updates& updates = *Singleton_->updates();
        ExpectFailure("the signed comment is");
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(Available(), BETA_BUILD, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  TIMEOUT_MS);
        // The summary of the Updates page names the version it moved to.
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        const auto summary = [page] {
            return page->findChild<QQuickItem*>("updatesOfferText")
                ->property("text")
                .toString();
        };
        QTRY_VERIFY_WITH_TIMEOUT(summary().contains(BETA_BUILD), TIMEOUT_MS);
        QVERIFY(!summary().contains(stale));
        // The next click downloads B; its package is held.
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        QCOMPARE(DownloadState(), QString("downloading"));

        // A round that asks the API: it answers A. Its end is the barrier.
        QSignalSpy checked(&updates, &Updates::checked);
        updates.checkNow();
        QTRY_COMPARE_WITH_TIMEOUT(Server_->AskedFor("/releases/tags/beta"), 2,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(checked.size(), 1, TIMEOUT_MS);
        QCOMPARE(Available(), BETA_BUILD);
        QCOMPARE(DownloadState(), QString("downloading"));
        QCOMPARE(Server_->Abandoned(), 0);
        QVERIFY(summary().contains(BETA_BUILD));
        QVERIFY(!summary().contains(stale));
    }

    // A download that fails with no signed comment (the package is a 404) is
    // one new check per offer: the first failed click asks the API, the second
    // on the same offer does not.
    void AFailedDownloadWithNoSignedCommentIsOneCheckPerOffer() {
        ServeBeta();
        const QString package = packageAssetName(BETA_BUILD);
        Server_->Serve(AssetPath("beta", package),
                       ReleaseServer::Route::Failing(404, "{}"));
        BootToInstallHere();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 1);
        Updates& updates = *Singleton_->updates();
        QSignalSpy checked(&updates, &Updates::checked);
        ExpectFailure("");
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(Server_->AskedFor("/releases/tags/beta"), 2,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(checked.size(), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  TIMEOUT_MS);
        QCOMPARE(Available(), BETA_BUILD);

        // The second click on the same offer: its package request reaching
        // the server and the failure that follows are the barrier; the check
        // would be started in the handler of that failure.
        ExpectFailure("");
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(Server_->AskedFor(AssetPath("beta", package)),
                                  2, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY(!updates.checking());
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 2);
    }

    // The files are signed for an older beta than the offer, or as a release
    // of the other channel: the verification error stays and no check follows,
    // on either click.
    void AMismatchThatIsNoNewerBetaIsAnErrorWithoutACheck_data() {
        QTest::addColumn<QString>("offer");
        QTest::addColumn<bool>("replay");
        QTest::newRow("an older beta") << "9.9.10-beta.20990202.0000" << false;
        // v9.9.9 is above the offer by its number, and is the other channel.
        QTest::newRow("a release") << "9.9.8-beta.20980101.0000" << true;
    }
    void AMismatchThatIsNoNewerBetaIsAnErrorWithoutACheck() {
        QFETCH(QString, offer);
        QFETCH(bool, replay);
        ServeBeta(replay);
        Server_->Serve(
            "/releases/tags/beta",
            ReleaseServer::Route::Serving(BetaRelease({.Version = offer})));
        BootToInstallHere();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        QCOMPARE(Available(), offer);
        Updates& updates = *Singleton_->updates();
        for (int click = 0; click < 2; ++click) {
            ExpectFailure("the signed comment is");
            ClickItem(InstallButton());
            QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                      TIMEOUT_MS);
            // A check would be in flight at once, as it is asked in the
            // handler of the failure.
            QVERIFY(!updates.checking());
            QVERIFY(updates.installError().contains("the signed comment is"));
            QCOMPARE(StripText(), updates.installError());
            QCOMPARE(Available(), offer);
        }
        QCOMPARE(Server_->AskedFor("/releases/tags/beta"), 1);
        QCOMPARE(Quits_, 0);
    }

    // The download of a beta ends with the switch: it is not the offer any
    // more.
    void TurningTheSwitchOffCancelsTheDownloadOfABeta() {
        ServeBeta();
        Server_->Serve(AssetPath("beta", packageAssetName(BETA_BUILD)),
                       ReleaseServer::Route::Waiting(
                           Fixture(packageAssetName(BETA_BUILD).endsWith(".dmg")
                                       ? "package-macos-beta.bin"
                                       : "asset.bin")));
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        QCOMPARE(DownloadState(), QString("downloading"));
        PatchSettings(BetaOn(false));
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Abandoned(), 1, TIMEOUT_MS);
        QCOMPARE(DownloadState(), QString());
        QVERIFY(Attempts().isEmpty());
        QCOMPARE(Available(), QString());
        QVERIFY(!Singleton_->updates()->canDownload());
    }

    // The package, SHA256SUMS and its signature are downloaded, checked, and
    // left in a directory of their own; the window is told.
    void AGoodPackageIsReady() {
        ServeRelease();
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        Updates& updates = *Singleton_->updates();
        QCOMPARE(DownloadState(), QString());
        QSignalSpy ready(&updates, &Updates::packageReady);
        updates.download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("ready"),
                                  TIMEOUT_MS);
        QCOMPARE(ready.size(), 1);
        const QString path = ready.first().at(0).toString();
        QCOMPARE(updates.downloadedPackage(), path);
        QCOMPARE(ReadFile(path), PackageFixture(PackageName()));
        QCOMPARE(QFileInfo(path).fileName(), PackageName());
        // Under the cache directory, in a directory made for this attempt.
        QCOMPARE(Attempts().size(), 1);
        QCOMPARE(QFileInfo(path).absolutePath(),
                 Dir_->filePath("cache/updates/" + Attempts().first()));
        QCOMPARE(ReadFile(Dir_->filePath("cache/updates/" + Attempts().first() +
                                         "/SHA256SUMS")),
                 Fixture("SHA256SUMS"));
        QCOMPARE(updates.property("downloadProgress").toDouble(), 1.0);
        QVERIFY(DownloadError().isEmpty());
        // The three files, once each.
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 1);
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", "SHA256SUMS")), 1);
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", "SHA256SUMS.minisig")),
                 1);
        // A ready package is not fetched again: another call keeps it.
        updates.download();
        QCOMPARE(DownloadState(), QString("ready"));
        QCOMPARE(updates.downloadedPackage(), path);
        QVERIFY(QFileInfo::exists(path));
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 1);
        QCOMPARE(ready.size(), 1);
        // With the window the directory goes.
        CloseWindow();
        QVERIFY(Attempts().isEmpty());
    }

    // The storage of GitHub is another address: the download follows the
    // redirect, the check is the same.
    void ARedirectToTheStorageIsFollowed() {
        ServeRelease();
        const QByteArray storage = "/storage/package?token=abc";
        Server_->Serve(storage, ReleaseServer::Route::Serving(
                                    PackageFixture(PackageName())));
        Server_->Serve(AssetPath("v9.9.9", PackageName()),
                       ReleaseServer::Route::Redirecting(storage));
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        QSignalSpy ready(Singleton_->updates(), &Updates::packageReady);
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("ready"),
                                  TIMEOUT_MS);
        QCOMPARE(ReadFile(ready.first().at(0).toString()),
                 PackageFixture(PackageName()));
        QCOMPARE(Server_->AskedFor(storage), 1);
    }

    // A package that is not the one signed in SHA256SUMS: failed, the reason
    // is there, and nothing is kept.
    void ATamperedPackageFails() {
        ServeRelease();
        QByteArray tampered = PackageFixture(PackageName());
        tampered[tampered.size() / 2] =
            static_cast<char>(tampered[tampered.size() / 2] ^ 0x01);
        Server_->Serve(AssetPath("v9.9.9", PackageName()),
                       ReleaseServer::Route::Serving(tampered));
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        QSignalSpy ready(Singleton_->updates(), &Updates::packageReady);
        ExpectFailure("the package does not match its line in SHA256SUMS");
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("failed"),
                                  TIMEOUT_MS);
        QCOMPARE(DownloadError(),
                 QString("the package does not match its line in SHA256SUMS"));
        QVERIFY(Singleton_->updates()->downloadedPackage().isEmpty());
        QVERIFY(ready.isEmpty());
        QVERIFY(Attempts().isEmpty());
        // The package was fetched: the check of the sums did not stop it.
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 1);
        // A new attempt starts clean.
        Server_->Serve(
            AssetPath("v9.9.9", PackageName()),
            ReleaseServer::Route::Serving(PackageFixture(PackageName())));
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("ready"),
                                  TIMEOUT_MS);
        QVERIFY(DownloadError().isEmpty());
    }

    // What is wrong with the signed sums stops the download before the package
    // is fetched.
    void ASumsThatAreNotSignedRightFail_data() {
        QTest::addColumn<QString>("signature");
        QTest::addColumn<QString>("reason");
        QTest::newRow("another key") << "SHA256SUMS.other.minisig"
                                     << "the signature is by another key";
    }

    void ASumsThatAreNotSignedRightFail() {
        QFETCH(QString, signature);
        QFETCH(QString, reason);
        ServeRelease("v9.9.9", signature);
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectFailure(reason);
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY(DownloadError().startsWith(reason));
        QVERIFY(Attempts().isEmpty());
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 0);
    }

    // The same files signed for another release do not pass for this one.
    void TheSignedFilesOfAnotherReleaseFail() {
        ServeRelease("v9.9.9");
        // The release offered is v9.9.10, whose files are those of v9.9.9.
        QStringList names = AssetNames();
        names.append(packageAssetName("9.9.10"));
        for (const QString& name : names) {
            Server_->Serve(AssetPath("v9.9.10", name),
                           ReleaseServer::Route::Serving(FileOf(name)));
        }
        Server_->Answer(200, ReleaseOf("v9.9.10", {}, names));
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectFailure("the signed comment is");
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY(DownloadError().contains("roost v9.9.9 SHA256SUMS"));
        QVERIFY(Attempts().isEmpty());
    }

    // The key built into the app is the one the files are checked with, unless
    // a test names another: the files of the fixtures are signed by a key of
    // the tests, not by the key of the releases.
    void TheBuiltInKeyIsTheOneThatChecks() {
        ServeRelease();
        Key_.reset();
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectFailure("the signature is by another key");
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY(Attempts().isEmpty());
    }

    // An address of a file that is not in the repository's releases: nothing
    // is fetched.
    void AnAssetOutsideTheRepositoryIsNotFetched_data() {
        QTest::addColumn<QString>("package");
        QTest::addColumn<QString>("sums");
        const QString any = "OTHER";
        QTest::newRow("another path")
            << "/other/package" << "/releases/download/v9.9.9/SHA256SUMS";
        QTest::newRow("another release")
            << "/releases/download/v9.9.8/package"
            << "/releases/download/v9.9.9/SHA256SUMS";
        QTest::newRow("a path up") << "/releases/download/v9.9.9/../../x"
                                   << "/releases/download/v9.9.9/SHA256SUMS";
        QTest::newRow("a query") << "/releases/download/v9.9.9/package?x=1"
                                 << "/releases/download/v9.9.9/SHA256SUMS";
        QTest::newRow("an escaped path")
            << "/releases/download/v9.9.9/%2e%2e/x"
            << "/releases/download/v9.9.9/SHA256SUMS";
        QTest::newRow("a sums file elsewhere")
            << "/releases/download/v9.9.9/package" << "/elsewhere/SHA256SUMS";
        QTest::newRow("a file URL") << "file:///etc/passwd"
                                    << "/releases/download/v9.9.9/SHA256SUMS";
    }

    void AnAssetOutsideTheRepositoryIsNotFetched() {
        QFETCH(QString, package);
        QFETCH(QString, sums);
        ServeRelease();
        const auto address = [&](const QString& path) {
            return path.startsWith("file:") ? path : Server_->Origin() + path;
        };
        QJsonArray assets;
        const auto add = [&](const QString& name, const QString& url) {
            assets.append(
                QJsonObject{{"name", name}, {"browser_download_url", url}});
        };
        const QString prefix = Server_->Origin() + "/releases/download/v9.9.9/";
        add(PackageName(), address(package.replace("package", PackageName())));
        add("SHA256SUMS", address(sums));
        add("SHA256SUMS.minisig", prefix + "SHA256SUMS.minisig");
        Server_->Answer(200,
                        QJsonDocument(QJsonObject{{"tag_name", "v9.9.9"},
                                                  {"html_url", RELEASE_PAGE},
                                                  {"assets", assets}})
                            .toJson(QJsonDocument::Compact));
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectFailure("the release has");
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY2(DownloadError().contains("outside the repository"),
                 qPrintable(DownloadError()));
        QVERIFY(Attempts().isEmpty());
        // Nothing but the check was asked.
        QCOMPARE(Server_->Asked(), QList<QByteArray>{"/releases/latest"});
    }

    // A release without a file the download needs fails with the name of it.
    void AReleaseWithoutAFileFails_data() {
        QTest::addColumn<QString>("missing");
        QTest::newRow("the package") << PackageName();
        QTest::newRow("the sums") << "SHA256SUMS";
        QTest::newRow("the signature") << "SHA256SUMS.minisig";
    }

    void AReleaseWithoutAFileFails() {
        QFETCH(QString, missing);
        ServeRelease();
        QStringList names = AssetNames();
        names.removeAll(missing);
        Server_->Answer(200, ReleaseOf("v9.9.9", {}, names));
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectFailure("the release has no file " + missing);
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY(Attempts().isEmpty());
        QCOMPARE(Server_->Asked(), QList<QByteArray>{"/releases/latest"});
    }

    // A server that says no, and one that sends more than the limit.
    void AServerThatSaysNoFails() {
        ServeRelease();
        Server_->Serve(AssetPath("v9.9.9", "SHA256SUMS"),
                       ReleaseServer::Route::Failing(404, "Not Found"));
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectFailure("cannot download SHA256SUMS: HTTP 404");
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY(Attempts().isEmpty());
    }

    void ASumsFileThatIsTooBigFails() {
        ServeRelease();
        Server_->Serve(
            AssetPath("v9.9.9", "SHA256SUMS"),
            ReleaseServer::Route::Serving(QByteArray((1 << 20) + 1, 'x')));
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectFailure("SHA256SUMS is larger than");
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(DownloadState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY(Attempts().isEmpty());
    }

    // The check turned off ends a download in flight, and its directory goes.
    void TurningTheCheckOffCancelsTheDownload() {
        ServeRelease();
        Server_->Serve(
            AssetPath("v9.9.9", PackageName()),
            ReleaseServer::Route::Waiting(PackageFixture(PackageName())));
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        QSignalSpy ready(Singleton_->updates(), &Updates::packageReady);
        Singleton_->updates()->download();
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        QCOMPARE(DownloadState(), QString("downloading"));
        QCOMPARE(Attempts().size(), 1);
        PatchSettings({{"updates", QJsonObject{{"check", false}}}});
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Abandoned(), 1, TIMEOUT_MS);
        QCOMPARE(DownloadState(), QString());
        QVERIFY(Attempts().isEmpty());
        QVERIFY(ready.isEmpty());
        QVERIFY(Singleton_->updates()->downloadedPackage().isEmpty());
        QVERIFY(!Singleton_->updates()->canDownload());
    }

    // A newer release than the one being downloaded ends the download too.
    void ANewerOfferCancelsTheDownload() {
        ServeRelease();
        Server_->Serve(
            AssetPath("v9.9.9", PackageName()),
            ReleaseServer::Route::Waiting(PackageFixture(PackageName())));
        Updates updates;
        updates.setInterval(std::chrono::milliseconds(50));
        updates.followState({});
        updates.follow({});
        QTRY_VERIFY_WITH_TIMEOUT(updates.canDownload(), TIMEOUT_MS);
        updates.download();
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        QCOMPARE(updates.downloadState(), QString("downloading"));
        // The same release, asked again by the timer, does not end it.
        const int asked = Server_->AskedFor("/releases/latest");
        QTRY_VERIFY_WITH_TIMEOUT(Server_->AskedFor("/releases/latest") > asked,
                                 TIMEOUT_MS);
        QCOMPARE(updates.downloadState(), QString("downloading"));
        // A newer one is out.
        Server_->Answer(200, ReleaseOf("v9.9.10"));
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Abandoned(), 1, TIMEOUT_MS);
        QCOMPARE(updates.downloadState(), QString());
        QVERIFY(Attempts().isEmpty());
        QCOMPARE(updates.available(), QString("9.9.10"));
    }

    // Without an offer there is nothing to download.
    void WithoutAnOfferThereIsNothingToDownload() {
        ServeRelease("v0.0.1");
        Server_->Answer(200, ReleaseOf("v0.0.1"));
        BootAndAnswer();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!Singleton_->updates()->canDownload());
        Singleton_->updates()->download();
        QCOMPARE(DownloadState(), QString());
        QCOMPARE(Server_->Asked(), QList<QByteArray>{"/releases/latest"});
    }

    // Where the run is no installed copy (a build tree, Linux), the strip has
    // the link to the release and no install button, and install() is nothing.
    void WithoutAnInstallableRunThereIsOnlyTheLink() {
        ServeRelease();
        BootWithOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        // The test binary is in a build tree, not in an installed copy.
        Updates& updates = *Singleton_->updates();
        QVERIFY(!updates.canInstall());
        QTRY_VERIFY_WITH_TIMEOUT(StripShown(), TIMEOUT_MS);
        QVERIFY(
            Root()->findChild<QQuickItem*>("updateLinkButton")->isVisible());
        QVERIFY(!InstallButton()->isVisible());
        updates.install();
        QCOMPARE(DownloadState(), QString());
        QCOMPARE(InstallState(), QString());
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 0);
    }

    // A download cut after the head says why it was cut, not "HTTP 200".
    void ADownloadCutAfterTheHeadNamesTheNetworkError() {
        ServeRelease();
        Server_->Serve(
            AssetPath("v9.9.9", PackageName()),
            ReleaseServer::Route::Cutting(PackageFixture(PackageName())));
        BootToInstallHere();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        ExpectFailure("cannot download " + PackageName() + ": ");
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  TIMEOUT_MS);
        const QString error = StripText();
        QVERIFY(error.contains("cannot download " + PackageName()));
        QVERIFY2(!error.contains("HTTP 200"), qPrintable(error));
        QVERIFY2(error.contains("closed"), qPrintable(error));
    }

#ifdef Q_OS_LINUX
    // The click on Linux: the AppImage is replaced by the package (the bytes
    // the signed SHA256SUMS lists), it is executable, nothing is left beside
    // it, the new one is started at its path and this window quits once.
    void TheClickReplacesTheAppImageAndRestarts() {
        ServeRelease();
        BootToInstallAppImage();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        QCOMPARE(ReadFile(InstalledAppImage()), QByteArray("old appimage\n"));
        QVERIFY(Relaunched_.isEmpty());

        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(Quits_, 1, TIMEOUT_MS);
        QCOMPARE(ReadFile(InstalledAppImage()), PackageFixture(PackageName()));
        QVERIFY(QFileInfo(InstalledAppImage()).isExecutable());
        QCOMPARE(Relaunched_, QStringList{InstalledAppImage()});
        // No old copy is kept: the signal says there is none.
        QCOMPARE(Trashed_, QStringList{QString()});
        QCOMPARE(QDir(Dir_->filePath("Applications")).entryList(QDir::Files),
                 QStringList{"roost.AppImage"});
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 1);
        QCOMPARE(StripText(), QString("Installing roost v9.9.9…"));
    }

    // A directory that is not writable: the strip says where and what to do
    // by hand, the AppImage is as it was, and the click tries again.
    void AnAppImageInAReadOnlyDirectoryIsNotReplaced() {
        if (::geteuid() == 0) {
            QSKIP("root writes through directory permissions");
        }
        ServeRelease();
        BootToInstallAppImage();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString directory = Dir_->filePath("Applications");
        QVERIFY(QFile::setPermissions(directory,
                                      QFile::ReadOwner | QFile::ExeOwner));
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("roost: the install of the update failed: "
                               "cannot create a file in .*Permission denied"));
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY(StripText().contains(directory));
        QVERIFY(StripText().contains("replace the file by hand"));
        QCOMPARE(ReadFile(InstalledAppImage()), QByteArray("old appimage\n"));
        QVERIFY(Relaunched_.isEmpty());
        QCOMPARE(Quits_, 0);
        QVERIFY(InstallButton()->isEnabled());
        // The package stays: the second try installs it without fetching.
        QVERIFY(QFile::setPermissions(
            directory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(Quits_, 1, TIMEOUT_MS);
        QCOMPARE(ReadFile(InstalledAppImage()), PackageFixture(PackageName()));
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 1);
    }
#endif

#ifdef Q_OS_MACOS
    // The click is download, install, start the new version, quit; nothing
    // happens before it.
    void TheClickInstallsAndRestarts() {
        ServeRelease();
        BootToInstall();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        QCOMPARE(InstallButton()->property("text").toString(),
                 QString("Install and restart"));
        // An offer alone fetches nothing and changes nothing.
        QCOMPARE(DownloadState(), QString());
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 0);
        QCOMPARE(InstalledMarker(), QByteArray("old"));
        QVERIFY(Relaunched_.isEmpty());

        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(Quits_, 1, INSTALL_TIMEOUT_MS);
        // The new bundle is in place, started, and this window quit once.
        QCOMPARE(InstalledMarker(), QByteArray("new"));
        QCOMPARE(Relaunched_, QStringList{Installed()});
        QCOMPARE(Trashed_.size(), 1);
        QVERIFY(Trashed_.first().startsWith(Dir_->filePath("Trash") + "/"));
        QCOMPARE(ReadFile(Trashed_.first() + "/Contents/Resources/marker.txt"),
                 QByteArray("old"));
        QCOMPARE(QDir(Dir_->filePath("Applications"))
                     .entryList(QDir::Dirs | QDir::NoDotAndDotDot),
                 QStringList{"roost.app"});
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 1);
        QCOMPARE(StripText(), QString("Installing roost v9.9.9…"));
        // A package the window downloads itself has no quarantine attribute,
        // so the installer has no xattr step (design.md §17).
        QVERIFY(!Attributes(Dir_->filePath("cache/updates"))
                     .contains("com.apple.quarantine"));
        QVERIFY(InstallButton()->isEnabled());
        // The package is deleted with the window.
        CloseWindow();
        QVERIFY(Attempts().isEmpty());
    }

    // "Install and restart" of a beta: the package is the one under the tag
    // `beta`, and the bundle in it is the offered beta by its RoostVersion.
    void TheClickInstallsABetaAndRestarts() {
        ServeBeta();
        BootToInstall();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(Quits_, 1, INSTALL_TIMEOUT_MS);
        QCOMPARE(InstalledMarker(), QByteArray("new"));
        QCOMPARE(Relaunched_, QStringList{Installed()});
        QCOMPARE(Trashed_.size(), 1);
        QCOMPARE(StripText(), QString("Installing roost v%1…").arg(BETA_BUILD));
        QCOMPARE(
            Server_->AskedFor(AssetPath("beta", packageAssetName(BETA_BUILD))),
            1);
    }

    // While the package comes, the strip says so with the share received, the
    // button and Dismiss are off, and the install follows the download.
    void TheStripShowsTheDownloadAndKeepsTheOfferUntilItEnds() {
        ServeRelease();
        Server_->Serve(
            AssetPath("v9.9.9", PackageName()),
            ReleaseServer::Route::Waiting(PackageFixture(PackageName())));
        BootToInstall();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        QVERIFY(StripText().startsWith("Downloading roost v9.9.9"));
        // On, not off: a disabled button would drop the keyboard. A press is
        // ignored (below).
        QVERIFY(InstallButton()->isEnabled());
        QVERIFY(!Root()
                     ->findChild<QQuickItem*>("updateDismissButton")
                     ->isEnabled());
        // Dismiss is nothing while the install is under way.
        Singleton_->updates()->dismiss();
        QCOMPARE(Available(), QString("9.9.9"));
        // Another click does not start a second one.
        Singleton_->updates()->install();
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 1);
        Server_->Hold(false);
        Server_->ReleaseHeld();
        QTRY_COMPARE_WITH_TIMEOUT(Quits_, 1, INSTALL_TIMEOUT_MS);
        QCOMPARE(InstalledMarker(), QByteArray("new"));
    }

    // The button of the strip and the one of the Updates page keep the
    // keyboard while the install runs: a press on the keyboard starts it, the
    // button stays on (a disabled one drops the keyboard to the window), and
    // a second press is ignored.
    void TheInstallButtonsKeepTheKeyboardWhileTheInstallRuns() {
        ServeRelease();
        Server_->Serve(
            AssetPath("v9.9.9", PackageName()),
            ReleaseServer::Route::Waiting(PackageFixture(PackageName())));
        BootToInstall();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);

        // The strip's button, in the main window: a press of the keyboard
        // starts the install, and the button stays on with the keyboard.
        QQuickItem* const stripButton = InstallButton();
        stripButton->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(stripButton->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(Server_->Held(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Singleton_->updates()->property("installBusy").toBool(),
            TIMEOUT_MS);
        QVERIFY(stripButton->isEnabled());
        QCOMPARE(Window()->activeFocusItem(), stripButton);
        QTest::keyClick(Window(), Qt::Key_Space);
        QCOMPARE(Window()->activeFocusItem(), stripButton);
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 1);

        // The page's button, in the settings window, while it runs: it can
        // take the keyboard and keeps it after a press, which is ignored.
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        QQuickItem* const pageButton =
            page->findChild<QQuickItem*>("updatesInstallButton");
        QVERIFY(pageButton != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(pageButton->isVisible(), TIMEOUT_MS);
        QQuickWindow* const settings = page->window();
        pageButton->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(pageButton->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(pageButton->isEnabled());
        QTest::keyClick(settings, Qt::Key_Space);
        QCOMPARE(settings->activeFocusItem(), pageButton);
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 1);

        Server_->Hold(false);
        Server_->ReleaseHeld();
        QTRY_COMPARE_WITH_TIMEOUT(Quits_, 1, INSTALL_TIMEOUT_MS);
    }

    // An install that fails says why on the strip, changes nothing, and the
    // button tries again: here the directory of the bundle is not writable,
    // then it is.
    void AFailedInstallIsShownAndCanBeTriedAgain() {
        if (::geteuid() == 0) {
            QSKIP("root writes through directory permissions");
        }
        ServeRelease();
        BootToInstall();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString directory = Dir_->filePath("Applications");
        QVERIFY(QFile::setPermissions(directory,
                                      QFile::ReadOwner | QFile::ExeOwner));
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("roost: the install of the update failed: "
                               "cannot update .* is not writable by you"));
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY(StripText().contains(directory + " is not writable"));
        QVERIFY(StripText().contains("drag roost.app into " + directory));
        QCOMPARE(InstalledMarker(), QByteArray("old"));
        QVERIFY(Relaunched_.isEmpty());
        QCOMPARE(Quits_, 0);
        QVERIFY(InstallButton()->isEnabled());
        // The package stays: the second try installs it without fetching.
        QCOMPARE(DownloadState(), QString("ready"));
        QVERIFY(QFile::setPermissions(
            directory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(Quits_, 1, INSTALL_TIMEOUT_MS);
        QCOMPARE(InstalledMarker(), QByteArray("new"));
        QCOMPARE(Server_->AskedFor(AssetPath("v9.9.9", PackageName())), 1);
    }

    // A new version that is installed but cannot be started is said so, with
    // what to do; the window stays.
    void ANewVersionThatCannotBeStartedIsShown() {
        ServeRelease();
        BootToInstall();
        if (QTest::currentTestFailed()) {
            return;
        }
        RelaunchResult_ = std::unexpected(QString("no way"));
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(
                "roost: roost 9.9.9 is installed, but this window "
                "cannot start it: no way"));
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  INSTALL_TIMEOUT_MS);
        QCOMPARE(Relaunched_, QStringList{Installed()});
        QCOMPARE(Quits_, 0);
        QVERIFY(StripText().contains("roost 9.9.9 is installed"));
        QVERIFY(StripText().contains("no way"));
        // The text of a failed install is in the colour of the error.
        const auto* text = Strip()->findChild<QQuickItem*>("updateText");
        QVERIFY(text != nullptr);
        QCOMPARE(text->property("color").value<QColor>(),
                 Singleton_->theme()->error());
        QVERIFY(testing::SaveSnapshot(Window(), "install-failed"));
        // The way out: the new version is in place, a start finds it.
        QVERIFY(
            StripText().contains("Close this window and start roost again."));
        QCOMPARE(InstalledMarker(), QByteArray("new"));
    }

    // A download that fails is the failure of the install: nothing is
    // replaced.
    void AFailedDownloadIsShownOnTheInstallStrip() {
        ServeRelease();
        Server_->Serve(AssetPath("v9.9.9", PackageName()),
                       ReleaseServer::Route::Failing(404, "gone"));
        BootToInstall();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        ExpectFailure("cannot download " + PackageName() + ": HTTP 404");
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY(StripText().contains("cannot download " + PackageName()));
        QCOMPARE(InstalledMarker(), QByteArray("old"));
        QCOMPARE(Quits_, 0);
        QVERIFY(InstallButton()->isEnabled());
    }

    // The error of an install is heard once, though the strip and the open
    // Updates page both show it.
    void AFailedInstallIsAnnouncedOnceWithTheUpdatesPageOpen() {
        ServeRelease();
        Server_->Serve(AssetPath("v9.9.9", PackageName()),
                       ReleaseServer::Route::Failing(404, "gone"));
        BootToInstall();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        const Announcements announced;
        ExpectFailure("cannot download " + PackageName() + ": HTTP 404");

        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  TIMEOUT_MS);

        const QString error = StripText();
        QVERIFY(error.contains("cannot download " + PackageName()));
        QCOMPARE(page->findChild<QQuickItem*>("updatesOfferText")
                     ->property("text")
                     .toString(),
                 error);
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(error), TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(error),
                 QAccessible::AnnouncementPoliteness::Assertive);
        // Both texts changed in the same step of the same signal.
        QCOMPARE(announced.CountOf(error), 1);
    }

    // A page that is made when the install has failed says nothing: the error
    // is not news.
    void AnUpdatesPageMadeAfterAFailedInstallSaysNothing() {
        ServeRelease();
        Server_->Serve(AssetPath("v9.9.9", PackageName()),
                       ReleaseServer::Route::Failing(404, "gone"));
        BootToInstall();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        const Announcements announced;
        ExpectFailure("cannot download " + PackageName() + ": HTTP 404");
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  TIMEOUT_MS);
        const QString error = StripText();
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(error), TIMEOUT_MS);

        QQuickItem* const page = OpenUpdatesPage();
        QVERIFY(page != nullptr);

        // The page has its text from the moment it exists, in the same step.
        QCOMPARE(page->findChild<QQuickItem*>("updatesOfferText")
                     ->property("text")
                     .toString(),
                 error);
        QCOMPARE(announced.CountOf(error), 1);
    }

    // A download that fails at once (the release has no .dmg) says the same
    // thing every time, and UpdateDownload does not say the same thing twice:
    // the second click must still end in a visible state.
    void ASecondClickAfterAnImmediateFailureEndsInTheFailure() {
        ServeRelease();
        QStringList names = AssetNames();
        names.removeAll(PackageName());
        Server_->Answer(200, ReleaseOf("v9.9.9", {}, names));
        BootToInstall();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QRegularExpression warning(
            "roost: the download of the update failed: the release has no "
            "file " +
            QRegularExpression::escape(PackageName()));
        QTest::ignoreMessage(QtWarningMsg, warning);
        QTest::ignoreMessage(QtWarningMsg, warning);
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  TIMEOUT_MS);
        QVERIFY(StripText().contains("the release has no file"));
        // Moved on by hand: the second click starts from nothing.
        QVERIFY(InstallButton()->isEnabled());
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Singleton_->updates()->installBusy(),
                                 TIMEOUT_MS);
        QVERIFY(StripText().contains("the release has no file"));
        QVERIFY(InstallButton()->isEnabled());
        QVERIFY(
            Root()->findChild<QQuickItem*>("updateDismissButton")->isEnabled());
        QCOMPARE(Quits_, 0);
    }

    // A newer release comes while the install runs: the strip still says what
    // is being installed, and when the install ends (here: the new version
    // cannot be started) the package of the old offer is not used for the new
    // one: the next click fetches the package of the new offer.
    void ANewOfferDuringTheInstallDoesNotKeepTheOldPackage() {
        ServeRelease();
        QStringList names = AssetNames();
        names.append(packageAssetName("9.9.10"));
        for (const QString& name : names) {
            Server_->Serve(AssetPath("v9.9.10", name),
                           ReleaseServer::Route::Serving(FileOf(name)));
        }
        BootToInstall();
        if (QTest::currentTestFailed()) {
            return;
        }
        RelaunchResult_ = std::unexpected(QString("no way"));
        const auto gate = HoldTrash();
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        ClickItem(InstallButton());
        QTRY_VERIFY_WITH_TIMEOUT(gate->Reached.load(), INSTALL_TIMEOUT_MS);
        QCOMPARE(InstallState(), QString("installing"));

        // The newer release is found by a check made now.
        Server_->Answer(200, ReleaseOf("v9.9.10", {}, names));
        SetCheck(false);
        SetCheck(true);
        QTRY_COMPARE_WITH_TIMEOUT(Available(), QString("9.9.10"), TIMEOUT_MS);
        QCOMPARE(InstallState(), QString("installing"));
        QCOMPARE(StripText(), QString("Installing roost v9.9.9…"));
        QCOMPARE(DownloadState(), QString("ready"));

        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("roost: roost 9.9.9 is installed, but this "
                               "window cannot start it: no way"));
        gate->Let();
        QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                  TIMEOUT_MS);
        QCOMPARE(Relaunched_.size(), 1);
        QCOMPARE(InstalledMarker(), QByteArray("new"));
        // The package of v9.9.9 is not the one of the offer any more.
        QCOMPARE(DownloadState(), QString());

        // The next click is for v9.9.10: its files are fetched (the signed
        // files of the fixtures are v9.9.9's, so the download ends in the check
        // of the release's name, before the package), the old package is not
        // installed again.
        ExpectFailure("the signed comment is");
        ClickItem(InstallButton());
        QTRY_COMPARE_WITH_TIMEOUT(
            Server_->AskedFor(AssetPath("v9.9.10", "SHA256SUMS")), 1,
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Singleton_->updates()->installBusy(),
                                 TIMEOUT_MS);
        QVERIFY(StripText().contains("roost v9.9.9 SHA256SUMS"));
        QCOMPARE(Relaunched_.size(), 1);
        QCOMPARE(Trashed_.size(), 1);
        QCOMPARE(Quits_, 0);
    }

    // The check is turned off while the install runs: it goes on, and the strip
    // with its text stays until it ends; then the setting is followed (the
    // strip goes), or the window quits.
    void TurningTheCheckOffDuringTheInstallKeepsTheStripUntilItEnds_data() {
        QTest::addColumn<bool>("startFails");
        QTest::newRow("the new version starts") << false;
        QTest::newRow("the new version cannot be started") << true;
    }

    void TurningTheCheckOffDuringTheInstallKeepsTheStripUntilItEnds() {
        QFETCH(bool, startFails);
        ServeRelease();
        BootToInstall();
        if (QTest::currentTestFailed()) {
            return;
        }
        if (startFails) {
            RelaunchResult_ = std::unexpected(QString("no way"));
        }
        const auto gate = HoldTrash();
        QTRY_VERIFY_WITH_TIMEOUT(InstallButton()->isVisible(), TIMEOUT_MS);
        ClickItem(InstallButton());
        QTRY_VERIFY_WITH_TIMEOUT(gate->Reached.load(), INSTALL_TIMEOUT_MS);
        SetCheck(false);
        QTRY_VERIFY_WITH_TIMEOUT(!Singleton_->updates()->enabled(), TIMEOUT_MS);
        // The setting is off, and the install is still shown.
        QVERIFY(StripShown());
        QCOMPARE(InstallState(), QString("installing"));
        QCOMPARE(StripText(), QString("Installing roost v9.9.9…"));
        QVERIFY(!Root()
                     ->findChild<QQuickItem*>("updateDismissButton")
                     ->isEnabled());
        if (startFails) {
            QTest::ignoreMessage(
                QtWarningMsg,
                QRegularExpression("roost: roost 9.9.9 is installed, but this "
                                   "window cannot start it: no way"));
        }
        gate->Let();
        if (startFails) {
            QTRY_COMPARE_WITH_TIMEOUT(InstallState(), QString("failed"),
                                      TIMEOUT_MS);
            // Over: the setting is followed, and the package is dropped.
            QTRY_VERIFY_WITH_TIMEOUT(!StripShown(), TIMEOUT_MS);
            QCOMPARE(DownloadState(), QString());
            QCOMPARE(Quits_, 0);
        } else {
            QTRY_COMPARE_WITH_TIMEOUT(Quits_, 1, TIMEOUT_MS);
            QVERIFY(StripShown());
            QCOMPARE(StripText(), QString("Installing roost v9.9.9…"));
        }
        QCOMPARE(InstalledMarker(), QByteArray("new"));
    }
#endif
};

QTEST_MAIN(UpdatesTest)
#include "updates_test.moc"
