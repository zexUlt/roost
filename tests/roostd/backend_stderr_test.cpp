// The stderr of a plugin backend as log records (roostd/backend_stderr.hpp):
// the real roostd with --log, the fixture backend (tests/helpers/
// fixture_backend.cpp) and the real claude-adapter behind a fake `claude`.
// What the backend writes comes out as records of roost.plugin.<id> in
// roostd.log, with the level of the "<N>" prefix, and is counted by
// logs.counts. Temporary directories only.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#include "core/rpc_client.hpp"
#include "helpers/roostd_process.hpp"
#include "roostd/backend_stderr.hpp"

using namespace roost;

namespace {

constexpr int TIMEOUT_MS = 10000;
const QString PLUGIN = QStringLiteral("fixture");

struct Record {
    QString Level;
    QString Text;
};

struct Counts {
    int Warnings = 0;
    int Errors = 0;
    bool operator==(const Counts&) const = default;
};

}  // namespace

class BackendStderrTest : public QObject {
    Q_OBJECT

private:
    QString LogPath() const {
        return QFileInfo(Daemon_->SocketPath()).absolutePath() + "/roostd.log";
    }

    // A plugin of the fixture backend with the commands of this test.
    bool AddPlugin(const QString& id, const QString& backendPath,
                   const QStringList& backendArguments = {},
                   const QStringList& commands = {}) {
        const QDir directory(Daemon_->PluginsPath() + '/' + id);
        if (!directory.mkpath(".") ||
            !QFile::link(backendPath, directory.filePath("backend"))) {
            return false;
        }
        QJsonArray command{"backend"};
        for (const QString& argument : backendArguments) {
            command.append(argument);
        }
        QJsonArray declared;
        for (const QString& name : commands) {
            declared.append(QJsonObject{{"id", name}, {"title", name}});
        }
        const QJsonObject manifest{
            {"id", id},
            {"version", "1"},
            {"api", "0"},
            {"backend", QJsonObject{{"command", command}}},
            {"contributes", QJsonObject{{"commands", declared}}},
        };
        QFile file(directory.filePath("plugin.json"));
        return file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(manifest).toJson()) > 0;
    }

    bool StartWithFixture() {
        Daemon_ = std::make_unique<testing::RoostdProcess>();
        if (!Daemon_->IsValid() ||
            !AddPlugin(PLUGIN, FIXTURE_BACKEND_PATH, {},
                       {"fixture.stderrRaw", "fixture.stderrLines",
                        "fixture.stderrBig", "fixture.stderrExit",
                        "fixture.stderrAtClose", "fixture.pid"})) {
            return false;
        }
        return StartDaemon();
    }

    bool StartDaemon() {
        return Daemon_->Start(ROOSTD_PATH, {"--log", LogPath()}) && Connect();
    }

    bool Connect() {
        Client_ = std::make_unique<RpcClient>();
        QFuture<rpc::Result> hello = Client_->Connect(Daemon_->SocketPath());
        return QTest::qWaitFor([&] { return hello.isFinished(); },
                               TIMEOUT_MS) &&
               hello.result();
    }

    rpc::Result Call(const QString& method, const QJsonObject& params = {}) {
        QFuture<rpc::Result> future = Client_->Request(method, params);
        if (!QTest::qWaitFor([&] { return future.isFinished(); }, TIMEOUT_MS)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    // The backend writes `bytes` to its stderr, as they are.
    bool WriteRaw(const QByteArray& bytes) {
        return Call("commands.run", {{"command", "fixture.stderrRaw"},
                                     {"args", QString::fromUtf8(bytes)}})
            .has_value();
    }

    Counts ReadCounts() {
        const rpc::Result answer = Call("logs.counts");
        if (!answer) {
            return {-1, -1};
        }
        return {answer->toObject().value("warnings").toInt(),
                answer->toObject().value("errors").toInt()};
    }

    QByteArray LogContent() const {
        QFile file(LogPath());
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    // The records of the category of the plugin, in the order of the file.
    QList<Record> Records(const QString& id = PLUGIN) const {
        const QRegularExpression line(
            QStringLiteral(R"(^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3} pid=\d+ )"
                           R"(([DIWCF]) roost\.plugin\.%1: (.*)$)")
                .arg(QRegularExpression::escape(id)));
        QList<Record> records;
        for (const QByteArray& raw : LogContent().split('\n')) {
            const auto match = line.match(QString::fromUtf8(raw));
            if (match.hasMatch()) {
                records.append({match.captured(1), match.captured(2)});
            }
        }
        return records;
    }

    static int CountOf(const QList<Record>& records, const QString& text) {
        int count = 0;
        for (const Record& record : records) {
            count += record.Text == text;
        }
        return count;
    }

    bool HasRecord(const QString& level, const QString& text,
                   const QString& id = PLUGIN) const {
        for (const Record& record : Records(id)) {
            if (record.Level == level && record.Text == text) {
                return true;
            }
        }
        return false;
    }

    // The lines the drop records of the category tell were dropped, for the
    // limit named in them ("200 lines", "262144 bytes", ...).
    int DroppedTotal(const QString& limit) const {
        const QRegularExpression dropped(
            QStringLiteral(R"(^(\d+) lines dropped: more than %1 in %2 ms)")
                .arg(QRegularExpression::escape(limit))
                .arg(BackendStderr::WINDOW.count()));
        int total = 0;
        for (const Record& record : Records()) {
            const auto match = dropped.match(record.Text);
            total += match.hasMatch() ? match.captured(1).toInt() : 0;
        }
        return total;
    }

    std::unique_ptr<testing::RoostdProcess> Daemon_;
    std::unique_ptr<RpcClient> Client_;
    QByteArray Path_;

private slots:
    void init() {
        Path_ = qgetenv("PATH");
        qunsetenv("QT_LOGGING_RULES");
    }

    void cleanup() {
        Client_.reset();
        Daemon_.reset();
        qputenv("PATH", Path_);
        qunsetenv("QT_LOGGING_RULES");
    }

    void ACriticalLineIsACriticalRecordAndIsCounted() {
        QVERIFY(StartWithFixture());
        const Counts before = ReadCounts();

        QVERIFY(WriteRaw("<3>the backend is broken\n"));

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord("C", "the backend is broken"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ReadCounts(),
                                  (Counts{before.Warnings, before.Errors + 1}),
                                  TIMEOUT_MS);
        // The prefix is not part of the text, and the line is written once.
        QCOMPARE(CountOf(Records(), "the backend is broken"), 1);
        QVERIFY(!LogContent().contains("<3>"));
    }

    void ALineWithoutAPrefixIsInfoAndIsNotCounted() {
        QVERIFY(StartWithFixture());
        const Counts before = ReadCounts();

        QVERIFY(WriteRaw("just some text\n"));

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord("I", "just some text"), TIMEOUT_MS);
        QCOMPARE(ReadCounts(), before);
    }

    void EveryPrefixHasItsLevel_data() {
        QTest::addColumn<QString>("prefix");
        QTest::addColumn<QString>("level");
        QTest::addColumn<int>("warnings");
        QTest::addColumn<int>("errors");
        // No record is fatal: roostd does not end for the line of a child.
        QTest::newRow("<0> emerg") << "<0>" << "C" << 0 << 1;
        QTest::newRow("<1> alert") << "<1>" << "C" << 0 << 1;
        QTest::newRow("<2> crit") << "<2>" << "C" << 0 << 1;
        QTest::newRow("<3> err") << "<3>" << "C" << 0 << 1;
        QTest::newRow("<4> warning") << "<4>" << "W" << 1 << 0;
        QTest::newRow("<5> notice") << "<5>" << "I" << 0 << 0;
        QTest::newRow("<6> info") << "<6>" << "I" << 0 << 0;
        QTest::newRow("no prefix") << "" << "I" << 0 << 0;
    }

    void EveryPrefixHasItsLevel() {
        QFETCH(QString, prefix);
        QFETCH(QString, level);
        QFETCH(int, warnings);
        QFETCH(int, errors);
        QVERIFY(StartWithFixture());
        const Counts before = ReadCounts();

        QVERIFY(WriteRaw((prefix + "the text\n").toUtf8()));

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord(level, "the text"), TIMEOUT_MS);
        QCOMPARE(ReadCounts(),
                 (Counts{before.Warnings + warnings, before.Errors + errors}));
    }

    // Only a prefix at the start of the line, of one digit 0 to 7, is one.
    void ThingsThatAreNotPrefixesStayInTheText_data() {
        QTest::addColumn<QString>("line");
        QTest::newRow("digit 8") << "<8>text";
        QTest::newRow("two digits") << "<12>text";
        QTest::newRow("not at the start") << "x <3>text";
        QTest::newRow("a letter") << "<a>text";
        QTest::newRow("open") << "<3 text";
    }

    void ThingsThatAreNotPrefixesStayInTheText() {
        QFETCH(QString, line);
        QVERIFY(StartWithFixture());

        QVERIFY(WriteRaw((line + "\n").toUtf8()));

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord("I", line), TIMEOUT_MS);
    }

    void DebugIsLoggedOnlyWhenTheRulesAskForIt() {
        QVERIFY(StartWithFixture());

        // One write: the second line is the barrier of the first.
        QVERIFY(WriteRaw("<7>a debug line\n<6>after it\n"));

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord("I", "after it"), TIMEOUT_MS);
        QVERIFY(!HasRecord("D", "a debug line"));
    }

    void DebugLinesAreDebugRecordsWithTheRule() {
        qputenv("QT_LOGGING_RULES", "roost.plugin.fixture.debug=true");
        QVERIFY(StartWithFixture());

        QVERIFY(WriteRaw("<7>a debug line\n"));

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord("D", "a debug line"), TIMEOUT_MS);
    }

    void SeveralLinesInOneWriteAreSeveralRecordsInOrder() {
        QVERIFY(StartWithFixture());

        QVERIFY(WriteRaw("<4>first\n<3>second\nthird\n<6>fourth\n"));

        QTRY_COMPARE_WITH_TIMEOUT(Records().size(), 4, TIMEOUT_MS);
        const QList<Record> records = Records();
        QCOMPARE(records[0].Level, "W");
        QCOMPARE(records[0].Text, "first");
        QCOMPARE(records[1].Level, "C");
        QCOMPARE(records[1].Text, "second");
        QCOMPARE(records[2].Level, "I");
        QCOMPARE(records[2].Text, "third");
        QCOMPARE(records[3].Level, "I");
        QCOMPARE(records[3].Text, "fourth");
    }

    void ALineInTwoWritesIsOneRecord() {
        QVERIFY(StartWithFixture());

        QVERIFY(WriteRaw("<4>half of "));
        QVERIFY(WriteRaw("a line\n"));

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord("W", "half of a line"), TIMEOUT_MS);
        QCOMPARE(Records().size(), 1);
    }

    void ACarriageReturnBeforeTheNewlineIsNotPartOfTheText() {
        QVERIFY(StartWithFixture());

        QVERIFY(WriteRaw("<4>windows line\r\n"));

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord("W", "windows line"), TIMEOUT_MS);
    }

    void ABlankLineIsNoRecord() {
        QVERIFY(StartWithFixture());

        QVERIFY(WriteRaw("\n  \r\n<3>\n<4>marker\n"));

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord("W", "marker"), TIMEOUT_MS);
        QCOMPARE(Records().size(), 1);
    }

    void ALastLineWithoutANewlineIsKeptWhenTheBackendExits() {
        QVERIFY(StartWithFixture());

        // The process exits at once after writing, and roostd sees its end.
        // The call fails with the backend; the result is not what is checked.
        Call("commands.run",
             {{"command", "fixture.stderrExit"}, {"args", "<4>last words"}});

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord("W", "last words"), TIMEOUT_MS);
        QCOMPARE(CountOf(Records(), "last words"), 1);
    }

    void ALastLineWithoutANewlineIsKeptWhenRoostdStopsTheBackend() {
        QVERIFY(StartWithFixture());
        QVERIFY(Call("commands.run", {{"command", "fixture.stderrAtClose"},
                                      {"args", "<3>said on the way out"}}));
        Client_.reset();

        // roostd closes the stdin of the backend, which writes and exits.
        QVERIFY(Daemon_->Stop());

        QVERIFY(HasRecord("C", "said on the way out"));
    }

    void AFloodIsLimitedAndTheDroppedLinesAreToldOnce() {
        QVERIFY(StartWithFixture());
        constexpr int lines = 5000;

        QVERIFY(
            Call("commands.run", {{"command", "fixture.stderrLines"},
                                  {"args", QJsonObject{{"line", "<4>flooding"},
                                                       {"count", lines}}}}));

        // The drop record comes when the window of the limit ends.
        const QRegularExpression dropped(
            QStringLiteral(
                R"(^(\d+) lines dropped: more than %1 lines in %2 ms)")
                .arg(BackendStderr::MAX_LINES_PER_WINDOW)
                .arg(BackendStderr::WINDOW.count()));
        auto droppedTotal = [&] {
            int total = 0;
            for (const Record& record : Records()) {
                const auto match = dropped.match(record.Text);
                total += match.hasMatch() ? match.captured(1).toInt() : 0;
            }
            return total;
        };
        // Every line is a record or counted as dropped. A slow machine may
        // split the burst into two windows, and then two records tell it.
        QTRY_COMPARE_WITH_TIMEOUT(
            CountOf(Records(), "flooding") + droppedTotal(), lines, TIMEOUT_MS);
        const int written = CountOf(Records(), "flooding");
        QVERIFY2(droppedTotal() > 0, qPrintable(QString::number(written)));
        QVERIFY2(written >= BackendStderr::MAX_LINES_PER_WINDOW,
                 qPrintable(QString::number(written)));
        // The drop record is a warning of the plugin, and one for the flood.
        for (const Record& record : Records()) {
            if (dropped.match(record.Text).hasMatch()) {
                QCOMPARE(record.Level, "W");
            }
        }
    }

    // The lines the category does not log (debug, by default) are no records:
    // they neither open the window nor count against its limit, so a warning
    // that follows a flood of them is written and nothing is told dropped.
    void LinesThatAreNoRecordDoNotUseTheWindow() {
        QVERIFY(StartWithFixture());
        const Counts before = ReadCounts();
        const int lines = BackendStderr::MAX_LINES_PER_WINDOW + 100;

        QVERIFY(Call(
            "commands.run",
            {{"command", "fixture.stderrLines"},
             {"args", QJsonObject{{"line", "<7>noise"}, {"count", lines}}}}));
        QVERIFY(WriteRaw("<4>real warning\n"));

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord("W", "real warning"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ReadCounts(),
                                  (Counts{before.Warnings + 1, before.Errors}),
                                  TIMEOUT_MS);
        // The end of the backend tells what it dropped, if anything: the
        // barrier for "nothing was dropped".
        Client_.reset();
        QVERIFY(Daemon_->Stop());
        QVERIFY(!LogContent().contains(" lines dropped"));
        QVERIFY(!HasRecord("D", "noise"));
    }

    void ALineAfterTheWindowOfAFloodIsWrittenAgain() {
        QVERIFY(StartWithFixture());
        QVERIFY(Call(
            "commands.run",
            {{"command", "fixture.stderrLines"},
             {"args", QJsonObject{{"line", "<6>flooding"}, {"count", 1000}}}}));
        QTRY_VERIFY_WITH_TIMEOUT(
            LogContent().contains(" lines dropped: more than "), TIMEOUT_MS);

        QVERIFY(WriteRaw("<4>after the flood\n"));

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord("W", "after the flood"), TIMEOUT_MS);
    }

    void ALineOverTheLimitIsCut() {
        QVERIFY(StartWithFixture());
        constexpr int limit = BackendStderr::MAX_LINE_BYTES;

        QVERIFY(Call("commands.run",
                     {{"command", "fixture.stderrBig"},
                      {"args", QJsonObject{{"prefix", "<3>"},
                                           {"bytes", limit + 6000}}}}));

        QTRY_COMPARE_WITH_TIMEOUT(Records().size(), 1, TIMEOUT_MS);
        const Record record = Records().first();
        QCOMPARE(record.Level, "C");
        // The limit counts the bytes of the line with its prefix.
        const QString mark = BackendStderr::CUT_MARK;
        QCOMPARE(record.Text.size(), limit - 3 + mark.size());
        QVERIFY(record.Text.endsWith(mark));
        QVERIFY(record.Text.startsWith("xxxx"));
    }

    void ALineOfExactlyTheLimitIsNotCut() {
        QVERIFY(StartWithFixture());
        constexpr int limit = BackendStderr::MAX_LINE_BYTES;

        QVERIFY(Call(
            "commands.run",
            {{"command", "fixture.stderrBig"},
             {"args", QJsonObject{{"prefix", "<3>"}, {"bytes", limit - 3}}}}));

        QTRY_COMPARE_WITH_TIMEOUT(Records().size(), 1, TIMEOUT_MS);
        QCOMPARE(Records().first().Text.size(), limit - 3);
        QVERIFY(!Records().first().Text.contains("cut"));
    }

    // A line that does not end is cut where it passes the limit, and what
    // follows up to its newline is dropped, not kept as a line of its own.
    void TheRestOfACutLineIsDropped() {
        QVERIFY(StartWithFixture());
        constexpr int limit = BackendStderr::MAX_LINE_BYTES;

        QVERIFY(WriteRaw(("<4>" + QString(limit + 10, 'y')).toUtf8()));
        QTRY_COMPARE_WITH_TIMEOUT(Records().size(), 1, TIMEOUT_MS);
        QVERIFY(WriteRaw("the rest of it\n<6>next line\n"));

        QTRY_VERIFY_WITH_TIMEOUT(HasRecord("I", "next line"), TIMEOUT_MS);
        QCOMPARE(Records().size(), 2);
        QVERIFY(!LogContent().contains("the rest of it"));
        QCOMPARE(Records().first().Level, "W");
    }

    // The cut is at a character: a UTF-8 sequence that the limit falls in the
    // middle of goes whole, not as a replacement character.
    void ALineIsCutAtACharacterNotInsideOne() {
        QVERIFY(StartWithFixture());
        constexpr int limit = BackendStderr::MAX_LINE_BYTES;
        // "<4>" and these bytes are limit - 1; the next character, of two
        // bytes, would end one byte over.
        const QString text = QString(limit - 4, 'x') + QChar(0x00E9);

        QVERIFY(WriteRaw(("<4>" + text + "\n").toUtf8()));

        QTRY_COMPARE_WITH_TIMEOUT(Records().size(), 1, TIMEOUT_MS);
        const QString mark = BackendStderr::CUT_MARK;
        QCOMPARE(Records().first().Text, QString(limit - 4, 'x') + mark);
    }

    // Lines under the limit of lines, but with more bytes than the budget: the
    // text of the records stays in the budget, the rest is told dropped with
    // the limit that was hit.
    void TheBytesOfAWindowAreLimitedToo() {
        QVERIFY(StartWithFixture());
        constexpr int size = 8000;
        constexpr int budget = BackendStderr::MAX_BYTES_PER_WINDOW;
        constexpr int fit = budget / size;
        constexpr int lines = fit + 8;
        static_assert(lines < BackendStderr::MAX_LINES_PER_WINDOW);
        const qint64 sizeBefore = LogContent().size();

        QVERIFY(Call("commands.run",
                     {{"command", "fixture.stderrLines"},
                      {"args", QJsonObject{{"line", "<4>" + QString(size, 'b')},
                                           {"count", lines}}}}));

        const QString limit = QStringLiteral("%1 bytes").arg(budget);
        QTRY_COMPARE_WITH_TIMEOUT(DroppedTotal(limit), lines - fit, TIMEOUT_MS);
        QCOMPARE(CountOf(Records(), QString(size, 'b')), fit);
        // The file grew by the budget and the framing of the records.
        QVERIFY2(LogContent().size() - sizeBefore < budget + 4096,
                 qPrintable(QString::number(LogContent().size() - sizeBefore)));
    }

    // The flood ends with the process, within the window: what was dropped is
    // told at once, not lost with the window.
    void TheDroppedLinesAreToldWhenTheBackendExitsInTheWindow() {
        QVERIFY(StartWithFixture());
        const int lines = BackendStderr::MAX_LINES_PER_WINDOW + 100;
        QString flood;
        for (int i = 0; i < lines; ++i) {
            flood += QStringLiteral("<4>flooding\n");
        }

        // The call fails with the backend; the result is not what is checked.
        Call("commands.run",
             {{"command", "fixture.stderrExit"}, {"args", flood}});

        const QString limit =
            QStringLiteral("%1 lines").arg(BackendStderr::MAX_LINES_PER_WINDOW);
        QTRY_COMPARE_WITH_TIMEOUT(DroppedTotal(limit), 100, TIMEOUT_MS);
        QCOMPARE(CountOf(Records(), "flooding"),
                 BackendStderr::MAX_LINES_PER_WINDOW);
    }

    // The adapter of the claude plugin writes with qWarning: its message
    // pattern puts the "<4>" in front, and the record is a warning of the
    // plugin. The fake `claude` fails, and the real one is never run.
    void AWarningOfABuiltInQtBackendIsAWarningRecord() {
        const QTemporaryDir bin;
        QVERIFY(bin.isValid());
        QFile fake(bin.filePath("claude"));
        QVERIFY(fake.open(QIODevice::WriteOnly));
        QVERIFY(fake.write(
                    "#!/bin/sh\necho 'fake claude is out' >&2\nexit 1\n") > 0);
        QVERIFY(fake.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                                    QFile::ExeOwner));
        fake.close();
        qputenv("PATH", bin.path().toUtf8() + ':' + Path_);

        Daemon_ = std::make_unique<testing::RoostdProcess>();
        QVERIFY(Daemon_->IsValid());
        QVERIFY(AddPlugin("claudeqt", CLAUDE_ADAPTER_PATH));
        QVERIFY(StartDaemon());

        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (const Record& record : Records("claudeqt")) {
                    if (record.Level == "W" &&
                        record.Text.startsWith("claude-adapter: ")) {
                        return true;
                    }
                }
                return false;
            }(),
            TIMEOUT_MS);
        QVERIFY(ReadCounts().Warnings >= 1);
        QVERIFY(!LogContent().contains("<4>"));
    }
};

QTEST_MAIN(BackendStderrTest)
#include "backend_stderr_test.moc"
