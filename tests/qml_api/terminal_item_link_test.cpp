// A focused TerminalItem in a real QQuickWindow on the offscreen platform:
// links. A left click with the link modifier (Qt::ControlModifier: Command on
// macOS, Control on Linux) on an OSC 8 hyperlink or on an http(s) URL in the
// text hands the URL to the opener, which here records it instead of starting
// a browser. A plain click selects; a modifier click is not reported to a
// program that tracks the mouse; only http, https and mailto open. Holding
// the modifier over a link sets `hoveredLink`, the pointing hand and the
// underline.

#include "qml_api/terminal_item.hpp"
#include "terminal/renderer.hpp"
#include "terminal/terminal_session.hpp"

#include <QImage>
#include <QList>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>
#include <QUrl>
#include <QWheelEvent>

#include <memory>

using roost::TerminalItem;
using roost::TerminalSession;

namespace {

constexpr quint16 COLUMNS = 40;
constexpr quint16 ROWS = 8;
constexpr int TIMEOUT_MS = 10000;
constexpr auto LINK_MODIFIER = Qt::ControlModifier;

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

// An OSC 8 hyperlink to `uri` over `text`.
QByteArray Hyperlink(const QByteArray& uri, const QByteArray& text) {
    return "\x1b]8;;" + uri + "\x1b\\" + text + "\x1b]8;;\x1b\\";
}

}  // namespace

class TerminalItemLinkTest : public QObject {
    Q_OBJECT

private:
    void Show(const QByteArray& output) {
        Session_ = NewSession();
        Write(*Session_, output);
        Item_ = new TerminalItem(Window_.contentItem());
        Item_->setSession(Session_);
        Item_->setUrlOpenerForTest([this](const QUrl& url) {
            Opened_.append(url);
            return true;
        });
        Cell_ = roost::MeasureCell(Item_->font());
        Item_->setSize(QSizeF(COLUMNS * Cell_.Width, ROWS * Cell_.Height));
        Window_.resize(COLUMNS * Cell_.Width, ROWS * Cell_.Height);
        QSignalSpy swapped(&Window_, &QQuickWindow::frameSwapped);
        Window_.show();
        QVERIFY(QTest::qWaitForWindowExposed(&Window_));
        QVERIFY(QTest::qWaitForWindowActive(&Window_));
        QVERIFY(swapped.count() > 0 || swapped.wait(TIMEOUT_MS));
        Item_->forceActiveFocus();
        QVERIFY(QTest::qWaitFor([&] { return Item_->hasActiveFocus(); }));
    }

    // The middle of a cell, in window coordinates.
    QPoint CellCenter(int column, int row) const {
        return {column * Cell_.Width + Cell_.Width / 2,
                row * Cell_.Height + Cell_.Height / 2};
    }

    void LinkClick(int column, int row) {
        QTest::mouseClick(&Window_, Qt::LeftButton, LINK_MODIFIER,
                          CellCenter(column, row));
    }

    // The pointer moves there with these modifiers held: a hover, since no
    // button is down.
    void Hover(int column, int row, Qt::KeyboardModifiers modifiers) {
        QTest::mouseEvent(QTest::MouseMove, &Window_, Qt::NoButton, modifiers,
                          CellCenter(column, row));
    }

    // One row of the window as drawn by the last frame.
    QImage RowImage(const QImage& window, int row) const {
        const auto ratio = window.devicePixelRatio();
        return window.copy(0, static_cast<int>(row * Cell_.Height * ratio),
                           window.width(),
                           static_cast<int>(Cell_.Height * ratio));
    }

private slots:
    void cleanup() {
        Window_.hide();
        delete Item_;
        Item_ = nullptr;
        Session_.reset();
        Opened_.clear();
    }

    void AModifierClickOnAHyperlinkOpensItsUri() {
        // The text shown is not the URI.
        Show("read " + Hyperlink("https://example.com/osc", "the docs") +
             " now");

        LinkClick(9, 0);
        QCOMPARE(Opened_, QList<QUrl>{QUrl("https://example.com/osc")});
        // The first cell of the link and the last.
        LinkClick(5, 0);
        LinkClick(12, 0);
        QCOMPARE(Opened_.size(), 3);
        QCOMPARE(Opened_.last(), QUrl("https://example.com/osc"));
    }

    void AModifierClickOnAPlainUrlOpensIt() {
        Show("PR: https://github.com/o/r/pull/1 ok");

        LinkClick(20, 0);
        QCOMPARE(Opened_, QList<QUrl>{QUrl("https://github.com/o/r/pull/1")});
    }

    void AModifierClickBesideAUrlOpensNothing() {
        Show("PR: https://example.com/a ok");
        QSignalSpy input(Item_, &TerminalItem::input);

        // On "PR:" and on the space after the URL.
        LinkClick(1, 0);
        LinkClick(25, 0);
        QVERIFY(Opened_.isEmpty());
        // And the click there is what it was: the start of a selection.
        QTest::mousePress(&Window_, Qt::LeftButton, LINK_MODIFIER,
                          CellCenter(0, 0));
        QTest::mouseMove(&Window_, CellCenter(2, 0));
        QTest::mouseRelease(&Window_, Qt::LeftButton, LINK_MODIFIER,
                            CellCenter(2, 0));
        QVERIFY(Item_->hasSelection());
        QCOMPARE(input.count(), 0);
    }

