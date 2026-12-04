// The commands of the sessions panel in the shell's window: d, x, r, R and n
// with their confirmations, notices and prompt, and the reopen of a respawned
// session in the terminal. The window, the daemon and the fake `claude` are
// helpers/sessions_window.hpp with a fake `claude` of its own that records what
// it is asked to do; the panels, the model and the plugin are the real ones.
// HOME is a temporary directory, and no real `claude` runs.

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>

#include <signal.h>
#include <unistd.h>

#include <optional>

#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// The keys of the sessions in the document `sessions`.
QString KeyOf(const QString& id) { return "claude/" + id; }

// The session that `claude --bg` starts: not in the fixture.
const QString STARTED = "bg-4e5f6071";

// A fake `claude`, steered by the files next to it.
//   agents    prints agents.json with the cwds of /work moved into this
//             directory, which it makes
//   attach    adds the id to calls, leaves its pid in attach-<id>.pid, and
//             runs fake_tui
//   stop, rm, respawn
//             add "<verb> <id>" to commands; fail with the exit code in
//             <verb>.exit and "No job matching" when that file is there;
//             otherwise end the attach of the id (all of them for --all), as
//             the real claude does, unless <verb>.nokill is there; wait
//             <verb>.sleep seconds after that. `rm` puts rm.agents in place of
//             agents.json when it is there.
//   --bg      adds a line to bg.runs, writes the directory it runs in and its
//             arguments, each whole in brackets, to bg.ran; waits while bg.hold
//             is there; kills its parent (the adapter) when bg.crash is there;
//             fails with bg.exit and the text of bg.stderr, or puts bg.agents
//             in place of agents.json and prints bg.stdout
//   agents    adds a line to agents.polls
constexpr const char* COMMANDS_CLAUDE = R"sh(#!/bin/sh
dir=$(dirname "$0")
verb=$1
argv=; for a in "$@"; do argv="$argv[$a]"; done
if [ "$verb" = --bg ]; then verb=bg; fi
case "$verb" in
agents)
  echo poll >> "$dir/agents.polls"
  mkdir -p "$dir/work/alpha" "$dir/work/beta" "$dir/work/gamma" "$dir/work/delta" "$dir/work/other"
  sed 's|"/work/|"'"$dir"'/work/|g' "$dir/agents.json"
  ;;
attach)
  echo "$2" >> "$dir/calls"
  echo $$ > "$dir/attach-$2.pid"
  cd / && FAKE_TUI_GREETING=$2 exec "$dir/fake_tui"
  ;;
stop|rm|respawn)
  echo "$1 $2" >> "$dir/commands"
  if [ -f "$dir/$1.exit" ]; then
    echo "No job matching '$2'" >&2
    exit $(cat "$dir/$1.exit")
  fi
  if [ ! -f "$dir/$1.nokill" ]; then
    if [ "$2" = --all ]; then pids="$dir"/attach-*.pid; else pids="$dir/attach-$2.pid"; fi
    for pid in $pids; do
      if [ -f "$pid" ]; then kill $(cat "$pid") 2>/dev/null; rm -f "$pid"; fi
    done
  fi
  if [ "$1" = rm ] && [ -f "$dir/rm.agents" ]; then
    mv "$dir/rm.agents" "$dir/agents.json"
  fi
  if [ -f "$dir/$1.sleep" ]; then sleep "$(cat "$dir/$1.sleep")"; fi
  ;;
bg)
  echo run >> "$dir/bg.runs"
  printf '%s\n%s\n' "$(pwd -P)" "$argv" > "$dir/bg.ran"
  while [ -f "$dir/bg.hold" ]; do sleep 0.05; done
  if [ -f "$dir/bg.crash" ]; then kill -9 $PPID; sleep 5; exit 1; fi
  if [ -f "$dir/bg.exit" ]; then
    cat "$dir/bg.stderr" >&2
    exit $(cat "$dir/bg.exit")
  fi
  if [ -f "$dir/bg.agents" ]; then mv "$dir/bg.agents" "$dir/agents.json"; fi
  cat "$dir/bg.stdout"
  ;;
*) exit 2 ;;
esac
)sh";

}  // namespace

