// RpcClient over a local socket: the last request before a Disconnect, and
// the pid of the process at the other end of the connection (RpcClient::
// PeerPid): the window signals only the roostd that refused it. Here the
// server is in this process, so the peer is this process.

#include <QCoreApplication>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QTest>

#include "core/protocol.hpp"
#include "core/rpc_client.hpp"
#include "core/version.hpp"
#include "helpers/refusing_server.hpp"

using namespace roost;

class RpcClientPeerPidTest : public QObject {
    Q_OBJECT

private slots:
    void NoPeerBeforeTheConnection() {
        RpcClient client;
        QCOMPARE(client.PeerPid(), qint64(0));
    }

    void ThePeerOfALocalServerIsThisProcess() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QLocalServer server;
        QVERIFY(server.listen(dir.filePath("peer.sock")));
        RpcClient client;
        auto hello = client.Connect(dir.filePath("peer.sock"));
        QTRY_VERIFY(client.IsConnected());
        QCOMPARE(client.PeerPid(), QCoreApplication::applicationPid());
    }

    // What was asked just before the connection is closed reaches the server:
    // a window that closes writes its last draft this way.
    void ARequestMadeJustBeforeTheDisconnectIsSent() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QLocalServer server;
        QVERIFY(server.listen(dir.filePath("peer.sock")));
        RpcClient client;
        auto hello = client.Connect(dir.filePath("peer.sock"));
        QTRY_VERIFY_WITH_TIMEOUT(
            client.IsConnected() && server.hasPendingConnections(), 10000);
        QLocalSocket* peer = server.nextPendingConnection();
        auto last = client.Request(QStringLiteral("last.word"), QJsonValue());
        client.Disconnect();
        QByteArray read;
        QTRY_VERIFY_WITH_TIMEOUT(
            (read += peer->readAll()).contains("last.word"), 10000);
    }

    // The refusal carries the peer in its data, next to what the server sent.
    void ARefusedHelloCarriesThePeerPid() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        testing::RefusingServer server;
        QVERIFY(server.Listen(dir.filePath("peer.sock")));
        RpcClient client;
        auto hello = client.Connect(dir.filePath("peer.sock"));
        QTRY_VERIFY(hello.isFinished());
        const auto result = hello.result();
        QVERIFY(!result);
        const QJsonObject data = result.error().Data.toObject();
        QCOMPARE(data.value(QLatin1String(protocol::PEER_PID_KEY)).toInteger(),
                 QCoreApplication::applicationPid());
        QCOMPARE(data.value(QStringLiteral("ghosttyVt")).toString(),
                 QString(testing::RefusingServer::GHOSTTY_VT));
    }

    // The answer that is accepted carries it too: the window restarts the
    // roostd that it is connected to, and signals only this process.
    void AnAcceptedHelloCarriesThePeerPid() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        testing::RefusingServer server;
        server.SetAnswerWithVersion(QString::fromStdString(VersionString()));
        QVERIFY(server.Listen(dir.filePath("peer.sock")));
        RpcClient client;
        auto hello = client.Connect(dir.filePath("peer.sock"));
        QTRY_VERIFY(hello.isFinished());
        const auto result = hello.result();
        QVERIFY(result);
        const QJsonObject answer = result->toObject();
        QCOMPARE(
            answer.value(QLatin1String(protocol::PEER_PID_KEY)).toInteger(),
            QCoreApplication::applicationPid());
        QCOMPARE(answer.value(QStringLiteral("ghosttyVt")).toString(),
                 QString(testing::RefusingServer::GHOSTTY_VT));
    }
};

QTEST_MAIN(RpcClientPeerPidTest)
#include "rpc_client_peer_pid_test.moc"
