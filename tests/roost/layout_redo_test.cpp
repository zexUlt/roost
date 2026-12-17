// Redo an undone layout edit (`layout.redo`, the Edit menu of macOS next to
// `layout.undo`) in the real window against a real roostd: the redo brings
// back what the undo took, one write of the layout each, an undo takes the
// redo back again, an edit or a reset after an undo leaves nothing to redo,
// another layout put in place leaves nothing to undo or to redo, the window
// knows when there is something to redo (`canRedo`), and the key of the
// manifest runs it from the terminal.

#include <QDir>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QSignalSpy>
#include <QTest>

#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "roost/layout_commands.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

class LayoutRedoTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

    // The writes of the layout document the window has seen since the spy was
    // made: each is one write of roostd.
    static int Writes(const QSignalSpy& spy) {
        int count = 0;
        for (const auto& call : spy) {
            if (call.at(0).toString() == QLatin1String("layout")) {
                ++count;
            }
        }
        return count;
    }

    void Focus(const QString& instance) {
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(instance) != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* slot = SlotByInstance(instance);
        slot->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(slot->hasActiveFocus(), TIMEOUT_MS);
    }

    // Runs the command with the keyboard in `instance`; roostd writes the
    // layout once, and what it keeps is what the window shows.
    void RunWritesOnce(const QString& instance, const QString& command) {
        WritesOnce(instance, [&] { RunLayoutCommand(command); });
    }

    // Splits `instance` with the keyboard in it; one write, as above.
    void SplitWritesOnce(const QString& instance, bool right) {
        WritesOnce(instance, [&] { SplitFocused(right); });
    }

    template <typename TAction>
    void WritesOnce(const QString& instance, TAction action) {
        Focus(instance);
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        action();
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredLayout(), LayoutToJson(Shell_->CurrentLayout()), TIMEOUT_MS);
        QCOMPARE(Writes(spy), 1);
    }

    bool HasProblem(const QString& part) {
        for (const QString& problem : Problems()) {
            if (problem.contains(part)) {
                return true;
            }
        }
        return false;
    }

    // The redo is refused with the reason in the strip, and writes nothing.
    void VerifyNothingToRedo(const QString& instance) {
        Focus(instance);
        const Layout before = Shell_->CurrentLayout();
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        Api_->Commands().Run("layout.redo");
        QTRY_VERIFY_WITH_TIMEOUT(HasProblem("there is nothing to redo"),
                                 TIMEOUT_MS);
        WaitForEffects();
        QCOMPARE(Writes(spy), 0);
        QCOMPARE(Shell_->CurrentLayout(), before);
    }

    // A split of the terminal and its undo: the layout before the split and
    // the one after it.
    std::pair<Layout, Layout> SplitAndUndo() {
        WaitForLayout({{"list", "terminal"}});
        const Layout start = Shell_->CurrentLayout();
        SplitWritesOnce("terminal", true);
        const Layout split = Shell_->CurrentLayout();
        RunWritesOnce("terminal", "layout.undo");
        return {start, split};
    }

private slots:
    void init() {
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }

    void cleanup() {
        Teardown();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
    }

    // The redo brings back the split that the undo took, and an undo takes
    // it back again; with no undo left to redo, the redo is refused.
    void TheRedoBringsBackWhatTheUndoTook() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto [start, split] = SplitAndUndo();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(Shell_->CurrentLayout(), start);
        RunWritesOnce("terminal", "layout.redo");
        QCOMPARE(Shell_->CurrentLayout(), split);
        QCOMPARE(StoredLayout(), LayoutToJson(split));
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal-2") != nullptr,
                                 TIMEOUT_MS);
        VerifyNothingToRedo("terminal");
        if (QTest::currentTestFailed()) {
            return;
        }
        RunWritesOnce("terminal", "layout.undo");
        QCOMPARE(Shell_->CurrentLayout(), start);
        RunWritesOnce("terminal", "layout.redo");
        QCOMPARE(Shell_->CurrentLayout(), split);
    }

    // An edit after an undo starts a new history: there is nothing to redo.
    void AnEditAfterTheUndoLeavesNothingToRedo() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitAndUndo();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWritesOnce("terminal", false);
        VerifyNothingToRedo("terminal");
    }

    // So does a reset, which is an edit too.
    void AResetAfterTheUndoLeavesNothingToRedo() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        RunWritesOnce("terminal", "layout.toggleLists");
        SplitWritesOnce("terminal", true);
        RunWritesOnce("terminal", "layout.undo");
        RunWritesOnce("terminal", "layout.reset");
        VerifyNothingToRedo("terminal");
    }

    // The window knows when there is an edit to redo (`canRedo`, which the
    // item Redo of the Edit menu follows): after an undo, not after the redo.
    void TheWindowKnowsWhenThereIsAnEditToRedo() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(Root()->property("canRedo").toBool(), false);
        SplitAndUndo();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Root()->property("canRedo").toBool(),
                                 TIMEOUT_MS);
        QCOMPARE(Root()->property("canUndo").toBool(), false);
        RunWritesOnce("terminal", "layout.redo");
        QTRY_VERIFY_WITH_TIMEOUT(!Root()->property("canRedo").toBool(),
                                 TIMEOUT_MS);
        QCOMPARE(Root()->property("canUndo").toBool(), true);
    }

    // Another layout put in place (Shell::SetLayout) is no edit of the shown
    // one: nothing is left to undo or to redo.
    void ASetLayoutLeavesNothingToUndoOrRedo() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        const Layout start = Shell_->CurrentLayout();
        // An edit to undo and one to redo.
        SplitWritesOnce("terminal", true);
        SplitWritesOnce("terminal", false);
        RunWritesOnce("terminal", "layout.undo");
        QTRY_VERIFY_WITH_TIMEOUT(Root()->property("canUndo").toBool() &&
                                     Root()->property("canRedo").toBool(),
                                 TIMEOUT_MS);
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        Shell_->SetLayout(start);
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QCOMPARE(Shell_->CurrentLayout(), start);
        QCOMPARE(Root()->property("canUndo").toBool(), false);
        QCOMPARE(Root()->property("canRedo").toBool(), false);
        VerifyNothingToRedo("terminal");
        if (QTest::currentTestFailed()) {
            return;
        }
        const Layout before = Shell_->CurrentLayout();
        Api_->Commands().Run("layout.undo");
        QTRY_VERIFY_WITH_TIMEOUT(HasProblem("there is nothing to undo"),
                                 TIMEOUT_MS);
        WaitForEffects();
        QCOMPARE(Shell_->CurrentLayout(), before);
    }

#ifdef Q_OS_MACOS
    // The key of the manifest, Cmd+Shift+Alt+Z (Qt's Control is Command), in
    // the terminal.
    void TheRedoKeyInTheTerminal() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto [start, split] = SplitAndUndo();
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("terminal");
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        Press(Qt::Key_Z,
              Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier);
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Shell_->CurrentLayout(), split, TIMEOUT_MS);
        QVERIFY(Problems().isEmpty());
    }
#endif
};

QTEST_MAIN(LayoutRedoTest)
#include "layout_redo_test.moc"
