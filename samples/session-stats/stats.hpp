// The counters of the sessions by state: what the host calls write and the QML
// type reads. GUI thread only (the callbacks of the SDK run there, and so does
// QML). It is a static of this library, one object only if roost and the QML
// engine loaded one image of the library.
//
// Two kinds of news come: the events (a whole row of a session, or its
// removal), and the answers of sessions.list. Which of them is newer is told by
// a sequence number, not by the order of arrival: an answer is older than every
// event that came after its request was sent, and newer than those before it.
// Events are told apart only while a list is out; with none out nothing is
// kept.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace session_stats {

class Stats {
public:
    using Key = std::pair<std::string, std::string>;  // agent, session id
    using Rows = std::vector<std::pair<Key, std::string>>;

    // What BeginList hands out: the answer of that request is told by it.
    struct Ticket {
        std::uint64_t Generation = 0;
        std::uint64_t Order = 0;
        std::uint64_t Asked = 0;
    };

    // Forgets everything and the lists that are out: the start and the end of
    // a plugin, and the loss of the connection to roostd (the sessions are not
    // known until a list comes; the window's own cache is empty then too).
    void Reset();

    // A session has this state now (a session.stateChanged).
    void Set(const Key& key, const std::string& state);
    // The session is gone (a session.removed).
    void Remove(const Key& key);

    // A sessions.list is about to be sent.
    Ticket BeginList();
    // Its answer: the sessions, and the agents that did not answer (their
    // sessions are not in the rows). An answer older than the one applied is
    // not applied. False if Reset came since the request: the answer
    // is nobody's then, and nothing is changed.
    bool EndList(const Ticket& ticket, const Rows& rows,
                 const std::vector<std::string>& unavailable);
    // The request failed. False as for EndList.
    bool FailList(const Ticket& ticket);

    // The lists that are out now.
    int ListsOut() const { return ListsOut_; }
    // An answer has been applied since the start or the last Reset.
    bool Loaded() const { return Loaded_; }
    // The agents of the last applied answer that gave no sessions.
    const std::vector<std::string>& Unavailable() const { return Unavailable_; }

    // The number of sessions in each state present, and all of them.
    const std::map<std::string, int>& Counts() const { return Counts_; }
    int Total() const { return static_cast<int>(States_.size()); }

    // `changed` is called after each change, until Unwatch.
    void Watch(const void* owner, std::function<void()> changed);
    void Unwatch(const void* owner);

private:
    void Hear(const Key& key);
    void Recount();
    void Notify();

    std::map<Key, std::string> States_;
    // The sequence number of the last event of each session, removal too, kept
    // while a list is out.
    std::map<Key, std::uint64_t> Heard_;
    std::uint64_t Events_ = 0;
    std::uint64_t Issued_ = 0;
    std::uint64_t Applied_ = 0;
    std::uint64_t Generation_ = 0;
    int ListsOut_ = 0;
    bool Loaded_ = false;
    std::vector<std::string> Unavailable_;
    std::map<std::string, int> Counts_;
    std::map<const void*, std::function<void()>> Watchers_;
};

Stats& GetStats();

}  // namespace session_stats
