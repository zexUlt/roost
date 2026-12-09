// pulls-backend: the backend of the pulls plugin. Finds the pull request of the
// branch each session works in with `gh`; the contract (what it asks roostd
// for, what it publishes) is described at Pulls, pulls.hpp. Speaks JSON-RPC 2.0
// with roostd over stdio, one compact message per line, and exits when its
// stdin closes.
//
// Flags (the `backend.command` of plugin.json):
//   --interval-ms N     how often every session is looked at again (300000)
//   --min-age-ms N      a change of state of a session looks at its branch
//                       again only if the last look is older (30000)
//   --gh-timeout-ms N   a gh that runs longer is killed (30000)

#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include <csignal>

#include "common/backend_process.hpp"
#include "pulls/backend/pulls.hpp"

namespace {

// The value of `--name N` among the arguments, `fallback` if there is none
// or it is not a positive number.
std::chrono::milliseconds Flag(const QStringList& arguments,
                               const QString& name,
                               std::chrono::milliseconds fallback) {
    const qsizetype at = arguments.indexOf(name);
    if (at < 0 || at + 1 >= arguments.size()) {
        return fallback;
    }
    return roost::plugin::Milliseconds(arguments.at(at + 1), fallback);
}

}  // namespace

int main(int argc, char** argv) {
    // A write to a closed stdout fails instead of killing the process.
    std::signal(SIGPIPE, SIG_IGN);
    roost::plugin::InstallStderrLogPattern();
    QCoreApplication app(argc, argv);

    const QStringList arguments = app.arguments();
    roost::pulls::PullsOptions options;
    options.Interval =
        Flag(arguments, QStringLiteral("--interval-ms"), options.Interval);
    options.MinAge =
        Flag(arguments, QStringLiteral("--min-age-ms"), options.MinAge);
    options.GhTimeout =
        Flag(arguments, QStringLiteral("--gh-timeout-ms"), options.GhTimeout);
    roost::pulls::Pulls pulls(options, roost::plugin::SendStdio);

    return roost::plugin::RunStdio(
        app, [&pulls](QByteArrayView line) { return pulls.Handle(line); },
        [&pulls] { pulls.Start(); });
}
