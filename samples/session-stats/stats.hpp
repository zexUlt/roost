// The counters of the sessions by state: what the host calls write and the QML
// type reads. GUI thread only (the callbacks of the SDK run there, and so does
// QML). It is a static of this library, one object only if roost and the QML
// engine loaded one image of the library.
#pragma once

#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace session_stats {

class Stats {
public:
    using Key = std::pair<std::string, std::string>;  // agent, session id

    // Forgets everything: the start of a plugin.
    void Reset();
    // A session has this state now (a session.stateChanged).
    void Set(const Key& key, const std::string& state);
    // The session is gone (a session.removed).
    void Remove(const Key& key);
    // A session of the first listing. A session an event has told about is
    // newer than the listing and stays as the event left it.
    void Seed(const Key& key, const std::string& state);

    // The number of sessions in each state present, and all of them.
    const std::map<std::string, int>& Counts() const { return Counts_; }
    int Total() const { return static_cast<int>(States_.size()); }

    // `changed` is called after each change of the counters, until Unwatch.
    void Watch(const void* owner, std::function<void()> changed);
    void Unwatch(const void* owner);

private:
    void Recount();
    void Notify();

    std::map<Key, std::string> States_;
    // The sessions an event told about, removed ones too.
    std::set<Key> Heard_;
    std::map<std::string, int> Counts_;
    std::map<const void*, std::function<void()>> Watchers_;
};

Stats& GetStats();

}  // namespace session_stats
