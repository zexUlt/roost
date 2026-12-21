// The readiness of the chat reading of the Claude plugin (design.md §7, "Чат
// Claude"): the real claude-adapter binary over stdio, with the test as its
// roostd (the document of the plugin, the bus), its own ROOST_DATA and a pinned
// record of its own. The archives are fake ones made here as the adapter's
// binaries.yml makes them (`tar czf ... claude-agent-acp claude`, members
// without "./") and are served by a QTcpServer of the test; no network, no
// real archive, no `claude`.

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QSet>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <QPair>
#include <QPointer>

#include <functional>
#include <memory>
#include <utility>

#include "claude/backend/chat_runtime.hpp"

using roost::claude::ChatRuntime;

namespace {

constexpr int TIMEOUT_MS = 10000;
const QString MEMBER = QStringLiteral("claude-agent-acp");

// Serves bodies by path, the way the test says, and counts what it was asked.
class TestServer : public QObject {
public:
    enum class EMode {
        Serve,
        NotFound,
        // Headers and the first half of the body, then nothing.
        Stall,
        // Nothing until Release().
        Gate,
        // To an http address.
        Redirect,
        // The body in pieces of 1% of it, the next one after the client
        // reported the bytes of the last (Reported).
        Trickle
    };

    TestServer() {
        connect(&Server_, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket* socket = Server_.nextPendingConnection()) {
                OnConnection(socket);
            }
        });
    }

    bool Listen() { return Server_.listen(QHostAddress::LocalHost, 0); }
    QUrl Url(const QString& path) const {
        return QUrl(QStringLiteral("http://127.0.0.1:%1%2")
                        .arg(Server_.serverPort())
                        .arg(path));
    }
    void Stop() { Server_.close(); }

    int Requests() const { return Requests_; }
    // Connections the client closed before the server was done with them.
    int Dropped() const { return Dropped_; }

    void SetBody(const QString& path, const QByteArray& body) {
        Bodies_.insert(path, body);
    }
    void SetMode(EMode mode) { Mode_ = mode; }

    // The client reported that it has received `bytes`: Trickle goes on.
    void Reported(qint64 bytes) {
        Reported_ = bytes;
        if (Parked_.Socket) {
            const auto parked = std::exchange(Parked_, {});
            Trickle(parked.Socket, parked.Body, parked.At);
        }
    }

    void Release() {
        const auto held = std::exchange(Held_, {});
        for (const auto& [socket, path] : held) {
            if (socket) {
                Serve(socket, path);
            }
        }
    }

private:
    void OnConnection(QTcpSocket* socket) {
        connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
            Buffer_[socket].append(socket->readAll());
            const qsizetype end = Buffer_[socket].indexOf("\r\n\r\n");
            if (end < 0 || socket->property("seen").toBool()) {
                return;
            }
            socket->setProperty("seen", true);
            const QByteArray line =
                Buffer_[socket].left(Buffer_[socket].indexOf("\r\n"));
            const QString path = QString::fromLatin1(line.split(' ').value(1));
            ++Requests_;
            Respond(socket, path);
        });
        connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
            if (!socket->property("done").toBool()) {
                ++Dropped_;
            }
            Buffer_.remove(socket);
            socket->deleteLater();
        });
    }

    void Respond(QTcpSocket* socket, const QString& path) {
        switch (Mode_) {
            case EMode::Serve:
                Serve(socket, path);
                break;
            case EMode::NotFound:
                socket->setProperty("done", true);
                socket->write(
                    "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\n"
                    "Connection: close\r\n\r\nnot found");
                socket->disconnectFromHost();
                break;
            case EMode::Stall: {
                const QByteArray body = Bodies_.value(path);
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: " +
                              QByteArray::number(body.size()) +
                              "\r\nConnection: close\r\n\r\n");
                socket->write(body.left(body.size() / 2));
                break;
            }
            case EMode::Gate:
                Held_.append({socket, path});
                break;
            case EMode::Trickle:
                socket->setProperty("done", true);
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: " +
                              QByteArray::number(Bodies_.value(path).size()) +
                              "\r\nConnection: close\r\n\r\n");
                Reported_ = 0;
                Trickle(socket, Bodies_.value(path), 0);
                break;
            case EMode::Redirect:
                socket->setProperty("done", true);
                socket->write(
                    "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:1/x\r\n"
                    "Content-Length: 0\r\nConnection: close\r\n\r\n");
                socket->disconnectFromHost();
                break;
        }
    }

    void Trickle(QPointer<QTcpSocket> socket, const QByteArray& body,
                 qsizetype at) {
        // A piece is over 1% of the archive, so each one moves the whole
        // percent the client reports by; the next goes when the client has
        // reported the percent of the bytes sent. The pace is the client's,
        // not the clock's.
        const qsizetype piece = body.size() / 100 + 1;
        if (!socket) {
            return;
        }
        if (at >= body.size()) {
            socket->disconnectFromHost();
            return;
        }
        if (Reported_ * 100 / body.size() < at * 100 / body.size()) {
            Parked_ = {socket, body, at};
            return;
        }
        socket->write(body.mid(at, piece));
        socket->flush();
        QTimer::singleShot(0, this, [this, socket, body, at, piece] {
            Trickle(socket, body, at + piece);
        });
    }

    void Serve(QTcpSocket* socket, const QString& path) {
        const QByteArray body = Bodies_.value(path);
        socket->setProperty("done", true);
        socket->write("HTTP/1.1 200 OK\r\nContent-Length: " +
                      QByteArray::number(body.size()) +
                      "\r\nConnection: close\r\n\r\n");
        socket->write(body);
        socket->disconnectFromHost();
    }

    struct ParkedTrickle {
        QPointer<QTcpSocket> Socket;
        QByteArray Body;
        qsizetype At = 0;
    };
    ParkedTrickle Parked_;
    qint64 Reported_ = 0;
    EMode Mode_ = EMode::Serve;
    QHash<QString, QByteArray> Bodies_;
    QHash<QTcpSocket*, QByteArray> Buffer_;
    QList<QPair<QPointer<QTcpSocket>, QString>> Held_;
    int Requests_ = 0;
    int Dropped_ = 0;
    // Last: its sockets are aborted in its destructor and their slots use
    // the members above, which must still be alive.
    QTcpServer Server_;
};

