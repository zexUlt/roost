// The keys of a program's input line in the terminal panel, as real key events
// of the window: Shift+arrows reach the program as the xterm modifier
// sequences, and on macOS the text-editing keys of Ghostty (Cmd+Left,
// Cmd+Right, Cmd+Backspace, Alt+Left, Alt+Right) are the commands of the plugin
// `terminal` that send Ctrl+A, Ctrl+E, Ctrl+U, ESC b and ESC f. The window is
// the real one over the real roostd and fake_tui, which shows the last input it
// read (escaped) and how many bytes it has read in all; HOME, ROOST_SOCKET and
// ROOST_CONFIG are temporary.

#include <QDir>
#include <QQmlExtensionPlugin>
#include <QTest>

#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// Qt's modifiers as the keyboard of the platform delivers them. An arrow of
// the Mac keyboard carries the keypad flag.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers PAD = Qt::KeypadModifier;
constexpr Qt::KeyboardModifiers CMD = Qt::ControlModifier;
#endif

}  // namespace

class TerminalEditKeysTest : public LayoutWindow {
    Q_OBJECT

private:
    // The terminal shows the session and has the keyboard.
    TerminalItem* OpenTerminal() {
        Shell_->SetLayout(Stacked({Pair("list", "terminal")}));
        WaitForLayout({{"list", "terminal"}});
        const QString id = IdIn("list", 0);
        OpenIdIn("list", "terminal", id);
        TerminalItem* const terminal = TerminalOf("terminal");
        if (terminal == nullptr) {
            QTest::qFail("no terminal", __FILE__, __LINE__);
            return nullptr;
        }
        if (!QTest::qWaitFor(
                [&] { return ScreenOf("terminal").contains(Greeting(id)); },
                TIMEOUT_MS)) {
            QTest::qFail(qPrintable(ScreenReport("terminal")), __FILE__,
                         __LINE__);
            return nullptr;
        }
        terminal->forceActiveFocus();
        if (!QTest::qWaitFor([&] { return terminal->hasActiveFocus(); },
                             TIMEOUT_MS)) {
            QTest::qFail("the terminal has no focus", __FILE__, __LINE__);
            return nullptr;
        }
        return terminal;
    }

    // The program read `bytes` (escaped as fake_tui shows them) as its last
    // input, `total` bytes in all.
    void ExpectInput(const QString& escaped, int total) {
        const QString line =
            QStringLiteral("input %1 total=%2").arg(escaped).arg(total);
        QTRY_VERIFY2_WITH_TIMEOUT(
            ScreenOf("terminal").contains(line),
            qPrintable(line + "\n" + ScreenReport("terminal")), TIMEOUT_MS);
    }

    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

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

    void ShiftArrowsReachTheProgramWithTheirModifier() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        if (OpenTerminal() == nullptr) {
            return;
        }
        int total = 0;
        const auto expect = [&](const QString& escaped, int bytes) {
            total += bytes;
            ExpectInput(escaped, total);
        };
#ifdef Q_OS_MACOS
        const Qt::KeyboardModifiers shiftArrow = Qt::ShiftModifier | PAD;
        const Qt::KeyboardModifiers shiftAlt =
            Qt::ShiftModifier | Qt::AltModifier | PAD;
#else
        const Qt::KeyboardModifiers shiftArrow = Qt::ShiftModifier;
        const Qt::KeyboardModifiers shiftAlt =
            Qt::ShiftModifier | Qt::AltModifier;
#endif
        Press(Qt::Key_Left, shiftArrow);
        expect("\\x1b[1;2D", 6);
        Press(Qt::Key_Right, shiftArrow);
        expect("\\x1b[1;2C", 6);
        Press(Qt::Key_Left, shiftAlt);
        expect("\\x1b[1;4D", 6);
        Press(Qt::Key_End, shiftArrow);
        expect("\\x1b[1;2F", 6);
    }

#ifdef Q_OS_MACOS
    // Ghostty's defaults of macOS: the keys are the commands of the plugin
    // `terminal`, and the program gets the same bytes in every keyboard mode.
    void TheTextEditingKeysOfMacOsSendTheCodesOfALineEditor() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        if (OpenTerminal() == nullptr) {
            return;
        }
        int total = 0;
        const auto expect = [&](const QString& escaped, int bytes) {
            total += bytes;
            ExpectInput(escaped, total);
        };
        Press(Qt::Key_Left, CMD | PAD);
        expect("\\x01", 1);
        Press(Qt::Key_Right, CMD | PAD);
        expect("\\x05", 1);
        Press(Qt::Key_Backspace, CMD);
        expect("\\x15", 1);
        Press(Qt::Key_Left, Qt::AltModifier | PAD);
        expect("\\x1bb", 2);
        Press(Qt::Key_Right, Qt::AltModifier | PAD);
        expect("\\x1bf", 2);
        // With Shift they are other keys: the program decides what they mean.
        Press(Qt::Key_Left, CMD | Qt::ShiftModifier | PAD);
        expect("\\x1b[1;10D", 7);
    }
#endif
};

QTEST_MAIN(TerminalEditKeysTest)
#include "terminal_edit_keys_test.moc"
