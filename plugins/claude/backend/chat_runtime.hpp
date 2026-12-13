#pragma once

#include <QByteArray>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QJsonObject>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <expected>
#include <functional>
#include <memory>
#include <optional>

namespace roost::claude {

class ClaudeRun;

struct ChatRuntimeOptions {
    // The data directory of roost (design.md §8): the adapter lives in
    // <DataDir>/claude-acp. Empty: nothing can be installed.
    QString DataDir;
    // The pinned record (claude-acp.json).
    QString PinPath;
    // The platform name of the record; empty: that of this machine.
    QString Platform;
    QString TarProgram = QStringLiteral("/usr/bin/tar");
    // How long a download may get no new byte.
    std::chrono::milliseconds StallTimeout{60'000};
    // How often a lock held by someone else is tried again.
    std::chrono::milliseconds LockPoll{500};
    // How long a lock held by someone else is waited for. A lock whose owner
    // is gone is taken by its PID, but not when the host name changed; this
    // ends the wait for one that never goes.
    std::chrono::milliseconds LockWait{600'000};
    // The record may name an http archive: only for the record of a test.
    bool AllowHttp = false;
};

// The adapter archive of the native chat as the plugin pins it
// (plugins/claude/backend/claude-acp.json): one version, the archive of one
// platform.
struct AcpPin {
    QString Version;
    QUrl Url;
    // Lower-case hex.
    QByteArray Sha256;
    // The member of the archive: `cmd` of the record without a leading "./".
    QString Member;
    qint64 Bytes = 0;
};

// The record for a platform, or why there is none. The url is https, or http
// when `allowHttp`.
std::expected<AcpPin, QString> ReadAcpPin(const QString& path,
                                          const QString& platform,
                                          bool allowHttp = false);

// Whether the directory of a version holds the pinned adapter: installed.json
// with the pinned version and sha256, and the executable member.
bool IsAcpInstalled(const QString& versionDirectory, const AcpPin& pin);

// The readiness of the chat reading (design.md §7, "Чат Claude"): the consent
// of the person, and the install of the adapter archive that follows it.
//
//   state: consent | declined | installing | failed | ready
//
// Nothing runs before Open or Setup: a backend that starts downloads nothing.
// One install runs at a time, whoever asks, under <DataDir>/claude-acp/.lock
// (QLockFile, stale by the PID of its owner, tried again on a timer so that
// the single thread of the backend is never blocked): a pinned archive is
// downloaded into .tmp-<random>/, its sha256 is checked, the one member is
// extracted by tar, installed.json is written, and the directory is renamed to
// <version>. Directories of other versions are never removed; .tmp-* are,
// under the lock.
class ChatRuntime : public QObject {
    Q_OBJECT

public:
    // Stores the answer of the person in the document of the plugin: the key
    // `chatAdapter`, "allowed" or "declined".
    using SaveConsent = std::function<void(const QString& value)>;

    ChatRuntime(ChatRuntimeOptions options, SaveConsent save,
                QObject* parent = nullptr);
    ~ChatRuntime() override;

    ChatRuntime(const ChatRuntime&) = delete;
    ChatRuntime& operator=(const ChatRuntime&) = delete;

    // darwin-aarch64, darwin-x86_64, linux-aarch64, linux-x86_64: the names of
    // the ACP registry.
    static QString PlatformName();

    // The document of the plugin, at the start and at each store.changed: the
    // consent is the key `chatAdapter`.
    void ApplyDocument(const QJsonObject& document);

    // The chat of a session is opened or closed; the count is per session. The
    // first open checks the readiness; one that fails is tried again only by an
    // open of a session that was closed before (the Retry of its panel), so
    // that neither a failure nor a panel of another session repeats it.
    void Open(const QString& session);
    // Null-safe: a close of a session at zero does nothing.
    void Close(const QString& session);

    // The store answered the last `Save`: the document is the truth again.
    void ConsentSaved();

    // The answer of the person. `allow: false` stops an install and removes
    // its .tmp-* directory.
    void Setup(bool allow);

    // The first check of the readiness for a page that has no session to open;
    // once, a failure is not tried again by it.
    void Check();

    // {state, problem?, adapterVersion?, downloadBytes?, receivedBytes?}
    QJsonObject Runtime() const;

    // What the reader of the sessions takes from the readiness (acp_reader).
    // The adapter binary and the directory of its version, empty unless the
    // state is `ready`.
    QString AdapterProgram() const;
    QString AdapterDirectory() const;
    QString AdapterVersion() const;
    // The reader gave up on a ready adapter: `failed` with the reason. Retry
    // (a close, then an open) checks the install again.
    void ReportFailure(const QString& problem);
    // The adapter that was installed by this process exited before it
    // answered: its directory is removed and installed again. True once, until
    // the adapter has answered (AdapterAnswered) or the Retry of a `failed`;
    // false for an adapter that was there before.
    bool Reinstall();
    void AdapterAnswered() {
        Fresh_ = false;
        Reinstalled_ = false;
    }

signals:
    // The runtime changed; this is the payload of the event.
    void Changed(const QJsonObject& runtime);

private:
    enum class EState { Consent, Declined, Installing, Failed, Ready };
    enum class EConsent { Unset, Allowed, Declined };

    void Ensure();
    void SetState(EState state, const QString& problem = {});
    void BeginInstall();
    void TryLock();
    void StartDownload();
    void OnReadyRead(QNetworkReply* reply);
    void OnFinished(QNetworkReply* reply);
    void Extract();
    void Install();
    // Stops what an install runs and removes its directory; the state stays.
    void StopInstall();
    void Fail(QString problem);
    QString AdapterRoot() const;
    QString VersionDirectory() const;

    ChatRuntimeOptions Options_;
    SaveConsent Save_;
    QNetworkAccessManager Manager_;

    EConsent Consent_ = EConsent::Unset;
    bool Checked_ = false;
    // Installed by this process and not yet heard from.
    bool Fresh_ = false;
    // The adapter was installed again after it died before it answered.
    bool Reinstalled_ = false;
    // Opens per session; a session closed to zero stays with 0.
    QHash<QString, int> Opens_;
    // Saves the store has not answered yet: its changes are not trusted.
    int PendingSaves_ = 0;
    QElapsedTimer LockSince_;
    EState State_ = EState::Consent;
    QString Problem_;
    std::optional<AcpPin> Pin_;
    QString PinError_;
    std::optional<QJsonObject> Emitted_;

    // Counts the installs: what an older one does after it was stopped is
    // dropped.
    quint64 Generation_ = 0;
    QTimer LockTimer_;
    std::unique_ptr<QLockFile> Lock_;
    QString Temporary_;
    QPointer<QNetworkReply> Reply_;
    std::unique_ptr<QFile> Archive_;
    QCryptographicHash Hash_{QCryptographicHash::Sha256};
    qint64 Received_ = 0;
    // The whole percent of the last `Changed` while installing.
    qint64 Percent_ = 0;
    // Why the reply was aborted by us, if it was.
    QString Aborted_;
    QPointer<ClaudeRun> Tar_;
};

}  // namespace roost::claude
