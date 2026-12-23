// The files of a session (design.md §7, "Файлы сессии"): the paths that the
// tool calls of its transcript name, kept if the file is there, under the cwd
// and not older than the record. The records are those of
// tests/fixtures/claude_acp/file_tools_real.jsonl, a real session of Claude
// Code 2.1.346 (see the README there; the indexes below are of its lines),
// with /home/user/project put at the cwd of the test and the files made with
// mtimes between the timestamps of a call and of its result. A case that the
// real session has no record for says so and names the real record that it
// changes. The plan cases use plan_mode_real.jsonl, a captured session too.
// The cases of the results use reply_real.jsonl, also captured. The call of
// AskUserQuestion is record 2 of question_rejected.jsonl, which capture.py
// wrote after the live run of #374: not a captured record.

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <algorithm>
#include <memory>

#include <fcntl.h>
#include <sys/stat.h>

#include "claude/backend/files_sessions.hpp"
#include "claude/backend/session_files.hpp"

using namespace roost::claude;

namespace {

QDateTime Time(int year) { return QDateTime(QDate(year, 1, 1), QTime(0, 0)); }

using Replacements = QList<std::pair<QByteArray, QByteArray>>;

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

    // The lines of file_tools_real.jsonl, with the cwd of the test.
    QList<QByteArray> Lines() const {
        QFile file(
            QStringLiteral(FIXTURES_DIR "/claude_acp/file_tools_real.jsonl"));
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        QByteArray text = file.readAll();
        text.replace("/home/user/project", Cwd().toUtf8());
        QList<QByteArray> lines = text.split('\n');
        lines.removeAll({});
        return lines;
    }

    static QDateTime StampOf(const QByteArray& line) {
        return QDateTime::fromString(QJsonDocument::fromJson(line)
                                         .object()
                                         .value("timestamp")
                                         .toString(),
                                     Qt::ISODateWithMs);
    }

    // The time between the records `call` and `result`: where a tool that
    // ran between them writes its file.
    QDateTime Between(int call, int result) const {
        const QList<QByteArray> lines = Lines();
        const QDateTime from = StampOf(lines.at(call));
        const QDateTime to = StampOf(lines.at(result));
        return from.addMSecs(from.msecsTo(to) / 2);
    }

    // The records first..last of the fixture, `changes` applied to their text.
    void Feed(SessionFiles& files, int first, int last,
              const Replacements& changes = {}) {
        const QList<QByteArray> lines = Lines();
        QVERIFY(lines.size() == 18);
        for (int i = first; i <= last; ++i) {
            QByteArray line = lines.at(i);
            for (const auto& [from, to] : changes) {
                line.replace(from, to);
            }
            files.Feed(line);
        }
    }

    // Record `index` with the command of its Bash call changed.
    QByteArray WithCommand(int index, const QString& command) const {
        QJsonObject record =
            QJsonDocument::fromJson(Lines().at(index)).object();
        QJsonObject message = record.value("message").toObject();
        QJsonArray content = message.value("content").toArray();
        QJsonObject block = content.at(0).toObject();
        QJsonObject input = block.value("input").toObject();
        input.insert("command", command);
        block.insert("input", input);
        content.replace(0, block);
        message.insert("content", content);
        record.insert("message", message);
        return QJsonDocument(record).toJson(QJsonDocument::Compact);
    }

    // Record `index` with the timestamp of record `like`: a record of the
    // same shape at a later time.
    QByteArray Restamped(const QByteArray& line, int like) const {
        QJsonObject record = QJsonDocument::fromJson(line).object();
        record.insert("timestamp", QJsonDocument::fromJson(Lines().at(like))
                                       .object()
                                       .value("timestamp"));
        return QJsonDocument(record).toJson(QJsonDocument::Compact);
    }

    // `count` names that no file has, in a Bash command of record 2 put at
    // the time of record `like`.
    QByteArray ManyNames(int count, int like, const QString& prefix) const {
        QString command;
        for (int i = 0; i < count; ++i) {
            command += QStringLiteral(" %1%2.png").arg(prefix).arg(i);
        }
        return Restamped(WithCommand(2, command), like);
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

    // The records of reply_real.jsonl, with the cwd of the test: the prompt
    // (0), a text in the message of a Write (1), the Write of probe-report.md
    // and its result (2-3), the Write of probe-notes.md and its result (4-5),
    // the final text that names probe-report.md (6).
    QList<QByteArray> ReplyLines() const {
        QFile file(QStringLiteral(FIXTURES_DIR "/claude_acp/reply_real.jsonl"));
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        QByteArray text = file.readAll();
        text.replace("/home/user/project", Cwd().toUtf8());
        QList<QByteArray> lines = text.split('\n');
        lines.removeAll({});
        return lines;
    }

    // Records first..last of reply_real.jsonl.
    void FeedReply(SessionFiles& files, int first, int last) const {
        const QList<QByteArray> lines = ReplyLines();
        QVERIFY(lines.size() == 7);
        for (int i = first; i <= last; ++i) {
            files.Feed(lines.at(i));
        }
    }

    // The time `ms` after the first record of reply_real.jsonl.
    QDateTime AfterStart(qint64 ms) const {
        return StampOf(ReplyLines().first()).addMSecs(ms);
    }

    // The final text of reply_real.jsonl (record 6) saying `text`, with
    // `changes` to the record: there is no captured record of a subagent's
    // reply or of another cwd.
    QByteArray Reply(const QString& text,
                     const QJsonObject& changes = {}) const {
        QJsonObject record =
            QJsonDocument::fromJson(ReplyLines().at(6)).object();
        QJsonObject message = record.value("message").toObject();
        message.insert("content", QJsonArray{QJsonObject{{"type", "text"},
                                                         {"text", text}}});
        record.insert("message", message);
        for (auto it = changes.begin(); it != changes.end(); ++it) {
            record.insert(it.key(), it.value());
        }
        return QJsonDocument(record).toJson(QJsonDocument::Compact);
    }

    // The names, of the cwd, of the files of the list that are results.
    QStringList Results(const std::vector<SessionFile>& list) const {
        std::vector<SessionFile> results;
        std::ranges::copy_if(list, std::back_inserter(results),
                             &SessionFile::Result);
        return Names(results);
    }

    QStringList Names(const std::vector<SessionFile>& list) const {
        QStringList names;
        for (const SessionFile& file : list) {
            names.append(file.Path.mid(QDir(Cwd()).canonicalPath().size() + 1));
        }
        names.sort();
        return names;
    }

    // The paths, under the root of the test, of the files that are results.
    QStringList InRoot(const std::vector<SessionFile>& list) const {
        const qsizetype skip = QDir(Root_->path()).canonicalPath().size() + 1;
        QStringList paths;
        for (const SessionFile& file : list) {
            if (file.Result) {
                paths.append(file.Path.mid(skip));
            }
        }
        paths.sort();
        return paths;
    }

    // The session after its prompt, then a reply that says `text`.
    std::vector<SessionFile> Replied(const QString& text,
                                     const QString& config = {}) const {
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply(text));
        return files.List(Cwd(), config);
    }

    // The mtime of a folder, set by hand: its own depends on the tick of the
    // clock of the filesystem.
    static void SetFolderTime(const QString& folder, qint64 seconds) {
        const timespec times[2]{{seconds, 0}, {seconds, 0}};
        QCOMPARE(::utimensat(AT_FDCWD, QFile::encodeName(folder).constData(),
                             times, 0),
                 0);
    }

    // The files of the list that are under `folder` of the root of the test.
    qsizetype CountIn(const std::vector<SessionFile>& list,
                      const QString& folder) const {
        return InRoot(list).filter(folder + "/").size();
    }

    // The records of show_real.jsonl or show_subagent_real.jsonl, with the
    // cwd of the test: see the README of the folder.
    static QList<QByteArray> ShowLines(const QString& name,
                                       const QString& cwd) {
        QFile file(QStringLiteral(FIXTURES_DIR "/claude_acp/") + name);
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        QByteArray text = file.readAll();
        text.replace("/home/user/project", cwd.toUtf8());
        QList<QByteArray> lines = text.split('\n');
        lines.removeAll({});
        return lines;
    }

