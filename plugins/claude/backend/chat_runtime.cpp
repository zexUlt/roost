#include "claude/backend/chat_runtime.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSysInfo>
#include <QTemporaryDir>

#include <array>
#include <utility>

#include "claude/backend/claude_run.hpp"

namespace roost::claude {

namespace {

constexpr QLatin1StringView CONSENT_KEY{"chatAdapter"};
constexpr QLatin1StringView ALLOWED{"allowed"};
constexpr QLatin1StringView DECLINED{"declined"};
constexpr QLatin1StringView INSTALLED_FILE{"installed.json"};
// tar of a 93 MB member of a 184 MB archive takes seconds; this only ends a
// hang.
constexpr std::chrono::milliseconds TAR_TIMEOUT{300'000};

constexpr QFileDevice::Permissions OWNER_ONLY =
    QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;

// A version is one directory name: no separator, no "..".
bool IsVersion(const QString& text) {
    static const QRegularExpression PATTERN(
        QStringLiteral(R"(\A[0-9A-Za-z][0-9A-Za-z._+-]*\z)"));
    return PATTERN.match(text).hasMatch() &&
           !text.contains(QStringLiteral(".."));
}

// The file name of the member: `cmd` without a leading "./". Anything that is
// a path (a separator, "..") is refused, so that nothing is extracted or
// executed outside the directory of the install.
std::optional<QString> MemberOf(QString cmd) {
    if (cmd.startsWith(QStringLiteral("./"))) {
        cmd.remove(0, 2);
    }
    if (cmd.isEmpty() || cmd.startsWith(u'-') || cmd.contains(u'/') ||
        cmd.contains(u'\\') || cmd == QStringLiteral(".") ||
        cmd == QStringLiteral("..") || cmd.contains(QChar(u'\0'))) {
        return std::nullopt;
    }
    return cmd;
}

// Creates the directory and the missing ones above it, each with 0700.
bool MakePrivateDirectory(const QString& path) {
    if (QFileInfo(path).isDir()) {
        return true;
    }
    const QString parent = QFileInfo(path).path();
    if (parent != path && !MakePrivateDirectory(parent)) {
        return false;
    }
    // Another backend may have made it between the check and here.
    if (!QDir().mkdir(path) && !QFileInfo(path).isDir()) {
        return false;
    }
    return QFile::setPermissions(path, OWNER_ONLY);
}

// A fixed environment for tar: GNU tar finds gzip by PATH, which the backend's
// is not to be trusted for, and "Not found in archive" is matched in English.
QProcessEnvironment TarEnvironment() {
    QProcessEnvironment environment;
    environment.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
    environment.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    return environment;
}

QString LastLine(const QByteArray& text) {
    const QStringList lines = QString::fromUtf8(text).split(u'\n');
    for (auto line = lines.crbegin(); line != lines.crend(); ++line) {
        if (!line->trimmed().isEmpty()) {
            return line->trimmed();
        }
    }
    return {};
}

}  // namespace

std::expected<AcpPin, QString> ReadAcpPin(const QString& path,
                                          const QString& platform,
                                          bool allowHttp) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return std::unexpected(
            QStringLiteral("cannot read %1: %2").arg(path, file.errorString()));
    }
    QJsonParseError parseError;
    const QJsonDocument document =
        QJsonDocument::fromJson(file.readAll(), &parseError);
    if (!document.isObject()) {
        return std::unexpected(QStringLiteral("%1 is not a JSON object: %2")
                                   .arg(path, parseError.errorString()));
    }
    const QJsonObject root = document.object();
    const QString version = root.value(QStringLiteral("version")).toString();
    if (!IsVersion(version)) {
        return std::unexpected(
            QStringLiteral("%1: \"version\" is not a version").arg(path));
    }
    const QJsonValue entry =
        root.value(QStringLiteral("archives")).toObject().value(platform);
    if (!entry.isObject()) {
        return std::unexpected(
            QStringLiteral("no Claude ACP adapter for %1").arg(platform));
    }
    const QJsonObject archive = entry.toObject();
    AcpPin pin;
    pin.Version = version;
    pin.Url = QUrl(archive.value(QStringLiteral("url")).toString());
    pin.Sha256 =
        archive.value(QStringLiteral("sha256")).toString().toLatin1().toLower();
    pin.Bytes = archive.value(QStringLiteral("bytes")).toInteger();
    const std::optional<QString> member =
        MemberOf(archive.value(QStringLiteral("cmd")).toString());
    static const QRegularExpression HEX(QStringLiteral(R"(\A[0-9a-f]{64}\z)"));
    if (!pin.Url.isValid() ||
        (pin.Url.scheme() != QStringLiteral("https") &&
         !(allowHttp && pin.Url.scheme() == QStringLiteral("http"))) ||
        !HEX.match(QString::fromLatin1(pin.Sha256)).hasMatch() ||
        pin.Bytes <= 0 || !member) {
        return std::unexpected(
            QStringLiteral("%1: the record of %2 needs url, sha256, bytes and "
                           "a plain file name in cmd")
                .arg(path, platform));
    }
    pin.Member = *member;
    return pin;
}

