// What shows at the edges of the window, against the light design
// (design.md §18): the cards lie flush up to the edges of the window, and the
// row of the menu bar takes no room where Qt makes the menu bar native. In the
// real window against a real roostd. With ROOST_TEST_SNAPSHOTS set to a
// directory, the window is saved there as a picture.

#include <QDir>
#include <QTest>
#include <optional>

#include "core/theme_source.hpp"
#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"

using namespace roost;
using namespace roost::testing;

class WindowEdgesTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

    // The window as the user sees it, with the colour of the window under the
    // items: grabWindow. The content item's picture (grabToImage) has no
    // clear colour: where no item paints it is black. grabWindow distorts the
    // terminal offscreen, but the pixels read here (the gap, the margin, a card
    // without a terminal) are plain colours.
    QImage Picture() {
        QImage picture = Window()->grabWindow();
        if (picture.isNull()) {
            qFatal("grabWindow gave no image");
        }
        return picture.convertToFormat(QImage::Format_ARGB32);
    }

    // The colour of a token of the default theme.
    static QColor Token(const char* name) {
        return QColor(ResolveTheme({}).Tokens.value(name).toString());
    }

    QQuickItem* Child(const char* name) {
        return Root()->findChild<QQuickItem*>(name);
    }

    // The window is up with the default layout, a list and a terminal.
    void BootPair() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
    }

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

    // The cards lie flush: the handle of the split is the one line between
    // them, in the theme colour `divider`, and the cards reach the edges of the
    // window: no margin, no canvas.
    void TheCardsAreFlushAndTheDividerIsTheLine() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* handle = Child("splitHandle");
        QVERIFY(handle != nullptr);
        QVERIFY(handle->width() > 0);
        QQuickItem* list = PanelByInstance("list");
        QVERIFY(list != nullptr);

        const QImage picture = Picture();
        const QColor canvas = Token("canvas");
        const QColor surface = Token("surface");
        QVERIFY(canvas != surface);
        const QPointF gap =
            handle->mapToScene(QPointF(0, handle->height() / 2));
        QCOMPARE(handle->width(), 1.0);
        QCOMPARE(picture.pixelColor(gap.toPoint()).rgba(),
                 Token("divider").rgba());
        QVERIFY(Token("divider") != Token("line"));
        // The layout has no margin: it reaches both side edges of the
        // window, and the outermost pixels belong to the cards (the ring
        // of the focused one, the surface, a terminal), not to the canvas.
        QQuickItem* view = Child("layoutView");
        QVERIFY(view != nullptr);
        const QRectF viewRect = view->mapRectToScene(view->boundingRect());
        QCOMPARE(viewRect.left(), 0.0);
        QCOMPARE(viewRect.right(), static_cast<qreal>(picture.width()));
        const int midY = qRound(viewRect.center().y());
        QVERIFY(picture.pixelColor(0, midY) != canvas);
        QVERIFY(picture.pixelColor(picture.width() - 1, midY) != canvas);
        QVERIFY(picture.pixelColor(picture.width() / 4,
                                   qRound(viewRect.bottom()) - 1) != canvas);
        // A pixel inside the card of the list, away from its text: a corner
        // of the card.
        const QPointF inside = list->mapToScene(QPointF(8, list->height() - 8));
        QCOMPARE(picture.pixelColor(inside.toPoint()).rgba(), surface.rgba());

        const QString directory = qEnvironmentVariable("ROOST_TEST_SNAPSHOTS");
        if (!directory.isEmpty()) {
            QVERIFY(QDir().mkpath(directory));
            QVERIFY(picture.save(QDir(directory).filePath("gap-canvas.png")));
        }
    }

    // The ring of the focused card lies inside the card, on its edge pixels;
    // it does not reach the divider or the neighbour: the divider is still
    // `divider`, the pixel right of it the surface of the neighbour card.
    void TheFocusRingLiesInsideTheFocusedCard() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* slot = SlotByInstance("list");
        QVERIFY(slot != nullptr);
        slot->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(slot->hasActiveFocus(), TIMEOUT_MS);
        QQuickItem* card = slot;
        while (card != nullptr && card->objectName() != "panelCard") {
            card = card->parentItem();
        }
        QVERIFY(card != nullptr);
        QQuickItem* ring = card->findChild<QQuickItem*>("panelCardRing");
        QVERIFY(ring != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(ring->isVisible(), TIMEOUT_MS);
        QQuickItem* handle = Child("splitHandle");
        QVERIFY(handle != nullptr);

        const QRectF cardRect = card->mapRectToScene(card->boundingRect());
        const QRectF ringRect = ring->mapRectToScene(ring->boundingRect());
        QVERIFY(cardRect.contains(ringRect));

        // After a frame with the ring in it.
        QSignalSpy swapped(Window(), &QQuickWindow::frameSwapped);
        Window()->update();
        QVERIFY(swapped.wait(TIMEOUT_MS));
        const QImage picture = Picture();
        const QColor focus = Token("focus");
        const QPointF divider = handle->mapToScene(QPointF(0, 40));
        const int right = qRound(cardRect.right());
        QCOMPARE(qRound(divider.x()), right);
        QCOMPARE(picture.pixelColor(right - 1, qRound(divider.y())).rgba(),
                 focus.rgba());
        QCOMPARE(picture.pixelColor(right, qRound(divider.y())).rgba(),
                 Token("divider").rgba());
        QCOMPARE(picture.pixelColor(right + 1, qRound(divider.y())).rgba(),
                 Token("surface").rgba());
    }

    // macOS: a MenuBar that Qt makes native has the height 0
    // (QQuickMenuBarPrivate::createNativeMenuBar), and the row of the layout
    // is 0 then: the panels start right under the title bar. The native bar
    // cannot be had offscreen (no QPlatformMenuBar), so the case sets the
    // height as Qt does and asks the loader to decide again. Elsewhere there
    // is no menu bar, and the layout starts right under the toolbar.
    void TheMenuBarRowTakesNoRoomWhereTheMenuIsNative() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* loader = Child("menuBarLoader");
        QQuickItem* layoutView = Child("layoutView");
        QQuickItem* toolBar = Child("toolBar");
        QVERIFY(loader != nullptr);
        QVERIFY(layoutView != nullptr);
        QVERIFY(toolBar != nullptr);
