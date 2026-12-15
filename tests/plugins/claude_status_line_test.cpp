// The status line of the chat without a process: the cut of the output of the
// command into rows of spans (ANSI SGR and OSC 8 kept, the rest dropped), the
// `statusLine` setting with its precedence and the trust of the workspace, and
// the JSON that the command reads.

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include "claude/backend/status_line.hpp"

using namespace roost::claude;

namespace {

QJsonObject Span(const QJsonArray& rows, int row, int span) {
    return rows.at(row).toArray().at(span).toObject();
}

}  // namespace

class ClaudeStatusLineTest : public QObject {
    Q_OBJECT

private:
    void Write(const QString& relative, const QJsonObject& object) {
        const QString path = Dir_->filePath(relative);
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QJsonDocument(object).toJson());
    }
    static QJsonObject StatusLine(const QString& command) {
        return {{"statusLine",
                 QJsonObject{{"type", "command"}, {"command", command}}}};
    }
    void Trust(const QString& cwd, bool accepted) {
        Write("claude.json",
              {{"projects",
                QJsonObject{{cwd, QJsonObject{{"hasTrustDialogAccepted",
                                               accepted}}}}}});
    }
    StatusLineFiles Files() const {
        return {.UserSettings = Dir_->filePath("user/settings.json"),
                .ClaudeJson = Dir_->filePath("claude.json")};
    }
    QString Project() const { return Dir_->filePath("work/project"); }

