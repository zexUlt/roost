#include "helpers/program_run.hpp"

#include <QProcess>

namespace roost::testing {

Result Run(const QString& program, const QStringList& arguments,
           int timeoutMs) {
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, arguments);
    Result result;
    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        process.waitForFinished();
        result.Output = "timed out\n" + QString::fromUtf8(process.readAll());
        return result;
    }
    result.Output = QString::fromUtf8(process.readAll());
    result.Ok =
        process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    return result;
}

}  // namespace roost::testing