    // The captured Bash call and its result (records 4 and 5 of show_real)
    // with `command` and `output`.
    void FeedShow(SessionFiles& files, const QString& output,
                  const QString& command = "roost-show x") const {
        const QList<QByteArray> lines = ShowLines("show_real.jsonl", Cwd());
        QVERIFY(lines.size() == 6);
        const auto changed = [&](int index, const QString& key,
                                 const QJsonValue& value) {
            QJsonObject record =
                QJsonDocument::fromJson(lines.at(index)).object();
            QJsonObject message = record.value("message").toObject();
            QJsonArray content = message.value("content").toArray();
            QJsonObject block = content.at(0).toObject();
            block.insert(key, value);
            content.replace(0, block);
            message.insert("content", content);
            record.insert("message", message);
            // It holds the captured output, with its ".md": the line of a
            // shown file may have no listed extension at all.
            record.remove("toolUseResult");
            return QJsonDocument(record).toJson(QJsonDocument::Compact);
        };
        files.Feed(changed(4, "input", QJsonObject{{"command", command}}));
        files.Feed(changed(5, "content", output));
    }

    std::vector<SessionFile> Shown(const QStringList& paths,
                                   const QString& config = {},
                                   const QString& command = "roost-show x") {
        SessionFiles files;
        QString output;
        for (const QString& path : paths) {
            output += "roost-show: " + path + "\n";
        }
        FeedShow(files, output, command);
        return files.List(Cwd(), config);
    }

    // What the script of the plugin prints and returns, run in `folder`.
    static std::pair<QString, int> RunShow(const QString& folder,
                                           const QStringList& arguments,
                                           const QString& program = "/bin/sh",
                                           QString* errors = nullptr) {
        QProcess shell;
        shell.setWorkingDirectory(folder);
        shell.start(
            program,
            QStringList{MARKETPLACE_DIR "/roost/bin/roost-show"} + arguments);
        if (!shell.waitForFinished(30'000)) {
            return {{}, -1};
        }
        if (errors != nullptr) {
            *errors = QString::fromUtf8(shell.readAllStandardError());
        }
        return {QString::fromUtf8(shell.readAllStandardOutput()),
                shell.exitCode()};
    }

    std::unique_ptr<QTemporaryDir> Root_;
    QByteArray Home_;

private slots:
    void init() {
        Root_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Root_->isValid());
        // A home of the test, for `~/`.
        Home_ = qgetenv("HOME");
        QVERIFY(QDir().mkpath(Root_->path() + "/home"));
        qputenv("HOME", (Root_->path() + "/home").toUtf8());
    }

    void cleanup() {
        qunsetenv("CLAUDE_CONFIG_DIR");
        qputenv("HOME", Home_);
    }

    // The whole real session: the CSV that a Bash command redirects to and its
    // result names, the copy, the Write of a document. icon.png, the source of
    // the copy, was there long before; the Read, Glob and Grep results name
    // files that are there, and none is listed.
    void TheFilesOfTheRealSessionAreListed() {
        Make(Cwd() + "/out/chart.csv", Between(0, 1));
        Make(Cwd() + "/out/shot.png", Between(2, 3));
        Make(Cwd() + "/notes.md", Between(8, 9));
        Make(Cwd() + "/icon.png", Time(2020));
        Make(Cwd() + "/docs/design/04-protocol.md");
        Make(Cwd() + "/.claude/rules/docs.md");
        SessionFiles files;
        Feed(files, 0, 17);
        QCOMPARE(Names(files.List(Cwd())),
                 (QStringList{"notes.md", "out/chart.csv", "out/shot.png"}));
    }

    // The captured session: the reply names probe-report.md, only a tool
    // touches probe-notes.md.
    void AFileNamedInAReplyIsAResult() {
        Make(Cwd() + "/probe-report.md", AfterStart(5000));
        Make(Cwd() + "/probe-notes.md", AfterStart(6000));
        SessionFiles files;
        FeedReply(files, 0, 6);
        const std::vector<SessionFile> list = files.List(Cwd());
        QCOMPARE(Names(list),
                 (QStringList{"probe-notes.md", "probe-report.md"}));
        QCOMPARE(Results(list), (QStringList{"probe-report.md"}));
    }

    // Record 1 names the file in the message of a tool call: its stop_reason
    // is "tool_use", so it is no reply.
    void ATextBeforeAToolCallIsNotAReply() {
        Make(Cwd() + "/probe-report.md", AfterStart(5000));
        SessionFiles files;
        FeedReply(files, 0, 3);
        const std::vector<SessionFile> list = files.List(Cwd());
        QCOMPARE(Names(list), (QStringList{"probe-report.md"}));
        QCOMPARE(Results(list), QStringList{});
    }

    void ASubagentsTextIsNotAReply() {
        Make(Cwd() + "/probe-report.md", AfterStart(5000));
        SessionFiles files;
        FeedReply(files, 0, 3);
        files.Feed(Reply("See probe-report.md", {{"isSidechain", true}}));
        QCOMPARE(Results(files.List(Cwd())), QStringList{});
        files.Feed(Reply("See probe-report.md"));
        QCOMPARE(Results(files.List(Cwd())), (QStringList{"probe-report.md"}));
    }