// A claude-adapter process and the test as its roostd: it answers the requests
// of the backend (the bus, the document of the plugin) and collects the
// events the backend publishes.
class Backend : public QObject {
public:
    // The document of the plugin, as roostd keeps it; a restarted backend of a
    // test is given the one of the stopped one.
    QJsonObject Document;
    // The payloads of claude.chat.runtime, in order.
    QList<QJsonObject> Runtimes;
    // Called with each of them as it comes.
    std::function<void(const QJsonObject&)> OnRuntime;
    // The store keeps its patches unanswered until ReleasePatches.
    bool HoldPatches = false;
    // bg-1 has a sessionId, so that an open of it reads, and the reading
    // runs the adapter.
    bool Transcripts = false;

    ~Backend() override { Stop(); }

    bool Start(const QString& data, const QString& pin, const QString& home,
               const QStringList& flags = {}) {
        QProcessEnvironment environment =
            QProcessEnvironment::systemEnvironment();
        environment.insert("ROOST_DATA", data);
        environment.insert("ROOST_CLAUDE_ACP_PIN", pin);
        environment.insert("HOME", home);
        environment.remove("CLAUDE_CONFIG_DIR");
        // A `claude` that lists bg-1 and bg-2, with no transcript: open
        // waits for a listing, and nothing is read, so no adapter is run.
        const QString bin = home + "/bin";
        QDir().mkpath(bin);
        QFile claude(bin + "/claude");
        if (!claude.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            claude.write(
                QByteArray("#!/bin/sh\necho '[{\"kind\":\"background\","
                           "\"id\":\"bg-1\",\"state\":\"idle\"") +
                (Transcripts ? ",\"sessionId\":\"11111111-1111-4111-"
                               "8111-111111111111\""
                             : "") +
                "},{\"kind\":\"background\",\"id\":\"bg-2\","
                "\"state\":\"idle\"}]'\n") < 0 ||
            !claude.setPermissions(QFileDevice::ReadOwner |
                                   QFileDevice::WriteOwner |
                                   QFileDevice::ExeOwner)) {
            return false;
        }
        claude.close();
        environment.insert("PATH", bin);
        Process_.setProcessEnvironment(environment);
        Process_.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        connect(&Process_, &QProcess::readyReadStandardOutput, this,
                [this] { OnOutput(); });
        Process_.start(CLAUDE_ADAPTER_PATH,
                       QStringList{"--acp-lock-poll-ms", "50", "--jobs-dir",
                                   home + "/jobs"} +
                           flags);
        return Process_.waitForStarted(TIMEOUT_MS);
    }

    void Stop() {
        if (Process_.state() == QProcess::NotRunning) {
            return;
        }
        Process_.closeWriteChannel();
        if (!Process_.waitForFinished(TIMEOUT_MS)) {
            Process_.kill();
            Process_.waitForFinished(TIMEOUT_MS);
        }
    }

    // commands.run {command, args}: the response, or {timeout: true}.
    QJsonObject Run(const QString& command, const QJsonValue& args) {
        const qint64 id = NextId_++;
        Write({{"jsonrpc", "2.0"},
               {"id", id},
               {"method", "commands.run"},
               {"params", QJsonObject{{"command", command}, {"args", args}}}});
        const bool answered = QTest::qWaitFor(
            [&] { return Responses_.contains(id); }, TIMEOUT_MS);
        return answered ? Responses_.take(id) : QJsonObject{{"timeout", true}};
    }

    QJsonObject Open(const QString& session = "bg-1") {
        return Run("claude.chat.open", QJsonObject{{"session", session}});
    }
    QJsonObject Close(const QString& session = "bg-1") {
        return Run("claude.chat.close", QJsonObject{{"session", session}});
    }
    QJsonObject Setup(bool allow) {
        return Run("claude.chat.setup", QJsonObject{{"allow", allow}});
    }

    // Each held patch is announced and answered, in order.
    void ReleasePatches() {
        for (const auto& [id, document] : std::exchange(HeldPatches_, {})) {
            Changed(document);
            Answer(id, QJsonValue());
        }
    }

    // A notification of the bus to the backend, as roostd sends one.
    void Event(const QString& name, const QJsonObject& payload) {
        Write({{"jsonrpc", "2.0"},
               {"method", "bus.event"},
               {"params", QJsonObject{{"subscription", "s1"},
                                      {"name", name},
                                      {"payload", payload}}}});
    }

