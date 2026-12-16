// The status line of the chat without a process: the cut of the output of the
// command into rows of spans (ANSI SGR and OSC 8 kept, the rest dropped), the
// `statusLine` setting with its precedence and the trust of the workspace, and
// the JSON that the command reads.

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "claude/backend/quota_status.hpp"
#include "claude/backend/status_line.hpp"

constexpr int TIMEOUT_MS = 10000;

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
        return {
            .UserSettings = Dir_->filePath("user/settings.json"),
            .ClaudeJson = Dir_->filePath("claude.json"),
            .ManagedSettings = Dir_->filePath("managed/managed-settings.json")};
    }
    QString Project() const { return Dir_->filePath("work/project"); }
    void WriteText(const QString& relative, const QString& text) {
        const QString path = Dir_->filePath(relative);
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(text.toUtf8());
    }
    // `<relative>/.git` of a repository, and a linked worktree of it.
    void MakeRepository(const QString& relative) {
        QVERIFY(QDir().mkpath(Dir_->filePath(relative + "/.git")));
    }
    void MakeWorktree(const QString& main, const QString& relative) {
        WriteText(main + "/.git/worktrees/wt/commondir", "../..\n");
        WriteText(
            relative + "/.git",
            "gitdir: " + Dir_->filePath(main + "/.git/worktrees/wt") + "\n");
    }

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
        Trust(Project(), true);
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
        Trust(Project(), true);
        QVERIFY(!ReadStatusLineSetting(Files(), Project()));
        Write("user/settings.json",
              {{"statusLine", QJsonObject{{"type", "text"}}}});
        QVERIFY(!ReadStatusLineSetting(Files(), Project()));
        Write("user/settings.json",
              {{"statusLine", QJsonObject{{"type", "command"}}}});
        QVERIFY(!ReadStatusLineSetting(Files(), Project()));
    }

    // Claude Code turns the status line off in a folder it does not trust:
    // the user's command and the managed one too.
    void NoStatusLineInAnUntrustedWorkspace() {
        Write("user/settings.json", StatusLine("user"));
        Write("work/project/.claude/settings.local.json", StatusLine("local"));
        // No `~/.claude.json`: nothing is trusted.
        QVERIFY(!ReadStatusLineSetting(Files(), Project()));
        Trust(Project(), false);
        QVERIFY(!ReadStatusLineSetting(Files(), Project()));
        Write("managed/managed-settings.json", StatusLine("managed"));
        QVERIFY(!ReadStatusLineSetting(Files(), Project()));
        Trust(Project(), true);
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "managed");
    }

    // Only the managed settings are read under `allowManagedHooksOnly`.
    void AllowManagedHooksOnlyNarrowsTheStatusLineToTheManagedSettings() {
        Trust(Project(), true);
        Write("user/settings.json", StatusLine("user"));
        Write("work/project/.claude/settings.local.json", StatusLine("local"));
        Write("managed/managed-settings.json",
              {{"allowManagedHooksOnly", true}});
        QVERIFY(!ReadStatusLineSetting(Files(), Project()));
        QJsonObject managed = StatusLine("managed");
        managed.insert("allowManagedHooksOnly", true);
        Write("managed/managed-settings.json", managed);
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "managed");
        // The key of a drop-in counts as well.
        Write("managed/managed-settings.json", {});
        Write("managed/managed-settings.d/10-a.json",
              {{"allowManagedHooksOnly", true}});
        QVERIFY(!ReadStatusLineSetting(Files(), Project()));
        // `false`, or the key out of the managed settings: nothing narrows.
        Write("managed/managed-settings.d/10-a.json",
              {{"allowManagedHooksOnly", false}});
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "local");
        QFile::remove(Dir_->filePath("managed/managed-settings.d/10-a.json"));
        Write("user/settings.json",
              {{"statusLine", StatusLine("user").value("statusLine")},
               {"allowManagedHooksOnly", true}});
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "local");
    }

    // A statusLine that is split over the drop-ins is one object.
    void TheDropInsOfTheManagedSettingsMergeNestedBlocks() {
        Trust(Project(), true);
        Write("managed/managed-settings.json",
              {{"statusLine",
                QJsonObject{{"type", "command"}, {"command", "managed"}}}});
        Write("managed/managed-settings.d/10-a.json",
              {{"statusLine", QJsonObject{{"padding", 3}}}});
        const auto setting = ReadStatusLineSetting(Files(), Project());
        QVERIFY(setting);
        QCOMPARE(setting->Command, "managed");
        QCOMPARE(setting->Padding, 3);
        // A later file replaces a value of an earlier one.
        Write("managed/managed-settings.d/20-b.json",
              {{"statusLine", QJsonObject{{"command", "b"}}}});
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "b");
    }

    void TrustOfAParentCounts() {
        Trust(Dir_->filePath("work"), true);
        QVERIFY(IsTrusted(Files().ClaudeJson, Project()));
        QVERIFY(!IsTrusted(Files().ClaudeJson, Dir_->filePath("other")));
        QVERIFY(!IsTrusted(Files().ClaudeJson, ""));
    }

    void TheTrustOfAParentDoesNotReachANestedRepository() {
        Write("user/settings.json", StatusLine("user"));
        Trust(Dir_->filePath("src"), true);
        const QString evil = Dir_->filePath("src/evil");
        Write("src/evil/.claude/settings.json", StatusLine("project"));
        // A parent that is no repository: its trust reaches a folder of it.
        QVERIFY(IsTrusted(Files().ClaudeJson, evil));
        QCOMPARE(ReadStatusLineSetting(Files(), evil)->Command, "project");
        // A clone of its own: the trust of the parent does not reach it.
        MakeRepository("src/evil");
        QVERIFY(!IsTrusted(Files().ClaudeJson, evil));
        QVERIFY(!IsTrusted(Files().ClaudeJson, evil + "/deep/er"));
        QVERIFY(!ReadStatusLineSetting(Files(), evil));
        // Its own root is.
        Trust(evil, true);
        QVERIFY(IsTrusted(Files().ClaudeJson, evil + "/deep/er"));
        QCOMPARE(ReadStatusLineSetting(Files(), evil)->Command, "project");
    }

    void ASubmoduleIsItsOwnRoot() {
        MakeRepository("work/project");
        WriteText("work/project/sub/.git", "gitdir: ../.git/modules/sub\n");
        Trust(Project(), true);
        QVERIFY(IsTrusted(Files().ClaudeJson, Project() + "/deep"));
        QVERIFY(!IsTrusted(Files().ClaudeJson, Project() + "/sub"));
        QCOMPARE(FindProjectRoot(Project() + "/sub/x").Path,
                 Project() + "/sub");
    }

    // The settings of a folder inside a repository: the shared file of the
    // folder Claude Code started in, the local file at the root of the
    // repository (where it keeps it), the trust of the root.
    void ASubdirectoryReadsItsSharedFileAndTheLocalFileOfTheRoot() {
        MakeRepository("work/project");
        Trust(Project(), true);
        const QString sub = Project() + "/pkg/a";
        Write("work/project/pkg/a/.claude/settings.json", StatusLine("shared"));
        QCOMPARE(ReadStatusLineSetting(Files(), sub)->Command, "shared");
        Write("work/project/.claude/settings.local.json", StatusLine("root"));
        QCOMPARE(ReadStatusLineSetting(Files(), sub)->Command, "root");
        // The file an older version left in the folder: the root's wins.
        Write("work/project/pkg/a/.claude/settings.local.json",
              StatusLine("old"));
        QCOMPARE(ReadStatusLineSetting(Files(), sub)->Command, "root");
        QVERIFY(QFile::remove(Project() + "/.claude/settings.local.json"));
        QCOMPARE(ReadStatusLineSetting(Files(), sub)->Command, "old");
        // The shared file of the root is not that of the folder.
        Write("work/project/.claude/settings.json", StatusLine("rootshared"));
        QVERIFY(QFile::remove(sub + "/.claude/settings.local.json"));
        QVERIFY(QFile::remove(sub + "/.claude/settings.json"));
        QVERIFY(!ReadStatusLineSetting(Files(), sub));
    }

    // A linked worktree outside the tree of the repository: trusted by the
    // root of the main checkout, whose local file it reads.
    void AWorktreeIsKeyedByTheMainCheckout() {
        MakeRepository("main");
        MakeWorktree("main", "elsewhere/wt");
        const QString wt = Dir_->filePath("elsewhere/wt");
        QCOMPARE(FindProjectRoot(wt + "/pkg").Path, Dir_->filePath("main"));
        QVERIFY(FindProjectRoot(wt).InGit);
        Write("elsewhere/wt/.claude/settings.json", StatusLine("project"));
        Write("user/settings.json", StatusLine("user"));
        QVERIFY(!ReadStatusLineSetting(Files(), wt));
        Trust(wt, true);
        // The trust of the worktree folder itself is not the one of Claude
        // Code, which keys it by the main checkout.
        QVERIFY(!ReadStatusLineSetting(Files(), wt));
        Trust(Dir_->filePath("main"), true);
        QVERIFY(IsTrusted(Files().ClaudeJson, wt));
        QCOMPARE(ReadStatusLineSetting(Files(), wt)->Command, "project");
        Write("main/.claude/settings.local.json", StatusLine("local"));
        QCOMPARE(ReadStatusLineSetting(Files(), wt)->Command, "local");
    }

    void TheManagedSettingsStandAboveAll() {
        Trust(Project(), true);
        Write("user/settings.json", StatusLine("user"));
        Write("work/project/.claude/settings.local.json", StatusLine("local"));
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "local");
        Write("managed/managed-settings.json", StatusLine("managed"));
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "managed");
        // A drop-in wins a key of the file, and the last of them its elder.
        Write("managed/managed-settings.d/10-a.json", StatusLine("a"));
        Write("managed/managed-settings.d/20-b.json", StatusLine("b"));
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "b");
    }

    void DisableAllHooksTurnsTheStatusLineOffButAManagedOne_data() {
        QTest::addColumn<QString>("where");
        QTest::addColumn<bool>("managedLine");
        QTest::addColumn<bool>("expected");
        QTest::newRow("user") << "user" << false << false;
        QTest::newRow("project") << "project" << false << false;
        QTest::newRow("local") << "local" << false << false;
        QTest::newRow("user, managed line stands") << "user" << true << true;
        QTest::newRow("managed, managed line goes too")
            << "managed" << true << false;
        QTest::newRow("managed, user line") << "managed" << false << false;
        QTest::newRow("nowhere") << "" << false << true;
    }
    void DisableAllHooksTurnsTheStatusLineOffButAManagedOne() {
        QFETCH(QString, where);
        QFETCH(bool, managedLine);
        QFETCH(bool, expected);
        Trust(Project(), true);
        Write("user/settings.json", StatusLine("user"));
        const QString path =
            where == "managed"   ? "managed/managed-settings.json"
            : where == "project" ? "work/project/.claude/settings.json"
            : where == "local"   ? "work/project/.claude/settings.local.json"
                                 : "user/settings.json";
        QJsonObject object =
            where == "user" ? StatusLine("user") : QJsonObject{};
        if (managedLine && where == "managed") {
            object = StatusLine("managed");
        }
        if (!where.isEmpty()) {
            object.insert("disableAllHooks", true);
            Write(path, object);
        }
        if (managedLine && where != "managed") {
            Write("managed/managed-settings.json", StatusLine("managed"));
        }
        const auto setting = ReadStatusLineSetting(Files(), Project());
        QCOMPARE(bool(setting), expected);
        if (expected && managedLine) {
            QCOMPARE(setting->Command, "managed");
        }
    }

    // `false` in a higher file is the value of the key.
    void ADisableAllHooksFalseAboveTrueKeepsTheStatusLine() {
        Trust(Project(), true);
        Write("user/settings.json",
              {{"statusLine", StatusLine("u").value("statusLine")},
               {"disableAllHooks", true}});
        QVERIFY(!ReadStatusLineSetting(Files(), Project()));
        Write("work/project/.claude/settings.local.json",
              {{"disableAllHooks", false}});
        QCOMPARE(ReadStatusLineSetting(Files(), Project())->Command, "u");
    }

    // A build in the folder of the project makes a hundred events of its
    // directory; the settings are read for the change of a settings file, once
    // for all of them, and not for a file that is no settings file.
    void ManyFilesInTheProjectAreOneReadOfTheSettings() {
        Trust(Project(), true);
        Write("user/settings.json", StatusLine("echo user"));
        QVERIFY(QDir().mkpath(Project()));
        roost::claude::StatusLine line(Files(), std::chrono::milliseconds(50),
                                       std::chrono::milliseconds(10'000));
        QSignalSpy changed(&line, &roost::claude::StatusLine::Changed);
        StatusLineSession session;
        session.SessionId = "sid";
        session.Cwd = Project();
        line.SetSession(session);
        QCOMPARE(line.SettingReads(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!line.Output().isEmpty(), TIMEOUT_MS);
        for (int n = 0; n < 40; ++n) {
            WriteText(QString("work/project/build/%1.o").arg(n), "x");
            WriteText(QString("work/project/%1.tmp").arg(n), "x");
        }
        // The barrier: a settings file, which the batch of the events covers.
        Write("work/project/.claude/settings.local.json",
              StatusLine("echo local"));
        QTRY_VERIFY_WITH_TIMEOUT(
            line.Output().value("rows").toArray().size() == 1 &&
                Span(line.Output().value("rows").toArray(), 0, 0)
                        .value("t")
                        .toString() == "local",
            TIMEOUT_MS);
        QCOMPARE(line.SettingReads(), 2);
    }

    // Events that never stop (a build in the folder) do not postpone the
    // read of the settings: the pause is started by the first of them.
    void EventsThatKeepComingDoNotPostponeTheReadOfTheSettings() {
        Trust(Project(), true);
        Write("user/settings.json", StatusLine("echo user"));
        QVERIFY(QDir().mkpath(Project()));
        roost::claude::StatusLine line(Files(), std::chrono::milliseconds(1000),
                                       std::chrono::milliseconds(10'000));
        StatusLineSession session;
        session.SessionId = "sid";
        session.Cwd = Project();
        line.SetSession(session);
        QTRY_VERIFY_WITH_TIMEOUT(!line.Output().isEmpty(), TIMEOUT_MS);
        Write("work/project/.claude/settings.local.json",
              StatusLine("echo local"));
        const auto shown = [&] {
            const QJsonArray rows = line.Output().value("rows").toArray();
            return rows.size() == 1 && Span(rows, 0, 0).value("t") == "local";
        };
        // A file is made well within the pause, over and over, until the
        // settings are read: a short wait between the attempts, one deadline.
        QElapsedTimer deadline;
        deadline.start();
        for (int n = 0; !shown() && !deadline.hasExpired(TIMEOUT_MS); ++n) {
            WriteText(QString("work/project/%1.o").arg(n), "x");
            QTest::qWait(20);
        }
        QVERIFY(shown());
    }

    // The shape of the doc: percentage 0-100 and epoch seconds, per window.
    void TheLimitsAreRateLimitsOfTheDoc() {
        StatusLineSession session;
        session.SessionId = "sid";
        QVERIFY(!QJsonDocument::fromJson(StatusLineJson(session))
                     .object()
                     .contains("rate_limits"));
        session.Limits.FiveHour = RateLimitWindow{23.5, 1738425600};
        QJsonObject limits = QJsonDocument::fromJson(StatusLineJson(session))
                                 .object()
                                 .value("rate_limits")
                                 .toObject();
        QCOMPARE(limits.value("five_hour").toObject().value("used_percentage"),
                 23.5);
        QCOMPARE(limits.value("five_hour").toObject().value("resets_at"),
                 1738425600);
        // A window is absent on its own.
        QVERIFY(!limits.contains("seven_day"));
        session.Limits.SevenDay = RateLimitWindow{41.2, 1738857600};
        limits = QJsonDocument::fromJson(StatusLineJson(session))
                     .object()
                     .value("rate_limits")
                     .toObject();
        QCOMPARE(limits.value("seven_day").toObject().value("resets_at"),
                 1738857600);
    }

    void TheQuotaAnswerGivesTheWindowsOfThePlanPoolOnly() {
        const auto meter = [](const char* id, double percent,
                              const QString& resets) {
            return QJsonObject{{"meterId", id},
                               {"usedPercent", percent},
                               {"resetsAt", resets}};
        };
        const QJsonObject status{
            {"pools",
             QJsonArray{
                 QJsonObject{
                     {"poolId", "plan"},
                     {"meters",
                      QJsonArray{
                          meter("five_hour", 23.5, "2030-01-01T05:00:00.000Z"),
                          meter("seven_day", 41.2, "2030-01-07T00:00:00Z"),
                          meter("seven_day_sonnet", 5,
                                "2030-01-07T00:00:00Z")}}},
                 QJsonObject{{"poolId", "seven_day_opus"},
                             {"meters", QJsonArray{meter("seven_day", 99,
                                                         "2030-01-01T00:00:00."
                                                         "000Z")}}},
                 QJsonObject{{"poolId", "extra_usage"}}}}};
        const RateLimits limits = ParseQuotaStatus(status, 1'800'000'000);
        QVERIFY(limits.FiveHour);
        QCOMPARE(limits.FiveHour->UsedPercentage, 23.5);
        // 2030-01-01T05:00:00Z
        QCOMPARE(limits.FiveHour->ResetsAt, 1'893'474'000);
        QVERIFY(limits.SevenDay);
        QCOMPARE(limits.SevenDay->UsedPercentage, 41.2);
        QCOMPARE(limits.SevenDay->ResetsAt, 1'893'974'400);
    }

    // The wait after a failure of the limits doubles from the poll up to the
    // maximum, and does not overflow.
    void TheWaitAfterFailuresDoublesUpToTheMaximum() {
        using std::chrono::milliseconds;
        const auto wait = [](int failures) {
            return QuotaBackoff(milliseconds(90), milliseconds(1000), failures)
                .count();
        };
        QCOMPARE(wait(0), 90);
        QCOMPARE(wait(1), 180);
        QCOMPARE(wait(2), 360);
        QCOMPARE(wait(3), 720);
        QCOMPARE(wait(4), 1000);
        QCOMPARE(wait(1000), 1000);
    }

    void AnAnswerWithNoDataOrWrongTypesGivesNoLimits() {
        QVERIFY(ParseQuotaStatus({}, 0).Empty());
        QVERIFY(ParseQuotaStatus({{"pools", QJsonArray{}}}, 0).Empty());
        // A number as the time, a string as the percentage, no time at all,
        // a time that has passed.
        const auto plan = [](const QJsonObject& meter) {
            return QJsonObject{{"pools", QJsonArray{QJsonObject{
                                             {"poolId", "plan"},
                                             {"meters", QJsonArray{meter}}}}}};
        };
        QVERIFY(ParseQuotaStatus(plan({{"meterId", "five_hour"},
                                       {"usedPercent", 1},
                                       {"resetsAt", 5}}),
                                 0)
                    .Empty());
        QVERIFY(ParseQuotaStatus(plan({{"meterId", "five_hour"},
                                       {"usedPercent", "1"},
                                       {"resetsAt", "2030-01-01T00:00:00Z"}}),
                                 0)
                    .Empty());
        QVERIFY(ParseQuotaStatus(
                    plan({{"meterId", "five_hour"}, {"usedPercent", 1}}), 0)
                    .Empty());
        QVERIFY(ParseQuotaStatus(plan({{"meterId", "five_hour"},
                                       {"usedPercent", 1},
                                       {"resetsAt", "2030-01-01T00:00:00Z"}}),
                                 1'893'456'001)
                    .Empty());
        // Over 100 is cut to the doc's range.
        const RateLimits over =
            ParseQuotaStatus(plan({{"meterId", "five_hour"},
                                   {"usedPercent", 140},
                                   {"resetsAt", "2030-01-01T00:00:00Z"}}),
                             0);
        QCOMPARE(over.FiveHour->UsedPercentage, 100.0);
        // A window drops out once its time passes.
        RateLimits live = over;
        QVERIFY(!live.Live(1'893'456'000 - 1).Empty());
        QVERIFY(live.Live(1'893'456'000).Empty());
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
        QVERIFY(workspace.value("added_dirs").isArray());
        QVERIFY(workspace.value("added_dirs").toArray().isEmpty());
        const QJsonObject model = json.value("model").toObject();
        QCOMPARE(model.value("id").toString(), "claude-opus-5-5-20260101");
        QCOMPARE(model.value("display_name").toString(), "Opus 5.5");
        const QJsonObject context = json.value("context_window").toObject();
        QCOMPARE(context.value("total_input_tokens").toInt(), 20006);
        QCOMPARE(context.value("total_output_tokens").toInt(), 7);
        QCOMPARE(context.value("used_percentage").toInt(), 5);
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

    // The transcript names the model without `[1m]`: 342k tokens in the
    // context cannot be in a window of 200k.
    void MoreThan200kTokensMakeTheWindow1M() {
        StatusLineSession session;
        session.ModelId = "claude-opus-5-5";
        session.Usage = TokenUsage{.Input = 2,
                                   .Output = 500,
                                   .CacheCreation = 2000,
                                   .CacheRead = 340000};
        const QJsonObject json =
            QJsonDocument::fromJson(StatusLineJson(session)).object();
        const QJsonObject context = json.value("context_window").toObject();
        QCOMPARE(context.value("context_window_size").toInt(), 1000000);
        QCOMPARE(context.value("used_percentage").toInt(), 85);
        QCOMPARE(context.value("remaining_percentage").toInt(), 15);
        // The threshold is 200k whatever the window is.
        QVERIFY(json.value("exceeds_200k_tokens").toBool());
    }

    void TheWindowStaysWideAfterCompactAndWithTheSuffix() {
        StatusLineSession session;
        session.Usage = TokenUsage{.Input = 100000};
        session.WideWindow = true;
        QJsonObject context = QJsonDocument::fromJson(StatusLineJson(session))
                                  .object()
                                  .value("context_window")
                                  .toObject();
        QCOMPARE(context.value("used_percentage").toInt(), 25);
        session.WideWindow = false;
        session.ModelId = "claude-opus-5-5[1m]";
        context = QJsonDocument::fromJson(StatusLineJson(session))
                      .object()
                      .value("context_window")
                      .toObject();
        QCOMPARE(context.value("context_window_size").toInt(), 1000000);
    }

    void A200kSessionKeepsItsWindow() {
        StatusLineSession session;
        session.ModelId = "claude-opus-4-6";
        session.Usage = TokenUsage{.Input = 150000};
        const QJsonObject json =
            QJsonDocument::fromJson(StatusLineJson(session)).object();
        const QJsonObject context = json.value("context_window").toObject();
        QCOMPARE(context.value("context_window_size").toInt(), 200000);
        QCOMPARE(context.value("used_percentage").toInt(), 75);
        QVERIFY(!json.value("exceeds_200k_tokens").toBool());
    }

    void TheWindowFollowsTheModel_data() {
        QTest::addColumn<QString>("id");
        QTest::addColumn<qint64>("window");
        const qint64 kilo = 1000;
        QTest::newRow("opus-5-5") << "claude-opus-5-5" << 1000 * kilo;
        QTest::newRow("opus-5-5 [1m]") << "claude-opus-5-5[1m]" << 1000 * kilo;
        QTest::newRow("opus-4-7") << "claude-opus-4-7" << 1000 * kilo;
        QTest::newRow("sonnet-5") << "claude-sonnet-5" << 1000 * kilo;
        QTest::newRow("sonnet-5 [1m]") << "claude-sonnet-5[1m]" << 1000 * kilo;
        QTest::newRow("haiku-5-5") << "claude-haiku-5-5" << 1000 * kilo;
        QTest::newRow("haiku-5-5 [1m]")
            << "claude-haiku-5-5[1m]" << 1000 * kilo;
        QTest::newRow("haiku-4-5") << "claude-haiku-4-5" << 200 * kilo;
        QTest::newRow("fable-5-2") << "claude-fable-5-2" << 1000 * kilo;
        QTest::newRow("fable-5-2 [1m]")
            << "claude-fable-5-2[1m]" << 1000 * kilo;
        QTest::newRow("opus-4-6") << "claude-opus-4-6" << 200 * kilo;
        QTest::newRow("opus-4-6 [1m]") << "claude-opus-4-6[1m]" << 1000 * kilo;
        QTest::newRow("sonnet-4-6") << "claude-sonnet-4-6" << 200 * kilo;
        QTest::newRow("sonnet-4-6 [1m]")
            << "claude-sonnet-4-6[1m]" << 1000 * kilo;
        QTest::newRow("opus-4 with a date")
            << "claude-opus-4-20250514" << 200 * kilo;
        QTest::newRow("opus-5-5 with a date")
            << "claude-opus-5-5-20260101" << 1000 * kilo;
        QTest::newRow("opus-4-6 with a date")
            << "claude-opus-4-6-20260101" << 200 * kilo;
        QTest::newRow("unknown") << "some-model" << 200 * kilo;
        QTest::newRow("empty") << "" << 200 * kilo;
    }

    void TheWindowFollowsTheModel() {
        QFETCH(QString, id);
        QFETCH(qint64, window);
        QCOMPARE(ContextWindowTokens(id, false), window);
        // A session seen over 200k is 1M whatever the table says.
        QCOMPARE(ContextWindowTokens(id, true), 1'000'000);
    }

    // The percent is of the auto-compact window: 400k of a 1M window.
    void ThePercentIsOfTheAutoCompactWindow_data() {
        QTest::addColumn<QString>("id");
        QTest::addColumn<int>("tokens");
        QTest::addColumn<int>("used");
        QTest::addColumn<int>("remaining");
        QTest::newRow("100k") << "claude-opus-5-5" << 100000 << 25 << 75;
        QTest::newRow("342k") << "claude-opus-5-5" << 342000 << 85 << 15;
        QTest::newRow("450k") << "claude-opus-5-5" << 450000 << 112 << 0;
        QTest::newRow("200k model") << "claude-opus-4-6" << 100000 << 50 << 50;
        QTest::newRow("[1m] of 4-6")
            << "claude-opus-4-6[1m]" << 100000 << 25 << 75;
    }

    void ThePercentIsOfTheAutoCompactWindow() {
        QFETCH(QString, id);
        QFETCH(int, tokens);
        QFETCH(int, used);
        QFETCH(int, remaining);
        StatusLineSession session;
        session.ModelId = id;
        session.Usage = TokenUsage{.Input = tokens};
        const QJsonObject context =
            QJsonDocument::fromJson(StatusLineJson(session))
                .object()
                .value("context_window")
                .toObject();
        QCOMPARE(context.value("used_percentage").toInt(), used);
        QCOMPARE(context.value("remaining_percentage").toInt(), remaining);
    }

    // The window that Claude Code reports in the Stop hook (CHANGELOG 2.1.345,
    // sdk.d.ts of @anthropic-ai/claude-agent-sdk 0.3.348) wins over the table;
    // the percent stays of the auto-compact window: 400k of a 1M window.
    void TheWindowOfTheHookIsTheWindow_data() {
        QTest::addColumn<qint64>("hookWindow");
        QTest::addColumn<int>("window");
        QTest::addColumn<int>("used");
        QTest::newRow("1M") << qint64(1000000) << 1000000 << 25;
        QTest::newRow("200k") << qint64(200000) << 200000 << 50;
    }

    void TheWindowOfTheHookIsTheWindow() {
        QFETCH(qint64, hookWindow);
        QFETCH(int, window);
        QFETCH(int, used);
        StatusLineSession session;
        session.ModelId = "claude-opus-4-6[1m]";
        session.Usage = TokenUsage{.Input = 100000};
        session.HookWindow = hookWindow;
        const QJsonObject context =
            QJsonDocument::fromJson(StatusLineJson(session))
                .object()
                .value("context_window")
                .toObject();
        QCOMPARE(context.value("context_window_size").toInt(), window);
        QCOMPARE(context.value("used_percentage").toInt(), used);
    }

    // The hook says 200k for a model that the table takes for 1M.
    void TheHookWindowBeatsTheTable() {
        StatusLineSession session;
        session.ModelId = "claude-opus-5-5";
        session.Usage = TokenUsage{.Input = 100000};
        session.HookWindow = 200000;
        const QJsonObject context =
            QJsonDocument::fromJson(StatusLineJson(session))
                .object()
                .value("context_window")
                .toObject();
        QCOMPARE(context.value("context_window_size").toInt(), 200000);
        QCOMPARE(context.value("used_percentage").toInt(), 50);
    }

    // No report of the hook (no plugin, an older Claude Code, a restarted
    // backend): the table, as before.
    void WithoutAHookWindowTheTableDecides() {
        StatusLineSession session;
        session.ModelId = "claude-opus-4-6";
        session.Usage = TokenUsage{.Input = 100000};
        const QJsonObject context =
            QJsonDocument::fromJson(StatusLineJson(session))
                .object()
                .value("context_window")
                .toObject();
        QCOMPARE(context.value("context_window_size").toInt(), 200000);
        QCOMPARE(context.value("used_percentage").toInt(), 50);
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
