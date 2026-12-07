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
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QLoggingCategory>
#include <QQmlExtensionPlugin>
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

    void Screenshot(const QString& step) {
        QVERIFY2(SaveScreenshot(Window(), step),
                 qPrintable(QStringLiteral("no picture of %1").arg(step)));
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
        QVERIFY2(
            Near(State().Frame.topLeft(), start.topLeft()),
            qPrintable(QStringLiteral("from %1 to %2")
                           .arg(Describe(start), Describe(State().Frame))));
        QCOMPARE(Mouse_->Taken(), 0);
        Screenshot("palette");
    }

    void ADoubleClickOnTheEmptyStripDoesWhatSystemSettingsSay_data() {
        QTest::addColumn<QString>("action");
        QTest::newRow("zoom") << QStringLiteral("Maximize");
        QTest::newRow("minimize") << QStringLiteral("Minimize");
    }

    // A double click on the empty part of the strip does what the setting
    // "Double-click a window's title bar to" says, set for this process.
    void ADoubleClickOnTheEmptyStripDoesWhatSystemSettingsSay() {
        QFETCH(QString, action);
        const ScopedDoubleClickAction setting(action);
        QCOMPARE(ScopedDoubleClickAction::Current(), action);
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!State().Zoomed);
        QVERIFY(Mouse_->DoubleClick(EmptyStripPoint()));
        qInfo("presses taken by the title bar %d, seen by Qt %d",
              Mouse_->Taken(), Mouse_->SeenByQt());
        if (action == "Minimize") {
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
        const QRectF start = State().Frame;
        QVERIFY(!State().Zoomed);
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

    // Out of full screen the window is where it was before, as AppKit puts
    // it back.
    void LeavingFullScreenPutsTheWindowBack() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QRectF start = State().Frame;
        const QRect qtStart = Window()->geometry();
        QVERIFY(Mouse_->Click(Button(EWindowButton::Zoom).center()));
        QTRY_VERIFY_WITH_TIMEOUT(State().FullScreen, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Window()->visibility(), QWindow::FullScreen,
                                  TIMEOUT_MS);
        ToggleFullScreen(Window());
        QTRY_VERIFY_WITH_TIMEOUT(!State().FullScreen, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Window()->visibility(), QWindow::Windowed,
                                  TIMEOUT_MS);
        qInfo(
            "frame before full screen %s, after %s; Qt geometry before %s, "
            "after %s",
            qPrintable(Describe(start)), qPrintable(Describe(State().Frame)),
            qPrintable(Describe(qtStart)),
            qPrintable(Describe(Window()->geometry())));
        QTRY_COMPARE_WITH_TIMEOUT(State().Frame, start, TIMEOUT_MS);
    }

private:
    // PROBE, not for merge: the frames of a window through full screen and
    // out, logged each time they change.
    static void Watch(QWindow* window, const char* tag, int ms) {
        QString last;
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < ms) {
            const NativeWindowState s = NativeStateOf(window);
            const QString line =
                QStringLiteral("frame %1 qt %2 qtframe %3 fs %4 vis %5 mask %6")
                    .arg(Describe(s.Frame), Describe(window->geometry()),
                         Describe(window->frameGeometry()))
                    .arg(s.FullScreen)
                    .arg(int(window->visibility()))
                    .arg(s.StyleMask, 0, 16);
            if (line != last) {
                qInfo("PROBE %s +%lldms %s", tag, timer.elapsed(),
                      qPrintable(line));
                last = line;
            }
            QTest::qWait(10);
        }
    }

    void ProbeFullScreen(QQuickWindow* window, SystemMouse& mouse,
                         const QString& how) {
        const QByteArray tag = QTest::currentDataTag();
        window->setFramePosition(PLACE.toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(
            Near(NativeStateOf(window).Frame.topLeft(), PLACE), TIMEOUT_MS);
        window->requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(NativeStateOf(window).Key, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            !ScreenRectOf(window, EWindowButton::Zoom).isEmpty(), TIMEOUT_MS);
        const QRectF start = NativeStateOf(window).Frame;
        const QRect qtStart = window->geometry();
        Watch(window, (tag + " before").constData(), 300);
        QVERIFY(
            mouse.Click(ScreenRectOf(window, EWindowButton::Zoom).center()));
        QTRY_VERIFY_WITH_TIMEOUT(NativeStateOf(window).FullScreen, TIMEOUT_MS);
        Watch(window, (tag + " enter").constData(), 2000);
        QLoggingCategory::setFilterRules(
            QStringLiteral("qt.qpa.window.debug=true"));
        if (how == "toggle") {
            ToggleFullScreen(window);
        } else {
            window->showNormal();
        }
        Watch(window, (tag + " exit").constData(), 4000);
        QLoggingCategory::setFilterRules(
            QStringLiteral("qt.qpa.window.debug=false"));
        qInfo(
            "PROBE RESULT %s: frame before %s after %s; Qt geometry before "
            "%s after %s; full screen %d",
            tag.constData(), qPrintable(Describe(start)),
            qPrintable(Describe(NativeStateOf(window).Frame)),
            qPrintable(Describe(qtStart)),
            qPrintable(Describe(window->geometry())),
            int(NativeStateOf(window).FullScreen));
    }

private slots:
    void ProbeLeavingFullScreen_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QString>("how");
        for (const char* kind :
             {"shell", "plain", "expanded", "expanded+notitlebg",
              "expanded+notitlebg+hiddentitle"}) {
            for (const char* how : {"toggle", "showNormal"}) {
                QTest::addRow("%s/%s", kind, how) << kind << how;
            }
        }
    }

    void ProbeLeavingFullScreen() {
        QFETCH(QString, kind);
        QFETCH(QString, how);
        if (kind == "shell") {
            Open();
            if (QTest::currentTestFailed()) {
                return;
            }
            ProbeFullScreen(Window(), *Mouse_, how);
            return;
        }
        QQuickWindow window;
        Qt::WindowFlags flags = Qt::Window;
        if (kind.startsWith("expanded")) {
            flags |= Qt::ExpandedClientAreaHint;
        }
        if (kind.contains("notitlebg")) {
            flags |= Qt::NoTitleBarBackgroundHint;
        }
        window.setFlags(flags);
        window.setColor(Qt::darkGray);
        window.resize(960, 600);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        if (kind.contains("hiddentitle")) {
            const TitleBar bar;
            bar.hideTitle(&window);
        }
        SystemMouse mouse(&window);
        ProbeFullScreen(&window, mouse, how);
        window.hide();
    }
};

ROOST_GUI_TEST_MAIN(TitleBarGuiTest)
#include "title_bar_gui_test.moc"
