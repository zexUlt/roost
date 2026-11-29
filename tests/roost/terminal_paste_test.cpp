// The paste key of the terminal panel in the shell's window, on the path a
// user's key takes: QTest::keyClick on the window, the entry of the table of
// the plugin `shell` (through the real roostd and `keymap.get`), the command
// terminal.paste that the panel registers, and the clipboard of the system.
// What reaches the program is read on the screen of the fake TUI, which shows
// the bytes of its last input and their total (tests/helpers/fake_tui.cpp).
// The window, the daemon and the fake `claude` are helpers/sessions_window.hpp.
// HOME, ROOST_SOCKET and ROOST_CONFIG are temporary.

#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QMimeData>
#include <QQmlExtensionPlugin>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTest>
#include <QUrl>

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

// The key of terminal.paste as the manifest of `shell` has it: Ctrl+Shift+V,
// Cmd+V on macOS (Qt's Control is Command there).
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers PASTE_MODIFIERS = Qt::ControlModifier;
#else
constexpr Qt::KeyboardModifiers PASTE_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
#endif

// What row 5 of the fake TUI shows once `bytes` have arrived, whatever the
// split into reads: the last read is the end of the bytes. Characters the
// TUI shows as \xNN are written so.
QRegularExpression Typed(const QByteArray& bytes) {
    QStringList shown;
    for (const char c : bytes) {
        const auto byte = static_cast<unsigned char>(c);
        shown.append(
            byte >= 0x20 && byte < 0x7f && c != '\\'
                ? QRegularExpression::escape(QString(QChar(c)))
                : QStringLiteral("\\\\x%1").arg(byte, 2, 16, QLatin1Char('0')));
    }
    QStringList tails;
    for (qsizetype from = 0; from < shown.size(); ++from) {
        tails.append(shown.mid(from).join(QString()));
    }
    return QRegularExpression(QStringLiteral("input (?:%1) total=%2(?!\\d)")
                                  .arg(tails.join(u'|'))
                                  .arg(bytes.size()));
}

}  // namespace

class TerminalPasteTest : public SessionsWindow {
    Q_OBJECT

private:
    // The first terminal open and past its start-up questions: what the TUI
    // reads from now on is the paste.
    void OpenTerminal() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenRow(0);
        QVERIFY(Terminal()->hasActiveFocus());
        Settle();
    }

    // A user keymap.json, there before the daemon starts.
    bool WriteKeymap(const QByteArray& json) {
        if (!QDir().mkpath(Dir_->filePath("config"))) {
            return false;
        }
        QSaveFile file(Dir_->filePath("config/keymap.json"));
        return file.open(QIODevice::WriteOnly) && file.write(json) >= 0 &&
               file.commit();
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
        QGuiApplication::clipboard()->clear();
    }

    // No 'e', 'q' or 'x' in the pasted bytes: fake_tui takes them for commands.
    void ThePasteKeyPastesTheTextOfTheClipboardIntoTheProgram() {
        OpenTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Api_->Commands().HasLocal("terminal.paste"));
        QGuiApplication::clipboard()->setText("world");
        Press(Qt::Key_V, PASTE_MODIFIERS);
        QTRY_VERIFY2_WITH_TIMEOUT(ScreenNow().contains(Typed("world")),
                                  qPrintable(ScreenNow().right(300)),
                                  TIMEOUT_MS);
    }

    // The table's path apart from the item's own fallback (IsPasteShortcut,
    // which is only the manifest's key): a key the user binds to
    // terminal.paste is no paste key to the item, so only the table, through
    // roostd and the command the panel registers, can paste on it.
    void AKeyBoundByTheUserToTerminalPasteArrivesThroughTheTable() {
        QVERIFY(WriteKeymap(
            R"([{"key": "Alt+Shift+J", "command": "terminal.paste", "when": "terminal.view"}])"));
        OpenTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        QGuiApplication::clipboard()->setText("world");
        Press(Qt::Key_J, Qt::AltModifier | Qt::ShiftModifier);
        QTRY_VERIFY2_WITH_TIMEOUT(ScreenNow().contains(Typed("world")),
                                  qPrintable(ScreenNow().right(300)),
                                  TIMEOUT_MS);
    }

    void TheCommandPastesToo() {
        OpenTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        QGuiApplication::clipboard()->setText("world");
        const QFuture<rpc::Result> done =
            Api_->Commands().Run("terminal.paste");
        QTRY_VERIFY_WITH_TIMEOUT(done.isFinished(), TIMEOUT_MS);
        QVERIFY(done.result());
        QTRY_VERIFY2_WITH_TIMEOUT(ScreenNow().contains(Typed("world")),
                                  qPrintable(ScreenNow().right(300)),
                                  TIMEOUT_MS);
    }

    void CopiedFilesArriveAsEscapedPaths() {
        OpenTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        auto* const data = new QMimeData;
        data->setUrls({QUrl::fromLocalFile("/o r/d.dat")});
        data->setText("d.dat");
        QGuiApplication::clipboard()->setMimeData(data);
        Press(Qt::Key_V, PASTE_MODIFIERS);
        QTRY_VERIFY2_WITH_TIMEOUT(ScreenNow().contains(Typed("/o\\ r/d.dat")),
                                  qPrintable(ScreenNow().right(300)),
                                  TIMEOUT_MS);
    }

    // The program that takes an image reads the clipboard when it gets Ctrl+V.
    void AnImageArrivesAsControlV() {
        OpenTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        QImage image(4, 4, QImage::Format_ARGB32);
        image.fill(Qt::red);
        QGuiApplication::clipboard()->setImage(image);
        Press(Qt::Key_V, PASTE_MODIFIERS);
        QTRY_VERIFY2_WITH_TIMEOUT(ScreenNow().contains(Typed("\x16")),
                                  qPrintable(ScreenNow().right(300)),
                                  TIMEOUT_MS);
    }

    // The barrier is the next paste: its total counts every byte before it.
    void AnEmptyClipboardArrivesAsNothing() {
        OpenTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        QGuiApplication::clipboard()->clear();
        Press(Qt::Key_V, PASTE_MODIFIERS);
        QGuiApplication::clipboard()->setText("world");
        Press(Qt::Key_V, PASTE_MODIFIERS);
        QTRY_VERIFY2_WITH_TIMEOUT(ScreenNow().contains(Typed("world")),
                                  qPrintable(ScreenNow().right(300)),
                                  TIMEOUT_MS);
    }
};

QTEST_MAIN(TerminalPasteTest)
#include "terminal_paste_test.moc"