private slots:
    void init() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
    }

    void ColoursAndStylesAreKept() {
        const QJsonArray rows = ParseStatusLineOutput(
            "plain \033[1;31mbold red\033[0m \033[2;3;4mdim\033[22;23;24m "
            "\033[92mhigh\033[39m \033[38;5;196mc256\033[0m "
            "\033[38;2;1;2;255mrgb\033[0m\n");
        QCOMPARE(rows.size(), 1);
        const QJsonArray spans = rows.at(0).toArray();
        QCOMPARE(Span(rows, 0, 0).value("t").toString(), "plain ");
        QVERIFY(!Span(rows, 0, 0).contains("fg"));
        const QJsonObject red = Span(rows, 0, 1);
        QCOMPARE(red.value("t").toString(), "bold red");
        QCOMPARE(red.value("fg").toInt(-1), 1);
        QVERIFY(red.value("b").toBool());
        QVERIFY(!red.contains("u"));
        // The space after the reset has no style again.
        QVERIFY(!Span(rows, 0, 2).contains("fg"));
        QVERIFY(!Span(rows, 0, 2).contains("b"));
        const QJsonObject dim = Span(rows, 0, 3);
        QCOMPARE(dim.value("t").toString(), "dim");
        QVERIFY(dim.value("d").toBool() && dim.value("i").toBool() &&
                dim.value("u").toBool());
        // `22;23;24` turn them off.
        QVERIFY(!Span(rows, 0, 4).contains("d"));
        QCOMPARE(Span(rows, 0, 5).value("fg").toInt(-1), 10);
        QCOMPARE(Span(rows, 0, 7).value("fg").toString(), "#ff0000");
        QCOMPARE(Span(rows, 0, 9).value("fg").toString(), "#0102ff");
        Q_UNUSED(spans);
    }

    void BackgroundsAreDropped() {
        const QJsonArray rows =
            ParseStatusLineOutput("\033[41;37mon red\033[48;5;20m x\033[0m");
        QCOMPARE(Span(rows, 0, 0).value("t").toString(), "on red");
        QCOMPARE(Span(rows, 0, 0).value("fg").toInt(-1), 7);
        // `48;5;20` is read to its end: no `5` or `20` leaks as a style.
        QCOMPARE(Span(rows, 0, 1).value("t").toString(), " x");
        QCOMPARE(Span(rows, 0, 1).value("fg").toInt(-1), 7);
    }

    void LinksOfTheWebAreKeptWithBothTerminators() {
        const QJsonArray rows = ParseStatusLineOutput(
            "\033]8;;https://example.com/a?b=1\aone\033]8;;\a "
            "\033]8;id=7;http://example.com\033\\two\033]8;;\033\\ after");
        QCOMPARE(Span(rows, 0, 0).value("t").toString(), "one");
        QCOMPARE(Span(rows, 0, 0).value("href").toString(),
                 "https://example.com/a?b=1");
        QVERIFY(!Span(rows, 0, 1).contains("href"));
        QCOMPARE(Span(rows, 0, 2).value("t").toString(), "two");
        QCOMPARE(Span(rows, 0, 2).value("href").toString(),
                 "http://example.com");
        QCOMPARE(Span(rows, 0, 3).value("t").toString(), " after");
        QVERIFY(!Span(rows, 0, 3).contains("href"));
    }

    void ALinkThatIsNotWebKeepsItsTextOnly_data() {
        QTest::addColumn<QString>("uri");
        QTest::newRow("file") << "file:///etc/passwd";
        QTest::newRow("javascript") << "javascript:alert(1)";
        QTest::newRow("mailto") << "mailto:a@b.c";
        QTest::newRow("spaces") << "https://a b";
    }
    void ALinkThatIsNotWebKeepsItsTextOnly() {
        QFETCH(QString, uri);
        const QJsonArray rows = ParseStatusLineOutput(
            ("\033]8;;" + uri + "\atext\033]8;;\a").toUtf8());
        QCOMPARE(rows.size(), 1);
        QCOMPARE(Span(rows, 0, 0).value("t").toString(), "text");
        QVERIFY(!Span(rows, 0, 0).contains("href"));
    }

    void OtherControlSequencesAreDropped() {
        // Clear screen, cursor home, a title, a charset switch, a DCS string,
        // carriage returns, bell, backspace, bidi override.
        const QJsonArray rows = ParseStatusLineOutput(
            "\033[2J\033[Hab\033]0;title\acd\033(Bef\033P1;2|data\033\\g\r"
            "\a\bh\xe2\x80\xae"
            "i\033[?25l\n");
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.at(0).toArray().size(), 1);
        QCOMPARE(Span(rows, 0, 0).value("t").toString(), "abcdefghi");
    }

    void RowsAreLinesAndTrailingEmptyOnesGo() {
        const QJsonArray rows =
            ParseStatusLineOutput("first\n\nthird\tx\n\n\n");
        QCOMPARE(rows.size(), 3);
        QCOMPARE(Span(rows, 0, 0).value("t").toString(), "first");
        QVERIFY(rows.at(1).toArray().isEmpty());
        QCOMPARE(Span(rows, 2, 0).value("t").toString(), "third    x");
        QVERIFY(ParseStatusLineOutput("\n\n").isEmpty());
        QVERIFY(ParseStatusLineOutput("").isEmpty());
    }

    void TheNumberOfRowsIsCapped() {
        QByteArray many;
        for (int i = 0; i < 100; ++i) {
            many += "row\n";
        }
        QCOMPARE(ParseStatusLineOutput(many).size(), MAX_STATUS_ROWS);
    }

    void AnUnfinishedSequenceAtTheEndIsNoText() {
        QCOMPARE(ParseStatusLineOutput("a\033").size(), 1);
        QCOMPARE(
            Span(ParseStatusLineOutput("a\033[3"), 0, 0).value("t").toString(),
            "a");
        QCOMPARE(Span(ParseStatusLineOutput("a\033]8;;https://x"), 0, 0)
                     .value("t")
                     .toString(),
                 "a");
    }

    void ThePrecedenceIsLocalThenProjectThenUser() {
        Write("user/settings.json", StatusLine("user"));
        Trust(Project(), true);
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "user");
        Write("work/project/.claude/settings.json", StatusLine("project"));
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "project");
        Write("work/project/.claude/settings.local.json", StatusLine("local"));
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "local");
    }

    void PaddingAndTheRefreshIntervalAreRead() {
        Write("user/settings.json",
              {{"statusLine", QJsonObject{{"type", "command"},
                                          {"command", "x"},
                                          {"padding", 2},
                                          {"refreshInterval", 5}}}});
        const auto setting = ReadStatusLineSetting(Files(), Project());
        QVERIFY(setting);
        QCOMPARE(setting->Padding, 2);
        QCOMPARE(setting->RefreshSeconds, 5);
    }

    void NoSettingOrNoCommandIsNoStatusLine() {
        QVERIFY(!ReadStatusLineSetting(Files(), Project()));
        Write("user/settings.json",
              {{"statusLine", QJsonObject{{"type", "text"}}}});
        QVERIFY(!ReadStatusLineSetting(Files(), Project()));
        Write("user/settings.json",
              {{"statusLine", QJsonObject{{"type", "command"}}}});
        QVERIFY(!ReadStatusLineSetting(Files(), Project()));
    }

    void AProjectCommandNeedsATrustedWorkspace() {
        Write("user/settings.json", StatusLine("user"));
        Write("work/project/.claude/settings.json", StatusLine("project"));
        Write("work/project/.claude/settings.local.json", StatusLine("local"));
        // No `~/.claude.json`: nothing is trusted, the user's command stands.
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "user");
        Trust(Project(), false);
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "user");
        Trust(Project(), true);
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "local");
    }

    void TrustOfAParentCounts() {
        Trust(Dir_->filePath("work"), true);
        QVERIFY(IsTrusted(Files().ClaudeJson, Project()));
        QVERIFY(!IsTrusted(Files().ClaudeJson, Dir_->filePath("other")));
        QVERIFY(!IsTrusted(Files().ClaudeJson, ""));
    }

    void TheJsonHasWhatRoostKnowsAndNothingMore() {
        StatusLineSession session;
        session.SessionId = "sid";
        session.SessionName = "my name";
        session.TranscriptPath = "/t/sid.jsonl";
        session.Cwd = "/work/p";
        session.ModelId = "claude-opus-5-5-20260101";
        session.Usage = TokenUsage{
            .Input = 6, .Output = 7, .CacheCreation = 1000, .CacheRead = 19000};
        const QJsonObject json =
            QJsonDocument::fromJson(StatusLineJson(session)).object();
        QCOMPARE(json.value("session_id").toString(), "sid");
        QCOMPARE(json.value("session_name").toString(), "my name");
        QCOMPARE(json.value("transcript_path").toString(), "/t/sid.jsonl");
        QCOMPARE(json.value("cwd").toString(), "/work/p");
        const QJsonObject workspace = json.value("workspace").toObject();
        QCOMPARE(workspace.value("current_dir").toString(), "/work/p");
        QCOMPARE(workspace.value("project_dir").toString(), "/work/p");
        const QJsonObject model = json.value("model").toObject();
        QCOMPARE(model.value("id").toString(), "claude-opus-5-5-20260101");
        QCOMPARE(model.value("display_name").toString(), "Opus 5.5");
        const QJsonObject context = json.value("context_window").toObject();
        QCOMPARE(context.value("total_input_tokens").toInt(), 20006);
        QCOMPARE(context.value("total_output_tokens").toInt(), 7);
        QCOMPARE(context.value("used_percentage").toInt(), 10);
        QCOMPARE(context.value("current_usage")
                     .toObject()
                     .value("cache_read_input_tokens")
                     .toInt(),
                 19000);
        // What roost does not know is absent, not zero.
        QVERIFY(!json.contains("cost"));
        QVERIFY(!json.contains("rate_limits"));
        QVERIFY(!json.contains("version"));
    }

    void NoUsageNoModelNoName() {
        StatusLineSession session;
        session.SessionId = "sid";
        session.Cwd = "/w";
        const QJsonObject json =
            QJsonDocument::fromJson(StatusLineJson(session)).object();
        QVERIFY(!json.contains("context_window"));
        QVERIFY(!json.contains("model"));
        QVERIFY(!json.contains("session_name"));
    }

private:
    std::unique_ptr<QTemporaryDir> Dir_;
};

QTEST_GUILESS_MAIN(ClaudeStatusLineTest)
#include "claude_status_line_test.moc"
