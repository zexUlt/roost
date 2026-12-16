// The files of a session (design.md §7, "Файлы сессии"): the paths that the
// tool calls of its transcript name, kept if the file is there, under the cwd
// and not older than the record. The fixtures
// tests/fixtures/claude_acp/session_files*.jsonl are written by hand in the
// shape of real records of Claude Code 2.1.346 (a Write and an Edit call of
// edit_call.jsonl, the Bash call of tool_call.jsonl, the subagent file of
// agent_call.subagent.jsonl); only the strings that name paths are made up,
// and no real record has a Read, Grep or Glob call, so those three have the
// shape of the others with their name. The plan cases use a captured session,
// plan_mode_real.jsonl. /work/project is the cwd and /work/elsewhere a
// folder next to it, the test swaps them for its own folders.

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <memory>

#include "claude/backend/session_files.hpp"

using namespace roost::claude;

namespace {

QDateTime Time(int year) { return QDateTime(QDate(year, 1, 1), QTime(0, 0)); }

}  // namespace

class SessionFilesTest : public QObject {
    Q_OBJECT

private:
    QString Cwd() const { return Root_->path() + "/project"; }
    QString Elsewhere() const { return Root_->path() + "/elsewhere"; }
    // The config dir of Claude Code of the test; its plans/ is the folder of
    // the plans.
    QString Config() const { return Root_->path() + "/config"; }
    QString Plans() const { return Config() + "/plans"; }

    void Make(const QString& path, const QDateTime& mtime = {}) {
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
        // Unflushed, the close would set the time over again.
        QVERIFY(file.flush());
        if (mtime.isValid()) {
            QVERIFY(file.setFileTime(mtime, QFileDevice::FileModificationTime));
        }
    }

    // Each line of the fixture, with the folders of the test.
    void FeedFixture(SessionFiles& files, const QString& name) {
        QFile file(QStringLiteral(FIXTURES_DIR "/claude_acp/") + name);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QByteArray text = file.readAll();
        text.replace("/work/project", Cwd().toUtf8());
        text.replace("/work/elsewhere", Elsewhere().toUtf8());
        text.replace("/work/config", Config().toUtf8());
        for (const QByteArray& line : text.split('\n')) {
            if (!line.isEmpty()) {
                files.Feed(line);
            }
        }
    }

