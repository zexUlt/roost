// The search field and the form of a new session of the sessions panel in the
// shell's window: the keys that move the keyboard between the list, the field
// and the form, the draft of the form, and the start of a session through the
// command of the agent. The window, the daemon and the fake `claude` are
// helpers/sessions_window.hpp with a fake `claude` of its own that records what
// `--bg` is asked to do; the panels, the model and the plugin are the real
// ones. HOME is a temporary directory, and no real `claude` runs.
//
// With ROOST_TEST_SNAPSHOTS set to a directory, the cases save a picture of the
// window there, for a person to look at.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>

#include <unistd.h>

#include <algorithm>
#include <optional>

#include "api/api.hpp"
#include "helpers/announcements.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "helpers/snapshot.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/sessions_model.hpp"
#include "qml_api/theme.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

// OpenForm() and ToName() end the case where they fail, so that one miss does
// not turn into a chain of failed checks that follow from it.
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

// The keys of the sessions in the document `sessions`.
QString KeyOf(const QString& id) { return "claude/" + id; }

// The session that `claude --bg` starts: not in the fixture.
const QString STARTED = "bg-4e5f6071";

// A fake `claude`, steered by the files next to it: `agents` prints
// agents.json with the cwds of /work moved into this directory, which it
// makes, and adds a line to agents.polls, or, while agents.fail has content,
// fails with "claude is broken"; `attach` runs fake_tui; `--bg` adds
// a line to bg.runs, writes the directory it runs in and its arguments, each
// whole in brackets, to bg.ran, waits while bg.hold is there, kills its parent
// (the adapter) when bg.crash is there, fails with the exit code in bg.exit
// and the text of bg.stderr, else puts bg.agents in place of agents.json when
// it is there and prints bg.stdout.
constexpr const char* FORM_CLAUDE = R"sh(#!/bin/sh
dir=$(dirname "$0")
verb=$1
argv=; for a in "$@"; do argv="$argv[$a]"; done
if [ "$verb" = --bg ]; then verb=bg; fi
case "$verb" in
agents)
  echo poll >> "$dir/agents.polls"
  if [ -s "$dir/agents.fail" ]; then echo "claude is broken" >&2; exit 2; fi
  mkdir -p "$dir/work/alpha" "$dir/work/beta" "$dir/work/gamma" "$dir/work/delta" "$dir/work/other"
  sed 's|"/work/|"'"$dir"'/work/|g' "$dir/agents.json"
  ;;
attach)
  cd / && FAKE_TUI_GREETING=$2 exec "$dir/fake_tui"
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

