// The title bar of the main window on macOS (TitleBar, Main.qml) as a person
// meets it: the real window on the window server of the machine (the cocoa
// platform), the real roostd with the real Claude plugin behind a fake
// `claude`, as command_center_test has them, and the mouse of the system
// (gui_window.hpp): presses, drags and double clicks posted at points of the
// screen, which go through the window server and AppKit before Qt. What the
// window does is read from AppKit (its frame, zoomed, minimized, full screen,
// the title shown or not) and from the items of the window.
//
// A GUI test: CI runs it (ROOST_GUI_TESTS=1); anywhere else it is skipped,
// for it takes the screen and the mouse. With ROOST_TEST_SNAPSHOTS it leaves
// pictures of the window there.

#include <QDir>
#include <QGuiApplication>
#include <QQmlExtensionPlugin>
#include <QQmlListReference>
#include <QQuickItem>
#include <QTest>

#include <cmath>
#include <memory>
#include <optional>

#include "helpers/gui_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "roost/title_bar.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// Where the window is put before a case, its frame's top left: below the menu
// bar, with room on the screen to be dragged to the right and down.
const QPointF PLACE(100, 100);
// The distance of a drag.
const QPointF DRAG(60, 40);

bool Near(QPointF a, QPointF b) { return (a - b).manhattanLength() < 1.0; }

QString Describe(const QRectF& rect) {
    return QStringLiteral("%1,%2 %3x%4")
        .arg(rect.x())
        .arg(rect.y())
        .arg(rect.width())
        .arg(rect.height());
}

}  // namespace

class TitleBarGuiTest : public SessionsWindow {
    Q_OBJECT

private:
    // How a window goes into full screen and out of it: by the green button
    // (a click on it for our window, AppKit's toggleFullScreen: for the
    // control), by Qt's showFullScreen() and showNormal(), or out by the View
    // menu's Full Screen item, which calls showNormal() when it sees the
    // window in full screen (Main.qml).
    enum EWay { GreenButton, ShowFullScreen, ShowNormal, ViewMenu };

    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;
    std::unique_ptr<SystemMouse> Mouse_;

    QQuickItem* Field() {
        return Root()->findChild<QQuickItem*>("commandCenter");
    }

    // The top strip of the window: the field and the empty part round it.
    QQuickItem* Strip() { return Root()->findChild<QQuickItem*>("toolBar"); }

    NativeWindowState State() { return NativeStateOf(Window()); }

    QRectF Button(EWindowButton button) {
        return ScreenRectOf(Window(), button);
    }

