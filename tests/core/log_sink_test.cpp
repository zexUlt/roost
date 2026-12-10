// The log line from Qt's message pattern, the file sink and the counter. The
// line is compared byte for byte with what the formatter of roost.log made
// before the pattern (copied below as the reference). Writers are child
// processes of this test itself (the `--append` ones open with rotation off on
// purpose: the case is appending, not rotating; rotation at open has its own
// tests). Temporary directories only: never the real log
// directory of the user.

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

#include <sys/stat.h>
#include <time.h>

#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>

#include "core/log_sink.hpp"

using namespace roost;

namespace {

constexpr int TIME_LENGTH = 23;  // "2026-11-20T14:05:01.123"
constexpr int PROCESS_TIMEOUT_MS = 60000;

char LevelLetter(QtMsgType type) {
    switch (type) {
        case QtDebugMsg:
            return 'D';
        case QtInfoMsg:
            return 'I';
        case QtWarningMsg:
            return 'W';
        case QtCriticalMsg:
            return 'C';
        case QtFatalMsg:
            return 'F';
    }
    return '?';
}

QByteArray OldEscapeLine(const QByteArray& text) {
    QByteArray escaped;
    escaped.reserve(text.size());
    for (const char c : text) {
        switch (c) {
            case '\\':
                escaped += "\\\\";
                break;
            case '\n':
                escaped += "\\n";
                break;
            case '\r':
                escaped += "\\r";
                break;
            default:
                escaped += c;
        }
    }
    return escaped;
}

// FormatWindowLogLine of src/roost/window_log.cpp before the message pattern,
// as it was.
QByteArray OldFormatWindowLogLine(QtMsgType type,
                                  const QMessageLogContext& context,
                                  const QString& message, const QDateTime& time,
                                  qint64 pid) {
    QByteArray line = time.toString(Qt::ISODateWithMs).toUtf8();
    line += " pid=" + QByteArray::number(pid) + ' ' + LevelLetter(type) + ' ';
    if (context.category != nullptr &&
        std::strcmp(context.category, "default") != 0) {
        line += context.category;
        line += ": ";
    }
    line += OldEscapeLine(message.toUtf8());
    line += '\n';
    return line;
}

QByteArray Read(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

mode_t Mode(const QString& path) {
    struct stat info{};
    return ::stat(QFile::encodeName(path).constData(), &info) == 0
               ? (info.st_mode & 0777)
               : mode_t(-1);
}

// What a child process does: `--append <path> <letter> <lines> <size>` writes
// <lines> records of <size> letters each, through the real formatter and the
// real sink; `--pattern` prints the line of one record and the value of
// QT_MESSAGE_PATTERN and the verdict of LogMessagePatternIsInstalled after the
// call; `--late` logs a warning first, as Qt does from the QPA plugins before
// main() of roost has set the pattern, then does the same. Returns -1 if this
// is not a child.
int RunAsChild(int argc, char** argv) {
    if (argc < 2) {
        return -1;
    }
    const QString mode = QString::fromLocal8Bit(argv[1]);
    if (mode == QLatin1String("--append") && argc == 6) {
        const QString path = QString::fromLocal8Bit(argv[2]);
        const QChar letter = QString::fromLocal8Bit(argv[3])[0];
        const int lines = QString::fromLocal8Bit(argv[4]).toInt();
        const int size = QString::fromLocal8Bit(argv[5]).toInt();
        InstallLogMessagePattern();
        // No rotation at the open: the other child may have written more
        // than ROTATE_ABOVE_BYTES already, and a rotation would move its
        // lines to `path.1`. The case is about appending, not rotating.
        auto sink = LogSink::Open(path, std::numeric_limits<qint64>::max());
        if (!sink) {
            return 2;
        }
        const QMessageLogContext context("file", 1, "fn", "roost.child");
        for (int i = 0; i < lines; ++i) {
            const QString text =
                QString::number(i) + QLatin1Char(' ') + QString(size, letter);
            sink->Write(FormatLogLine(QtInfoMsg, context, text));
        }
        return 0;
    }
    if (mode == QLatin1String("--pattern") || mode == QLatin1String("--late")) {
        if (mode == QLatin1String("--late")) {
            // Qt reads QT_MESSAGE_PATTERN here, to the stderr of the child.
            qWarning("logged before the pattern");
        }
        InstallLogMessagePattern();
        const QMessageLogContext context("file", 1, "fn", "roost.child");
        const QByteArray line = FormatLogLine(QtWarningMsg, context, "text");
        std::fwrite(line.constData(), 1, size_t(line.size()), stdout);
        const QByteArray after = qgetenv("QT_MESSAGE_PATTERN");
        std::printf("env=%s\n", after.constData());
        std::printf("installed=%d\n", LogMessagePatternIsInstalled() ? 1 : 0);
        std::fflush(stdout);
        return 0;
    }
    return -1;
}

// Starts the test binary as a child with `arguments`, no window, no event loop
// of the test needed.
std::unique_ptr<QProcess> StartChild(
    const QStringList& arguments,
    const QProcessEnvironment& environment =
        QProcessEnvironment::systemEnvironment()) {
    auto child = std::make_unique<QProcess>();
    child->setProcessEnvironment(environment);
    child->start(QCoreApplication::applicationFilePath(), arguments);
    return child;
}

bool Finished(QProcess& child) {
    return child.waitForFinished(PROCESS_TIMEOUT_MS) &&
           child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0;
}

}  // namespace

class LogSinkTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { InstallLogMessagePattern(); }

