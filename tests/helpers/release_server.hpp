// A server of the loopback that answers the requests of the check for a newer
// release (design.md §17) with canned answers: what the tests of the updates
// point ROOST_TEST_UPDATES_URL at.

#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>

namespace roost::testing {

inline const QString RELEASE_PAGE =
    QStringLiteral("https://github.com/zexUlt/roost/releases/tag/test");

// A body as the GitHub API answers `releases/latest`.
QByteArray Release(const QString& tag, bool draft = false,
                   bool prerelease = false, const QString& page = RELEASE_PAGE);

// A server of the loopback that answers each request with the answer it has
// been given. While it holds, a request waits for release(): so a case can
// look at the window before the answer and set a spy on the check.
class ReleaseServer : public QObject {
public:
    explicit ReleaseServer(QObject* parent = nullptr);

    bool Listening() const { return Listening_; }
    QString Url() const;
    // The URL of a port that nobody listens at: the connection is refused.
    static QString RefusedUrl();

    void Answer(int status, const QByteArray& body) {
        Status_ = status;
        Body_ = body;
    }

    // What a path answers instead of the canned answer: a body, or a redirect
    // to another path, and whether the request waits for ReleaseHeld().
    struct Route {
        int Status = 200;
        QByteArray Body;
        QByteArray Location;
        bool Hold = false;
        // Extra header lines, each ending in "\r\n".
        QByteArray Headers;
        // Promise more bytes than the body has and close: a transfer cut after
        // the head.
        bool Cut = false;

        // What the REST API answers an IP whose limit is used up.
        static Route RateLimited(int status = 403) {
            return Route{status,
                         "{\"message\": \"API rate limit exceeded\"}",
                         {},
                         false,
                         "x-ratelimit-limit: 60\r\nx-ratelimit-remaining: "
                         "0\r\nx-ratelimit-reset: 4102444800\r\n"};
        }
        static Route Serving(const QByteArray& body) {
            return Route{200, body, {}, false, {}};
        }
        static Route Failing(int status, const QByteArray& body) {
            return Route{status, body, {}, false, {}};
        }
        static Route Cutting(const QByteArray& body) {
            return Route{200, body, {}, false, {}, true};
        }
        static Route Redirecting(const QByteArray& location) {
            return Route{302, {}, location, false, {}};
        }
        static Route Waiting(const QByteArray& body) {
            return Route{200, body, {}, true, {}};
        }
    };
    void Serve(const QByteArray& path, const Route& route) {
        Routes_.insert(path, route);
    }
    QString Origin() const;
    // The paths asked for, in the order of the heads.
    const QList<QByteArray>& Asked() const { return Asked_; }
    int AskedFor(const QByteArray& path) const {
        return static_cast<int>(Asked_.count(path));
    }
    void Hold(bool on) { Hold_ = on; }
    int Requests() const { return Requests_; }
    // The requests that wait for release().
    int Held() const { return static_cast<int>(Held_.size()); }
    // The requests whose client closed the connection while it waited.
    int Abandoned() const { return Abandoned_; }
    // The head of the first request.
    const QByteArray& FirstRequest() const { return First_; }

    void ReleaseHeld();

private:
    void Accept(QTcpSocket* socket);
    void Respond(QTcpSocket& socket);

    QTcpServer Server_;
    bool Listening_ = false;
    int Status_ = 200;
    QByteArray Body_ = "{}";
    bool Hold_ = false;
    int Requests_ = 0;
    int Abandoned_ = 0;
    QByteArray First_;
    QHash<QTcpSocket*, QByteArray> Heads_;
    QHash<QTcpSocket*, QByteArray> Paths_;
    QHash<QByteArray, Route> Routes_;
    QList<QByteArray> Asked_;
    QList<QPointer<QTcpSocket>> Held_;
};

}  // namespace roost::testing