bool IsAcpInstalled(const QString& versionDirectory, const AcpPin& pin) {
    QFile file(versionDirectory + u'/' + INSTALLED_FILE);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QJsonObject installed =
        QJsonDocument::fromJson(file.readAll()).object();
    if (installed.value(QStringLiteral("version")).toString() != pin.Version ||
        installed.value(QStringLiteral("sha256"))
                .toString()
                .toLatin1()
                .toLower() != pin.Sha256) {
        return false;
    }
    const QFileInfo member(versionDirectory + u'/' + pin.Member);
    return member.isFile() && !member.isSymLink() && member.isExecutable();
}

ChatRuntime::ChatRuntime(ChatRuntimeOptions options, SaveConsent save,
                         QObject* parent)
    : QObject(parent), Options_(std::move(options)), Save_(std::move(save)) {
    LockTimer_.setSingleShot(true);
    LockTimer_.setInterval(Options_.LockPoll);
    connect(&LockTimer_, &QTimer::timeout, this, &ChatRuntime::TryLock);
}

ChatRuntime::~ChatRuntime() { StopInstall(); }

QString ChatRuntime::PlatformName() {
    QString architecture = QSysInfo::currentCpuArchitecture();
    if (architecture == QStringLiteral("arm64")) {
        architecture = QStringLiteral("aarch64");
    }
    // shortcut: a musl Linux gets the glibc archive, which may not run there;
    // the registry has musl archives, add them when a musl machine asks.
    return QSysInfo::kernelType() + u'-' + architecture;
}

QString ChatRuntime::AdapterRoot() const {
    return Options_.DataDir + QStringLiteral("/claude-acp");
}

QString ChatRuntime::VersionDirectory() const {
    return AdapterRoot() + u'/' + Pin_->Version;
}

void ChatRuntime::ApplyDocument(const QJsonObject& document) {
    // The change may be of an older save of ours than the answer in Consent_.
    if (PendingSaves_ > 0) {
        return;
    }
    const QString value = document.value(CONSENT_KEY).toString();
    const EConsent consent = value == ALLOWED    ? EConsent::Allowed
                             : value == DECLINED ? EConsent::Declined
                                                 : EConsent::Unset;
    if (consent == Consent_) {
        return;
    }
    Consent_ = consent;
    if (Checked_) {
        Ensure();
    }
}

void ChatRuntime::Open(const QString& session) {
    // A session that was open and is closed to zero: the Retry of its panel.
    const auto known = Opens_.find(session);
    const bool again = known != Opens_.end() && known.value() == 0;
    ++Opens_[session];
    if (!Checked_ || (again && State_ == EState::Failed)) {
        Checked_ = true;
        if (again) {
            Reinstalled_ = false;
        }
        Ensure();
    }
}

void ChatRuntime::Check() {
    if (!Checked_) {
        Checked_ = true;
        Ensure();
    }
}

void ChatRuntime::Close(const QString& session) {
    const auto known = Opens_.find(session);
    if (known != Opens_.end() && known.value() > 0) {
        --known.value();
    }
}

void ChatRuntime::ConsentSaved() {
    if (PendingSaves_ > 0) {
        --PendingSaves_;
    }
}

void ChatRuntime::Setup(bool allow) {
    ++PendingSaves_;
    if (allow && State_ == EState::Failed) {
        // The Retry of a page, as the one of a panel in Open.
        Reinstalled_ = false;
    }
    Save_(allow ? ALLOWED : DECLINED);
    Consent_ = allow ? EConsent::Allowed : EConsent::Declined;
    Checked_ = true;
    Ensure();
}

