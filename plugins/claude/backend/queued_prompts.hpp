#pragma once

#include <QByteArrayView>
#include <QString>

#include <cstdint>
#include <vector>

#include "claude/backend/chat_items.hpp"

// The prompts that the person sent during a turn (design.md §7, "Chat
// Claude"): Claude Code writes them to the transcript as `queued_command`
// attachments, and `_session/read` of the adapter gives nothing for them. The
// backend reads these attachments from the file itself; every other line is
// skipped without a parse.
namespace roost::claude {

class QueuedPrompts {
public:
    // Reads what was added to the file since the last call, up to its last
    // newline, and gives all the prompts found so far. A file that is another
    // one (inode) or shorter is read from the start; one that is not there
    // gives none.
    const std::vector<QueuedPrompt>& Scan(const QString& path);

    // One line of the transcript, without its newline. Public for the tests.
    void Feed(QByteArrayView line);

    const std::vector<QueuedPrompt>& Prompts() const { return Prompts_; }

private:
    void Reset();

    std::vector<QueuedPrompt> Prompts_;
    // The last prompt still takes the keys of the records after it.
    bool Collecting_ = false;
    unsigned long long Inode_ = 0;
    // Where the next Scan starts: after the last newline it has seen.
    std::int64_t Offset_ = 0;
};

}  // namespace roost::claude