#ifdef Q_OS_MACOS
        QVERIFY(loader->isVisible());
        auto* bar = loader->property("item").value<QQuickItem*>();
        QVERIFY(bar != nullptr);
        // Offscreen the bar is in the window, above the panels: not native.
        QVERIFY(!loader->property("nativeBar").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(loader->height() > 0, TIMEOUT_MS);
        const qreal row = loader->height();
        const qreal top = layoutView->y();
        QCOMPARE(row, bar->implicitHeight());

        bar->setHeight(0);
        QVERIFY(QMetaObject::invokeMethod(loader, "detectNative"));
        QVERIFY(loader->property("nativeBar").toBool());
        QTRY_COMPARE_WITH_TIMEOUT(loader->height(), 0.0, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(layoutView->y(), top - row, TIMEOUT_MS);
        // Flush: no row and no margin between the toolbar and the layout.
        QCOMPARE(layoutView->x(), 0.0);
        QCOMPARE(layoutView->y(), toolBar->y() + toolBar->height());
#else
        QVERIFY(!loader->isVisible());
        QCOMPARE(loader->height(), 0.0);
        // No row takes room above the toolbar: it is the first item of the
        // window, and the layout lies flush under it and to the left edge (the
        // banner is hidden when connected).
        QCOMPARE(toolBar->y(), 0.0);
        QCOMPARE(layoutView->x(), 0.0);
        QCOMPARE(layoutView->y(), toolBar->y() + toolBar->height());
#endif
    }

    // The row of an in-window bar follows the bar: a larger interface font
    // makes the bar taller, and the row grows with it (it once kept the first
    // height of the item). Only macOS has the loader.
    void TheMenuBarRowFollowsTheHeightOfTheBar() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
#ifdef Q_OS_MACOS
        QQuickItem* loader = Child("menuBarLoader");
        QQuickItem* layoutView = Child("layoutView");
        QVERIFY(loader != nullptr);
        QVERIFY(layoutView != nullptr);
        auto* bar = loader->property("item").value<QQuickItem*>();
        QVERIFY(bar != nullptr);
        QVERIFY(!loader->property("nativeBar").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(loader->height() > 0, TIMEOUT_MS);
        const qreal row = loader->height();
        const qreal top = layoutView->y();

        QFont font = bar->property("font").value<QFont>();
        font.setPixelSize(font.pixelSize() > 0 ? font.pixelSize() * 3 : 48);
        bar->setProperty("font", font);
        QTRY_VERIFY_WITH_TIMEOUT(bar->implicitHeight() > row, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(loader->height(), bar->implicitHeight(),
                                  TIMEOUT_MS);
        QCOMPARE(bar->height(), bar->implicitHeight());
        QTRY_COMPARE_WITH_TIMEOUT(layoutView->y(), top + loader->height() - row,
                                  TIMEOUT_MS);
#else
        QSKIP("The menu bar row is only on macOS");
#endif
    }
};

QTEST_MAIN(WindowEdgesTest)
#include "window_edges_test.moc"