    QString State() const {
        return Runtimes.isEmpty() ? QString()
                                  : Runtimes.last().value("state").toString();
    }
    bool WaitForState(const QString& state) {
        // Not QTest::qWaitFor: it sleeps 10 ms between two turns of the loop,
        // and the server of the progress test goes a piece per event of the
        // backend (100 round trips).
        QTimer wake;
        wake.setInterval(100);
        wake.start();
        QElapsedTimer elapsed;
        elapsed.start();
        while (State() != state) {
            if (elapsed.hasExpired(TIMEOUT_MS)) {
                return false;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents |
                                            QEventLoop::WaitForMoreEvents);
            // As qWaitFor does: deleteLater'd objects go away each turn.
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        return true;
    }
    QString Describe() const {
        return Runtimes.isEmpty()
                   ? QStringLiteral("no runtime event")
                   : QString::fromUtf8(QJsonDocument(Runtimes.last())
                                           .toJson(QJsonDocument::Compact));
    }

private:
    void Changed(const QJsonObject& document) {
        Event("store.changed",
              QJsonObject{{"plugin", "claude"}, {"document", document}});
    }

    void Write(const QJsonObject& message) {
        Process_.write(QJsonDocument(message).toJson(QJsonDocument::Compact) +
                       '\n');
    }

    void Answer(const QJsonValue& id, const QJsonValue& result) {
        Write({{"jsonrpc", "2.0"}, {"id", id}, {"result", result}});
    }

    void OnOutput() {
        Buffer_.append(Process_.readAllStandardOutput());
        for (qsizetype end = Buffer_.indexOf('\n'); end >= 0;
             end = Buffer_.indexOf('\n')) {
            const QJsonObject message =
                QJsonDocument::fromJson(Buffer_.first(end)).object();
            Buffer_.remove(0, end + 1);
            OnMessage(message);
        }
    }

    void OnMessage(const QJsonObject& message) {
        const QString method = message.value("method").toString();
        const QJsonValue id = message.value("id");
        if (method.isEmpty()) {
            Responses_.insert(id.toInteger(), message);
        } else if (method == "bus.subscribe") {
            Answer(id, QJsonObject{{"subscription", "s1"}});
        } else if (method == "store.get") {
            Answer(id, QJsonObject{{"document", Document}});
        } else if (method == "store.patch") {
            const QJsonObject patch =
                message.value("params").toObject().value("patch").toObject();
            for (auto it = patch.begin(); it != patch.end(); ++it) {
                if (it.value().isNull()) {
                    Document.remove(it.key());
                } else {
                    Document.insert(it.key(), it.value());
                }
            }
            if (HoldPatches) {
                HeldPatches_.append({id, Document});
            } else {
                // As roostd: the change of the document, then the answer.
                Changed(Document);
                Answer(id, QJsonValue());
            }
        } else if (method == "bus.publish") {
            const QJsonObject params = message.value("params").toObject();
            if (params.value("name").toString() == "claude.chat.runtime") {
                Runtimes.append(params.value("payload").toObject());
                if (OnRuntime) {
                    OnRuntime(Runtimes.last());
                }
            }
        }
    }

    QProcess Process_;
    QByteArray Buffer_;
    QHash<qint64, QJsonObject> Responses_;
    QList<QPair<QJsonValue, QJsonObject>> HeldPatches_;
    qint64 NextId_ = 1;
};

QByteArray Sha256Of(const QByteArray& data) {
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
}

}  // namespace

class ClaudeChatRuntimeTest : public QObject {
    Q_OBJECT

private:
    QString Path(const QString& relative) const {
        return Dir_->filePath(relative);
    }
    QString Data() const { return Path("data"); }
    QString Root() const { return Path("data/claude-acp"); }

