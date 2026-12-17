#include "common/child_lifeline.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace roost::plugin {

namespace {

constexpr int WATCH_POLL_MS = 100;

// Closes every descriptor but `keep`. In one call where the system has it
// (close_range on Linux with glibc 2.34, closefrom on the BSDs), by a loop
// otherwise. Async-signal-safe: system calls only.
void CloseAllBut(int keep) {
#if defined(__linux__) && defined(__GLIBC__) && defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 34)
    // Both sides of the kept one. A kernel without close_range (before 5.9)
    // or a filter that forbids it leaves the descriptors open: the loop below
    // then takes over.
    if ((keep == 0 ||
         ::close_range(0, static_cast<unsigned>(keep) - 1, 0) == 0) &&
        ::close_range(static_cast<unsigned>(keep) + 1, ~0U, 0) == 0) {
        return;
    }
#endif
#elif defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__) || \
    defined(__DragonFly__)
    for (int fd = 0; fd < keep; ++fd) {
        ::close(fd);
    }
    ::closefrom(keep + 1);
    return;
#endif
    const int limit = std::min(::getdtablesize(), 65536);
    for (int fd = 0; fd < limit; ++fd) {
        if (fd != keep) {
            ::close(fd);
        }
    }
}

// Runs in the watchdog, forked from the child before it execs, so only
// async-signal-safe calls are allowed. Does not return. The watchdog is a
// child of the command and in its group, so that the kill on a timeout takes
// it too.
[[noreturn]] void Watch(int lifeline, pid_t command) {
    // Drop everything inherited but the read end: a copy of the write end of
    // the lifeline of another command would keep that pipe open, and the
    // standard streams and the pipe of the exec status would keep the parent
    // waiting for the end of the command.
    CloseAllBut(lifeline);
    pollfd watched{lifeline, POLLIN, 0};
    for (;;) {
        // The parent is read before the poll, not after: a watchdog stopped
        // between the two could find the command gone for a close that came
        // after the poll, and leave without the kill (#944). EOF first: the
        // command may exit on its own EOF before the watchdog looks, and its
        // children in the group are still to be killed.
        const bool orphan = ::getppid() != command;
        const int ready = ::poll(&watched, 1, orphan ? 0 : WATCH_POLL_MS);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ChildLifeline::AFTER_POLL != nullptr) {
            ChildLifeline::AFTER_POLL();
        }
        if (ready > 0) {
            char goodbye;
            const ssize_t got = ::read(lifeline, &goodbye, 1);
            if (got < 0 && errno == EINTR) {
                continue;
            }
            // A byte is the backend saying that the command ended as it
            // should: what the command left in the background lives on.
            if (got > 0) {
                break;
            }
            // EOF with no byte: the backend is gone or dropped the command.
            // The watchdog is in the group, so the group id is not reused
            // while it lives, even if the command is gone.
            ::killpg(::getpgrp(), SIGKILL);
            break;
        }
        // The command is gone and the watchdog was handed to init: nothing
        // left to guard.
        if (orphan) {
            break;
        }
    }
    ::_exit(0);
}

}  // namespace

ChildLifeline::~ChildLifeline() { Close(); }

std::expected<void, QString> ChildLifeline::Open(PipeFunction pipe) {
    Close();
    int ends[2] = {-1, -1};
#ifdef __linux__
    // Close-on-exec from the start, no window for a concurrent fork; macOS has
    // no pipe2. A substituted pipe function is called as it is.
    const int made = pipe == &::pipe ? ::pipe2(ends, O_CLOEXEC) : pipe(ends);
#else
    const int made = pipe(ends);
#endif
    if (made != 0) {
        return std::unexpected(QString::fromLocal8Bit(std::strerror(errno)));
    }
#ifndef __linux__
    for (const int fd : ends) {
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
#endif
    Read_ = ends[0];
    Write_ = ends[1];
    return {};
}

void ChildLifeline::Release() {
    if (Write_ >= 0) {
        // One byte in an empty pipe does not block; the read end is ours, so
        // there is no SIGPIPE. If it fails, the watchdog sees EOF and kills.
        const char goodbye = 0;
        [[maybe_unused]] const ssize_t written = ::write(Write_, &goodbye, 1);
    }
    Close();
}

void ChildLifeline::Close() {
    for (int* fd : {&Read_, &Write_}) {
        if (*fd >= 0) {
            ::close(*fd);
            *fd = -1;
        }
    }
}

std::expected<void, QString> ChildLifeline::Arm(QProcess& process,
                                                PipeFunction pipe) {
    if (auto opened = Open(pipe); !opened) {
        return opened;
    }
    process.setChildProcessModifier(
        [&process, readEnd = Read_, writeEnd = Write_] {
            if (::setsid() == -1) {
                process.failChildProcessModifier("setsid", errno);
            }
            if (!Guard(readEnd, writeEnd)) {
                // Without the watchdog a killed backend would leave the agent
                // behind, so the start fails instead.
                process.failChildProcessModifier("fork of the watchdog", errno);
            }
            // The watchdog has its own copy; this one would keep the pipe
            // open until the exec.
            ::close(writeEnd);
        });
    return {};
}

bool ChildLifeline::Guard(int readEnd, int writeEnd) {
    const pid_t command = ::getpid();
    const pid_t watchdog = ::fork();
    if (watchdog == 0) {
        ::close(writeEnd);
        Watch(readEnd, command);
    }
    return watchdog > 0;
}

}  // namespace roost::plugin
