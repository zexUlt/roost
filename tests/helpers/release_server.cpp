#include "helpers/release_server.hpp"

#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>

#include <utility>

namespace roost::testing {

QByteArray Release(const QString& tag, bool draft, bool prerelease,
                   const QString& page) {
    return QJsonDocument(QJsonObject{{"tag_name", tag},
                                     {"html_url", page},
                                     {"draft", draft},
                                     {"prerelease", prerelease}})
        .toJson(QJsonDocument::Compact);
}

ReleaseServer::ReleaseServer(QObject* parent) : QObject(parent) {
    connect(&Server_, &QTcpServer::newConnection, this, [this] {
        while (QTcpSocket* const socket = Server_.nextPendingConnection()) {
            Accept(socket);
        }
    });
    Listening_ = Server_.listen(QHostAddress::LocalHost, 0);
}

QString ReleaseServer::Url() const {
    return QStringLiteral("http://127.0.0.1:%1/releases/latest")
        .arg(Server_.serverPort());
}

QString ReleaseServer::RefusedUrl() {
    QTcpServer closed;
    closed.listen(QHostAddress::LocalHost, 0);
    const quint16 port = closed.serverPort();
    closed.close();
    return QStringLiteral("http://127.0.0.1:%1/releases/latest").arg(port);
}

QString ReleaseServer::Origin() const {
    return QStringLiteral("http://127.0.0.1:%1").arg(Server_.serverPort());
}

void ReleaseServer::ReleaseHeld() {
    const auto held = std::exchange(Held_, {});
    for (const QPointer<QTcpSocket>& socket : held) {
        if (socket != nullptr) {
            Respond(*socket);
        }
    }
}

void ReleaseServer::Accept(QTcpSocket* socket) {
    socket->setParent(this);
    connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
        Heads_[socket].append(socket->readAll());
        if (!Heads_[socket].contains("\r\n\r\n")) {
            return;
        }
        if (Requests_++ == 0) {
            First_ = Heads_[socket];
        }
        const QByteArray path = Heads_[socket].split(' ').value(1);
        Asked_.append(path);
        Paths_.insert(socket, path);
        Heads_.remove(socket);
        const auto route = Routes_.constFind(path);
        if (route != Routes_.cend() ? route->Hold : Hold_) {
            Held_.append(socket);
        } else {
            Respond(*socket);
        }
    });
    connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
        if (Held_.removeOne(socket)) {
            ++Abandoned_;
        }
        socket->deleteLater();
    });
}

void ReleaseServer::Respond(QTcpSocket& socket) {
    const auto route = Routes_.constFind(Paths_.take(&socket));
    const bool routed = route != Routes_.cend();
    const int status = routed ? route->Status : Status_;
    const QByteArray& body = routed ? route->Body : Body_;
    const QByteArray location = routed && !route->Location.isEmpty()
                                    ? "Location: " + route->Location + "\r\n"
                                    : QByteArray();
    socket.write(
        "HTTP/1.1 " + QByteArray::number(status) +
        " Canned\r\nContent-Type: application/json\r\n" + location +
        (routed ? route->Headers : QByteArray()) + "Content-Length: " +
        QByteArray::number(body.size() + (routed && route->Cut ? 1000 : 0)) +
        "\r\nConnection: close\r\n\r\n" + body);
    socket.disconnectFromHost();
}

}  // namespace roost::testing
