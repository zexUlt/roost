#include "plugins/logs_fixture.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QMetaObject>

#include "core/log_sink.hpp"

namespace roost::logs::test {

QByteArray Formatted(QtMsgType type, const char* category,
                     const QString& text) {
    InstallLogMessagePattern();
    const QMessageLogContext context("file", 1, "fn", category);
    return FormatLogLine(type, context, text);
}

QByteArray LineAt(int n, char level, const QString& category,
                  const QString& text, int pid) {
    const QString time =
        QDateTime::fromMSecsSinceEpoch(BASE_MS + n * STEP_MS)
            .toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss.zzz"));
    QString line =
        QStringLiteral("%1 pid=%2 %3 ").arg(time).arg(pid).arg(QChar(level));
    if (!category.isEmpty()) {
        line += category + QStringLiteral(": ");
    }
    return (line + text + QLatin1Char('\n')).toUtf8();
}

QString TextOf(const QString& tag, int n) {
    return QStringLiteral("%1 %2").arg(tag).arg(n);
}

QByteArray Numbered(const QString& tag, int first, int count) {
    static constexpr char LEVELS[] = {'D', 'I', 'W', 'C', 'F'};
    QByteArray out;
    for (int n = first; n < first + count; ++n) {
        out += LineAt(n, LEVELS[n % 5], QStringLiteral("test.") + tag,
                      TextOf(tag, n));
    }
    return out;
}

QString LongTextOf(const QString& tag, int n, int chars) {
    QString text = TextOf(tag, n) + QLatin1Char(' ');
    text.resize(chars, QLatin1Char('x'));
    return text;
}

QByteArray Long(const QString& tag, int first, int count, int chars) {
    QByteArray out;
    for (int n = first; n < first + count; ++n) {
        out += LineAt(n, 'I', QStringLiteral("test.") + tag,
                      LongTextOf(tag, n, chars));
    }
    return out;
}

bool WriteFile(const QString& path, const QByteArray& content) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           file.write(content) == content.size();
}

bool AppendFile(const QString& path, const QByteArray& content) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Append) &&
           file.write(content) == content.size();
}

RunningReader::RunningReader(const LogReaderOptions& options)
    : Reader_(new LogReader(options)) {
    Reader_->moveToThread(&Thread_);
    // As the model does: the thread deletes the reader when it ends. Its timers
    // can only be stopped in that thread.
    QObject::connect(&Thread_, &QThread::finished, Reader_,
                     &QObject::deleteLater);
    Thread_.start();
}

RunningReader::~RunningReader() {
    Thread_.quit();
    Thread_.wait();
}

void RunningReader::Interrupt() { Thread_.requestInterruption(); }

void RunningReader::Sync() {
    QMetaObject::invokeMethod(Reader_, &LogReader::Sync,
                              Qt::BlockingQueuedConnection);
}

std::function<void(quint64)> FirstBlockBarrier::Hook() {
    return [state = Shared](quint64) {
        if (state->Blocks.fetch_add(1) != 0) {
            return;
        }
        state->Waiting = true;
        QElapsedTimer deadline;
        deadline.start();
        while (!QThread::currentThread()->isInterruptionRequested() &&
               deadline.elapsed() < 10000) {
            QThread::usleep(200);
        }
    };
}

Collector::Collector(LogReader* reader, bool acknowledge)
    : Reader_(reader), Acknowledge_(acknowledge) {
    connect(reader, &LogReader::BatchReady, this,
            [this](const LogBatch& batch) {
                Batches_.append(batch);
                if (Acknowledge_) {
                    Acknowledge();
                }
            });
}

void Collector::Acknowledge() {
    QMetaObject::invokeMethod(Reader_, &LogReader::Acknowledge,
                              Qt::QueuedConnection);
}

QStringList Collector::Texts(int index) const {
    QStringList texts;
    for (const LogLine& line : Batches_.at(index).Lines) {
        texts.append(line.Text);
    }
    return texts;
}

}  // namespace roost::logs::test
