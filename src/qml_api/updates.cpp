#include "qml_api/updates.hpp"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPromise>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSysInfo>
#include <QThreadPool>
#include <QtLogging>

#include <algorithm>
#include <memory>
#include <string>

#include "api/api.hpp"
#include "core/update_verify.hpp"
#include "core/version.hpp"

namespace roost {

namespace {

constexpr auto RELEASES_URL =
    "https://api.github.com/repos/zexUlt/roost/releases/latest";
// The rolling prerelease of betas (tag `beta`): `latest` skips prereleases.
constexpr auto BETA_RELEASE_URL =
    "https://api.github.com/repos/zexUlt/roost/releases/tags/beta";
constexpr auto BETA_TAG = "beta";
// The page of github.com that `releases/latest` redirects to, `.../tag/<tag>`:
// not the REST API, so not subject to its limit of 60 requests an hour per IP.
constexpr auto LATEST_PAGE_URL =
    "https://github.com/zexUlt/roost/releases/latest";
// The release page is offered only from here: the answer is data from the
// network, and the link is opened by the system.
constexpr auto RELEASE_PAGE_PREFIX =
    "https://github.com/zexUlt/roost/releases/";
// For tests only: the URL of the check (design.md §17).
constexpr auto TEST_URL_VARIABLE = "ROOST_TEST_UPDATES_URL";
// For tests only: the public key (the text of a minisign.pub) that checks the
// signature of SHA256SUMS instead of the built-in one. Read only while
// ROOST_TEST_UPDATES_URL is set and not empty.
constexpr auto TEST_KEY_VARIABLE = "ROOST_TEST_UPDATES_PUBLIC_KEY";
// For tests only: where a downloaded package goes instead of the cache
// directory of the user.
constexpr auto CACHE_VARIABLE = "ROOST_CACHE";
// The public key of the releases: the key line of packaging/minisign.pub,
// which CMake reads (src/qml_api/CMakeLists.txt).
constexpr auto RELEASE_KEY = ROOST_UPDATE_PUBLIC_KEY;
constexpr std::chrono::hours CHECK_INTERVAL{24};
constexpr int TRANSFER_TIMEOUT_MS = 30000;
// The answer of the GitHub API is a few kilobytes; a reply that is far
// beyond that is not read.
constexpr qint64 MAX_ANSWER_BYTES = 1 << 20;

// Whether a test has pointed the check at a server of its own.
bool testServer() { return !qEnvironmentVariableIsEmpty(TEST_URL_VARIABLE); }

QString versionText(const ReleaseVersion& version) {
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

// The version of this build: the start of VersionString(), "0.3.1 (...)" or
// "0.3.1-beta.20261130.2105 (...)".
std::optional<ReleaseVersion> runningVersion() {
    const QString text = QString::fromStdString(VersionString());
    return parseReleaseVersion(text.section(u' ', 0, 0));
}

// The address of the beta release: the repository's, or, in a test, the path
// /releases/tags/beta of the server that ROOST_TEST_UPDATES_URL names.
QUrl betaReleaseUrl(const QString& override) {
    if (override.isEmpty()) {
        return QUrl(QString::fromLatin1(BETA_RELEASE_URL));
    }
    QUrl url(override);
    url.setPath(
        QStringLiteral("/releases/tags/%1").arg(QLatin1String(BETA_TAG)));
    url.setQuery(QString());
    return url;
}

// The page of the latest release: github.com's, or, in a test, the path
// /github/releases/latest of the server that ROOST_TEST_UPDATES_URL names.
QUrl latestPageUrl(const QString& override) {
    if (override.isEmpty()) {
        return QUrl(QString::fromLatin1(LATEST_PAGE_URL));
    }
    QUrl url(override);
    url.setPath(QStringLiteral("/github/releases/latest"));
    url.setQuery(QString());
    return url;
}

// The version a trusted comment "roost v<version> SHA256SUMS" names.
std::optional<ReleaseVersion> signedVersionOf(const QString& comment) {
    const QString head = QStringLiteral("roost v");
    const QString tail = QStringLiteral(" SHA256SUMS");
    if (!comment.startsWith(head) || !comment.endsWith(tail) ||
        comment.size() <= head.size() + tail.size()) {
        return std::nullopt;
    }
    return parseReleaseVersion(
        comment.mid(head.size(), comment.size() - head.size() - tail.size()));
}

bool isNewer(const QString& candidate, const QString& than) {
    const auto first = parseReleaseVersion(candidate);
    if (!first) {
        return false;
    }
    const auto second = parseReleaseVersion(than);
    return !second || *first > *second;
}

std::expected<UpdateKey, QString> releaseKey() {
    if (testServer() && !qEnvironmentVariableIsEmpty(TEST_KEY_VARIABLE)) {
        return ParseUpdateKey(qgetenv(TEST_KEY_VARIABLE));
    }
    return ParseUpdateKey(QByteArray(RELEASE_KEY));
}

// Where the packages of this window are downloaded: a directory of its own
// in the cache of the user (~/Library/Caches/roost, ~/.cache/roost).
QString downloadRoot() {
    QString base = qEnvironmentVariable(CACHE_VARIABLE);
    if (base.isEmpty()) {
        base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    }
    return base.isEmpty() ? QString() : base + QStringLiteral("/updates");
}

// The name of an asset is a file name: no part of a path or of a URL.
bool isAssetName(const QString& name) {
    return !name.isEmpty() && name != u"." && name != u".." &&
           !name.contains(QRegularExpression(QStringLiteral(R"([/\\?#%])")));
}

}  // namespace

QString packageAssetName(const QString& version, EPlatform platform,
                         const QString& arch) {
    if (platform == EPlatform::Mac) {
        // tools/package_macos.sh: roost-<version>-macos-$(uname -m).dmg.
        return QStringLiteral("roost-%1-macos-%2.dmg").arg(version, arch);
    }
    // tools/package_linux.sh: the AppImage names carry no version.
    if (arch == u"x86_64") {
        return QStringLiteral("roost-x86_64.AppImage");
    }
    if (arch == u"arm64") {
        return QStringLiteral("roost-aarch64.AppImage");
    }
    return {};
}

QString packageAssetName(const QString& version) {
    return packageAssetName(version, HostPlatform(),
                            QSysInfo::buildCpuArchitecture());
}

bool betaPackageExists(EPlatform platform, const QString& arch) {
    return platform == EPlatform::Mac && arch == u"arm64";
}

bool betaPackageExists() {
    return betaPackageExists(HostPlatform(), QSysInfo::buildCpuArchitecture());
}

QString assetUrlPrefix(const QString& tag) {
    if (testServer()) {
        QUrl base(qEnvironmentVariable(TEST_URL_VARIABLE));
        base.setPath(QStringLiteral("/releases/download/%1/").arg(tag));
        base.setQuery(QString());
        return base.toString();
    }
    return QStringLiteral(
               "https://github.com/zexUlt/roost/releases/download/%1/")
        .arg(tag);
}

std::optional<ReleaseVersion> parseReleaseVersion(const QString& text,
                                                  bool tagged) {
    static const QRegularExpression PLAIN_VERSION(QStringLiteral(
        R"(^(\d{1,9})\.(\d{1,9})\.(\d{1,9})(?:-beta\.(\d{8})\.(\d{4}))?$)"));
    static const QRegularExpression TAGGED_VERSION(
        QStringLiteral(R"(^v(\d{1,9})\.(\d{1,9})\.(\d{1,9})$)"));
    const QRegularExpressionMatch match =
        (tagged ? TAGGED_VERSION : PLAIN_VERSION).match(text);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    ReleaseVersion version{.Major = match.captured(1).toInt(),
                           .Minor = match.captured(2).toInt(),
                           .Patch = match.captured(3).toInt()};
    if (!tagged && !match.captured(4).isEmpty()) {
        version.Beta = true;
        version.BetaDate = match.captured(4).toInt();
        version.BetaTime = match.captured(5).toInt();
    }
    return version;
}

Updates::Updates(QObject* parent)
    : QObject(parent),
      Manager_(this),
      Download_(Manager_, this),
      Timer_(this),
      Interval_(CHECK_INTERVAL),
      InstallTarget_(installTarget()),
      Relaunch_(relaunch),
      Quit_([] { QCoreApplication::quit(); }) {
    // First the install's own state, then the signal that shows it.
    connect(&Download_, &UpdateDownload::changed, this,
            &Updates::onDownloadChanged);
    connect(&Download_, &UpdateDownload::changed, this, &Updates::changed);
    connect(&Download_, &UpdateDownload::ready, this, &Updates::packageReady);
    connect(&Download_, &UpdateDownload::ready, this, [this] {
        if (Phase_ == EInstall::Waiting) {
            startInstall();
        }
    });
    Timer_.setSingleShot(false);
    connect(&Timer_, &QTimer::timeout, this, &Updates::startCheck);
}

Updates::~Updates() {
    // The worker works on files of the directory of the download, which the
    // member Download_ deletes after this body.
    if (Work_.isValid()) {
        Work_.waitForFinished();
    }
}

std::optional<ReleaseVersion> Updates::running() const {
    return RunningVersion_.isEmpty() ? runningVersion()
                                     : parseReleaseVersion(RunningVersion_);
}

// The offer of the strip: the newest release, unless the user dismissed it.
QString Updates::available() const {
    if (newest().isEmpty() || !isNewer(Latest_, Dismissed_)) {
        return {};
    }
    return Latest_;
}

// The newest release newer than this build, whether dismissed or not. What can
// be done with it (the page, download(), install()) follows this, not
// `available`: Dismiss hides the strip, it does not take the update away.
QString Updates::newest() const {
    if (!Enabled_ || !StateKnown_ || Latest_.isEmpty()) {
        return {};
    }
    return Latest_;
}

void Updates::follow(const QJsonObject& settings) {
    bool check = true;
    bool beta = false;
    QStringList problems;
    const QJsonValue section = settings.value(QStringLiteral("updates"));
    if (!section.isUndefined()) {
        const QJsonValue value =
            section.toObject().value(QStringLiteral("check"));
        const QJsonValue betaValue =
            section.toObject().value(QStringLiteral("beta"));
        if (!section.isObject()) {
            problems.append(
                QStringLiteral("settings.updates is ignored: it must be an "
                               "object with check; the check is on"));
        } else if (value.isBool()) {
            check = value.toBool();
        } else if (!value.isUndefined()) {
            problems.append(
                QStringLiteral("settings.updates.check is ignored: it must "
                               "be true or false; the check is on"));
        }
        if (section.isObject()) {
            if (betaValue.isBool()) {
                beta = betaValue.toBool();
            } else if (!betaValue.isUndefined()) {
                problems.append(
                    QStringLiteral("settings.updates.beta is ignored: it "
                                   "must be true or false; beta builds are "
                                   "off"));
            }
        }
    }
    const bool problemsDiffer = problems != Problems_;
    if (problemsDiffer) {
        for (const QString& problem : problems) {
            qWarning("roost: %s", qUtf8Printable(problem));
        }
    }
    Problems_ = problems;
    const bool changedCheck = check != Enabled_;
    const bool changedBeta = beta != BetaEnabled_;
    Enabled_ = check;
    BetaEnabled_ = beta;
    if (changedBeta && !beta) {
        // The beta answer is dropped and the offer chosen again; a download of
        // a beta that is no longer offered is cancelled with it.
        bool endsRound = false;
        if (BetaReply_ != nullptr) {
            QNetworkReply* const reply = BetaReply_;
            BetaReply_ = nullptr;
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
            // The beta request was the last of the round: it ends here.
            endsRound = Reply_ == nullptr;
        }
        Beta_ = {};
        MovedTo_.clear();
        LastBetaFailure_.clear();
        BetaLimitWarned_ = false;
        const bool wasLimited = BetaLimited_;
        BetaLimited_ = false;
        chooseOffer();
        if (endsRound) {
            endRound();
        } else if (Reply_ == nullptr && (CheckFound_ || wasLimited)) {
            // No round runs: what the last one found is said again for the
            // offer that is left, so a beta no longer offered is not named.
            CheckFound_ = !Latest_.isEmpty();
            CheckResult_ = CheckFound_
                               ? QStringLiteral("roost v%1 is out").arg(Latest_)
                               : QStringLiteral("Up to date");
        }
    }
    if (changedCheck) {
        if (check) {
            Timer_.start(Interval_);
            startCheck();
        } else {
            Timer_.stop();
            cancelCheck();
            cancelDownload();
        }
    } else if (changedBeta && beta) {
        startCheck();
    }
    if (changedCheck || changedBeta || problemsDiffer) {
        emit changed();
    }
}

void Updates::followState(const QJsonObject& document) {
    const QString dismissed =
        document.value(QStringLiteral("dismissed")).toString();
    if (StateKnown_ && dismissed == Dismissed_) {
        return;
    }
    StateKnown_ = true;
    Dismissed_ = dismissed;
    emit changed();
}

void Updates::checkNow() {
    // A click in the middle of a round does not start a second one.
    if (!Enabled_ || checking()) {
        return;
    }
    startCheck();
}

void Updates::dismiss() {
    // The strip's offer, not `newest`: dismissing what is already dismissed
    // writes nothing.
    const QString version = available();
    if (version.isEmpty() || installBusy()) {
        return;
    }
    Dismissed_ = version;
    emit changed();
    if (Api_ == nullptr) {
        return;
    }
    Api_->Store()
        .Patch(QStringLiteral("updates"),
               QJsonObject{{QStringLiteral("dismissed"), version}})
        .then(this, [](const rpc::Result& answer) {
            if (!answer) {
                qWarning(
                    "roost: the dismissal of the update was not saved: %s; "
                    "the update is offered again after a restart",
                    qUtf8Printable(answer.error().Message));
            }
        });
}

bool Updates::canDownload() const {
    // `newest`, not `available`: a dismissed update can still be installed.
    return !newest().isEmpty() && !packageAssetName(Latest_).isEmpty();
}

QString Updates::downloadState() const {
    switch (Download_.state()) {
        case UpdateDownload::EState::None:
            return {};
        case UpdateDownload::EState::Downloading:
            return QStringLiteral("downloading");
        case UpdateDownload::EState::Ready:
            return QStringLiteral("ready");
        case UpdateDownload::EState::Failed:
            return QStringLiteral("failed");
    }
    return {};
}

// The three files of a release and where they come from, every URL checked:
// the answer is data from the network, and the files are fetched from what it
// says.
std::optional<UpdateDownload::Request> Updates::downloadRequest() {
    const QString tag = QStringLiteral("v") + Latest_;
    const QString packageName = packageAssetName(Latest_);
    // The files of a beta are under the tag `beta`, not under its version.
    const auto offered = parseReleaseVersion(Latest_);
    const bool beta = offered && offered->Beta;
    const QString prefix =
        assetUrlPrefix(beta ? QString::fromLatin1(BETA_TAG) : tag);
    const auto urlOf = [&](const QString& name) -> std::optional<QUrl> {
        for (const UpdateAsset& asset : Assets_) {
            if (asset.Name != name) {
                continue;
            }
            // The prefix and a file name: no path up, no query, no escape.
            if (!asset.Url.startsWith(prefix) ||
                !isAssetName(asset.Url.mid(prefix.size()))) {
                Download_.fail(QStringLiteral("the release has %1 at an "
                                              "address outside the "
                                              "repository")
                                   .arg(name));
                return std::nullopt;
            }
            return QUrl(asset.Url);
        }
        Download_.fail(QStringLiteral("the release has no file %1").arg(name));
        return std::nullopt;
    };
    const auto key = releaseKey();
    if (!key) {
        Download_.fail(QStringLiteral("the public key of the releases is not "
                                      "valid: %1")
                           .arg(key.error()));
        return std::nullopt;
    }
    const auto package = urlOf(packageName);
    const auto sums = package ? urlOf(QStringLiteral("SHA256SUMS")) : package;
    const auto signature =
        sums ? urlOf(QStringLiteral("SHA256SUMS.minisig")) : sums;
    if (!signature) {
        return std::nullopt;
    }
    return UpdateDownload::Request{.Root = downloadRoot(),
                                   .Tag = tag,
                                   .PackageName = packageName,
                                   .PackageUrl = *package,
                                   .SumsUrl = *sums,
                                   .SignatureUrl = *signature,
                                   .Key = *key};
}

void Updates::download() {
    // A package that is downloading or ready is not fetched again.
    if (!canDownload() ||
        Download_.state() == UpdateDownload::EState::Downloading ||
        Download_.state() == UpdateDownload::EState::Ready) {
        return;
    }
    if (const auto request = downloadRequest()) {
        Download_.start(*request);
    }
}

bool Updates::canInstall() const {
    return canDownload() && !InstallTarget_.isEmpty();
}

QString Updates::installState() const {
    switch (Phase_) {
        case EInstall::Installing:
            return QStringLiteral("installing");
        case EInstall::Failed:
            return QStringLiteral("failed");
        case EInstall::Idle:
        case EInstall::Waiting:
            break;
    }
    return {};
}

void Updates::cancelDownload() {
    // The package of an install that runs is not taken from under it.
    if (Phase_ != EInstall::Installing) {
        Download_.cancel();
    }
}

void Updates::install() {
    if (!canInstall() || installBusy()) {
        return;
    }
    InstallError_.clear();
    Phase_ = EInstall::Waiting;
    InstallVersion_ = Latest_;
    if (Download_.state() == UpdateDownload::EState::Ready) {
        startInstall();
        return;
    }
    // A download that runs is waited for; else one starts, and may fail at
    // once. Such a failure may be the very one of the last click (the same
    // state and text: UpdateDownload does not say it again), so the state is
    // read here, not waited for as a signal.
    if (Download_.state() != UpdateDownload::EState::Downloading) {
        download();
        onDownloadChanged();
    }
    emit changed();
}

// The files of the offer (a beta) are signed as a newer beta: that beta is the
// offer, its assets are at the known addresses (as readLatestPage has them),
// and the next click installs it. Releases have distinct tags: a stale release
// offer cannot meet newer files under its own tag.
void Updates::moveOfferTo(const ReleaseVersion& version) {
    const QString text = versionText(version);
    const QString prefix = assetUrlPrefix(QString::fromLatin1(BETA_TAG));
    QList<UpdateAsset> assets;
    for (const QString& name :
         {packageAssetName(text), QStringLiteral("SHA256SUMS"),
          QStringLiteral("SHA256SUMS.minisig")}) {
        if (!name.isEmpty()) {
            assets.append({.Name = name, .Url = prefix + name});
        }
    }
    const bool waiting = Phase_ == EInstall::Waiting;
    betaSucceeded(text, Url_, assets);
    MovedTo_ = text;
    if (waiting) {
        Phase_ = EInstall::Failed;
        InstallError_ = QStringLiteral(
                            "A newer build was found: roost v%1. Click again "
                            "to install it")
                            .arg(text);
        emit changed();
    }
}

void Updates::onDownloadChanged() {
    // `beta` is a rolling tag: the offer may be of a release that a newer push
    // has replaced, and then its files fail on the signature, the sums or a
    // 404, and would fail the same until the daily check. One failed download
    // of a beta offer is one new check: the offer moves to the new beta, or is
    // withdrawn. Not a retry: nothing is downloaded again by it.
    // Files signed as a newer release of the offer's channel are that case
    // for certain, and the signature is good: the offer moves to that version
    // at once, without the API (it may be rate-limited, or still show the old
    // one, and a check on top would only ask it for what the signature says).
    // Files signed as anything else (older, the other channel) are an error
    // that no check mends; a failure that says no release (a 404, a bad
    // signature) gets one check per offer.
    const auto state = Download_.state();
    const bool failedNow = state == UpdateDownload::EState::Failed &&
                           DownloadState_ != UpdateDownload::EState::Failed;
    DownloadState_ = state;
    if (failedNow) {
        const auto offered = parseReleaseVersion(Latest_);
        const QString comment = Download_.signedComment();
        const auto signedVersion = signedVersionOf(comment);
        if (offered && offered->Beta && signedVersion && signedVersion->Beta &&
            *signedVersion > *offered) {
            moveOfferTo(*signedVersion);
            return;
        }
        if (offered && offered->Beta && comment.isEmpty() &&
            RecheckedOffer_ != Latest_) {
            RecheckedOffer_ = Latest_;
            startCheck();
        }
    }
    if (Phase_ != EInstall::Waiting) {
        return;
    }
    switch (Download_.state()) {
        case UpdateDownload::EState::Failed:
            Phase_ = EInstall::Failed;
            InstallError_ = Download_.error();
            break;
        case UpdateDownload::EState::None:
            // Cancelled: the offer is gone.
            Phase_ = EInstall::Idle;
            break;
        case UpdateDownload::EState::Downloading:
        case UpdateDownload::EState::Ready:
            break;
    }
}

void Updates::startInstall() {
    Phase_ = EInstall::Installing;
    emit changed();
    const InstallRequest request{.Package = Download_.packagePath(),
                                 .Digest = Download_.digest(),
                                 .Version = InstallVersion_,
                                 .Target = InstallTarget_,
                                 .Rename = {},
                                 .Trash = Trash_,
                                 .Swap = {}};
    // The install copies and swaps a bundle of some tens of megabytes: not on
    // the thread of the window.
    auto promise =
        std::make_shared<QPromise<std::expected<InstallDone, QString>>>();
    Work_ = promise->future();
    promise->start();
    QThreadPool::globalInstance()->start([promise, request] {
        promise->addResult(installPackage(request));
        promise->finish();
    });
    Work_.then(this, [this](const std::expected<InstallDone, QString>& result) {
        onInstalled(result);
    });
}

// The end of an install that did not end the window: shown as its failure.
void Updates::endInstall(const QString& error) {
    Phase_ = EInstall::Failed;
    InstallError_ = error;
    // While it ran, the offer may have changed or the check been turned off,
    // and the package was kept from under it (cancelDownload). It is of the
    // old offer: dropped, so that the next click fetches the current one.
    if (InstallVersion_ != Latest_ || !Enabled_) {
        Download_.cancel();
    }
    emit changed();
}

void Updates::onInstalled(const std::expected<InstallDone, QString>& result) {
    if (!result) {
        qWarning(
            "roost: the install of the update failed: %s; it is shown as "
            "failed",
            qUtf8Printable(result.error()));
        endInstall(result.error());
        return;
    }
    if (result->Old.isEmpty()) {
        // The AppImage: replaced in place, no old copy is kept.
        qInfo("roost: installed roost %s in %s; the old one is replaced",
              qUtf8Printable(InstallVersion_), qUtf8Printable(InstallTarget_));
    } else {
        qInfo("roost: installed roost %s in %s; the old one is at %s",
              qUtf8Printable(InstallVersion_), qUtf8Printable(InstallTarget_),
              qUtf8Printable(result->Old));
    }
    emit installed(result->Old);
    // The new version is in place. The window that runs is the old one: it
    // starts the new and quits (the old roostd goes through the version
    // mismatch flow of the new window).
    if (const auto started = Relaunch_(InstallTarget_); !started) {
        const QString reason =
            QStringLiteral(
                "roost %1 is installed, but this window cannot "
                "start it: %2. Close this window and start roost again.")
                .arg(InstallVersion_, started.error());
        qWarning("roost: %s", qUtf8Printable(reason));
        endInstall(reason);
        return;
    }
    Quit_();
}

QNetworkReply* Updates::ask(const QUrl& url, bool redirectIsAnswer) {
    QNetworkRequest request(url);
    request.setTransferTimeout(TRANSFER_TIMEOUT_MS);
    // The redirect of `releases/latest` is the answer, not to be followed; the
    // API's own redirects (a moved repository) are.
    if (redirectIsAnswer) {
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::ManualRedirectPolicy);
    }
    request.setRawHeader("Accept", "application/vnd.github+json");
    // The GitHub API refuses a request without one.
    request.setRawHeader(
        "User-Agent",
        ("roost/" +
         running().transform(versionText).value_or(QStringLiteral("unknown")))
            .toUtf8());
    return Manager_.get(request);
}

void Updates::startCheck() {
    if (!Enabled_) {
        return;
    }
    // Set and empty: no request at all (the test binaries set it so, and no
    // test reaches GitHub).
    if (qEnvironmentVariableIsSet(TEST_URL_VARIABLE) &&
        qEnvironmentVariableIsEmpty(TEST_URL_VARIABLE)) {
        return;
    }
    const QString override = qEnvironmentVariable(TEST_URL_VARIABLE);
    // A round is the request for the latest release and, with the beta channel
    // on, the one for the beta; one that is still in flight is not asked again.
    bool started = false;
    if (Reply_ == nullptr) {
        started = true;
        QNetworkReply* const reply = ask(QUrl(
            override.isEmpty() ? QString::fromLatin1(RELEASES_URL) : override));
        Reply_ = reply;
        connect(reply, &QNetworkReply::finished, this,
                [this, reply] { onReply(reply); });
    }
    if (BetaEnabled_ && BetaReply_ == nullptr) {
        started = true;
        QNetworkReply* const reply = ask(betaReleaseUrl(override));
        BetaReply_ = reply;
        connect(reply, &QNetworkReply::finished, this,
                [this, reply] { onReply(reply); });
    }
    if (started) {
        // The round shows as `checking`; the line of the last result goes while
        // it runs.
        CheckResult_.clear();
        CheckFound_ = false;
        BetaLimited_ = false;
        emit changed();
    }
}

void Updates::cancelCheck() {
    for (QPointer<QNetworkReply>* slot : {&Reply_, &BetaReply_}) {
        if (slot->isNull()) {
            continue;
        }
        QNetworkReply* const reply = *slot;
        *slot = nullptr;
        // The abort finishes the reply; nothing is to be done with the answer.
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    CheckResult_.clear();
    CheckFound_ = false;
}

void Updates::endRound() {
    // A failed request leaves its channel's answer as it was, so the failure is
    // what the round found.
    const QString failure = !LastFailure_.isEmpty()
                                ? LastFailure_
                                : (BetaEnabled_ ? LastBetaFailure_ : QString());
    CheckFound_ = false;
    if (!failure.isEmpty()) {
        CheckResult_ = QStringLiteral("Check failed: %1").arg(failure);
    } else if (!Latest_.isEmpty()) {
        CheckResult_ = QStringLiteral("roost v%1 is out").arg(Latest_);
        CheckFound_ = true;
    } else if (BetaEnabled_ && BetaLimited_ && Beta_.Version.isEmpty()) {
        // Not "Up to date": the beta was not asked, and there is no earlier
        // answer of it.
        CheckResult_ = QStringLiteral(
            "Beta not checked: GitHub API rate limit, try later");
    } else {
        CheckResult_ = QStringLiteral("Up to date");
    }
    emit changed();
    emit checked();
}

void Updates::onReply(QNetworkReply* reply) {
    reply->deleteLater();
    if (reply == Reply_) {
        Reply_ = nullptr;
        readAnswer(*reply);
    } else if (reply == BetaReply_) {
        BetaReply_ = nullptr;
        readBetaAnswer(*reply);
    } else {
        return;
    }
    if (Reply_ == nullptr && BetaReply_ == nullptr) {
        endRound();
    }
}

namespace {

QList<UpdateAsset> assetsOf(const QJsonObject& release) {
    QList<UpdateAsset> assets;
    for (const QJsonValue& entry : release.value("assets").toArray()) {
        const QJsonObject asset = entry.toObject();
        const QJsonValue name = asset.value("name");
        const QJsonValue url = asset.value("browser_download_url");
        if (name.isString() && url.isString()) {
            assets.append({.Name = name.toString(), .Url = url.toString()});
        }
    }
    return assets;
}

bool hasAsset(const QList<UpdateAsset>& assets, const QString& name) {
    return std::ranges::any_of(
        assets, [&](const UpdateAsset& asset) { return asset.Name == name; });
}

// The REST API refused for the limit of the IP, not for a fault: 403 or 429
// with no requests left.
bool rateLimited(const QNetworkReply& reply, int status) {
    return (status == 403 || status == 429) &&
           reply.rawHeader("x-ratelimit-remaining").trimmed() == "0";
}

QString failureOf(QNetworkReply& reply, int status) {
    if (reply.error() != QNetworkReply::NoError) {
        // Only an answer of 400 or more is the server's refusal; after any
        // other status (a cut 200, a redirect that is not followed) the error
        // is the network's.
        const bool refused = status >= 400;
        return refused ? QStringLiteral("HTTP %1").arg(status)
                       : QStringLiteral("network error: %1")
                             .arg(reply.errorString());
    }
    if (status != 200) {
        return QStringLiteral("HTTP %1").arg(status);
    }
    return {};
}

}  // namespace

// The answer of github.com/zexUlt/roost/releases/latest, asked while the API
// is rate-limited: the tag is in the redirect, the assets are at the known
// addresses under it (design.md §17).
void Updates::readLatestPage(QNetworkReply& reply, int status) {
    if (status == 0 || status >= 400) {
        failed(status != 0 ? QStringLiteral("HTTP %1").arg(status)
                           : failureOf(reply, status));
        return;
    }
    // Against the address of github.com's page, not reply.url(): in a test
    // the reply comes from the loopback, and a relative Location must be
    // taken the same way there as in production.
    const QUrl target =
        QUrl(QString::fromLatin1(LATEST_PAGE_URL))
            .resolved(
                reply.attribute(QNetworkRequest::RedirectionTargetAttribute)
                    .toUrl());
    static const QString TAG_PREFIX =
        QLatin1StringView(RELEASE_PAGE_PREFIX) + QStringLiteral("tag/");
    const QString page = target.toString();
    if (status < 300 || status > 399 || !page.startsWith(TAG_PREFIX)) {
        failed(QStringLiteral("no redirect to a release tag"));
        return;
    }
    const QString tag = page.mid(TAG_PREFIX.size());
    const auto version = parseReleaseVersion(tag, true);
    QList<UpdateAsset> assets;
    if (version) {
        const QString prefix = assetUrlPrefix(tag);
        const QString package = packageAssetName(versionText(*version));
        for (const QString& name : {package, QStringLiteral("SHA256SUMS"),
                                    QStringLiteral("SHA256SUMS.minisig")}) {
            if (!name.isEmpty()) {
                assets.append({.Name = name, .Url = prefix + name});
            }
        }
    }
    succeeded(version ? versionText(*version) : QString(), page, assets);
}

void Updates::readAnswer(QNetworkReply& reply) {
    const int status =
        reply.attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QUrl fallback =
        latestPageUrl(qEnvironmentVariable(TEST_URL_VARIABLE));
    if (reply.request().url() == fallback) {
        readLatestPage(reply, status);
        return;
    }
    if (rateLimited(reply, status)) {
        // Not a failure: the limit is of the IP, and the page of the release
        // is not under it. The round goes on with this request.
        QNetworkReply* const next = ask(fallback, true);
        Reply_ = next;
        connect(next, &QNetworkReply::finished, this,
                [this, next] { onReply(next); });
        return;
    }
    if (const QString reason = failureOf(reply, status); !reason.isEmpty()) {
        failed(reason);
        return;
    }
    const QByteArray body = reply.read(MAX_ANSWER_BYTES);
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        failed(QStringLiteral("the answer is not a JSON object"));
        return;
    }
    const QJsonObject release = document.object();
    const QJsonValue tag = release.value(QStringLiteral("tag_name"));
    const QJsonValue page = release.value(QStringLiteral("html_url"));
    if (!tag.isString() || !page.isString()) {
        failed(QStringLiteral("the answer has no tag_name and html_url"));
        return;
    }
    if (!page.toString().startsWith(QLatin1StringView(RELEASE_PAGE_PREFIX))) {
        failed(QStringLiteral(
            "the answer has a release page outside the repository"));
        return;
    }
    // A draft or a prerelease is not offered; neither is a tag that is not a
    // version. Not failures: the answer is fine, there is nothing to offer.
    const auto version = parseReleaseVersion(tag.toString(), true);
    const bool offerable = version && !release.value("draft").toBool() &&
                           !release.value("prerelease").toBool();
    succeeded(offerable ? versionText(*version) : QString(), page.toString(),
              assetsOf(release));
}

// The answer for the tag `beta` (design.md §17): the release is the one
// of CI, a prerelease named "roost v<version>", with the package of this
// platform and the signed sums. Anything else is "no beta", without a warning,
// as is the 404 of a time when there is none; only a request that failed is
// one.
void Updates::readBetaAnswer(QNetworkReply& reply) {
    const int status =
        reply.attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    // The beta release is only in the API (its version is in `name`): while
    // the limit lasts the answer stays as it was, until the next check. Said
    // once per stretch of limited answers.
    if (rateLimited(reply, status)) {
        BetaLimited_ = true;
        if (!BetaLimitWarned_) {
            qWarning(
                "roost: the check for a beta build is rate-limited by the "
                "GitHub API; the offer stays as it was and the check runs "
                "again on its timer");
            BetaLimitWarned_ = true;
        }
        return;
    }
    BetaLimitWarned_ = false;
    if (status == 404) {
        betaSucceeded({}, {}, {});
        return;
    }
    if (const QString reason = failureOf(reply, status); !reason.isEmpty()) {
        betaFailed(reason);
        return;
    }
    const QByteArray body = reply.read(MAX_ANSWER_BYTES);
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        betaFailed(QStringLiteral("the answer is not a JSON object"));
        return;
    }
    const QJsonObject release = document.object();
    const QString page = release.value("html_url").toString();
    static const QString NAME_PREFIX = QStringLiteral("roost v");
    const QString name = release.value("name").toString();
    const QString full =
        name.startsWith(NAME_PREFIX) ? name.mid(NAME_PREFIX.size()) : QString();
    const auto version = parseReleaseVersion(full);
    const QList<UpdateAsset> assets = assetsOf(release);
    // The normalized text, as the download names the package from Latest_.
    const QString package =
        version ? packageAssetName(versionText(*version)) : QString();
    const bool valid =
        release.value("tag_name").toString() == QLatin1String(BETA_TAG) &&
        release.value("prerelease").toBool() &&
        !release.value("draft").toBool() &&
        page.startsWith(QLatin1StringView(RELEASE_PAGE_PREFIX)) && version &&
        version->Beta && !package.isEmpty() && hasAsset(assets, package) &&
        hasAsset(assets, QStringLiteral("SHA256SUMS")) &&
        hasAsset(assets, QStringLiteral("SHA256SUMS.minisig"));
    betaSucceeded(valid ? versionText(*version) : QString(), page, assets);
}

