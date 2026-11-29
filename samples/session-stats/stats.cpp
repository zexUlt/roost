#include "stats.hpp"

#include <vector>

namespace session_stats {

void Stats::Reset() {
    States_.clear();
    Heard_.clear();
    Unavailable_.clear();
    ListsOut_ = 0;
    Loaded_ = false;
    ++Generation_;
    Recount();
}

void Stats::Hear(const Key& key) {
    ++Events_;
    if (ListsOut_ > 0) {
        Heard_.insert_or_assign(key, Events_);
    }
}

void Stats::Set(const Key& key, const std::string& state) {
    Hear(key);
    States_.insert_or_assign(key, state);
    Recount();
}

void Stats::Remove(const Key& key) {
    Hear(key);
    States_.erase(key);
    Recount();
}

Stats::Ticket Stats::BeginList() {
    ++ListsOut_;
    return {Generation_, ++Issued_, Events_};
}

bool Stats::EndList(const Ticket& ticket, const Rows& rows,
                    const std::vector<std::string>& unavailable) {
    if (ticket.Generation != Generation_) {
        return false;
    }
    if (ticket.Order > Applied_) {
        Applied_ = ticket.Order;
        // The answer, then what was heard after its request over it: that is
        // newer than the answer, whatever came first.
        std::map<Key, std::string> states(rows.begin(), rows.end());
        for (const auto& [key, number] : Heard_) {
            if (number <= ticket.Asked) {
                continue;
            }
            const auto now = States_.find(key);
            if (now == States_.end()) {
                states.erase(key);
            } else {
                states.insert_or_assign(key, now->second);
            }
        }
        States_ = std::move(states);
        Unavailable_ = unavailable;
        Loaded_ = true;
    }
    if (--ListsOut_ == 0) {
        Heard_.clear();
    }
    Recount();
    return true;
}

bool Stats::FailList(const Ticket& ticket) {
    if (ticket.Generation != Generation_) {
        return false;
    }
    if (--ListsOut_ == 0) {
        Heard_.clear();
    }
    return true;
}

void Stats::Recount() {
    Counts_.clear();
    for (const auto& [session, state] : States_) {
        ++Counts_[state];
    }
    Notify();
}

void Stats::Watch(const void* owner, std::function<void()> changed) {
    Watchers_.insert_or_assign(owner, std::move(changed));
}

void Stats::Unwatch(const void* owner) { Watchers_.erase(owner); }

void Stats::Notify() {
    // A copy: a watcher may unwatch itself.
    std::vector<std::function<void()>> watchers;
    for (const auto& [owner, changed] : Watchers_) {
        watchers.push_back(changed);
    }
    for (const auto& changed : watchers) {
        changed();
    }
}

Stats& GetStats() {
    static Stats stats;
    return stats;
}

}  // namespace session_stats