    void APlainClickOnALinkSelectsAndOpensNothing() {
        Show("PR: https://example.com/a " +
             Hyperlink("https://example.com/b", "bee"));

        QTest::mousePress(&Window_, Qt::LeftButton, {}, CellCenter(8, 0));
        QTest::mouseMove(&Window_, CellCenter(14, 0));
        QTest::mouseRelease(&Window_, Qt::LeftButton, {}, CellCenter(14, 0));
        QVERIFY(Item_->hasSelection());
        QTest::mouseClick(&Window_, Qt::LeftButton, {}, CellCenter(27, 0));
        QVERIFY(Opened_.isEmpty());
    }

    void AModifierClickOpensWhileTheProgramTracksTheMouseAndIsNotReported() {
        // Normal tracking, SGR format.
        Show("\x1b[?1000h\x1b[?1006h" +
             Hyperlink("https://example.com/b", "bee") +
             " https://example.com/a");
        QSignalSpy input(Item_, &TerminalItem::input);

        LinkClick(1, 0);
        LinkClick(10, 0);
        // A drag that starts on a link is not reported either.
        QTest::mousePress(&Window_, Qt::LeftButton, LINK_MODIFIER,
                          CellCenter(1, 0));
        QTest::mouseMove(&Window_, CellCenter(2, 0));
        QTest::mouseRelease(&Window_, Qt::LeftButton, LINK_MODIFIER,
                            CellCenter(2, 0));
        QCOMPARE(Opened_, (QList<QUrl>{QUrl("https://example.com/b"),
                                       QUrl("https://example.com/a"),
                                       QUrl("https://example.com/b")}));
        // The barrier: a plain click is the first thing the program gets.
        QTest::mouseClick(&Window_, Qt::LeftButton, {}, CellCenter(1, 0));
        QCOMPARE(input.count(), 2);
        QCOMPARE(input.at(0).at(0).toByteArray(), QByteArray("\x1b[<0;2;1M"));
        QCOMPARE(input.at(1).at(0).toByteArray(), QByteArray("\x1b[<0;2;1m"));
        QVERIFY(!Item_->hasSelection());
    }

    void AReleaseAwayFromTheLinkOpensNothing() {
        Show("https://example.com/a and https://example.com/c");

        QTest::mousePress(&Window_, Qt::LeftButton, LINK_MODIFIER,
                          CellCenter(3, 0));
        QTest::mouseMove(&Window_, CellCenter(23, 0));
        QTest::mouseRelease(&Window_, Qt::LeftButton, LINK_MODIFIER,
                            CellCenter(23, 0));
        QTest::mousePress(&Window_, Qt::LeftButton, LINK_MODIFIER,
                          CellCenter(3, 0));
        QTest::mouseRelease(&Window_, Qt::LeftButton, LINK_MODIFIER,
                            CellCenter(30, 0));
        // The barrier: a click on the same link opens it.
        LinkClick(3, 0);
        QCOMPARE(Opened_, QList<QUrl>{QUrl("https://example.com/a")});
    }

    void OnlyHttpHttpsAndMailtoOpen() {
        Show(Hyperlink("file:///etc/passwd", "passwd") + " " +
             Hyperlink("x-roost-test://run", "run") + " " +
             Hyperlink("mailto:someone@example.com", "mail"));
        QSignalSpy input(Item_, &TerminalItem::input);

        QTest::ignoreMessage(QtWarningMsg,
                             "a link with the scheme \"file\" was clicked; it "
                             "is ignored, only http, https and mailto links "
                             "open");
        LinkClick(2, 0);
        QTest::ignoreMessage(QtWarningMsg,
                             "a link with the scheme \"x-roost-test\" was "
                             "clicked; it is ignored, only http, https and "
                             "mailto links open");
        LinkClick(8, 0);
        QVERIFY(Opened_.isEmpty());
        // Ignored, not passed on: nothing to the program, nothing selected.
        QCOMPARE(input.count(), 0);
        QVERIFY(!Item_->hasSelection());

        LinkClick(12, 0);
        QCOMPARE(Opened_, QList<QUrl>{QUrl("mailto:someone@example.com")});
    }

    void PunctuationThatEndsTheSentenceIsNotPartOfTheUrl() {
        Show(
            "(https://a.example/x).\r\n"
            "https://a.example/f_(b), more\r\n"
            "end: https://a.example/y.\r\n"
            "https://a.example/z),.");

        LinkClick(5, 0);
        LinkClick(5, 1);
        LinkClick(10, 2);
        LinkClick(5, 3);
        QCOMPARE(Opened_, (QList<QUrl>{QUrl("https://a.example/x"),
                                       QUrl("https://a.example/f_(b)"),
                                       QUrl("https://a.example/y"),
                                       QUrl("https://a.example/z")}));
        // The punctuation itself is no link.
        LinkClick(21, 0);
        LinkClick(23, 1);
        QCOMPARE(Opened_.size(), 4);
    }

