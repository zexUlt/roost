// The message handler of core/log_handler.hpp as roostd uses it: the sink is a
// copy of a descriptor (as fd 2 of roostd after RedirectToLog); nothing goes on
// to the previous handler, and the records of threads come out whole. Temporary
// directories only: never the real log directory of the user.

#include <QCoreApplication>
#include <QFile>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#include "core/log_handler.hpp"
#include "core/log_sink.hpp"

using namespace roost;

namespace {

constexpr int WRITERS = 4;
constexpr int LINES_PER_WRITER = 300;

QStringList PREVIOUS_MESSAGES;
std::mutex PREVIOUS_MUTEX;

void CollectingHandler(QtMsgType, const QMessageLogContext&,
                       const QString& message) {
    const std::lock_guard lock(PREVIOUS_MUTEX);
    PREVIOUS_MESSAGES.append(message);
}

// How many descriptors of the process are open on `file`: Qt, the sanitizer and
// the system open and close others at any time.
int DescriptorsOf(const struct stat& file) {
    int open = 0;
    for (int fd = 0; fd < 4096; ++fd) {
        struct stat other{};
        open += ::fstat(fd, &other) == 0 && other.st_dev == file.st_dev &&
                        other.st_ino == file.st_ino
                    ? 1
                    : 0;
    }
    return open;
}

QStringList Lines(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QString::fromUtf8(file.readAll())
        .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

}  // namespace

class LogHandlerTest : public QObject {
    Q_OBJECT

private:
    // The descriptor a process has as its stderr: a file opened for appending.
    static int OpenLog(const QString& path) {
        return ::open(QFile::encodeName(path).constData(),
                      O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    }

    // QTest's own handler, put back after each test: ignoreMessage and
    // failOnWarning work through it.
    QtMessageHandler TestHandler_ = nullptr;

private slots:
    void init() {
        PREVIOUS_MESSAGES.clear();
        TestHandler_ = qInstallMessageHandler(&CollectingHandler);
    }

    void cleanup() {
        UninstallLogHandler();
        qInstallMessageHandler(TestHandler_);
    }

    void RecordGoesToTheDescriptorAndNowhereElse() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("roostd.log");
        const int fd = OpenLog(path);
        QVERIFY(fd >= 0);
        auto sink = LogSink::Duplicate(fd);
        QVERIFY(sink.has_value());
        // The descriptor itself is closed: the sink holds its own.
        ::close(fd);
        InstallLogHandler(std::move(*sink), LogPassOn::No);

        qWarning("roostd: something %d", 42);

        const QStringList lines = Lines(path);
        QCOMPARE(lines.size(), 1);
        QVERIFY2(QRegularExpression(
                     QStringLiteral(
                         R"(^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3} pid=%1 W )"
                         R"(roostd: something 42$)")
                         .arg(QCoreApplication::applicationPid()))
                     .match(lines[0])
                     .hasMatch(),
                 qPrintable(lines[0]));
        // Nothing for the previous handler: it would print a second line.
        QVERIFY(PREVIOUS_MESSAGES.isEmpty());
    }

    void PassOnReachesThePreviousHandlerToo() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("window.log");
        const int fd = OpenLog(path);
        QVERIFY(fd >= 0);
        auto sink = LogSink::Duplicate(fd);
        ::close(fd);
        QVERIFY(sink.has_value());
        InstallLogHandler(std::move(*sink), LogPassOn::ToPreviousHandler);

        qWarning("both");

        QCOMPARE(Lines(path).size(), 1);
        QCOMPARE(PREVIOUS_MESSAGES, QStringList{QStringLiteral("both")});
    }

    // Without a sink the records go where they went, and are counted all the
    // same (roostd without --log); a sink that comes later keeps the count.
    void CountingLeavesTheRecordsToThePreviousHandler() {
        const quint64 warnings = InstalledLogCounts().Warnings();
        const quint64 errors = InstalledLogCounts().Errors();
        InstallLogCounting();

        qWarning("seen");
        qCritical("seen too");
        qInfo("not counted");

        QCOMPARE(InstalledLogCounts().Warnings(), warnings + 1);
        QCOMPARE(InstalledLogCounts().Errors(), errors + 1);
        QCOMPARE(PREVIOUS_MESSAGES,
                 (QStringList{"seen", "seen too", "not counted"}));

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const int fd = OpenLog(dir.filePath("roostd.log"));
        QVERIFY(fd >= 0);
        auto sink = LogSink::Duplicate(fd);
        ::close(fd);
        QVERIFY(sink.has_value());
        InstallLogHandler(std::move(*sink), LogPassOn::No);
        qWarning("after");
        QCOMPARE(InstalledLogCounts().Warnings(), warnings + 2);
    }

