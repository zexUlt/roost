// A panel that an edit named to take the keyboard (LayoutView.focusInstance)
// waits while a popup that took the keyboard is open, and takes it when the
// popup closes: an edit made just before a dialog opened does not take the
// keyboard out of the dialog, where the keys of the table are blocked
// (menu_bar_gui_test saw Cmd+Alt+Z undo the layout under the bug report). In
// the real window against a real roostd.

#include <QDir>
#include <QQuickItem>
#include <QTest>
#include <QVariant>
#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"

using namespace roost;
using namespace roost::testing;

class LayoutPendingFocusTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

    // The window is up with the default layout, a list and a terminal, and
    // the keyboard in the list.
    void BootPair() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const list = SlotByInstance("list");
        QVERIFY(list != nullptr);
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), TIMEOUT_MS);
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

    void APanelWaitsForTheKeyboardWhileTheDialogIsOpen() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject* const dialog = Root()->findChild<QObject*>("bugReportDialog");
        QVERIFY(dialog != nullptr);
        QVERIFY(QMetaObject::invokeMethod(Root(), "reportBug"));
        QQuickItem* const field =
            dialog->findChild<QQuickItem*>("descriptionField");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            dialog->property("opened").toBool() && field->hasActiveFocus(),
            TIMEOUT_MS);

        // As an edit names the panel it made.
        QVERIFY(QMetaObject::invokeMethod(
            Root(), "focusInstance",
            Q_ARG(QVariant, QStringLiteral("terminal"))));
        WAIT_FOR_EFFECTS();
        QQuickItem* const terminal = SlotByInstance("terminal");
        QVERIFY(field != nullptr && field->hasActiveFocus());
        QVERIFY(terminal != nullptr && !terminal->hasActiveFocus());

        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            terminal != nullptr && terminal->hasActiveFocus(), TIMEOUT_MS);
    }
};

QTEST_MAIN(LayoutPendingFocusTest)
#include "layout_pending_focus_test.moc"