QJsonObject ChatRuntime::Runtime() const {
    static constexpr std::array<QLatin1StringView, 5> NAMES{
        QLatin1StringView("consent"), QLatin1StringView("declined"),
        QLatin1StringView("installing"), QLatin1StringView("failed"),
        QLatin1StringView("ready")};
    QJsonObject runtime{
        {QStringLiteral("state"), QString(NAMES[static_cast<size_t>(State_)])}};
    if (State_ == EState::Failed && !Problem_.isEmpty()) {
        runtime.insert(QStringLiteral("problem"), Problem_);
    }
    if (Pin_) {
        runtime.insert(QStringLiteral("adapterVersion"), Pin_->Version);
        if (State_ != EState::Failed && State_ != EState::Ready) {
            runtime.insert(QStringLiteral("downloadBytes"), Pin_->Bytes);
        }
        if (State_ == EState::Installing) {
            runtime.insert(QStringLiteral("receivedBytes"), Received_);
        }
    }
    return runtime;
}

QString ChatRuntime::AdapterDirectory() const {
    return State_ == EState::Ready && Pin_ ? VersionDirectory() : QString();
}

QString ChatRuntime::AdapterProgram() const {
    return State_ == EState::Ready && Pin_
               ? VersionDirectory() + u'/' + Pin_->Member
               : QString();
}

QString ChatRuntime::AdapterVersion() const {
    return Pin_ ? Pin_->Version : QString();
}

void ChatRuntime::ReportFailure(const QString& problem) {
    if (State_ == EState::Ready) {
        Fail(problem);
    }
}

bool ChatRuntime::Reinstall() {
    if (!Fresh_ || Reinstalled_ || State_ != EState::Ready || !Pin_) {
        return false;
    }
    Reinstalled_ = true;
    QDir(VersionDirectory()).removeRecursively();
    Ensure();
    return true;
}

void ChatRuntime::SetState(EState state, const QString& problem) {
    State_ = state;
    Problem_ = problem;
    const QJsonObject runtime = Runtime();
    if (Emitted_ == runtime) {
        return;
    }
    Emitted_ = runtime;
    emit Changed(runtime);
}

void ChatRuntime::Ensure() {
    // One install for whoever asks. Before the record is read again: the
    // install in flight keeps using the one it started with.
    if (Consent_ == EConsent::Allowed && State_ == EState::Installing) {
        return;
    }
    const QString platform =
        Options_.Platform.isEmpty() ? PlatformName() : Options_.Platform;
    if (auto pin = ReadAcpPin(Options_.PinPath, platform, Options_.AllowHttp)) {
        Pin_ = std::move(*pin);
        PinError_.clear();
    } else {
        Pin_.reset();
        PinError_ = pin.error();
    }
    if (Consent_ != EConsent::Allowed) {
        StopInstall();
        SetState(Consent_ == EConsent::Declined ? EState::Declined
                                                : EState::Consent);
        return;
    }
    if (!Pin_) {
        SetState(EState::Failed, PinError_);
        return;
    }
    if (IsAcpInstalled(VersionDirectory(), *Pin_)) {
        SetState(EState::Ready);
        return;
    }
    BeginInstall();
}

void ChatRuntime::BeginInstall() {
    if (Options_.DataDir.isEmpty()) {
        Fail(QStringLiteral("cannot find the data directory"));
        return;
    }
    if (!MakePrivateDirectory(AdapterRoot())) {
        Fail(QStringLiteral("cannot create %1").arg(AdapterRoot()));
        return;
    }
    Lock_ =
        std::make_unique<QLockFile>(AdapterRoot() + QStringLiteral("/.lock"));
    // Stale by the PID of the owner, not by age: an install takes more than
    // the 30 s that is the default.
    Lock_->setStaleLockTime(0);
    LockSince_.start();
    Received_ = 0;
    Percent_ = 0;
    SetState(EState::Installing);
    TryLock();
}