    // The sink holds a descriptor of its own: the one it was made from may be
    // closed (roostd closes none, but the handler outlives the code that made
    // the sink).
    void DuplicateOutlivesTheDescriptor() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("roostd.log");
        const int fd = OpenLog(path);
        QVERIFY(fd >= 0);
        auto sink = LogSink::Duplicate(fd);
        QVERIFY(sink.has_value());
        QCOMPARE(::close(fd), 0);

        sink->Write("after the close\n");

        QCOMPARE(Lines(path), QStringList{QStringLiteral("after the close")});
    }

    // A copy is the same open file description: the offset is shared with the
    // descriptor it was made from (a descriptor opened without O_APPEND, so
    // that only the shared offset puts the second line after the first).
    void DuplicateSharesTheOffset() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("roostd.log");
        const int fd = ::open(QFile::encodeName(path).constData(),
                              O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
        QVERIFY(fd >= 0);
        auto sink = LogSink::Duplicate(fd);
        QVERIFY(sink.has_value());

        sink->Write("through the sink\n");
        const QByteArray own = "through the descriptor\n";
        QCOMPARE(::write(fd, own.constData(), static_cast<size_t>(own.size())),
                 static_cast<ssize_t>(own.size()));
        ::close(fd);

        QCOMPARE(Lines(path),
                 (QStringList{"through the sink", "through the descriptor"}));
    }

    // Copies of one descriptor share O_APPEND: a write through the sink after
    // the file was cut lands at its end, not past a hole.
    void DuplicateKeepsAppendMode() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("roostd.log");
        const int fd = OpenLog(path);
        QVERIFY(fd >= 0);
        auto sink = LogSink::Duplicate(fd);
        QVERIFY(sink.has_value());
        sink->Write("first line, long enough to leave a gap\n");
        QCOMPARE(::ftruncate(fd, 0), 0);
        sink->Write("second\n");
        ::close(fd);

        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("second\n"));
    }

    // An unusable descriptor is an error, not a sink that drops the lines.
    void DuplicateOfAnInvalidDescriptorFails() {
        const auto sink = LogSink::Duplicate(-1);
        QVERIFY(!sink.has_value());
        QVERIFY(sink.error().contains(QLatin1String("cannot duplicate")));
    }

    void RecordsOfThreadsComeOutWhole() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("roostd.log");
        const int fd = OpenLog(path);
        QVERIFY(fd >= 0);
        auto sink = LogSink::Duplicate(fd);
        ::close(fd);
        QVERIFY(sink.has_value());
        InstallLogHandler(std::move(*sink), LogPassOn::No);
        const quint64 warnings = InstalledLogCounts().Warnings();

        std::vector<std::thread> threads;
        for (int writer = 0; writer < WRITERS; ++writer) {
            threads.emplace_back([writer] {
                for (int i = 0; i < LINES_PER_WRITER; ++i) {
                    // A long record with a newline: one line, the newline
                    // escaped.
                    qWarning("thread %d record %d %s\nsecond part", writer, i,
                             QByteArray(200, 'x').constData());
                }
            });
        }
        for (auto& thread : threads) {
            thread.join();
        }

        const QStringList lines = Lines(path);
        QCOMPARE(lines.size(), WRITERS * LINES_PER_WRITER);
        const QRegularExpression whole(QStringLiteral(
            R"(^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3} pid=\d+ W thread \d+ )"
            R"(record \d+ x{200}\\nsecond part$)"));
        for (const QString& line : lines) {
            QVERIFY2(whole.match(line).hasMatch(), qPrintable(line));
        }
        QCOMPARE(InstalledLogCounts().Warnings(),
                 warnings + WRITERS * LINES_PER_WRITER);
    }

    // The handler is switched from counting to a sink that ends the record
    // (roostd with --log: InstallLogCounting, then InstallLogHandler with No)
    // while threads log. The sink and the pass-on change as one: each record
    // is counted, and is in the file or with the previous handler, once. It
    // was not so when a record could read the old sink (none) and the new
    // pass-on (No) and reach neither. The switch is made again and again, on
    // one file, so that a record crosses it.
    void ReplacingTheHandlerWhileThreadsLogLosesNoRecord() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("roostd.log");
        const int fd = OpenLog(path);
        QVERIFY(fd >= 0);
        struct stat file{};
        QCOMPARE(::stat(QFile::encodeName(path).constData(), &file), 0);
        QCOMPARE(DescriptorsOf(file), 1);
        InstallLogCounting();
        const quint64 warnings = InstalledLogCounts().Warnings();
        // Bounded: the replaced sinks stay open until UninstallLogHandler.
        constexpr int switches = 30;
        // The records the writers make between two switches, as the least.
        constexpr int recordsBetween = 20;

        std::atomic<int> logged{0};
        std::atomic<bool> stop{false};
        std::vector<std::thread> writers;
        for (int writer = 0; writer < WRITERS; ++writer) {
            writers.emplace_back([&] {
                while (!stop.load()) {
                    // The id is the record's own: each is seen once.
                    qWarning("switched %d", logged.fetch_add(1));
                }
            });
        }
        const auto letWritersLog = [&] {
            const int until = logged.load() + recordsBetween;
            while (logged.load() < until) {
                std::this_thread::yield();
            }
        };
        bool sinkOpened = true;
        for (int round = 0; round < switches; ++round) {
            InstallLogCounting();
            letWritersLog();
            auto sink = LogSink::Duplicate(fd);
            if (!sink) {
                sinkOpened = false;
                break;
            }
            InstallLogHandler(std::move(*sink), LogPassOn::No);
            letWritersLog();
        }
        stop.store(true);
        for (auto& writer : writers) {
            writer.join();
        }
        ::close(fd);
        // The sinks of the pairs that were replaced are closed with the last.
        UninstallLogHandler();
        QCOMPARE(DescriptorsOf(file), 0);

        QVERIFY(sinkOpened);
        const int total = logged.load();
        QCOMPARE(InstalledLogCounts().Warnings(),
                 warnings + static_cast<quint64>(total));
        const std::lock_guard lock(PREVIOUS_MUTEX);
        const QStringList lines = Lines(path);
        QVERIFY(!lines.isEmpty());
        QVERIFY(!PREVIOUS_MESSAGES.isEmpty());
        // Every record once: in the file, or with the previous handler, by id.
        const QRegularExpression idOfLine(
            QStringLiteral(R"( switched (\d+)$)"));
        QList<int> seen(total, 0);
        const auto see = [&](const QString& id) {
            bool ok = false;
            const int number = id.toInt(&ok);
            QVERIFY2(ok && number >= 0 && number < total, qPrintable(id));
            ++seen[number];
        };
        for (const QString& line : lines) {
            const auto match = idOfLine.match(line);
            QVERIFY2(match.hasMatch(), qPrintable(line));
            see(match.captured(1));
        }
        for (const QString& message : std::as_const(PREVIOUS_MESSAGES)) {
            QVERIFY2(message.startsWith(QStringLiteral("switched ")),
                     qPrintable(message));
            see(message.mid(9));
        }
        for (int id = 0; id < total; ++id) {
            QVERIFY2(seen[id] == 1,
                     qPrintable(QStringLiteral("record %1 seen %2 times")
                                    .arg(id)
                                    .arg(seen[id])));
        }
    }

    // The warnings of the QML engine have the file of the context in Latin-1,
    // as Qt makes it (url.toString().toLatin1(): a "?" for a character beyond
    // it, a byte of Latin-1 for the others), and the URL in full at the start
    // of the message. The category comes from that URL. console.*, whose
    // context has the file in UTF-8, comes under it by the context.
    void TheFileOfAnEngineWarningIsTakenFromItsMessage_data() {
        QTest::addColumn<QString>("directory");
        QTest::addColumn<bool>("utf8File");
        QTest::addColumn<bool>("messageHasUrl");
        QTest::addColumn<bool>("filed");
        QTest::addColumn<bool>("colonAtTheLength");
        QTest::addColumn<bool>("colonAfterTheUrl");

        QTest::newRow("ascii")
            << "plugin" << false << true << true << false << true;
        QTest::newRow("cyrillic")
            << "плагин" << false << true << true << false << true;
        QTest::newRow("latin-1 letter")
            << "plugín" << false << true << true << false << true;
        QTest::newRow("beyond the BMP")
            << "plug\U0001F600in" << false << true << true << false << true;
        QTest::newRow("console.log, cyrillic")
            << "плагин" << true << false << true << false << true;
        // console.warn(text): the message is not the engine's, and a ':' lies
        // at the place where the URL of the file would end. Its start is not
        // the file (it is not what the context is, made with toLatin1), so
        // the record is filed by the context.
        QTest::newRow("console.warn, a colon at the length of the file")
            << "plugin" << true << false << true << true << true;
        // Not what the engine writes: a "?" in the file of the context, and a
        // message that does not begin with the URL. The file is not known.
        QTest::newRow("no URL in the message")
            << "плагин" << false << false << false << false << true;
        // The message begins with the URL, but no ':' follows it: it is not
        // the "<url>:<line>: <error>" of the engine, and is not filed.
        QTest::newRow("the URL with no colon after it")
            << "плагин" << false << true << false << false << false;
    }

    void TheFileOfAnEngineWarningIsTakenFromItsMessage() {
        QFETCH(QString, directory);
        QFETCH(bool, utf8File);
        QFETCH(bool, messageHasUrl);
        QFETCH(bool, filed);
        QFETCH(bool, colonAtTheLength);
        QFETCH(bool, colonAfterTheUrl);
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("window.log");
        auto sink = LogSink::Open(path);
        QVERIFY(sink.has_value());
        InstallLogHandler(std::move(*sink), LogPassOn::No);

        const QString plugin = dir.filePath(directory);
        const QString url =
            QUrl::fromLocalFile(plugin + "/Said.qml").toString();
        const QByteArray file = utf8File ? url.toUtf8() : url.toLatin1();
        QByteArray message =
            messageHasUrl
                ? (url + (colonAfterTheUrl ? QStringLiteral(":2: said")
                                           : QStringLiteral(" said")))
                      .toUtf8()
                : QByteArrayLiteral("said");
        if (colonAtTheLength) {
            message = QByteArray(file.size(), 'x') + ":2: said";
        }
        SetLogCategoryOfFiles(plugin, PluginLogCategory("a"));
        QMessageLogger(file.constData(), 2, "f", "default")
            .warning("%s", message.constData());
        DropLogCategoryOfFiles(PluginLogCategory("a"));

        const QStringList lines = Lines(path);
        QCOMPARE(lines.size(), 1);
        QVERIFY2(lines[0].contains(" roost.plugin.a: ") == filed,
                 qPrintable(lines[0]));
    }

    // The registry of the directories (a mutex) is read by every thread that
    // logs a record of a QML file, and written by the thread that loads and
    // unloads a plugin. Whatever the order, a record has the category it was
    // made with or the plugin's, never another, and none is lost.
    void RecordsOfAPluginFileDuringSetAndDropHaveOneOfTwoCategories() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("window.log");
        auto sink = LogSink::Open(path);
        QVERIFY(sink.has_value());
        InstallLogHandler(std::move(*sink), LogPassOn::No);

        const QString plugin = dir.filePath("plugin");
        const QByteArray file = (plugin + "/Said.qml").toUtf8();
        const QByteArray category = PluginLogCategory("a");
        constexpr int writers = 2;
        constexpr int records = 400;

        const auto say = [&](int number) {
            QMessageLogger(file.constData(), 1, "f", "qml")
                .warning("record %d", number);
        };
        // The registry changes for as long as the writers log, so that their
        // records cross the changes.
        std::atomic<int> done{0};
        std::vector<std::thread> threads;
        threads.emplace_back([&] {
            while (done.load() < writers) {
                SetLogCategoryOfFiles(plugin, category);
                DropLogCategoryOfFiles(category);
            }
        });
        for (int writer = 0; writer < writers; ++writer) {
            threads.emplace_back([&] {
                for (int i = 0; i < records; ++i) {
                    say(i);
                }
                ++done;
            });
        }
        for (auto& thread : threads) {
            thread.join();
        }

        const QStringList lines = Lines(path);
        QCOMPARE(lines.size(), 2 * records);
        const QRegularExpression whole(
            QStringLiteral(R"( W (qml|roost\.plugin\.a): record \d+$)"));
        for (const QString& line : lines) {
            QVERIFY2(whole.match(line).hasMatch(), qPrintable(line));
        }

        // What is left after the last Drop, and after a Set.
        say(-1);
        SetLogCategoryOfFiles(plugin, category);
        say(-2);
        DropLogCategoryOfFiles(category);
        const QStringList all = Lines(path);
        QCOMPARE(all.size(), 2 * records + 2);
        QVERIFY2(all[2 * records].endsWith(" W qml: record -1"),
                 qPrintable(all[2 * records]));
        QVERIFY2(all[2 * records + 1].endsWith(" W roost.plugin.a: record -2"),
                 qPrintable(all[2 * records + 1]));
    }
};

int main(int argc, char** argv) {
    // As main() of roostd: the pattern first, before Qt can log.
    InstallLogMessagePattern();
    QCoreApplication app(argc, argv);
    LogHandlerTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "log_handler_test.moc"
