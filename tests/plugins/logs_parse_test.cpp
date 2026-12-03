// The log plugin's reader of a log line against the real formatter of roost
// (FormatLogLine, src/core/log_sink.hpp): the plugin does not link roost core,
// so it has a parser of its own, and this holds it to what the pattern writes.

#include <QCoreApplication>
#include <QDateTime>
#include <QTest>

#include "core/log_sink.hpp"
#include "logs/model/log_line.hpp"
#include "plugins/logs_fixture.hpp"

using namespace roost::logs;
using namespace roost::logs::test;

namespace {

QByteArray WithoutNewline(QByteArray line) {
    if (line.endsWith('\n')) {
        line.chop(1);
    }
    return line;
}

}  // namespace

class LogParseTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { roost::InstallLogMessagePattern(); }

    void EveryLineOfTheFormatterReadsBack_data() {
        QTest::addColumn<int>("type");
        QTest::addColumn<QString>("category");
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("level");
        QTest::addColumn<QString>("expectedCategory");

        const auto row = [](const char* name, QtMsgType type,
                            const char* category, const QString& text,
                            const char* level, const char* expectedCategory) {
            QTest::newRow(name) << int(type) << QString::fromLatin1(category)
                                << text << QString::fromLatin1(level)
                                << QString::fromLatin1(expectedCategory);
        };
        row("debug", QtDebugMsg, "roost.window", "a", "D", "roost.window");
        row("info", QtInfoMsg, "roost.window", "a", "I", "roost.window");
        row("warning", QtWarningMsg, "roost.window", "a", "W", "roost.window");
        row("critical", QtCriticalMsg, "roost.window", "a", "C",
            "roost.window");
        row("fatal", QtFatalMsg, "roost.window", "a", "F", "roost.window");
        row("default category", QtInfoMsg, "default", "no category", "I", "");
        row("empty text", QtInfoMsg, "roost.x", "", "I", "roost.x");
        row("empty text, default", QtWarningMsg, "default", "", "W", "");
        row("escapes", QtInfoMsg, "roost.x",
            QStringLiteral("one\ntwo\r\nthree\\four\\n"), "I", "roost.x");
        row("utf-8", QtInfoMsg, "roost.plugin.sessions",
            QStringLiteral("Привет, мир: ёж — 日本語"), "I",
            "roost.plugin.sessions");
        row("colon in the text", QtInfoMsg, "roost.x",
            QStringLiteral("failed: reason: more"), "I", "roost.x");
        row("spaces", QtInfoMsg, "roost.x", QStringLiteral("  padded  "), "I",
            "roost.x");
    }

    void EveryLineOfTheFormatterReadsBack() {
        QFETCH(int, type);
        QFETCH(QString, category);
        QFETCH(QString, text);
        QFETCH(QString, level);
        QFETCH(QString, expectedCategory);

        const qint64 before = QDateTime::currentMSecsSinceEpoch();
        const QByteArray line = WithoutNewline(
            Formatted(QtMsgType(type), category.toLatin1().constData(), text));
        const qint64 after = QDateTime::currentMSecsSinceEpoch();
        const LogLine parsed = ParseLogLine(line, Source::Roostd);

        QCOMPARE(LevelLetter(parsed.Severity), level);
        QCOMPARE(parsed.Category, expectedCategory);
        QCOMPARE(parsed.Text, text);
        QCOMPARE(parsed.Pid, QCoreApplication::applicationPid());
        QCOMPARE(parsed.Origin, Source::Roostd);
        // Local time with milliseconds, taken inside the two readings.
        QVERIFY2(parsed.TimeMs >= before && parsed.TimeMs <= after,
                 qPrintable(QStringLiteral("%1 not in %2..%3")
                                .arg(parsed.TimeMs)
                                .arg(before)
                                .arg(after)));
        QCOMPARE(parsed.OrderMs, parsed.TimeMs);
    }

    void ADefaultCategoryMessageThatLooksLikeACategoryReadsAsOne() {
        // The pattern leaves the category out when it is "default": a message
        // that starts "word: " cannot be told from a category.
        const LogLine parsed =
            ParseLogLine(WithoutNewline(Formatted(QtInfoMsg, "default",
                                                  "roostd: listening")),
                         Source::Roost);
        QCOMPARE(parsed.Category, QStringLiteral("roostd"));
        QCOMPARE(parsed.Text, QStringLiteral("listening"));
    }

    void TheFixtureLineIsTheTimeOfItsNumber() {
        const LogLine parsed = ParseLogLine(
            WithoutNewline(LineAt(7, 'W', QStringLiteral("test.a"), "a 7")),
            Source::Roost);
        QCOMPARE(parsed.TimeMs, BASE_MS + 7 * STEP_MS);
        QCOMPARE(parsed.Severity, Level::Warning);
    }

    void ALineThatIsNotInTheFormatIsKeptWhole_data() {
        QTest::addColumn<QByteArray>("line");
        QTest::newRow("a message of roostd")
            << QByteArray("roostd: listening on /x/y");
        QTest::newRow("plain") << QByteArray("plugin says hello");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("short") << QByteArray("2026-11-20T14:05:01.123");
        QTest::newRow("no pid") << QByteArray("2026-11-20T14:05:01.123 W x: y");
        QTest::newRow("pid is not a number")
            << QByteArray("2026-11-20T14:05:01.123 pid=x W x: y");
        QTest::newRow("no level")
            << QByteArray("2026-11-20T14:05:01.123 pid=1 x: y");
        QTest::newRow("unknown level")
            << QByteArray("2026-11-20T14:05:01.123 pid=1 Z x: y");
        QTest::newRow("no space after the level")
            << QByteArray("2026-11-20T14:05:01.123 pid=1 Wx");
        QTest::newRow("not a date")
            << QByteArray("2026-13-45T25:61:61.123 pid=1 W x: y");
        // A valid date with a time that does not exist: QDateTime of such a
        // pair is midnight in Qt 6, and fromString refused it.
        QTest::newRow("hour 24")
            << QByteArray("2026-11-20T24:00:00.000 pid=1 W x: y");
        QTest::newRow("minute 60")
            << QByteArray("2026-11-20T23:60:00.000 pid=1 W x: y");
        QTest::newRow("second 60")
            << QByteArray("2026-11-20T23:59:60.000 pid=1 W x: y");
        QTest::newRow("a time of another shape")
            << QByteArray("2026-11-20 14:05:01.123 pid=1 W x: y");
        QTest::newRow("invalid utf-8") << QByteArray("bad \xff\xfe bytes");
    }

    void ALineThatIsNotInTheFormatIsKeptWhole() {
        QFETCH(QByteArray, line);
        const LogLine parsed = ParseLogLine(line, Source::Roostd);
        QCOMPARE(parsed.Severity, Level::None);
        QCOMPARE(parsed.TimeMs, qint64(-1));
        QCOMPARE(parsed.Pid, qint64(0));
        QVERIFY(parsed.Category.isEmpty());
        QCOMPARE(parsed.Text, QString::fromUtf8(line));
        QCOMPARE(parsed.Origin, Source::Roostd);
    }

    void AnEmptyMessageOfALevelIsALine() {
        const LogLine parsed =
            ParseLogLine("2026-11-20T14:05:01.123 pid=12 I ", Source::Roost);
        QCOMPARE(parsed.Severity, Level::Info);
        QCOMPARE(parsed.Pid, qint64(12));
        QVERIFY(parsed.Text.isEmpty());
    }

    void TheLevelsAreOrderedAndLettered() {
        QVERIFY(Level::None < Level::Debug);
        QVERIFY(Level::Debug < Level::Info);
        QVERIFY(Level::Info < Level::Warning);
        QVERIFY(Level::Warning < Level::Critical);
        QVERIFY(Level::Critical < Level::Fatal);
        for (const char letter : {'D', 'I', 'W', 'C', 'F'}) {
            const QString text(QChar::fromLatin1(letter));
            QCOMPARE(LevelLetter(LevelFromLetter(text)), text);
        }
        QCOMPARE(LevelFromLetter(u"x"), Level::None);
        QCOMPARE(LevelFromLetter(u""), Level::None);
        QVERIFY(LevelLetter(Level::None).isEmpty());
    }
};

QTEST_GUILESS_MAIN(LogParseTest)
#include "logs_parse_test.moc"
