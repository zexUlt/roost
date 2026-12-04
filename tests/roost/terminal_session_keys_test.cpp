// The commands over a session that a terminal runs for the session it shows:
// `claude.respawn` (Cmd+R, Ctrl+Shift+R), `claude.remove` (Cmd+Shift+Backspace,
// Ctrl+Shift+Delete) and `claude.stop` (the palette only). Without args they
// act on the session of the terminal that has the keyboard, not on the row
// under the cursor of the list; in the list a key does nothing; with args they
// are the list's and go to roostd. The window, the daemon and the fake `claude`
// are helpers/sessions_window.hpp, with a fake `claude` that records what it is
// asked to do; the keys are real presses of the window through the keymap table
// of roostd. HOME is a temporary directory, and no real `claude` runs.

#include <QAbstractItemModel>
#include <QDir>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QSaveFile>
#include <QTest>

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
constexpr Qt::KeyboardModifiers PALETTE_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;

const QString ALPHA_TITLE = QStringLiteral("Fix the flaky test");

}  // namespace

class TerminalSessionKeysTest : public SessionsWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;

    QString BinPath(const QString& name) const {
        return Dir_->filePath("bin/" + name);
    }

    QStringList Commands() const {
        return QString::fromUtf8(ReadFile(BinPath("commands")))
            .split('\n', Qt::SkipEmptyParts);
    }

    QQuickItem* Part(const QString& name) {
        return PanelOf(LIST)->findChild<QQuickItem*>(name);
    }

    QString TextOf(const QString& name) {
        return Part(name)->property("text").toString();
    }

    bool Asking() {
        const QObject* const dialog =
            PanelOf(LIST)->findChild<QObject*>("sessionsQuestionDialog");
        return dialog != nullptr && dialog->property("visible").toBool();
    }

    bool HasTheKeyboard(const QString& part) {
        const QQuickItem* const item = Part(part);
        return item != nullptr && Window()->activeFocusItem() == item;
    }

    // The list shows the first session in the terminal and has the cursor on
    // the second; the keyboard is in the terminal.
    void ShowAlphaWithTheCursorOnBeta() {
        OpenRow(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(SelectedId(), ALPHA);
        BackToList();
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(CursorId(), BETA, TIMEOUT_MS);
        GiveTheTerminalTheKeyboard();
    }

    void GiveTheTerminalTheKeyboard() {
        Terminal()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
    }

    void GiveTheListTheKeyboard() {
        ListView()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
    }

    // A command of the list's way (with args), which reaches the fake claude
    // after everything that was sent before it: the daemon takes the requests
    // in order. What the commands file holds then is all that was sent.
    void Barrier() {
        const QFuture<rpc::Result> ran = Api_->Commands().Run(
            "claude.stop", QJsonObject{{"session", GAMMA}});
        QTRY_VERIFY_WITH_TIMEOUT(ran.isFinished(), TIMEOUT_MS);
        QVERIFY(ran.result().has_value());
        QTRY_COMPARE_WITH_TIMEOUT(Commands().last(), QString("stop " + GAMMA),
                                  TIMEOUT_MS);
    }

    void Boot4() {
        FailOnWarnings();
        Boot(4, RECORDING_CLAUDE);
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

    // The cursor is on the second session, the terminal shows the first: the
    // key respawns the one shown.
    void TheRespawnKeyRespawnsTheSessionOfTheTerminal() {
        Boot4();
        if (QTest::currentTestFailed()) {
            return;
        }
        ShowAlphaWithTheCursorOnBeta();
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_R, RESPAWN_MODIFIERS);
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn " + ALPHA},
                                  TIMEOUT_MS);
        QCOMPARE(CursorId(), BETA);
    }

    // In the list the key acts on no terminal, though a terminal had the
    // keyboard last.
    void TheRespawnKeyInTheListSendsNothing() {
        Boot4();
        if (QTest::currentTestFailed()) {
            return;
        }
        ShowAlphaWithTheCursorOnBeta();
        if (QTest::currentTestFailed()) {
            return;
        }
        GiveTheListTheKeyboard();
        Press(Qt::Key_R, RESPAWN_MODIFIERS);
        Barrier();
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

    // From the palette: the palette gives the keyboard back to the terminal
    // that had it, and the command acts on the session it shows.
    void StopFromThePaletteStopsTheSessionOfTheTerminal() {
        Boot4();
        if (QTest::currentTestFailed()) {
            return;
        }
        ShowAlphaWithTheCursorOnBeta();
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_P, PALETTE_MODIFIERS);
        QObject* palette = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((palette = Root()->findChild<QObject*>(
                                      "commandPalette")) != nullptr &&
                                     palette->property("visible").toBool(),
                                 TIMEOUT_MS);
        for (const QChar letter : QStringLiteral("claude.stop")) {
            QTest::keyClick(Window(), letter.toLatin1());
        }
        auto* const model =
            Root()->findChild<QAbstractItemModel*>("paletteModel");
        QVERIFY(model != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(model->rowCount() > 0, TIMEOUT_MS);
        const QHash<int, QByteArray> names = model->roleNames();
        QTRY_COMPARE_WITH_TIMEOUT(
            model
                ->data(model->index(palette->property("currentRow").toInt(), 0),
                       names.key("commandId", -1))
                .toString(),
            QString("claude.stop"), TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"stop " + ALPHA},
                                  TIMEOUT_MS);
    }

    // The key opens the dialog for the session of the terminal, with Cancel
    // focused; Enter answers no; Tab and Space remove that session, not the
    // one under the cursor; Esc gives the keyboard back to the terminal.
    void TheRemoveKeyAsksInTheDialogForTheSessionOfTheTerminal() {
        Boot4();
        if (QTest::currentTestFailed()) {
            return;
        }
        ShowAlphaWithTheCursorOnBeta();
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(REMOVE_KEY, REMOVE_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsQuestionCancel"),
                                 TIMEOUT_MS);
        QCOMPARE(TextOf("sessionsQuestionTitle"),
                 "Delete \"" + ALPHA_TITLE + "\"?");

        // Enter on Cancel: nothing is removed.
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
        Barrier();
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});

        // Esc: the same.
        Press(REMOVE_KEY, REMOVE_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsQuestionCancel"),
                                 TIMEOUT_MS);
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);

        // Tab to Delete, Space: the session of the terminal goes.
        Press(REMOVE_KEY, REMOVE_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsQuestionCancel"),
                                 TIMEOUT_MS);
        Press(Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsQuestionButton"),
                                 TIMEOUT_MS);
        Press(Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Commands(),
                                  (QStringList{"stop " + GAMMA, "rm " + ALPHA}),
                                  TIMEOUT_MS);
    }

    // In the list the key opens nothing.
    void TheRemoveKeyInTheListOpensNoDialog() {
        Boot4();
        if (QTest::currentTestFailed()) {
            return;
        }
        ShowAlphaWithTheCursorOnBeta();
        if (QTest::currentTestFailed()) {
            return;
        }
        GiveTheListTheKeyboard();
        Press(REMOVE_KEY, REMOVE_MODIFIERS);
        Barrier();
        QVERIFY(!Asking());
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
        QVERIFY(ListView()->hasActiveFocus());
    }
};

QTEST_MAIN(TerminalSessionKeysTest)
#include "terminal_session_keys_test.moc"
