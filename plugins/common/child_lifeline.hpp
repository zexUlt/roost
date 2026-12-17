#pragma once

#include <QProcess>
#include <QString>

#include <sys/types.h>
#include <unistd.h>

#include <expected>

namespace roost::plugin {

// Makes a child process die with the process that started it, however that
// one ends. There is no PDEATHSIG on macOS, so the way is the one of
// tests/helpers/process_lifeline: a pipe whose write end only the parent
// holds, and a watchdog, a fork of the child made before it execs, that reads
// the other end and kills the child's process group when the pipe reaches EOF
// with no byte in it.
//
// Use: Open(), then in the child process modifier of the QProcess, after
// setsid(), Guard(ReadEnd(), WriteEnd()). Closing the lifeline (Close(), the
// destructor, or the death of the parent) makes the watchdog kill the group,
// even if the command has ended by then. Release() first says goodbye with one
// byte: the watchdog then leaves without killing, so what a command that
// ended normally left in the background (`run: "foo &"`) lives on. A watchdog
// that sees its command gone while the pipe is still open ends quietly.
class ChildLifeline {
public:
    ChildLifeline() = default;
    ~ChildLifeline();

    ChildLifeline(const ChildLifeline&) = delete;
    ChildLifeline& operator=(const ChildLifeline&) = delete;

    // The pipe(2) that Open calls; a test replaces it to make the pipe fail.
    using PipeFunction = int (*)(int fds[2]);

    // A new pipe, both ends close-on-exec: the command and what it starts do
    // not hold them. Fails if there is no pipe; the reason is the text of the
    // errno of pipe.
    std::expected<void, QString> Open(PipeFunction pipe = &::pipe);
    // Closes, and the watchdog kills the group.
    void Close();
    // Closes after a goodbye: the watchdog leaves, the group is not killed.
    void Release();

    // Open() plus the child process modifier of `process`: the child becomes
    // the leader of a session and group of its own (do not also give
    // CreateNewSession: Qt may apply it after the modifier, and the watchdog
    // has to be in the group), and the watchdog guards the group. The
    // lifeline has to outlive the process. A failed fork of the watchdog
    // fails the start. Fails like Open.
    std::expected<void, QString> Arm(QProcess& process,
                                     PipeFunction pipe = &::pipe);

    int ReadEnd() const { return Read_; }
    int WriteEnd() const { return Write_; }

    // In the child, between fork and exec, after the child became the leader
    // of its session and group. Forks the watchdog, which stays in the group.
    // False, with errno set, if the fork failed. Async-signal-safe calls only.
    static bool Guard(int readEnd, int writeEnd);

    // Test seam: called by the watchdog right after poll(2) returned, to make
    // that interleaving happen on demand. Set before Arm, inherited by the
    // fork; async-signal-safe calls only.
    inline static void (*AFTER_POLL)() = nullptr;

private:
    int Read_ = -1;
    int Write_ = -1;
};

}  // namespace roost::plugin