    // plan_mode_real.jsonl with the plans folder of the session put at `plans`.
    void FeedPlan(SessionFiles& files, const QString& plans) {
        QFile file(
            QStringLiteral(FIXTURES_DIR "/claude_acp/plan_mode_real.jsonl"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QByteArray text = file.readAll();
        text.replace("/home/user/.claude/plans", plans.toUtf8());
        text.replace("/home/user/project", Cwd().toUtf8());
        for (const QByteArray& line : text.split('\n')) {
            if (!line.isEmpty()) {
                files.Feed(line);
            }
        }
    }

    QStringList Names(const std::vector<SessionFile>& list) const {
        QStringList names;
        for (const SessionFile& file : list) {
            names.append(file.Path.mid(QDir(Cwd()).canonicalPath().size() + 1));
        }
        names.sort();
        return names;
    }

    std::unique_ptr<QTemporaryDir> Root_;

private slots:
    void init() {
        Root_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Root_->isValid());
    }

    void WrittenBashAndResultPathsAreListed() {
        Make(Cwd() + "/out/written.png");
        Make(Cwd() + "/render/shot.JPG");
        Make(Cwd() + "/out/from-result.html");
        // Not only pictures: a document that Write made, a table that a
        // command redirects to.
        Make(Cwd() + "/notes/report.md");
        Make(Cwd() + "/data/table.csv");
        SessionFiles files;
        FeedFixture(files, "session_files.jsonl");
        QCOMPARE(Names(files.List(Cwd())),
                 (QStringList{"data/table.csv", "notes/report.md",
                              "out/from-result.html", "out/written.png",
                              "render/shot.JPG"}));
    }

    void ReadGrepAndGlobAreIgnored() {
        for (const char* name :
             {"read-only.png", "read-result.png", "grepped.svg", "globbed.png",
              "other-globbed.png"}) {
            Make(Cwd() + "/" + name);
        }
        SessionFiles files;
        FeedFixture(files, "session_files.jsonl");
        QVERIFY(files.List(Cwd()).empty());
    }

    void ARelativePathIsOfTheCwd() {
        Make(Cwd() + "/render/shot.JPG");
        SessionFiles files;
        FeedFixture(files, "session_files.jsonl");
        QCOMPARE(Names(files.List(Cwd())), (QStringList{"render/shot.JPG"}));
    }

    void APathOutsideTheCwdIsRejected() {
        Make(Elsewhere() + "/leak.gif");
        Make(Elsewhere() + "/up.png");
        Make(Elsewhere() + "/secret.png");
        QVERIFY(QDir().mkpath(Cwd()));
        QVERIFY(QFile::link(Elsewhere() + "/secret.png", Cwd() + "/link.png"));
        SessionFiles files;
        FeedFixture(files, "session_files.jsonl");
        QVERIFY(files.List(Cwd()).empty());
    }

    void AFileOlderThanTheRecordIsRejected() {
        Make(Cwd() + "/out/old.png", Time(2025));
        Make(Cwd() + "/out/written.png");
        SessionFiles files;
        FeedFixture(files, "session_files.jsonl");
        QCOMPARE(Names(files.List(Cwd())), (QStringList{"out/written.png"}));
    }

    void ASubagentTranscriptAddsItsFiles() {
        Make(Cwd() + "/sub-out.svg");
        SessionFiles files;
        FeedFixture(files, "session_files.jsonl");
        QVERIFY(files.List(Cwd()).empty());
        FeedFixture(files, "session_files.subagent.jsonl");
        QCOMPARE(Names(files.List(Cwd())), (QStringList{"sub-out.svg"}));
    }

    // The records of a real plan mode session (Claude Code 2.1.346,
    // plan_mode_real.jsonl): the `plan_mode` attachment, the Write of the
    // plan, its result and ExitPlanMode name the one plan file.
    void APlanOfThePlansFolderIsListedAsAPlan() {
        Make(Plans() + "/plan-how-to-add-vectorized-cook.md");
        SessionFiles files;
        FeedPlan(files, Plans());
        const std::vector<SessionFile> list = files.List(Cwd(), Plans());
        QCOMPARE(list.size(), 1U);
        QVERIFY(list[0].Plan);
        QCOMPARE(QFileInfo(list[0].Path).fileName(),
                 "plan-how-to-add-vectorized-cook.md");
    }

    // Only the attachment: the file comes later, and the list finds it.
    void TheAttachmentAloneNamesThePlan() {
        SessionFiles files;
        QFile file(
            QStringLiteral(FIXTURES_DIR "/claude_acp/plan_mode_real.jsonl"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QByteArray first = file.readAll().split('\n').first();
        first.replace("/home/user/.claude", Config().toUtf8());
        files.Feed(first);
        QVERIFY(files.List(Cwd(), Plans()).empty());
        Make(Plans() + "/plan-how-to-add-vectorized-cook.md");
        QCOMPARE(files.List(Cwd(), Plans()).size(), 1U);
    }

    void APlanOutsideThePlansFolderIsRejected() {
        // The same records, with the plan in a folder that is not the plans.
        Make(Elsewhere() + "/plans/plan-how-to-add-vectorized-cook.md");
        Make(Plans() + "/plan-how-to-add-vectorized-cook.md");
        SessionFiles files;
        FeedPlan(files, Elsewhere() + "/plans");
        QVERIFY(files.List(Cwd(), Plans()).empty());
        // Nor is a plan taken with no plans folder given.
        SessionFiles inPlans;
        FeedPlan(inPlans, Plans());
        QVERIFY(inPlans.List(Cwd()).empty());
    }

    void ADeletedFileDropsOut() {
        Make(Cwd() + "/out/written.png");
        SessionFiles files;
        FeedFixture(files, "session_files.jsonl");
        QCOMPARE(files.List(Cwd()).size(), 1U);
        QVERIFY(QFile::remove(Cwd() + "/out/written.png"));
        QVERIFY(files.List(Cwd()).empty());
    }

    void TheListIsNewestFirstAndCapped() {
        QByteArray command;
        for (int i = 0; i < 205; ++i) {
            const QString name = QStringLiteral("img/%1.png").arg(i);
            Make(Cwd() + "/" + name,
                 QDateTime(QDate(2026, 1, 1), QTime(0, 0)).addSecs(i));
            command += " " + name.toUtf8();
        }
        SessionFiles files;
        files.Feed(
            QJsonDocument(
                QJsonObject{
                    {"type", "assistant"},
                    {"timestamp", "2025-06-01T00:00:01.000Z"},
                    {"message",
                     QJsonObject{
                         {"content",
                          QJsonArray{QJsonObject{
                              {"type", "tool_use"},
                              {"id", "toolu-1"},
                              {"name", "Bash"},
                              {"input", QJsonObject{{"command",
                                                     QString(command)}}}}}}}}})
                .toJson(QJsonDocument::Compact));
        const std::vector<SessionFile> list = files.List(Cwd());
        QCOMPARE(list.size(), SessionFiles::MAX_FILES);
        QVERIFY(list.front().Path.endsWith("/img/204.png"));
        QVERIFY(list.back().Path.endsWith("/img/5.png"));
        QVERIFY(std::ranges::is_sorted(
            list, [](const SessionFile& a, const SessionFile& b) {
                return a.Mtime > b.Mtime;
            }));
    }

    void ALineWithNoExtensionOrNoTimestampIsSkipped() {
        Make(Cwd() + "/a.png");
        SessionFiles files;
        files.Feed("not json .png");
        files.Feed(
            R"({"type":"assistant","message":{"content":[{"type":"tool_use","id":"t","name":"Bash","input":{"command":"a.png"}}]}})");
        QVERIFY(files.List(Cwd()).empty());
    }
};

QTEST_MAIN(SessionFilesTest)
#include "session_files_test.moc"
