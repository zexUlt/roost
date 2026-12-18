// A directory that claude does not trust, in the sessions panel of the shell's
// window: the refusal of a start opens a dialog, "Trust in terminal" runs the
// same start in a terminal view on the pending session, where the fake claude
// asks and takes the answer from the keyboard, and the new session opens once
// it is listed. The window, the daemon, the Claude plugin and the terminal are
// the real ones (helpers/sessions_window.hpp); the `claude` is a fake that
// refuses without a terminal, as the real one does, and asks in one. HOME is a
// temporary directory, and no real `claude` runs.
//
// With ROOST_TEST_SNAPSHOTS set to a directory, the cases save a picture of the
// window there, for a person to look at.

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickWindow>
#include <QSaveFile>
#include <QTest>

#include <optional>

#include "api/api.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "helpers/snapshot.hpp"
#include "helpers/tab_focus_text_controls.hpp"
#include "qml_api/roost_singleton.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

// The helpers that wait end the case where they fail, so that one miss does not
// turn into a chain of failed checks that follow from it.
#define FILL_THE_DRAFT()                  \
    do {                                  \
        FillTheDraft();                   \
        if (QTest::currentTestFailed()) { \
            return;                       \
        }                                 \
    } while (false)
#define OPEN_FORM()                       \
    do {                                  \
        OpenForm();                       \
        if (QTest::currentTestFailed()) { \
            return;                       \
        }                                 \
    } while (false)
#define TO_NAME()                         \
    do {                                  \
        ToName();                         \
        if (QTest::currentTestFailed()) { \
            return;                       \
        }                                 \
    } while (false)

namespace {

// The session that the trusted `claude --bg` starts: not in the fixture.
const QString TRUSTED = "bg-7a8b9cad";

// A session of the agent that was there before the trusted start.
const QString FOREIGN = "bg-f0e1d2c3";

// The refusals claude makes with no terminal to ask in.
const QByteArray UNTRUSTED_PROJECT =
    "Workspace not trusted. Run `claude` in /x once and accept the trust "
    "prompt, then retry.\n";
const QByteArray UNTRUSTED_HOME =
    "Workspace not trusted. The home directory is trusted one session at a "
    "time \xe2\x80\x94 start this from an interactive terminal there, or from "
    "a project directory.\n";

// A fake `claude`, steered by the files next to it: `agents` prints
// agents.json with the cwds of /work moved into this directory, which it makes;
// `attach` runs fake_tui; `--bg` adds a line to bg.runs and the directory it
// runs in and its arguments, each whole in brackets, to bg.ran. With no
// terminal it refuses as bg.stderr says, with the exit code of bg.exit. In a
// terminal it asks, and "y" puts bg.agents in place of agents.json, with the
// time of now (in seconds, as milliseconds) for "__NOW__", and prints
// what the real one does after the yes (a short id with no name and the
// hints), then ends with 0; anything else is declined with 1.
constexpr const char* TRUST_CLAUDE = R"sh(#!/bin/sh
dir=$(dirname "$0")
verb=$1
argv=; for a in "$@"; do argv="$argv[$a]"; done
if [ "$verb" = --bg ]; then verb=bg; fi
case "$verb" in
agents)
  mkdir -p "$dir/work/alpha" "$dir/work/beta" "$dir/work/gamma" "$dir/work/delta"
  sed 's|"/work/|"'"$dir"'/work/|g' "$dir/agents.json"
  ;;
attach)
  cd / && FAKE_TUI_GREETING=$2 exec "$dir/fake_tui"
  ;;
bg)
  echo run >> "$dir/bg.runs"
  printf '%s\n%s\n' "$(pwd -P)" "$argv" >> "$dir/bg.ran"
  if [ -t 0 ]; then
    printf 'Trust %s? [y/n] ' "$(basename "$(pwd -P)")"
    read answer
    if [ "$answer" = y ]; then
      now=$(date "+%s")
      sed 's/"__NOW__"/'"$now"'000/' "$dir/bg.agents" > "$dir/agents.new"
      mv "$dir/agents.new" "$dir/agents.json"
      printf 'backgrounded \302\267 7a8b9cad\n  claude agents\n  claude attach 7a8b9cad\n'
      exit 0
    fi
    echo declined
    exit 1
  fi
  cat "$dir/bg.stderr" >&2
  exit "$(cat "$dir/bg.exit")"
  ;;
