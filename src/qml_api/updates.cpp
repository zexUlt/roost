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

#include <memory>
#include <string>

#include "api/api.hpp"
#include "core/update_verify.hpp"
#include "core/version.hpp"

namespace roost {

namespace {

constexpr auto RELEASES_URL =
    "https://api.github.com/repos/zexUlt/roost/releases/latest";
// The release page is offered only from here: the answer is data from the
// network, and the link is opened by the system.
constexpr auto RELEASE_PAGE_PREFIX =
    "https://github.com/zexUlt/roost/releases/";
// For tests only: the URL of the check (design/17-updates.md).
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

QString packageAssetName(const QString& version) {
    const QString arch = QSysInfo::buildCpuArchitecture();
#if defined(Q_OS_MACOS)
    // tools/package_macos.sh: roost-<version>-macos-$(uname -m).dmg.
    return QStringLiteral("roost-%1-macos-%2.dmg").arg(version, arch);
#elif defined(Q_OS_LINUX)
    // tools/package_linux.sh: the AppImage names carry no version.
    Q_UNUSED(version);
    if (arch == u"x86_64") {
        return QStringLiteral("roost-x86_64.AppImage");
    }
    if (arch == u"arm64") {
        return QStringLiteral("roost-aarch64.AppImage");
    }
    return {};
#else
    Q_UNUSED(version);
    Q_UNUSED(arch);
    return {};
#endif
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

QString Updates::available() const {
    if (!Enabled_ || !StateKnown_ || Latest_.isEmpty() ||
        !isNewer(Latest_, Dismissed_)) {
        return {};
    }
    return Latest_;
}

void Updates::follow(const QJsonObject& settings) {
    bool check = true;
    QStringList problems;
    const QJsonValue section = settings.value(QStringLiteral("updates"));
    if (!section.isUndefined()) {
        const QJsonValue value =
            section.toObject().value(QStringLiteral("check"));
        if (!section.isObject()) {
            problems.append(
                QStringLiteral("settings.updates must be an object with "
                               "check; the check is on"));
        } else if (value.isBool()) {
            check = value.toBool();
        } else if (!value.isUndefined()) {
            problems.append(
                QStringLiteral("settings.updates.check must be true or "
                               "false; the check is on"));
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
    Enabled_ = check;
    if (changedCheck) {
        if (check) {
            Timer_.start(Interval_);
            startCheck();
        } else {
            Timer_.stop();
            cancelCheck();
            cancelDownload();
        }
    }
    if (changedCheck || problemsDiffer) {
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

void Updates::dismiss() {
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
                qWarning("roost: the dismissal of the update was not saved: %s",
                         qUtf8Printable(answer.error().Message));
            }
        });
}

bool Updates::canDownload() const {
    return !available().isEmpty() && !packageAssetName(Latest_).isEmpty();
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
    const QString prefix = assetUrlPrefix(tag);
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

void Updates::onDownloadChanged() {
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
                                 .Trash = Trash_};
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
        qWarning("roost: the install of the update failed: %s",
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

void Updates::startCheck() {
    if (!Enabled_ || Reply_ != nullptr) {
        return;
    }
    // Set and empty: no request at all (the test binaries set it so, and no
    // test reaches GitHub).
    if (qEnvironmentVariableIsSet(TEST_URL_VARIABLE) &&
        qEnvironmentVariableIsEmpty(TEST_URL_VARIABLE)) {
        return;
    }
    const QString override = qEnvironmentVariable(TEST_URL_VARIABLE);
    QNetworkRequest request(QUrl(
        override.isEmpty() ? QString::fromLatin1(RELEASES_URL) : override));
    request.setTransferTimeout(TRANSFER_TIMEOUT_MS);
    request.setRawHeader("Accept", "application/vnd.github+json");
    // The GitHub API refuses a request without one.
    request.setRawHeader("User-Agent",
                         ("roost/" + runningVersion()
                                         .transform(versionText)
                                         .value_or(QStringLiteral("unknown")))
                             .toUtf8());
    QNetworkReply* const reply = Manager_.get(request);
    Reply_ = reply;
    connect(reply, &QNetworkReply::finished, this,
            [this, reply] { onReply(reply); });
}

void Updates::cancelCheck() {
    if (Reply_ == nullptr) {
        return;
    }
    QNetworkReply* const reply = Reply_;
    Reply_ = nullptr;
    // The abort finishes the reply; nothing is to be done with the answer.
    reply->disconnect(this);
    reply->abort();
    reply->deleteLater();
}

void Updates::onReply(QNetworkReply* reply) {
    reply->deleteLater();
    if (reply != Reply_) {
        return;
    }
    Reply_ = nullptr;
    readAnswer(*reply);
    emit checked();
}

void Updates::readAnswer(QNetworkReply& reply) {
    const int status =
        reply.attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply.error() != QNetworkReply::NoError) {
        failed(
            status != 0
                ? QStringLiteral("HTTP %1").arg(status)
                : QStringLiteral("network error: %1").arg(reply.errorString()));
        return;
    }
    if (status != 200) {
        failed(QStringLiteral("HTTP %1").arg(status));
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
    QList<UpdateAsset> assets;
    for (const QJsonValue& entry : release.value("assets").toArray()) {
        const QJsonObject asset = entry.toObject();
        const QJsonValue name = asset.value("name");
        const QJsonValue url = asset.value("browser_download_url");
        if (name.isString() && url.isString()) {
            assets.append({.Name = name.toString(), .Url = url.toString()});
        }
    }
    succeeded(offerable ? versionText(*version) : QString(), page.toString(),
              assets);
}

void Updates::failed(const QString& reason) {
    if (reason != LastFailure_) {
        qWarning("roost: the check for a newer release failed: %s",
                 qUtf8Printable(reason));
        LastFailure_ = reason;
    }
}

void Updates::succeeded(const QString& version, const QString& url,
                        const QList<UpdateAsset>& assets) {
    LastFailure_.clear();
    const auto running = runningVersion();
    const bool newer = !version.isEmpty() && running &&
                       isNewer(version, versionText(*running));
    const QString latest = newer ? version : QString();
    const QString page = newer ? url : QString();
    Assets_ = newer ? assets : QList<UpdateAsset>();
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