    // The window of the shell, at PLACE, laid out, with the system's mouse.
    void Open() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Mouse_ = std::make_unique<SystemMouse>(Window());
        auto* const bar = Root()->findChild<TitleBar*>("titleBar");
        QVERIFY(bar != nullptr);
        connect(bar, &TitleBar::pressed, Mouse_.get(),
                [this] { Mouse_->NoteTaken(); });
        Window()->setFramePosition(PLACE.toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(Near(State().Frame.topLeft(), PLACE),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(State().Key, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Field()->isVisible() && Field()->width() > 0 &&
                                     !Button(EWindowButton::Zoom).isEmpty(),
                                 TIMEOUT_MS);
    }

    // Why the field is not where the title bar's text would be: in the row of
    // the traffic lights, after them, in the middle of the window; empty when
    // it is there.
    QString FieldOutOfTheRow() {
        const QRectF zoom = Button(EWindowButton::Zoom);
        const QRectF field = ScreenRectOf(Field());
        const QRectF frame = State().Frame;
        if (zoom.isEmpty()) {
            return QStringLiteral("no zoom button");
        }
        if (!Field()->isVisible() || field.isEmpty()) {
            return QStringLiteral("no field");
        }
        const QString where = QStringLiteral(" (field %1, zoom button %2)")
                                  .arg(Describe(field), Describe(zoom));
        if (field.center().y() < zoom.top() ||
            field.center().y() > zoom.bottom()) {
            return QStringLiteral("the middle of the field is out of the row") +
                   where;
        }
        if (field.left() <= zoom.right()) {
            return QStringLiteral("the field is not right of the zoom button") +
                   where;
        }
        if (std::abs(field.center().x() - frame.center().x()) > 1.0) {
            return QStringLiteral("the field is not in the middle of window %1")
                       .arg(Describe(frame)) +
                   where;
        }
        return {};
    }

    // A point of the empty part of the strip: half way between the traffic
    // lights and the field, at the height of the strip's middle.
    QPointF EmptyStripPoint() {
        const QRectF strip = ScreenRectOf(Strip());
        const QRectF field = ScreenRectOf(Field());
        const QRectF zoom = Button(EWindowButton::Zoom);
        return {(std::max(strip.left(), zoom.right()) + field.left()) / 2,
                strip.center().y()};
    }

    // A picture for whoever reads the run: when the runner cannot take it,
    // that is a warning, not a failed case.
    void Screenshot(const QString& step) {
        if (!SaveScreenshot(Window(), step)) {
            qWarning("no picture of %s", qPrintable(step));
        }
    }

    // The frame of the window once it has stopped changing: the same twice,
    // a tenth of a second apart.
    QRectF SettledFrameOf(QWindow* window) {
        QRectF last = NativeStateOf(window).Frame;
        const bool settled = QTest::qWaitFor(
            [&] {
                QTest::qWait(100);
                const QRectF now = NativeStateOf(window).Frame;
                const bool same = now == last;
                last = now;
                return same;
            },
            TIMEOUT_MS);
        return settled ? last : QRectF();
    }

    // That there is room to zoom: a window as big as the screen lets would
    // not change by it, and the case would pass or fail for the wrong reason.
    void RequireRoomToZoom() {
        const NativeWindowState state = State();
        QVERIFY2(!state.Zoomed &&
                     state.Frame.width() < state.VisibleFrame.width() &&
                     state.Frame.height() < state.VisibleFrame.height(),
                 qPrintable(QStringLiteral("the window %1 is not smaller than "
                                           "the visible part of the screen %2")
                                .arg(Describe(state.Frame),
                                     Describe(state.VisibleFrame))));
    }

    // Whether the window stays at `frame` (its top left and size) for `ms`
    // milliseconds, as the window server has it; false at the first change.
    bool StaysAt(const QRectF& frame, int ms) {
        const std::int64_t number = State().Number;
        return !QTest::qWaitFor(
            [&] {
                const std::optional<QRectF> now = ServerFrameOf(number);
                return !now.has_value() ||
                       !Near(now->topLeft(), frame.topLeft()) ||
                       now->size() != frame.size();
            },
            ms);
    }

    // The item of the View menu of the bar, by its objectName.
    QQuickItem* ViewMenuItem(const QString& name) {
        auto* const loader = Root()->findChild<QObject*>("menuBarLoader");
        QObject* const bar = loader == nullptr
                                 ? nullptr
                                 : loader->property("item").value<QObject*>();
        if (bar == nullptr) {
            return nullptr;
        }
        const QQmlListReference menus(bar, "menus");
        for (qsizetype i = 0; i < menus.count(); ++i) {
            QObject* const menu = menus.at(i);
            if (menu->objectName() != "menu:View") {
                continue;
            }
            for (int item = 0; item < menu->property("count").toInt(); ++item) {
                QQuickItem* found = nullptr;
                QMetaObject::invokeMethod(menu, "itemAt",
                                          Q_RETURN_ARG(QQuickItem*, found),
                                          Q_ARG(int, item));
                if (found != nullptr && found->objectName() == name) {
                    return found;
                }
            }
        }
        return nullptr;
    }

private slots:
    void initTestCase() {
        qInfo("main display %s, may post events: %s",
              qPrintable(Describe(MainDisplay())),
              CanPostEvents() ? "yes" : "no");
        QVERIFY2(CanPostEvents(),
                 "this process may not post events: no Accessibility or "
                 "PostEvent for it in TCC");
    }

    void init() {
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }

    void cleanup() {
        if (QTest::currentTestFailed() && Mouse_ != nullptr) {
            Screenshot("failed");
        }
        Mouse_.reset();
        Teardown();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
    }

    // The strip is the title bar: the field sits in the row of the traffic
    // lights, after the zoom button, in the middle of the window, and the
    // system's text of the title is not drawn over it.
    void TheFieldIsInTheRowOfTheTrafficLights() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(FieldOutOfTheRow(), QString(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(State().TitleHidden, TIMEOUT_MS);
        QCOMPARE(Window()->title(), QString("roost"));
        Screenshot("row");
    }

    // A drag by the empty part of the strip moves the window by the distance
    // of the drag, and Qt sees no press of it.
    void ADragOnTheEmptyStripMovesTheWindow() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QRectF start = State().Frame;
        const QPointF from = EmptyStripPoint();
        QVERIFY(!Button(EWindowButton::Zoom).contains(from));
        QVERIFY(!ScreenRectOf(Field()).contains(from));
        const int seen = Mouse_->SeenByQt();
        QVERIFY(Mouse_->Drag(from, from + DRAG));
        QTRY_VERIFY2_WITH_TIMEOUT(
            Near(State().Frame.topLeft(), start.topLeft() + DRAG),
            qPrintable(QStringLiteral("from %1 to %2")
                           .arg(Describe(start), Describe(State().Frame))),
            TIMEOUT_MS);
        QCOMPARE(State().Frame.size(), start.size());
        QCOMPARE(Mouse_->SeenByQt(), seen);
        Screenshot("moved");
    }

    // A press on the field is the field's, not the title bar's: a drag from
    // it does not move the window, and the click opens the palette.
    void APressOnTheFieldDoesNotMoveTheWindowAndOpensThePalette() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QRectF start = State().Frame;
        const QRectF field = ScreenRectOf(Field());
        const QPointF from = field.center();
        const QPointF to = from + QPointF(40, 0);
        QVERIFY(field.contains(to));
        QVERIFY(Mouse_->Drag(from, to));
        // The palette opens at the release, after the moves of the drag.
        QTRY_VERIFY_WITH_TIMEOUT(ThePaletteIsOpen(), TIMEOUT_MS);
        // And the window stays where it was, not only at this moment.
        QVERIFY2(
            StaysAt(start, 500),
            qPrintable(QStringLiteral("from %1 to %2")
                           .arg(Describe(start), Describe(State().Frame))));
        QCOMPARE(Mouse_->Taken(), 0);
        Screenshot("palette");
    }

