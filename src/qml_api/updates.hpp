#pragma once

#include <QtQml/qqmlregistration.h>
#include <QFuture>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <compare>
#include <expected>
#include <functional>
#include <optional>
#include <tuple>

#include "core/key_chord.hpp"
#include "qml_api/update_download.hpp"
#include "qml_api/update_install.hpp"

namespace roost::api {
class Api;
}  // namespace roost::api

namespace roost {

// A release version, numeric X.Y.Z, or a beta of one, X.Y.Z-beta.<date>.<time>
// (design.md §17). The order is the one of SemVer: a beta is below the
// release of the same X.Y.Z and above everything older, betas of one X.Y.Z by
// date, then time, both as numbers.
struct ReleaseVersion {
    int Major = 0;
    int Minor = 0;
    int Patch = 0;
    bool Beta = false;
    int BetaDate = 0;  // YYYYMMDD
    int BetaTime = 0;  // HHMM

    friend bool operator==(const ReleaseVersion&,
                           const ReleaseVersion&) = default;
    friend std::strong_ordering operator<=>(const ReleaseVersion& left,
                                            const ReleaseVersion& right) {
        if (const auto core = std::tuple(left.Major, left.Minor, left.Patch) <=>
                              std::tuple(right.Major, right.Minor, right.Patch);
            core != 0) {
            return core;
        }
        // A release (not a beta) is the greater of the same X.Y.Z.
        return std::tuple(!left.Beta, left.BetaDate, left.BetaTime) <=>
               std::tuple(!right.Beta, right.BetaDate, right.BetaTime);
    }
};

// "X.Y.Z", "X.Y.Z-beta.YYYYMMDD.HHMM" or, with `tagged`, "vX.Y.Z" (a tag of a
// release is never a beta); anything else (another suffix, a missing part, a
// sign, a number too big for an int) is not a version.
std::optional<ReleaseVersion> parseReleaseVersion(const QString& text,
                                                  bool tagged = false);

// The asset of a release that is the package for a platform and arch: the .dmg
// of macOS, the AppImage of Linux (tools/package_macos.sh and package_linux.sh
// name them); empty for a Linux arch that has no AppImage. `version` is
// "X.Y.Z". The platform and the arch are arguments, so that one test binary
// checks the names of both; the overload without them takes those of this
// build.
QString packageAssetName(const QString& version, EPlatform platform,
                         const QString& arch);
QString packageAssetName(const QString& version);

// Whether CI publishes a beta package for a platform and arch: the rolling
// `beta` release holds the macOS arm64 .dmg only (ci.yml, job `beta`). The
// overload without arguments asks about this build.
bool betaPackageExists(EPlatform platform, const QString& arch);
bool betaPackageExists();

// Where the assets of the release `tag` ("vX.Y.Z", or "beta" for the rolling
// prerelease of betas) are downloaded from, with
// the closing slash: the repository's, or, in a test, the one of the server
// that ROOST_TEST_UPDATES_URL names.
QString assetUrlPrefix(const QString& tag);

// An asset of a release, as the GitHub API lists it.
struct UpdateAsset {
    QString Name;
    QString Url;
};

// Roost.updates: whether a newer release than this one is out (design.md §17).
// The window asks the GitHub API once it has read the settings, then every 24
// hours; it installs nothing.
//
// `newest` is the version ("0.4.0", no "v") of the newest release that is newer
// than this one; empty when there is none, while the state of dismissals is not
// read, and while the check is off. `available` is the same version unless the
// user has dismissed it (or a newer one) with `dismiss()`: the strip of the
// window follows it and is hidden by Dismiss. What the user can do with the
// release (`url`, `canDownload`, `download()`, `canInstall`, `install()`)
// follows `newest`, so that a dismissed offer can still be installed from the
// settings. `url` is the page of that release. All are read-only to QML;
// `dismiss()` hides the offer in `available` until a newer version comes.
//
// The package of the offered release is fetched and checked by download()
// (design.md §17): `downloadState` is "" (nothing), "downloading",
// "ready" or "failed", `downloadProgress` runs 0 to 1, `downloadError` is the
// reason of a failure. The verified package is `downloadedPackage()` (C++ only)
// and `packageReady(path)` says it is there; the installer uses these. The
// directory of the package is deleted with the window, by a cancel (a newer
// offer, the check turned off) and by the next download.
//
// install() is the click of "Install and restart" (design.md §17):
// download if the package is not there yet, install it by the installer of the
// platform (update_install.hpp) on a worker thread, start the new version and
// quit this window. `canInstall` is whether this run can do that (a platform
// installer, and a window that is an installed copy); `installState` is ""
// (nothing, or the download is still running), "installing" or "failed", with
// `installError` the reason of a failure of the download or of the install.
// Only the click starts it.
//
// follow() takes the document `settings` (key updates.check, default true:
// false cancels a request in flight and makes no more; key updates.beta,
// default false: true also asks for the rolling prerelease `beta` and offers
// it when it is newer than this build), followState() the
// document `updates` ({dismissed}); the singleton calls both as it does for
// the theme (RoostSingleton::setApi). Both are C++ only.
class Updates : public QObject {
    Q_OBJECT
    QML_ANONYMOUS