    void LineIsTheOldFormat_data() {
        QTest::addColumn<int>("type");
        QTest::addColumn<QByteArray>("category");
        QTest::addColumn<QString>("text");

        const QList<QPair<const char*, QtMsgType>> levels{{"D", QtDebugMsg},
                                                          {"I", QtInfoMsg},
                                                          {"W", QtWarningMsg},
                                                          {"C", QtCriticalMsg},
                                                          {"F", QtFatalMsg}};
        const QList<QPair<const char*, QString>> texts{
            {"plain", QStringLiteral("something 42")},
            {"empty", QString()},
            {"backslash", QStringLiteral("a\\b\\\\c")},
            {"newline", QStringLiteral("a\nb\n\nc\n")},
            {"carriage return", QStringLiteral("a\rb\r\nc")},
            {"all three", QStringLiteral("a\nb\r\nc\\d\\n")},
            {"utf-8", QStringLiteral("ёж 日本語 \U0001F600")},
            {"pattern tokens", QStringLiteral("%{category} %{time} %{pid}")}};
        const QList<QPair<const char*, QByteArray>> categories{
            {"default", "default"},
            {"category", "roost.terminal"},
            {"category named default-ish", "defaults"}};
        for (const auto& [levelName, type] : levels) {
            for (const auto& [categoryName, category] : categories) {
                for (const auto& [textName, text] : texts) {
                    QTest::newRow(
                        qPrintable(QStringLiteral("%1, %2, %3")
                                       .arg(QLatin1String(levelName),
                                            QLatin1String(categoryName),
                                            QLatin1String(textName))))
                        << int(type) << category << text;
                }
            }
        }
    }

    // The same bytes as the old formatter, with the time that the line itself
    // carries: local, with milliseconds, between the clock before and after.
    void LineIsTheOldFormat() {
        QFETCH(int, type);
        QFETCH(QByteArray, category);
        QFETCH(QString, text);

        const QMessageLogContext context("file", 1, "fn", category.constData());
        const QDateTime before = QDateTime::currentDateTime();
        const QByteArray line = FormatLogLine(QtMsgType(type), context, text);
        const QDateTime after = QDateTime::currentDateTime();

        const QDateTime stamped = QDateTime::fromString(
            QString::fromUtf8(line.left(TIME_LENGTH)), Qt::ISODateWithMs);
        QVERIFY2(stamped.isValid(), line.constData());
        QVERIFY2(stamped >= before && stamped <= after, line.constData());
        QCOMPARE(line,
                 OldFormatWindowLogLine(QtMsgType(type), context, text, stamped,
                                        QCoreApplication::applicationPid()));
    }

    void TimeIsLocalNotUtc() {
        // main() sets a zone that is never UTC.
        const QMessageLogContext context("file", 1, "fn", "default");
        const QByteArray line = FormatLogLine(QtInfoMsg, context, "m");
        const QDateTime stamped = QDateTime::fromString(
            QString::fromUtf8(line.left(TIME_LENGTH)), Qt::ISODateWithMs);
        QVERIFY(stamped.isValid());
        // UTC wall time read as local would be 5.5 hours away.
        QVERIFY(QDateTime::currentDateTime().offsetFromUtc() != 0);
        QVERIFY2(qAbs(stamped.secsTo(QDateTime::currentDateTime())) < 60,
                 line.constData());
    }

    void TimeIsLocalWithMillisecondsAndNoZone() {
        const QMessageLogContext context("file", 1, "fn", "roost.x");
        const QString line =
            QString::fromUtf8(FormatLogLine(QtInfoMsg, context, "m"));
        // Nothing between the milliseconds and " pid=": no Z, no +hh:mm.
        const QRegularExpression time(
            QStringLiteral(R"(^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3} pid=)"));
        QVERIFY2(time.match(line).hasMatch(), qPrintable(line));
    }

    void NoCategoryIsLikeDefault() {
        const QMessageLogContext context("file", 1, "fn", nullptr);
        const QByteArray line = FormatLogLine(QtWarningMsg, context, "m");
        QVERIFY2(line.endsWith(" W m\n"), line.constData());
    }