    // A fake archive as the binaries.yml of the adapter makes them, in a
    // directory of its own: the members are the names given, none with "./".
    void MakeArchive(QByteArray& archiveBytes, const QString& name,
                     const QStringList& members, const QString& tag,
                     bool zip = false, bool noise = false) {
        const QString stage = Path("stage-" + name);
        QDir(stage).removeRecursively();
        QVERIFY2(QDir().mkpath(stage), "stage");
        const auto put = [&](const QString& file, const QByteArray& content) {
            QFile out(stage + "/" + file);
            QVERIFY(out.open(QIODevice::WriteOnly));
            QCOMPARE(out.write(content), content.size());
        };
        put(MEMBER, "#!/bin/sh\necho adapter " + tag.toUtf8() + "\n");
        // The `claude` beside it, which is never to reach the disk.
        QByteArray claudeBytes(noise ? 1'200'000 : 200'000, 'c');
        if (noise) {
            // Does not compress: the archive has the size of a download.
            QRandomGenerator random(1);
            for (char& byte : claudeBytes) {
                byte = static_cast<char>(random.bounded(256));
            }
        }
        put("claude", claudeBytes);
        const QString archive = Path(name + (zip ? ".zip" : ".tar.gz"));
        QFile::remove(archive);
        QProcess pack;
        if (zip) {
            pack.setWorkingDirectory(stage);
            pack.start("zip", QStringList{"-q", archive} + members);
        } else {
            pack.start("/usr/bin/tar",
                       QStringList{"-czf", archive, "-C", stage} + members);
        }
        QVERIFY2(pack.waitForFinished(TIMEOUT_MS) && pack.exitCode() == 0,
                 pack.readAllStandardError().constData());
        QFile file(archive);
        QVERIFY(file.open(QIODevice::ReadOnly));
        archiveBytes = file.readAll();
    }

    // The record of one version for this machine, `cmd` as the registry has it.
    void WritePin(const QString& file, const QString& version,
                  const QString& url, const QByteArray& sha256, qint64 bytes,
                  const QString& cmd = "./claude-agent-acp",
                  const QString& platform = ChatRuntime::PlatformName()) {
        QFile out(file);
        QVERIFY(out.open(QIODevice::WriteOnly | QIODevice::Truncate));
        out.write(
            QJsonDocument(
                QJsonObject{
                    {"version", version},
                    {"archives",
                     QJsonObject{
                         {platform,
                          QJsonObject{{"url", url},
                                      {"sha256", QString::fromLatin1(sha256)},
                                      {"cmd", cmd},
                                      {"bytes", bytes}}}}}})
                .toJson());
    }

    // The pinned archive of the test, served at /archive.
    void Pin(const QByteArray& archive, const QString& version = "1.0.0",
             qint64 bytes = -1, const QByteArray& sha = {}) {
        Server_->SetBody("/archive", archive);
        WritePin(Path("pin.json"), version, Server_->Url("/archive").toString(),
                 sha.isEmpty() ? Sha256Of(archive) : sha,
                 bytes < 0 ? archive.size() : bytes);
    }

    bool StartBackend(Backend& backend, const QString& pin = {},
                      const QStringList& flags = {}) {
        // A long stall limit: the tests that wait for a stall say so.
        return backend.Start(Data(), pin.isEmpty() ? Path("pin.json") : pin,
                             Path("home"),
                             QStringList{"--acp-stall-ms", "60000"} + flags);
    }

    QStringList Entries(const QString& directory) const {
        return QDir(directory).entryList(
            QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
    }

    static bool OwnerOnly(const QString& path) {
        constexpr QFileDevice::Permissions others =
            QFileDevice::ReadGroup | QFileDevice::WriteGroup |
            QFileDevice::ExeGroup | QFileDevice::ReadOther |
            QFileDevice::WriteOther | QFileDevice::ExeOther;
        const QFileDevice::Permissions permissions =
            QFileInfo(path).permissions();
        return (permissions & QFileDevice::ReadOwner) &&
               !(permissions & others);
    }

    bool HasTemporary() const {
        return !QDir(Root())
                    .entryList({".tmp-*"}, QDir::Dirs | QDir::Hidden)
                    .isEmpty();
    }

    // One full install by a backend that agrees at once; the result of Open.
    void InstallOnce() {
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
    }

    std::unique_ptr<QTemporaryDir> Dir_;
    std::unique_ptr<TestServer> Server_;
    QByteArray Archive_;

private slots:
    void init() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
        QVERIFY(QDir().mkpath(Path("home/empty")));
        Server_ = std::make_unique<TestServer>();
        QVERIFY(Server_->Listen());
        MakeArchive(Archive_, "one", {MEMBER, "claude"}, "one");
        Pin(Archive_);
    }

    void cleanup() {
        Server_.reset();
        Dir_.reset();
    }

    // --- The record ---

    void ThePinnedRecordIsReadForThisPlatform() {
        const QString file = QStringLiteral(PINNED_RECORD);
        const auto pin =
            roost::claude::ReadAcpPin(file, ChatRuntime::PlatformName());
        // A platform the record has: this machine's, or the test is moot.
        if (!pin) {
            QVERIFY2(pin.error().startsWith("no Claude ACP adapter for "),
                     qPrintable(pin.error()));
            return;
        }
        QCOMPARE(pin->Member, MEMBER);
        QCOMPARE(pin->Sha256.size(), 64);
        QVERIFY(pin->Bytes > 100'000'000);
        QVERIFY(pin->Url.scheme() == "https");
    }

    void EveryPlatformOfTheRecordIsComplete() {
        for (const QString platform : {"darwin-aarch64", "darwin-x86_64",
                                       "linux-aarch64", "linux-x86_64"}) {
            const auto pin = roost::claude::ReadAcpPin(
                QStringLiteral(PINNED_RECORD), platform);
            QVERIFY2(pin, qPrintable(pin ? QString() : pin.error()));
            QCOMPARE(pin->Version, QStringLiteral("0.117.1"));
        }
    }

    void ACmdThatIsAPathIsRefused() {
        for (const QString cmd :
             {"../claude-agent-acp", "a/b", "-x", ".", ""}) {
            WritePin(Path("bad.json"), "1.0.0", "http://127.0.0.1:1/a",
                     Sha256Of("x"), 10, cmd);
            QVERIFY2(!roost::claude::ReadAcpPin(Path("bad.json"),
                                                ChatRuntime::PlatformName()),
                     qPrintable(cmd));
        }
    }

    // --- Consent ---

    void WithoutConsentNothingIsDownloaded() {
        Backend backend;
        QVERIFY(StartBackend(backend));
        const QJsonObject opened = backend.Open();
        const QJsonObject runtime =
            opened.value("result").toObject().value("runtime").toObject();
        QCOMPARE(runtime.value("state").toString(), QString("consent"));
        QCOMPARE(runtime.value("adapterVersion").toString(), QString("1.0.0"));
        QCOMPARE(runtime.value("downloadBytes").toInteger(),
                 qint64(Archive_.size()));
        // The close is a barrier: the open had its say, and asked nobody.
        backend.Close();
        QVERIFY2(backend.WaitForState("consent"),
                 qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 0);
        QVERIFY(!QDir(Root()).exists());
    }

    void ADeclineIsDeclinedAndSurvivesARestart() {
        Backend first;
        QVERIFY(StartBackend(first));
        first.Open();
        QVERIFY(first.Setup(false).contains("result"));
        QVERIFY2(first.WaitForState("declined"), qPrintable(first.Describe()));
        QCOMPARE(first.Document.value("chatAdapter").toString(),
                 QString("declined"));
        // The decline carries what the panel shows beside the button.
        QCOMPARE(first.Runtimes.last().value("adapterVersion").toString(),
                 QString("1.0.0"));
        first.Stop();

        Backend second;
        second.Document = first.Document;
        QVERIFY(StartBackend(second));
        const QJsonObject opened = second.Open();
        QCOMPARE(opened.value("result")
                     .toObject()
                     .value("runtime")
                     .toObject()
                     .value("state")
                     .toString(),
                 QString("declined"));
        QCOMPARE(Server_->Requests(), 0);
    }

    void ConsentAfterADeclineInstalls() {
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(false);
        QVERIFY2(backend.WaitForState("declined"),
                 qPrintable(backend.Describe()));
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QCOMPARE(backend.Document.value("chatAdapter").toString(),
                 QString("allowed"));
        QCOMPARE(Server_->Requests(), 1);
    }

    void ASetupWithoutABooleanIsInvalidParams() {
        Backend backend;
        QVERIFY(StartBackend(backend));
        for (const QJsonValue& args :
             {QJsonValue(), QJsonValue("yes"),
              QJsonValue(QJsonObject{{"allow", "yes"}})}) {
            const QJsonObject response = backend.Run("claude.chat.setup", args);
            QCOMPARE(response.value("error").toObject().value("code").toInt(),
                     -32602);
        }
        QCOMPARE(Server_->Requests(), 0);
    }

    void ADeclineWrittenByAnotherProcessStopsTheInstall() {
        Backend backend;
        QVERIFY(StartBackend(backend));
        Server_->SetMode(TestServer::EMode::Gate);
        backend.Open();
        backend.Setup(true);
        QVERIFY(QTest::qWaitFor([&] { return Server_->Requests() == 1; },
                                TIMEOUT_MS));
        backend.Event("store.changed",
                      QJsonObject{{"plugin", "claude"},
                                  {"document",
                                   QJsonObject{{"chatAdapter", "declined"}}}});
        QVERIFY2(backend.WaitForState("declined"),
                 qPrintable(backend.Describe()));
        QVERIFY(QTest::qWaitFor([&] { return Server_->Dropped() == 1; },
                                TIMEOUT_MS));
        QVERIFY(!HasTemporary());
    }

    // --- The install ---

    void AnInstallLeavesTheAdapterAndNotTheClaudeBesideIt() {
        InstallOnce();
        const QString version = Root() + "/1.0.0";
        QVERIFY(QFileInfo(version + "/claude-agent-acp").isExecutable());
        QVERIFY(!QFileInfo::exists(version + "/claude"));
        QVERIFY(!QFileInfo::exists(version + "/archive"));
        const QJsonObject installed =
            QJsonDocument::fromJson([&] {
                QFile file(version + "/installed.json");
                return file.open(QIODevice::ReadOnly) ? file.readAll()
                                                      : QByteArray();
            }())
                .object();
        QCOMPARE(installed.value("version").toString(), QString("1.0.0"));
        QCOMPARE(installed.value("sha256").toString().toLatin1(),
                 Sha256Of(Archive_));
        QCOMPARE(Entries(version),
                 (QStringList{"claude-agent-acp", "installed.json"}));
        // Only the version directory is left: no temporary one, no lock.
        QCOMPARE(Entries(Root()), QStringList{"1.0.0"});
        // 0700, as everything the backend creates.
        QVERIFY(OwnerOnly(Root()));
        QVERIFY(OwnerOnly(Data()));
    }

    void AZipIsExtractedAsWell() {
#ifndef Q_OS_MACOS
        QSKIP("GNU tar does not read zip; the registry has only tar.gz here");
#endif
        if (QStandardPaths::findExecutable("zip").isEmpty()) {
            QSKIP("no zip to make the archive with");
        }
        QByteArray zipped;
        MakeArchive(zipped, "zipped", {MEMBER, "claude"}, "zipped", true);
        Pin(zipped);
        InstallOnce();
        QVERIFY(QFileInfo(Root() + "/1.0.0/claude-agent-acp").isExecutable());
        QVERIFY(!QFileInfo::exists(Root() + "/1.0.0/claude"));
    }

    void AWrongSha256IsFailedAndLeavesNoDirectory() {
        Pin(Archive_, "1.0.0", -1, Sha256Of("something else"));
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QCOMPARE(backend.Runtimes.last().value("problem").toString(),
                 QString("archive sha256 mismatch"));
        QVERIFY(!QFileInfo::exists(Root() + "/1.0.0"));
        QVERIFY(!HasTemporary());
    }

    void AnArchiveLargerThanTheRecordSaysIsCut() {
        Pin(Archive_, "1.0.0", Archive_.size() - 1);
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QCOMPARE(backend.Runtimes.last().value("problem").toString(),
                 QString("archive is larger than expected"));
        QVERIFY(!QFileInfo::exists(Root() + "/1.0.0"));
        QVERIFY(!HasTemporary());
    }

    void AServerThatGoesSilentIsCutAfterTheStallLimit() {
        Server_->SetMode(TestServer::EMode::Stall);
        Backend backend;
        QVERIFY(backend.Start(Data(), Path("pin.json"), Path("home"),
                              {"--acp-stall-ms", "1000"}));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QCOMPARE(backend.Runtimes.last().value("problem").toString(),
                 QString("download stalled for 1 s"));
        QVERIFY(!HasTemporary());
    }

    void AnHttpStatusIsAFailure() {
        Server_->SetMode(TestServer::EMode::NotFound);
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QVERIFY2(backend.Runtimes.last().value("problem").toString().startsWith(
                     "download failed: HTTP 404"),
                 qPrintable(backend.Describe()));
        QVERIFY(!HasTemporary());
    }

    void ARedirectToHttpIsRefused() {
        Server_->SetMode(TestServer::EMode::Redirect);
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QVERIFY2(backend.Runtimes.last().value("problem").toString().contains(
                     "not https"),
                 qPrintable(backend.Describe()));
        QVERIFY(!HasTemporary());
    }

    void AnArchiveWithoutTheMemberIsFailed() {
        QByteArray nocmd;
        MakeArchive(nocmd, "nocmd", {"claude"}, "nocmd");
        Pin(nocmd);
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QCOMPARE(backend.Runtimes.last().value("problem").toString(),
                 QString("archive has no claude-agent-acp"));
        QVERIFY(!QFileInfo::exists(Root() + "/1.0.0"));
        QVERIFY(!HasTemporary());
    }

    void ACmdWithoutTheLeadingDotSlashFindsTheSameMember() {
        WritePin(Path("pin.json"), "1.0.0", Server_->Url("/archive").toString(),
                 Sha256Of(Archive_), Archive_.size(), "claude-agent-acp");
        InstallOnce();
        QVERIFY(QFileInfo(Root() + "/1.0.0/claude-agent-acp").isExecutable());
    }

    void ARecordWithoutThisPlatformIsFailed() {
        WritePin(Path("pin.json"), "1.0.0", Server_->Url("/archive").toString(),
                 Sha256Of(Archive_), Archive_.size(), "./claude-agent-acp",
                 "plan9-mips");
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QCOMPARE(backend.Runtimes.last().value("problem").toString(),
                 "no Claude ACP adapter for " + ChatRuntime::PlatformName());
        QCOMPARE(Server_->Requests(), 0);
    }

    void AnInstalledDirectoryIsReadyWithoutTheNetwork() {
        InstallOnce();
        QCOMPARE(Server_->Requests(), 1);
        Server_->Stop();
        Backend backend;
        backend.Document = QJsonObject{{"chatAdapter", "allowed"}};
        QVERIFY(StartBackend(backend));
        backend.Open();
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 1);
    }

