#include "roostd/waiting_since.hpp"

namespace roost {

qint64 WaitingSince::Observe(const QString& key, EAgentState state,
                             qint64 nowMs) {
    if (state != EAgentState::Blocked) {
        Since_.remove(key);
        return 0;
    }
    const qint64 kept = Since_.value(key, 0);
    if (kept != 0) {
        return kept;
    }
    Since_.insert(key, nowMs);
    return nowMs;
}

void WaitingSince::Forget(const QString& key) { Since_.remove(key); }

void WaitingSince::KeepOnly(const QString& agent, const QSet<QString>& ids) {
    const QString prefix = agent + u'/';
    for (auto it = Since_.begin(); it != Since_.end();) {
        if (it.key().startsWith(prefix) &&
            !ids.contains(it.key().sliced(prefix.size()))) {
            it = Since_.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace roost