    void OnlyTheMessageIsEscaped() {
        const QMessageLogContext context("file", 1, "fn", "roost.x");
        const QByteArray line =
            FormatLogLine(QtInfoMsg, context, QStringLiteral("a\nb\\"));
        const QRegularExpression shape(
            QStringLiteral(R"(^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3} pid=%1 )"
                           R"(I roost\.x: a\\nb\\\\\n$)")
                .arg(QCoreApplication::applicationPid()));
        QVERIFY2(shape.match(QString::fromUtf8(line)).hasMatch(),
                 line.constData());
        QCOMPARE(line.count('\n'), 1);
    }

    void TheEnvironmentPatternDoesNotChangeTheLine() {
        QProcessEnvironment environment =
            QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("QT_MESSAGE_PATTERN"),
                           QStringLiteral("PATTERN-FROM-ENV %{message}"));
        const auto child =
            StartChild({QStringLiteral("--pattern")}, environment);
        QVERIFY(Finished(*child));
        const QString output =
            QString::fromUtf8(child->readAllStandardOutput());
        const QRegularExpression shape(
            QStringLiteral(R"(^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3} pid=\d+ )"
                           R"(W roost\.child: text\n)"
                           R"(env=PATTERN-FROM-ENV %\{message\}\n)"
                           R"(installed=1\n$)"));
        // The line is the roost one, and the variable is still there for the
        // children of this process.
        QVERIFY2(shape.match(output).hasMatch(), qPrintable(output));
    }

    void APatternReadBeforeTheInstallIsReported() {
        // The user's pattern is in the environment and the child logs before
        // the install: Qt has read the variable, qSetMessagePattern is ignored
        // and the probe sees a line of another shape.
        QProcessEnvironment environment =
            QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("QT_MESSAGE_PATTERN"),
                           QStringLiteral("PATTERN-FROM-ENV %{message}"));
        const auto child = StartChild({QStringLiteral("--late")}, environment);
        QVERIFY(Finished(*child));
        const QString output =
            QString::fromUtf8(child->readAllStandardOutput());
        QVERIFY2(output.contains(QStringLiteral("installed=0\n")),
                 qPrintable(output));
        // The early warning is in the user's pattern, so the pattern was read.
        QVERIFY(QString::fromUtf8(child->readAllStandardError())
                    .contains(QStringLiteral(
                        "PATTERN-FROM-ENV logged before the pattern")));
    }

    void WithNoEnvironmentPatternAnEarlyMessageDoesNotMatter() {
        // Without the variable the early message does not fix the pattern.
        QProcessEnvironment environment =
            QProcessEnvironment::systemEnvironment();
        environment.remove(QStringLiteral("QT_MESSAGE_PATTERN"));
        const auto child = StartChild({QStringLiteral("--late")}, environment);
        QVERIFY(Finished(*child));
        const QString output =
            QString::fromUtf8(child->readAllStandardOutput());
        QVERIFY2(output.contains(QStringLiteral("installed=1\n")),
                 qPrintable(output));
    }

    void SinkMakesTheFileOwnerOnlyAndAppends() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("logs/sub.log");
        {
            auto sink = LogSink::Open(path);
            QVERIFY(sink);
            sink->Write("one\n");
        }
        {
            auto sink = LogSink::Open(path);
            QVERIFY(sink);
            sink->Write("two\n");
        }
        QCOMPARE(Read(path), QByteArray("one\ntwo\n"));
        QCOMPARE(Mode(path), mode_t(0600));
        QCOMPARE(Mode(dir.filePath("logs")), mode_t(0700));
    }

    void SinkRotatesALargeFileAtOpen() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("a.log");
        QFile old(path);
        QVERIFY(old.open(QIODevice::WriteOnly));
        QVERIFY(old.write(QByteArray(100, 'x') + '\n') > 0);
        old.close();
        {
            auto sink = LogSink::Open(path, /*rotateAbove=*/50);
            QVERIFY(sink);
            sink->Write("new\n");
        }
        QCOMPARE(Read(path + ".1"), QByteArray(100, 'x') + '\n');
        QCOMPARE(Read(path), QByteArray("new\n"));
    }

    // A second open that rotates while the first sink is still open: what the
    // first one writes goes on into its file, now `path.1` (it holds the
    // descriptor, not the name), and the second one's lines are in `path`;
    // none is lost. A third open in a row would rename over `path.1`
    // (RotateLog, log_file.cpp), and the lines of the first are gone: by
    // design, the log keeps one older file.
    void RotationAtOpenWhileAnotherWriterHasTheFileLosesNoLine() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("two.log");
        auto first = LogSink::Open(path);
        QVERIFY(first);
        first->Write("first 1\n");
        auto second = LogSink::Open(path, /*rotateAbove=*/1);
        QVERIFY(second);
        first->Write("first 2\n");
        second->Write("second 1\n");
        first->Write("first 3\n");
        second->Write("second 2\n");

        QCOMPARE(Read(path + ".1"), QByteArray("first 1\nfirst 2\nfirst 3\n"));
        QCOMPARE(Read(path), QByteArray("second 1\nsecond 2\n"));
    }

    void LargeLineIsOneLineInTheFile() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("big.log");
        const QMessageLogContext context("file", 1, "fn", "roost.big");
        const QString text = QString(100 * 1024, QLatin1Char('x')) +
                             QStringLiteral("\nsecond line\r");
        const QByteArray line = FormatLogLine(QtWarningMsg, context, text);
        {
            auto sink = LogSink::Open(path);
            QVERIFY(sink);
            sink->Write(line);
        }
        const QByteArray content = Read(path);
        QCOMPARE(content.size(), line.size());
        QCOMPARE(content, line);
        QCOMPARE(content.count('\n'), 1);
        QVERIFY(content.size() > 100 * 1024);
    }

    void TwoProcessesAppendWholeLines_data() {
        QTest::addColumn<int>("lines");
        QTest::addColumn<int>("size");
        QTest::newRow("short lines") << 1000 << 300;
        QTest::newRow("100 KiB lines") << 30 << 100 * 1024;
    }

    // Two processes with their own descriptions of one file: every line in it
    // is whole, and all of them are there.
    void TwoProcessesAppendWholeLines() {
        QFETCH(int, lines);
        QFETCH(int, size);
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("shared.log");
        // The file is made here; the children open it with rotation off.
        {
            QVERIFY(LogSink::Open(path));
        }

        const auto start = [&](const char* letter) {
            return StartChild({QStringLiteral("--append"), path,
                               QString::fromLatin1(letter),
                               QString::number(lines), QString::number(size)});
        };
        const auto first = start("a");
        const auto second = start("b");
        QVERIFY(Finished(*first));
        QVERIFY(Finished(*second));

        const QByteArray content = Read(path);
        QVERIFY(content.endsWith('\n'));
        const QList<QByteArray> all = content.split('\n');
        // The last element is what follows the final newline: empty.
        QCOMPARE(all.size(), 2 * lines + 1);
        int fromA = 0;
        int fromB = 0;
        const QRegularExpression head(
            QStringLiteral(R"(^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3} pid=\d+ )"
                           R"(I roost\.child: \d+$)"));
        for (int i = 0; i < lines * 2; ++i) {
            const QByteArray& line = all[i];
            // The whole record: the prefix, then `size` equal letters.
            const int space = int(line.lastIndexOf(' '));
            QVERIFY2(space > 0, qPrintable(QString::number(i)));
            const QByteArray letters = line.mid(space + 1);
            QCOMPARE(letters.size(), size);
            const char writer = letters[0];
            QVERIFY(writer == 'a' || writer == 'b');
            QCOMPARE(letters, QByteArray(size, writer));
            QVERIFY2(head.match(QString::fromUtf8(line.left(space))).hasMatch(),
                     line.left(120).constData());
            (writer == 'a' ? fromA : fromB)++;
        }
        QCOMPARE(fromA, lines);
        QCOMPARE(fromB, lines);
    }

    void CounterCountsWarningsAndErrorsOnly() {
        LogCounter counter;
        QCOMPARE(counter.Warnings(), quint64(0));
        QCOMPARE(counter.Errors(), quint64(0));

        counter.Count(QtDebugMsg);
        counter.Count(QtInfoMsg);
        QCOMPARE(counter.Warnings(), quint64(0));
        QCOMPARE(counter.Errors(), quint64(0));

        counter.Count(QtWarningMsg);
        QCOMPARE(counter.Warnings(), quint64(1));
        QCOMPARE(counter.Errors(), quint64(0));

        counter.Count(QtCriticalMsg);
        QCOMPARE(counter.Warnings(), quint64(1));
        QCOMPARE(counter.Errors(), quint64(1));

        counter.Count(QtFatalMsg);
        counter.Count(QtWarningMsg);
        counter.Count(QtInfoMsg);
        QCOMPARE(counter.Warnings(), quint64(2));
        QCOMPARE(counter.Errors(), quint64(2));
    }
};

int main(int argc, char** argv) {
    // A zone that is never UTC and has no summer time, so that a UTC time in
    // the line cannot pass for the local one.
    qputenv("TZ", "Asia/Kolkata");
    ::tzset();
    QCoreApplication app(argc, argv);
    if (const int code = RunAsChild(argc, argv); code >= 0) {
        return code;
    }
    LogSinkTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "log_sink_test.moc"
