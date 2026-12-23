// What the window does with roostd, and nothing else: starts it with
// DaemonLauncher::StartDetached, waits for its lock and leaves through the
// return of main, the application destroyed. Arguments: roostd, its log, its
// lock file.

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QThread>

#include "helpers/detached_daemons.hpp"
#include "roost/daemon_launcher.hpp"

int main(int argc, char* argv[]) {
    const QCoreApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() != 4 || !roost::DaemonLauncher::StartDetached(
                                {args[1], {"--log", args[2]}, QString()})) {
        return 1;
    }
    const QDeadlineTimer deadline(20000);
    while (roost::testing::DetachedDaemons::PidOf(args[3]) == 0) {
        if (deadline.hasExpired()) {
            return 2;
        }
        QThread::msleep(20);
    }
    return 0;
}