    Q_PROPERTY(QString available READ available NOTIFY changed)
    // The newest release that is newer than this build, dismissed or not.
    Q_PROPERTY(QString newest READ newest NOTIFY changed)
    Q_PROPERTY(QString url READ url NOTIFY changed)
    // Whether a round of the check is in flight (the timer's, the start's or
    // checkNow()'s).
    Q_PROPERTY(bool checking READ checking NOTIFY changed)
    // What the last round that ended found, for the Updates page: "Up to
    // date" or "Check failed: <reason>"; "roost v<version> is out" only while
    // `newest` is empty (the offer row says it otherwise), and empty then;
    // empty before the first round ends and while the check is off.
    Q_PROPERTY(QString checkResult READ checkResult NOTIFY changed)
    // Whether the check is on: settings.updates.check.
    Q_PROPERTY(bool enabled READ enabled NOTIFY changed)
    // Whether beta builds are offered: settings.updates.beta.
    Q_PROPERTY(bool beta READ beta NOTIFY changed)
    // Whether a beta package exists for this build; the window hides the
    // switch where none does.
    Q_PROPERTY(bool betaAvailable READ betaAvailable NOTIFY changed)
    // The settings of this feature that are not valid, one text each; the
    // window shows them in the strip of problems like the font ones.
    Q_PROPERTY(QStringList problems READ problems NOTIFY changed)
    // Whether download() can fetch a package: a newer release is out (`newest`,
    // dismissed or not), and this platform has a package (macOS and Linux do).
    Q_PROPERTY(bool canDownload READ canDownload NOTIFY changed)
    Q_PROPERTY(QString downloadState READ downloadState NOTIFY changed)
    Q_PROPERTY(double downloadProgress READ downloadProgress NOTIFY changed)
    Q_PROPERTY(QString downloadError READ downloadError NOTIFY changed)
    Q_PROPERTY(bool canInstall READ canInstall NOTIFY changed)
    Q_PROPERTY(QString installState READ installState NOTIFY changed)
    Q_PROPERTY(QString installError READ installError NOTIFY changed)
    // Whether an install() is under way: its download or the install itself.
    Q_PROPERTY(bool installBusy READ installBusy NOTIFY changed)
    Q_PROPERTY(QString installVersion READ installVersion NOTIFY changed)

public:
    explicit Updates(QObject* parent = nullptr);
    // An install in progress is waited for: its package is under our directory.
    ~Updates() override;

    // The window's API, for the write of a dismissal. Without one dismiss()
    // hides the offer for this run only. The Api must outlive this object.
    void attach(api::Api& api) { Api_ = &api; }