    void ADoubleClickOnTheEmptyStripDoesWhatSystemSettingsSay_data() {
        QTest::addColumn<QString>("action");
        QTest::newRow("zoom") << QStringLiteral("Maximize");
        QTest::newRow("minimize") << QStringLiteral("Minimize");
        QTest::newRow("none") << QStringLiteral("None");
    }

    // A double click on the empty part of the strip does what the setting
    // "Double-click a window's title bar to" says, set for this process;
    // with None, nothing: the window is not zoomed, minimized or moved.
    void ADoubleClickOnTheEmptyStripDoesWhatSystemSettingsSay() {
        QFETCH(QString, action);
        const ScopedDoubleClickAction setting(action);
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        RequireRoomToZoom();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QRectF start = State().Frame;
        QVERIFY(Mouse_->DoubleClick(EmptyStripPoint()));
        qInfo("presses taken by the title bar %d, seen by Qt %d",
              Mouse_->Taken(), Mouse_->SeenByQt());
        if (action == "None") {
            QVERIFY2(
                StaysAt(start, 500),
                qPrintable(QStringLiteral("from %1 to %2")
                               .arg(Describe(start), Describe(State().Frame))));
            QVERIFY(!State().Zoomed);
            QVERIFY(!State().Miniaturized);
        } else if (action == "Minimize") {
            QTRY_VERIFY_WITH_TIMEOUT(State().Miniaturized, TIMEOUT_MS);
            QVERIFY(!State().Zoomed);
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(State().Zoomed, TIMEOUT_MS);
            QVERIFY(!State().Miniaturized);
            Screenshot("zoomed");
        }
    }

    // Option and the green button zoom the window and back; the presses are
    // AppKit's, the title bar does not take them.
    void TheZoomButtonZooms() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        RequireRoomToZoom();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QRectF start = State().Frame;
        QVERIFY(Mouse_->Click(Button(EWindowButton::Zoom).center(),
                              Qt::AltModifier));
        QTRY_VERIFY_WITH_TIMEOUT(State().Zoomed, TIMEOUT_MS);
        QVERIFY(!State().FullScreen);
        Screenshot("zoomed");
        QVERIFY(Mouse_->Click(Button(EWindowButton::Zoom).center(),
                              Qt::AltModifier));
        QTRY_VERIFY_WITH_TIMEOUT(!State().Zoomed, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(State().Frame, start, TIMEOUT_MS);
        QCOMPARE(Mouse_->Taken(), 0);
    }

