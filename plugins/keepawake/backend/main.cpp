// keepawake-backend: the backend of the keep-awake plugin (M8). Holds the
// computer awake while a session works; the contract is at KeepAwake,
// keep_awake.hpp. Speaks JSON-RPC 2.0 with roostd over stdio, one compact
// message per line, and exits when its stdin closes.

#include <QCoreApplication>

#include <csignal>

#include "common/backend_process.hpp"
#include "keepawake/backend/keep_awake.hpp"

int main(int argc, char** argv) {
    // A write to a closed stdout fails instead of killing the process.
    std::signal(SIGPIPE, SIG_IGN);
    roost::plugin::InstallStderrLogPattern();
    QCoreApplication app(argc, argv);

    roost::keepawake::KeepAwake keepAwake(roost::plugin::SendStdio);
    return roost::plugin::RunStdio(
        app,
        [&keepAwake](QByteArrayView line) { return keepAwake.Handle(line); },
        [&keepAwake] { keepAwake.Start(); });
}
