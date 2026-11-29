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
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMimeData>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>
#include <QUrl>

#include <memory>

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

    // The selection clipboard exists on X11 and Wayland only.
    void TheMiddleButtonPastesTheSelectionClipboard() {
        if (!QGuiApplication::clipboard()->supportsSelection()) {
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

private:
    QQuickWindow Window_;
    TerminalItem* Item_ = nullptr;
    std::shared_ptr<TerminalSession> Session_;
};

QTEST_MAIN(TerminalItemPasteTest)
#include "terminal_item_paste_test.moc"
