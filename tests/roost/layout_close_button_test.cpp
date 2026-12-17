// The close button in the corner of a panel (design.md §6): it shows while the
// pointer is on the panel or the keyboard is in it, closes the panel as the
// item Close of the panel menu does, is off on the last panel, and takes no
// keyboard. In the real window against a real roostd.
//
// With ROOST_TEST_SNAPSHOTS set to a directory, a step saves a picture of the
// window there, for a person to look at.

#include <QDir>
#include <QQuickItem>
#include <QSignalSpy>
#include <QTest>
#include <QVariant>
#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"

using namespace roost;
using namespace roost::testing;

class LayoutCloseButtonTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

    static int Writes(const QSignalSpy& spy) {
        int count = 0;
        for (const auto& call : spy) {
            if (call.at(0).toString() == QLatin1String("layout")) {
                ++count;
            }
        }
        return count;
    }

    static QPoint Center(QQuickItem* item) {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
            .toPoint();
    }

    // The close button of the panel: a sibling of its slot in the card.
    QQuickItem* ButtonOf(const QString& instance) {
        QQuickItem* slot = SlotByInstance(instance);
        if (slot == nullptr) {
            return nullptr;
        }
        for (QQuickItem* item : slot->parentItem()->childItems()) {
            if (item->objectName() == QLatin1String("panelClose")) {
                return item;
            }
        }
        return nullptr;
    }

    // The pointer on the panel, and the button shown; false on a timeout.
    bool HoverOn(const QString& instance) {
        const auto ready = [&] {
            QQuickItem* slot = SlotByInstance(instance);
            return slot != nullptr && slot->isVisible() && slot->width() > 0 &&
                   slot->height() > 0;
        };
        if (!QTest::qWaitFor(ready, TIMEOUT_MS)) {
            return false;
        }
        // A move to where the pointer already is (the last case left it) is no
        // move: come from the corner of the slot.
        QTest::mouseMove(
            Window(),
            SlotByInstance(instance)->mapToScene(QPointF(2, 2)).toPoint());
        QTest::mouseMove(Window(), Center(SlotByInstance(instance)));
        const bool ok = QTest::qWaitFor(
            [&] {
                return ButtonOf(instance) != nullptr &&
                       ButtonOf(instance)->isVisible();
            },
            TIMEOUT_MS);
        return ok;
    }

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

    void TheButtonIsShownOnlyWhereThePointerOrTheKeyboardIs() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const list = SlotByInstance("list");
        QQuickItem* const terminal = SlotByInstance("terminal");
        QVERIFY(list != nullptr && terminal != nullptr);
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), TIMEOUT_MS);
        // The keyboard in the list shows its button, not the other one.
        QTRY_VERIFY_WITH_TIMEOUT(
            ButtonOf("list") != nullptr && ButtonOf("list")->isVisible(),
            TIMEOUT_MS);
        QVERIFY(ButtonOf("terminal") != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(!ButtonOf("terminal")->isVisible(),
                                 TIMEOUT_MS);
        // The pointer on the terminal shows its button too.
        QVERIFY(HoverOn("terminal"));
        QVERIFY(SaveSnapshot(Window(), "hover"));
    }

    void AClickClosesThePanelWithOneWrite() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HoverOn("terminal"));
        QQuickItem* const button = ButtonOf("terminal");
        QVERIFY(button->isEnabled());
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(button));
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal") == nullptr,
                                 TIMEOUT_MS);
        QVERIFY(SlotByInstance("list") != nullptr);
        QCOMPARE(Shell_->CurrentLayout().Root.Kind, ELayoutNodeKind::Leaf);
        QCOMPARE(Shell_->CurrentLayout().Root.Instance, QString("list"));
        QCOMPARE(Writes(spy), 1);
    }

    void OnTheLastPanelTheButtonIsOffAndAClickChangesNothing() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HoverOn("terminal"));
        QQuickItem* const first = ButtonOf("terminal");
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(first));
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal") == nullptr,
                                 TIMEOUT_MS);

        QVERIFY(HoverOn("list"));
        QQuickItem* const button = ButtonOf("list");
        QTRY_VERIFY_WITH_TIMEOUT(!button->isEnabled(), TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "last"));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(button));
        // The barrier: a later edit of the same queue is written once the
        // click, had it made an edit, would have been.
        const QVariantMap args{{"panel", LIST}};
        QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        QVERIFY(QMetaObject::invokeMethod(
            view, "edit", Q_ARG(QVariant, QStringLiteral("splitRight")),
            Q_ARG(QVariant, args), Q_ARG(QVariant, QStringLiteral("list"))));
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 2, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SlotCount(), 2, TIMEOUT_MS);
        QVERIFY(SlotByInstance("list") != nullptr);
    }

    void TheButtonTakesNoKeyboard() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const list = SlotByInstance("list");
        QVERIFY(list != nullptr);
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(HoverOn("terminal"));
        QQuickItem* const button = ButtonOf("terminal");
        QCOMPARE(button->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::NoFocus));
        QTest::mousePress(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(button));
        QTRY_VERIFY_WITH_TIMEOUT(button->property("down").toBool(), TIMEOUT_MS);
        QVERIFY(list->hasActiveFocus());
        QVERIFY(!button->hasActiveFocus());
        QTest::mouseRelease(Window(), Qt::LeftButton, Qt::NoModifier,
                            Center(button));
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal") == nullptr,
                                 TIMEOUT_MS);
    }
};

QTEST_MAIN(LayoutCloseButtonTest)
#include "layout_close_button_test.moc"