    // The session has moved into a worktree: its names are of the cwd of the
    // record; one that is not there is of the cwd of the session.
    void ARelativeNameOfAReplyUsesTheCwdOfItsRecord() {
        Make(Cwd() + "/wt/a.md", AfterStart(5000));
        Make(Cwd() + "/a.md", AfterStart(5000));
        Make(Cwd() + "/b.md", AfterStart(5000));
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply("`a.md` and `b.md`", {{"cwd", Cwd() + "/wt"}}));
        QCOMPARE(Results(files.List(Cwd())), (QStringList{"b.md", "wt/a.md"}));
    }

    // No tool names the file (a script wrote it): the reply does, and the
    // file may be as old as the first record, here one with no file name in
    // it. An older file is not taken.
    void AFileNamedOnlyInAReplyIsNotOlderThanTheTranscript() {
        QJsonObject first =
            QJsonDocument::fromJson(ReplyLines().at(0)).object();
        first.insert("message", QJsonObject{{"role", "user"},
                                            {"content", "Make the report"}});
        Make(Cwd() + "/new.md", AfterStart(1));
        Make(Cwd() + "/old.md", AfterStart(-60'000));
        SessionFiles files;
        files.Feed(QJsonDocument(first).toJson(QJsonDocument::Compact));
        files.Feed(Reply("Wrote new.md, kept old.md"));
        const std::vector<SessionFile> list = files.List(Cwd());
        QCOMPARE(Names(list), (QStringList{"new.md"}));
        QCOMPARE(Results(list), (QStringList{"new.md"}));
    }

    // A code span may hold spaces, a link is decoded, a place in the file is
    // dropped, a fenced block is not read.
    void TheFormsOfANameInAReply() {
        for (const char* name :
             {"with space.md", "angle one.md", "coded two.md", "url.md",
              "line.md", "bare.md", "fenced.md", "after.md"}) {
            Make(Cwd() + "/" + name, AfterStart(5000));
        }
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply(
            QStringLiteral("`with space.md:12`, [a](<angle one.md>), "
                           "[b](coded%20two.md#L10 \"title\"), "
                           "[c](file://%1/url.md), [d](line.md:3) and "
                           "bare.md.\n```sh\ncat fenced.md\n```\nafter.md")
                .arg(Cwd())));
        QCOMPARE(
            Results(files.List(Cwd())),
            (QStringList{"after.md", "angle one.md", "bare.md", "coded two.md",
                         "line.md", "url.md", "with space.md"}));
    }

    // The words of a span that is a name are no names of their own.
    void TheWordsOfATakenCodeSpanAreNotNames() {
        Make(Cwd() + "/with space.md", AfterStart(5000));
        Make(Cwd() + "/space.md", AfterStart(5000));
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply("Wrote `with space.md`"));
        QCOMPARE(Results(files.List(Cwd())), (QStringList{"with space.md"}));
    }

    void ANameInTypographicQuotesIsFound() {
        const QStringList names{QStringLiteral("Отчёт.md"),
                                QStringLiteral("итог.md"),
                                QStringLiteral("план.md")};
        for (const QString& name : names) {
            Make(Cwd() + "/" + name, AfterStart(5000));
        }
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply(QStringLiteral("«Отчёт.md», “итог.md” и „план.md“")));
        QStringList expected = names;
        expected.sort();
        QCOMPARE(Results(files.List(Cwd())), expected);
    }

    // After /clear the new transcript has no results of the old one.
    void ClearDropsTheNamesOfTheReplies() {
        Make(Cwd() + "/made.md", AfterStart(5000));
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply("Wrote made.md"));
        files.Clear();
        FeedReply(files, 0, 0);
        QCOMPARE(Names(files.List(Cwd())), QStringList{});
    }

    void TheJobDirVariableInAReplyIsExpanded() {
        const QString job = Config() + "/jobs/job-id";
        Make(job + "/braced.md", AfterStart(5000));
        Make(job + "/plain.md", AfterStart(5000));
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(
            Reply("`${CLAUDE_JOB_DIR}/braced.md`, $CLAUDE_JOB_DIR/plain.md"));
        const std::vector<SessionFile> list =
            files.List(Cwd(), Config(), "job-id");
        QStringList results;
        for (const SessionFile& file : list) {
            if (file.Result) {
                results.append(file.JobPath);
            }
        }
        results.sort();
        QCOMPARE(results, (QStringList{"braced.md", "plain.md"}));
    }

    // Past MAX_CHECKED names of replies the oldest ones go.
    void TheNamesOfTheRepliesAreCapped() {
        Make(Cwd() + "/old.md", AfterStart(5000));
        Make(Cwd() + "/new.md", AfterStart(5000));
        const auto at = [this](qint64 ms) {
            return QJsonObject{{"timestamp", AfterStart(ms).toUTC().toString(
                                                 Qt::ISODateWithMs)}};
        };
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply("old.md", at(1)));
        QString many;
        for (int i = 0; i < SessionFiles::MAX_CHECKED; ++i) {
            many += QStringLiteral("n%1.md ").arg(i);
        }
        files.Feed(Reply(many, at(2)));
        files.Feed(Reply("new.md", at(3)));
        QCOMPARE(Results(files.List(Cwd())), (QStringList{"new.md"}));
    }

    // Neither the eviction of names nor MAX_CHECKED drops a name of a reply.
    void ResultsSurviveTheEviction() {
        Make(Cwd() + "/made.md", AfterStart(5000));
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply("Wrote made.md"));
        files.Feed(ManyNames(SessionFiles::MAX_NAMES + 100, 16, "o"));
        QCOMPARE(Results(files.List(Cwd())), (QStringList{"made.md"}));
    }

    // The oldest file of 206 is the result: the cut to MAX_FILES keeps it.
    void ResultsAreKeptFirstWhenTheListIsCut() {
        QString command;
        for (int i = 0; i < 205; ++i) {
            const QString name = QStringLiteral("img/%1.png").arg(i);
            Make(Cwd() + "/" + name, Time(2028).addSecs(i));
            command += " " + name;
        }
        Make(Cwd() + "/made.md", AfterStart(5000));
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply("Wrote made.md"));
        files.Feed(WithCommand(0, command));
        const std::vector<SessionFile> list = files.List(Cwd());
        QCOMPARE(list.size(), SessionFiles::MAX_FILES);
        QCOMPARE(Results(list), (QStringList{"made.md"}));
        QVERIFY(list.back().Result);
    }

    // A folder named by a span, a link or an absolute or home word: the
    // pictures directly in it, not older than the transcript. A relative bare
    // word is no folder.
    void AFolderOfAReplyGivesItsPicturesOnly() {
        for (const char* name :
             {"span/a.png", "span/b.SVG", "span/notes.md", "span/nested/c.png",
              "link/d.jpg", "bare/e.gif", "word/f.png"}) {
            Make(Cwd() + "/" + name, AfterStart(5000));
        }
        Make(Cwd() + "/span/old.png", AfterStart(-60'000));
        Make(Root_->path() + "/home/shots/g.jpeg", AfterStart(5000));
        QCOMPARE(InRoot(Replied(
                     QStringLiteral(
                         "`span/`, [shots](link), in %1/bare. And ~/shots, not "
                         "word/")
                         .arg(Cwd()))),
                 (QStringList{"home/shots/g.jpeg", "project/bare/e.gif",
                              "project/link/d.jpg", "project/span/a.png",
                              "project/span/b.SVG"}));
    }

    // The lines of such a reply hold no listed extension.
    void TheCwdTheHomeAndTheRootAreNoFolders() {
        Make(Cwd() + "/a.png", AfterStart(5000));
        Make(Root_->path() + "/home/b.png", AfterStart(5000));
        Make(Config() + "/c.png", AfterStart(5000));
        Make(Cwd() + "/shots/d.png", AfterStart(5000));
        QCOMPARE(InRoot(Replied(
                     QStringLiteral("`%1` `.` `~/` `~` `/` `%2` and `shots`")
                         .arg(Cwd(), Config()),
                     Config())),
                 (QStringList{"project/shots/d.png"}));
    }

    void AFileOfAReplyOutOfTheCwdIsAResult() {
        QVERIFY(QDir().mkpath(Cwd()));
        Make(Elsewhere() + "/report.md", AfterStart(5000));
        Make(Elsewhere() + "/shots/a.png", AfterStart(5000));
        QCOMPARE(
            InRoot(Replied(
                QStringLiteral("`%1/report.md` `%1/shots`").arg(Elsewhere()))),
            (QStringList{"elsewhere/report.md", "elsewhere/shots/a.png"}));
    }

    // Out of the cwd the config dir and whatever is hidden stay closed, by the
    // canonical path: a link does not open them.
    void HiddenAndConfigFilesOutOfTheCwdStayClosed() {
        for (const QString& path :
             {Config() + "/secret.json", Config() + "/shots/a.png",
              Elsewhere() + "/.ssh/key.txt", Elsewhere() + "/.aws/b.png",
              Elsewhere() + "/.env.json"}) {
            Make(path, AfterStart(5000));
        }
        QVERIFY(QFile::link(Config() + "/secret.json",
                            Elsewhere() + "/config.json"));
        QVERIFY(QFile::link(Elsewhere() + "/.ssh", Elsewhere() + "/keys"));
        QVERIFY(QDir().mkpath(Elsewhere() + "/pictures"));
        QVERIFY(QFile::link(Elsewhere() + "/.aws/b.png",
                            Elsewhere() + "/pictures/b.png"));
        const QString reply =
            QStringLiteral(
                "`%1/secret.json` `%1/shots` `%2/.ssh/key.txt` `%2/.aws` "
                "`%2/.env.json` `%2/config.json` `%2/keys/key.txt` "
                "`%2/pictures`")
                .arg(Config(), Elsewhere());
        QCOMPARE(InRoot(Replied(reply, Config())), QStringList{});
    }

    void AFileOutOfTheCwdThatOnlyAToolNamesIsNotListed() {
        QVERIFY(QDir().mkpath(Cwd()));
        // Now: newer than the record of the call.
        Make(Elsewhere() + "/made.md");
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(WithCommand(0, "cp " + Elsewhere() + "/made.md ."));
        QVERIFY(files.List(Cwd()).empty());
    }

    // The question is for the person, though its message calls a tool.
    void ANameInAQuestionIsAResult() {
        Make(Cwd() + "/draft.md", AfterStart(5000));
        Make(Elsewhere() + "/shots/a.png", AfterStart(5000));
        QFile file(
            QStringLiteral(FIXTURES_DIR "/claude_acp/question_rejected.jsonl"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QByteArray record = file.readAll().split('\n').at(1);
        record.replace("Neutral question?",
                       "Keep draft.md and " + Elsewhere().toUtf8() + "/shots?");
        record.replace(
            "2026-01-01T00:00:02.000Z",
            AfterStart(1000).toUTC().toString(Qt::ISODateWithMs).toUtf8());
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(record);
        QCOMPARE(InRoot(files.List(Cwd())),
                 (QStringList{"elsewhere/shots/a.png", "project/draft.md"}));
    }

    // The pictures of a folder are newer than the files a tool, a reply and
    // the plan name: they take MAX_FOLDER_PICTURES places and no more.
    void ALargeFolderDoesNotPushOutNamedFiles() {
        for (int i = 0; i < SessionFiles::MAX_FILES + 50; ++i) {
            Make(Cwd() + QStringLiteral("/img/%1.png").arg(i),
                 Time(2028).addSecs(i));
        }
        Make(Cwd() + "/made.md", AfterStart(5000));
        Make(Cwd() + "/tool.md", AfterStart(5000));
        Make(Plans() + "/plan-how-to-add-vectorized-cook.md", Time(2027));
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply("made.md and `img`"));
        files.Feed(WithCommand(0, "touch tool.md"));
        FeedPlan(files, Plans());
        const std::vector<SessionFile> list = files.List(Cwd(), Config());
        QVERIFY(std::ranges::any_of(list, &SessionFile::Plan));
        QVERIFY(InRoot(list).contains("project/made.md"));
        QVERIFY(Names(list).contains("tool.md"));
        QCOMPARE(CountIn(list, "img"), SessionFiles::MAX_FOLDER_PICTURES);
        // The newest ones.
        QVERIFY(InRoot(list).contains("project/img/249.png"));
        QVERIFY(!InRoot(list).contains("project/img/199.png"));
    }

    // The folder named last gives its pictures first, though they are older.
    void TheFolderNamedLastComesFirst() {
        const qsizetype half = SessionFiles::MAX_FOLDER_PICTURES - 10;
        for (int i = 0; i < half; ++i) {
            Make(Cwd() + QStringLiteral("/a/%1.png").arg(i), Time(2028));
            Make(Cwd() + QStringLiteral("/b/%1.png").arg(i), Time(2027));
        }
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply("`a`"));
        files.Feed(Reply(
            "`b`", {{"timestamp",
                     AfterStart(60'000).toUTC().toString(Qt::ISODateWithMs)}}));
        const std::vector<SessionFile> list = files.List(Cwd());
        QCOMPARE(CountIn(list, "b"), half);
        QCOMPARE(CountIn(list, "a"), 10);
    }

    // A folder is read again only when its mtime changes, the files of it
    // every time.
    void AFolderIsReadAgainWhenItsMtimeChanges() {
        const QString folder = Cwd() + "/shots";
        Make(folder + "/a.png", AfterStart(5000));
        SetFolderTime(folder, 1'000'000);
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply("`shots`"));
        QCOMPARE(InRoot(files.List(Cwd())),
                 (QStringList{"project/shots/a.png"}));
        Make(folder + "/b.png", AfterStart(5000));
        Make(folder + "/a.png", AfterStart(9000));
        SetFolderTime(folder, 1'000'000);
        const std::vector<SessionFile> same = files.List(Cwd());
        QCOMPARE(InRoot(same), (QStringList{"project/shots/a.png"}));
        QCOMPARE(same.front().Mtime, AfterStart(9000).toMSecsSinceEpoch());
        SetFolderTime(folder, 2'000'000);
        QCOMPARE(InRoot(files.List(Cwd())),
                 (QStringList{"project/shots/a.png", "project/shots/b.png"}));
        // Cleared, nothing of the old read is left.
        Make(folder + "/c.png", AfterStart(5000));
        SetFolderTime(folder, 2'000'000);
        files.Clear();
        FeedReply(files, 0, 0);
        files.Feed(Reply("`shots`"));
        QCOMPARE(InRoot(files.List(Cwd())).size(), 3);
    }

    // A closed folder is not walked: its files take nothing of the budget of
    // the folder named before it.
    void AClosedFolderIsNotWalked() {
        Make(Cwd() + "/shots/a.png", AfterStart(5000));
        for (int i = 0; i < SessionFiles::MAX_CHECKED; ++i) {
            Make(Elsewhere() + QStringLiteral("/.cache/%1.txt").arg(i));
        }
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(Reply("`shots`"));
        files.Feed(Reply("`" + Elsewhere() + "/.cache`",
                         {{"timestamp", AfterStart(60'000).toUTC().toString(
                                            Qt::ISODateWithMs)}}));
        QCOMPARE(InRoot(files.List(Cwd())),
                 (QStringList{"project/shots/a.png"}));
    }

    // Of the hidden places out of the cwd only a worktree is open.
    void AWorktreeOutOfTheCwdIsOpen() {
        QVERIFY(QDir().mkpath(Cwd()));
        const QString trees = Elsewhere() + "/repo/.claude/worktrees";
        for (const char* name :
             {"w/a.md", "w/shots/b.png", "w/.env.json", "w/.git/c.md",
              ".w/d.md", "e.md", "../f.md", "../agents/g.md"}) {
            Make(trees + "/" + name, AfterStart(5000));
        }
        Make(Config() + "/.claude/worktrees/w/h.md", AfterStart(5000));
        QString reply;
        for (const char* name :
             {"w/a.md", "w/shots", "w/.env.json", "w/.git/c.md", ".w/d.md",
              "e.md", "../f.md", "../agents/g.md"}) {
            reply += QStringLiteral("`%1/%2` ").arg(trees, name);
        }
        reply += "`" + Config() + "/.claude/worktrees/w/h.md`";
        QCOMPARE(
            InRoot(Replied(reply, Config())),
            (QStringList{"elsewhere/repo/.claude/worktrees/w/a.md",
                         "elsewhere/repo/.claude/worktrees/w/shots/b.png"}));
    }

    void APathThatAsksForAPermission_data() {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("cwd");
        QTest::addColumn<bool>("folders");
        QTest::addColumn<bool>("asks");
        const auto row = [](const char* path, bool asks,
                            const char* cwd = "/u/me/work",
                            bool folders = true) {
            QTest::addRow("%s in %s %d", path, cwd, folders)
                << QString(path) << QString(cwd) << folders << asks;
        };
        row("/u/me/Desktop", true);
        row("/u/me/Desktop/a.png", true);
        row("/u/me/documents/a.png", true);
        row("/U/ME/DOWNLOADS/a.png", true);
        row("/u/me/Library/x/a.png", true);
        row("/Volumes/disk/a.png", true);
        row("/network/a.png", true);
        row("/System/Volumes/Data/u/me/Desktop/a.png", true);
        row("/u/me/Desktop-old/a.png", false);
        row("/u/me/work/a.png", false);
        row("/u/other/Desktop/a.png", false);
        // In the cwd, though the cwd is in such a folder.
        row("/u/me/Desktop/p/a.png", false, "/u/me/Desktop/p");
        row("/u/me/Desktop/q/a.png", true, "/u/me/Desktop/p");
        row("/u/me/Desktop/pp/a.png", true, "/u/me/Desktop/p");
        // The longest volume that holds it decides.
        row("/mnt/share/a.png", true);
        row("/MNT/SHARE/a.png", true);
        row("/mnt/share/disk/a.png", false);
        row("/mnt/shared/a.png", false);
        row("/mnt/share/a.png", false, "/mnt/share");
        row("/mnt/share/a.png", true, "/u/me/work", false);
        row("/u/me/Desktop/a.png", false, "/u/me/work", false);
    }
    void APathThatAsksForAPermission() {
        QFETCH(QString, path);
        QFETCH(QString, cwd);
        QFETCH(bool, folders);
        QFETCH(bool, asks);
        const std::vector<Volume> volumes{
            {"/", true}, {"/mnt/share", false}, {"/mnt/share/disk", true}};
        QCOMPARE(AsksPermission(path, "/u/me", cwd, volumes, folders), asks);
    }

    // Out of the cwd a volume that is not local is not read, by the name a
    // reply or a tool gives or by where a link leads.
    void AShareOutOfTheCwdIsNotRead() {
        const QString share = Elsewhere() + "/share";
        for (const char* name : {"a.md", "b.md", "shots/c.png"}) {
            Make(share + "/" + name);
        }
        QVERIFY(QDir().mkpath(Cwd()));
        QVERIFY(QFile::link(share + "/a.md", Cwd() + "/link.md"));
        QVERIFY(QFile::link(share + "/shots", Cwd() + "/linked"));
        QVERIFY(QDir().mkpath(Elsewhere() + "/pictures"));
        QVERIFY(QFile::link(share + "/shots/c.png",
                            Elsewhere() + "/pictures/c.png"));
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(
            Reply(QStringLiteral("`%1/a.md` `%1/shots` `link.md` `linked` `%2`")
                      .arg(share, Elsewhere() + "/pictures")));
        files.Feed(WithCommand(0, "cat " + share + "/b.md"));
        const std::vector<Volume> volumes{
            {"/", true}, {QDir(share).canonicalPath(), false}, {share, false}};
        QVERIFY(files.List(Cwd(), {}, {}, volumes).empty());
        QCOMPARE(files.List(Cwd(), {}, {}, std::vector<Volume>{}).size(), 2);
        // A session on the share lists its own files.
        QCOMPARE(files.List(share, {}, {}, volumes).size(), 3);
    }

    // ~/Desktop and the like are read only for a session that works there.
    void AGuardedFolderOutOfTheCwdIsNotRead() {
        if (!GUARDED_FOLDERS) {
            QSKIP("macOS asks for no permission here");
        }
        const QString desktop = Root_->path() + "/home/Desktop";
        Make(desktop + "/a.md");
        Make(desktop + "/shots/b.png");
        QVERIFY(QDir().mkpath(Cwd()));
        QVERIFY(QFile::link(desktop + "/a.md", Cwd() + "/link.md"));
        SessionFiles files;
        FeedReply(files, 0, 0);
        files.Feed(
            Reply("`~/Desktop/a.md` `~/Desktop/shots` `link.md` "
                  "`~/x/../Desktop/a.md`"));
        QVERIFY(files.List(Cwd()).empty());
        QCOMPARE(files.List(desktop).size(), 2);
    }

    // The CSV is written between the call (0) and its result (1), so the
    // mtime is older than the record of the result. Here the call does not
    // name the file (record 0 with its command changed; the real one names
    // out/chart.csv itself), only the result does.
    void AFileOnlyTheResultNamesIsListed() {
        Make(Cwd() + "/out/chart.csv", Between(0, 1));
        SessionFiles files;
        files.Feed(WithCommand(0, "mkdir -p out && make-chart"));
        Feed(files, 1, 1);
        QCOMPARE(Names(files.List(Cwd())), (QStringList{"out/chart.csv"}));
    }

    void ReadGlobAndGrepAreIgnored() {
        Make(Cwd() + "/notes.md");
        Make(Cwd() + "/icon.png");
        Make(Cwd() + "/docs/design/04-protocol.md");
        Make(Cwd() + "/.claude/rules/docs.md");
        Make(Cwd() + "/samples/session-stats/README.en.md");
        SessionFiles files;
        // Read (failed), Read, Glob and Grep, with their results.
        Feed(files, 10, 17);
        QVERIFY(files.List(Cwd()).empty());
    }

    void AFileOlderThanTheRecordIsRejected() {
        Make(Cwd() + "/icon.png", Time(2020));
        Make(Cwd() + "/out/shot.png", Between(2, 3));
        SessionFiles files;
        Feed(files, 2, 3);
        QCOMPARE(Names(files.List(Cwd())), (QStringList{"out/shot.png"}));
    }

    // The Write of notes.md (8-9) with its path changed: no real record has a
    // path out of the cwd.
    void APathOutsideTheCwdIsRejected() {
        const QByteArray inside = Cwd().toUtf8() + "/notes.md";
        Make(Elsewhere() + "/notes.md");
        Make(Elsewhere() + "/secret.md");
        QVERIFY(QDir().mkpath(Cwd()));
        SessionFiles absolute;
        Feed(absolute, 8, 9, {{inside, Elsewhere().toUtf8() + "/notes.md"}});
        QVERIFY(absolute.List(Cwd()).empty());
        SessionFiles dots;
        Feed(dots, 8, 9, {{inside, Cwd().toUtf8() + "/../elsewhere/notes.md"}});
        QVERIFY(dots.List(Cwd()).empty());
        // The real records, with a symlink to a file out of the cwd.
        QVERIFY(QFile::link(Elsewhere() + "/secret.md", Cwd() + "/notes.md"));
        SessionFiles link;
        Feed(link, 8, 9);
        QVERIFY(link.List(Cwd()).empty());
    }

    void ADeletedFileDropsOut() {
        Make(Cwd() + "/notes.md", Between(8, 9));
        SessionFiles files;
        Feed(files, 8, 9);
        QCOMPARE(files.List(Cwd()).size(), 1U);
        QVERIFY(QFile::remove(Cwd() + "/notes.md"));
        QVERIFY(files.List(Cwd()).empty());
    }

    // The records of a real plan mode session (Claude Code 2.1.346,
    // plan_mode_real.jsonl): the `plan_mode` attachment, the Write of the
    // plan, its result and ExitPlanMode name the one plan file.
    void APlanOfThePlansFolderIsListedAsAPlan() {
        Make(Plans() + "/plan-how-to-add-vectorized-cook.md");
        SessionFiles files;
        FeedPlan(files, Plans());
        const std::vector<SessionFile> list = files.List(Cwd(), Config());
        QCOMPARE(list.size(), 1U);
        QVERIFY(list[0].Plan);
        QVERIFY(list[0].Result);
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
        QVERIFY(files.List(Cwd(), Config()).empty());
        Make(Plans() + "/plan-how-to-add-vectorized-cook.md");
        QCOMPARE(files.List(Cwd(), Config()).size(), 1U);
    }

    void APlanOutsideThePlansFolderIsRejected() {
        // The same records, with the plan in a folder that is not the plans.
        Make(Elsewhere() + "/plans/plan-how-to-add-vectorized-cook.md");
        Make(Plans() + "/plan-how-to-add-vectorized-cook.md");
        SessionFiles files;
        FeedPlan(files, Elsewhere() + "/plans");
        QVERIFY(files.List(Cwd(), Config()).empty());
        // Nor is a plan taken with no config dir given.
        SessionFiles inPlans;
        FeedPlan(inPlans, Plans());
        QVERIFY(inPlans.List(Cwd()).empty());
    }

    // A cwd that holds the config dir (a session in $HOME): of it, only the
    // plan is listed, not a file that a call names. The Write of notes.md
    // (8-9) with its path changed to the files of the config dir.
    void TheConfigDirHoldsNothingButPlans() {
        const QString home = Root_->path();
        const QByteArray notes = Cwd().toUtf8() + "/notes.md";
        Make(Config() + "/.credentials.json");
        Make(Config() + "/settings.json");
        Make(Config() + "/projects/p/transcript.json");
        Make(Plans() + "/plan-how-to-add-vectorized-cook.md");
        Make(Cwd() + "/notes.md", Between(8, 9));
        // Without CLAUDE_CONFIG_DIR, Claude Code keeps .claude.json in $HOME,
        // next to the config dir (the cwd here).
        Make(home + "/.claude.json");
        qunsetenv("CLAUDE_CONFIG_DIR");
        SessionFiles files;
        Feed(files, 8, 9, {{notes, home.toUtf8() + "/.claude.json"}});
        for (const char* name : {"/.credentials.json", "/settings.json",
                                 "/projects/p/transcript.json"}) {
            Feed(files, 8, 9, {{notes, Config().toUtf8() + name}});
        }
        Feed(files, 8, 9);
        FeedPlan(files, Plans());
        QStringList paths;
        for (const SessionFile& file : files.List(home, Config())) {
            paths.append(file.Path.mid(QDir(home).canonicalPath().size() + 1));
        }
        paths.sort();
        QCOMPARE(paths,
                 (QStringList{"config/plans/plan-how-to-add-vectorized-cook.md",
                              "project/notes.md"}));
    }

    // The Write of notes.md (8-9) with its path changed to the job folder of
    // the session, and to that of another one: only the own folder is listed,
    // subfolders too; the rest of the config dir is not.
    void TheJobFolderOfTheSessionIsListed() {
        const QByteArray notes = Cwd().toUtf8() + "/notes.md";
        const QString job = Config() + "/jobs/own-id";
        Make(job + "/plan.md", Between(8, 9));
        Make(job + "/tmp/scratch.md", Between(8, 9));
        Make(Config() + "/jobs/other-id/plan.md", Between(8, 9));
        Make(Config() + "/settings.json", Between(8, 9));
        SessionFiles files;
        for (const QString& path :
             {job + "/plan.md", job + "/tmp/scratch.md",
              Config() + "/jobs/other-id/plan.md", Config() + "/settings.json",
              Config() + "/jobs/own-id/../other-id/plan.md"}) {
            Feed(files, 8, 9, {{notes, path.toUtf8()}});
        }
        std::vector<SessionFile> list = files.List(Cwd(), Config(), "own-id");
        std::ranges::sort(list, {}, &SessionFile::Path);
        QCOMPARE(list.size(), 2U);
        QCOMPARE(list[0].JobPath, "plan.md");
        QCOMPARE(list[1].JobPath, "tmp/scratch.md");
        QVERIFY(!list[0].Plan);
        // Without the id, or with an id that is no one path component, none.
        QVERIFY(files.List(Cwd(), Config()).empty());
        QVERIFY(files.List(Cwd(), Config(), "../jobs/own-id").empty());
        QVERIFY(files.List(Cwd(), Config(), "other-id/..").empty());
        // The mtime rule is the cwd's: a file older than the record is out.
        Make(job + "/plan.md", Between(8, 9).addSecs(-3600));
        QCOMPARE(files.List(Cwd(), Config(), "own-id").size(), 1U);
    }

    // The files of Claude Code in the job folder are not listed, though named.
    void TheServiceFilesOfTheJobFolderAreNotListed() {
        const QByteArray notes = Cwd().toUtf8() + "/notes.md";
        const QString job = Config() + "/jobs/own-id";
        Make(job + "/state.json", Between(8, 9));
        Make(job + "/timeline.jsonl", Between(8, 9));
        Make(job + "/plan.md", Between(8, 9));
        Make(job + "/tmp/state.json", Between(8, 9));
        SessionFiles files;
        for (const QString& name :
             {"state.json", "timeline.jsonl", "plan.md", "tmp/state.json"}) {
            Feed(files, 8, 9, {{notes, (job + "/" + name).toUtf8()}});
        }
        std::vector<SessionFile> list = files.List(Cwd(), Config(), "own-id");
        std::ranges::sort(list, {}, &SessionFile::Path);
        QCOMPARE(list.size(), 2U);
        QCOMPARE(list[0].JobPath, "plan.md");
        QCOMPARE(list[1].JobPath, "tmp/state.json");
    }

    // An id of `.` or `..` would make the config dir the job folder.
    void ADotIdGivesNoJobFolder() {
        const QByteArray notes = Cwd().toUtf8() + "/notes.md";
        Make(Config() + "/settings.json", Between(8, 9));
        QVERIFY(QDir().mkpath(Config() + "/jobs"));
        SessionFiles files;
        Feed(files, 8, 9, {{notes, (Config() + "/settings.json").toUtf8()}});
        QVERIFY(files.List(Cwd(), Config(), "..").empty());
        QVERIFY(files.List(Cwd(), Config(), ".").empty());
    }

    // A job folder that is a symlink out of config/jobs is no job folder.
    void AJobFolderThatIsASymlinkOutIsRejected() {
        const QByteArray notes = Cwd().toUtf8() + "/notes.md";
        Make(Elsewhere() + "/dir/plan.md", Between(8, 9));
        QVERIFY(QDir().mkpath(Config() + "/jobs"));
        QVERIFY(QFile::link(Elsewhere() + "/dir", Config() + "/jobs/own-id"));
        SessionFiles files;
        Feed(files, 8, 9,
             {{notes, (Config() + "/jobs/own-id/plan.md").toUtf8()}});
        QVERIFY(files.List(Cwd(), Config(), "own-id").empty());
    }

    // `jobs` itself a symlink (a moved job store): the folder of the job is
    // still found, its files are canonical beyond the link.
    void AJobsFolderThatIsASymlinkStillHasItsJobFolder() {
        Make(Elsewhere() + "/store/own-id/plan.md", Between(8, 9));
        QVERIFY(QDir().mkpath(Config()));
        QVERIFY(QFile::link(Elsewhere() + "/store", Config() + "/jobs"));
        SessionFiles files;
        Feed(files, 8, 9,
             {{Cwd().toUtf8() + "/notes.md",
               (Config() + "/jobs/own-id/plan.md").toUtf8()}});
        const std::vector<SessionFile> list =
            files.List(Cwd(), Config(), "own-id");
        QCOMPARE(list.size(), 1U);
        QCOMPARE(list[0].JobPath, "plan.md");
    }

    // The job folder named by the variable of the shell, in a Bash command.
    void TheJobDirVariableInACommandIsExpanded() {
        const QString job = Config() + "/jobs/own-id";
        Make(job + "/plan.md", Between(2, 3));
        for (const QString& spelling : {QStringLiteral("$CLAUDE_JOB_DIR"),
                                        QStringLiteral("${CLAUDE_JOB_DIR}")}) {
            SessionFiles files;
            files.Feed(WithCommand(2, "cp a.md \"" + spelling + "/plan.md\""));
            const QList<QByteArray> lines = Lines();
            files.Feed(lines.at(3));
            const std::vector<SessionFile> list =
                files.List(Cwd(), Config(), "own-id");
            QCOMPARE(list.size(), 1U);
            QCOMPARE(list[0].JobPath, "plan.md");
            // Another session has no such folder to expand to.
            QVERIFY(files.List(Cwd(), Config(), "other-id").empty());
        }
    }

    // The Write of notes.md (8-9), then a later Bash result that lists more
    // names than List checks: a new Write of notes.md brings it back.
    void AFileWrittenAgainIsCheckedAmongManyNames() {
        Make(Cwd() + "/notes.md", Between(8, 9));
        SessionFiles files;
        Feed(files, 8, 9);
        files.Feed(ManyNames(SessionFiles::MAX_CHECKED + 1, 16, "o"));
        QVERIFY(files.List(Cwd()).empty());
        files.Feed(Restamped(Lines().at(8), 17));
        QCOMPARE(Names(files.List(Cwd())), (QStringList{"notes.md"}));
    }

    // The same when the names are evicted, not left unchecked: a file that
    // is written again is not among the oldest quarter.
    void AFileWrittenAgainSurvivesTheEviction() {
        Make(Cwd() + "/notes.md", Between(8, 9));
        SessionFiles files;
        Feed(files, 8, 9);
        files.Feed(ManyNames(SessionFiles::MAX_NAMES - 10, 16, "o"));
        files.Feed(Restamped(Lines().at(8), 17));
        files.Feed(ManyNames(50, 17, "p"));
        QCOMPARE(Names(files.List(Cwd())), (QStringList{"notes.md"}));
    }

    // The Bash call of record 0 with a command of 205 names.
    void TheListIsNewestFirstAndCapped() {
        QString command;
        for (int i = 0; i < 205; ++i) {
            const QString name = QStringLiteral("img/%1.png").arg(i);
            Make(Cwd() + "/" + name, Time(2027).addSecs(i));
            command += " " + name;
        }
        SessionFiles files;
        files.Feed(WithCommand(0, command));
        const std::vector<SessionFile> list = files.List(Cwd());
        QCOMPARE(list.size(), SessionFiles::MAX_FILES);
        QVERIFY(list.front().Path.endsWith("/img/204.png"));
        QVERIFY(list.back().Path.endsWith("/img/5.png"));
        QVERIFY(std::ranges::is_sorted(
            list, [](const SessionFile& a, const SessionFile& b) {
                return a.Mtime > b.Mtime;
            }));
    }

    // A call of record 0 that names more files than the session keeps names,
    // then the real copy (2-3), which comes later: the oldest are dropped, and
    // the copy still shows.
    void TheOldestNamesGiveWayToNewOnes() {
        QString command;
        for (int i = 0; i < SessionFiles::MAX_NAMES + 100; ++i) {
            command += QStringLiteral(" n%1.png").arg(i);
        }
        Make(Cwd() + "/out/shot.png", Between(2, 3));
        SessionFiles files;
        files.Feed(WithCommand(0, command));
        Feed(files, 2, 3);
        QCOMPARE(Names(files.List(Cwd())), (QStringList{"out/shot.png"}));
    }

    void ALineWithNoExtensionOrNoTimestampIsSkipped() {
        Make(Cwd() + "/out/chart.csv");
        SessionFiles files;
        files.Feed("not json .png");
        // Record 0 with no timestamp.
        QJsonObject record = QJsonDocument::fromJson(Lines().at(0)).object();
        record.remove("timestamp");
        files.Feed(QJsonDocument(record).toJson(QJsonDocument::Compact));
        QVERIFY(files.List(Cwd()).empty());
    }

    // The changes of a busy session (every 30 ms, for as long as the test
    // waits) do not hold back the check of another: a change of s3's
    // transcript is published within the debounce, whatever s2 does.
    void ABusySessionDoesNotStarveAnother() {
        QVERIFY(QDir().mkpath(Cwd()));
        qputenv("CLAUDE_CONFIG_DIR", Config().toUtf8());
        const QString folder =
            Config() + "/projects/" + MungedDirectory(Cwd()) + "/";
        const QString s2 =
            folder + "00000000-0000-4000-8000-000000000002.jsonl";
        const QString s3 =
            folder + "00000000-0000-4000-8000-000000000003.jsonl";
        for (const QString& path : {s2, s3}) {
            Make(path);
        }
        QList<std::pair<QString, QJsonObject>> published;
        FilesSessions sessions([&](const QString& name, const QJsonObject& p) {
            published.append({name, p});
        });
        std::vector<Session> listing;
        for (const char* id : {"s2", "s3"}) {
            Session session;
            session.Id = id;
            session.WorkingDirectory = Cwd();
            session.TranscriptId =
                QFileInfo(id == QByteArray("s2") ? s2 : s3).completeBaseName();
            listing.push_back(session);
        }
        sessions.OnListing(listing);
        QVERIFY(sessions.Open("s2").has_value());
        QVERIFY(sessions.Open("s3").has_value());
        Make(Cwd() + "/out/chart.csv", Between(0, 1));
        QFile file(s3);
        QVERIFY(file.open(QIODevice::WriteOnly));
        for (const QByteArray& line : Lines().mid(0, 2)) {
            file.write(line + '\n');
        }
        QVERIFY(file.flush());
        QTimer busy;
        connect(&busy, &QTimer::timeout, this, [&] { sessions.OnChanged(s2); });
        busy.start(30);
        sessions.OnChanged(s3);
        QTRY_VERIFY_WITH_TIMEOUT(!published.isEmpty(), 10'000);
        QCOMPARE(published.first().first, "claude.files.s3.changed");
    }

    // The id of the session in the listing is the name of its job folder: its
    // file is in the answer, as a `job` one with its path in the folder; the
    // job folder of another session is not.
    void TheSessionIdIsTheJobFolder() {
        QVERIFY(QDir().mkpath(Cwd()));
        qputenv("CLAUDE_CONFIG_DIR", Config().toUtf8());
        const QString transcript =
            Config() + "/projects/" + MungedDirectory(Cwd()) +
            "/00000000-0000-4000-8000-000000000001.jsonl";
        Make(Config() + "/jobs/s1/tmp/plan.md", Between(8, 9));
        Make(Config() + "/jobs/s2/plan.md", Between(8, 9));
        Make(transcript);
        QFile file(transcript);
        QVERIFY(file.open(QIODevice::WriteOnly));
        for (const char* job : {"s1/tmp", "s2"}) {
            QByteArray text;
            for (const QByteArray& line : Lines().mid(8, 2)) {
                text += line + '\n';
            }
            text.replace(Cwd().toUtf8() + "/notes.md",
                         (Config() + "/jobs/" + job + "/plan.md").toUtf8());
            file.write(text);
        }
        QVERIFY(file.flush());
        FilesSessions sessions([](const QString&, const QJsonObject&) {});
        Session session;
        session.Id = "s1";
        session.WorkingDirectory = Cwd();
        session.TranscriptId = "00000000-0000-4000-8000-000000000001";
        sessions.OnListing({session});
        const auto answer = sessions.Open("s1");
        QVERIFY(answer.has_value());
        const QJsonArray list = answer->toObject().value("files").toArray();
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.at(0).toObject().value("kind").toString(), "job");
        QCOMPARE(list.at(0).toObject().value("jobPath").toString(),
                 "tmp/plan.md");
    }

    // The answer of the backend marks a result, and only it.
    void TheAnswerMarksAResult() {
        qputenv("CLAUDE_CONFIG_DIR", Config().toUtf8());
        const QString transcript =
            Config() + "/projects/" + MungedDirectory(Cwd()) +
            "/00000000-0000-4000-8000-000000000001.jsonl";
        Make(Cwd() + "/probe-report.md", AfterStart(5000));
        Make(Cwd() + "/probe-notes.md", AfterStart(6000));
        Make(transcript);
        QFile file(transcript);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(ReplyLines().join('\n') + '\n');
        QVERIFY(file.flush());
        FilesSessions sessions([](const QString&, const QJsonObject&) {});
        Session session;
        session.Id = "s1";
        session.WorkingDirectory = Cwd();
        session.TranscriptId = "00000000-0000-4000-8000-000000000001";
        sessions.OnListing({session});
        const auto answer = sessions.Open("s1");
        QVERIFY(answer.has_value());
        const QJsonArray list = answer->toObject().value("files").toArray();
        QCOMPARE(list.size(), 2);
        QVERIFY(!list.at(0).toObject().contains("result"));
        QCOMPARE(list.at(1).toObject().value("result"), QJsonValue(true));
    }

    // The captured records: two files of one call, one file of a call after
    // the skill, and the call of a subagent. A shown file needs no time and
    // no reply.
    void TheShownFilesOfTheRealRecordsAreResults() {
        Make(Cwd() + "/probe-out-B/chart.svg", Time(2020));
        Make(Cwd() + "/probe-out-B/summary.md", Time(2020));
        Make(Cwd() + "/docs/design.md", Time(2020));
        SessionFiles files;
        for (const QByteArray& line : ShowLines("show_real.jsonl", Cwd())) {
            files.Feed(line);
        }
        QCOMPARE(Results(files.List(Cwd())),
                 (QStringList{"docs/design.md", "probe-out-B/chart.svg",
                              "probe-out-B/summary.md"}));
        SessionFiles subagent;
        for (const QByteArray& line :
             ShowLines("show_subagent_real.jsonl", Cwd())) {
            subagent.Feed(line);
        }
        QCOMPARE(Results(subagent.List(Cwd())), QStringList{"docs/design.md"});
    }

    // Old, out of the cwd, of the extensions only roost-show lists, with
    // spaces: all shown.
    void AShownFileIsAResultWhateverItsAgePlaceAndName() {
        Make(Elsewhere() + "/my data.parquet", Time(2020));
        Make(Cwd() + "/old report.docx", Time(2020));
        Make(Cwd() + "/CLIP.MP4", Time(2020));
        QCOMPARE(
            InRoot(Shown({Elsewhere() + "/my data.parquet",
                          Cwd() + "/old report.docx", Cwd() + "/CLIP.MP4"})),
            (QStringList{"elsewhere/my data.parquet", "project/CLIP.MP4",
                         "project/old report.docx"}));
    }

    void OnlyTheOutputOfACallOfRoostShowShows() {
        Make(Cwd() + "/a.docx");
        const QString path = Cwd() + "/a.docx";
        for (const char* command :
             {"cat log", "cat roost-show.log", "my-roost-show a",
              "cat /w/roost-show/notes", "grep 'roost-show: ' x",
              "grep 'a|roost-show: ' x", "/w/roost-show/notes",
              "echo roost-show", "A=1 cat roost-show"}) {
            QVERIFY2(Shown({path}, {}, command).empty(), command);
        }
        for (const char* command :
             {"roost-show a", "cd out && roost-show a", "/x/bin/roost-show a",
              "a || roost-show b", "a; roost-show b", "a | roost-show b",
              "(roost-show a)", "a\nroost-show b",
              "A=1 B=\"x y\" ./bin/roost-show a"}) {
            QCOMPARE(Shown({path}, {}, command).size(), 1U);
        }
    }

    void AShownFileOfAClosedPlaceStaysClosed() {
        Make(Config() + "/settings.json");
        Make(Elsewhere() + "/.ssh/key.txt");
        Make(Root_->path() + "/home/Downloads/a.docx");
        const std::vector<SessionFile> list =
            Shown({Config() + "/settings.json", Elsewhere() + "/.ssh/key.txt",
                   Root_->path() + "/home/Downloads/a.docx"},
                  Config());
        QCOMPARE(InRoot(list), GUARDED_FOLDERS
                                   ? QStringList{}
                                   : QStringList{"home/Downloads/a.docx"});
    }

    // The panel offers to open a listed file, and the default app runs or
    // installs these.
    void AShownFileOfAnUnlistedKindIsNotListed() {
        QStringList paths;
        for (const char* name :
             {"a.command", "A.class", "a.jnlp", "a.term", "a.pkg", "a.webloc",
              "a.py", "a.zip", "a.dmg", "a.docm", "noextension", ".docx"}) {
            paths.append(Cwd() + u'/' + name);
            Make(paths.last());
        }
        Make(Cwd() + "/a.workflow/b");
        paths.append(Cwd() + "/a.workflow/b");
        // The name it leads to counts, not the one it is shown by.
        Make(Cwd() + "/real.jar");
        QVERIFY(QFile::link(Cwd() + "/real.jar", Cwd() + "/link.docx"));
        paths.append(Cwd() + "/link.docx");
        QCOMPARE(InRoot(Shown(paths)), QStringList{});
    }

    void AShownFolderGivesItsPicturesWhateverTheirAge() {
        QVERIFY(QDir().mkpath(Cwd()));
        Make(Elsewhere() + "/my charts/a.png", Time(2020));
        Make(Elsewhere() + "/my charts/notes.md", Time(2020));
        Make(Elsewhere() + "/my charts/deep/b.png", Time(2020));
        QCOMPARE(InRoot(Shown({Elsewhere() + "/my charts"})),
                 QStringList{"elsewhere/my charts/a.png"});
    }

    void AShownCwdGivesItsPictures() {
        Make(Cwd() + "/a.png", Time(2020));
        QCOMPARE(InRoot(Shown({QDir(Cwd()).canonicalPath()})),
                 QStringList{"project/a.png"});
    }

    // The folder of the reply is named later and fills the limit by itself.
    void AShownFolderIsWalkedBeforeTheNamedOnes() {
        Make(Elsewhere() + "/shown/a.png", Time(2020));
        for (int i = 0; i < SessionFiles::MAX_FOLDER_PICTURES; ++i) {
            Make(Cwd() + QString("/named/%1.png").arg(i), Time(2031));
        }
        SessionFiles files;
        FeedShow(files, "roost-show: " + Elsewhere() + "/shown\n");
        files.Feed(
            Reply("Charts are in `named/`.",
                  {{"timestamp", Time(2031).toString(Qt::ISODateWithMs)}}));
        const QStringList found = InRoot(files.List(Cwd()));
        QCOMPARE(found.size(), SessionFiles::MAX_FOLDER_PICTURES);
        QVERIFY(found.contains("elsewhere/shown/a.png"));
    }

    void TheScriptRefusesANewlineAndTakesADash_data() {
        QTest::addColumn<QString>("shell");
        QTest::newRow("sh") << "/bin/sh";
        if (QFile::exists("/bin/dash")) {
            QTest::newRow("dash") << "/bin/dash";
        }
    }

    void TheScriptRefusesANewlineAndTakesADash() {
        QFETCH(QString, shell);
        Make(Cwd() + "/-/a.png");
        Make(Cwd() + "/two\nlines.md");
        Make(Cwd() + "/two\nfolders/a.md");
        QVERIFY(QFile::link(Cwd() + "/two\nfolders", Cwd() + "/link"));
        const QString root = QDir(Cwd()).canonicalPath();
        const auto [output, code] = RunShow(Cwd(), {"-"}, shell);
        QCOMPARE(code, 0);
        QCOMPARE(output, QString("roost-show: %1/-\n").arg(root));
        // The last is no file, with a backslash that `echo` of dash would turn
        // into a newline.
        for (const char* name :
             {"two\nlines.md", "link", "no\nsuch", "no\\nsuch"}) {
            QString errors;
            QCOMPARE(RunShow(Cwd(), {name}, shell, &errors),
                     (std::pair<QString, int>{QString(), 1}));
            QCOMPARE(errors.count(u'\n'), 1);
        }
    }

    void TheScriptPrintsAbsolutePaths() {
        Make(Cwd() + "/sub/my report.md");
        Make(Cwd() + "/sub/-x.csv");
        const QString root = QDir(Cwd()).canonicalPath();
        const auto [output, code] = RunShow(
            Cwd() + "/sub", {"my report.md", "-x.csv", "missing.md", "../sub"});
        QCOMPARE(code, 1);
        QCOMPARE(output, QString("roost-show: %1/sub/my report.md\n"
                                 "roost-show: %1/sub/-x.csv\n"
                                 "roost-show: %1/sub\n")
                             .arg(root));
        QCOMPARE(RunShow(Cwd(), {}), (std::pair<QString, int>{QString(), 2}));
        QVERIFY(
            QFileInfo(MARKETPLACE_DIR "/roost/bin/roost-show").isExecutable());
    }

    // Not above projects/ of the config dir, which holds more than the
    // transcripts of a session whose transcript is not there yet.
    void TheWatcherStaysInProjects() {
        QVERIFY(QDir().mkpath(Config()));
        QVERIFY(QDir().mkpath(Cwd()));
        qputenv("CLAUDE_CONFIG_DIR", Config().toUtf8());
        FilesSessions sessions([](const QString&, const QJsonObject&) {});
        Session session;
        session.Id = "s1";
        session.WorkingDirectory = Cwd();
        session.TranscriptId = "00000000-0000-4000-8000-000000000001";
        sessions.OnListing({session});
        QVERIFY(sessions.Open("s1").has_value());
        QVERIFY(sessions.Watched().isEmpty());
        // With projects/, its folder for the cwd is the nearest one that is
        // there.
        QVERIFY(QDir().mkpath(Config() + "/projects"));
        sessions.OnListing({session});
        QCOMPARE(sessions.Watched(), QStringList{Config() + "/projects"});
    }
};

QTEST_MAIN(SessionFilesTest)
#include "session_files_test.moc"
