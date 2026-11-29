// A focused TerminalItem in a real QQuickWindow on the offscreen platform: the
// paste key sends what the system clipboard holds, as the bytes the program
// expects. Text follows bracketed paste mode, copied files are their escaped
// paths, an image is the Ctrl+V key (a program that takes images reads the
// clipboard itself when it gets the key). The key events go through the window
// as the keyboard delivers them; the bytes are what leaves the item.

#include "core/vt_terminal.hpp"
#include "qml_api/terminal_item.hpp"
#include "terminal/qt_key_mapping.hpp"
#include "terminal/renderer.hpp"
#include "terminal/terminal_session.hpp"

#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMimeData>
#include <QProcess>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <memory>
#include <vector>

using roost::TerminalItem;
using roost::TerminalSession;

namespace {

constexpr quint16 COLUMNS = 20;
constexpr quint16 ROWS = 8;

std::shared_ptr<TerminalSession> NewSession() {
    auto session = TerminalSession::Create(COLUMNS, ROWS);
    if (!session) {
        qFatal("%s", qPrintable(session.error()));
    }
    return std::shared_ptr<TerminalSession>(std::move(*session));
}

void Write(TerminalSession& session, QByteArrayView bytes) {
    const auto lock = session.Lock();
    session.Write(lock, bytes);
}

// The modifiers Qt delivers for the paste key, written out per platform on
// purpose: Command+V on macOS (Qt names Command Control there), Ctrl+Shift+V
// elsewhere. Deriving them from the options under test would pass whatever
// they said.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers PASTE_MODIFIERS = Qt::ControlModifier;
constexpr Qt::KeyboardModifier CONTROL_KEY = Qt::MetaModifier;
#else
constexpr Qt::KeyboardModifiers PASTE_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
constexpr Qt::KeyboardModifier CONTROL_KEY = Qt::ControlModifier;
#endif

const QString KEPT = QStringLiteral("kept");
// The longest wait for a state that never comes in a passing run.
constexpr int TIMEOUT_MS = 10000;

}  // namespace

class TerminalItemPasteTest : public QObject {
    Q_OBJECT

private:
    void Show(std::shared_ptr<TerminalSession> session) {
        Session_ = std::move(session);
        Item_ = new TerminalItem(Window_.contentItem());
        Item_->setSession(Session_);
        const auto cell = roost::MeasureCell(Item_->font());
        Item_->setSize(QSizeF(COLUMNS * cell.Width, ROWS * cell.Height));
        Window_.resize(COLUMNS * cell.Width, ROWS * cell.Height);
        Window_.show();
        QVERIFY(QTest::qWaitForWindowExposed(&Window_));
        QVERIFY(QTest::qWaitForWindowActive(&Window_));
        Item_->forceActiveFocus();
        QVERIFY(QTest::qWaitFor([&] { return Item_->hasActiveFocus(); }));
    }

    // Delivered the way the window delivers a keyboard event to its focus item.
    bool Press(int key, Qt::KeyboardModifiers modifiers,
               const QString& text = {}) {
        QKeyEvent event(QEvent::KeyPress, key, modifiers, text);
        event.setAccepted(false);
        QCoreApplication::sendEvent(&Window_, &event);
        return event.isAccepted();
    }

    bool PressPaste() { return Press(Qt::Key_V, PASTE_MODIFIERS, "\x16"); }

    // What `printf '%s\n' <pasted>` prints in a real sh, one word a line.
    static QByteArray PrintedBySh(const QByteArray& pasted) {
        QProcess sh;
        // Run in an empty directory: an unescaped `*` would list its files.
        QTemporaryDir empty;
        if (!empty.isValid()) {
            return "no temporary directory";
        }
        sh.setWorkingDirectory(empty.path());
        sh.start("/bin/sh", {"-c", QStringLiteral("printf '%s\\n' ") +
                                       QString::fromUtf8(pasted)});
        if (!sh.waitForFinished(TIMEOUT_MS)) {
            return "sh did not finish";
        }
        return sh.readAllStandardOutput();
    }

    static QByteArray Last(const QSignalSpy& spy) {
        return spy.last().at(0).toByteArray();
    }

    // The clipboard holds these files, and the names as text, as Finder
    // leaves them.
    static void CopyFiles(const QList<QUrl>& urls, const QString& names) {
        auto* const data = new QMimeData;
        data->setUrls(urls);
        data->setText(names);
        QGuiApplication::clipboard()->setMimeData(data);
    }

private slots:
    void cleanup() {
        Window_.hide();
        delete Item_;
        Item_ = nullptr;
        Session_.reset();
        QGuiApplication::clipboard()->clear();
    }