void Updates::failed(const QString& reason) {
    if (reason != LastFailure_) {
        qWarning(
            "roost: the check for a newer release failed: %s; the offer stays "
            "as it was and the check runs again on its timer",
            qUtf8Printable(reason));
        LastFailure_ = reason;
    }
}

void Updates::betaFailed(const QString& reason) {
    if (reason != LastBetaFailure_) {
        qWarning(
            "roost: the check for a beta build failed: %s; the offer stays as "
            "it was and the check runs again on its timer",
            qUtf8Printable(reason));
        LastBetaFailure_ = reason;
    }
}

void Updates::succeeded(const QString& version, const QString& url,
                        const QList<UpdateAsset>& assets) {
    LastFailure_.clear();
    Stable_ = {.Version = version, .Url = url, .Assets = assets};
    chooseOffer();
}

void Updates::betaSucceeded(const QString& version, const QString& url,
                            const QList<UpdateAsset>& assets) {
    LastBetaFailure_.clear();
    // A lagging API may still answer the beta the offer was moved from.
    if (!MovedTo_.isEmpty() && !version.isEmpty() &&
        isNewer(MovedTo_, version)) {
        return;
    }
    MovedTo_.clear();
    Beta_ = {.Version = version, .Url = url, .Assets = assets};
    chooseOffer();
}

void Updates::chooseOffer() {
    const auto current = running();
    const Answer* offer = nullptr;
    // The highest of the answers that is newer than this build; the beta one
    // only while the switch is on.
    const auto consider = [&](const Answer& answer) {
        if (answer.Version.isEmpty() || !current ||
            !isNewer(answer.Version, versionText(*current))) {
            return;
        }
        if (offer == nullptr || isNewer(answer.Version, offer->Version)) {
            offer = &answer;
        }
    };
    consider(Stable_);
    if (BetaEnabled_) {
        consider(Beta_);
    }
    const QString latest = offer != nullptr ? offer->Version : QString();
    const QString page = offer != nullptr ? offer->Url : QString();
    Assets_ = offer != nullptr ? offer->Assets : QList<UpdateAsset>();
    if (latest == Latest_ && page == Url_) {
        return;
    }
    // A download is of the release that was offered.
    cancelDownload();
    Latest_ = latest;
    Url_ = page;
    // A failure of the install is of the offer it was shown with.
    if (Phase_ == EInstall::Failed) {
        Phase_ = EInstall::Idle;
        InstallError_.clear();
    }
    emit changed();
}

}  // namespace roost
