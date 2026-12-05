// The commands over a session without args (`claude.respawn` and
// `claude.remove` by the keys of the window, `claude.stop` from the palette)
// when no terminal and no list can act on them: the key does nothing, nothing
// goes to roostd and the strip stays as it was (16-keymap.md, principle 5).
// The keyboard is in the bottom area, the layout has no terminal, no list, or
// the lists are hidden. A run with args, which is the list's own after its
// dialog, still reaches roostd. The window, the daemon and the fake `claude`
// are helpers/layout_window.hpp, with a fake `claude` that records what it
// is asked to do; the keys are real presses of the window through the keymap
// table of roostd. HOME is a temporary directory, and no real `claude` runs.

#include <QDir>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QTest>

#include <memory>
#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "qml_api/bottom_panel.hpp"
#include "roost/bottom_panels.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// A fake `claude` that lists the sessions of the fixture, attaches the fake TUI
// and records `stop`, `rm` and `respawn` as "<verb> <id>" in `commands`.
constexpr const char* RECORDING_CLAUDE = R"sh(#!/bin/sh
dir=$(dirname "$0")
case "$1" in
agents)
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
  ;;
*) exit 2 ;;
esac
)sh";

// Qt's Control is Command on macOS. Respawn is Cmd+R there and Ctrl+Shift+R
// elsewhere; remove is Cmd+Shift+Backspace and Ctrl+Shift+Delete.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers RESPAWN_MODIFIERS = Qt::ControlModifier;
constexpr Qt::Key REMOVE_KEY = Qt::Key_Backspace;
#else
constexpr Qt::KeyboardModifiers RESPAWN_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
constexpr Qt::Key REMOVE_KEY = Qt::Key_Delete;
#endif
constexpr Qt::KeyboardModifiers REMOVE_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;

const QString LOG_PANEL = QStringLiteral("logs.log");

LayoutNode ListLeaf(const QString& instance) {
    LayoutNode node;
    node.Instance = instance;
    node.Panel = LIST;
    return node;
}

// A panel of a type no plugin has: the window shows its error and no panel.
LayoutNode UnknownLeaf(const QString& instance) {
    LayoutNode node;
    node.Instance = instance;
    node.Panel = QStringLiteral("nobody.panel");
    return node;
}

}  // namespace

class SessionKeysFallbackTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;
    // What the window has to open the panels of the bottom area.
    std::unique_ptr<BottomPanels> Panels_;

    QStringList Commands() const {
        return QString::fromUtf8(ReadFile(Dir_->filePath("bin/commands")))
            .split('\n', Qt::SkipEmptyParts);
    }

    // The question of the list, if the layout has a list.
    bool Asking() {
        const QQuickItem* const list = PanelByInstance("list");
        const QObject* const dialog =
            list == nullptr
                ? nullptr
                : list->findChild<QObject*>("sessionsQuestionDialog");
        return dialog != nullptr && dialog->property("visible").toBool();
    }

    // A command of the list's way (with args), which reaches the fake claude
    // after everything that was sent before it. What the commands file holds
    // then is all that was sent.
    void Barrier() {
        const QFuture<rpc::Result> ran = Api_->Commands().Run(
            "claude.stop", QJsonObject{{"session", GAMMA}});
        QTRY_VERIFY_WITH_TIMEOUT(ran.isFinished(), TIMEOUT_MS);
        QVERIFY(ran.result().has_value());
        QTRY_COMPARE_WITH_TIMEOUT(Commands().last(), QString("stop " + GAMMA),
                                  TIMEOUT_MS);
    }

    // The window with the layout, once its panels are up.
    // `slotsWithoutPanel`: the leaves that have no panel (an unknown type).
    void Boot(Layout layout, const QStringList& instances,
              int slotsWithoutPanel = 0) {
        FailOnWarnings();
        LayoutWindow::Boot(4, RECORDING_CLAUDE);
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForTheAgentCommands();
        if (QTest::currentTestFailed()) {
            return;
        }
        Shell_->SetLayout(std::move(layout));
        for (const QString& instance : instances) {
            QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(instance) != nullptr,
                                     TIMEOUT_MS);
        }
        // The slots of the first layout are deleted a turn later.
        QTRY_COMPARE_WITH_TIMEOUT(
            SlotCount(), static_cast<int>(instances.size()) + slotsWithoutPanel,
            TIMEOUT_MS);
        for (const QString& instance : instances) {
            const QQuickItem* slot = SlotByInstance(instance);
            QTRY_VERIFY_WITH_TIMEOUT(
                slot->isVisible() && slot->width() > 0 && slot->height() > 0,
                TIMEOUT_MS);
        }
    }

    // The handlers of the agent's commands are registered when the answer of
    // `plugins.list` comes: a key before it goes to roostd.
    void WaitForTheAgentCommands() {
        for (const char* command :
             {"claude.stop", "claude.remove", "claude.respawn"}) {
            QTRY_VERIFY2_WITH_TIMEOUT(Api_->Commands().HasLocal(command),
                                      command, TIMEOUT_MS);
        }
        // A panel of the first layout may have registered them already; the
        // last-resort handlers of the window come with their own answer of
        // `plugins.list`, and a key before it goes to roostd.
        const QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        for (const char* command :
             {"claude.stop", "claude.remove", "claude.respawn"}) {
            QTRY_VERIFY2_WITH_TIMEOUT(
                view->property("fallbackCommandIds").toMap().contains(command),
                command, TIMEOUT_MS);
        }
        // The answers that were on their way, the window's own among them.
        WAIT_FOR_EFFECTS();
    }

    // A window with no panel at all: one leaf that has none.
    void BootWithoutPanels() {
        FailOnWarnings();
        LayoutWindow::Boot(4, RECORDING_CLAUDE);
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForTheAgentCommands();
        if (QTest::currentTestFailed()) {
            return;
        }
        Shell_->SetLayout(Layout{.Root = UnknownLeaf("nothing")});
        QTRY_VERIFY_WITH_TIMEOUT(
            SlotByInstance("nothing") != nullptr && SlotCount() == 1,
            TIMEOUT_MS);
        QVERIFY(PanelByInstance("nothing") == nullptr);
    }

    // The root of the panel the bottom area shows, null while it shows none.
    QQuickItem* BottomPanel() {
        return Root()
            ->property("bottomPanelCurrent")
            .toMap()
            .value("item")
            .value<QQuickItem*>();
    }

    // The bottom area with the real log panel, as the window opens it, and the
    // keyboard in it.
    void OpenBottomAreaWithTheKeyboard() {
        // The panels have stopped writing and restoring the keyboard.
        if (PanelByInstance("list") != nullptr) {
            WaitForThePanelToStopWriting();
        }
        WAIT_FOR_EFFECTS();
        Panels_ = std::make_unique<BottomPanels>(
            *Root(), *Loader_, *Singleton_->bottomPanel(), *Api_);
        Singleton_->bottomPanel()->open(LOG_PANEL);
        QTRY_VERIFY2_WITH_TIMEOUT(BottomPanel() != nullptr,
                                  "the log panel is made", TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            BottomPanel()->height() > 0 && BottomPanel()->width() > 0,
            TIMEOUT_MS);
        BottomPanel()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(
            BottomPanel()->hasActiveFocus() || InBottomPanel(), TIMEOUT_MS);
    }

    bool InBottomPanel() {
        const QQuickItem* panel = BottomPanel();
        for (const QQuickItem* item = Window()->activeFocusItem();
             panel != nullptr && item != nullptr; item = item->parentItem()) {
            if (item == panel) {
                return true;
            }
        }
        return false;
    }

    // The three ways of running a command over a session without args: the
    // respawn key of the window, the remove key of the window, and `stop`
    // from the palette (the id through `RunByPerson`, which is what Enter in
    // the palette runs); then everything is waited for.
    void RunTheCommandsWithoutArgs() {
        Press(Qt::Key_R, RESPAWN_MODIFIERS);
        Press(REMOVE_KEY, REMOVE_MODIFIERS);
        Api_->Commands().RunByPerson("claude.stop", QJsonValue::Undefined);
        Barrier();
        if (QTest::currentTestFailed()) {
            return;
        }
        WAIT_FOR_EFFECTS();
    }

    void NothingHappened(const QStringList& problems) {
        QVERIFY(!Asking());
        QVERIFY2(Problems() == problems,
                 qPrintable("now: [" + Problems().join(" | ") + "] before: [" +
                            problems.join(" | ") + "]"));
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

private slots:
    void init() {
        ConnectedAfterPlugins_ = false;
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }

    void cleanup() {
        // The controller before the loader and the engine, as main() has it.
        Panels_.reset();
        Teardown();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
    }

    // The list and no terminal, the keyboard in the bottom area: the list
    // does not have it, there is no terminal to act on.
    void TheKeyboardInTheBottomAreaOfAListOnlyLayoutActsOnNothing() {
        Boot(Layout{.Root = ListLeaf("list")}, {"list"});
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenBottomAreaWithTheKeyboard();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QStringList problems = Problems();
        RunTheCommandsWithoutArgs();
        if (QTest::currentTestFailed()) {
            return;
        }
        NothingHappened(problems);
    }

    // No terminal and no list in the layout: nobody has a handler, and the
    // keyboard is in the bottom area.
    void TheKeyboardInTheBottomAreaWithoutAListAndATerminalActsOnNothing() {
        BootWithoutPanels();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenBottomAreaWithTheKeyboard();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QStringList problems = Problems();
        RunTheCommandsWithoutArgs();
        if (QTest::currentTestFailed()) {
            return;
        }
        NothingHappened(problems);
    }

    // The answer of `plugins.list` comes before the window hears that it is
    // connected, so pluginsChanged finds it not connected and no other comes:
    // the window still has its last-resort handlers, and the keys act on
    // nothing.
    void TheHandlersComeWhenTheAnswerOfThePluginsIsBeforeConnected() {
        ConnectedAfterPlugins_ = true;
        BootWithoutPanels();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenBottomAreaWithTheKeyboard();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QStringList problems = Problems();
        RunTheCommandsWithoutArgs();
        if (QTest::currentTestFailed()) {
            return;
        }
        NothingHappened(problems);
    }

    // The bottom area with a terminal and a list in the layout: the terminal
    // answers (and does nothing) without the keyboard.
    void TheKeyboardInTheBottomAreaOfAListAndATerminalActsOnNothing() {
        Boot(Layout{.Root = Pair("list", "terminal")}, {"list", "terminal"});
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenBottomAreaWithTheKeyboard();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QStringList problems = Problems();
        RunTheCommandsWithoutArgs();
        if (QTest::currentTestFailed()) {
            return;
        }
        NothingHappened(problems);
    }

    // The lists are hidden (Cmd+B), the layout has no terminal: no list is
    // there to ask, whatever has the keyboard.
    void HiddenListsAndNoTerminalActOnNothing() {
        LayoutNode root;
        root.Kind = ELayoutNodeKind::Split;
        root.Children = {ListLeaf("list"), UnknownLeaf("other")};
        root.Sizes = {LayoutSize::Px(320), LayoutSize::Rest()};
        Boot(Layout{.Root = std::move(root)}, {"list"}, 1);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Api_->Commands().HasLocal("layout.toggleLists"));
        // The command edits the layout of the panel that has the keyboard.
        ListView()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
        Api_->Commands().Run("layout.toggleLists");
        QTRY_VERIFY_WITH_TIMEOUT(Shell_->CurrentLayout().ListsHidden,
                                 TIMEOUT_MS);
        const QStringList problems = Problems();
        RunTheCommandsWithoutArgs();
        if (QTest::currentTestFailed()) {
            return;
        }
        NothingHappened(problems);
    }

    // The keyboard in the list of a layout with no terminal: the keys ask
    // about the row under the cursor, and the list's own run after the answer
    // (with args) reaches roostd, which the last-resort handler lets through.
    void TheListsOwnRunAfterItsDialogStillReachesTheDaemon() {
        Boot(Layout{.Root = ListLeaf("list")}, {"list"});
        if (QTest::currentTestFailed()) {
            return;
        }
        ListView()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
        const QString row = CursorId();
        QVERIFY(!row.isEmpty());
        Press(Qt::Key_R, RESPAWN_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        const QQuickItem* const cancel =
            PanelByInstance("list")->findChild<QQuickItem*>(
                "sessionsQuestionCancel");
        QVERIFY(cancel != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Window()->activeFocusItem() == cancel,
                                 TIMEOUT_MS);
        Press(Qt::Key_Tab);
        const QQuickItem* const yes =
            PanelByInstance("list")->findChild<QQuickItem*>(
                "sessionsQuestionButton");
        QVERIFY(yes != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Window()->activeFocusItem() == yes,
                                 TIMEOUT_MS);
        Press(Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn " + row},
                                  TIMEOUT_MS);
        Barrier();
        QCOMPARE(Commands(), (QStringList{"respawn " + row, "stop " + GAMMA}));
    }
};

QTEST_MAIN(SessionKeysFallbackTest)
#include "session_keys_fallback_test.moc"