void ChatRuntime::TryLock() {
    if (!Lock_->tryLock(0)) {
        if (Lock_->error() == QLockFile::LockFailedError) {
            if (LockSince_.hasExpired(Options_.LockWait.count())) {
                Fail(QStringLiteral(
                         "another install has held %1 for over %2 s; if no "
                         "other Roost is installing, delete that file and "
                         "try again")
                         .arg(AdapterRoot() + QStringLiteral("/.lock"))
                         .arg(Options_.LockWait.count() / 1000.0));
                return;
            }
            // Another roostd installs: try again later, never block.
            LockTimer_.start();
            return;
        }
        Fail(QStringLiteral("cannot lock %1: error %2")
                 .arg(AdapterRoot() + QStringLiteral("/.lock"))
                 .arg(static_cast<int>(Lock_->error())));
        return;
    }
    // The one that held the lock may have installed it.
    if (IsAcpInstalled(VersionDirectory(), *Pin_)) {
        StopInstall();
        SetState(EState::Ready);
        return;
    }
    StartDownload();
}

void ChatRuntime::StartDownload() {
    QTemporaryDir directory(AdapterRoot() + QStringLiteral("/.tmp-XXXXXX"));
    if (!directory.isValid()) {
        Fail(QStringLiteral("cannot create a directory in %1: %2")
                 .arg(AdapterRoot(), directory.errorString()));
        return;
    }
    directory.setAutoRemove(false);
    Temporary_ = directory.path();
    Archive_ = std::make_unique<QFile>(Temporary_ + QStringLiteral("/archive"));
    if (!Archive_->open(QIODevice::WriteOnly)) {
        Fail(QStringLiteral("cannot write %1: %2")
                 .arg(Archive_->fileName(), Archive_->errorString()));
        return;
    }
    Hash_.reset();
    Received_ = 0;
    Percent_ = 0;
    Aborted_.clear();

    QNetworkRequest request(Pin_->Url);
    request.setTransferTimeout(Options_.StallTimeout);
    // Only to https: redirected() decides.
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::UserVerifiedRedirectPolicy);
    QNetworkReply* reply = Manager_.get(request);
    Reply_ = reply;
    connect(reply, &QNetworkReply::readyRead, this,
            [this, reply] { OnReadyRead(reply); });
    connect(reply, &QNetworkReply::redirected, this,
            [this, reply](const QUrl& url) {
                if (url.scheme() == QStringLiteral("https")) {
                    emit reply->redirectAllowed();
                    return;
                }
                Aborted_ =
                    QStringLiteral("download redirected to %1, not https")
                        .arg(url.toString(QUrl::RemoveUserInfo));
                reply->abort();
            });
    connect(reply, &QNetworkReply::finished, this,
            [this, reply] { OnFinished(reply); });
}

void ChatRuntime::OnReadyRead(QNetworkReply* reply) {
    if (reply != Reply_) {
        return;
    }
    if (!reply->isOpen()) {
        return;
    }
    const QByteArray chunk = reply->readAll();
    // The body of an error page is not the archive.
    if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() >=
        400) {
        return;
    }
    Received_ += chunk.size();
    if (Received_ > Pin_->Bytes) {
        Fail(QStringLiteral("archive is larger than expected"));
        return;
    }
    Hash_.addData(chunk);
    // One event per whole percent: not more than a hundred a download.
    const qint64 percent = Pin_->Bytes > 0 ? Received_ * 100 / Pin_->Bytes : 0;
    if (percent != Percent_) {
        Percent_ = percent;
        SetState(State_, Problem_);
    }
    if (Archive_->write(chunk) != chunk.size()) {
        Fail(QStringLiteral("cannot write %1: %2")
                 .arg(Archive_->fileName(), Archive_->errorString()));
    }
}

void ChatRuntime::OnFinished(QNetworkReply* reply) {
    if (reply != Reply_) {
        reply->deleteLater();
        return;
    }
    if (!Aborted_.isEmpty()) {
        Fail(Aborted_);
        return;
    }
    const quint64 generation = Generation_;
    OnReadyRead(reply);
    if (generation != Generation_) {
        return;
    }
    if (reply->error() != QNetworkReply::NoError) {
        const int status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status >= 400) {
            Fail(QStringLiteral("download failed: HTTP %1 %2")
                     .arg(status)
                     .arg(reply
                              ->attribute(
                                  QNetworkRequest::HttpReasonPhraseAttribute)
                              .toString()));
        } else if (reply->error() == QNetworkReply::TimeoutError) {
            Fail(QStringLiteral("download stalled for %1 s")
                     .arg(Options_.StallTimeout.count() / 1000.0));
        } else {
            Fail(QStringLiteral("download failed: %1")
                     .arg(reply->errorString()));
        }
        return;
    }
    reply->deleteLater();
    Reply_.clear();
    Archive_->close();
    if (Hash_.result().toHex() != Pin_->Sha256) {
        Fail(QStringLiteral("archive sha256 mismatch"));
        return;
    }
    Extract();
}