    // The time between two checks; 24 hours unless a test says otherwise.
    // Takes effect at the next follow() that turns the check on.
    void setInterval(std::chrono::milliseconds interval) {
        Interval_ = interval;
    }

    // For tests: the version this build is, "X.Y.Z" or "X.Y.Z-beta.D.T"
    // (VersionString() otherwise), so that a case does not depend on the
    // version the test binary was built as.
    void setRunningVersion(const QString& version) {
        RunningVersion_ = version;
    }

    // For tests: what install() replaces (installTarget() otherwise), how the
    // new version is started, and how this window quits.
    void setInstallTarget(const QString& target) {
        InstallTarget_ = target;
        emit changed();
    }
    void setRelaunch(
        std::function<std::expected<void, QString>(const QString&)> relaunch) {
        Relaunch_ = std::move(relaunch);
    }
    void setQuit(std::function<void()> quit) { Quit_ = std::move(quit); }
    // For tests: where the old version goes (InstallRequest::Trash).
    void setTrash(std::function<QString(const QString&)> trash) {
        Trash_ = std::move(trash);
    }

    void follow(const QJsonObject& settings);
    void followState(const QJsonObject& document);

    Q_INVOKABLE void dismiss();
    // "Check Updates": starts a round of the check (the latest release and,
    // with the beta channel on, the beta) without waiting for the timer, which
    // it does not move. Nothing happens while the check is off or a round is
    // in flight.
    Q_INVOKABLE void checkNow();
    // Downloads the package of the newest release and checks it. Nothing
    // happens without a newer release or while a download runs.
    Q_INVOKABLE void download();
    // "Install and restart": downloads the package if it is not there, installs
    // it, starts the new version and quits. Nothing happens without a newer
    // release (a dismissed one counts), on a platform or run that cannot
    // install, or while an install is under way.
    Q_INVOKABLE void install();

    QString available() const;
    QString newest() const;
    QString url() const { return newest().isEmpty() ? QString() : Url_; }
    bool checking() const { return !Reply_.isNull() || !BetaReply_.isNull(); }
    // A found release is named here only while `newest` is not there to show
    // it (the Updates page has the offer row for that), so it is not said
    // twice.
    QString checkResult() const {
        return CheckFound_ && !newest().isEmpty() ? QString() : CheckResult_;
    }
    bool enabled() const { return Enabled_; }
    bool beta() const { return BetaEnabled_; }
    bool betaAvailable() const { return BetaAvailable_; }
    // For tests: whether this build has a beta package (betaPackageExists()
    // otherwise).
    void setBetaAvailable(bool available) {
        BetaAvailable_ = available;
        emit changed();
    }
    const QStringList& problems() const { return Problems_; }
    bool canDownload() const;
    QString downloadState() const;
    double downloadProgress() const { return Download_.progress(); }
    QString downloadError() const { return Download_.error(); }
    bool canInstall() const;
    QString installState() const;
    QString installError() const { return InstallError_; }
    bool installBusy() const {
        return Phase_ == EInstall::Waiting || Phase_ == EInstall::Installing;
    }
    // The version a click in work installs ("" when none is): the strip says
    // it, not `available`, which may have moved on or gone while it runs.
    QString installVersion() const {
        return installBusy() ? InstallVersion_ : QString();
    }
    // The verified package once the state is "ready", else empty; C++ only.
    QString downloadedPackage() const { return Download_.packagePath(); }

signals:
    void changed();
    // A request has ended with an answer, good or not (not when it was
    // cancelled). For tests.
    void checked();
    // The package has been downloaded and verified; C++ only.
    void packageReady(const QString& path);
    // The new version is in place; `oldBundle` is where the old one went
    // (the Trash), empty where none is kept (the AppImage). Before the new
    // version is started. C++ only.
    void installed(const QString& oldBundle);

private:
    void startCheck();
    void cancelCheck();
    // The last request of a round has ended: says what the round found
    // (`checkResult`) and `checked`.
    void endRound();
    void onReply(QNetworkReply* reply);
    QNetworkReply* ask(const QUrl& url, bool redirectIsAnswer = false);
    void readAnswer(QNetworkReply& reply);
    void readLatestPage(QNetworkReply& reply, int status);
    void readBetaAnswer(QNetworkReply& reply);
    // Writes a warning for a failure that the last one was not.
    void failed(const QString& reason);
    void betaFailed(const QString& reason);
    void succeeded(const QString& version, const QString& url,
                   const QList<UpdateAsset>& assets);
    void betaSucceeded(const QString& version, const QString& url,
                       const QList<UpdateAsset>& assets);
    // Picks the offer among the answers of the channels (Latest_, Url_ and
    // Assets_) and says `changed` if it moved.
    void chooseOffer();
    // The version of this build: the override of a test, else VersionString().
    std::optional<ReleaseVersion> running() const;
    std::optional<UpdateDownload::Request> downloadRequest();
    // A download is of the release that was offered; but not while it is being
    // installed.
    void cancelDownload();
    void onDownloadChanged();
    void moveOfferTo(const ReleaseVersion& version);
    void startInstall();
    void endInstall(const QString& error);
    void onInstalled(const std::expected<InstallDone, QString>& result);

