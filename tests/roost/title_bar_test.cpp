// What TitleBar decides about a press in the top strip (the empty part, a
// control, a traffic light, outside), as pure geometry and on real items of an
// offscreen window; and that it does nothing under a Qt platform but cocoa:
// no title bar to hide, no traffic lights to find, no press taken.

#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>

#include "roost/title_bar.hpp"

using namespace roost;

namespace {

// An item that counts the presses it gets.
class Counting : public QQuickItem {
public:
    int Presses = 0;

protected:
    void mousePressEvent(QMouseEvent* event) override {
        ++Presses;
        event->accept();
    }
};

}  // namespace

class TitleBarTest : public QObject {
    Q_OBJECT

private slots:
    // The strip 400x40 at the top, a field and a button in it, the traffic
    // lights over its left end.
    void TheEmptyPartIsTheStripLessTheControlsAndTheTrafficLights() {
        const QRectF strip(0, 0, 400, 40);
        const QList<QRectF> controls{QRectF(150, 8, 100, 24),
                                     QRectF(350, 8, 40, 24)};
        const QList<QRectF> lights{QRectF(10, 12, 14, 16),
                                   QRectF(30, 12, 14, 16)};
        const auto part = [&](double x, double y) {
            return StripPartAt(strip, controls, lights, QPointF(x, y));
        };
        QCOMPARE(part(100, 20), StripPart::Empty);
        QCOMPARE(part(300, 5), StripPart::Empty);
        QCOMPARE(part(200, 20), StripPart::Control);
        QCOMPARE(part(360, 20), StripPart::Control);
        QCOMPARE(part(15, 20), StripPart::WindowButton);
        QCOMPARE(part(35, 20), StripPart::WindowButton);
        // Between the traffic lights and past the last one the bar is empty.
        QCOMPARE(part(26, 20), StripPart::Empty);
        QCOMPARE(part(60, 20), StripPart::Empty);
        QCOMPARE(part(200, 50), StripPart::Outside);
        QCOMPARE(part(-1, 20), StripPart::Outside);
        // A window button over a control is the window's.
        QCOMPARE(StripPartAt(strip, {QRectF(0, 0, 100, 40)}, lights,
                             QPointF(15, 20)),
                 StripPart::WindowButton);
    }

    // The same on items: the rectangles are those of the scene, a control
    // that is not visible takes nothing, and a strip that is not visible is
    // not the bar.
    void TheItemsOfTheStripAreThoseOfTheScene() {
        QQuickWindow window;
        window.resize(400, 200);
        Counting strip;
        strip.setParentItem(window.contentItem());
        strip.setPosition(QPointF(0, 20));
        strip.setSize(QSizeF(400, 40));
        QQuickItem field;
        field.setParentItem(&strip);
        field.setPosition(QPointF(150, 8));
        field.setSize(QSizeF(100, 24));

        TitleBar bar;
        bar.setStrip(&strip);
        bar.setControls({&field});
        QCOMPARE(bar.strip(), &strip);
        QCOMPARE(bar.controls(), QList<QQuickItem*>{&field});
        QCOMPARE(bar.PartAt(QPointF(50, 40), {}), StripPart::Empty);
        QCOMPARE(bar.PartAt(QPointF(200, 40), {}), StripPart::Control);
        QCOMPARE(bar.PartAt(QPointF(200, 10), {}), StripPart::Outside);
        QCOMPARE(bar.PartAt(QPointF(50, 40), {QRectF(40, 30, 20, 20)}),
                 StripPart::WindowButton);
        field.setVisible(false);
        QCOMPARE(bar.PartAt(QPointF(200, 40), {}), StripPart::Empty);
        strip.setVisible(false);
        QCOMPARE(bar.PartAt(QPointF(50, 40), {}), StripPart::Outside);
        strip.setVisible(true);
        bar.setStrip(nullptr);
        QCOMPARE(bar.PartAt(QPointF(50, 40), {}), StripPart::Outside);
    }

    // Offscreen is not cocoa: nothing of the native window is touched, the
    // traffic lights are not found, and a press on the empty part goes to Qt
    // as any other.
    void OffCocoaItDoesNothing() {
        QQuickWindow window;
        window.resize(400, 200);
        window.setTitle("roost");
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        Counting strip;
        strip.setParentItem(window.contentItem());
        strip.setSize(QSizeF(400, 40));
        strip.setAcceptedMouseButtons(Qt::LeftButton);

        TitleBar bar;
        QSignalSpy pressed(&bar, &TitleBar::pressed);
        bar.setStrip(&strip);
        bar.setControls({});
        bar.hideTitle(&window);
        bar.hideTitle(nullptr);
        QCOMPARE(bar.buttonsRight(&window), 0.0);
        QCOMPARE(bar.buttonsRight(nullptr), 0.0);
        QCOMPARE(window.title(), QString("roost"));
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier,
                          QPoint(100, 20));
        QCOMPARE(strip.Presses, 1);
        QCOMPARE(pressed.count(), 0);
        bar.setStrip(nullptr);
    }
};

QTEST_MAIN(TitleBarTest)
#include "title_bar_test.moc"