class SessionsCommandsTest : public SessionsWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    QString TabNowOfList() { return List()->property("tab").toString(); }

    int SessionsCount() { return Singleton_->sessions()->rowCount(); }

    QString BinPath(const QString& name) const {
        return Dir_->filePath("bin/" + name);
    }

    bool Put(const QString& name, const QByteArray& content) const {
        QSaveFile file(BinPath(name));
        return file.open(QIODevice::WriteOnly) && file.write(content) >= 0 &&
               file.commit();
    }

    // The lines of a file the fake claude appends to.
    QStringList Lines(const QString& name) const {
        return QString::fromUtf8(ReadFile(BinPath(name)))
            .split('\n', Qt::SkipEmptyParts);
    }

    QStringList Commands() const { return Lines("commands"); }
    QStringList Calls() const { return Lines("calls"); }

    // The fixture's sessions but `gone`, as JSON for a file of the fake.
    static QByteArray AgentsWithout(const QStringList& gone,
                                    const QJsonObject& added = {}) {
        QJsonArray left;
        for (const QJsonValue& entry :
             QJsonDocument::fromJson(
                 ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")))
                 .array()) {
            if (!gone.contains(entry.toObject().value("id").toString())) {
                left.append(entry);
            }
        }
        if (!added.isEmpty()) {
            left.append(added);
        }
        return QJsonDocument(left).toJson(QJsonDocument::Compact);
    }

    // What `claude agents` lists once STARTED is there.
    static QByteArray AgentsWithStarted() {
        return AgentsWithout({},
                             QJsonObject{{"id", STARTED},
                                         {"cwd", "/work/beta"},
                                         {"kind", "background"},
                                         {"startedAt", qint64{1790150400000}},
                                         {"name", "Do it"},
                                         {"state", "working"},
                                         {"status", "busy"}});
    }

    // The document `sessions` as the daemon finds it at the start.
    bool Seed(const QJsonObject& sections) {
        QJsonObject document = sections;
        document.insert("version", 1);
        if (!QDir().mkpath(Dir_->filePath("config"))) {
            return false;
        }
        QSaveFile file(Dir_->filePath("config/sessions.json"));
        return file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(document).toJson()) >= 0 &&
               file.commit();
    }

    void Start(const QJsonObject& sections = {}, int rows = 4) {
        if (!sections.isEmpty()) {
            QVERIFY(Seed(sections));
        }
        Boot(rows, COMMANDS_CLAUDE);
    }

    QQuickItem* Part(const QString& name) {
        return PanelOf(LIST)->findChild<QQuickItem*>(name);
    }

    bool Shown(const QString& name) { return Part(name)->isVisible(); }
    QString TextOf(const QString& name) {
        return Part(name)->property("text").toString();
    }

    // The dialog that asks before a command that cannot be taken back.
    bool Asking() {
        const QObject* const dialog =
            PanelOf(LIST)->findChild<QObject*>("sessionsQuestionDialog");
        return dialog != nullptr && dialog->property("visible").toBool();
    }
    // The title and the text of the open dialog; empty while it is closed.
    QString Confirm() {
        return Asking() ? TextOf("sessionsQuestionTitle") + "\n" +
                              TextOf("sessionsQuestionText")
                        : QString();
    }
    QString AskButton() { return TextOf("sessionsQuestionButton"); }
    bool HasTheKeyboard(const QString& part) {
        const QQuickItem* const item = Part(part);
        return item != nullptr && Window()->activeFocusItem() == item;
    }
    bool CancelHasTheKeyboard() {
        return HasTheKeyboard("sessionsQuestionCancel");
    }
    bool AnswerHasTheKeyboard() {
        return HasTheKeyboard("sessionsQuestionButton");
    }
    bool ListHasTheKeyboard() { return ListView()->hasActiveFocus(); }
    // The key that asks, and the wait for the dialog with the keyboard on
    // Cancel.
    void Ask(Qt::Key key, Qt::KeyboardModifiers modifiers = {}) {
        Press(key, modifiers);
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(CancelHasTheKeyboard(), TIMEOUT_MS);
    }
    // Tab from Cancel to the main button and Space on it.
    void Answer() {
        Press(Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(AnswerHasTheKeyboard(), TIMEOUT_MS);
        Press(Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
    }
    // Enter on Cancel and Esc: the dialog closes and the list has the
    // keyboard.
    void Decline(Qt::Key key) {
        Press(key);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListHasTheKeyboard(), TIMEOUT_MS);
    }
    QString Notice() {
        return Shown("sessionsNotice") ? TextOf("sessionsNotice") : QString();
    }
    // The failure of a command, which has its own line under the notice.
    QString Failure() {
        const QQuickItem* const line = Part("sessionsError");
        return line != nullptr && line->isVisible()
                   ? line->property("text").toString()
                   : QString();
    }
    // A delete that fails: waits for its line on the failure line.
    void FailADelete() {
        QVERIFY(Put("rm.exit", "1"));
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression("^sessions: Not deleted: "));
        AskAndConfirm(Qt::Key_D);
        QTRY_VERIFY_WITH_TIMEOUT(Failure().startsWith("Not deleted: "),
                                 TIMEOUT_MS);
    }
    // Calls a function of the panel, as the panel does itself.
    QVariant CallPanel(const char* function, const QVariant& argument) {
        QVariant returned;
        const bool called = QMetaObject::invokeMethod(
            PanelOf(LIST), function, Q_RETURN_ARG(QVariant, returned),
            Q_ARG(QVariant, argument));
        return called ? returned : QVariant(QStringLiteral("not called"));
    }
    bool Prompting() { return Shown("sessionsPrompt"); }
    QString PromptLabel() { return TextOf("sessionsPromptLabel"); }
    QString PromptText() { return TextOf("sessionsPromptInput"); }
    // The number the panel gives each start of a session and each prompt it
    // opens or ends (`promptStart`): it stays while the prompt only refuses.
    int PromptStarts() {
        return PanelOf(LIST)->property("promptStart").toInt();
    }

    int Unread() {
        return List()->property("counts").toMap().value("unread").toInt();
    }

    void MoveTo(const QString& id) {
        for (int step = 0; step < 8 && CursorId() != id; ++step) {
            Press(Qt::Key_Down);
        }
        QCOMPARE(CursorId(), id);
    }

    // d, x or r, then Tab to the main button and Space; waits for the dialog
    // to be on screen first.
    void AskAndConfirm(Qt::Key key, Qt::KeyboardModifiers modifiers = {}) {
        Ask(key, modifiers);
        if (QTest::currentTestFailed()) {
            return;
        }
        Answer();
    }

    // The Directory step of n, with the default it was prefilled with kept by
    // Enter: the Category step follows.
    void KeepTheDirectory() {
        QTRY_COMPARE_WITH_TIMEOUT(PromptLabel(), QString("Directory:"),
                                  TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(PromptLabel(), QString("Category:"),
                                  TIMEOUT_MS);
    }

    // n with the task typed and Enter pressed: the prompt is on the Directory
    // step.
    void OpenTheDirectoryStep(const QString& task) {
        Press(Qt::Key_N);
        QTRY_VERIFY_WITH_TIMEOUT(Prompting(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Part("sessionsPromptInput")->hasActiveFocus(),
                                 TIMEOUT_MS);
        Type(task);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(PromptLabel(), QString("Directory:"),
                                  TIMEOUT_MS);
    }

    // The input of the prompt emptied by Backspace, then `text` typed.
    void Retype(const QString& text) {
        const int limit = static_cast<int>(PromptText().size()) + 8;
        for (int i = 0; i < limit && !PromptText().isEmpty(); ++i) {
            Press(Qt::Key_Backspace);
        }
        QVERIFY2(PromptText().isEmpty(),
                 "the prompt input did not empty by Backspace");
        Type(text);
    }

    // Enter on the Directory step with `typed` in it: the prompt stays on the
    // step with `reason` under the input, and the task is kept for the steps
    // that follow.
    void VerifyDirectoryRefused(const QString& typed, const QString& reason) {
        const int starts = PromptStarts();
        Retype(typed);
        QCOMPARE(PromptText(), typed);
        // Editing the text took the reason of the earlier refusal away.
        QVERIFY(PromptProblem().isEmpty());
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(PromptProblem().contains(reason), TIMEOUT_MS);
        // No start was made for it: the panel numbers each start it sends.
        QCOMPARE(PromptStarts(), starts);
        QVERIFY(!PanelOf(LIST)->property("promptStarting").toBool());
        QVERIFY(Prompting());
        QCOMPARE(PromptLabel(), QString("Directory:"));
        QCOMPARE(PromptText(), typed);
        QVERIFY(Part("sessionsPromptInput")->hasActiveFocus());
        QVERIFY(Notice().isEmpty());
    }

    // n with the task and the category as typed, ending with the Enters.
    void StartNewSession(const QString& task, const QString& category = {}) {
        Press(Qt::Key_N);
        QTRY_VERIFY_WITH_TIMEOUT(Prompting(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Part("sessionsPromptInput")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QCOMPARE(PromptLabel(), QString("Task:"));
        Type(task);
        Press(Qt::Key_Return);
        KeepTheDirectory();
        if (!category.isEmpty()) {
            Type(category);
        }
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
    }

    // n with the task and the category typed and both Enters pressed, the
    // answer of the agent not waited for.
    void TypeNewSession(const QString& task, const QString& category = {}) {
        Press(Qt::Key_N);
        QTRY_VERIFY_WITH_TIMEOUT(Prompting(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Part("sessionsPromptInput")->hasActiveFocus(),
                                 TIMEOUT_MS);
        Type(task);
        Press(Qt::Key_Return);
        KeepTheDirectory();
        if (!category.isEmpty()) {
            Type(category);
        }
        Press(Qt::Key_Return);
    }

    // The reason the prompt shows for a start that failed.
    QString PromptProblem() {
        const QQuickItem* const problem = Part("sessionsPromptProblem");
        return problem != nullptr && problem->isVisible()
                   ? problem->property("text").toString()
                   : QString();
    }

    // The prompt after a failed start: open on the task as typed, with the
    // reason in it and no notice in the footer.
    void VerifyPromptKeepsTheTask(const QString& task, const QString& reason) {
        QTRY_VERIFY_WITH_TIMEOUT(PromptProblem().contains(reason), TIMEOUT_MS);
        QVERIFY(Prompting());
        QCOMPARE(PromptLabel(), QString("Task:"));
        QCOMPARE(PromptText(), task);
        QVERIFY(Part("sessionsPromptInput")->hasActiveFocus());
        QVERIFY(Notice().isEmpty());
        QCOMPARE(Count(), 4);
    }

    int Runs() const { return static_cast<int>(Lines("bg.runs").size()); }

    int Polls() const { return static_cast<int>(Lines("agents.polls").size()); }

    // Typed text: a press of each character, to whatever has the focus.
    void Type(const QString& text) {
        for (const QChar c : text) {
            QTest::sendKeyEvent(QTest::Click, Window(),
                                static_cast<Qt::Key>(c.toUpper().unicode()),
                                QString(c), Qt::NoModifier);
        }
    }

    // The cwd and the arguments the fake claude was started with by --bg.
    QStringList BgRan() const { return Lines("bg.ran"); }

    static QString Canonical(const QString& path) {
        return QFileInfo(path).canonicalFilePath();
    }

    // The session in the terminal, open and settled; the keyboard back in the
    // list.
    void OpenAndBack(int session) {
        Watch();
        OpenRow(session);
        BackToList();
    }

    // The pid the fake claude left for the attach of the session.
    qint64 AttachPid(const QString& id) const {
        return ReadFile(BinPath("attach-" + id + ".pid"))
            .trimmed()
            .toLongLong();
    }

    // A document of the stored `sessions` holds nothing of the session.
    bool StoredHas(const QString& id) {
        return QJsonDocument(StoredDocument())
            .toJson()
            .contains(KeyOf(id).toUtf8());
    }

    // The dialog of a command that cannot be taken back: it has the main
    // button of the command and the keyboard on Cancel; Enter on Cancel and
    // Esc close it, the keyboard goes back to the list, and nothing is sent
    // (the command that follows, whose answer comes after anything the
    // declined one could have sent, is the only one that ran); Tab to the main
    // button and Space send the command.
    struct Question {
        Qt::Key Key;
        Qt::KeyboardModifiers Modifiers;
        QString Button;
        QString Heading;
        // What the command sends when it is answered.
        QString Command;
        // The command that serves as the barrier, and what it sends.
        Qt::Key Follow;
        Qt::KeyboardModifiers FollowModifiers;
        QString FollowCommand;
    };

    void VerifyTheQuestion(const Question& question) {
        Ask(question.Key, question.Modifiers);
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(AskButton(), question.Button);
        QVERIFY2(Confirm().contains(question.Heading), qPrintable(Confirm()));
        Decline(Qt::Key_Return);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(SelectedId().isEmpty());
        QCOMPARE(CursorId(), ALPHA);

        Ask(question.Key, question.Modifiers);
        if (QTest::currentTestFailed()) {
            return;
        }
        Decline(Qt::Key_Escape);
        if (QTest::currentTestFailed()) {
            return;
        }

        AskAndConfirm(question.Follow, question.FollowModifiers);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            Commands(), QStringList{question.FollowCommand}, TIMEOUT_MS);

        AskAndConfirm(question.Key, question.Modifiers);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            Commands(), (QStringList{question.FollowCommand, question.Command}),
            TIMEOUT_MS);
        // The keyboard is back in the list.
        QTRY_VERIFY_WITH_TIMEOUT(ListHasTheKeyboard(), TIMEOUT_MS);
    }

private slots:
    void init() {
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
    }

    void cleanup() {
        Teardown();
        Home_.reset();
    }

    void DAsksInTheDialogAndEnterOnCancelDoesNotDelete() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        VerifyTheQuestion({Qt::Key_D,
                           {},
                           "Delete",
                           "Delete \"Fix the flaky test\"?",
                           "rm " + ALPHA,
                           Qt::Key_R,
                           {},
                           "respawn " + ALPHA});
    }

    void RAsksInTheDialogAndEnterOnCancelDoesNotRespawn() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        VerifyTheQuestion({Qt::Key_R,
                           {},
                           "Respawn",
                           "Respawn \"Fix the flaky test\"?",
                           "respawn " + ALPHA,
                           Qt::Key_R,
                           Qt::ShiftModifier,
                           "respawn --all"});
    }

    void ShiftRAsksInTheDialogAndEnterOnCancelDoesNotRespawnAll() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        VerifyTheQuestion({Qt::Key_R,
                           Qt::ShiftModifier,
                           "Respawn all",
                           "Respawn all sessions?",
                           "respawn --all",
                           Qt::Key_R,
                           {},
                           "respawn " + ALPHA});
    }

    void XWithAStopAsksInTheDialogAndEnterOnCancelDoesNotArchive() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        VerifyTheQuestion({Qt::Key_X,
                           {},
                           "Archive and stop",
                           "Archive \"Fix the flaky test\"?",
                           "stop " + ALPHA,
                           Qt::Key_R,
                           {},
                           "respawn " + ALPHA});
        // The answer archived the session.
        QTRY_COMPARE_WITH_TIMEOUT(StoredDocument().value("archived").toArray(),
                                  QJsonArray{KeyOf(ALPHA)}, TIMEOUT_MS);
    }

    void ADeletedSessionStaysKnownWhileListedAndIsForgottenOnceGone() {
        FailOnWarnings();
        Start(QJsonObject{{"names", QJsonObject{{KeyOf(GAMMA), "Cleanup"}}},
                          {"categories", QJsonObject{{KeyOf(GAMMA), "Ops"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        // The list claude prints right after rm still has the session: the
        // adapter reports a removal with a later list, which the case sends.
        QVERIFY(Put("rm.agents", AgentsWithout({})));
        MoveTo(GAMMA);

        Ask(Qt::Key_D);
        QVERIFY(Confirm().contains("Cleanup"));
        Answer();

        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"rm " + GAMMA},
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("deleted"), TIMEOUT_MS);
        // Answered, but still listed: the list keeps what it knows of it, or
        // it would take the session for a new one.
        QVERIFY(Put(
            "agents.json",
            AgentsWithout({}, QJsonObject{{"id", STARTED},
                                          {"cwd", "/work/beta"},
                                          {"kind", "background"},
                                          {"startedAt", qint64{1790150400000}},
                                          {"name", "Do it"},
                                          {"state", "done"},
                                          {"status", "idle"}})));
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QVERIFY(Ids().contains(GAMMA));
        QVERIFY(StoredHas(GAMMA));
        QCOMPARE(Role(ViewRow(static_cast<int>(Ids().indexOf(GAMMA))), "title")
                     .toString(),
                 QString("Cleanup"));

        QVERIFY(Put("agents.json", AgentsWithout({GAMMA})));

        QTRY_COMPARE_WITH_TIMEOUT(Ids(), (QStringList{ALPHA, BETA, DELTA}),
                                  TIMEOUT_MS);
        // Gone from Roost.sessions: the document is cleaned.
        QTRY_VERIFY_WITH_TIMEOUT(!StoredHas(GAMMA), TIMEOUT_MS);
        QCOMPARE(Unread(), 0);
    }

    // The command that takes the window elsewhere closes the question without
    // an answer and opens nothing; nothing is sent (the command that follows,
    // answered after anything the dropped one could have sent, is the only one
    // that ran).
    void SessionsOpenWhileTheQuestionWaitsDropsItAndSendsNothing() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Ask(Qt::Key_D);
        if (QTest::currentTestFailed()) {
            return;
        }

        const QFuture<rpc::Result> ran = Api_->Commands().Run(
            "sessions.open", QJsonObject{{"agent", "claude"}, {"id", BETA}});
        QTRY_VERIFY_WITH_TIMEOUT(ran.isFinished(), TIMEOUT_MS);
        QVERIFY(ran.result().has_value());
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListHasTheKeyboard(), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QVERIFY(SelectedId().isEmpty());

        AskAndConfirm(Qt::Key_R);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn " + ALPHA},
                                  TIMEOUT_MS);
    }

    // The answer of the plugin list comes after the key: the help opened in
    // between is not covered by the dialog.
    void AQuestionDoesNotOpenOverTheHelp() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        // The question is asked while the help is open, as a key pressed
        // before it would be answered after it; the key itself cannot: the
        // help takes every key.
        QVERIFY(PanelOf(LIST)->setProperty("helpOpen", true));
        QVERIFY(QMetaObject::invokeMethod(PanelOf(LIST), "askRespawnAll"));
        WAIT_FOR_EFFECTS();

        QVERIFY(!Asking());
        QVERIFY(PanelOf(LIST)->property("helpOpen").toBool());
        Press(Qt::Key_Question, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!PanelOf(LIST)->property("helpOpen").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(Commands().isEmpty());
    }

    // The keyboard goes back to where it was, not to the list: a question
    // asked while the search field has it (the key and the answer of the
    // plugin list are apart) leaves it there.
    void TheKeyboardReturnsToTheSearchFieldAQuestionCameFrom() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_Slash);
        QTRY_VERIFY_WITH_TIMEOUT(Part("sessionsSearchInput")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(PanelOf(LIST), "askRespawnAll"));
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(CancelHasTheKeyboard(), TIMEOUT_MS);

        Press(Qt::Key_Escape);

        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Part("sessionsSearchInput")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(!ListHasTheKeyboard());
        WAIT_FOR_EFFECTS();
        QVERIFY(Commands().isEmpty());
    }

    // The row the question was about is gone when it is answered: the keyboard
    // is still in the panel's list.
    void TheKeyboardStaysInTheListWhenTheRowAskedAboutIsGone() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("rm.agents", AgentsWithout({ALPHA})));

        AskAndConfirm(Qt::Key_D);

        QTRY_COMPARE_WITH_TIMEOUT(Ids(), (QStringList{BETA, GAMMA, DELTA}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListHasTheKeyboard(), TIMEOUT_MS);
        QVERIFY(PanelOf(LIST)->hasActiveFocus());
    }

    void RussianDThenTabAndSpaceDeletes() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("rm.agents", AgentsWithout({ALPHA})));

        // "в" on the D key (kVK_ANSI_D 0x02, KEY_D + 8).
        PressNative(0x0412, QStringLiteral("в"), 0x02, 40);
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(CancelHasTheKeyboard(), TIMEOUT_MS);
        Answer();

        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"rm " + ALPHA},
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), (QStringList{BETA, GAMMA, DELTA}),
                                  TIMEOUT_MS);
    }

    void AFailedDeleteKeepsTheSession() {
        FailOnWarnings();
        Start(QJsonObject{{"names", QJsonObject{{KeyOf(ALPHA), "Mine"}}},
                          {"categories", QJsonObject{{KeyOf(ALPHA), "Ops"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("rm.exit", "1"));
        // The failure is a line of the log too.
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("^sessions: Not deleted: .*No job matching"));

        AskAndConfirm(Qt::Key_D);

        QTRY_VERIFY_WITH_TIMEOUT(Failure().startsWith("Not deleted: "),
                                 TIMEOUT_MS);
        QVERIFY(Failure().contains("No job matching"));
        QCOMPARE(Commands(), QStringList{"rm " + ALPHA});
        QCOMPARE(Count(), 4);
        QVERIFY(StoredHas(ALPHA));
        QCOMPARE(Role(1, "title").toString(), QString("Mine"));
    }

    void DOnTheOpenSessionClosesItAtOnce() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("rm.agents", AgentsWithout({ALPHA})));
        OpenAndBack(0);
        QCOMPARE(SelectedId(), ALPHA);
        Watch();

        AskAndConfirm(Qt::Key_D);

        // Before the command is answered, the window does not hold it.
        QVERIFY(SelectedId().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("none"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), (QStringList{BETA, GAMMA, DELTA}),
                                  TIMEOUT_MS);
        // Not opened again by anything.
        WAIT_FOR_EFFECTS();
        QVERIFY2(!Opened(), qPrintable(Changes_.join(", ")));
        QCOMPARE(Calls(), QStringList{ALPHA});
    }

    void XStopsAndArchivesAndClosesTheOpenSession() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAndBack(0);

        Ask(Qt::Key_X);
        QVERIFY(Confirm().contains("Fix the flaky test"));
        Answer();

        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"stop " + ALPHA},
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), (QStringList{BETA, GAMMA, DELTA}),
                                  TIMEOUT_MS);
        QVERIFY(SelectedId().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("none"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(StoredDocument().value("archived").toArray(),
                                  QJsonArray{KeyOf(ALPHA)}, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("archived"), TIMEOUT_MS);
        // The session is still listed: archived, not deleted.
        QCOMPARE(SessionsCount(), 4);
    }

    void AFailedStopLeavesItArchivedWithANotice() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("stop.exit", "1"));
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("^sessions: Not stopped: .*No job matching"));

        AskAndConfirm(Qt::Key_X);

        QTRY_VERIFY_WITH_TIMEOUT(Failure().startsWith("Not stopped: "),
                                 TIMEOUT_MS);
        QVERIFY(Failure().contains("No job matching"));
        QTRY_COMPARE_WITH_TIMEOUT(StoredDocument().value("archived").toArray(),
                                  QJsonArray{KeyOf(ALPHA)}, TIMEOUT_MS);
        QCOMPARE(Ids(), (QStringList{BETA, GAMMA, DELTA}));
    }

    void XInTheArchiveRestoresWithoutAsking() {
        FailOnWarnings();
        Start(QJsonObject{{"archived", QJsonArray{KeyOf(GAMMA)}}}, 3);
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_V);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), (QStringList{GAMMA}), TIMEOUT_MS);

        Press(Qt::Key_X);

        QTRY_COMPARE_WITH_TIMEOUT(Ids(), QStringList{}, TIMEOUT_MS);
        QVERIFY(Confirm().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(StoredDocument().value("archived").toArray(),
                                  QJsonArray{}, TIMEOUT_MS);
        Press(Qt::Key_V);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), ORDER, TIMEOUT_MS);
        // No command ran: the one after is the only one.
        MoveTo(GAMMA);
        AskAndConfirm(Qt::Key_R);
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn " + GAMMA},
                                  TIMEOUT_MS);
    }

    // An archive that stops nothing can be undone, so it asks nothing and the
    // notice says how to undo it. Codex has no `stop`.
    void XWithoutAStopArchivesAtOnceAndSaysHowToUndo() {
        FailOnWarnings();
        const QString id = "codex_fixture";
        const QString cwd = Dir_->filePath("home");
        const ScopedEnv executable("ROOST_CODEX_EXECUTABLE", FAKE_CODEX_PATH);
        const ScopedEnv scenario("ROOST_TEST_SCENARIO", "mixed-panel");
        const ScopedEnv project("ROOST_TEST_PROJECT", cwd.toUtf8());
        Start({}, 5);
        if (QTest::currentTestFailed()) {
            return;
        }
        MoveTo(id);

        Press(Qt::Key_X);
        // No dialog at the press, and none once the answers of everything the
        // key started have come (the plugin list that decides it is one).
        QVERIFY(!Asking());
        WAIT_FOR_EFFECTS();
        QVERIFY(!Asking());

        QTRY_VERIFY_WITH_TIMEOUT(
            Notice().endsWith("\" archived · x in Archive restores"),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredDocument().value("archived").toArray().size(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Ids().contains(id), TIMEOUT_MS);

        // The notice is true: x in the Archive restores it, with no question.
        Press(Qt::Key_V);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), QStringList{id}, TIMEOUT_MS);
        Press(Qt::Key_X);
        QVERIFY(!Asking());
        WAIT_FOR_EFFECTS();
        QVERIFY(!Asking());
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredDocument().value("archived").toArray().size(), 0, TIMEOUT_MS);
    }

    void RAsksThenRespawns() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QSignalSpy respawned(PanelOf(LIST), SIGNAL(respawned(QVariant)));
        MoveTo(BETA);

        Ask(Qt::Key_R);
        QVERIFY(Confirm().contains("Review the PR"));
        QVERIFY(Confirm().contains("Respawn"));
        Answer();

        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn " + BETA},
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Review the PR") &&
                                     Notice().contains("respawned"),
                                 TIMEOUT_MS);
        // It is not the open session, so the terminal is not asked.
        QCOMPARE(respawned.count(), 0);
    }

    void ShiftRCountsWorkingAndRespawnsAll() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }

        Ask(Qt::Key_R, Qt::ShiftModifier);
        QVERIFY2(Confirm().contains("2 running"), qPrintable(Confirm()));
        // The command of the adapter takes the sessions the list hides too.
        QVERIFY2(Confirm().contains("archived"), qPrintable(Confirm()));
        Answer();

        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn --all"},
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Notice(), QString("Respawned all"),
                                  TIMEOUT_MS);
    }

    // The old attach ends, as the real claude ends it, and the window opens
    // the session again by itself: a new attach, with no key.
    void RespawnOfTheOpenSessionReopensIt() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QSignalSpy respawned(PanelOf(LIST), SIGNAL(respawned(QVariant)));
        OpenAndBack(1);
        QTRY_COMPARE_WITH_TIMEOUT(Calls(), QStringList{BETA}, TIMEOUT_MS);
        // The fake writes the pid file after the call, so wait for both.
        QTRY_VERIFY_WITH_TIMEOUT(AttachPid(BETA) > 0, TIMEOUT_MS);
        const auto oldAttach = static_cast<pid_t>(AttachPid(BETA));

        AskAndConfirm(Qt::Key_R);

        QTRY_COMPARE_WITH_TIMEOUT(Calls(), (QStringList{BETA, BETA}),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("open"), TIMEOUT_MS);
        Settle();
        QCOMPARE(respawned.count(), 1);
        QCOMPARE(Commands(), QStringList{"respawn " + BETA});
        // The old attach ended, and the same session is shown again. The
        // status "ended" is not looked for: the panel reopens from inside
        // that very change when the attach ends after the answer, so the
        // observers of the item see "opening" and never "ended". The
        // process says it without the order of the two.
        QVERIFY(::kill(oldAttach, 0) != 0);
        QCOMPARE(SelectedId(), BETA);
        QVERIFY(ScreenNow().contains(Greeting(BETA)));
    }

    // The old attach has ended by the time the command is answered.
    void ReopensWhenTheAttachEndedBeforeTheAnswer() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("respawn.sleep", "1"));
        OpenAndBack(1);

        AskAndConfirm(Qt::Key_R);

        QTRY_COMPARE_WITH_TIMEOUT(Calls(), (QStringList{BETA, BETA}),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("open"), TIMEOUT_MS);
    }

    // The command is answered while the attach is still open; it ends later.
    void ReopensWhenTheAttachEndsAfterTheAnswer() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("respawn.nokill", ""));
        OpenAndBack(1);

        AskAndConfirm(Qt::Key_R);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("respawned"), TIMEOUT_MS);
        QCOMPARE(Status(), QString("open"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls(), QStringList{BETA}, TIMEOUT_MS);

        QCOMPARE(::kill(static_cast<pid_t>(AttachPid(BETA)), SIGTERM), 0);

        QTRY_COMPARE_WITH_TIMEOUT(Calls(), (QStringList{BETA, BETA}),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("open"), TIMEOUT_MS);
    }

    void AnAttachThatEndsMuchLaterIsNotReopened() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("respawn.nokill", ""));
        OpenAndBack(1);
        QVERIFY(PanelOf(TERMINAL)->setProperty("reopenWaitMs", 100));
        QSignalSpy wanted(PanelOf(TERMINAL), SIGNAL(reopenWantedChanged()));

        AskAndConfirm(Qt::Key_R);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("respawned"), TIMEOUT_MS);
        // The attach has to end after the terminal's wish to reopen has lapsed
        // (reopenWaitMs, 100 ms after the respawn): reopenWanted went true
        // and then false.
        QTRY_COMPARE_WITH_TIMEOUT(wanted.count(), 2, TIMEOUT_MS);
        QVERIFY(!PanelOf(TERMINAL)->property("reopenWanted").toBool());
        Watch();
        QCOMPARE(::kill(static_cast<pid_t>(AttachPid(BETA)), SIGTERM), 0);

        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("ended"), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QVERIFY2(!Opened(), qPrintable(Changes_.join(", ")));
        QCOMPARE(Status(), QString("ended"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls(), QStringList{BETA}, TIMEOUT_MS);
    }

    void RespawnOfAnotherSessionLeavesTheOpenOneAlone() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QSignalSpy respawned(PanelOf(LIST), SIGNAL(respawned(QVariant)));
        OpenAndBack(0);
        MoveTo(BETA);

        AskAndConfirm(Qt::Key_R);

        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn " + BETA},
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("respawned"), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QCOMPARE(respawned.count(), 0);
        QCOMPARE(Calls(), QStringList{ALPHA});
        QCOMPARE(Status(), QString("open"));
    }

    void RespawnAllReopensTheOpenSessionWhateverItsState() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        // ALPHA is working: its attach ends and it is opened again.
        OpenAndBack(0);
        AskAndConfirm(Qt::Key_R, Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(Calls(), (QStringList{ALPHA, ALPHA}),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("open"), TIMEOUT_MS);
        Settle();
        QTRY_COMPARE_WITH_TIMEOUT(Notice(), QString("Respawned all"),
                                  TIMEOUT_MS);

        // GAMMA is done: respawn --all ends its attach too, and it is opened
        // again as well.
        BackToList();
        MoveTo(GAMMA);
        PressWhenSettled(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Calls(), (QStringList{ALPHA, ALPHA, GAMMA}),
                                  TIMEOUT_MS);
        BackToList();
        AskAndConfirm(Qt::Key_R, Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(
            Calls(), (QStringList{ALPHA, ALPHA, GAMMA, GAMMA}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("open"), TIMEOUT_MS);
    }

    void CommandKeysUseTheCommandsEachAgentOffers() {
        FailOnWarnings();
        const QString id = "codex_fixture";
        const QString cwd = Dir_->filePath("home");
        const ScopedEnv executable("ROOST_CODEX_EXECUTABLE", FAKE_CODEX_PATH);
        const ScopedEnv scenario("ROOST_TEST_SCENARIO", "mixed-panel");
        const ScopedEnv project("ROOST_TEST_PROJECT", cwd.toUtf8());
        Start({}, 5);
        if (QTest::currentTestFailed()) {
            return;
        }
        MoveTo(id);
        // The refusal is a failure: it stays, and the outcome of another
        // command on the line above it does not go.
        QVERIFY(QMetaObject::invokeMethod(PanelOf(LIST), "showNotice",
                                          Q_ARG(QVariant, QString("Another"))));
        QTRY_COMPARE_WITH_TIMEOUT(Notice(), QString("Another"), TIMEOUT_MS);
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("^sessions: Delete unavailable for codex$"));
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("^sessions: Respawn unavailable for codex$"));

        Press(Qt::Key_D);
        QTRY_COMPARE_WITH_TIMEOUT(
            Failure(), QString("Delete unavailable for codex"), TIMEOUT_MS);
        QCOMPARE(Notice(), QString("Another"));
        QVERIFY(Confirm().isEmpty());
        Press(Qt::Key_R);
        QTRY_COMPARE_WITH_TIMEOUT(
            Failure(), QString("Respawn unavailable for codex"), TIMEOUT_MS);
        QVERIFY(Confirm().isEmpty());
        QVERIFY(Commands().isEmpty());

        AskAndConfirm(Qt::Key_R, Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn --all"},
                                  TIMEOUT_MS);

        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        // These keystrokes go straight to the task input. The command
        // lookup has to wait for submit, so d and x cannot act on the list.
        Press(Qt::Key_N);
        QVERIFY(Prompting());
        QVERIFY(Part("sessionsPromptInput")->hasActiveFocus());
        Type("dx do it");
        QCOMPARE(PromptText(), QString("dx do it"));
        QVERIFY(Confirm().isEmpty());
        Press(Qt::Key_Return);
        KeepTheDirectory();
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)), Canonical(cwd));
        QCOMPARE(BgRan().value(1), QString("[--bg][--][dx do it]"));
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Do it"), TIMEOUT_MS);
    }

    void NStartsASessionInTheCursorsDirectory() {
        FailOnWarnings();
        Start(QJsonObject{{"categories", QJsonObject{{KeyOf(BETA), "Ops"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        QVERIFY(Put("bg.agents", AgentsWithStarted()));
        QSignalSpy activated(PanelOf(LIST), SIGNAL(activated()));
        Watch();
        MoveTo(BETA);

        Press(Qt::Key_N);
        QTRY_VERIFY_WITH_TIMEOUT(Prompting(), TIMEOUT_MS);
        QCOMPARE(PromptLabel(), QString("Task:"));
        Type("do it");
        QCOMPARE(PromptText(), QString("do it"));
        Press(Qt::Key_Return);
        KeepTheDirectory();
        // The category is prefilled with the cursor's.
        QTRY_COMPARE_WITH_TIMEOUT(PromptLabel(), QString("Category:"),
                                  TIMEOUT_MS);
        QCOMPARE(PromptText(), QString("Ops"));
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);

        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)), Canonical(BinPath("work/beta")));
        QCOMPARE(BgRan().value(1), QString("[--bg][--][do it]"));
        // The session is listed with the next list of the agent and is under
        // "Ops"; it is not opened.
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        const int row = ViewRow(static_cast<int>(Ids().indexOf(STARTED)));
        QCOMPARE(Role(row, "category").toString(), QString("Ops"));
        QCOMPARE(CursorId(), BETA);
        QVERIFY(SelectedId().isEmpty());
        QVERIFY(Calls().isEmpty());
        QCOMPARE(activated.count(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(StoredDocument()
                                      .value("categories")
                                      .toObject()
                                      .value(KeyOf(STARTED)),
                                  QJsonValue("Ops"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Do it"), TIMEOUT_MS);
    }

    // The Category step of n is the field of c: a digit in the empty field
    // picks the known category with that number and starts the session.
    void ADigitPicksAKnownCategoryInNsCategoryStep() {
        FailOnWarnings();
        Start(QJsonObject{{"categories", QJsonObject{{KeyOf(BETA), "Ops"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        QVERIFY(Put("bg.agents", AgentsWithStarted()));
        QSignalSpy activated(PanelOf(LIST), SIGNAL(activated()));
        Watch();
        MoveTo(ALPHA);

        Press(Qt::Key_N);
        QTRY_VERIFY_WITH_TIMEOUT(Prompting(), TIMEOUT_MS);
        Type("do it");
        Press(Qt::Key_Return);
        KeepTheDirectory();
        // The session under the cursor has no category: the field is empty.
        QCOMPARE(PromptText(), QString());
        Press(Qt::Key_1);
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(StoredDocument()
                                      .value("categories")
                                      .toObject()
                                      .value(KeyOf(STARTED)),
                                  QJsonValue("Ops"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Do it"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QVERIFY(SelectedId().isEmpty());
        QCOMPARE(activated.count(), 0);
    }

    // n starts the session and announces it; the panel does not open it, move
    // the cursor or take the keyboard.
    void NStartsASessionAndLeavesTheCursorSelectionAndFocusAlone() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        QVERIFY(Put("bg.agents", AgentsWithStarted()));
        QSignalSpy activated(PanelOf(LIST), SIGNAL(activated()));
        Watch();
        MoveTo(BETA);
        const int cursor = Cursor();

        StartNewSession("do it");
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Do it"), TIMEOUT_MS);
        // The session is in the list of the panel itself, not only in
        // Roost.sessions.
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();

        QVERIFY(SelectedId().isEmpty());
        QVERIFY(Calls().isEmpty());
        QCOMPARE(activated.count(), 0);
        QCOMPARE(CursorId(), BETA);
        QCOMPARE(Cursor(), cursor);
        QVERIFY(ListView()->hasActiveFocus());
    }

    // In the archive view the new session is not in the panel's list: it is
    // started and announced, and nothing is opened or switched.
    void NInTheArchiveViewStartsASessionAndOpensNothing() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        QVERIFY(Put("bg.agents", AgentsWithStarted()));
        QSignalSpy activated(PanelOf(LIST), SIGNAL(activated()));
        Watch();
        Press(Qt::Key_V);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), QStringList{}, TIMEOUT_MS);
        const int cursor = Cursor();

        StartNewSession("do it");
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Do it"), TIMEOUT_MS);
        // The session reached Roost.sessions; the view does not list it.
        QTRY_COMPARE_WITH_TIMEOUT(SessionsCount(), 5, TIMEOUT_MS);
        WAIT_FOR_EFFECTS();

        QVERIFY(SelectedId().isEmpty());
        QVERIFY(Calls().isEmpty());
        QCOMPARE(activated.count(), 0);
        QVERIFY(List()->property("viewArchive").toBool());
        QCOMPARE(Cursor(), cursor);
        QVERIFY(ListView()->hasActiveFocus());
    }

    // On the Unread tab the new session (working) is not listed; it is
    // started, and when it turns unread and shows up, it is still not opened.
    void NOnTheUnreadTabStartsASessionAndOpensNothing() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        QVERIFY(Put("bg.agents", AgentsWithStarted()));
        QSignalSpy activated(PanelOf(LIST), SIGNAL(activated()));
        Watch();
        Press(Qt::Key_A);
        Press(Qt::Key_A);
        QTRY_COMPARE_WITH_TIMEOUT(TabNowOfList(), QString("unread"),
                                  TIMEOUT_MS);
        const int cursor = Cursor();
        const QString cursorId = CursorId();

        StartNewSession("do it");
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Do it"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SessionsCount(), 5, TIMEOUT_MS);
        WAIT_FOR_EFFECTS();

        QVERIFY(!Ids().contains(STARTED));
        QVERIFY(SelectedId().isEmpty());
        QVERIFY(Calls().isEmpty());
        QCOMPARE(activated.count(), 0);
        QCOMPARE(TabNowOfList(), QString("unread"));
        QCOMPARE(Cursor(), cursor);
        QCOMPARE(CursorId(), cursorId);
        QVERIFY(ListView()->hasActiveFocus());

        // The session finishes: unread, so the tab lists it now.
        QVERIFY(Put(
            "agents.json",
            AgentsWithout({}, QJsonObject{{"id", STARTED},
                                          {"cwd", "/work/beta"},
                                          {"kind", "background"},
                                          {"startedAt", qint64{1790150400000}},
                                          {"name", "Do it"},
                                          {"state", "done"},
                                          {"status", "idle"}})));
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();

        QVERIFY(SelectedId().isEmpty());
        QVERIFY(Calls().isEmpty());
        QCOMPARE(activated.count(), 0);
        QCOMPARE(TabNowOfList(), QString("unread"));
        // The tab was empty, so its only row is where the cursor has to be.
        QCOMPARE(CursorId(), STARTED);
        QVERIFY(ListView()->hasActiveFocus());
    }

    // The search prompt opened before the session of n appears: the session
    // shows up while the prompt is open, the prompt keeps its text and the
    // keyboard, and nothing is opened.
    void ASessionThatAppearsUnderAnOpenPromptDoesNotTakeItOrOpen() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        QSignalSpy activated(PanelOf(LIST), SIGNAL(activated()));

        StartNewSession("do it");
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Do it"), TIMEOUT_MS);
        Press(Qt::Key_Slash);
        QTRY_VERIFY_WITH_TIMEOUT(Part("sessionsSearchInput")->hasActiveFocus(),
                                 TIMEOUT_MS);
        // A text the new session matches, so that the panel's list has it.
        Type("do");
        QCOMPARE(TextOf("sessionsSearchInput"), QString("do"));

        QVERIFY(Put("agents.json", AgentsWithStarted()));
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();

        QCOMPARE(TextOf("sessionsSearchInput"), QString("do"));
        QVERIFY(Part("sessionsSearchInput")->hasActiveFocus());
        QVERIFY(SelectedId().isEmpty());
        QVERIFY(Calls().isEmpty());
        QCOMPARE(activated.count(), 0);
    }

    // The user opens the new session like any other: cursor on it, Enter.
    void TheNewSessionOpensWhenTheUserMovesToItAndPressesEnter() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        QVERIFY(Put("bg.agents", AgentsWithStarted()));
        Watch();

        StartNewSession("do it");
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QVERIFY(SelectedId().isEmpty());

        MoveTo(STARTED);
        PressWhenSettled(Qt::Key_Return);

        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), STARTED, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls(), QStringList{STARTED}, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("open"), TIMEOUT_MS);
    }

    // A folded header: n takes its category, and there is no session, so the
    // directory is the home directory and the agent is the one that has
    // newSession.
    void NOnAHeaderTakesItsCategory() {
        FailOnWarnings();
        Start(QJsonObject{{"categories", QJsonObject{{KeyOf(BETA), "Ops"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        QVERIFY(Put("bg.agents", AgentsWithStarted()));
        QSignalSpy activated(PanelOf(LIST), SIGNAL(activated()));
        Watch();
        MoveTo(BETA);
        Press(Qt::Key_Z);
        QTRY_COMPARE_WITH_TIMEOUT(Cursor(), ON_HEADER, TIMEOUT_MS);

        Press(Qt::Key_N);
        QTRY_VERIFY_WITH_TIMEOUT(Prompting(), TIMEOUT_MS);
        Type("do it");
        Press(Qt::Key_Return);
        KeepTheDirectory();
        QCOMPARE(PromptText(), QString("Ops"));
        Press(Qt::Key_Return);

        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)),
                 Canonical(Dir_->filePath("home")));
        QTRY_COMPARE_WITH_TIMEOUT(StoredDocument()
                                      .value("categories")
                                      .toObject()
                                      .value(KeyOf(STARTED)),
                                  QJsonValue("Ops"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Do it"), TIMEOUT_MS);
        // The header is folded: the list does not show the session, the
        // model has it.
        QTRY_COMPARE_WITH_TIMEOUT(SessionsCount(), 5, TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QVERIFY(SelectedId().isEmpty());
        QCOMPARE(activated.count(), 0);
        QCOMPARE(Cursor(), ON_HEADER);
    }

    // The Directory step: the directory typed there is the cwd of the new
    // session, with `~` for the home directory expanded.
    void TheDirectoryTypedInTheStepIsTheCwdOfTheSession() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        const QString project = Dir_->filePath("projects/app");
        QVERIFY(QDir().mkpath(project));
        QVERIFY(QDir().mkpath(Dir_->filePath("home/notes")));
        MoveTo(BETA);

        OpenTheDirectoryStep("do it");
        Retype(project);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(PromptLabel(), QString("Category:"),
                                  TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)), Canonical(project));
        QCOMPARE(Runs(), 1);

        // `~/…` is the home directory of the user (HOME of the window).
        QVERIFY(QFile::remove(BinPath("bg.ran")));
        OpenTheDirectoryStep("again");
        Retype("~/notes");
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(PromptLabel(), QString("Category:"),
                                  TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)),
                 Canonical(Dir_->filePath("home/notes")));
        QCOMPARE(BgRan().value(1), QString("[--bg][--][again]"));
    }

    // Enter on the prefilled step keeps today's default: the directory of the
    // session under the cursor, the home directory as `~` on a header.
    void EnterOnThePrefilledDirectoryKeepsTheDefault() {
        FailOnWarnings();
        Start(QJsonObject{{"categories", QJsonObject{{KeyOf(BETA), "Ops"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        MoveTo(BETA);

        OpenTheDirectoryStep("do it");
        QCOMPARE(Canonical(PromptText()), Canonical(BinPath("work/beta")));
        QVERIFY(PromptProblem().isEmpty());
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(PromptLabel(), QString("Category:"),
                                  TIMEOUT_MS);
        Press(Qt::Key_Return);
        // The prompt closes when the agent answers; a key before that goes to
        // the prompt, not to the list.
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)), Canonical(BinPath("work/beta")));

        // On a header the default is the home directory, shown as `~`.
        QVERIFY(QFile::remove(BinPath("bg.ran")));
        Press(Qt::Key_Z);
        QTRY_COMPARE_WITH_TIMEOUT(Cursor(), ON_HEADER, TIMEOUT_MS);
        OpenTheDirectoryStep("home");
        QCOMPARE(PromptText(), QString("~"));
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(PromptLabel(), QString("Category:"),
                                  TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)),
                 Canonical(Dir_->filePath("home")));
    }

    // What cannot be the directory of a session keeps the prompt on the step
    // with the reason and the panel sends no start (`promptStart` stays), until
    // a good directory does: the fake claude has seen the one run at the end.
    // The claude adapter refuses such a directory itself, so a start that
    // leaked would not show in the runs of the fake.
    void ADirectoryThatCannotBeEnteredKeepsThePromptAndStartsNothing() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        const QString project = Dir_->filePath("projects/app");
        QVERIFY(QDir().mkpath(project));
        const QString file = Dir_->filePath("projects/plain.txt");
        QSaveFile plain(file);
        QVERIFY(plain.open(QIODevice::WriteOnly) && plain.commit());
        const QString locked = Dir_->filePath("projects/locked");
        QVERIFY(QDir().mkpath(locked));
        const QFile::Permissions open = QFile::permissions(locked);
        MoveTo(BETA);

        OpenTheDirectoryStep("do it");
        const QString missing = Dir_->filePath("projects/missing");
        VerifyDirectoryRefused(missing, missing + " does not exist");
        VerifyDirectoryRefused(file, file + " is not a directory");
        VerifyDirectoryRefused("projects/app", "is not an absolute path");
        VerifyDirectoryRefused("~nobody/app", "is not an absolute path");
        VerifyDirectoryRefused(
            "~/missing", Dir_->filePath("home/missing") + " does not exist");
        VerifyDirectoryRefused("   ", "No directory");
        // root enters any directory.
        if (geteuid() != 0) {
            QVERIFY(QFile::setPermissions(
                locked, QFile::ReadOwner | QFile::WriteOwner));
            VerifyDirectoryRefused(locked, locked + " cannot be entered");
            // Enterable but not readable: the claude adapter refuses it too.
            QVERIFY(QFile::setPermissions(locked,
                                          QFile::WriteOwner | QFile::ExeOwner));
            VerifyDirectoryRefused(locked, locked + " cannot be read");
            QVERIFY(QFile::setPermissions(locked, open));
        }

        // The same prompt goes on with a directory that can be entered.
        Retype(project);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(PromptLabel(), QString("Category:"),
                                  TIMEOUT_MS);
        QVERIFY(PromptProblem().isEmpty());
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)), Canonical(project));
        QCOMPARE(Runs(), 1);
    }

    // A directory whose name ends with a blank is used as typed, not trimmed.
    void ADirectoryWithATrailingBlankIsUsedAsTyped() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        const QString blank = Dir_->filePath("projects/dir ");
        QVERIFY(QDir().mkpath(blank));
        MoveTo(BETA);

        OpenTheDirectoryStep("do it");
        Retype(blank);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(PromptLabel(), QString("Category:"),
                                  TIMEOUT_MS);
        QVERIFY(PromptProblem().isEmpty());
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(BgRan().value(0), Canonical(blank));
        QVERIFY(BgRan().value(0).endsWith(u' '));
        QCOMPARE(Runs(), 1);
    }

    // A start that fails returns to the task; the directory typed comes back
    // on the next step, not the default.
    void AFailedNewSessionKeepsTheDirectoryTyped() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.exit", "1"));
        QVERIFY(Put("bg.stderr", "claude is broken. Run it by hand.\n"));
        const QString project = Dir_->filePath("projects/app");
        QVERIFY(QDir().mkpath(project));
        MoveTo(BETA);

        OpenTheDirectoryStep("do it");
        Retype(project);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(PromptLabel(), QString("Category:"),
                                  TIMEOUT_MS);
        Press(Qt::Key_Return);
        VerifyPromptKeepsTheTask("do it", "claude is broken");

        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(PromptLabel(), QString("Directory:"),
                                  TIMEOUT_MS);
        QCOMPARE(PromptText(), project);
    }

    void ThePromptKeepsItsTargetAcrossAPoll() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        MoveTo(BETA);
        Press(Qt::Key_N);
        QTRY_VERIFY_WITH_TIMEOUT(Prompting(), TIMEOUT_MS);
        Type("do it");

        // The next list has BETA in another directory.
        // (A change of the state is what the adapter reports.)
        QJsonArray changed;
        for (QJsonValue entry :
             QJsonDocument::fromJson(ReadFile(BinPath("agents.json")))
                 .array()) {
            QJsonObject object = entry.toObject();
            if (object.value("id") == BETA) {
                object.insert("cwd", "/work/other");
                object.insert("state", "done");
            }
            changed.append(object);
        }
        QVERIFY(Put("agents.json",
                    QJsonDocument(changed).toJson(QJsonDocument::Compact)));
        QTRY_VERIFY_WITH_TIMEOUT(
            Role(ViewRow(static_cast<int>(Ids().indexOf(BETA))), "cwd")
                .toString()
                .endsWith("/work/other"),
            TIMEOUT_MS);
        QVERIFY(Prompting());
        QCOMPARE(PromptText(), QString("do it"));

        Press(Qt::Key_Return);
        Press(Qt::Key_Return);
        Press(Qt::Key_Return);

        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)), Canonical(BinPath("work/beta")));
    }

    void AFailedNewSessionKeepsThePromptWithTheTask() {
        FailOnWarnings();
        Start(QJsonObject{{"categories", QJsonObject{{KeyOf(BETA), "Ops"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.exit", "1"));
        QVERIFY(Put("bg.stderr", "claude is broken. Run it by hand.\n"));

        // The cursor starts on the category "Ops", which the step offers; the
        // typed letter is added to it.
        TypeNewSession("do it", "X");

        VerifyPromptKeepsTheTask("do it", "claude is broken");
        QVERIFY(PromptProblem().startsWith("Not started: "));
        QVERIFY(SelectedId().isEmpty());

        // The same prompt starts it once the cause is gone, in the category
        // typed before.
        QVERIFY(QFile::remove(BinPath("bg.exit")));
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        QVERIFY(Put("bg.agents", AgentsWithStarted()));
        Press(Qt::Key_Return);
        KeepTheDirectory();
        QCOMPARE(PromptText(), QString("OpsX"));
        QVERIFY(PromptProblem().isEmpty());
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(StoredDocument()
                                      .value("categories")
                                      .toObject()
                                      .value(KeyOf(STARTED)),
                                  QJsonValue("OpsX"), TIMEOUT_MS);
        QCOMPARE(Runs(), 2);
    }

    void NoAgentThatCanStartKeepsThePromptWithTheTask() {
        FailOnWarnings();
        WithoutCommands_ = {"claude.newSession"};
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }

        TypeNewSession("do it");

        VerifyPromptKeepsTheTask("do it", "No agent can start a session");
        QCOMPARE(Runs(), 0);
    }

    void AStartThatTimesOutKeepsThePromptWithTheTask() {
        FailOnWarnings();
        // The adapter's own limit of a start: the window has none.
        AdapterArgs_ = {"--new-session-timeout-ms", "300"};
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.hold", ""));

        TypeNewSession("do it");

        VerifyPromptKeepsTheTask("do it", "did not finish in 300 ms");
    }

    void AnAnswerWithoutAnIdKeepsThePromptWithTheTask() {
        FailOnWarnings();
        AnswerWithoutSessionId_ = true;
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));

        TypeNewSession("do it");

        VerifyPromptKeepsTheTask("do it", "answered without a session id");
        QCOMPARE(Runs(), 1);
    }

    void ABackendThatExitsDuringTheStartKeepsThePromptWithTheTask() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.crash", ""));

        TypeNewSession("do it");

        VerifyPromptKeepsTheTask("do it", "the backend of claude");
        // The window and roostd are alive, and roostd answers.
        QVERIFY(Window()->isVisible());
        QCOMPARE(Daemon_->state(), QProcess::Running);
        WAIT_FOR_EFFECTS();
        QVERIFY(Prompting());
    }

    void ASecondEnterWhileTheStartRunsStartsNothing() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        QVERIFY(Put("bg.agents", AgentsWithStarted()));
        QVERIFY(Put("bg.hold", ""));

        TypeNewSession("do it");

        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
        QVERIFY(Prompting());
        QTRY_COMPARE_WITH_TIMEOUT(PromptProblem(), QString("Starting…"),
                                  TIMEOUT_MS);
        Press(Qt::Key_Return);
        Press(Qt::Key_Return);
        QVERIFY(Prompting());

        QVERIFY(QFile::remove(BinPath("bg.hold")));
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Do it"), TIMEOUT_MS);
        // Barrier: two more polls of the agents, one of which began after the
        // Enters; a start they had made would have run.
        const int polls = Polls();
        QTRY_VERIFY_WITH_TIMEOUT(Polls() >= polls + 2, TIMEOUT_MS);
        QCOMPARE(Runs(), 1);
    }

    void EscWhileTheStartRunsClosesThePromptAndAFailureComesToTheFooter() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.exit", "1"));
        QVERIFY(Put("bg.stderr", "claude is broken. Run it by hand.\n"));
        QVERIFY(Put("bg.hold", ""));
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("^sessions: Not started: .*claude is broken"));

        TypeNewSession("do it");
        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(PromptProblem(), QString("Starting…"),
                                  TIMEOUT_MS);
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        QVERIFY(QFile::remove(BinPath("bg.hold")));

        QTRY_VERIFY_WITH_TIMEOUT(Failure().startsWith("Not started: "),
                                 TIMEOUT_MS);
        QVERIFY(Failure().contains("claude is broken"));
        QVERIFY(!Prompting());
    }

    void ADigitWhileTheStartRunsChangesNothing() {
        FailOnWarnings();
        Start(QJsonObject{{"categories", QJsonObject{{KeyOf(BETA), "Ops"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.stdout",
                    "backgrounded · " + STARTED.toUtf8() + " · Do it\n"));
        QVERIFY(Put("bg.agents", AgentsWithStarted()));
        QVERIFY(Put("bg.hold", ""));
        MoveTo(ALPHA);

        TypeNewSession("do it");
        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(PromptProblem(), QString("Starting…"),
                                  TIMEOUT_MS);
        // The category of the session under the cursor is empty: a digit
        // would pick the first known one.
        QCOMPARE(PromptText(), QString());
        Press(Qt::Key_1);
        Type("x");

        QCOMPARE(PromptText(), QString());
        QVERIFY(Prompting());

        QVERIFY(QFile::remove(BinPath("bg.hold")));
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        QCOMPARE(Runs(), 1);
    }

    void AReasonIsWrappedByWordsAtTheLeastWidthOfTheList() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString reason =
            "claude is broken. Run it by hand once, accept the trust "
            "dialog of the folder, and start the session again from here, "
            "then wait for the final word of this long reason: LASTWORD";
        QVERIFY(Put("bg.exit", "1"));
        QVERIFY(Put("bg.stderr", reason.toUtf8() + "\n"));
        // The panel at its minimum width.
        QCOMPARE(PanelOf(LIST)->property("minimumWidth").toInt(), 200);
        Window()->resize(Window()->width() / 6, Window()->height());
        QTRY_COMPARE_WITH_TIMEOUT(PanelOf(LIST)->width(), qreal(200),
                                  TIMEOUT_MS);

        TypeNewSession("do it");

        VerifyPromptKeepsTheTask("do it", "LASTWORD");
        const QQuickItem* const problem = Part("sessionsPromptProblem");
        QVERIFY(problem->property("lineCount").toInt() > 1);
    }

    void ThePromptTakesTextWithoutListKeysAndEscCancels() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_N);
        QTRY_VERIFY_WITH_TIMEOUT(Prompting(), TIMEOUT_MS);

        // Letters of list keys are text, and Cyrillic stays Cyrillic.
        Type("zdax");
        PressNative(0x0444, QStringLiteral("ф"), 0x00, 38);
        PressNative(0x044F, QStringLiteral("я"), 0x06, 52);
        QCOMPARE(PromptText(), QString("zdaxфя"));
        QVERIFY(Confirm().isEmpty());
        QCOMPARE(TabNowOfList(), QString("all"));
        QCOMPARE(Count(), 4);
        // An empty task starts nothing.
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);

        Press(Qt::Key_N);
        QTRY_VERIFY_WITH_TIMEOUT(Prompting(), TIMEOUT_MS);
        Press(Qt::Key_Return);
        QVERIFY(Prompting());
        QCOMPARE(PromptLabel(), QString("Task:"));
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);

        // Nothing was started: the next command is the only one.
        AskAndConfirm(Qt::Key_R);
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn " + ALPHA},
                                  TIMEOUT_MS);
        QVERIFY(BgRan().isEmpty());
    }

    void SessionKeysOnAHeaderDoNothing() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_Z);
        QTRY_COMPARE_WITH_TIMEOUT(Cursor(), ON_HEADER, TIMEOUT_MS);

        Press(Qt::Key_D);
        Press(Qt::Key_X);
        Press(Qt::Key_R);

        QVERIFY(Confirm().isEmpty());
        // Unfolded, the next command is the only one.
        Press(Qt::Key_Z);
        QTRY_COMPARE_WITH_TIMEOUT(Count(), 4, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Cursor(), 0, TIMEOUT_MS);
        AskAndConfirm(Qt::Key_R);
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn " + ALPHA},
                                  TIMEOUT_MS);
    }

    void TheDialogIgnoresBareModifiersAndHeldKeys() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("rm.agents", AgentsWithout({ALPHA})));

        Ask(Qt::Key_D);
        Press(Qt::Key_Shift);
        Press(Qt::Key_Control);
        Press(Qt::Key_Alt);
        Press(Qt::Key_Meta);
        QVERIFY(Asking());
        // A held key is not an answer either.
        PressRepeated(Qt::Key_D, Qt::NoModifier, "d");
        QVERIFY(Asking());
        QVERIFY(CancelHasTheKeyboard());
        Answer();

        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"rm " + ALPHA},
                                  TIMEOUT_MS);
    }

    // The footer's answer is gone: y, with a modifier or without, is no
    // answer to the dialog.
    void YWithAModifierDoesNotAnswerTheDialog() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Ask(Qt::Key_D);

        Press(Qt::Key_Y, CONTROL_KEY);

        QVERIFY(Asking());
        Decline(Qt::Key_Escape);
        if (QTest::currentTestFailed()) {
            return;
        }
        // Nothing ran: the one command after it is the only one.
        AskAndConfirm(Qt::Key_R);
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn " + ALPHA},
                                  TIMEOUT_MS);
    }

    void YDoesNotAnswerTheDialog() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Ask(Qt::Key_D);

        Press(Qt::Key_Y, Qt::ShiftModifier);
        Press(Qt::Key_Y);

        QVERIFY(Asking());
        QVERIFY(CancelHasTheKeyboard());
        Decline(Qt::Key_Escape);
        if (QTest::currentTestFailed()) {
            return;
        }
        AskAndConfirm(Qt::Key_R);
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn " + ALPHA},
                                  TIMEOUT_MS);
    }

    // The question names the session and holds it: when the list changes
    // before the answer, the command still goes to it and the notice calls it
    // by the title it had.
    void DeletesTheSessionAskedAboutAfterItLeftTheList() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Ask(Qt::Key_D);
        QVERIFY(Confirm().contains("Fix the flaky test"));
        QVERIFY(Put("agents.json", AgentsWithout({ALPHA})));
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), (QStringList{BETA, GAMMA, DELTA}),
                                  TIMEOUT_MS);
        QVERIFY(CursorId() != ALPHA);
        QVERIFY(Asking());

        Answer();

        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"rm " + ALPHA},
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("deleted"), TIMEOUT_MS);
        QCOMPARE(Notice(), QString("\"Fix the flaky test\" deleted"));
    }

    void ModifiedAndHeldCommandKeysAsknothing() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }

        Press(Qt::Key_D, CONTROL_KEY);
        Press(Qt::Key_D, Qt::AltModifier);
        Press(Qt::Key_D, Qt::ShiftModifier);
        Press(Qt::Key_X, Qt::ShiftModifier);
        Press(Qt::Key_N, Qt::ShiftModifier);
        Press(Qt::Key_R, CONTROL_KEY);
        PressRepeated(Qt::Key_D, Qt::NoModifier, "d");
        PressRepeated(Qt::Key_R, Qt::ShiftModifier, "R");
        PressRepeated(Qt::Key_N, Qt::NoModifier, "n");

        QVERIFY(Confirm().isEmpty());
        QVERIFY(!Prompting());
        QCOMPARE(Count(), 4);
    }

    void TheHelpListsTheCommandKeys() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_Question, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(PanelOf(LIST)->property("helpOpen").toBool(),
                                 TIMEOUT_MS);

        QString help;
        for (auto* text : Part("sessionsHelp")->findChildren<QQuickItem*>()) {
            help += text->property("text").toString() + "\n";
        }
        for (const char* line : {"d   delete", "x   archive", "r   respawn",
                                 "Shift+r   respawn all", "n   new session"}) {
            QVERIFY2(help.contains(line), line);
        }
        // The help takes the command keys too.
        Press(Qt::Key_D);
        QVERIFY(Confirm().isEmpty());
    }

    void TheNoticeExpires() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(PanelOf(LIST)->setProperty("noticeMs", 300));
        // The outcome is a line of the log, where it can be found after it
        // faded.
        QTest::ignoreMessage(
            QtInfoMsg, QRegularExpression("^sessions: \".*\" respawned$"));

        AskAndConfirm(Qt::Key_R);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("respawned"), TIMEOUT_MS);

        QTRY_VERIFY_WITH_TIMEOUT(!Shown("sessionsNotice"), TIMEOUT_MS);
    }

    // The failure of a command is not an outcome: the later outcome fades
    // after `noticeMs` and the failure stays, until Esc.
    void AFailureOfACommandStaysWhileAnOutcomeFades() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(PanelOf(LIST)->setProperty("noticeMs", 300));
        QVERIFY(Put("rm.exit", "1"));
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression("^sessions: Not deleted: "));
        AskAndConfirm(Qt::Key_D);
        QTRY_VERIFY_WITH_TIMEOUT(Failure().startsWith("Not deleted: "),
                                 TIMEOUT_MS);

        // Another outcome comes, and goes by its own timer.
        QVERIFY(QMetaObject::invokeMethod(PanelOf(LIST), "showNotice",
                                          Q_ARG(QVariant, QString("Another"))));
        QTRY_COMPARE_WITH_TIMEOUT(Notice(), QString("Another"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().isEmpty(), TIMEOUT_MS);

        QVERIFY(Failure().startsWith("Not deleted: "));
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(Failure().isEmpty(), TIMEOUT_MS);
    }

    // The next command of the list takes the failure of the one before away.
    void TheNextCommandTakesTheFailureAway() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("rm.exit", "1"));
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression("^sessions: Not deleted: "));
        AskAndConfirm(Qt::Key_D);
        QTRY_VERIFY_WITH_TIMEOUT(Failure().startsWith("Not deleted: "),
                                 TIMEOUT_MS);

        Ask(Qt::Key_R);

        QVERIFY(Failure().isEmpty());
        Decline(Qt::Key_Escape);
    }

    // What the failure line says when roostd gave no reason. (The line of a
    // list that is not saved is read from the label in sessions_view_test.)
    void TheTextsOfFailuresSayWhatHappenedAndWhatToDo() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString none = CallPanel("failure", QVariant()).toString();
        QVERIFY2(!none.isEmpty() && !none.contains("the command failed"),
                 qPrintable(none));
        QVERIFY2(none.contains("no reason"), qPrintable(none));
    }

    // Not respawned, of one session and of all: the failure line, and the
    // line of the respawn that was running goes with it.
    void NotRespawnedGoesToTheFailureLine() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("respawn.exit", "1"));
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("^sessions: Not respawned: .*No job matching"));

        AskAndConfirm(Qt::Key_R);

        QTRY_VERIFY_WITH_TIMEOUT(Failure().startsWith("Not respawned: "),
                                 TIMEOUT_MS);
        QVERIFY(Failure().contains("No job matching"));
        QVERIFY(Notice().isEmpty());
    }

    void NotRespawnedAllGoesToTheFailureLine() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("respawn.exit", "1"));
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("^sessions: Not respawned: .*No job matching"));

        AskAndConfirm(Qt::Key_R, Qt::ShiftModifier);

        QTRY_VERIFY_WITH_TIMEOUT(Failure().startsWith("Not respawned: "),
                                 TIMEOUT_MS);
        QVERIFY(Failure().contains("No job matching"));
        QVERIFY(Notice().isEmpty());
    }

    // A command that applies to the row takes the failure of the one before
    // away: the keys of the commands that ask (d, x, r), and of the prompts
    // (n, c, e).
    void TheKeysOfTheCommandsTakeTheFailureAway_data() {
        QTest::addColumn<int>("key");
        QTest::addColumn<bool>("asks");
        QTest::newRow("d") << int(Qt::Key_D) << true;
        QTest::newRow("x") << int(Qt::Key_X) << true;
        QTest::newRow("r") << int(Qt::Key_R) << true;
        QTest::newRow("n") << int(Qt::Key_N) << false;
        QTest::newRow("c") << int(Qt::Key_C) << false;
        QTest::newRow("e") << int(Qt::Key_E) << false;
    }

    void TheKeysOfTheCommandsTakeTheFailureAway() {
        QFETCH(int, key);
        QFETCH(bool, asks);
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        FailADelete();
        if (QTest::currentTestFailed()) {
            return;
        }

        if (asks) {
            Ask(static_cast<Qt::Key>(key));
            QVERIFY(Failure().isEmpty());
            Decline(Qt::Key_Escape);
        } else {
            Press(static_cast<Qt::Key>(key));
            QTRY_VERIFY_WITH_TIMEOUT(Prompting(), TIMEOUT_MS);
            QVERIFY(Failure().isEmpty());
            Press(Qt::Key_Escape);
            QTRY_VERIFY_WITH_TIMEOUT(!Prompting(), TIMEOUT_MS);
        }
    }

    // Enter on a session opens it: that is a command of the list as well.
    void OpeningASessionTakesTheFailureAway() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        FailADelete();
        if (QTest::currentTestFailed()) {
            return;
        }

        OpenAndBack(1);

        QVERIFY(Failure().isEmpty());
    }

    // d, x and r do nothing on a header, and leave the failure where it is.
    void KeysThatDoNothingOnAHeaderKeepTheFailure() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        FailADelete();
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_Z);
        QTRY_COMPARE_WITH_TIMEOUT(Cursor(), ON_HEADER, TIMEOUT_MS);

        Press(Qt::Key_D);
        Press(Qt::Key_X);
        Press(Qt::Key_R);
        Press(Qt::Key_C);
        Press(Qt::Key_E);

        QVERIFY(Confirm().isEmpty());
        QVERIFY(Failure().startsWith("Not deleted: "));
        // Esc, with nothing else to do on the list, takes it away.
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(Failure().isEmpty(), TIMEOUT_MS);
    }

    // Esc with a search on drops the search first; the failure goes with the
    // next Esc.
    void EscDropsTheSearchBeforeTheFailure() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        FailADelete();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(List()->setProperty("query", "beta"));

        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(List()->property("query").toString().isEmpty(),
                                 TIMEOUT_MS);
        QVERIFY(Failure().startsWith("Not deleted: "));

        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(Failure().isEmpty(), TIMEOUT_MS);
    }
};

QTEST_MAIN(SessionsCommandsTest)
#include "sessions_commands_test.moc"