    void ADirectoryWithoutInstalledJsonIsInstalledAgain() {
        InstallOnce();
        QVERIFY(QFile::remove(Root() + "/1.0.0/installed.json"));
        Backend backend;
        backend.Document = QJsonObject{{"chatAdapter", "allowed"}};
        QVERIFY(StartBackend(backend));
        backend.Open();
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 2);
        QVERIFY(QFileInfo::exists(Root() + "/1.0.0/installed.json"));
    }

    void ADirectoryWithoutTheExecutableIsInstalledAgain() {
        InstallOnce();
        QVERIFY(QFile::remove(Root() + "/1.0.0/claude-agent-acp"));
        Backend backend;
        backend.Document = QJsonObject{{"chatAdapter", "allowed"}};
        QVERIFY(StartBackend(backend));
        backend.Open();
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 2);
        QVERIFY(QFileInfo(Root() + "/1.0.0/claude-agent-acp").isExecutable());
    }

    void ADirectoryWithAnotherSha256IsInstalledAgain() {
        InstallOnce();
        QFile installed(Root() + "/1.0.0/installed.json");
        QVERIFY(installed.open(QIODevice::WriteOnly | QIODevice::Truncate));
        installed.write(
            QJsonDocument(
                QJsonObject{{"version", "1.0.0"},
                            {"sha256", QString::fromLatin1(Sha256Of("old"))}})
                .toJson());
        installed.close();
        Backend backend;
        backend.Document = QJsonObject{{"chatAdapter", "allowed"}};
        QVERIFY(StartBackend(backend));
        backend.Open();
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 2);
        QCOMPARE(Entries(Root()), QStringList{"1.0.0"});
    }

    // An adapter of a fresh install that exits before it answers is installed
    // again once; the second one is `failed`, not a third download.
    void AnAdapterThatDiesBeforeItAnswersIsInstalledAgainOnce() {
        Backend backend;
        backend.Transcripts = true;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 2);
    }

    void TwoOpensDuringAnInstallAreOneInstall() {
        Server_->SetMode(TestServer::EMode::Gate);
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open("bg-1");
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("installing"),
                 qPrintable(backend.Describe()));
        QVERIFY(QTest::qWaitFor([&] { return Server_->Requests() == 1; },
                                TIMEOUT_MS));
        const QJsonObject second = backend.Open("bg-2");
        QCOMPARE(second.value("result")
                     .toObject()
                     .value("runtime")
                     .toObject()
                     .value("state")
                     .toString(),
                 QString("installing"));
        backend.Setup(true);
        Server_->Release();
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 1);
    }

    void ALiveLockOfAnotherProcessWaitsAndIsTakenWhenGone() {
        QVERIFY(QDir().mkpath(Root()));
        auto lock = std::make_unique<QLockFile>(Root() + "/.lock");
        lock->setStaleLockTime(0);
        QVERIFY(lock->tryLock(0));
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("installing"),
                 qPrintable(backend.Describe()));
        // The ask is a barrier for the install, not for the timer of the lock:
        // that it is tried at all is what the release below shows.
        backend.Close();
        QCOMPARE(Server_->Requests(), 0);
        lock.reset();
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 1);
    }

    void ALockOfADeadProcessIsTaken() {
        // The pid of a process that is gone.
        QProcess gone;
        gone.start("/bin/sh", {"-c", "exit 0"});
        QVERIFY(gone.waitForStarted(TIMEOUT_MS));
        const qint64 pid = gone.processId();
        QVERIFY(gone.waitForFinished(TIMEOUT_MS));
        QVERIFY(QDir().mkpath(Root()));
        QFile lock(Root() + "/.lock");
        QVERIFY(lock.open(QIODevice::WriteOnly));
        lock.write(QByteArray::number(pid) + "\nclaude-adapter\n\n");
        lock.close();
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 1);
    }

    void ANewVersionIsInstalledBesideTheOldOneAndTemporaryOnesGo() {
        InstallOnce();
        // What a killed install left, and a directory that is not ours.
        QVERIFY(QDir().mkpath(Root() + "/.tmp-abandoned"));
        QVERIFY(QDir().mkpath(Root() + "/.tmp-other/deep"));
        QVERIFY(QDir().mkpath(Root() + "/not-a-temporary"));
        QByteArray second;
        MakeArchive(second, "two", {MEMBER, "claude"}, "two");
        Pin(second, "2.0.0");
        Backend backend;
        backend.Document = QJsonObject{{"chatAdapter", "allowed"}};
        QVERIFY(StartBackend(backend));
        backend.Open();
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QCOMPARE(Entries(Root()),
                 (QStringList{"1.0.0", "2.0.0", "not-a-temporary"}));
        QVERIFY(QFileInfo(Root() + "/1.0.0/claude-agent-acp").isExecutable());
        QCOMPARE(backend.Runtimes.last().value("adapterVersion").toString(),
                 QString("2.0.0"));
    }

    void TwoBackendsWithDifferentPinsDoNotRemoveEachOther() {
        QByteArray second;
        MakeArchive(second, "two", {MEMBER, "claude"}, "two");
        Server_->SetBody("/two", second);
        WritePin(Path("pin2.json"), "2.0.0", Server_->Url("/two").toString(),
                 Sha256Of(second), second.size());
        Backend first;
        Backend other;
        first.Document = QJsonObject{{"chatAdapter", "allowed"}};
        other.Document = QJsonObject{{"chatAdapter", "allowed"}};
        QVERIFY(StartBackend(first));
        QVERIFY(StartBackend(other, Path("pin2.json")));
        first.Open();
        other.Open();
        QVERIFY2(first.WaitForState("ready"), qPrintable(first.Describe()));
        QVERIFY2(other.WaitForState("ready"), qPrintable(other.Describe()));
        QCOMPARE(Entries(Root()), (QStringList{"1.0.0", "2.0.0"}));
        QVERIFY(QFileInfo(Root() + "/1.0.0/claude-agent-acp").isExecutable());
        QVERIFY(QFileInfo(Root() + "/2.0.0/claude-agent-acp").isExecutable());
    }

    void ASetupDeclineDuringAnInstallStopsTheDownloadAndCleans() {
        Server_->SetMode(TestServer::EMode::Gate);
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY(QTest::qWaitFor([&] { return Server_->Requests() == 1; },
                                TIMEOUT_MS));
        QVERIFY2(backend.WaitForState("installing"),
                 qPrintable(backend.Describe()));
        QVERIFY(HasTemporary());
        QVERIFY(backend.Setup(false).contains("result"));
        QVERIFY2(backend.WaitForState("declined"),
                 qPrintable(backend.Describe()));
        // The server saw the connection closed.
        QVERIFY(QTest::qWaitFor([&] { return Server_->Dropped() == 1; },
                                TIMEOUT_MS));
        QVERIFY(!HasTemporary());
        QCOMPARE(Entries(Root()), QStringList());
    }

    // --- Failures are not tried again by themselves ---

    void TheRuntimeCommandBeforeAnyOpenReportsTheStoredAnswer() {
        InstallOnce();
        Server_->Stop();
        {
            Backend backend;
            backend.Document = QJsonObject{{"chatAdapter", "allowed"}};
            QVERIFY(StartBackend(backend));
            const QJsonObject answer =
                backend.Run("claude.chat.runtime", QJsonObject{});
            QCOMPARE(
                answer.value("result").toObject().value("state").toString(),
                QString("ready"));
        }
        Backend declined;
        declined.Document = QJsonObject{{"chatAdapter", "declined"}};
        QVERIFY(StartBackend(declined));
        const QJsonObject answer =
            declined.Run("claude.chat.runtime", QJsonObject{});
        QCOMPARE(answer.value("result").toObject().value("state").toString(),
                 QString("declined"));
    }

    void TheRuntimeCommandDoesNotRepeatAFailure() {
        Server_->SetMode(TestServer::EMode::NotFound);
        Backend backend;
        backend.Document = QJsonObject{{"chatAdapter", "allowed"}};
        QVERIFY(StartBackend(backend));
        // The first one checks, and the check goes on to the download.
        const QJsonObject first =
            backend.Run("claude.chat.runtime", QJsonObject{});
        QCOMPARE(first.value("result").toObject().value("state").toString(),
                 QString("installing"));
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 1);
        Server_->SetMode(TestServer::EMode::Serve);
        const QJsonObject again =
            backend.Run("claude.chat.runtime", QJsonObject{});
        QCOMPARE(again.value("result").toObject().value("state").toString(),
                 QString("failed"));
        QCOMPARE(Server_->Requests(), 1);
    }

    void TheRuntimeCommandWithoutConsentDownloadsNothing() {
        Backend backend;
        QVERIFY(StartBackend(backend));
        const QJsonObject answer =
            backend.Run("claude.chat.runtime", QJsonObject{});
        const QJsonObject runtime = answer.value("result").toObject();
        QCOMPARE(runtime.value("state").toString(), QString("consent"));
        QCOMPARE(runtime.value("downloadBytes").toInteger(),
                 qint64(Archive_.size()));
        QCOMPARE(Server_->Requests(), 0);
        QVERIFY(!QDir(Root()).exists());
    }

    void TheDownloadReportsItsProgressByPercent() {
        QByteArray archive;
        MakeArchive(archive, "big", {MEMBER, "claude"}, "big", false, true);
        Pin(archive);
        Server_->SetMode(TestServer::EMode::Trickle);
        Backend backend;
        backend.OnRuntime = [this](const QJsonObject& runtime) {
            Server_->Reported(runtime.value("receivedBytes").toInteger());
        };
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        qint64 last = -1;
        qint64 lastPercent = -1;
        int installing = 0;
        for (const QJsonObject& runtime : backend.Runtimes) {
            if (runtime.value("state").toString() != "installing") {
                continue;
            }
            ++installing;
            const qint64 received =
                runtime.value("receivedBytes").toInteger(-1);
            const qint64 total = runtime.value("downloadBytes").toInteger();
            QCOMPARE(total, qint64(archive.size()));
            QVERIFY2(received > last || (installing == 1 && received == 0),
                     "receivedBytes does not grow");
            last = received;
            // A chunk is under 1% of the archive: two events in a row on the
            // same whole percent mean one event a chunk.
            const qint64 percent = received * 100 / total;
            QVERIFY2(percent != lastPercent,
                     qPrintable(QString::number(percent)));
            lastPercent = percent;
        }
        QVERIFY2(archive.size() > 1'000'000, "a chunk is under 1%");
        // The start, the whole percents and no more: not an event a chunk.
        QVERIFY2(installing > 2 && installing <= 101,
                 qPrintable(QString::number(installing)));
        QCOMPARE(last, qint64(archive.size()));
    }

    void SetupAfterAFailureInstallsAgain() {
        Server_->SetMode(TestServer::EMode::NotFound);
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 1);
        Server_->SetMode(TestServer::EMode::Serve);
        // The Retry of a page: no close and no open.
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 2);
    }

    void AnAdapterThatDiesAfterARetryOfSetupIsInstalledAgainOnce() {
        Backend backend;
        backend.Transcripts = true;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 2);
        const qsizetype before = backend.Runtimes.size();
        backend.Setup(true);
        // ready, installing again, failed: the retry has its own one install.
        QVERIFY2(QTest::qWaitFor(
                     [&] {
                         return Server_->Requests() == 3 &&
                                backend.State() == "failed" &&
                                backend.Runtimes.size() >= before + 3;
                     },
                     TIMEOUT_MS),
                 qPrintable(backend.Describe()));
    }

    void AFailureIsTriedAgainOnlyByACloseAndAnOpen() {
        Server_->SetMode(TestServer::EMode::NotFound);
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open("bg-1");
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 1);
        Server_->SetMode(TestServer::EMode::Serve);
        // Another panel opens: it sees the failure, it does not repeat it.
        const QJsonObject second = backend.Open("bg-2");
        QCOMPARE(second.value("result")
                     .toObject()
                     .value("runtime")
                     .toObject()
                     .value("state")
                     .toString(),
                 QString("failed"));
        QCOMPARE(Server_->Requests(), 1);
        // The Retry of one panel: close, then open of its session, while the
        // other panel stays open.
        backend.Close("bg-1");
        backend.Open("bg-1");
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 2);
    }

    void AnOpenOfASessionStillOpenDoesNotRepeatAFailure() {
        Server_->SetMode(TestServer::EMode::NotFound);
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open("bg-1");
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        Server_->SetMode(TestServer::EMode::Serve);
        // Two opens without a close between are the same panel twice (a
        // reconnect), not a Retry.
        backend.Open("bg-1");
        backend.Close("bg-1");
        QCOMPARE(Server_->Requests(), 1);
        QCOMPARE(backend.State(), QString("failed"));
    }

    // --- Review findings ---

    void TarGetsAFixedEnvironment() {
        // A tar of the test that says what it was given, then tars.
        const QString script = Path("fake-tar.sh");
        QFile out(script);
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write("#!/bin/sh\nprintf '%s\\n%s\\n' \"$PATH\" \"$LC_ALL\" > '" +
                  Path("tar-env.txt").toUtf8() +
                  "'\nexec /usr/bin/tar \"$@\"\n");
        out.close();
        QVERIFY(QFile::setPermissions(script, QFileDevice::ReadOwner |
                                                  QFileDevice::WriteOwner |
                                                  QFileDevice::ExeOwner));
        Backend backend;
        QVERIFY(StartBackend(backend, {}, {"--acp-tar", script}));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QFile seen(Path("tar-env.txt"));
        QVERIFY(seen.open(QIODevice::ReadOnly));
        // Not the PATH of the backend, which is home/empty here.
        QCOMPARE(seen.readAll(), QByteArray("/usr/bin:/bin\nC\n"));
    }

    void AFailedTarIsNamedTar() {
        Backend backend;
        QVERIFY(
            StartBackend(backend, {}, {"--acp-tar", Path("no-such-dir/tar")}));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        const QString problem =
            backend.Runtimes.last().value("problem").toString();
        QVERIFY2(problem.startsWith("cannot run tar -xf: "),
                 qPrintable(problem));
        QVERIFY(!problem.contains("claude"));
        QVERIFY(!HasTemporary());
    }

    void AMemberThatIsALinkIsRefused() {
        const QString stage = Path("stage-link");
        QVERIFY(QDir().mkpath(stage));
        QFile target(stage + "/target");
        QVERIFY(target.open(QIODevice::WriteOnly));
        target.write("#!/bin/sh\n");
        target.close();
        QVERIFY(QFile::link(stage + "/target", stage + "/" + MEMBER));
        const QString archive = Path("link.tar.gz");
        QProcess pack;
        pack.start("/usr/bin/tar",
                   {"-czf", archive, "-C", stage, MEMBER, "target"});
        QVERIFY2(pack.waitForFinished(TIMEOUT_MS) && pack.exitCode() == 0,
                 pack.readAllStandardError().constData());
        QFile file(archive);
        QVERIFY(file.open(QIODevice::ReadOnly));
        Pin(file.readAll());
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        QCOMPARE(backend.Runtimes.last().value("problem").toString(),
                 QString("archive has no claude-agent-acp"));
        QVERIFY(!QFileInfo::exists(Root() + "/1.0.0"));
        QVERIFY(!HasTemporary());
    }

    void AnHttpRecordIsRefusedUnlessATestAllowsIt() {
        WritePin(Path("http.json"), "1.0.0", "http://example.com/a",
                 Sha256Of("x"), 10);
        const QString platform = ChatRuntime::PlatformName();
        const auto refused =
            roost::claude::ReadAcpPin(Path("http.json"), platform);
        QVERIFY(!refused);
        QVERIFY(roost::claude::ReadAcpPin(Path("http.json"), platform, true));
        WritePin(Path("https.json"), "1.0.0", "https://example.com/a",
                 Sha256Of("x"), 10);
        QVERIFY(roost::claude::ReadAcpPin(Path("https.json"), platform));
    }

    void ASecondSetupDuringTheDownloadLeavesTheRecordOfTheInstallAlone() {
        Server_->SetMode(TestServer::EMode::Gate);
        Backend backend;
        QVERIFY(StartBackend(backend));
        backend.Open("bg-1");
        backend.Setup(true);
        QVERIFY(QTest::qWaitFor([&] { return Server_->Requests() == 1; },
                                TIMEOUT_MS));
        // The record is replaced by one without this platform, as an update
        // of the plugin would.
        WritePin(Path("pin.json"), "9.0.0", Server_->Url("/archive").toString(),
                 Sha256Of(Archive_), Archive_.size(), "./claude-agent-acp",
                 "plan9-mips");
        // A second answer of the person reads the record again; the install
        // in flight must not lose its own.
        backend.Setup(true);
        const QJsonObject second = backend.Open("bg-2");
        const QJsonObject runtime =
            second.value("result").toObject().value("runtime").toObject();
        QCOMPARE(runtime.value("state").toString(), QString("installing"));
        QCOMPARE(runtime.value("adapterVersion").toString(), QString("1.0.0"));
        Server_->Release();
        QVERIFY2(backend.WaitForState("ready"), qPrintable(backend.Describe()));
        QCOMPARE(Server_->Requests(), 1);
        QVERIFY(QFileInfo(Root() + "/1.0.0/claude-agent-acp").isExecutable());
    }

    void ALockThatNeverGoesIsGivenUpAfterTheWait() {
        QVERIFY(QDir().mkpath(Root()));
        QLockFile lock(Root() + "/.lock");
        lock.setStaleLockTime(0);
        QVERIFY(lock.tryLock(0));
        Backend backend;
        QVERIFY(StartBackend(backend, {}, {"--acp-lock-wait-ms", "300"}));
        backend.Open();
        backend.Setup(true);
        QVERIFY2(backend.WaitForState("failed"),
                 qPrintable(backend.Describe()));
        const QString problem =
            backend.Runtimes.last().value("problem").toString();
        // What happened, which file, what to do.
        QVERIFY2(problem.contains(".lock") && problem.contains("delete"),
                 qPrintable(problem));
        QCOMPARE(Server_->Requests(), 0);
    }

    void ALateChangeOfAnOlderSaveDoesNotRestartTheInstall() {
        Server_->SetMode(TestServer::EMode::Gate);
        Backend backend;
        backend.HoldPatches = true;
        QVERIFY(StartBackend(backend));
        backend.Open();
        backend.Setup(true);
        QVERIFY(QTest::qWaitFor([&] { return Server_->Requests() == 1; },
                                TIMEOUT_MS));
        // Cancel; the store has answered neither save yet.
        backend.Setup(false);
        QVERIFY2(backend.WaitForState("declined"),
                 qPrintable(backend.Describe()));
        // Changed(allowed), answer, changed(declined), answer. The close is a
        // barrier for the events before it.
        backend.ReleasePatches();
        backend.Close();
        QCOMPARE(backend.State(), QString("declined"));
        QCOMPARE(Server_->Requests(), 1);
    }

    void ACloseWithNoOpenDoesNothing() {
        Backend backend;
        QVERIFY(StartBackend(backend));
        const QJsonObject closed = backend.Close();
        QVERIFY(closed.contains("result"));
        QVERIFY(closed.value("result").isNull());
        QCOMPARE(Server_->Requests(), 0);
    }
};

QTEST_GUILESS_MAIN(ClaudeChatRuntimeTest)
#include "claude_chat_runtime_test.moc"