    void AUrlTheTerminalWrappedIsOneLink() {
        // The URL takes columns 3 to 48 on 40 columns: it goes on in the
        // second row.
        Show("go https://example.com/a/rather/long/wrapped/path end");
        const QUrl url("https://example.com/a/rather/long/wrapped/path");

        LinkClick(5, 1);
        LinkClick(10, 0);
        QCOMPARE(Opened_, (QList<QUrl>{url, url}));

        // Both rows of it are underlined, and nothing else. A hover without
        // the modifier first, so that the link is not shown before the
        // baseline is taken, whatever state the clicks left.
        Write(*Session_, "\r\n\r\nplain text");
        Hover(5, 1, {});
        QCOMPARE(Item_->hoveredLink(), QString());
        Item_->update();
        QSignalSpy first(&Window_, &QQuickWindow::frameSwapped);
        QVERIFY(first.wait(TIMEOUT_MS));
        const QImage before = Window_.grabWindow();
        QSignalSpy swapped(&Window_, &QQuickWindow::frameSwapped);
        // Another cell: the window drops a hover that does not move.
        Hover(6, 1, LINK_MODIFIER);
        QCOMPARE(Item_->hoveredLink(), url.toString());
        QVERIFY(swapped.wait(TIMEOUT_MS));
        const QImage after = Window_.grabWindow();
        QVERIFY(RowImage(after, 0) != RowImage(before, 0));
        QVERIFY(RowImage(after, 1) != RowImage(before, 1));
        QCOMPARE(RowImage(after, 3), RowImage(before, 3));
    }

    void TheWheelLooksForTheLinkAgain() {
        // 30 lines, line 26 a URL: the screen shows lines 22 to 29, the URL
        // on row 4.
        QByteArray output;
        for (int line = 0; line < 30; ++line) {
            output += line == 26 ? QByteArray("https://example.com/a")
                                 : "L" + QByteArray::number(line);
            if (line != 29) {
                output += "\r\n";
            }
        }
        Show(output);
        Hover(5, 4, LINK_MODIFIER);
        QCOMPARE(Item_->hoveredLink(), QStringLiteral("https://example.com/a"));

        // A notch up scrolls three rows: "L23" is under the pointer.
        QWheelEvent wheel(QPointF(CellCenter(5, 4)),
                          QPointF(Window_.mapToGlobal(CellCenter(5, 4))), {},
                          QPoint(0, 120), Qt::NoButton, LINK_MODIFIER,
                          Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&Window_, &wheel);
        QCOMPARE(Item_->hoveredLink(), QString());
        QCOMPARE(Item_->cursor().shape(), Qt::ArrowCursor);
    }

    void HoldingTheModifierOverALinkShowsIt() {
        Show("see " + Hyperlink("https://example.com/osc", "docs") +
             " and https://example.com/a");
        QSignalSpy changed(Item_, &TerminalItem::hoveredLinkChanged);

        // Without the modifier, nothing.
        Hover(5, 0, {});
        QCOMPARE(Item_->hoveredLink(), QString());
        QCOMPARE(Item_->cursor().shape(), Qt::ArrowCursor);

        // The modifier pressed with the pointer still: the hyperlink's URI,
        // not its text, is what the tooltip shows.
        QTest::keyPress(&Window_, Qt::Key_Control, LINK_MODIFIER);
        QCOMPARE(Item_->hoveredLink(),
                 QStringLiteral("https://example.com/osc"));
        QCOMPARE(Item_->cursor().shape(), Qt::PointingHandCursor);
        QCOMPARE(changed.count(), 1);

        // Along the link nothing changes; onto the URL it does.
        Hover(7, 0, LINK_MODIFIER);
        QCOMPARE(changed.count(), 1);
        Hover(16, 0, LINK_MODIFIER);
        QCOMPARE(Item_->hoveredLink(), QStringLiteral("https://example.com/a"));
        QCOMPARE(changed.count(), 2);

        // Off the link, and the modifier let go over one.
        Hover(10, 0, LINK_MODIFIER);
        QCOMPARE(Item_->hoveredLink(), QString());
        QCOMPARE(Item_->cursor().shape(), Qt::ArrowCursor);
        Hover(16, 0, LINK_MODIFIER);
        QCOMPARE(Item_->hoveredLink(), QStringLiteral("https://example.com/a"));
        QTest::keyRelease(&Window_, Qt::Key_Control, Qt::NoModifier);
        QCOMPARE(Item_->hoveredLink(), QString());
        QCOMPARE(Item_->cursor().shape(), Qt::ArrowCursor);
    }

private:
    QQuickWindow Window_;
    TerminalItem* Item_ = nullptr;
    roost::CellMetrics Cell_;
    std::shared_ptr<TerminalSession> Session_;
    QList<QUrl> Opened_;
};

QTEST_MAIN(TerminalItemLinkTest)
#include "terminal_item_link_test.moc"