    enum class EInstall { Idle, Waiting, Installing, Failed };

    QNetworkAccessManager Manager_;
    UpdateDownload Download_;
    // The state last seen by onDownloadChanged: a failure is acted on once.
    UpdateDownload::EState DownloadState_ = UpdateDownload::EState::None;
    // The offer whose failed download has had its one check that is not
    // explained by a newer signed release.
    QString RecheckedOffer_;
    // The beta the offer was moved to by a signed comment: an answer of the
    // API for an older beta does not take the offer back from it. Empty
    // when there is no such move, or the answer was newer, "no beta" or off.
    QString MovedTo_;
    QTimer Timer_;
    QPointer<QNetworkReply> Reply_;
    // The request for the beta release: with Reply_ it is one round, and
    // checked() says the end of the last of them.
    QPointer<QNetworkReply> BetaReply_;
    api::Api* Api_ = nullptr;
    std::chrono::milliseconds Interval_;
    bool Enabled_ = false;
    bool BetaEnabled_ = false;
    bool BetaAvailable_ = betaPackageExists();
    QString RunningVersion_;
    // Whether the document `updates` is read: an offer waits for it, or a
    // dismissed version would flash at the start.
    bool StateKnown_ = false;
    QStringList Problems_;
    // What a channel answered last, newer than this build or not: the latest
    // release and the beta one. "X.Y.Z" (or "X.Y.Z-beta.D.T"), its page and its
    // assets; empty version when the channel has nothing to offer. A failed
    // request leaves the answer as it was.
    struct Answer {
        QString Version;
        QString Url;
        QList<UpdateAsset> Assets;
    };
    Answer Stable_;
    Answer Beta_;
    // The offer chosen among them: the highest version that is newer than this
    // build, its page and its assets.
    QString Latest_;
    QString Url_;
    QList<UpdateAsset> Assets_;
    QString Dismissed_;
    QString LastFailure_;
    QString LastBetaFailure_;
    QString CheckResult_;
    // The beta request of the round met the used-up API limit.
    bool BetaLimited_ = false;
    // The warning for the limit is out; it is said again after an answer.
    bool BetaLimitWarned_ = false;
    // The round found a release: CheckResult_ names it, unless `newest` does.
    bool CheckFound_ = false;
    EInstall Phase_ = EInstall::Idle;
    QString InstallError_;
    QString InstallTarget_;
    // The version being installed: the offer may change while it is.
    QString InstallVersion_;
    QFuture<std::expected<InstallDone, QString>> Work_;
    std::function<std::expected<void, QString>(const QString&)> Relaunch_;
    std::function<void()> Quit_;
    std::function<QString(const QString&)> Trash_;
};

}  // namespace roost