*) exit 2 ;;
esac
)sh";

}  // namespace

class SessionsTrustTest : public SessionsWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;

    QString BinPath(const QString& name) const {
        return Dir_->filePath("bin/" + name);
    }

    bool Put(const QString& name, const QByteArray& content) const {
        QSaveFile file(BinPath(name));
        return file.open(QIODevice::WriteOnly) && file.write(content) >= 0 &&
               file.commit();
    }

    static QString Canonical(const QString& path) {
        return QFileInfo(path).canonicalFilePath();
    }

    // The directory and the arguments of each run of the fake claude's `--bg`:
    // two lines a run.
    QStringList BgRan() const {
        return QString::fromUtf8(ReadFile(BinPath("bg.ran")))
            .split('\n', Qt::SkipEmptyParts);
    }

    int Runs() const {
        return static_cast<int>(QString::fromUtf8(ReadFile(BinPath("bg.runs")))
                                    .split('\n', Qt::SkipEmptyParts)
                                    .size());
    }

    // The fake refuses `--bg` with no terminal.
    void Refuse(const QByteArray& words) {
        QVERIFY(Put("bg.exit", "1"));
        QVERIFY(Put("bg.stderr", words));
    }

    // The session of the agent that the list has but the trusted start did not
    // make: in `cwd`, started long before the dialog was answered.
    static QJsonObject Foreign(const QString& cwd) {
        return QJsonObject{{"id", FOREIGN},
                           {"cwd", cwd},
                           {"kind", "background"},
                           {"startedAt", qint64{1790150000000}},
                           {"name", "Someone else's"},
                           {"state", "done"}};
    }

    // The fixture's list, empty when the case starts without sessions, with
    // `extra` at its end.
    QJsonArray Listed(const QJsonObject& extra) {
        QJsonArray all =
            QJsonDocument::fromJson(
                ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")))
                .array();
        if (Ids().isEmpty()) {
            all = {};
        }
        if (!extra.isEmpty()) {
            all.append(extra);
        }
        return all;
    }

    // The fake lists TRUSTED in `cwd` once it is trusted, started when the
    // fake says "y" (the `__NOW__` that it replaces), and `foreign` as well.
    void ArmTrust(const QString& cwd, const QJsonObject& foreign = {}) {
        QJsonArray all = Listed(foreign);
        all.append(QJsonObject{{"id", TRUSTED},
                               {"cwd", cwd},
                               {"kind", "background"},
                               {"startedAt", "__NOW__"},
                               {"name", "Agent's own name"},
                               {"state", "working"},
                               {"status", "busy"}});
        QVERIFY(Put("bg.agents",
                    QJsonDocument(all).toJson(QJsonDocument::Compact)));
    }

    // `empty`: the list has no session, so that the form starts in HOME.
    void Start(bool empty = false) {
        Boot(empty ? 0 : 4, TRUST_CLAUDE, empty);
        if (QTest::currentTestFailed()) {
            return;
        }
        // A panel without the parts fails here, not on a null pointer.
        for (const char* name :
             {"sessionsNewButton", "sessionsNewForm", "sessionsNewTask",
              "sessionsNewName", "sessionsNewAgent", "sessionsNewDirectory",
              "sessionsNewCategory", "sessionsNewProblem"}) {
            QVERIFY2(Part(name) != nullptr, name);
        }
    }

    QQuickItem* Part(const QString& name) {
        return PanelOf(LIST)->findChild<QQuickItem*>(name);
    }

    QObject* Object(const QString& name) {
        return PanelOf(LIST)->findChild<QObject*>(name);
    }

    QString TextOf(const QString& name) {
        return Part(name)->property("text").toString();
    }

    QQuickItem* TaskField() { return Part("sessionsNewTask"); }
    QQuickItem* NameField() { return Part("sessionsNewName"); }
    QQuickItem* AgentBox() { return Part("sessionsNewAgent"); }
    QQuickItem* ModeBox() { return Part("sessionsNewMode"); }
    QQuickItem* DirectoryField() { return Part("sessionsNewDirectory"); }
    QQuickItem* CategoryBox() { return Part("sessionsNewCategory"); }
    QQuickItem* CategoryName() { return Part("sessionsNewCategoryName"); }

    bool FormOpen() { return PanelOf(LIST)->property("newOpen").toBool(); }

    // Why the start failed, as the form shows it next to Create.
    QString Problem() {
        const QQuickItem* const problem = Part("sessionsNewProblem");
        return problem != nullptr && problem->isVisible()
                   ? problem->property("text").toString()
                   : QString();
    }

    QString Notice() {
        return Part("sessionsNotice")->isVisible() ? TextOf("sessionsNotice")
                                                   : QString();
    }

    // The dialog of the refusal and what it says.
    QObject* TrustDialog() { return Object("sessionsTrustDialog"); }
    bool DialogOpen() {
        const QObject* const dialog = TrustDialog();
        return dialog != nullptr && dialog->property("visible").toBool();
    }
    QString DialogText() {
        const QObject* const text = Object("sessionsTrustText");
        return text == nullptr ? QString() : text->property("text").toString();
    }

    // The session the view of the panel keeps as the open one: a member of
    // `view` in the document.
    QString StoredOpened() {
        const QJsonObject views = StoredDocument().value("view").toObject();
        for (auto it = views.begin(); it != views.end(); ++it) {
            const QString opened =
                it.value().toObject().value("opened").toString();
            if (!opened.isEmpty()) {
                return opened;
            }
        }
        return {};
    }

    // The pending start, once the dialog was answered: the id of `selected`.
    bool Pending() { return SelectedId().startsWith("pending-"); }

    // The row of the session in the list's model, -1 while it has none: the
    // list takes a session of the agent a turn after the window selects it.
    // Read again by each wait, not once.
    int RowOf(const QString& id) {
        return ViewRow(static_cast<int>(Ids().indexOf(id)));
    }

    void Type(const QString& text) {
        for (const QChar c : text) {
            QTest::sendKeyEvent(QTest::Click, Window(),
                                static_cast<Qt::Key>(c.toUpper().unicode()),
                                QString(c), Qt::NoModifier);
        }
    }

    void Tab() { Press(Qt::Key_Tab); }

    // The layouts run in the polish of a frame, before it is drawn: when a
    // frame that was asked for after the call has been swapped, every layout
    // that was pending at the call has run.
    void WaitForFrame() {
        QSignalSpy swapped(Window(), &QQuickWindow::frameSwapped);
        Window()->update();
        QVERIFY(!swapped.isEmpty() || swapped.wait(TIMEOUT_MS));
    }

    // The item is shown, has a size and its centre lies inside the window.
    bool Placed(const QQuickItem* item) {
        const QRectF window(QPointF(0, 0), QSizeF(Window()->size()));
        return item->isVisible() && item->width() > 0 && item->height() > 0 &&
               window.contains(item->mapToScene(
                   QPointF(item->width() / 2, item->height() / 2)));
    }

    // A click at the centre of the item, once it has its place.
    void Click(QQuickItem* item) {
        QVERIFY(item != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(item->isVisible() && item->width() > 0,
                                 TIMEOUT_MS);
        WaitForFrame();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Placed(item), TIMEOUT_MS);
        QTest::mouseClick(
            Window(), Qt::LeftButton, Qt::NoModifier,
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
                .toPoint());
    }

    // The `+` button, then waits until the task has the keyboard.
    void OpenForm() {
        if (!FormOpen()) {
            Click(Part("sessionsNewButton"));
        }
        QTRY_VERIFY_WITH_TIMEOUT(FormOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(TaskField()->hasActiveFocus(), TIMEOUT_MS);
    }

    void ToName() {
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(NameField()->hasActiveFocus(), TIMEOUT_MS);
    }

    // From the name to the category: through the agent row, the mode row and
    // the directory.
    void ToCategory() {
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(ModeBox()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(DirectoryField()->hasActiveFocus(),
                                 TIMEOUT_MS);
        // Tab completes the path first: "~" becomes "~/" and stays in the
        // field, the next Tab moves on.
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(
            CategoryBox()->hasActiveFocus() ||
                DirectoryField()->property("text").toString().endsWith(u'/'),
            TIMEOUT_MS);
        if (!CategoryBox()->hasActiveFocus()) {
            Tab();
        }
        QTRY_VERIFY_WITH_TIMEOUT(CategoryBox()->hasActiveFocus(), TIMEOUT_MS);
    }

    static QObject* PopupOf(QQuickItem* box) {
        return qvariant_cast<QObject*>(box->property("popup"));
    }

    // "New category…" (the last entry) taken from the list of the box that has
    // the keyboard: the keyboard goes to the field of the name.
    void ChooseNewCategory() {
        const int index = CategoryBox()->property("count").toInt() - 1;
        Press(Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(
            PopupOf(CategoryBox())->property("visible").toBool(), TIMEOUT_MS);
        for (int step = 0;
             step < 8 &&
             CategoryBox()->property("highlightedIndex").toInt() != index;
             ++step) {
            Press(Qt::Key_Down);
        }
        QCOMPARE(CategoryBox()->property("highlightedIndex").toInt(), index);
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryName()->hasActiveFocus(), TIMEOUT_MS);
    }

    // The entry of the mode list at `index`, taken with the keys from the box
    // that has the keyboard.
    void ChooseMode(int index) {
        Press(Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(
            PopupOf(ModeBox())->property("visible").toBool(), TIMEOUT_MS);
        for (int step = 0;
             step < 8 &&
             ModeBox()->property("highlightedIndex").toInt() != index;
             ++step) {
            Press(Qt::Key_Down);
        }
        QCOMPARE(ModeBox()->property("highlightedIndex").toInt(), index);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(ModeBox()->property("currentIndex").toInt(),
                                  index, TIMEOUT_MS);
    }

    // A draft of every field: the task, the name, a new category.
    void FillTheDraft() {
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        Type("Shipped");
        ToCategory();
        ChooseNewCategory();
        Type("Brand new");
    }

    void Snap(const QString& step) { QVERIFY(SaveSnapshot(Window(), step)); }

    // Create on the draft, from the field of the new category, and the dialog
    // that follows the refusal.
    void CreateAndWaitForTheDialog() {
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(DialogOpen(), TIMEOUT_MS);
    }

    // The form as it was drafted, open, with the keyboard on its task.
    void VerifyTheDraftIsKept() {
        QTRY_VERIFY_WITH_TIMEOUT(!DialogOpen(), TIMEOUT_MS);
        QVERIFY(FormOpen());
        QCOMPARE(TextOf("sessionsNewTask"), QString("Ship it"));
        QCOMPARE(TextOf("sessionsNewName"), QString("Shipped"));
        QVERIFY(CategoryName()->isVisible());
        QCOMPARE(TextOf("sessionsNewCategoryName"), QString("Brand new"));
        QCOMPARE(CategoryBox()->property("currentText").toString(),
                 QString("New category…"));
        QTRY_VERIFY_WITH_TIMEOUT(TaskField()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(SelectedId().isEmpty());
        QCOMPARE(Runs(), 1);
    }

    // The question "Trust …?" of the fake, once the terminal shows the pending
    // start, and the keys the user answers with.
    void WaitForTheQuestion(const QString& folder) {
        QTRY_VERIFY_WITH_TIMEOUT(Pending(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("open"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            ScreenNow().contains(QStringLiteral("Trust %1? [y/n]").arg(folder)),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
    }

    // The title in the header of the terminal view.
    QString HeadTitle() {
        const auto* title =
            Slot(TERMINAL)->findChild<QQuickItem*>("panelHeaderTitle");
        return title == nullptr ? QString{}
                                : title->property("text").toString();
    }

    void Answer(char key) {
        QTest::keyClick(Window(), key);
        Press(Qt::Key_Return);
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

    void AnUntrustedDirectoryShowsTheDialog_data() {
        QTest::addColumn<QByteArray>("words");
        QTest::addColumn<bool>("home");
        QTest::newRow("a project directory") << UNTRUSTED_PROJECT << false;
        QTest::newRow("the home directory") << UNTRUSTED_HOME << true;
    }

    void AnUntrustedDirectoryShowsTheDialog() {
        QFETCH(QByteArray, words);
        QFETCH(bool, home);
        FailOnWarnings();
        Start(home);
        if (QTest::currentTestFailed()) {
            return;
        }
        Refuse(words);
        OPEN_FORM();
        Type("Ship it");

        Press(Qt::Key_Return);

        QTRY_VERIFY_WITH_TIMEOUT(DialogOpen(), TIMEOUT_MS);
        QCOMPARE(Object("sessionsTrustTitle")->property("text").toString(),
                 QString("Trust this folder?"));
        // The keyboard is on Cancel, with the ring of the focus.
        QTRY_VERIFY_WITH_TIMEOUT(
            Part("sessionsTrustCancel")->property("visualFocus").toBool(),
            TIMEOUT_MS);
        const QString folder =
            Canonical(home ? Dir_->filePath("home") : BinPath("work/alpha"));
        QVERIFY2(DialogText().contains(folder), qPrintable(DialogText()));
        QCOMPARE(DialogText(),
                 QString("claude needs you to trust \"%1\" before it can "
                         "start a session there. \"Trust in terminal\" opens "
                         "a terminal where claude shows what the folder "
                         "enables and asks you.%2")
                     .arg(folder, home ? " Trust for the home directory lasts "
                                         "for this session only."
                                       : ""));
        QCOMPARE(Object("sessionsTrustButton")->property("text").toString(),
                 QString("Trust in terminal"));
        // Not the plain error: the form shows no reason, and the start ran
        // once.
        QVERIFY(Problem().isEmpty());
        QVERIFY(FormOpen());
        QVERIFY(Notice().isEmpty());
        QCOMPARE(Runs(), 1);
        {
            // Tab as on a Mac with Full Keyboard Access off: the dialog
            // chains its buttons itself (issue 736).
            const ScopedTabFocusTextControls textControlsOnly;
            Tab();
            QTRY_VERIFY_WITH_TIMEOUT(
                Part("sessionsTrustButton")->hasActiveFocus(), TIMEOUT_MS);
            Press(Qt::Key_Backtab, Qt::ShiftModifier);
            QTRY_VERIFY_WITH_TIMEOUT(
                Part("sessionsTrustCancel")->hasActiveFocus(), TIMEOUT_MS);
        }
        Snap(home ? "1-dialog-home" : "1-dialog-directory");
    }

    void CancelAndEscKeepTheDraft_data() {
        QTest::addColumn<bool>("withEsc");
        QTest::newRow("Cancel") << false;
        QTest::newRow("Esc") << true;
    }

    void CancelAndEscKeepTheDraft() {
        QFETCH(bool, withEsc);
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Refuse(UNTRUSTED_PROJECT);
        FILL_THE_DRAFT();
        CreateAndWaitForTheDialog();

        if (withEsc) {
            Press(Qt::Key_Escape);
        } else {
            Click(Part("sessionsTrustCancel"));
        }

        VerifyTheDraftIsKept();
    }

    void TrustInTerminalAsksAndOpensTheNewSession_data() {
        QTest::addColumn<bool>("home");
        QTest::addColumn<bool>("listedWithTheTypedPath");
        QTest::newRow("a project directory") << false << false;
        QTest::newRow("a project directory, listed as typed") << false << true;
        QTest::newRow("the home directory") << true << false;
    }

    void TrustInTerminalAsksAndOpensTheNewSession() {
        QFETCH(bool, home);
        QFETCH(bool, listedWithTheTypedPath);
        FailOnWarnings();
        Start(home);
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString directory =
            home ? Dir_->filePath("home") : BinPath("work/alpha");
        Refuse(home ? UNTRUSTED_HOME : UNTRUSTED_PROJECT);
        ArmTrust(listedWithTheTypedPath ? directory : Canonical(directory));
        FILL_THE_DRAFT();
        CreateAndWaitForTheDialog();

        Click(Part("sessionsTrustButton"));

        // The form is gone, and the terminal view runs the refused start in
        // its directory: claude asks there.
        QTRY_VERIFY_WITH_TIMEOUT(!DialogOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!FormOpen(), TIMEOUT_MS);
        WaitForTheQuestion(QFileInfo(directory).fileName());
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(Runs(), 2);
        // The pending start is not a session: the store does not keep it as the
        // open one, and the list has no row for it.
        WAIT_FOR_EFFECTS();
        QVERIFY(!QJsonDocument(StoredDocument()).toJson().contains("pending-"));
        QVERIFY(!Ids().contains(TRUSTED));
        // The head does not show the raw pending id: the ref is in no list.
        QTRY_COMPARE_WITH_TIMEOUT(HeadTitle(),
                                  QString::fromUtf8("Trusting a folder\u2026"),
                                  TIMEOUT_MS);
        Snap("1-asking");

        Answer('y');

        // The new session is listed, and the window opens it, with the
        // category and the name of the draft.
        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), TRUSTED, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("open"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Role(RowOf(TRUSTED), "category").toString(),
                                  QString("Brand new"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Role(RowOf(TRUSTED), "title").toString(),
                                  QString("Shipped"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Agent's own name"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(StoredOpened(), "claude/" + TRUSTED,
                                  TIMEOUT_MS);
        // The head is the name the draft gave the session, as the list has
        // it (the daemon serves the name as the title), not the agent's own.
        QTRY_COMPARE_WITH_TIMEOUT(HeadTitle(), QString("Shipped"), TIMEOUT_MS);
        // The refused run and the terminal's run are the same command, in the
        // same directory.
        QCOMPARE(BgRan().size(), 4);
        QCOMPARE(BgRan().value(0), Canonical(directory));
        QCOMPARE(BgRan().value(1), QString("[--bg][--][Ship it]"));
        QCOMPARE(BgRan().mid(2, 2), BgRan().mid(0, 2));
        QCOMPARE(Runs(), 2);
    }

    // The mode chosen in the form goes with the refused start: the terminal
    // that the dialog opens runs `claude --bg` with the same flags, and a
    // start in the default mode has no flag in either run.
    void TheModeSurvivesTheTrustFlow_data() {
        QTest::addColumn<int>("mode");
        QTest::addColumn<QString>("argv");
        QTest::newRow("Default") << 0 << QString("[--bg][--][Ship it]");
        QTest::newRow("Plan")
            << 1 << QString("[--bg][--permission-mode][plan][--][Ship it]");
        QTest::newRow("Accept edits")
            << 2
            << QString("[--bg][--permission-mode][acceptEdits][--][Ship it]");
        QTest::newRow("Auto")
            << 3 << QString("[--bg][--permission-mode][auto][--][Ship it]");
    }

    void TheModeSurvivesTheTrustFlow() {
        QFETCH(int, mode);
        QFETCH(QString, argv);
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString directory = BinPath("work/alpha");
        Refuse(UNTRUSTED_PROJECT);
        ArmTrust(Canonical(directory));
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(ModeBox()->hasActiveFocus(), TIMEOUT_MS);
        if (mode > 0) {
            ChooseMode(mode);
        }
        QTRY_COMPARE_WITH_TIMEOUT(ModeBox()->property("currentIndex").toInt(),
                                  mode, TIMEOUT_MS);
        // Create with Enter in the task: the button may lie below the fold.
        for (int step = 0; step < 3; ++step) {
            Press(Qt::Key_Backtab, Qt::ShiftModifier);
        }
        QTRY_VERIFY_WITH_TIMEOUT(TaskField()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(DialogOpen(), TIMEOUT_MS);
        // The refused run had the flags.
        QCOMPARE(BgRan().value(1), argv);

        Click(Part("sessionsTrustButton"));

        WaitForTheQuestion(QFileInfo(directory).fileName());
        if (QTest::currentTestFailed()) {
            return;
        }
        // The terminal's run is the same command: the flags too.
        QCOMPARE(Runs(), 2);
        QCOMPARE(BgRan().size(), 4);
        QCOMPARE(BgRan().value(3), argv);
        QCOMPARE(BgRan().mid(2, 2), BgRan().mid(0, 2));
    }

    // A session of the agent in the directory that is not the one the start
    // makes comes to the list after the click, and stays as it was: not
    // renamed, not in the category of the draft, not opened. The one the start
    // made is taken when claude says yes.
    void ASessionThatWasThereBeforeTheClickIsNotTaken_data() {
        QTest::addColumn<bool>("home");
        QTest::newRow("the list was empty at the click") << true;
        QTest::newRow("another client's older session") << false;
    }

    void ASessionThatWasThereBeforeTheClickIsNotTaken() {
        QFETCH(bool, home);
        FailOnWarnings();
        Start(home);
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString directory =
            Canonical(home ? Dir_->filePath("home") : BinPath("work/alpha"));
        Refuse(home ? UNTRUSTED_HOME : UNTRUSTED_PROJECT);
        ArmTrust(directory, Foreign(directory));
        FILL_THE_DRAFT();
        CreateAndWaitForTheDialog();
        Click(Part("sessionsTrustButton"));
        WaitForTheQuestion(QFileInfo(directory).fileName());
        if (QTest::currentTestFailed()) {
            return;
        }

        // The listing that was late, or the session of another client.
        QVERIFY(Put("agents.json", QJsonDocument(Listed(Foreign(directory)))
                                       .toJson(QJsonDocument::Compact)));
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(FOREIGN), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        const int foreignRow = RowOf(FOREIGN);
        QVERIFY(Pending());
        QCOMPARE(Role(foreignRow, "title").toString(),
                 QString("Someone else's"));
        QVERIFY(Role(foreignRow, "category").toString().isEmpty());
        QVERIFY(Notice().isEmpty());

        Answer('y');

        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), TRUSTED, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Role(RowOf(TRUSTED), "title").toString(),
                                  QString("Shipped"), TIMEOUT_MS);
        const int again = RowOf(FOREIGN);
        QCOMPARE(Role(again, "title").toString(), QString("Someone else's"));
        QVERIFY(Role(again, "category").toString().isEmpty());
    }

    void ADeclinedTrustKeepsClaudesOutput() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Refuse(UNTRUSTED_PROJECT);
        ArmTrust(Canonical(BinPath("work/alpha")));
        OPEN_FORM();
        Type("Ship it");
        CreateAndWaitForTheDialog();
        Click(Part("sessionsTrustButton"));
        WaitForTheQuestion("alpha");
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString pending = SelectedId();

        Answer('n');

        // The view ends with the status, and what claude printed stays.
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("ended"), TIMEOUT_MS);
        QVERIFY2(StatusText()->property("text").toString().contains(
                     "exited with code 1"),
                 qPrintable(StatusText()->property("text").toString()));
        QVERIFY(ScreenNow().contains("declined"));
        QCOMPARE(SelectedId(), pending);
        QVERIFY(!Ids().contains(TRUSTED));
        QCOMPARE(Runs(), 2);
        Snap("1-declined");
    }

    void OtherFailuresShowThePlainError() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Refuse("claude is broken\n");
        QVERIFY(TrustDialog() != nullptr);
        OPEN_FORM();
        Type("Ship it");

        Press(Qt::Key_Return);

        QTRY_VERIFY_WITH_TIMEOUT(Problem().contains("claude is broken"),
                                 TIMEOUT_MS);
        QVERIFY(Problem().startsWith("Not started: "));
        QVERIFY(!DialogOpen());
        QVERIFY(FormOpen());
        QVERIFY(SelectedId().isEmpty());
        QCOMPARE(Runs(), 1);
    }
};

QTEST_MAIN(SessionsTrustTest)
#include "sessions_trust_test.moc"
