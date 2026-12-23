// The keys of a program's input line in the terminal panel, as real key events
// of the window: Shift+arrows reach the program as the xterm modifier
// sequences, and on macOS the text-editing keys of Ghostty (Cmd+Left,
// Cmd+Right, Cmd+Backspace, Alt+Left, Alt+Right) are the commands of the plugin
// `terminal` that send Ctrl+A, Ctrl+E, Ctrl+U, ESC b and ESC f. The window is
// the real one over the real roostd and fake_tui, which shows the last input it
// read (escaped) and how many bytes it has read in all; HOME, ROOST_SOCKET and
// ROOST_CONFIG are temporary.

#include <QDir>
#include <QFile>
#include <QQmlExtensionPlugin>
#include <QRegularExpression>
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

// The release of `k` under the flags 7 of the Kitty protocol, CSI 107 ; 1 : 3
// u, is 10 bytes; fake_tui ends a sequence at the colon and shows what is left
// of it as the last input.
const QString KITTY_RELEASE_OF_K = QStringLiteral("3u");
constexpr int KITTY_RELEASE_OF_K_BYTES = 10;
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
        // The program has read the answers to its queries: a key sent before
        // that may come to it in one read with them, and fake_tui takes `k`
        // only alone.
        if (!QTest::qWaitFor(
                [&] {
                    return ScreenOf("terminal").contains("answers da1=1 cpr=1");
                },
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

    // The program read `total` bytes in all, and what it read last is
    // `escaped` repeated: reads of held-key edits may come in one piece.
    void ExpectRepeated(const QString& escaped, int total) {
        const QRegularExpression line(
            QStringLiteral("input (?:%1)+ total=%2\\b")
                .arg(QRegularExpression::escape(escaped))
                .arg(total));
        QTRY_VERIFY2_WITH_TIMEOUT(
            line.match(ScreenOf("terminal")).hasMatch(),
            qPrintable(line.pattern() + "\n" + ScreenReport("terminal")),
            TIMEOUT_MS);
    }

    // The user's keymap.json, before the daemon starts.
    bool WriteKeymap(const QByteArray& json) {
        if (!QDir().mkpath(Dir_->filePath("config"))) {
            return false;
        }
        QFile file(Dir_->filePath("config/keymap.json"));
        return file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
               file.write(json) == json.size();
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

    // The program asked for the flags 7 of the Kitty keyboard protocol
    // (fake_tui does on `k`), under which the encoder writes these keys as
    // `CSI 1 ; <modifiers> : 1 <letter>`: the commands still send the same
    // bytes.
    void TheTextEditingKeysSendTheSameBytesUnderTheKittyProtocol() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        if (OpenTerminal() == nullptr) {
            return;
        }
        // The release of `k` comes after the program has the flags: it asked
        // for the event types, so the release is input too. A click would
        // send it at once, before or after the terminal took the flags, and
        // the bytes would come at either place of the later checks.
        QTest::keyPress(Window(), Qt::Key_K);
        QTRY_VERIFY2_WITH_TIMEOUT(ScreenOf("terminal").contains("kitty 7"),
                                  qPrintable(ScreenReport("terminal")),
                                  TIMEOUT_MS);
        QTest::keyRelease(Window(), Qt::Key_K);
        ExpectInput(KITTY_RELEASE_OF_K, KITTY_RELEASE_OF_K_BYTES);
        int total = KITTY_RELEASE_OF_K_BYTES;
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
    }

    // A key held down: the window gets the press and then its auto-repeats,
    // and each of them is one more edit for the program, as it was a repeated
    // arrow before the keys became commands.
    void AHeldEditKeyRepeatsTheEdit() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        if (OpenTerminal() == nullptr) {
            return;
        }
        constexpr int repeats = 4;
        const Qt::KeyboardModifiers altPad = Qt::AltModifier | PAD;
        QTest::keyPress(Window(), Qt::Key_Left, altPad);
        for (int i = 0; i < repeats; ++i) {
            PressRepeated(Qt::Key_Left, altPad, QString());
        }
        QTest::keyRelease(Window(), Qt::Key_Left, altPad);
        ExpectRepeated("\\x1bb", 2 * (1 + repeats));
        QTest::keyPress(Window(), Qt::Key_Backspace, CMD);
        for (int i = 0; i < repeats; ++i) {
            PressRepeated(Qt::Key_Backspace, CMD, QString());
        }
        QTest::keyRelease(Window(), Qt::Key_Backspace, CMD);
        ExpectRepeated("\\x15", 2 * (1 + repeats) + 1 + repeats);
    }

    // `command: null` with the `when` of the contribution drops the key: the
    // program gets what the encoder makes of Alt+Left, and the other keys of
    // the plugin stay.
    void AKeyDroppedInKeymapJsonReachesTheProgramAsTheEncoderMakesIt() {
        FailOnWarnings();
        QVERIFY(WriteKeymap(
            R"([{ "mac": "Alt+Left", "command": null, "when": "terminal.view" }])"));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        if (OpenTerminal() == nullptr) {
            return;
        }
        Press(Qt::Key_Left, Qt::AltModifier | PAD);
        ExpectInput("\\x1b[1;3D", 6);
        Press(Qt::Key_Right, Qt::AltModifier | PAD);
        ExpectInput("\\x1bf", 8);
    }
#endif
};

QTEST_MAIN(TerminalEditKeysTest)
#include "terminal_edit_keys_test.moc"
