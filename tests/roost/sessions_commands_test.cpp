// The commands of the sessions panel in the shell's window: d, x, r and R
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

#include "helpers/announcements.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "helpers/tab_focus_text_controls.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// The keys of the sessions in the document `sessions`.
QString KeyOf(const QString& id) { return "claude/" + id; }

// The respawn key of the window: Cmd+R on macOS (Qt's Control), Ctrl+Shift+R
// elsewhere.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers RESPAWN_MODIFIERS = Qt::ControlModifier;
#else
constexpr Qt::KeyboardModifiers RESPAWN_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
#endif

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
    // Tab as on a Mac with Full Keyboard Access off: buttons are not reached
    // unless the dialog chains them (issue 736).
    ScopedTabFocusTextControls TabOnlyTextControls_;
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
        if (auto* const item = PanelOf(LIST)->findChild<QQuickItem*>(name)) {
            return item;
        }
        // The field of a row: the rows are made by the view.
        QQuickItem* first = nullptr;
        for (QQuickItem* const item : ItemsNamed(name)) {
            if (item->isVisible()) {
                return item;
            }
            first = first != nullptr ? first : item;
        }
        return first;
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
        PressListCommand(key, modifiers);
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(CancelHasTheKeyboard(), TIMEOUT_MS);
        // The ring of the focus is on it: it is drawn for `visualFocus`, which
        // a focus given with the plain reason does not set (issue 736).
        QVERIFY(
            Part("sessionsQuestionCancel")->property("visualFocus").toBool());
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
    // The footer for a category, the row for a name.
    bool Prompting() {
        return !PanelOf(LIST)->property("promptKind").toString().isEmpty();
    }
    QString PromptLabel() { return TextOf("sessionsPromptLabel"); }
    QString PromptText() { return TextOf("sessionsPromptInput"); }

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

    // A new session through the form of the list (what the key of the window
    // opens): the task typed, the defaults of the cursor kept, Create.
    void StartNewSession(const QString& task) {
        QVERIFY(QMetaObject::invokeMethod(PanelOf(LIST), "openNewForm"));
        QTRY_VERIFY_WITH_TIMEOUT(PanelOf(LIST)->property("newOpen").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Part("sessionsNewTask")->hasActiveFocus(),
                                 TIMEOUT_MS);
        Type(task);
        QTRY_VERIFY_WITH_TIMEOUT(
            Part("sessionsNewCreate")->property("enabled").toBool(),
            TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(PanelOf(LIST), "createFromForm"));
        QTRY_VERIFY_WITH_TIMEOUT(!PanelOf(LIST)->property("newOpen").toBool(),
                                 TIMEOUT_MS);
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
        // The title of a dialog card is the group font, not the heading font.
        QCOMPARE(Part("sessionsQuestionTitle")->property("font").value<QFont>(),
                 Singleton_->theme()->groupFont());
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
    // Tab and Shift+Tab walk the two buttons of the question.
    void TabAndBacktabWalkTheButtonsOfTheQuestion() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MoveTo(GAMMA);
        Ask(Qt::Key_D);
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(AnswerHasTheKeyboard(), TIMEOUT_MS);
        Press(Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(CancelHasTheKeyboard(), TIMEOUT_MS);
        Decline(Qt::Key_Escape);
    }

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

    // The heading of the help is in a font of the scale (design.md §18,
    // "Шрифт"), not the font of the window made bold.
    void TheHelpHeadingIsInTheGroupFont() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(PanelOf(LIST)->setProperty("helpOpen", true));
        QTRY_VERIFY_WITH_TIMEOUT(
            Part("helpHeading") != nullptr && Part("helpHeading")->isVisible(),
            TIMEOUT_MS);
        QCOMPARE(Part("helpHeading")->property("font").value<QFont>(),
                 Singleton_->theme()->groupFont());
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
        PressListCommand(Qt::Key_Question, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!PanelOf(LIST)->property("helpOpen").toBool(),
                                 TIMEOUT_MS);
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
        PressListCommand(Qt::Key_V);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), (QStringList{GAMMA}), TIMEOUT_MS);

        PressListCommand(Qt::Key_X);

        QTRY_COMPARE_WITH_TIMEOUT(Ids(), QStringList{}, TIMEOUT_MS);
        QVERIFY(Confirm().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(StoredDocument().value("archived").toArray(),
                                  QJsonArray{}, TIMEOUT_MS);
        PressListCommand(Qt::Key_V);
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

        PressListCommand(Qt::Key_X);
        // No dialog at the press, and none once the answers of everything the
        // key started have come (the plugin list that decides it is one).
        QVERIFY(!Asking());
        WAIT_FOR_EFFECTS();
        QVERIFY(!Asking());

        QTRY_VERIFY_WITH_TIMEOUT(
            Notice().endsWith("\" archived · restore it in the Archive"),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredDocument().value("archived").toArray().size(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Ids().contains(id), TIMEOUT_MS);

        // The notice is true: the same command in the Archive restores it, with
        // no question.
        PressListCommand(Qt::Key_V);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), QStringList{id}, TIMEOUT_MS);
        PressListCommand(Qt::Key_X);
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

        PressListCommand(Qt::Key_D);
        QTRY_COMPARE_WITH_TIMEOUT(
            Failure(), QString("Delete unavailable for codex"), TIMEOUT_MS);
        QCOMPARE(Notice(), QString("Another"));
        QVERIFY(Confirm().isEmpty());
        PressListCommand(Qt::Key_R);
        QTRY_COMPARE_WITH_TIMEOUT(
            Failure(), QString("Respawn unavailable for codex"), TIMEOUT_MS);
        QVERIFY(Confirm().isEmpty());
        QVERIFY(Commands().isEmpty());

        AskAndConfirm(Qt::Key_R, Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn --all"},
                                  TIMEOUT_MS);
    }

    // A new session from the form starts and is announced; the panel does not
    // open it, move the cursor or take the keyboard.
    void ANewSessionLeavesTheCursorSelectionAndFocusAlone() {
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
    void ANewSessionInTheArchiveViewIsStartedAndOpensNothing() {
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
        PressListCommand(Qt::Key_V);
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
    void ANewSessionOnTheUnreadTabIsStartedAndOpensNothing() {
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
        PressListCommand(Qt::Key_A);
        PressListCommand(Qt::Key_A);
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

    // The name prompt opened before the new session appears: the session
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
        PressListCommand(Qt::Key_E);
        QTRY_COMPARE_WITH_TIMEOUT(
            PanelOf(LIST)->property("promptKind").toString(), QString("rename"),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Part("sessionRenameInput")->hasActiveFocus(),
                                 TIMEOUT_MS);
        Type("do");
        const QString typed = TextOf("sessionRenameInput");
        QVERIFY(typed.endsWith("do"));

        QVERIFY(Put("agents.json", AgentsWithStarted()));
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();

        QCOMPARE(TextOf("sessionRenameInput"), typed);
        QVERIFY(Part("sessionRenameInput")->hasActiveFocus());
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

    // A folded header: the form takes its category, and there is no session, so
    // the directory is the home directory and the agent is the one that has
    // newSession.
    void ANewSessionOnAHeaderTakesItsCategory() {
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
        PressListCommand(Qt::Key_Z);
        QTRY_COMPARE_WITH_TIMEOUT(Cursor(), ON_HEADER, TIMEOUT_MS);

        StartNewSession("do it");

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

    void SessionKeysOnAHeaderDoNothing() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        PressListCommand(Qt::Key_Z);
        QTRY_COMPARE_WITH_TIMEOUT(Cursor(), ON_HEADER, TIMEOUT_MS);

        PressListCommand(Qt::Key_D);
        PressListCommand(Qt::Key_X);
        PressListCommand(Qt::Key_R);

        QVERIFY(Confirm().isEmpty());
        // Unfolded, the next command is the only one.
        PressListCommand(Qt::Key_Z, Qt::ShiftModifier);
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

    // The letters of the list are gone: a typed letter asks nothing, with any
    // modifier, and the held key of a command asks once at most.
    void LettersAndHeldCommandKeysAskNothing() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }

        for (const Qt::Key letter : {Qt::Key_D, Qt::Key_X, Qt::Key_R}) {
            Press(letter);
            Press(letter, Qt::ShiftModifier);
            Press(letter, CONTROL_KEY);
            Press(letter, Qt::AltModifier);
        }
        // The auto-repeat of the respawn key of the window is swallowed.
        PressRepeated(Qt::Key_R, RESPAWN_MODIFIERS, "r");
        WAIT_FOR_EFFECTS();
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
        PressListCommand(Qt::Key_Question, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(PanelOf(LIST)->property("helpOpen").toBool(),
                                 TIMEOUT_MS);

        QString help;
        for (auto* text : Part("sessionsHelp")->findChildren<QQuickItem*>()) {
            help += text->property("text").toString() + "\n";
        }
        // Each command with its key from the table, "palette" with none.
#ifdef Q_OS_MACOS
        const QStringList lines = {
            "Cmd+Shift+Backspace   delete", "Cmd+Backspace   archive",
            "Cmd+R   respawn it",           "Cmd+F   search the sessions",
            "Left   fold the category",     "Right   unfold the category"};
#else
        const QStringList lines = {
            "Ctrl+Shift+Delete   delete", "Delete   archive",
            "Ctrl+Shift+R   respawn it",  "Ctrl+Shift+F   search the sessions",
            "Left   fold the category",   "Right   unfold the category"};
#endif
        for (const QString& line : lines) {
            QVERIFY2(help.contains(line), qPrintable(line + "\n" + help));
        }
        for (const char* line :
             {"palette   respawn all", "palette   rename the session",
              "palette   pin the category", "palette   narrower list",
              "palette   this help", "   new session (the form)"}) {
            QVERIFY2(help.contains(line),
                     qPrintable(QString(line) + "\n" + help));
        }
        QVERIFY2(help.contains("Down Up   move the cursor"), qPrintable(help));
        // n is no key of the list; the new session is the key of the window.
        QVERIFY2(!help.contains("N   new session: "), qPrintable(help));
        // The help takes the command keys too.
        PressListCommand(Qt::Key_D);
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

    // The screen reader hears the outcome of a command once, politely; the
    // faded line is gone from the window, the announcement was made.
    void TheOutcomeOfACommandIsAnnouncedPolitely() {
        FailOnWarnings();
        const roost::testing::Announcements announced;
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTest::ignoreMessage(
            QtInfoMsg, QRegularExpression("^sessions: \".*\" respawned$"));

        AskAndConfirm(Qt::Key_R);

        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("respawned"), TIMEOUT_MS);
        const QString outcome = Notice();
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(outcome),
                                 TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(outcome),
                 QAccessible::AnnouncementPoliteness::Polite);
        QCOMPARE(announced.CountOf(outcome), 1);
    }

    // A failure interrupts: it is announced assertively, with its own words.
    void TheFailureOfACommandIsAnnouncedAssertively() {
        FailOnWarnings();
        const roost::testing::Announcements announced;
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        FailADelete();
        if (QTest::currentTestFailed()) {
            return;
        }

        const QString failure = Failure();
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(failure),
                                 TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(failure),
                 QAccessible::AnnouncementPoliteness::Assertive);
        QCOMPARE(announced.CountOf(failure), 1);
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
    // (c, e).
    void TheKeysOfTheCommandsTakeTheFailureAway_data() {
        QTest::addColumn<int>("key");
        QTest::addColumn<bool>("asks");
        QTest::newRow("d") << int(Qt::Key_D) << true;
        QTest::newRow("x") << int(Qt::Key_X) << true;
        QTest::newRow("r") << int(Qt::Key_R) << true;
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
            PressListCommand(static_cast<Qt::Key>(key));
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
        PressListCommand(Qt::Key_Z);
        QTRY_COMPARE_WITH_TIMEOUT(Cursor(), ON_HEADER, TIMEOUT_MS);

        PressListCommand(Qt::Key_D);
        PressListCommand(Qt::Key_X);
        PressListCommand(Qt::Key_R);
        PressListCommand(Qt::Key_C);
        PressListCommand(Qt::Key_E);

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