void ChatRuntime::Extract() {
    const quint64 generation = Generation_;
    // Only the member: the `claude` beside it, 313 MB, is not written.
    auto* run =
        new ClaudeRun({.Program = Options_.TarProgram,
                       .Args = {QStringLiteral("-xf"), Archive_->fileName(),
                                QStringLiteral("-C"), Temporary_, Pin_->Member},
                       .WorkingDirectory = Temporary_,
                       .Timeout = TAR_TIMEOUT,
                       .Name = QStringLiteral("tar"),
                       .Environment = TarEnvironment()},
                      this);
    Tar_ = run;
    run->Start().then(this, [this, generation](const RunResult& result) {
        if (generation != Generation_) {
            return;
        }
        // The run deletes itself once this returns: not ours to delete.
        Tar_.clear();
        const QString missing =
            QStringLiteral("archive has no %1").arg(Pin_->Member);
        if (!result) {
            Fail(result.error());
            return;
        }
        if (result->ExitCode != 0) {
            const QString line = LastLine(result->StandardError);
            // bsdtar and GNU tar say this for a member that is not there.
            if (result->StandardError.contains("Not found in archive")) {
                Fail(missing);
            } else {
                Fail(QStringLiteral("tar exited with code %1%2")
                         .arg(result->ExitCode)
                         .arg(line.isEmpty() ? QString()
                                             : QStringLiteral(": ") + line));
            }
            return;
        }
        const QFileInfo member(Temporary_ + u'/' + Pin_->Member);
        // A link would point out of the directory.
        if (!member.isFile() || member.isSymLink()) {
            Fail(missing);
            return;
        }
        Install();
    });
}

void ChatRuntime::Install() {
    const QString member = Temporary_ + u'/' + Pin_->Member;
    if (!QFile::setPermissions(member, OWNER_ONLY)) {
        Fail(QStringLiteral("cannot make %1 executable").arg(member));
        return;
    }
    Archive_->remove();
    Archive_.reset();
    QSaveFile installed(Temporary_ + u'/' + INSTALLED_FILE);
    if (!installed.open(QIODevice::WriteOnly) ||
        installed.write(
            QJsonDocument(
                QJsonObject{{QStringLiteral("version"), Pin_->Version},
                            {QStringLiteral("sha256"),
                             QString::fromLatin1(Pin_->Sha256)}})
                .toJson(QJsonDocument::Compact)) < 0 ||
        !installed.commit()) {
        Fail(QStringLiteral("cannot write %1: %2")
                 .arg(installed.fileName(), installed.errorString()));
        return;
    }
    // A directory of this version that is still here is a broken one.
    const QString target = VersionDirectory();
    if (!QDir(target).removeRecursively() ||
        !QDir().rename(Temporary_, target)) {
        Fail(QStringLiteral("cannot move the adapter into %1").arg(target));
        return;
    }
    Temporary_.clear();
    // The lock is ours: nobody writes a .tmp-* now. Other versions stay.
    const QDir root(AdapterRoot());
    for (const QString& name :
         root.entryList({QStringLiteral(".tmp-*")},
                        QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot)) {
        QDir(root.filePath(name)).removeRecursively();
    }
    StopInstall();
    Fresh_ = true;
    SetState(EState::Ready);
}

void ChatRuntime::StopInstall() {
    ++Generation_;
    LockTimer_.stop();
    if (Reply_) {
        Reply_->disconnect(this);
        Reply_->abort();
        Reply_->deleteLater();
    }
    Reply_.clear();
    Aborted_.clear();
    // Deleting a run that goes kills it.
    delete Tar_.data();
    Tar_.clear();
    Archive_.reset();
    if (!Temporary_.isEmpty()) {
        QDir(Temporary_).removeRecursively();
        Temporary_.clear();
    }
    Lock_.reset();
}

// By value: the text often is a member that StopInstall clears.
void ChatRuntime::Fail(QString problem) {
    StopInstall();
    SetState(EState::Failed, problem);
}

}  // namespace roost::claude