    void TheMinimizeButtonMinimizes() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Mouse_->Click(Button(EWindowButton::Minimize).center()));
        QTRY_VERIFY_WITH_TIMEOUT(State().Miniaturized, TIMEOUT_MS);
        QCOMPARE(Mouse_->Taken(), 0);
    }

    void TheCloseButtonCloses() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Mouse_->Click(Button(EWindowButton::Close).center()));
        QTRY_VERIFY_WITH_TIMEOUT(!Window()->isVisible(), TIMEOUT_MS);
        QVERIFY(!State().Visible);
        QCOMPARE(Mouse_->Taken(), 0);
    }

    // The title bar takes a press on the empty strip from Qt, so the palette
    // does not see a press outside it: the window closes it all the same.
    void AnOpenPaletteClosesOnAPressOnTheEmptyStrip() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(QMetaObject::invokeMethod(Root(), "openSessionSearch"));
        QTRY_VERIFY_WITH_TIMEOUT(ThePaletteIsOpen(), TIMEOUT_MS);
        const QPointF at = EmptyStripPoint();
        const auto* const card =
            ThePalette()->property("contentItem").value<QQuickItem*>();
        QVERIFY(card != nullptr);
        QVERIFY(!ScreenRectOf(card).contains(at));
        Screenshot("open");
        QVERIFY(Mouse_->Click(at));
        QTRY_VERIFY_WITH_TIMEOUT(!ThePaletteIsOpen(), TIMEOUT_MS);
    }

    // The green button takes the window to full screen: the field stays at
    // the top, in the middle, and no title is drawn; out of full screen the
    // field is in the row of the traffic lights again.
    void FullScreenKeepsTheFieldAndHidesTheTitle() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(FieldOutOfTheRow(), QString(), TIMEOUT_MS);
        QVERIFY(Mouse_->Click(Button(EWindowButton::Zoom).center()));
        QTRY_VERIFY_WITH_TIMEOUT(State().FullScreen, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Window()->visibility(), QWindow::FullScreen,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(State().Frame.size(), MainDisplay().size(),
                                  TIMEOUT_MS);
        const QRectF frame = State().Frame;
        QTRY_VERIFY_WITH_TIMEOUT(
            Field()->isVisible() &&
                ScreenRectOf(Strip()).top() >= frame.top() &&
                ScreenRectOf(Strip()).contains(ScreenRectOf(Field())) &&
                std::abs(ScreenRectOf(Field()).center().x() -
                         frame.center().x()) <= 1.0,
            TIMEOUT_MS);
        QVERIFY(State().TitleHidden);
        Screenshot("full-screen");

        ToggleFullScreen(Window());
        QTRY_VERIFY_WITH_TIMEOUT(!State().FullScreen, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Window()->visibility(), QWindow::Windowed,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(FieldOutOfTheRow(), QString(), TIMEOUT_MS);
        QVERIFY(State().TitleHidden);
        Screenshot("back");
    }

    void LeavingFullScreenGivesTheWindowBackAsAPlainWindowGetsIt_data() {
        QTest::addColumn<int>("enter");
        QTest::addColumn<int>("leave");
        QTest::newRow("green button") << int(GreenButton) << int(GreenButton);
        QTest::newRow("showNormal") << int(ShowFullScreen) << int(ShowNormal);
        QTest::newRow("green button, View menu")
            << int(GreenButton) << int(ViewMenu);
    }

    // Where AppKit puts a window after full screen is its own business (on the
    // macos-15 runner every window, ours or a plain QQuickWindow, comes back
    // at 0,25), so the frame is not asserted as an absolute: a plain window of
    // the same frame is taken in and out of full screen the same way, and ours
    // must come back where it came back. A title bar that moved or resized the
    // window would differ from it. Besides: the window is windowed again, the
    // size is as before, the title is hidden and the field is in the row of
    // the traffic lights.
    void LeavingFullScreenGivesTheWindowBackAsAPlainWindowGetsIt() {
        QFETCH(int, enter);
        QFETCH(int, leave);
        // Our window is taken the way a person takes it (the click, the
        // menu); the control, which has no title bar and no menu, by the
        // call each of them ends in. A request to leave is made once: a
        // window that left on the third would pass otherwise.
        const auto cycle = [this, enter, leave](QQuickWindow* window,
                                                bool ours) {
            const auto where = [window, ours] {
                const NativeWindowState state = NativeStateOf(window);
                return QStringLiteral(
                           "%1: frame %2, key %3, visible %4, full screen "
                           "%5, visibility %6, active %7")
                    .arg(ours ? "ours" : "plain", Describe(state.Frame))
                    .arg(state.Key)
                    .arg(state.Visible)
                    .arg(state.FullScreen)
                    .arg(int(window->visibility()))
                    .arg(window->isActive());
            };
            const FullScreenEvents events(window);
            qInfo("before: %s", qPrintable(where()));
            if (enter == ShowFullScreen) {
                window->showFullScreen();
            } else if (ours) {
                qInfo("click on the green button at %s",
                      qPrintable(Describe(Button(EWindowButton::Zoom))));
                QVERIFY(Mouse_->Click(Button(EWindowButton::Zoom).center()));
                qInfo("clicked");
            } else {
                ToggleFullScreen(window);
            }
            QTRY_VERIFY2_WITH_TIMEOUT(NativeStateOf(window).FullScreen,
                                      qPrintable(where()), TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(window->visibility(), QWindow::FullScreen,
                                      TIMEOUT_MS);
            // The full screen flag is set when the animation starts; a
            // request to leave during it is dropped. Wait for its end.
            QTRY_VERIFY2_WITH_TIMEOUT(events.Entered() == 1,
                                      qPrintable(where()), TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(NativeStateOf(window).Frame.size(),
                                      MainDisplay().size(), TIMEOUT_MS);
            if (leave == GreenButton) {
                ToggleFullScreen(window);
            } else if (leave == ViewMenu && ours) {
                QQuickItem* const item = ViewMenuItem("fullScreenMenuItem");
                QVERIFY(item != nullptr);
                // The text of the item with the tab and the invisible U+2060
                // that keeps Qt from giving it a role of the system.
                const auto shown = [item] {
                    return item->property("text")
                        .toString()
                        .section(u'\t', 0, 0)
                        .remove(QChar(0x2060));
                };
                QTRY_COMPARE_WITH_TIMEOUT(shown(), QString("Exit Full Screen"),
                                          TIMEOUT_MS);
                QVERIFY(QMetaObject::invokeMethod(item, "triggered"));
            } else {
                window->showNormal();
            }
            QTRY_VERIFY2_WITH_TIMEOUT(!NativeStateOf(window).FullScreen,
                                      qPrintable(where()), TIMEOUT_MS);
            QTRY_VERIFY2_WITH_TIMEOUT(events.Left() == 1, qPrintable(where()),
                                      TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(window->visibility(), QWindow::Windowed,
                                      TIMEOUT_MS);
        };

        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QRectF start = State().Frame;
        const QSize size = Window()->size();

        // Ours first: a click on the green button of a window whose neighbour
        // had been through full screen hung the runner's window server.
        cycle(Window(), true);
        if (QTest::currentTestFailed()) {
            return;
        }
        const QRectF oursBack = SettledFrameOf(Window());
        QCOMPARE(oursBack.size(), start.size());
        QCOMPARE(Window()->visibility(), QWindow::Windowed);
        QCOMPARE(Window()->size(), size);
        QTRY_VERIFY_WITH_TIMEOUT(State().TitleHidden, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(FieldOutOfTheRow(), QString(), TIMEOUT_MS);
        Screenshot("left-full-screen");

        // The control: a plain window of the same frame, as ours was placed.
        QRectF plainBack;
        {
            QQuickWindow plain;
            plain.resize(size);
            plain.show();
            plain.requestActivate();
            QTRY_VERIFY_WITH_TIMEOUT(NativeStateOf(&plain).Visible, TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(NativeStateOf(&plain).Key, TIMEOUT_MS);
            // Placed after it is shown, as ours is (Open).
            plain.setFramePosition(PLACE.toPoint());
            QTRY_VERIFY2_WITH_TIMEOUT(
                Near(NativeStateOf(&plain).Frame.topLeft(), start.topLeft()),
                qPrintable(Describe(NativeStateOf(&plain).Frame)), TIMEOUT_MS);
            // Its frame is taller than ours at the same content size (the
            // runner gave 656 and 628), so its size is compared with its own
            // before, and the top left with ours.
            const QSizeF plainSize = NativeStateOf(&plain).Frame.size();
            cycle(&plain, false);
            if (QTest::currentTestFailed()) {
                plain.close();
                return;
            }
            plainBack = SettledFrameOf(&plain);
            QCOMPARE(plainBack.size(), plainSize);
            plain.close();
        }
        if (QTest::currentTestFailed()) {
            return;
        }
        qInfo("frame before full screen %s; back: ours %s, plain window %s",
              qPrintable(Describe(start)), qPrintable(Describe(oursBack)),
              qPrintable(Describe(plainBack)));
        QVERIFY2(Near(oursBack.topLeft(), plainBack.topLeft()),
                 qPrintable(QStringLiteral("ours %1, plain window %2")
                                .arg(Describe(oursBack), Describe(plainBack))));
    }
};

ROOST_GUI_TEST_MAIN(TitleBarGuiTest)
#include "title_bar_gui_test.moc"
