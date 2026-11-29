#include "stats.hpp"

#include <vector>

namespace session_stats {

void Stats::Reset() {
    States_.clear();
    Heard_.clear();
    Recount();
}

void Stats::Set(const Key& key, const std::string& state) {
    Heard_.insert(key);
    States_.insert_or_assign(key, state);
    Recount();
}

void Stats::Remove(const Key& key) {
    Heard_.insert(key);
    States_.erase(key);
    Recount();
}

void Stats::Seed(const Key& key, const std::string& state) {
    if (Heard_.count(key) == 0) {
        States_.insert_or_assign(key, state);
        Recount();
    }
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