class SessionsFormTest : public SessionsWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    QFont AppFont_;

    QString BinPath(const QString& name) const {
        return Dir_->filePath("bin/" + name);
    }

    bool Put(const QString& name, const QByteArray& content) const {
        QSaveFile file(BinPath(name));
        return file.open(QIODevice::WriteOnly) && file.write(content) >= 0 &&
               file.commit();
    }

    // The cwd and the arguments the fake claude was started with by --bg.
    QStringList BgRan() const {
        return QString::fromUtf8(ReadFile(BinPath("bg.ran")))
            .split('\n', Qt::SkipEmptyParts);
    }

    static QString Canonical(const QString& path) {
        return QFileInfo(path).canonicalFilePath();
    }

    // How many times the fake claude was asked to start a session.
    int Runs() const {
        return static_cast<int>(QString::fromUtf8(ReadFile(BinPath("bg.runs")))
                                    .split('\n', Qt::SkipEmptyParts)
                                    .size());
    }

    // The fake claude's start waits until this is called.
    void Release() { QVERIFY(QFile::remove(BinPath("bg.hold"))); }

    // How many times the fake claude was asked for the list of the agents.
    int Polls() const {
        return static_cast<int>(
            QString::fromUtf8(ReadFile(BinPath("agents.polls")))
                .split('\n', Qt::SkipEmptyParts)
                .size());
    }

    // How the backend of the second agent is: it lists (the given sessions),
    // answers the list with an error, is not there (no binary) or ends as it
    // starts.
    enum class EOtherBackend { Lists, FailsToList, NoBinary, ExitsAtStart };

    // A second agent, `other`, with the command `other.newSession`, behind
    // the fixture backend (the real roostd runs it as it runs the Claude
    // plugin). Added before Start. Its starts are counted in newSession.runs.
    bool AddOtherAgent(EOtherBackend backend = EOtherBackend::Lists,
                       const QJsonArray& sessions = {}) {
        const QDir dir(Dir_->filePath("plugins/other"));
        if (!dir.mkpath(".")) {
            return false;
        }
        if (backend != EOtherBackend::NoBinary &&
            !QFile::link(FIXTURE_BACKEND_PATH, dir.filePath("backend"))) {
            return false;
        }
        QJsonArray command{"backend"};
        if (backend == EOtherBackend::ExitsAtStart) {
            command.append("--crash-on-start");
        }
        const QJsonObject manifest{
            {"id", "other"},
            {"version", "1"},
            {"api", "0"},
            {"backend", QJsonObject{{"command", command}}},
            {"contributes",
             QJsonObject{{"agents", QJsonArray{QJsonObject{{"id", "other"}}}},
                         {"commands", QJsonArray{QJsonObject{
                                          {"id", "other.newSession"},
                                          {"title", "New other session"}}}}}},
        };
        QSaveFile file(dir.filePath("plugin.json"));
        return file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(manifest).toJson()) >= 0 &&
               file.commit() &&
               SetOtherList(backend == EOtherBackend::FailsToList, sessions);
    }

    // What the fixture backend of `other` answers to a list from now on (it
    // reads agent.json anew for each request): the sessions, or an error.
    bool SetOtherList(bool fails, const QJsonArray& sessions = {}) {
        const QJsonObject answer =
            fails ? QJsonObject{{"error",
                                 QJsonObject{{"code", -32000},
                                             {"message", "other is broken"}}}}
                  : QJsonObject{{"result", sessions}};
        const QJsonObject answers{
            {"agent.listSessions", QJsonObject{{"other", answer}}}};
        QSaveFile file(Dir_->filePath("plugins/other/agent.json"));
        return file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(answers).toJson()) >= 0 &&
               file.commit();
    }

    // The starts the second agent was asked for: {agent, args} each.
    QList<QJsonObject> OtherRuns() const {
        QList<QJsonObject> runs;
        for (const QByteArray& line :
             ReadFile(Dir_->filePath("plugins/other/newSession.runs"))
                 .split('\n')) {
            if (!line.isEmpty()) {
                runs.append(QJsonDocument::fromJson(line).object());
            }
        }
        return runs;
    }

    // The session of the second agent in its list.
    static QJsonObject OtherSession() {
        return {{"id", "o1"},
                {"title", "Other one"},
                {"cwd", "/tmp"},
                {"state", "idle"},
                {"startedAt", qint64{1790150400000}}};
    }

    // The font of the application, which the theme takes as its base, is a
    // state of the process: a case that changes it puts it back in cleanup().
    void ScaleAppFont(qreal factor) {
        QFont font = QGuiApplication::font();
        font.setPointSizeF(font.pointSizeF() * factor);
        QGuiApplication::setFont(font);
    }

    // What `claude agents` lists once STARTED is there.
    static QByteArray AgentsWithStarted() {
        QJsonArray all =
            QJsonDocument::fromJson(
                ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")))
                .array();
        all.append(QJsonObject{{"id", STARTED},
                               {"cwd", "/work/alpha"},
                               {"kind", "background"},
                               {"startedAt", qint64{1790150400000}},
                               {"name", "Agent's own name"},
                               {"state", "working"},
                               {"status", "busy"}});
        return QJsonDocument(all).toJson(QJsonDocument::Compact);
    }

    // The fake claude starts STARTED when asked, and lists it afterwards.
    void ArmStart() {
        QVERIFY(Put("bg.stdout", "backgrounded · " + STARTED.toUtf8() +
                                     " · Agent's own name\n"));
        QVERIFY(Put("bg.agents", AgentsWithStarted()));
    }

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

    // `withParts`: the panel must have the head and the form that the cases
    // drive; a case about what was there before the form goes without.
    // `empty`: `claude agents` lists no session, with `rows` 0.
    void Start(const QJsonObject& sections = {}, bool withParts = true,
               int rows = 4, const char* claude = FORM_CLAUDE,
               bool empty = false) {
        if (!sections.isEmpty()) {
            QVERIFY(Seed(sections));
        }
        Boot(rows, claude, empty);
        if (QTest::currentTestFailed() || !withParts) {
            return;
        }
        // A panel without the parts fails here, not on a null pointer.
        for (const char* name :
             {"sessionsNewButton", "sessionsNewForm", "sessionsNewTask",
              "sessionsNewName", "sessionsNewAgent", "sessionsNewDirectory",
              "sessionsNewCategory", "sessionsNewCreate", "sessionsNewBack"}) {
            QVERIFY2(Part(name) != nullptr, name);
        }
    }

    // The dialog that asks before d, r, R and x with a stop.
    bool QuestionOpen() {
        const QObject* const dialog =
            PanelOf(LIST)->findChild<QObject*>("sessionsQuestionDialog");
        return dialog != nullptr && dialog->property("visible").toBool();
    }

    QQuickItem* Part(const QString& name) {
        return PanelOf(LIST)->findChild<QQuickItem*>(name);
    }

    QString TextOf(const QString& name) {
        return Part(name)->property("text").toString();
    }

    QQuickItem* Form() { return Part("sessionsNewForm"); }
    QQuickItem* TaskField() { return Part("sessionsNewTask"); }
    QQuickItem* NameField() { return Part("sessionsNewName"); }
    QQuickItem* AgentBox() { return Part("sessionsNewAgent"); }
    QQuickItem* ModeBox() { return Part("sessionsNewMode"); }
    QQuickItem* DirectoryField() { return Part("sessionsNewDirectory"); }
    QQuickItem* CategoryBox() { return Part("sessionsNewCategory"); }
    QQuickItem* CategoryName() { return Part("sessionsNewCategoryName"); }
    QQuickItem* CreateButton() { return Part("sessionsNewCreate"); }
    QQuickItem* BackLink() { return Part("sessionsNewBack"); }

    bool FormOpen() { return PanelOf(LIST)->property("newOpen").toBool(); }

    QString Query() { return List()->property("query").toString(); }

    QString Notice() {
        return Part("sessionsNotice")->isVisible() ? TextOf("sessionsNotice")
                                                   : QString();
    }

    // The failure of a start that was cancelled: its own line of the footer,
    // which stays.
    QString Failure() {
        return Part("sessionsError")->isVisible() ? TextOf("sessionsError")
                                                  : QString();
    }

    // Why the start failed, as the form shows it next to Create.
    QString Problem() {
        const QQuickItem* const problem = Part("sessionsNewProblem");
        return problem != nullptr && problem->isVisible()
                   ? problem->property("text").toString()
                   : QString();
    }

    void Type(const QString& text) {
        for (const QChar c : text) {
            QTest::sendKeyEvent(QTest::Click, Window(),
                                static_cast<Qt::Key>(c.toUpper().unicode()),
                                QString(c), Qt::NoModifier);
        }
    }

    void Tab() { Press(Qt::Key_Tab); }
    void BackTab() { Press(Qt::Key_Backtab, Qt::ShiftModifier); }

    void Click(QQuickItem* item) {
        ClickAt(item, item->width() / 2, item->height() / 2);
    }

    // The item is shown, has a size and its centre lies inside the window. An
    // item whose layout has not run yet sits at the origin of its parent with
    // no size, and a click at its centre lands on something else.
    bool Placed(const QQuickItem* item) {
        const QRectF window(QPointF(0, 0), QSizeF(Window()->size()));
        return item->isVisible() && item->width() > 0 && item->height() > 0 &&
               window.contains(item->mapToScene(
                   QPointF(item->width() / 2, item->height() / 2)));
    }

    // The layouts run in the polish of a frame, before it is drawn: when a
    // frame that was asked for after the call has been swapped, every layout
    // that was pending at the call has run.
    void WaitForFrame() {
        QSignalSpy swapped(Window(), &QQuickWindow::frameSwapped);
        Window()->update();
        QVERIFY(!swapped.isEmpty() || swapped.wait(TIMEOUT_MS));
    }

    // A control of the form that the scroll of the form has put out of sight
    // (the form is taller than the window shows) is scrolled into it, as the
    // wheel of the user would: a click on it would land on the hint.
    void RevealInForm(QQuickItem* item) {
        QObject* const scroll = Part("sessionsNewScroll");
        for (const QQuickItem* owner = item; owner != nullptr;
             owner = owner->parentItem()) {
            if (owner == scroll) {
                QVERIFY(QMetaObject::invokeMethod(
                    scroll, "reveal",
                    Q_ARG(QVariant, QVariant::fromValue(item))));
                return;
            }
        }
    }

    // A click at a point of the item, in its own coordinates, once the item
    // has its place.
    void ClickAt(QQuickItem* item, qreal x, qreal y) {
        // Laid out, not yet in sight: the scroll of the form may hold it above
        // or below what the window shows.
        QTRY_VERIFY_WITH_TIMEOUT(
            item->isVisible() && item->width() > 0 && item->height() > 0,
            TIMEOUT_MS);
        WaitForFrame();
        if (QTest::currentTestFailed()) {
            return;
        }
        // The layout of the frame is in: only now is there a place to reveal.
        RevealInForm(item);
        WaitForFrame();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Placed(item), TIMEOUT_MS);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          item->mapToScene(QPointF(x, y)).toPoint());
    }

    // The `+` button, then waits until the task has the keyboard. With the form
    // open already, the button is hidden and there is nothing to click.
    void OpenForm() {
        if (!FormOpen()) {
            Click(Part("sessionsNewButton"));
        }
        QTRY_VERIFY_WITH_TIMEOUT(FormOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(TaskField()->hasActiveFocus(), TIMEOUT_MS);
    }

    // The link back to the list: the keyboard on it draws the ring of `focus`
    // outside it with a gap of 2 px, as FormButton does, not a border of the
    // link itself.
    void VerifyTheLinkRing() {
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(BackLink()->hasActiveFocus(), TIMEOUT_MS);
        const Theme* theme = Singleton_->theme();
        auto* ring = BackLink()->findChild<QQuickItem*>("focusRing");
        QVERIFY(ring != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(ring->isVisible(), TIMEOUT_MS);
        QCOMPARE(QQmlProperty(ring, "border.width").read().toInt(),
                 theme->cursorRingWidth());
        QCOMPARE(QQmlProperty(ring, "border.color").read().value<QColor>(),
                 theme->focus());
        const QRectF link = BackLink()->mapRectToScene(
            QRectF(0, 0, BackLink()->width(), BackLink()->height()));
        const QRectF outer =
            ring->mapRectToScene(QRectF(0, 0, ring->width(), ring->height()));
        const qreal grow = 2 + theme->cursorRingWidth();
        QCOMPARE(outer, link.adjusted(-grow, -grow, grow, grow));
    }

    // Moves the keyboard to the name and waits for it.
    void ToName() {
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(NameField()->hasActiveFocus(), TIMEOUT_MS);
    }

    // From the name to the directory: through the agent row and, for an agent
    // with modes, the mode row, which have the keyboard on the way.
    void ToDirectory() {
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        if (ModeBox()->isVisible()) {
            Tab();
            QTRY_VERIFY_WITH_TIMEOUT(ModeBox()->hasActiveFocus(), TIMEOUT_MS);
        }
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(DirectoryField()->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    // From the name to the category: through the agent row and the directory.
    void ToCategory() {
        ToDirectory();
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(CategoryBox()->hasActiveFocus(), TIMEOUT_MS);
    }

    static QObject* PopupOf(QQuickItem* box) {
        return qvariant_cast<QObject*>(box->property("popup"));
    }

    QObject* CategoryPopup() { return PopupOf(CategoryBox()); }

    // Opens the list of the box that has the keyboard with Space, walks it
    // with Down or Up to the entry at `index` and takes it with Enter: an
    // explicit choice, unlike a Down on the closed box.
    void PickWithKeys(QQuickItem* box, int index) {
        Press(Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(PopupOf(box)->property("visible").toBool(),
                                 TIMEOUT_MS);
        for (int step = 0;
             step < 8 && box->property("highlightedIndex").toInt() != index;
             ++step) {
            Press(box->property("highlightedIndex").toInt() < index
                      ? Qt::Key_Down
                      : Qt::Key_Up);
        }
        QCOMPARE(box->property("highlightedIndex").toInt(), index);
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!PopupOf(box)->property("visible").toBool(),
                                 TIMEOUT_MS);
    }

    void PickCategoryWithKeys(int index) { PickWithKeys(CategoryBox(), index); }

    // The entries of the agent list, as it shows them, and the one it shows.
    QStringList AgentChoices() {
        return AgentBox()->property("model").toStringList();
    }
    QString CurrentAgent() {
        return AgentBox()->property("currentText").toString();
    }

    // The agent under the cursor of the list.
    QString CursorAgent() {
        return Role(ViewRow(Cursor()), "agent").toString();
    }

    // The entries of the mode list and the one it shows.
    QStringList ModeChoices() {
        return ModeBox()->property("model").toStringList();
    }
    QString CurrentMode() {
        return ModeBox()->property("currentText").toString();
    }

    // The modes the view of the panel stored as the last ones chosen in the
    // form, {agent: mode id}.
    QJsonObject StoredNewModes() {
        const QJsonObject views = StoredDocument().value("view").toObject();
        for (auto it = views.begin(); it != views.end(); ++it) {
            const QJsonObject modes =
                it.value().toObject().value("newModes").toObject();
            if (!modes.isEmpty()) {
                return modes;
            }
        }
        return {};
    }

    // The agent the view of the panel stored as the last one chosen in the
    // form: the view of the panel is one member of `view` in the document.
    QString StoredNewAgent() {
        const QJsonObject views = StoredDocument().value("view").toObject();
        for (auto it = views.begin(); it != views.end(); ++it) {
            const QString agent =
                it.value().toObject().value("newAgent").toString();
            if (!agent.isEmpty()) {
                return agent;
            }
        }
        return {};
    }

    // The window is a new one: its list has read the document and settled.
    void WaitForTheListToBeReady() {
        QTRY_VERIFY_WITH_TIMEOUT(PanelOf(LIST)
                                     ->findChild<QObject*>("sessionsModel")
                                     ->property("ready")
                                     .toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!PanelOf(LIST)->property("resetting").toBool(),
                                 TIMEOUT_MS);
    }

    // "New category…" (the last entry) chosen in the list, the keyboard in
    // the box: the keyboard goes to the field of the name.
    void ChooseNewCategory() {
        QTRY_VERIFY_WITH_TIMEOUT(CategoryBox()->hasActiveFocus(), TIMEOUT_MS);
        PickCategoryWithKeys(CategoryBox()->property("count").toInt() - 1);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryName()->hasActiveFocus(), TIMEOUT_MS);
    }

    // The place of a control inside the form, in the coordinates of the form.
    QRectF InForm(QQuickItem* item) {
        return QRectF(item->mapToItem(Form(), QPointF(0, 0)),
                      QSizeF(item->width(), item->height()));
    }

    // The control has the keyboard and lies inside what the form shows: below
    // its top and above the hint.
    void VerifyShown(QQuickItem* item, const char* what) {
        QTRY_VERIFY2_WITH_TIMEOUT(item->hasActiveFocus(), what, TIMEOUT_MS);
        const qreal hint = Part("sessionsNewHint")->y();
        QTRY_VERIFY2_WITH_TIMEOUT(
            InForm(item).top() >= 0 && InForm(item).bottom() <= hint, what,
            TIMEOUT_MS);
    }

    // Every control of the form, as Tab reaches it, is inside the form when it
    // has the keyboard; Create included (the arrow back is in the header: it
    // only has the keyboard).
    void VerifyTabShowsEveryControl() {
        OPEN_FORM();
        Type("Ship it");
        VerifyShown(TaskField(), "task");
        Tab();
        VerifyShown(NameField(), "name");
        Tab();
        VerifyShown(AgentBox(), "agent");
        Tab();
        VerifyShown(ModeBox(), "mode");
        Tab();
        VerifyShown(DirectoryField(), "directory");
        Tab();
        VerifyShown(CategoryBox(), "category");
        Tab();
        VerifyShown(CreateButton(), "create");
        Snap("scrolled-to-create");
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(BackLink()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        VerifyShown(TaskField(), "task again");
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(BackLink()->hasActiveFocus(), TIMEOUT_MS);
        BackTab();
        VerifyShown(CreateButton(), "create again");
        // The hint does not cover a control, and nothing is cut off.
        QVERIFY(InForm(CreateButton()).bottom() <=
                Part("sessionsNewHint")->y());
    }

    void VerifyListShown() {
        // Create closes the form when the agent has answered.
        QTRY_VERIFY_WITH_TIMEOUT(!FormOpen(), TIMEOUT_MS);
        QVERIFY(!Form()->isVisible());
        QVERIFY(Part("sessionsHead")->isVisible());
        QVERIFY(ListView()->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
    }

    void Snap(const QString& step) { QVERIFY(SaveSnapshot(Window(), step)); }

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

    // Create on the draft, and the form after a failure: open, the draft as it
    // was, the reason next to Create, Create usable again.
    void VerifyFailureKeepsTheDraft(const QString& reason) {
        Click(CreateButton());
        QTRY_VERIFY_WITH_TIMEOUT(Problem().contains(reason), TIMEOUT_MS);
        QVERIFY(FormOpen());
        QCOMPARE(TextOf("sessionsNewTask"), QString("Ship it"));
        QCOMPARE(TextOf("sessionsNewName"), QString("Shipped"));
        QVERIFY(CategoryName()->isVisible());
        QCOMPARE(TextOf("sessionsNewCategoryName"), QString("Brand new"));
        QCOMPARE(CategoryBox()->property("currentText").toString(),
                 QString("New category…"));
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);
        QCOMPARE(TextOf("sessionsNewCreate"), QString("Create session"));
        // The footer does not say it a second time.
        QVERIFY(Notice().isEmpty());
        QVERIFY(Problem().startsWith("Not started: ") || Problem() == reason);
        Snap("1-failed");
    }

    // The problem of the form names `other` and one of the reasons, whole; of
    // one that ends in ": " the rest is the text of the system.
    bool ProblemIsOneOf(const QStringList& reasons) {
        const QString problem = Problem();
        return std::ranges::any_of(reasons, [&](const QString& reason) {
            const QString expected = "other is unavailable: " + reason;
            return reason.endsWith(": ") ? problem.startsWith(expected)
                                         : problem == expected;
        });
    }

    // The agent that cannot list stays in the list, marked; chosen, it gives
    // its reason under Create, Create is off, and nothing starts. More than
    // one reason where roostd has more than one true answer.
    void VerifyUnavailableAgentIsMarkedAndRefused(const QStringList& reasons) {
        QTRY_VERIFY_WITH_TIMEOUT(UnavailableNow().startsWith("other: "),
                                 TIMEOUT_MS);
        OPEN_FORM();
        Type("Ship it");
        QTRY_COMPARE_WITH_TIMEOUT(
            AgentChoices(), (QStringList{"claude", "other (unavailable)"}),
            TIMEOUT_MS);
        QVERIFY(Problem().isEmpty());
        QVERIFY(CreateButton()->property("enabled").toBool());
        TO_NAME();
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);

        PickWithKeys(AgentBox(), 1);

        QTRY_VERIFY2_WITH_TIMEOUT(ProblemIsOneOf(reasons),
                                  qPrintable(Problem()), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);
        Snap("1-unavailable-agent");
        // Enter in the task does what Create does: nothing. The form asks
        // roostd for nothing, so that there is no answer to wait for.
        BackTab();
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(TaskField()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Return);
        QVERIFY(!PanelOf(LIST)->property("newStarting").toBool());
        QCOMPARE(TextOf("sessionsNewCreate"), QString("Create session"));
        QVERIFY(FormOpen());
        QCOMPARE(Runs(), 0);
        QVERIFY(OtherRuns().isEmpty());

        // An agent that can start gives the form back.
        Tab();
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        PickWithKeys(AgentBox(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(Problem().isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);
    }

    // The list is not polled: the agents are asked again when an event of an
    // adapter says so, or while one cannot list. The test says so.
    void ListAgainNow() { Singleton_->sessions()->refresh(); }

    // The entries of the agent row once the list is asked again: the claude
    // adapter polls on its own, and what its poll found comes to roostd's
    // answer to the next ask.
    bool ChoicesAfterListingAgain(const QStringList& expected) {
        ListAgainNow();
        return AgentChoices() == expected;
    }

    // The form of an `other`-and-claude pair with `other` the agent of the
    // form, as the cursor makes it (a session of `other` under it) or as a
    // pick does, with a task typed.
    void OpenFormWithOtherChosen(bool byPick) {
        if (byPick) {
            OPEN_FORM();
            Type("Ship it");
            TO_NAME();
            Tab();
            QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(AgentChoices().size(), 2, TIMEOUT_MS);
            PickWithKeys(AgentBox(), 1);
        } else {
            for (int step = 0; step < 12 && CursorAgent() != "other"; ++step) {
                Press(Qt::Key_Down);
            }
            QCOMPARE(CursorAgent(), QString("other"));
            OPEN_FORM();
            Type("Ship it");
        }
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("other"), TIMEOUT_MS);
    }

    // Create, and the session is started by `other` and by nobody else.
    void VerifyOtherStartsTheSession() {
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);
        Click(CreateButton());
        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(OtherRuns().size(), 1, TIMEOUT_MS);
        QCOMPARE(OtherRuns().value(0).value("agent").toString(),
                 QString("other"));
        QCOMPARE(Runs(), 0);
    }

    // The list of the other agent fails and recovers: the model of the row
    // changes each time, and the row goes on showing the agent that was chosen.
    void VerifyChosenAgentStaysWhenAnotherListFailsAndRecovers(bool byPick) {
        OpenFormWithOtherChosen(byPick);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("agents.fail", "1"));
        QTRY_VERIFY_WITH_TIMEOUT(
            ChoicesAfterListingAgain({"claude (unavailable)", "other"}),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("other"), TIMEOUT_MS);
        QVERIFY(Problem().isEmpty());
        QVERIFY(CreateButton()->property("enabled").toBool());

        QVERIFY(Put("agents.fail", ""));
        QTRY_COMPARE_WITH_TIMEOUT(AgentChoices(),
                                  (QStringList{"claude", "other"}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("other"), TIMEOUT_MS);
        QVERIFY(Problem().isEmpty());
        VerifyOtherStartsTheSession();
    }

    // The chosen agent cannot list for a while: the row marks it and says why,
    // Create is off; when it lists again the row shows it as it was chosen and
    // Create starts it.
    void VerifyChosenAgentBecomesUnavailableAndRecovers(bool byPick) {
        OpenFormWithOtherChosen(byPick);
        if (QTest::currentTestFailed()) {
            return;
        }
        const QJsonArray sessions =
            byPick ? QJsonArray{} : QJsonArray{OtherSession()};
        QVERIFY(SetOtherList(true, sessions));
        ListAgainNow();
        QTRY_COMPARE_WITH_TIMEOUT(
            AgentChoices(), (QStringList{"claude", "other (unavailable)"}),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(),
                                  QString("other (unavailable)"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Problem() == "other is unavailable: other is broken", TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);

        QVERIFY(SetOtherList(false, sessions));
        QTRY_COMPARE_WITH_TIMEOUT(AgentChoices(),
                                  (QStringList{"claude", "other"}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("other"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Problem().isEmpty(), TIMEOUT_MS);
        VerifyOtherStartsTheSession();
    }

private slots:
    void init() {
        AppFont_ = QGuiApplication::font();
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
    }

    void cleanup() {
        Teardown();
        Home_.reset();
        QGuiApplication::setFont(AppFont_);
    }

    // The list has no search field of its own: the key of the search (Slash
    // in the list) opens the palette of the window on the sessions, the field
    // of the palette has the keyboard, and Esc gives it back to the list.
    void SlashOpensThePaletteOnTheSessionsAndEscReturnsToTheList() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Part("sessionsSearch") == nullptr);
        QVERIFY(Part("sessionsSearchInput") == nullptr);
        QVERIFY(ListView()->hasActiveFocus());

        PressListCommand(Qt::Key_Slash);

        QTRY_VERIFY_WITH_TIMEOUT(ThePaletteIsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ThePaletteField()->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(!ThePalette()->property("commandMode").toBool());
        // The "/" is a key of the list, not a character of the field.
        QCOMPARE(ThePaletteField()->property("text").toString(), QString());

        Type("flaky");
        const auto* const rows =
            Root()->findChild<QAbstractItemModel*>("paletteSessions");
        QVERIFY(rows != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(rows->rowCount(), 1, TIMEOUT_MS);
        Snap("1-palette");
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!ThePaletteIsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
        // The list is not filtered by it.
        QCOMPARE(Query(), QString());
        QCOMPARE(Ids(), ORDER);
    }

    void NewOpensTheFormInPlaceOfTheList() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!Form()->isVisible());
        QCOMPARE(Part("sessionsNewButton")->property("tip").toString(),
                 QString("New session"));
        QVERIFY(Part("sessionsNewButton")->isVisible());

        OPEN_FORM();

        QVERIFY(Form()->isVisible());
        QVERIFY(!Part("sessionsHead")->isVisible());
        QVERIFY(!Part("sessionsNewButton")->isVisible());
        QVERIFY(!ListView()->isVisible());
        // The header has the arrow (Tabler arrow-left) back and the title; the
        // form has neither.
        QCOMPARE(Part("sessionsNewBack")->property("tip").toString(),
                 QString("Back to the list"));
        QQuickItem* const arrow = Part("sessionsNewBackIcon");
        QVERIFY(arrow != nullptr);
        QCOMPARE(arrow->width(), 16.0);
        QVERIFY(arrow->property("paths").toString().contains("M5 12l6 -6"));
        QCOMPARE(PanelOf(LIST)->property("panelTitle").toString(),
                 QString("New session"));
        QVERIFY(Part("sessionsNewTitle") == nullptr);
        QCOMPARE(TextOf("sessionsNewCreate"), QString("Create session"));
        QCOMPARE(TaskField()->height(), 38.0);
        QCOMPARE(NameField()->height(), 38.0);
        QCOMPARE(NameField()->property("placeholderText").toString(),
                 QString("Named by the agent"));
        QVERIFY(TaskField()->y() < NameField()->y());
        QVERIFY(NameField()->y() < AgentBox()->y());
        QVERIFY(AgentBox()->y() < DirectoryField()->y());
        QVERIFY(DirectoryField()->y() < CategoryBox()->y());
        QVERIFY(!CreateButton()->property("enabled").toBool());
        Snap("1-empty");
    }

    void TabAndBacktabWalkTheFieldsOfTheForm() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        Type("Ship it");

        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(NameField()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(ModeBox()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(DirectoryField()->hasActiveFocus(),
                                 TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(CategoryBox()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        // A task makes the button usable, so that Tab reaches it.
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(BackLink()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(TaskField()->hasActiveFocus(), TIMEOUT_MS);

        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(BackLink()->hasActiveFocus(), TIMEOUT_MS);
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->hasActiveFocus(), TIMEOUT_MS);
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(CategoryBox()->hasActiveFocus(), TIMEOUT_MS);
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(DirectoryField()->hasActiveFocus(),
                                 TIMEOUT_MS);
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(ModeBox()->hasActiveFocus(), TIMEOUT_MS);
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(NameField()->hasActiveFocus(), TIMEOUT_MS);
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(TaskField()->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(TextOf("sessionsNewTask"), QString("Ship it"));
    }

    void ANewCategoryAddsItsFieldToTheTabOrder() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        QVERIFY(!CategoryName()->isVisible());
        TO_NAME();
        ToCategory();

        // Down on the closed box takes the next entry, "New category…", and
        // the field of its name appears; the keyboard stays on the box, which
        // is only being walked through.
        Press(Qt::Key_Down);

        QTRY_VERIFY_WITH_TIMEOUT(CategoryName()->isVisible(), TIMEOUT_MS);
        QVERIFY(CategoryBox()->hasActiveFocus());
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(CategoryName()->hasActiveFocus(), TIMEOUT_MS);
        Type("Ops");
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(CategoryBox()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(CategoryName()->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(TextOf("sessionsNewCategoryName"), QString("Ops"));
    }

    void EscCancelsTheFormAndDropsTheDraft() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        Type("Half");

        Press(Qt::Key_Escape);

        VerifyListShown();
        QVERIFY(BgRan().isEmpty());
        // A form opened again starts empty.
        OPEN_FORM();
        QCOMPARE(TextOf("sessionsNewTask"), QString());
        QCOMPARE(TextOf("sessionsNewName"), QString());
    }

    void EscCancelsFromTheOtherControlsToo() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        Type("x");
        TO_NAME();
        ToCategory();
        Press(Qt::Key_Escape);
        VerifyListShown();

        OPEN_FORM();
        Type("x");
        TO_NAME();
        // Tab in the directory field completes first and moves on when it has
        // nothing to complete, after the thread that lists: wait for it.
        ToDirectory();
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(CategoryBox()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Escape);
        VerifyListShown();
    }

    void TheLinkBackHasTheRingOfTheFocusOutsideIt() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        VerifyTheLinkRing();
    }

    void TheLinkBackCancelsTheForm() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        Type("Half");

        Click(BackLink());

        VerifyListShown();
        QVERIFY(BgRan().isEmpty());
    }

    void TheDraftSurvivesTheKeyboardGoingToAnotherPanel() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        Type("Shipping");
        ToCategory();
        ChooseNewCategory();
        Type("Ops");

        // The keyboard goes to the terminal's panel and back to the list's.
        Terminal()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(!CategoryName()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(FormOpen());
        QCOMPARE(TextOf("sessionsNewTask"), QString("Ship it"));
        QCOMPARE(TextOf("sessionsNewName"), QString("Shipping"));
        PanelOf(LIST)->forceActiveFocus();

        QTRY_VERIFY_WITH_TIMEOUT(CategoryName()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(FormOpen());
        QCOMPARE(TextOf("sessionsNewTask"), QString("Ship it"));
        QCOMPARE(TextOf("sessionsNewName"), QString("Shipping"));
        QCOMPARE(TextOf("sessionsNewCategoryName"), QString("Ops"));
        QVERIFY(CreateButton()->property("enabled").toBool());
        Snap("1-draft");
    }

    void CreateStartsTheSessionThroughTheCommandOfTheAgent() {
        FailOnWarnings();
        Start(QJsonObject{{"categories", QJsonObject{{KeyOf(BETA), "Ops"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        QSignalSpy activated(PanelOf(LIST), SIGNAL(activated()));
        // BETA's category comes first: the cursor starts on it.
        for (int step = 0; step < 8 && CursorId() != ALPHA; ++step) {
            Press(Qt::Key_Down);
        }
        QCOMPARE(CursorId(), ALPHA);
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        Type("Shipped");
        ToCategory();
        // The known category after "Uncategorized".
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(
            CategoryBox()->property("currentText").toString(), QString("Ops"),
            TIMEOUT_MS);

        Click(CreateButton());

        // The form is gone and the keyboard is back in the list.
        VerifyListShown();
        // The command of the agent ran in the directory of the session under
        // the cursor, with the task as its prompt.
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)), Canonical(BinPath("work/alpha")));
        QCOMPARE(BgRan().value(1), QString("[--bg][--][Ship it]"));
        // The session is listed with the next list of the agent, under the
        // category, with the name of the form as its title, not the task;
        // nothing is opened.
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        const int row = ViewRow(static_cast<int>(Ids().indexOf(STARTED)));
        QTRY_COMPARE_WITH_TIMEOUT(Role(row, "category").toString(),
                                  QString("Ops"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Role(row, "title").toString(),
                                  QString("Shipped"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Agent's own name"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredDocument().value("names").toObject().value(KeyOf(STARTED)),
            QJsonValue("Shipped"), TIMEOUT_MS);
        QVERIFY(SelectedId().isEmpty());
        QCOMPARE(activated.count(), 0);
        Snap("1-after-create");
    }

    void ANewCategoryIsCreatedWithEnterInItsField() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToCategory();
        ChooseNewCategory();
        Type("Brand new");

        Press(Qt::Key_Return);

        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().value(1),
                                  QString("[--bg][--][Ship it]"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        const int row = ViewRow(static_cast<int>(Ids().indexOf(STARTED)));
        QTRY_COMPARE_WITH_TIMEOUT(Role(row, "category").toString(),
                                  QString("Brand new"), TIMEOUT_MS);
    }

    // The mode of the form is `--permission-mode` of the `claude --bg` the
    // adapter runs, after `--bg` and before the prompt; Default sends none, so
    // claude's own settings apply.
    void TheModeOfTheFormIsInTheFlagsOfTheStart_data() {
        QTest::addColumn<int>("mode");
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("argv");
        QTest::newRow("Default")
            << 0 << "Default" << QString("[--bg][--][Ship it]");
        QTest::newRow("Plan")
            << 1 << "Plan"
            << QString("[--bg][--permission-mode][plan][--][Ship it]");
        QTest::newRow("Accept edits")
            << 2 << "Accept edits"
            << QString("[--bg][--permission-mode][acceptEdits][--][Ship it]");
        QTest::newRow("Auto")
            << 3 << "Auto"
            << QString("[--bg][--permission-mode][auto][--][Ship it]");
    }

    void TheModeOfTheFormIsInTheFlagsOfTheStart() {
        QFETCH(int, mode);
        QFETCH(QString, title);
        QFETCH(QString, argv);
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        OPEN_FORM();
        QTRY_VERIFY_WITH_TIMEOUT(ModeBox()->isVisible(), TIMEOUT_MS);
        QCOMPARE(ModeChoices(),
                 (QStringList{"Default", "Plan", "Accept edits", "Auto"}));
        Type("Ship it");
        TO_NAME();
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(ModeBox()->hasActiveFocus(), TIMEOUT_MS);
        if (mode > 0) {
            PickWithKeys(ModeBox(), mode);
        }
        QTRY_COMPARE_WITH_TIMEOUT(CurrentMode(), title, TIMEOUT_MS);

        Click(CreateButton());

        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(BgRan().value(1), argv);
    }

    // The choice is kept for the agent in the view of the panel, not for the
    // draft: a form opened again, in the same window or a new one, shows it,
    // and starts with it without a touch. An agent with no modes has no Mode
    // row, and the choice of another agent does not reach its start.
    void TheModeIsRememberedPerAgent() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent());
        Start({}, true, 0, FORM_CLAUDE, true);
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        QTRY_COMPARE_WITH_TIMEOUT(AgentChoices().size(), 2, TIMEOUT_MS);
        QCOMPARE(CurrentAgent(), QString("claude"));
        QVERIFY(StoredNewModes().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(ModeBox()->isVisible(), TIMEOUT_MS);
        QCOMPARE(CurrentMode(), QString("Default"));
        Tab();
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(ModeBox()->hasActiveFocus(), TIMEOUT_MS);
        PickWithKeys(ModeBox(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredNewModes(), (QJsonObject{{"claude", "plan"}}), TIMEOUT_MS);

        // The other agent has no modes: no row, and Tab goes from the agent to
        // the directory.
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        PickWithKeys(AgentBox(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("other"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!ModeBox()->isVisible(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(DirectoryField()->hasActiveFocus(),
                                 TIMEOUT_MS);
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        PickWithKeys(AgentBox(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("claude"),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(CurrentMode(), QString("Plan"), TIMEOUT_MS);

        // Nothing was created: the choice is kept all the same.
        Press(Qt::Key_Escape);
        VerifyListShown();
        OPEN_FORM();
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("claude"),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(CurrentMode(), QString("Plan"), TIMEOUT_MS);
        Press(Qt::Key_Escape);
        VerifyListShown();

        // And in a new window: it is in the view of the panel.
        CloseWindow();
        OpenWindow();
        WaitForTheListToBeReady();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        OPEN_FORM();
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("claude"),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(CurrentMode(), QString("Plan"), TIMEOUT_MS);

        // Create with no touch of the mode: the remembered one starts.
        Type("Ship it");
        Click(CreateButton());
        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(BgRan().value(1),
                 QString("[--bg][--permission-mode][plan][--][Ship it]"));

        // The other agent starts while Plan is remembered for claude: its
        // start carries no mode flag.
        OpenFormWithOtherChosen(true);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);
        Click(CreateButton());
        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(OtherRuns().size(), 1, TIMEOUT_MS);
        QCOMPARE(BgRan().size(), 2);
        QVERIFY(!QJsonDocument(OtherRuns().value(0))
                     .toJson()
                     .contains("permission-mode"));
    }

    // A stored id that the form does not offer (any more) shows the first
    // mode, and the start sends no flag.
    void AnUnknownStoredModeShowsDefaultAndSendsNoFlag() {
        FailOnWarnings();
        Start({{"view",
                QJsonObject{{"newModes",
                             QJsonObject{{"claude", "bypassPermissions"}}}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        OPEN_FORM();
        QTRY_VERIFY_WITH_TIMEOUT(ModeBox()->isVisible(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(CurrentMode(), QString("Default"),
                                  TIMEOUT_MS);
        Type("Ship it");
        Click(CreateButton());
        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(BgRan().value(1), QString("[--bg][--][Ship it]"));
    }

    void CreateWithATaskAndNoNameLeavesTheTitleToTheAgent() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        OPEN_FORM();
        Type("Ship it");
        // A task alone is enough.
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);
        Snap("2-task-only");
        TO_NAME();
        // A blank name is no name.
        Type("  ");
        ToCategory();
        ChooseNewCategory();
        Type("Brand new");

        Press(Qt::Key_Return);

        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().value(1),
                                  QString("[--bg][--][Ship it]"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        const int row = ViewRow(static_cast<int>(Ids().indexOf(STARTED)));
        // The category is set before the rename would be asked for: once it
        // is in the document, the answer of the command was handled whole.
        QTRY_COMPARE_WITH_TIMEOUT(StoredDocument()
                                      .value("categories")
                                      .toObject()
                                      .value(KeyOf(STARTED)),
                                  QJsonValue("Brand new"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Agent's own name"),
                                 TIMEOUT_MS);
        QCOMPARE(Role(row, "title").toString(), QString("Agent's own name"));
        QVERIFY(!StoredDocument().value("names").toObject().contains(
            KeyOf(STARTED)));
    }

    void NothingStartsWithoutATask() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        OPEN_FORM();
        QVERIFY(!CreateButton()->property("enabled").toBool());

        // A name is not enough.
        TO_NAME();
        Type("Shipping");
        QVERIFY(!CreateButton()->property("enabled").toBool());
        // Enter in the name, in an empty task and in a blank one starts
        // nothing; the command that would answer is armed.
        Press(Qt::Key_Return);
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(TaskField()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Return);
        Type("  ");
        Press(Qt::Key_Return);
        Click(CreateButton());

        // A start says "Starting…" at once, in the panel; the form is still
        // open and the button is as it was.
        QVERIFY(FormOpen());
        QVERIFY(!CreateButton()->property("enabled").toBool());
        QCOMPARE(TextOf("sessionsNewName"), QString("Shipping"));
        QVERIFY(Notice().isEmpty());
        // Barrier: two more polls of the agents, one of which started after
        // the last key. A command of the agent that the keys had started would
        // have been run, and listed, by then.
        const int polls = Polls();
        QTRY_VERIFY_WITH_TIMEOUT(Polls() >= polls + 2, TIMEOUT_MS);
        QVERIFY(BgRan().isEmpty());
        QVERIFY(!Ids().contains(STARTED));
        QVERIFY(Notice().isEmpty());
    }

    void NewWhileThePromptIsOpenTypesIntoTheTask() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(QMetaObject::invokeMethod(PanelOf(LIST), "openSessionPrompt",
                                          Q_ARG(QVariant, "category"),
                                          Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY_WITH_TIMEOUT(Part("sessionsPromptInput")->hasActiveFocus(),
                                 TIMEOUT_MS);
        Type("half");

        Click(Part("sessionsNewButton"));

        QTRY_VERIFY_WITH_TIMEOUT(FormOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(TaskField()->hasActiveFocus(), TIMEOUT_MS);
        // The prompt is gone with what was typed into it.
        QVERIFY(PanelOf(LIST)->property("promptKind").toString().isEmpty());
        QVERIFY(!Part("sessionsPrompt")->isVisible());
        Type("abc");
        // The letters are the task's: no key of the list took them (a would
        // switch the tab, c would open the prompt).
        QCOMPARE(TextOf("sessionsNewTask"), QString("abc"));
        QCOMPARE(List()->property("tab").toString(), QString("all"));
        QVERIFY(PanelOf(LIST)->property("promptKind").toString().isEmpty());
        QVERIFY(TaskField()->hasActiveFocus());

        Press(Qt::Key_Escape);
        VerifyListShown();
        QVERIFY(!Part("sessionsPrompt")->isVisible());
        QVERIFY(BgRan().isEmpty());
    }

    // The answer of the plugin list comes after the key: the form opened in
    // between is not covered by the dialog, and the keys go into its task.
    void AQuestionDoesNotOpenOverTheForm() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        // The question is asked while the form is open, as a key pressed
        // before it would be answered after it.
        QVERIFY(QMetaObject::invokeMethod(PanelOf(LIST), "openNewForm"));
        QVERIFY(FormOpen());
        QVERIFY(QMetaObject::invokeMethod(PanelOf(LIST), "askRespawnAll"));
        WAIT_FOR_EFFECTS();

        QVERIFY(!QuestionOpen());
        QVERIFY(FormOpen());
        QVERIFY(TaskField()->hasActiveFocus());
        Type("abc");
        QCOMPARE(TextOf("sessionsNewTask"), QString("abc"));
    }

    void NewWhileAQuestionWaitsDropsItAndTypesIntoTheTask() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        for (int step = 0; step < 8 && Cursor() < 0; ++step) {
            Press(Qt::Key_Down);
        }
        QVERIFY(Cursor() >= 0);
        PressListCommand(Qt::Key_D);
        QTRY_VERIFY_WITH_TIMEOUT(QuestionOpen(), TIMEOUT_MS);

        // The dialog is modal: a click does not reach the `+` button, and the
        // command `sessions.newSession` opens the form as the button does.
        QVERIFY(QMetaObject::invokeMethod(PanelOf(LIST), "openNewForm"));

        QTRY_VERIFY_WITH_TIMEOUT(FormOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(TaskField()->hasActiveFocus(), TIMEOUT_MS);
        // The question is not kept for the list that is hidden: a key in the
        // task would otherwise be the answer to it.
        QTRY_VERIFY_WITH_TIMEOUT(!QuestionOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(TaskField()->hasActiveFocus(), TIMEOUT_MS);
        Type("yes abc");
        QCOMPARE(TextOf("sessionsNewTask"), QString("yes abc"));
        QCOMPARE(List()->property("tab").toString(), QString("all"));
        QVERIFY(!QuestionOpen());

        Press(Qt::Key_Escape);
        VerifyListShown();
        QVERIFY(!QuestionOpen());
        QCOMPARE(Ids(), ORDER);
    }

    void AStartThatCannotBeAskedForKeepsTheUnavailableAgentsInView() {
        FailOnWarnings();
        Start({}, true, 0, BROKEN_CLAUDE);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(!UnavailableNow().isEmpty(), TIMEOUT_MS);

        OPEN_FORM();

        // The form is in place of the list; the reason that no agent lists
        // is not hidden by it, and the form ends above it.
        auto* unavailable = Part("sessionsUnavailable");
        QVERIFY(unavailable->isVisible());
        QVERIFY(unavailable->property("text").toString().contains(
            "claude is broken"));
        QVERIFY(Form()->y() + Form()->height() <= unavailable->y());
        QVERIFY(Form()->isVisible());
        Snap("1-unavailable");
    }

    void TheCategoryBoxShowsTheCategoryThatCreateApplies() {
        FailOnWarnings();
        Start(QJsonObject{{"categories", QJsonObject{{KeyOf(BETA), "Ops"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        // The cursor starts on the header "Ops": the form takes its category.
        QCOMPARE(List()->property("cursorCategory").toString(), QString("Ops"));
        OPEN_FORM();
        QCOMPARE(CategoryBox()->property("currentText").toString(),
                 QString("Ops"));
        Type("Ship it");

        // The only session of "Ops" leaves with the next list of the agent.
        QVERIFY(ListWithout({BETA}));
        QTRY_VERIFY_WITH_TIMEOUT(!Ids().contains(BETA), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            !List()->property("knownCategories").toStringList().contains("Ops"),
            TIMEOUT_MS);

        // The box still says what Create applies.
        QCOMPARE(CategoryBox()->property("currentText").toString(),
                 QString("Ops"));
        Click(CreateButton());

        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().value(1),
                                  QString("[--bg][--][Ship it]"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(StoredDocument()
                                      .value("categories")
                                      .toObject()
                                      .value(KeyOf(STARTED)),
                                  QJsonValue("Ops"), TIMEOUT_MS);
    }

    void ALowPanelScrollsTheFormToTheControlThatHasTheKeyboard() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Window()->setHeight(300);
        QTRY_VERIFY_WITH_TIMEOUT(PanelOf(LIST)->height() <= 300, TIMEOUT_MS);

        VerifyTabShowsEveryControl();
        if (QTest::currentTestFailed()) {
            return;
        }
        // The case means something only if the form does not fit: it was
        // scrolled to reach Create, and the hint is below the scrolled part.
        QQuickItem* scroll = Part("sessionsNewScroll");
        QVERIFY(scroll != nullptr);
        QVERIFY(scroll->property("contentHeight").toReal() > scroll->height());
        QVERIFY(scroll->property("contentY").toReal() > 0);
        QVERIFY(Part("sessionsNewHint")->isVisible());
        QVERIFY(scroll->y() + scroll->height() <= Part("sessionsNewHint")->y());
    }

    void TheFormGrowsWithALargeInterfaceFont() {
        FailOnWarnings();
        ScaleAppFont(2.5);
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();

        // The controls are not lower than their text, and not lower than the
        // style says.
        for (QQuickItem* field : {TaskField(), NameField()}) {
            QVERIFY(field->height() >= 38);
            QVERIFY(field->height() >=
                    field->property("contentHeight").toReal() +
                        field->property("topPadding").toReal() +
                        field->property("bottomPadding").toReal());
        }
        QVERIFY(CategoryBox()->height() > 38);
        QVERIFY(CreateButton()->height() > 34);
        QVERIFY(CreateButton()->height() >=
                CreateButton()->property("implicitContentHeight").toReal() +
                    CreateButton()->property("topPadding").toReal() +
                    CreateButton()->property("bottomPadding").toReal());
        Snap("1-large-font");

        VerifyTabShowsEveryControl();
    }

    void ANewCategoryIsChosenInTheListAndTheKeyboardMovesToItsField() {
        FailOnWarnings();
        Start(QJsonObject{{"categories", QJsonObject{{KeyOf(BETA), "Ops"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToCategory();
        // Arrows on the closed box walk the entries and keep the keyboard.
        Press(Qt::Key_Down);
        Press(Qt::Key_Down);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryName()->isVisible(), TIMEOUT_MS);
        QVERIFY(CategoryBox()->hasActiveFocus());
        QVERIFY(!CreateButton()->property("enabled").toBool());
        // Back to a known category: no field, Create is usable again.
        Press(Qt::Key_Up);
        QTRY_VERIFY_WITH_TIMEOUT(!CategoryName()->isVisible(), TIMEOUT_MS);
        QVERIFY(CategoryBox()->hasActiveFocus());
        QCOMPARE(CategoryBox()->property("currentText").toString(),
                 QString("Ops"));
        QVERIFY(CreateButton()->property("enabled").toBool());

        // Chosen in the list that the box opens, with Enter on the entry.
        PickCategoryWithKeys(CategoryBox()->property("count").toInt() - 1);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryName()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(CategoryName()->isVisible());
    }

    void AClickOnTheNewCategoryEntryMovesTheKeyboardToItsField() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        TO_NAME();
        ToCategory();

        Click(CategoryBox());
        QTRY_VERIFY_WITH_TIMEOUT(CategoryPopup()->property("visible").toBool(),
                                 TIMEOUT_MS);
        const int last = CategoryBox()->property("count").toInt() - 1;
        QQuickItem* entry = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (entry =
                 [&] {
                     QQuickItem* content = qvariant_cast<QQuickItem*>(
                         CategoryPopup()->property("contentItem"));
                     QQuickItem* item = nullptr;
                     QMetaObject::invokeMethod(content, "itemAtIndex",
                                               Q_RETURN_ARG(QQuickItem*, item),
                                               Q_ARG(int, last));
                     return item;
                 }()) != nullptr,
            TIMEOUT_MS);
        Click(entry);

        QTRY_VERIFY_WITH_TIMEOUT(CategoryName()->hasActiveFocus(), TIMEOUT_MS);
    }

    void NoAgentThatCanStartKeepsTheDraft() {
        FailOnWarnings();
        WithoutCommands_ = {"claude.newSession"};
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        FillTheDraft();
        VerifyFailureKeepsTheDraft("No agent can start a session");
        QCOMPARE(Runs(), 0);
    }

    void ARefusedStartKeepsTheDraft() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.exit", "1"));
        QVERIFY(Put("bg.stderr", "claude is broken\n"));
        FillTheDraft();
        VerifyFailureKeepsTheDraft("claude is broken");
        QVERIFY(Problem().startsWith("Not started: "));
        QCOMPARE(Runs(), 1);

        // The same draft starts once the cause is gone.
        QVERIFY(QFile::remove(BinPath("bg.exit")));
        ArmStart();
        Click(CreateButton());
        VerifyListShown();
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        QCOMPARE(Runs(), 2);
    }

    void AStartThatTimesOutKeepsTheDraft() {
        FailOnWarnings();
        // The adapter's own limit of a start: the window has none.
        AdapterArgs_ = {"--new-session-timeout-ms", "300"};
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.hold", ""));
        FillTheDraft();
        VerifyFailureKeepsTheDraft("did not finish in 300 ms");
    }

    void AnAnswerWithoutAnIdKeepsTheDraft() {
        FailOnWarnings();
        AnswerWithoutSessionId_ = true;
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        FillTheDraft();
        VerifyFailureKeepsTheDraft("answered without a session id");
        QCOMPARE(Runs(), 1);
    }

    void ABackendThatExitsDuringTheStartKeepsTheDraft() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.crash", ""));
        FillTheDraft();
        VerifyFailureKeepsTheDraft("the backend of claude");
        // The window and roostd are alive, and roostd answers.
        QVERIFY(Window()->isVisible());
        QCOMPARE(Daemon_->state(), QProcess::Running);
        WAIT_FOR_EFFECTS();
        QVERIFY(FormOpen());
    }

    void CreateWaitsForTheAnswerAndASecondStartIsRefused() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        QVERIFY(Put("bg.hold", ""));
        FillTheDraft();

        Click(CreateButton());

        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
        // The start is under way: the form is open, Create is off and says so.
        QVERIFY(FormOpen());
        QTRY_VERIFY_WITH_TIMEOUT(!CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);
        QCOMPARE(TextOf("sessionsNewCreate"), QString("Starting…"));
        QVERIFY(Problem().isEmpty());
        // Another click and Enter start nothing.
        Click(CreateButton());
        Press(Qt::Key_Return);
        QVERIFY(FormOpen());

        Release();
        VerifyListShown();
        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        // Barrier: two more polls of the agents, one of which began after the
        // second click and the Enter; a start they had made would have run.
        const int polls = Polls();
        QTRY_VERIFY_WITH_TIMEOUT(Polls() >= polls + 2, TIMEOUT_MS);
        QCOMPARE(Runs(), 1);
    }

    void CancelWhileStartingClosesTheFormAndAFailureComesToTheFooter() {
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
        FillTheDraft();
        // Create with the keyboard: the button that has it goes off, and Esc
        // must still reach the form.
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);

        Press(Qt::Key_Escape);
        VerifyListShown();
        Release();

        QTRY_VERIFY_WITH_TIMEOUT(Failure().startsWith("Not started: "),
                                 TIMEOUT_MS);
        QVERIFY(Failure().contains("claude is broken"));
        // The form did not come back for it.
        QVERIFY(!FormOpen());
    }

    void CancelWhileStartingStillListsASessionThatStarts() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        QVERIFY(Put("bg.hold", ""));
        FillTheDraft();
        Click(CreateButton());
        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);

        Click(BackLink());
        VerifyListShown();
        Release();

        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Notice().contains("Agent's own name"),
                                 TIMEOUT_MS);
        QVERIFY(!FormOpen());
    }

    void ALateSuccessDoesNotTakeTheKeyboardFromAnotherPanel() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        QVERIFY(Put("bg.hold", ""));
        FillTheDraft();
        Click(CreateButton());
        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);

        // The user goes to the terminal while the agent starts.
        Terminal()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(FormOpen());
        Release();

        QTRY_VERIFY_WITH_TIMEOUT(Ids().contains(STARTED), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!FormOpen(), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        // The keys the user types now go to the terminal, not to the list.
        QVERIFY(Terminal()->hasActiveFocus());
        QVERIFY(!ListView()->hasActiveFocus());
        // The list is what the panel gives the keyboard to when it gets it.
        QVERIFY(ListView()->property("focus").toBool());
        QVERIFY(ListView()->isVisible());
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
        FillTheDraft();
        // The panel at its minimum width.
        QVERIFY(PanelOf(LIST)->property("minimumWidth").toInt() >= 200);
        Window()->resize(Window()->width() / 6, Window()->height());
        QTRY_COMPARE_WITH_TIMEOUT(Slot(LIST)->width(),
                                  Slot(LIST)->property("minimumWidth").toReal(),
                                  TIMEOUT_MS);

        VerifyFailureKeepsTheDraft("LASTWORD");

        const QQuickItem* const problem = Part("sessionsNewProblem");
        QVERIFY(problem->property("lineCount").toInt() > 1);
        QVERIFY(problem->property("contentWidth").toReal() <=
                problem->width() + 1);
    }

    // Each field of the form is named for assistive technology by the label
    // above it.
    void TheFieldsOfTheFormAreNamedByTheirLabels() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();

        const QList<std::pair<const char*, QString>> names = {
            {"sessionsNewTask", "Task"},
            {"sessionsNewName", "Name"},
            {"sessionsNewAgent", "Agent"},
            {"sessionsNewDirectory", "Directory"},
            {"sessionsNewCategory", "Category"},
            {"sessionsNewCategoryName", "Name of the category"}};
        for (const auto& [objectName, name] : names) {
            QQuickItem* const field = Part(objectName);
            QVERIFY2(field != nullptr, objectName);
            QAccessibleInterface* accessible =
                QAccessible::queryAccessibleInterface(field);
            QVERIFY2(accessible != nullptr, objectName);
            QCOMPARE(accessible->text(QAccessible::Name), name);
        }
    }

    // The reason is under Create, where the keyboard is not: it is announced
    // assertively when the start fails.
    void TheReasonOfAFailedStartIsAnnounced() {
        FailOnWarnings();
        const roost::testing::Announcements announced;
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.exit", "1"));
        QVERIFY(Put("bg.stderr", "claude is broken: LASTWORD\n"));
        FillTheDraft();

        Click(CreateButton());

        QTRY_VERIFY_WITH_TIMEOUT(Problem().contains("LASTWORD"), TIMEOUT_MS);
        const QString reason = Problem();
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(reason),
                                 TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(reason),
                 QAccessible::AnnouncementPoliteness::Assertive);
        QCOMPARE(announced.CountOf(reason), 1);
    }

    // In a low panel the form scrolls; Create from the keyboard moves the
    // keyboard (and the view) to the task at the top, and the reason under
    // Create is still brought into view.
    void TheReasonIsScrolledIntoViewInALowPanel() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.exit", "1"));
        QVERIFY(Put("bg.stderr", "claude is broken: LASTWORD\n"));
        FillTheDraft();
        Window()->resize(Window()->width(), 260);
        QQuickItem* const scroll = Part("sessionsNewScroll");
        QTRY_VERIFY_WITH_TIMEOUT(
            scroll->property("contentHeight").toReal() > scroll->height() + 40,
            TIMEOUT_MS);
        CreateButton()->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(Problem().contains("LASTWORD"), TIMEOUT_MS);
        const QQuickItem* const problem = Part("sessionsNewProblem");
        QTRY_VERIFY_WITH_TIMEOUT(
            problem->mapToItem(scroll, QPointF(0, 0)).y() >= 0 &&
                problem->mapToItem(scroll, QPointF(0, problem->height())).y() <=
                    scroll->height(),
            TIMEOUT_MS);
    }

    void ALostConnectionToRoostdSaysTheSessionMayHaveStarted() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Put("bg.hold", ""));
        FillTheDraft();
        Click(CreateButton());
        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);

        StopDaemon();
        // The held start is not the fake's to finish any more.
        Release();

        QTRY_VERIFY_WITH_TIMEOUT(Problem().startsWith("May have started: "),
                                 TIMEOUT_MS);
        QVERIFY(FormOpen());
        QCOMPARE(TextOf("sessionsNewTask"), QString("Ship it"));
        QCOMPARE(TextOf("sessionsNewName"), QString("Shipped"));
        QCOMPARE(TextOf("sessionsNewCategoryName"), QString("Brand new"));
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(Notice().isEmpty());
    }

    void ALateAnswerOfACancelledStartDoesNotTouchTheFormOpenedAgain() {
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
        FillTheDraft();
        Click(CreateButton());
        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);
        Click(BackLink());
        VerifyListShown();
        OPEN_FORM();
        Type("Second");

        Release();

        // The old start failed: its reason is for the footer, not the form.
        QTRY_VERIFY_WITH_TIMEOUT(Failure().startsWith("Not started: "),
                                 TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QVERIFY(FormOpen());
        QCOMPARE(TextOf("sessionsNewTask"), QString("Second"));
        QVERIFY(Problem().isEmpty());
        QVERIFY(CreateButton()->property("enabled").toBool());
        QCOMPARE(TextOf("sessionsNewCreate"), QString("Create session"));
        QCOMPARE(Runs(), 1);
    }

    // Retypes the directory field: emptied by Backspace, then `text`; the
    // keyboard is on the field.
    void RetypeDirectory(const QString& text) {
        const int limit =
            static_cast<int>(TextOf("sessionsNewDirectory").size()) + 8;
        for (int i = 0; i < limit && !TextOf("sessionsNewDirectory").isEmpty();
             ++i) {
            Press(Qt::Key_Backspace);
        }
        QVERIFY2(TextOf("sessionsNewDirectory").isEmpty(),
                 "the directory field did not empty by Backspace");
        Type(text);
    }

    // The directory field is prefilled with the default of `n` (the directory
    // of the session under the cursor), and Create keeps it.
    void TheDirectoryFieldHoldsTheDefaultAndCreateKeepsIt() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        for (int step = 0; step < 8 && CursorId() != ALPHA; ++step) {
            Press(Qt::Key_Down);
        }
        QCOMPARE(CursorId(), ALPHA);

        OPEN_FORM();
        QCOMPARE(Canonical(TextOf("sessionsNewDirectory")),
                 Canonical(BinPath("work/alpha")));
        Type("Ship it");
        Click(CreateButton());

        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)), Canonical(BinPath("work/alpha")));
    }

    // The directory of the form is the cwd of the session; `~` is the home
    // directory.
    void TheDirectoryTypedInTheFormIsTheCwdOfTheSession() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        const QString project = Dir_->filePath("projects/app");
        QVERIFY(QDir().mkpath(project));
        QVERIFY(QDir().mkpath(Dir_->filePath("home/notes")));

        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToDirectory();
        RetypeDirectory(project);
        Press(Qt::Key_Return);

        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)), Canonical(project));

        QVERIFY(QFile::remove(BinPath("bg.ran")));
        OPEN_FORM();
        Type("Again");
        TO_NAME();
        ToDirectory();
        RetypeDirectory("~/notes");
        Press(Qt::Key_Return);

        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)),
                 Canonical(Dir_->filePath("home/notes")));
        QCOMPARE(BgRan().value(1), QString("[--bg][--][Again]"));
    }

    // What cannot be the directory of a session leaves the form open with the
    // draft and the reason under Create, and the panel sends no start
    // (`newStart` stays), until a good directory does: the fake claude has seen
    // the one run at the end. The claude adapter refuses such a directory
    // itself, so a start that leaked would not show in the runs of the fake.
    void ADirectoryThatCannotBeEnteredKeepsTheFormAndStartsNothing() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        const QString project = Dir_->filePath("projects/app");
        QVERIFY(QDir().mkpath(project));
        const QString file = Dir_->filePath("projects/plain.txt");
        QSaveFile plain(file);
        QVERIFY(plain.open(QIODevice::WriteOnly) && plain.commit());
        const QString locked = Dir_->filePath("projects/locked");
        QVERIFY(QDir().mkpath(locked));
        const QFile::Permissions open = QFile::permissions(locked);

        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToDirectory();
        const auto starts = [&] {
            return PanelOf(LIST)->property("newStart").toInt();
        };
        const int before = starts();
        const auto refuse = [&](const QString& typed, const QString& reason) {
            RetypeDirectory(typed);
            Press(Qt::Key_Return);
            QTRY_VERIFY_WITH_TIMEOUT(Problem().contains(reason), TIMEOUT_MS);
            QCOMPARE(starts(), before);
            QVERIFY(!PanelOf(LIST)->property("newStarting").toBool());
            QVERIFY(FormOpen());
            QCOMPARE(TextOf("sessionsNewDirectory"), typed);
            QCOMPARE(TextOf("sessionsNewTask"), QString("Ship it"));
            QVERIFY(CreateButton()->property("enabled").toBool());
            QCOMPARE(TextOf("sessionsNewCreate"), QString("Create session"));
            QVERIFY(Notice().isEmpty());
        };
        const QString missing = Dir_->filePath("projects/missing");
        refuse(missing, missing + " does not exist");
        if (QTest::currentTestFailed()) {
            return;
        }
        refuse(file, file + " is not a directory");
        refuse("projects/app", "is not an absolute path");
        refuse("~nobody/app", "is not an absolute path");
        refuse("~/missing", Dir_->filePath("home/missing") + " does not exist");
        refuse("   ", "No directory");
        // root enters any directory.
        if (geteuid() != 0) {
            QVERIFY(QFile::setPermissions(
                locked, QFile::ReadOwner | QFile::WriteOwner));
            refuse(locked, locked + " cannot be entered");
            // Enterable but not readable: the claude adapter refuses it too.
            QVERIFY(QFile::setPermissions(locked,
                                          QFile::WriteOwner | QFile::ExeOwner));
            refuse(locked, locked + " cannot be read");
            QVERIFY(QFile::setPermissions(locked, open));
        }
        if (QTest::currentTestFailed()) {
            return;
        }

        // Editing the field takes the reason away, and Create starts.
        RetypeDirectory(project);
        QTRY_VERIFY_WITH_TIMEOUT(Problem().isEmpty(), TIMEOUT_MS);
        Click(CreateButton());
        VerifyListShown();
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
        ArmStart();
        const QString blank = Dir_->filePath("projects/dir ");
        QVERIFY(QDir().mkpath(blank));

        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToDirectory();
        RetypeDirectory(blank);
        Press(Qt::Key_Return);
        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(BgRan().value(0), Canonical(blank));
        QVERIFY(BgRan().value(0).endsWith(u' '));
        QCOMPARE(Runs(), 1);
    }

    // The directories of a tree under HOME for the cases of Tab: alpha, alps
    // and beta, a hidden one and a file.
    void MakeTree() {
        const QString proj = Dir_->filePath("home/proj");
        for (const char* name : {"alpha", "alps", "beta", ".hidden"}) {
            QVERIFY(QDir().mkpath(proj + "/" + name));
        }
        QSaveFile plain(proj + "/afile");
        QVERIFY(plain.open(QIODevice::WriteOnly) && plain.commit());
    }

    QStringList Candidates() {
        return PanelOf(LIST)->property("dirCandidates").toStringList();
    }

    // Retypes the field, presses Tab and waits for the text the completion
    // gives.
    void TabGives(const QString& typed, const QString& expected) {
        RetypeDirectory(typed);
        Tab();
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("sessionsNewDirectory"), expected,
                                  TIMEOUT_MS);
        QVERIFY(DirectoryField()->hasActiveFocus());
    }

    // Retypes the field, presses Tab and waits for the keyboard to move on to
    // Category: nothing was to complete. Then back to the field.
    void TabLeaves(const QString& typed) {
        RetypeDirectory(typed);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(CategoryBox()->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(TextOf("sessionsNewDirectory"), typed);
        BackTab();
        QTRY_VERIFY_WITH_TIMEOUT(DirectoryField()->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    // Tab completes the last component as bash does.
    void TabCompletesTheDirectoryAsBashDoes() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToDirectory();
        const auto barrier = [&](const QString& text) {
            QTRY_COMPARE_WITH_TIMEOUT(
                PanelOf(LIST)->property("dirAmbiguous").toString(), text,
                TIMEOUT_MS);
        };

        // One match: the whole name and a slash.
        TabGives("~/proj/be", "~/proj/beta/");
        // Several: their common prefix, then the list on the second Tab.
        TabGives("~/proj/a", "~/proj/alp");
        QVERIFY(Candidates().isEmpty());
        Tab();
        QTRY_COMPARE_WITH_TIMEOUT(Candidates(), (QStringList{"alpha", "alps"}),
                                  TIMEOUT_MS);
        QVERIFY(Part("sessionsNewCandidates")->isVisible());
        QCOMPARE(TextOf("sessionsNewDirectory"), QString("~/proj/alp"));
        QVERIFY(DirectoryField()->hasActiveFocus());
        // Typing takes the list away.
        Type("h");
        QTRY_VERIFY_WITH_TIMEOUT(Candidates().isEmpty(), TIMEOUT_MS);
        // Nothing to add: the first Tab only remembers, the second lists. No
        // hidden directory is offered, and no file.
        RetypeDirectory("~/proj/");
        Tab();
        barrier("~/proj/");
        QVERIFY(Candidates().isEmpty());
        Tab();
        QTRY_COMPARE_WITH_TIMEOUT(
            Candidates(), (QStringList{"alpha", "alps", "beta"}), TIMEOUT_MS);
        // A dot asks for the hidden ones.
        TabGives("~/proj/.", "~/proj/.hidden/");
        // Case-sensitive, and a file is no match: nothing to complete, so Tab
        // leaves the field.
        TabLeaves("~/proj/Be");
        TabLeaves("~/proj/af");
        // A text that names the only match is complete: Tab leaves too.
        TabLeaves("~/proj/beta");
        // An absolute path completes as well.
        TabGives(Dir_->filePath("home/proj/be"),
                 Dir_->filePath("home/proj/beta/"));
    }

    // The walk of the form: with several matches and nothing to add, the first
    // Tab does nothing, the second lists them and the third goes to Category;
    // a bare `~` completes to `~/`; a link to a directory and a name with a
    // blank are offered; Tab with Ctrl is not ours.
    void TabWalksOnAfterTheListWasShown() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        const QString home = Dir_->filePath("home");
        QVERIFY(QDir().mkpath(home + "/proj-old"));
        QVERIFY(QDir().mkpath(home + "/proj/my dir"));
        QVERIFY(QDir().mkpath(Dir_->filePath("elsewhere")));
        QVERIFY(QFile::link(Dir_->filePath("elsewhere"), home + "/proj/linkd"));
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToDirectory();
        const auto walk = [&](const QString& typed, const QStringList& names) {
            RetypeDirectory(typed);
            Tab();
            QTRY_COMPARE_WITH_TIMEOUT(
                PanelOf(LIST)->property("dirAmbiguous").toString(), typed,
                TIMEOUT_MS);
            QVERIFY(Candidates().isEmpty());
            Tab();
            QTRY_COMPARE_WITH_TIMEOUT(Candidates(), names, TIMEOUT_MS);
            QVERIFY(DirectoryField()->hasActiveFocus());
            QCOMPARE(TextOf("sessionsNewDirectory"), typed);
            // The list is shown and the text is the same: on to Category.
            Tab();
            QTRY_VERIFY_WITH_TIMEOUT(CategoryBox()->hasActiveFocus(),
                                     TIMEOUT_MS);
            BackTab();
            QTRY_VERIFY_WITH_TIMEOUT(DirectoryField()->hasActiveFocus(),
                                     TIMEOUT_MS);
        };
        walk("~/proj", (QStringList{"proj", "proj-old"}));
        walk("~/proj/",
             (QStringList{"alpha", "alps", "beta", "linkd", "my dir"}));
        TabGives("~", "~/");
        TabGives("~/proj/li", "~/proj/linkd/");
        TabGives("~/proj/my", "~/proj/my dir/");
        // Ctrl+Tab and Alt+Tab ask for nothing: no answer for their text is
        // ever emitted. The barrier is a plain Tab on another text, queued
        // after them; its answer is waited for, and the field must never have
        // held the completion of the first text.
        QObject* const model =
            PanelOf(LIST)->findChild<QObject*>("sessionsModel");
        QVERIFY(model != nullptr);
        QSignalSpy answers(model,
                           SIGNAL(directoryCompleted(QString, QVariantMap)));
        RetypeDirectory("~/proj/be");
        Press(Qt::Key_Tab, Qt::ControlModifier);
        Press(Qt::Key_Tab, Qt::AltModifier);
        QCOMPARE(TextOf("sessionsNewDirectory"), QString("~/proj/be"));
        TabGives("~/proj/li", "~/proj/linkd/");
        QVERIFY(!answers.isEmpty());
        for (const QList<QVariant>& answer : answers) {
            QVERIFY2(answer.at(0).toString() != "~/proj/be",
                     "Ctrl+Tab or Alt+Tab asked for a completion");
        }
        QVERIFY(PanelOf(LIST)->property("dirAmbiguous").toString().isEmpty());
    }

    // A directory too big to be read whole completes nothing and moves
    // nothing: the names found and "and more", then Tab goes on.
    void ATruncatedAnswerCompletesNothing() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString big = Dir_->filePath("home/big");
        QVERIFY(QDir().mkpath(big + "/only"));
        for (int i = 0; i < 5100; ++i) {
            QSaveFile file(big + "/f" + QString::number(i));
            QVERIFY(file.open(QIODevice::WriteOnly) && file.commit());
        }
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToDirectory();
        RetypeDirectory("~/big/on");
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(
            PanelOf(LIST)->property("dirCandidatesTruncated").toBool(),
            TIMEOUT_MS);
        QCOMPARE(TextOf("sessionsNewDirectory"), QString("~/big/on"));
        QVERIFY(DirectoryField()->hasActiveFocus());
        QVERIFY(Part("sessionsNewCandidates")->isVisible());
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(CategoryBox()->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(TextOf("sessionsNewDirectory"), QString("~/big/on"));
    }

    QObject* Suggestions() {
        return PanelOf(LIST)->findChild<QObject*>("sessionsNewSuggestions");
    }

    bool SuggestionsOpen() {
        const QObject* const popup = Suggestions();
        return popup != nullptr && popup->property("visible").toBool();
    }

    // Opens the form, goes to the directory field and types `text` there: the
    // popup of suggestions is up for it.
    void TypeTheDirectoryAndWaitForTheSuggestions(const QString& text) {
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToDirectory();
        RetypeDirectory(text);
        QTRY_VERIFY_WITH_TIMEOUT(SuggestionsOpen(), TIMEOUT_MS);
    }

    // The directories that match the typed component are suggested under the
    // field, without a Tab; files and hidden names are not.
    void TypingShowsTheMatchingDirectoriesInThePopup() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        TypeTheDirectoryAndWaitForTheSuggestions("~/proj/al");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("model").toStringList(),
            (QStringList{"~/proj/alpha/", "~/proj/alps/"}), TIMEOUT_MS);
        QVERIFY(DirectoryField()->hasActiveFocus());
        // A text that matches nothing takes the popup down.
        Type("z");
        QTRY_VERIFY_WITH_TIMEOUT(!SuggestionsOpen(), TIMEOUT_MS);
    }

    // Down and Enter put the row into the field with a slash; the field keeps
    // the keyboard and the form stays open.
    void DownAndEnterPutTheSuggestedDirectoryIntoTheField() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        TypeTheDirectoryAndWaitForTheSuggestions("~/proj/al");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("model").toStringList().size(), 2,
            TIMEOUT_MS);
        Press(Qt::Key_Down);
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("currentIndex").toInt(), 1, TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("sessionsNewDirectory"),
                                  QString("~/proj/alps/"), TIMEOUT_MS);
        QVERIFY(FormOpen());
        QVERIFY(DirectoryField()->hasActiveFocus());
        // Tab takes the chosen row the same way.
        RetypeDirectory("~/proj/b");
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("model").toStringList(),
            QStringList{"~/proj/beta/"}, TIMEOUT_MS);
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("currentIndex").toInt(), 0, TIMEOUT_MS);
        Tab();
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("sessionsNewDirectory"),
                                  QString("~/proj/beta/"), TIMEOUT_MS);
        QVERIFY(DirectoryField()->hasActiveFocus());
    }

    // Tab that completes the text drops the rows of the old text: the popup
    // shows the subdirectories of the completed path.
    void TabCompletionRefreshesTheSuggestions() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        for (const char* name : {"one", "two"}) {
            QVERIFY(QDir().mkpath(Dir_->filePath("home/proj/beta/") + name));
        }
        TypeTheDirectoryAndWaitForTheSuggestions("~/proj/be");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("model").toStringList(),
            (QStringList{"~/proj/beta/"}), TIMEOUT_MS);
        Tab();
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("sessionsNewDirectory"),
                                  QString("~/proj/beta/"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("model").toStringList(),
            (QStringList{"~/proj/beta/one/", "~/proj/beta/two/"}), TIMEOUT_MS);
    }

    // The list of the popup lies inside the window, is more than a sliver and
    // does not cover the Directory field.
    bool PopupIsInsideAndClearOfTheField() {
        const QQuickItem* const list = ItemsNamed("suggestionList").value(0);
        const QQuickItem* const field = DirectoryField();
        if (list == nullptr || field == nullptr) {
            return false;
        }
        const qreal top = list->mapToScene(QPointF(0, 0)).y();
        const qreal bottom = list->mapToScene(QPointF(0, list->height())).y();
        const qreal fieldTop = field->mapToScene(QPointF(0, 0)).y();
        const qreal fieldBottom =
            field->mapToScene(QPointF(0, field->height())).y();
        return list->height() > 60 && top >= 0 &&
               bottom <= Window()->height() &&
               (bottom <= fieldTop || top >= fieldBottom);
    }

    // In a short window the popup stays inside it and does not cover the
    // field: it opens above the field or is cut to the room under it.
    void ThePopupStaysInsideAShortWindow() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToDirectory();
        Window()->resize(Window()->width(), 560);
        RetypeDirectory("~/proj/al");
        QTRY_VERIFY_WITH_TIMEOUT(SuggestionsOpen(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("model").toStringList().size(), 2,
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PopupIsInsideAndClearOfTheField(), TIMEOUT_MS);
    }

    // Esc closes the popup and only it; the next Esc closes the form.
    void EscClosesOnlyThePopup() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        TypeTheDirectoryAndWaitForTheSuggestions("~/proj/al");
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!SuggestionsOpen(), TIMEOUT_MS);
        QVERIFY(FormOpen());
        QCOMPARE(TextOf("sessionsNewDirectory"), QString("~/proj/al"));
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!FormOpen(), TIMEOUT_MS);
    }

    // The window shrinks while the popup is open: it is placed again.
    void ThePopupIsPlacedAgainWhenTheWindowShrinks() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        // Room under the field: the popup opens there.
        Window()->resize(Window()->width(), 1000);
        QTRY_VERIFY_WITH_TIMEOUT(Window()->height() == 1000, TIMEOUT_MS);
        TypeTheDirectoryAndWaitForTheSuggestions("~/proj/al");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("model").toStringList().size(), 2,
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PopupIsInsideAndClearOfTheField(), TIMEOUT_MS);
        Window()->resize(Window()->width(), 560);
        QTRY_VERIFY_WITH_TIMEOUT(PopupIsInsideAndClearOfTheField(), TIMEOUT_MS);
    }

    // Two Tabs with nothing between them list the candidates, as two slow
    // ones do, and the popup gives way to the list.
    void TwoQuickTabsListTheCandidates() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        TypeTheDirectoryAndWaitForTheSuggestions("~/proj/");
        if (QTest::currentTestFailed()) {
            return;
        }
        Tab();
        Tab();
        QTRY_COMPARE_WITH_TIMEOUT(
            Candidates(), (QStringList{"alpha", "alps", "beta"}), TIMEOUT_MS);
        QVERIFY(DirectoryField()->hasActiveFocus());
        QTRY_VERIFY_WITH_TIMEOUT(!SuggestionsOpen(), TIMEOUT_MS);
    }

    // The candidates under the field and the popup are not shown together.
    void TheCandidatesListTakesThePopupDown() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        TypeTheDirectoryAndWaitForTheSuggestions("~/proj/");
        if (QTest::currentTestFailed()) {
            return;
        }
        Tab();
        QTRY_COMPARE_WITH_TIMEOUT(
            PanelOf(LIST)->property("dirAmbiguous").toString(),
            QString("~/proj/"), TIMEOUT_MS);
        QVERIFY(SuggestionsOpen());
        Tab();
        QTRY_COMPARE_WITH_TIMEOUT(
            Candidates(), (QStringList{"alpha", "alps", "beta"}), TIMEOUT_MS);
        QVERIFY(!SuggestionsOpen());
    }

    // A pick ends the pending Tab state: an answer for the old text is
    // dropped and leaves nothing behind.
    void APickDropsAPendingTabAnswer() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        TypeTheDirectoryAndWaitForTheSuggestions("~/proj/al");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("model").toStringList().size(), 2,
            TIMEOUT_MS);
        // A Tab whose answer is for the text before the pick.
        QVERIFY(PanelOf(LIST)->setProperty("tabPending", 1));
        Press(Qt::Key_Down);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("sessionsNewDirectory"),
                                  QString("~/proj/alpha/"), TIMEOUT_MS);
        QCOMPARE(PanelOf(LIST)->property("tabPending").toInt(), 0);
    }

    // Enter right after a pick has no row to pick again: it creates.
    void EnterRightAfterAPickCreatesTheSession() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        ArmStart();
        TypeTheDirectoryAndWaitForTheSuggestions("~/proj/al");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("model").toStringList().size(), 2,
            TIMEOUT_MS);
        Press(Qt::Key_Down);
        Press(Qt::Key_Return);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
        QCOMPARE(TextOf("sessionsNewDirectory"), QString("~/proj/alpha/"));
    }

    // Up on the first row goes back to no row, and Enter then creates even
    // with the popup open.
    void UpFromTheFirstRowLeavesNoRowAndEnterCreates() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        ArmStart();
        TypeTheDirectoryAndWaitForTheSuggestions("~/proj/alpha");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("model").toStringList().size(), 1,
            TIMEOUT_MS);
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("currentIndex").toInt(), 0, TIMEOUT_MS);
        Press(Qt::Key_Up);
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("currentIndex").toInt(), -1, TIMEOUT_MS);
        QVERIFY(SuggestionsOpen());
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
        QCOMPARE(TextOf("sessionsNewDirectory"), QString("~/proj/alpha"));
    }

    // An answer that comes after Esc does not bring the popup back; the next
    // keystroke does.
    void ALateAnswerAfterEscDoesNotReopenThePopup() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        TypeTheDirectoryAndWaitForTheSuggestions("~/proj/al");
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!SuggestionsOpen(), TIMEOUT_MS);
        QVERIFY(PanelOf(LIST)->property("suggestions").toList().isEmpty());
        // The debounce asks again; its answer is the barrier.
        QObject* const timer =
            PanelOf(LIST)->findChild<QObject*>("sessionsNewSuggestTimer");
        QVERIFY(timer != nullptr);
        QVERIFY(QMetaObject::invokeMethod(timer, "restart"));
        QTRY_VERIFY_WITH_TIMEOUT(
            !PanelOf(LIST)->property("suggestions").toList().isEmpty(),
            TIMEOUT_MS);
        QVERIFY(!SuggestionsOpen());
        Type("p");
        QTRY_VERIFY_WITH_TIMEOUT(SuggestionsOpen(), TIMEOUT_MS);
    }

    // With the popup closed the arrows still walk the favorites.
    void TheArrowsBrowseTheFavoritesWhileThePopupIsClosed() {
        FailOnWarnings();
        const QString proj = Dir_->filePath("home/proj");
        Start({{"favorites", QJsonArray{proj + "/alpha", proj + "/beta"}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToDirectory();
        QVERIFY(!SuggestionsOpen());
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("sessionsNewDirectory"),
                                  QString("~/proj/alpha"), TIMEOUT_MS);
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("sessionsNewDirectory"),
                                  QString("~/proj/beta"), TIMEOUT_MS);
        QVERIFY(!SuggestionsOpen());
    }

    // Tokens laid over the default theme by the test theme of ResolveTheme.
    static QJsonObject DarkTokens() {
        QJsonObject tokens;
        for (const auto& [name, color] :
             {std::pair{"windowBackground", "#11161c"},
              {"windowText", "#e6edf3"},
              {"controlBackground", "#1b222a"},
              {"inputBackground", "#151b22"},
              {"panelBackground", "#1a2129"},
              {"text", "#e6edf3"},
              {"textStrong", "#e6edf3"},
              {"textSecondary", "#a9b6c3"},
              {"textMuted", "#93a1b0"},
              {"canvas", "#11161c"},
              {"surface", "#1a2129"},
              {"line", "#2b3540"},
              {"hoverBackground", "#212a34"},
              {"focus", "#7fb0ff"},
              {"selectedBackground", "#1c2f4d"},
              {"cursorFocused", "#1e2a3a"},
              {"cursorUnfocused", "#1a222b"},
              {"accent", "#7fb0ff"},
              {"accentTint", "#1c2f4d"},
              {"selection", "#2a4a7a"},
              {"warning", "#e0b36a"},
              {"error", "#ff7b80"},
              {"primary", "#3d78d8"},
              {"primaryHover", "#4a86e8"},
              {"pressedBackground", "#2a3542"},
              {"codeBackground", "#232d38"},
              {"promptBackground", "#1c2f4d"},
              {"stateWorking", "#6fcf8a"},
              {"primaryText", "#ffffff"},
              {"controlBorder", "#3a4654"}}) {
            tokens[name] = color;
        }
        return tokens;
    }

    void ThePopupIsDrawnInTheLightAndTheDarkTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    // The pictures for the review (ROOST_TEST_SNAPSHOTS): the popup is up and
    // the field has the keyboard.
    void ThePopupIsDrawnInTheLightAndTheDarkTheme() {
        QFETCH(bool, dark);
        FailOnWarnings();
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QVERIFY(QDir().mkpath(Dir_->filePath("config")));
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(QJsonDocument(DarkTokens()).toJson());
            theme.close();
            QFile settings(Dir_->filePath("config/settings.json"));
            QVERIFY(settings.open(QIODevice::WriteOnly));
            settings.write(
                QJsonDocument(QJsonObject{{"theme", "test"}}).toJson());
            settings.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        TypeTheDirectoryAndWaitForTheSuggestions("~/proj/al");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("model").toStringList().size(), 2,
            TIMEOUT_MS);
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(
            Suggestions()->property("currentIndex").toInt(), 0, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Suggestions()->property("opened").toBool(),
                                 TIMEOUT_MS);
        Snap(dark ? "dark" : "light");
    }

    // The favorites are in the document, picked with the arrows in a window
    // opened later, and a missing one is greyed and skipped.
    void FavoritesArePickedWithTheArrowsAndSurviveTheWindow() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MakeTree();
        const QString proj = QDir::homePath() + "/proj";
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToDirectory();
        for (const char* name : {"alpha", "beta", "alps"}) {
            RetypeDirectory(QString("~/proj/") + name);
            Press(Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredDocument().value("favorites").toArray(),
            (QJsonArray{proj + "/alpha", proj + "/beta", proj + "/alps"}),
            TIMEOUT_MS);
        // A directory that is no directory is not added, and says why.
        RetypeDirectory("~/proj/afile");
        Press(Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(Problem().contains("is not a directory"),
                                 TIMEOUT_MS);
        QCOMPARE(StoredDocument().value("favorites").toArray().size(), 3);

        // beta goes from the disk; it stays a favorite.
        QVERIFY(QDir(proj + "/beta").removeRecursively());
        Press(Qt::Key_Escape);
        VerifyListShown();
        CloseWindow();
        OpenWindow();
        WaitForTheListToBeReady();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        ToDirectory();
        const auto favorite = [&](int index) {
            const QList<QQuickItem*> shown = ItemsNamed("sessionsNewFavorite");
            return index < shown.size()
                       ? shown.at(index)->property("text").toString()
                       : QString();
        };
        QTRY_COMPARE_WITH_TIMEOUT(favorite(1), QString("~/proj/beta (missing)"),
                                  TIMEOUT_MS);
        QCOMPARE(favorite(0), QString("~/proj/alpha"));
        QCOMPARE(favorite(2), QString("~/proj/alps"));
        // Down picks the first, then skips the missing one; Up goes back.
        Press(Qt::Key_Down);
        QCOMPARE(TextOf("sessionsNewDirectory"), QString("~/proj/alpha"));
        Press(Qt::Key_Down);
        QCOMPARE(TextOf("sessionsNewDirectory"), QString("~/proj/alps"));
        Press(Qt::Key_Down);
        QCOMPARE(TextOf("sessionsNewDirectory"), QString("~/proj/alps"));
        Press(Qt::Key_Up);
        QCOMPARE(TextOf("sessionsNewDirectory"), QString("~/proj/alpha"));
        // The picked directory is the one that starts.
        ArmStart();
        Press(Qt::Key_Return);
        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(BgRan().size(), 2, TIMEOUT_MS);
        QCOMPARE(Canonical(BgRan().value(0)), Canonical(proj + "/alpha"));

        // The key on a favorite removes it; the missing one too.
        OPEN_FORM();
        Type("Again");
        TO_NAME();
        ToDirectory();
        RetypeDirectory("~/proj/beta");
        Press(Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        RetypeDirectory("~/proj/alpha");
        Press(Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(StoredDocument().value("favorites").toArray(),
                                  (QJsonArray{proj + "/alps"}), TIMEOUT_MS);
    }

    void TheAgentRowListsTheAgentsThatCanStartInTheOrderOfThePlugins() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent());
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        QVERIFY(AgentBox() != nullptr);

        // codex is an agent too, but has no `newSession`.
        QTRY_COMPARE_WITH_TIMEOUT(AgentChoices(),
                                  (QStringList{"claude", "other"}), TIMEOUT_MS);
        QCOMPARE(CurrentAgent(), QString("claude"));
        QVERIFY(NameField()->y() < AgentBox()->y());
        QVERIFY(AgentBox()->y() < DirectoryField()->y());
        QVERIFY(DirectoryField()->y() < CategoryBox()->y());
        Snap("1-agent-row");
    }

    void TheChosenAgentStartsTheSession() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent());
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ArmStart();
        OPEN_FORM();
        Type("Ship it");
        TO_NAME();
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(AgentChoices().size(), 2, TIMEOUT_MS);

        // Space opens the list, Down walks it, Enter takes the entry.
        PickWithKeys(AgentBox(), 1);
        QCOMPARE(CurrentAgent(), QString("other"));
        Click(CreateButton());

        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(OtherRuns().size(), 1, TIMEOUT_MS);
        QCOMPARE(OtherRuns().value(0).value("agent").toString(),
                 QString("other"));
        QCOMPARE(OtherRuns()
                     .value(0)
                     .value("args")
                     .toObject()
                     .value("prompt")
                     .toString(),
                 QString("Ship it"));
        QCOMPARE(Runs(), 0);

        // The cursor is on a session of claude: it decides, not the choice
        // of the last form.
        OPEN_FORM();
        Type("And again");
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("claude"),
                                  TIMEOUT_MS);
        Click(CreateButton());

        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
        QCOMPARE(OtherRuns().size(), 1);
    }

    void TheDefaultAgentFollowsTheSessionUnderTheCursor() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent(EOtherBackend::Lists, {OtherSession()}));
        Start({}, true, 5);
        if (QTest::currentTestFailed()) {
            return;
        }
        for (int step = 0; step < 12 && CursorAgent() != "other"; ++step) {
            Press(Qt::Key_Down);
        }
        QCOMPARE(CursorAgent(), QString("other"));
        OPEN_FORM();
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("other"), TIMEOUT_MS);

        Press(Qt::Key_Escape);
        VerifyListShown();
        for (int step = 0; step < 12 && CursorAgent() != "claude"; ++step) {
            Press(Qt::Key_Up);
        }
        QCOMPARE(CursorAgent(), QString("claude"));
        OPEN_FORM();
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("claude"),
                                  TIMEOUT_MS);
    }

    void WithoutASessionUnderTheCursorTheLastChosenAgentIsTheDefault() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent());
        Start({}, true, 0, FORM_CLAUDE, true);
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        QTRY_COMPARE_WITH_TIMEOUT(AgentChoices().size(), 2, TIMEOUT_MS);
        // None chosen yet: the first.
        QCOMPARE(CurrentAgent(), QString("claude"));
        Tab();
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        PickWithKeys(AgentBox(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(StoredNewAgent(), QString("other"),
                                  TIMEOUT_MS);

        // Nothing was created: the choice is kept all the same.
        Press(Qt::Key_Escape);
        VerifyListShown();
        OPEN_FORM();
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("other"), TIMEOUT_MS);
        Press(Qt::Key_Escape);
        VerifyListShown();

        // And in a new window: it is kept in the view of the panel.
        CloseWindow();
        OpenWindow();
        WaitForTheListToBeReady();
        if (QTest::currentTestFailed()) {
            return;
        }
        OPEN_FORM();
        QTRY_COMPARE_WITH_TIMEOUT(CurrentAgent(), QString("other"), TIMEOUT_MS);
    }

    void AnAgentWhoseListFailsIsMarkedAndRefused() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent(EOtherBackend::FailsToList));
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        VerifyUnavailableAgentIsMarkedAndRefused({"other is broken"});
    }

    void AnAgentWithoutItsAdapterBinaryIsMarkedAndRefused() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent(EOtherBackend::NoBinary));
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        // A list asked while roostd is still starting the missing program
        // gets the reason of the failed start.
        VerifyUnavailableAgentIsMarkedAndRefused(
            {"the backend of other is not running",
             "the backend of other failed to start: "});
    }

    void AnAgentWhoseBackendIsNotRunningIsMarkedAndRefused() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent(EOtherBackend::ExitsAtStart));
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        // roostd restarts the backend: between the runs a list is refused at
        // once, and one asked during a run is answered by how the run ended.
        VerifyUnavailableAgentIsMarkedAndRefused(
            {"the backend of other is not running",
             "the backend of other exited with code 3"});
    }

    void TheAgentOfTheCursorStaysChosenWhileAnotherListFailsAndRecovers() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent(EOtherBackend::Lists, {OtherSession()}));
        Start({}, true, 5);
        if (QTest::currentTestFailed()) {
            return;
        }
        VerifyChosenAgentStaysWhenAnotherListFailsAndRecovers(false);
    }

    void ThePickedAgentStaysChosenWhileAnotherListFailsAndRecovers() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent());
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        VerifyChosenAgentStaysWhenAnotherListFailsAndRecovers(true);
    }

    void TheAgentOfTheCursorBecomesUnavailableAndRecovers() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent(EOtherBackend::Lists, {OtherSession()}));
        Start({}, true, 5);
        if (QTest::currentTestFailed()) {
            return;
        }
        VerifyChosenAgentBecomesUnavailableAndRecovers(false);
    }

    void ThePickedAgentBecomesUnavailableAndRecovers() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent());
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        VerifyChosenAgentBecomesUnavailableAndRecovers(true);
    }

    void CreateGivesTheKeyboardToTheAgentRowWhenTheChosenAgentFails() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent());
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenFormWithOtherChosen(true);
        if (QTest::currentTestFailed()) {
            return;
        }
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(DirectoryField()->hasActiveFocus(),
                                 TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(CategoryBox()->hasActiveFocus(), TIMEOUT_MS);
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->hasActiveFocus(), TIMEOUT_MS);

        QVERIFY(SetOtherList(true));
        ListAgainNow();

        // Create goes off with the keyboard on it: the agent row takes it.
        QTRY_VERIFY_WITH_TIMEOUT(!CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Escape);
        VerifyListShown();
    }

    void AListOfTheAgentsThatFailsKeepsCreateOffUntilRoostdAnswers() {
        FailOnWarnings();
        QVERIFY(WriteFakeClaude(FORM_CLAUDE));
        // A panel whose API is not connected yet: plugins.list fails.
        SelectStyleOnce();
        api::Api api;
        QQmlEngine engine;
        auto* singleton =
            engine.singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(singleton != nullptr);
        singleton->setApi(api);
        engine.addImportPath(QStringLiteral(ROOST_PLUGINS_DIR "/sessions/qml"));
        QQmlComponent component(
            &engine, QUrl::fromLocalFile(QStringLiteral(
                         ROOST_PLUGINS_DIR "/sessions/qml/SessionsPanel.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        const std::unique_ptr<QObject> panel(component.create());
        QVERIFY(panel != nullptr);
        const auto part = [&](const char* name) {
            return panel->findChild<QQuickItem*>(name);
        };
        const auto problem = [&] {
            const QQuickItem* const label = part("sessionsNewProblem");
            return label->isVisible() ? label->property("text").toString()
                                      : QString();
        };
        const auto canCreate = [&] {
            return part("sessionsNewCreate")->property("enabled").toBool();
        };
        const auto agents = [&] {
            return part("sessionsNewAgent")->property("model").toStringList();
        };

        QVERIFY(QMetaObject::invokeMethod(panel.get(), "openNewForm"));
        QVERIFY(panel->setProperty("draftTask", "Ship it"));

        // Not "No agent can start a session": no list of agents came.
        QTRY_VERIFY2_WITH_TIMEOUT(problem().startsWith("No agent list: "),
                                  qPrintable(problem()), TIMEOUT_MS);
        QCOMPARE(part("sessionsNewAgent")->property("displayText").toString(),
                 QString("No agent list"));
        QVERIFY(!canCreate());
        QVERIFY(QMetaObject::invokeMethod(panel.get(), "createFromForm"));
        QVERIFY(!panel->property("newStarting").toBool());

        // The row asks again when it opens (no window here to open its
        // popup: the signal of the popup is what the form listens to).
        const int asked = panel->property("newAgentsAsked").toInt();
        QVERIFY(QMetaObject::invokeMethod(PopupOf(part("sessionsNewAgent")),
                                          "aboutToShow"));
        QVERIFY(panel->property("newAgentsAsked").toInt() > asked);
        QVERIFY(!canCreate());

        // roostd comes: the form asks again by itself.
        ArmStart();
        QVERIFY(StartDaemon());
        api.Connect(SocketPath());
        QTRY_COMPARE_WITH_TIMEOUT(agents(), (QStringList{"claude"}), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(problem().isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(canCreate(), TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(panel.get(), "createFromForm"));
        QTRY_COMPARE_WITH_TIMEOUT(Runs(), 1, TIMEOUT_MS);
    }

    // A command key that cannot ask the plugin list says so on the failure
    // line, which stays; not on the outcome line.
    void ACommandThatCannotListTheAgentsSaysSoOnTheFailureLine() {
        FailOnWarnings();
        // A panel whose API is not connected: plugins.list fails.
        SelectStyleOnce();
        api::Api api;
        QQmlEngine engine;
        auto* singleton =
            engine.singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(singleton != nullptr);
        singleton->setApi(api);
        engine.addImportPath(QStringLiteral(ROOST_PLUGINS_DIR "/sessions/qml"));
        QQmlComponent component(
            &engine, QUrl::fromLocalFile(QStringLiteral(
                         ROOST_PLUGINS_DIR "/sessions/qml/SessionsPanel.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        const std::unique_ptr<QObject> panel(component.create());
        QVERIFY(panel != nullptr);
        const auto* const failure =
            panel->findChild<QQuickItem*>("sessionsError");
        QVERIFY(failure != nullptr);
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("^sessions: Cannot list the agents: "));

        // Shift+r asks for the agents with respawnAll.
        QVERIFY(QMetaObject::invokeMethod(panel.get(), "askRespawnAll"));

        QTRY_VERIFY2_WITH_TIMEOUT(
            failure->isVisible() &&
                failure->property("text").toString().startsWith(
                    "Cannot list the agents: "),
            qPrintable(failure->property("text").toString()), TIMEOUT_MS);
        QVERIFY(!panel->findChild<QQuickItem*>("sessionsNotice")->isVisible());
    }

    void AnUnavailableDefaultAgentIsRefusedAndAnotherOneStarts() {
        FailOnWarnings();
        QVERIFY(AddOtherAgent());
        // `claude agents` fails: claude is the first agent, so the default.
        Start({}, true, 0, BROKEN_CLAUDE);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(UnavailableNow().contains("claude is broken"),
                                 TIMEOUT_MS);
        OPEN_FORM();
        Type("Ship it");
        QTRY_COMPARE_WITH_TIMEOUT(
            AgentChoices(), (QStringList{"claude (unavailable)", "other"}),
            TIMEOUT_MS);
        QCOMPARE(CurrentAgent(), QString("claude (unavailable)"));
        QTRY_VERIFY_WITH_TIMEOUT(Problem().contains("claude is broken"),
                                 TIMEOUT_MS);
        QVERIFY(!CreateButton()->property("enabled").toBool());

        TO_NAME();
        Tab();
        QTRY_VERIFY_WITH_TIMEOUT(AgentBox()->hasActiveFocus(), TIMEOUT_MS);
        PickWithKeys(AgentBox(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(Problem().isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(CreateButton()->property("enabled").toBool(),
                                 TIMEOUT_MS);
        Click(CreateButton());
        VerifyListShown();
        QTRY_COMPARE_WITH_TIMEOUT(OtherRuns().size(), 1, TIMEOUT_MS);
        QCOMPARE(Runs(), 0);
    }

    void
    AChosenAgentThatCannotStartAnyMoreFailsWithTheReasonAndKeepsTheDraft() {
        FailOnWarnings();
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        FillTheDraft();
        QTRY_COMPARE_WITH_TIMEOUT(AgentChoices(), (QStringList{"claude"}),
                                  TIMEOUT_MS);
        // The list of the form is older than the plugins: the chosen agent is
        // gone from roostd's list of those that can start.
        QVERIFY(PanelOf(LIST)->setProperty("draftAgent", "ghost"));

        VerifyFailureKeepsTheDraft("ghost cannot start a session");
        QCOMPARE(Runs(), 0);
    }
};

QTEST_MAIN(SessionsFormTest)
#include "sessions_form_test.moc"
