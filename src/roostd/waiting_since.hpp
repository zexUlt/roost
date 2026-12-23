#pragma once

#include <QHash>
#include <QSet>
#include <QString>
#include <QtTypes>

#include "roostd/adapter_bridge.hpp"

namespace roost {

// When each session started to wait for the person, as roostd saw it: the
// time of the first observation of `blocked`, in ms since the epoch. One wait
// is observations of `blocked` in a row; any other state ends it. The time is
// passed in, so a test drives it. A wait also remembers that the process of
// the session ended during it: opening an ended session brings the process
// back, and the session still waits as one that was left. Kept in memory only
// (07-agent-adapters.md).
// Keys are "<agent>/<id>".
class WaitingSince {
public:
    // The stamp of the session after this observation, 0 if it is not blocked.
    // `ended` is whether the process is gone now; while blocked it is set if it
    // was gone at any observation of this wait.
    qint64 Observe(const QString& key, EAgentState state, qint64 nowMs,
                   bool* ended = nullptr);
    // The session is gone.
    void Forget(const QString& key);
    // A whole listing of `agent` named these ids: the others of that agent
    // are gone. Other agents are not touched.
    void KeepOnly(const QString& agent, const QSet<QString>& ids);

private:
    struct Wait {
        qint64 Since = 0;
        bool Ended = false;
    };

    QHash<QString, Wait> Since_;
};

}  // namespace roost