    void ThePasteKeyPastesTheTextOfTheClipboard() {
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        QGuiApplication::clipboard()->setText("one\ntwo");

        // Off: the text, newlines as the Enter key sends them. The key is
        // taken, and nothing but the paste leaves.
        QVERIFY(PressPaste());
        QCOMPARE(input.count(), 1);
        QCOMPARE(Last(input), QByteArray("one\rtwo"));

        // On (CSI ? 2004 h): wrapped.
        Write(*Session_, "\x1b[?2004h");
        QVERIFY(PressPaste());
        QCOMPARE(input.count(), 2);
        QCOMPARE(Last(input), QByteArray("\x1b[200~one\ntwo\x1b[201~"));
    }

    // The release of the key is taken too: no second paste, no bytes.
    void TheReleaseOfThePasteKeyIsTakenAndSendsNothing() {
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        QGuiApplication::clipboard()->setText("text");
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_V, PASTE_MODIFIERS,
                          "\x16");
        release.setAccepted(false);
        QCoreApplication::sendEvent(&Window_, &release);
        QVERIFY(release.isAccepted());
        QCOMPARE(input.count(), 0);
    }

    // Plain Ctrl+V is the program's key, not a paste: on macOS Ctrl is not
    // Command, elsewhere Ctrl+Shift is the paste.
    void PlainControlVStaysTheKeyOfTheProgram() {
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        QGuiApplication::clipboard()->setText("text");
        QVERIFY(Press(Qt::Key_V, CONTROL_KEY, "\x16"));
        QCOMPARE(input.count(), 1);
        QCOMPARE(Last(input), QByteArray("\x16"));
    }

    void CopiedFilesPasteAsEscapedPathsNotAsTheirNames() {
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        CopyFiles({QUrl::fromLocalFile("/tmp/a b.png"),
                   QUrl::fromLocalFile("/tmp/it's (1).txt")},
                  "a b.png\nit's (1).txt");

        QVERIFY(PressPaste());
        QCOMPARE(input.count(), 1);
        QCOMPARE(Last(input),
                 QByteArray("/tmp/a\\ b.png /tmp/it\\'s\\ \\(1\\).txt"));
    }

    // A link copied from a page is text, not a file.
    void AUrlThatIsNotAFilePastesAsText() {
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        CopyFiles({QUrl("https://example.org/a b")}, "https://example.org/a b");

        QVERIFY(PressPaste());
        QCOMPARE(Last(input), QByteArray("https://example.org/a b"));
    }

    // An image is not text: the program gets the key Ctrl+V and reads the
    // clipboard itself (Claude Code, Codex).
    void AnImageInTheClipboardSendsControlV() {
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        QImage image(4, 4, QImage::Format_ARGB32);
        image.fill(Qt::red);
        QGuiApplication::clipboard()->setImage(image);

        QVERIFY(PressPaste());
        QCOMPARE(input.count(), 1);
        QCOMPARE(Last(input), QByteArray("\x16"));
    }

    // The key is encoded by the modes of the program, as the key itself is:
    // with the kitty protocol asked for, Ctrl+V is a sequence.
    void TheKeyOfAnImageFollowsTheKeyboardProtocol() {
        Show(NewSession());
        Write(*Session_, "\x1b[>1u");
        QSignalSpy input(Item_, &TerminalItem::input);
        QImage image(4, 4, QImage::Format_ARGB32);
        image.fill(Qt::red);
        QGuiApplication::clipboard()->setImage(image);

        QVERIFY(PressPaste());
        QCOMPARE(input.count(), 1);
        QCOMPARE(Last(input), QByteArray("\x1b[118;5u"));
    }

    // Text wins over an image that came with it (a cell copied from a
    // spreadsheet has both).
    void TextWinsOverAnImageThatComesWithIt() {
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        auto* const data = new QMimeData;
        data->setText("cell");
        QImage image(4, 4, QImage::Format_ARGB32);
        image.fill(Qt::red);
        data->setImageData(image);
        QGuiApplication::clipboard()->setMimeData(data);

        QVERIFY(PressPaste());
        QCOMPARE(input.count(), 1);
        QCOMPARE(Last(input), QByteArray("cell"));
    }

    // Nothing to paste: the key is still taken, and the program gets nothing.
    void AnEmptyClipboardSendsNothing() {
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        QGuiApplication::clipboard()->clear();
        QVERIFY(PressPaste());
        QCOMPARE(input.count(), 0);

        // Bytes that are neither text nor an image.
        auto* const data = new QMimeData;
        data->setData("application/x-roost-test", "bytes");
        QGuiApplication::clipboard()->setMimeData(data);
        QVERIFY(PressPaste());
        QCOMPARE(input.count(), 0);
    }

    // A held key sends repeats: one paste, as the table's key runs its
    // command once (KeyMatcher).
    void AHeldPasteKeyPastesOnce() {
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        QGuiApplication::clipboard()->setText("text");
        QVERIFY(PressPaste());
        QCOMPARE(input.count(), 1);
        for (int repeat = 0; repeat < 3; ++repeat) {
            QKeyEvent event(QEvent::KeyPress, Qt::Key_V, PASTE_MODIFIERS,
                            "\x16", true);
            event.setAccepted(false);
            QCoreApplication::sendEvent(&Window_, &event);
            QVERIFY(event.isAccepted());
        }
        QCOMPARE(input.count(), 1);
    }

    // A name that holds a control character is not pasted, with the other
    // files and the text that came with it: without bracketed paste LF is
    // Enter and the rest of the name would run, ETX is Ctrl+C.
    void AFileWithAControlCharacterInItsNamePastesNothing_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("lf") << QStringLiteral("/tmp/x\nreboot");
        QTest::newRow("cr") << QStringLiteral("/tmp/x\rreboot");
        QTest::newRow("etx") << QStringLiteral("/tmp/x\x03y");
        QTest::newRow("esc") << QStringLiteral("/tmp/x\x1b[201~y");
        QTest::newRow("tab") << QStringLiteral("/tmp/x\ty");
        QTest::newRow("del") << QStringLiteral("/tmp/x\x7fy");
    }

    void AFileWithAControlCharacterInItsNamePastesNothing() {
        QFETCH(QString, name);
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        for (const bool bracketed : {false, true}) {
            Write(*Session_, bracketed ? "\x1b[?2004h" : "\x1b[?2004l");
            CopyFiles({QUrl::fromLocalFile("/tmp/fine.txt"),
                       QUrl::fromLocalFile(name)},
                      "fine.txt\nx");
            QVERIFY(PressPaste());
            QCOMPARE(input.count(), 0);
        }
    }

    // What the shell reads back is the file name, one word, whatever it has:
    // the pasted bytes go through a real sh.
    void ThePastedPathIsOneWordForTheShell_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("plain") << QStringLiteral("/tmp/plain.txt");
        QTest::newRow("space") << QStringLiteral("/tmp/a b  c");
        QTest::newRow("dollar") << QStringLiteral("/tmp/$HOME ${PATH} $(id)");
        QTest::newRow("backquote") << QStringLiteral("/tmp/`id`");
        QTest::newRow("dquote") << QStringLiteral("/tmp/say \"hi\"");
        QTest::newRow("squote") << QStringLiteral("/tmp/it's");
        QTest::newRow("semicolon") << QStringLiteral("/tmp/a; reboot");
        QTest::newRow("ampersand") << QStringLiteral("/tmp/a & b && c");
        QTest::newRow("pipe") << QStringLiteral("/tmp/a | b || c");
        QTest::newRow("star") << QStringLiteral("/*");
        QTest::newRow("question") << QStringLiteral("/tm?/a?");
        QTest::newRow("bang") << QStringLiteral("/tmp/a!b !!");
        QTest::newRow("hash") << QStringLiteral("/tmp/a #b");
        QTest::newRow("brackets") << QStringLiteral("/tmp/[a] {b,c} (d) <e>");
        QTest::newRow("backslash") << QStringLiteral("/tmp/a\\b\\ c");
        QTest::newRow("tilde_inside") << QStringLiteral("/tmp/~root");
        // Not what a file URL gives (an absolute path), but what a relative
        // name does if it comes: `~` at the start is the home directory.
        QTest::newRow("tilde_start") << QStringLiteral("~root/x");
        QTest::newRow("tilde_alone") << QStringLiteral("~");
        QTest::newRow("unicode") << QStringLiteral("/tmp/файл ё.txt");
    }

    void ThePastedPathIsOneWordForTheShell() {
        QFETCH(QString, name);
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        CopyFiles({QUrl::fromLocalFile(name)}, "names");
        QVERIFY(PressPaste());
        QCOMPARE(input.count(), 1);
        // The macOS clipboard hands names back decomposed (NFD): the same
        // letters, so compare them composed.
        QCOMPARE(QString::fromUtf8(PrintedBySh(Last(input)))
                     .normalized(QString::NormalizationForm_C),
                 name.normalized(QString::NormalizationForm_C) + "\n");
    }

    void SeveralPastedPathsAreSeveralWordsForTheShell() {
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        CopyFiles(
            {QUrl::fromLocalFile("/tmp/a b"), QUrl::fromLocalFile("/tmp/$x;y")},
            "names");
        QVERIFY(PressPaste());
        QCOMPARE(PrintedBySh(Last(input)), QByteArray("/tmp/a b\n/tmp/$x;y\n"));
    }

    // The selection clipboard exists on X11 and Wayland only.
    void TheMiddleButtonPastesTheSelectionClipboard() {
        if (!QGuiApplication::clipboard()->supportsSelection()) {
            // The platform plugin `offscreen` (every CI job) and macOS have no
            // selection clipboard, so this case runs only on X11 and Wayland:
            // by a person on Linux. The case below runs the same button path
            // on a stand-in for the selection.
            QSKIP("this platform has no selection clipboard");
        }
        Show(NewSession());
        QSignalSpy input(Item_, &TerminalItem::input);
        QGuiApplication::clipboard()->setText(KEPT, QClipboard::Clipboard);
        QGuiApplication::clipboard()->setText("selected",
                                              QClipboard::Selection);
        QTest::mouseClick(&Window_, Qt::MiddleButton, {}, QPoint(5, 5));
        QCOMPARE(input.count(), 1);
        QCOMPARE(Last(input), QByteArray("selected"));
    }

    // The press of the middle button with Shift is the terminal's even when
    // the program tracks the mouse; the program never saw the press, so it
    // gets no motion of that button and no release either. Real mouse events;
    // the selection comes from a stand-in, as no CI platform has one.
    void AShiftMiddleClickUnderMouseTrackingPastesAndReportsNothingMore() {
        Show(NewSession());
        // Button-event tracking (drags are reported), SGR format.
        Write(*Session_, "\x1b[?1002h\x1b[?1006h");
        QMimeData selection;
        selection.setText("selected");
        Item_->setSelectionClipboardForTest(&selection);
        QSignalSpy input(Item_, &TerminalItem::input);
        const QPoint from(5, 5);

        QTest::mousePress(&Window_, Qt::MiddleButton, Qt::ShiftModifier, from);
        QCOMPARE(input.count(), 1);
        QCOMPARE(Last(input), QByteArray("selected"));
        QTest::mouseMove(&Window_, from + QPoint(12, 3));
        QTest::mouseRelease(&Window_, Qt::MiddleButton, Qt::ShiftModifier,
                            from + QPoint(12, 3));
        QCOMPARE(input.count(), 1);

        // Barrier: a plain click is reported, and is the next thing that
        // leaves; nothing of the middle button came before it.
        QTest::mouseClick(&Window_, Qt::LeftButton, {}, from);
        QCOMPARE(input.count(), 3);
        QCOMPARE(input.at(1).at(0).toByteArray(), QByteArray("\x1b[<0;1;1M"));
        QCOMPARE(input.at(2).at(0).toByteArray(), QByteArray("\x1b[<0;1;1m"));
    }

    // Without Shift the program tracks the mouse and owns the button: it gets
    // the press and the release, and nothing is pasted.
    void AMiddleClickUnderMouseTrackingBelongsToTheProgram() {
        Show(NewSession());
        Write(*Session_, "\x1b[?1000h\x1b[?1006h");
        QMimeData selection;
        selection.setText("selected");
        Item_->setSelectionClipboardForTest(&selection);
        QSignalSpy input(Item_, &TerminalItem::input);

        QTest::mouseClick(&Window_, Qt::MiddleButton, {}, QPoint(5, 5));
        QCOMPARE(input.count(), 2);
        QCOMPARE(input.at(0).at(0).toByteArray(), QByteArray("\x1b[<1;1;1M"));
        QCOMPARE(input.at(1).at(0).toByteArray(), QByteArray("\x1b[<1;1;1m"));
    }

private:
    QQuickWindow Window_;
    TerminalItem* Item_ = nullptr;
    std::shared_ptr<TerminalSession> Session_;
};

QTEST_MAIN(TerminalItemPasteTest)
#include "terminal_item_paste_test.moc"
