// The "Report a Bug…" dialog in the window of the shell (Main.qml), offscreen:
// the toolbar button (the Help menu on macOS) opens it (Cmd+Shift+B is a key
// of the table: shell_commands_test), it takes a description and writes the zip
// into a temporary directory. Show and Open are never pressed. The logs and the
// settings are the ones of temporary directories (ROOST_SOCKET, ROOST_CONFIG);
// HOME and Downloads are not touched.

#include <QDir>
#include <QFile>
#include <QFontMetricsF>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#include "api/api.hpp"
#include "helpers/announcements.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "helpers/tab_focus_text_controls.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/theme.hpp"
#include "roost/controls_style.hpp"

using namespace roost;

namespace {
constexpr int TIMEOUT_MS = 10000;
}  // namespace

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

class BugReportDialogTest : public QObject {
    Q_OBJECT

private:
    // The item is read-only text that selects with the mouse and keyboard,
    // and selectAll() takes `expected`.
    static void ExpectSelectable(QQuickItem* item, const QString& expected) {
        QVERIFY(item->property("readOnly").toBool());
        QVERIFY(item->property("selectByMouse").toBool());
        QVERIFY(item->property("selectByKeyboard").toBool());
        QVERIFY(QMetaObject::invokeMethod(item, "selectAll"));
        QVERIFY2(item->property("selectedText").toString().contains(expected),
                 qPrintable(item->property("selectedText").toString()));
    }

    // The Repeater's delegates are children of the item, not of the QObject
    // tree findChild() walks.
    static QQuickItem* VisualChild(QQuickItem* parent, const QString& name) {
        for (QQuickItem* child : parent->childItems()) {
            if (child->objectName() == name) {
                return child;
            }
            if (QQuickItem* found = VisualChild(child, name)) {
                return found;
            }
        }
        return nullptr;
    }

    QObject* Dialog() {
        return Window_->findChild<QObject*>("bugReportDialog");
    }

    QTemporaryDir Dir_;
    std::unique_ptr<testing::ScopedEnv> Socket_;
    std::unique_ptr<testing::ScopedEnv> Config_;
    // The engine goes before the api it uses.
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    QQuickWindow* Window_ = nullptr;

private slots:
    // The style of the window, as main() selects it, before the first engine.
    void initTestCase() { roost::SelectControlsStyle(); }

    void init() {
        QVERIFY(Dir_.isValid());
        QVERIFY(QDir().mkpath(Dir_.filePath("run")));
        QVERIFY(QDir().mkpath(Dir_.filePath("config")));
        Socket_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_SOCKET", Dir_.filePath("run/roostd.sock").toUtf8());
        Config_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_CONFIG", Dir_.filePath("config").toUtf8());
        QFile log(Dir_.filePath("run/roostd.log"));
        QVERIFY(log.open(QIODevice::WriteOnly));
        log.write("roostd says hello\n");
        log.close();
        // An API without roostd: the menu item runs the command
        // shell.reportBug, whose handler the window registers with it.
        Api_ = std::make_unique<api::Api>();
        Engine_ = std::make_unique<QQmlApplicationEngine>();
        auto* singleton =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(singleton != nullptr);
        singleton->setApi(*Api_);
        Engine_->loadFromModule("Roost.Shell", "Main");
        QVERIFY(!Engine_->rootObjects().isEmpty());
        Window_ = qobject_cast<QQuickWindow*>(Engine_->rootObjects().first());
        QVERIFY(Window_ != nullptr);
        QVERIFY(QTest::qWaitForWindowExposed(Window_));
        QVERIFY(Dialog() != nullptr);
        QVERIFY(!Dialog()->property("visible").toBool());
    }

    void cleanup() {
        Engine_.reset();
        Api_.reset();
        Window_ = nullptr;
        Config_.reset();
        Socket_.reset();
    }

    // Linux: the toolbar button. macOS: no toolbar, the Help menu item.
    void TheToolbarOrTheHelpMenuOpensTheDialog() {
#ifdef Q_OS_MACOS
        auto* toolButton = Window_->findChild<QQuickItem*>("reportBugButton");
        QVERIFY(toolButton != nullptr);
        QVERIFY(!toolButton->isVisible());
        QObject* item = Engine_->rootObjects().first()->findChild<QObject*>(
            "reportBugMenuItem");
        QVERIFY(item != nullptr);
        QCOMPARE(item->property("text").toString(),
                 QString::fromUtf8("Report a Bug…"));
        QVERIFY(QMetaObject::invokeMethod(item, "triggered"));
        QTRY_VERIFY(Dialog()->property("visible").toBool());
#else
        auto* button = Window_->findChild<QQuickItem*>("reportBugButton");
        QVERIFY(button != nullptr);
        QCOMPARE(button->property("text").toString(),
                 QString::fromUtf8("Report a Bug…"));
        const QPoint center =
            button
                ->mapToScene(QPointF(button->width() / 2, button->height() / 2))
                .toPoint();
        QTest::mouseClick(Window_, Qt::LeftButton, Qt::NoModifier, center);
        QTRY_VERIFY(Dialog()->property("visible").toBool());
#endif
    }

    // The width of the dialog and the side padding of its text field are the
    // values of the table of design.md §18 (520, 12).
    void TheDialogAndTheFieldHaveTheSizesOfTheStyle() {
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        QCOMPARE(Dialog()->property("width").toInt(), 520);
        auto* field = Window_->findChild<QQuickItem*>("descriptionField");
        QVERIFY(field != nullptr);
        QCOMPARE(field->property("leftPadding").toInt(), 12);
        QCOMPARE(field->property("rightPadding").toInt(), 12);
    }

    // The description is named for assistive technology by the question above
    // it.
    void TheDescriptionIsNamedByItsLabel() {
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        auto* field = Window_->findChild<QQuickItem*>("descriptionField");
        QVERIFY(field != nullptr);
        QAccessibleInterface* accessible =
            QAccessible::queryAccessibleInterface(field);
        QVERIFY(accessible != nullptr);
        QCOMPARE(accessible->text(QAccessible::Name),
                 QString("What went wrong?"));
    }

    // The handle of the scroll bar of the description is a token (`textMuted`
    // through the palette of the window), not the `mid` of the default palette
    // of Fusion.
    void TheScrollBarHandleOfTheDescriptionIsAToken() {
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        auto* scroll = Window_->findChild<QQuickItem*>("descriptionScroll");
        QVERIFY(scroll != nullptr);
        QQuickItem* bar = nullptr;
        for (QQuickItem* child : scroll->childItems()) {
            if (QByteArray(child->metaObject()->className())
                    .contains("ScrollBar")) {
                bar = child;
            }
        }
        QVERIFY(bar != nullptr);
        auto* handle = bar->property("contentItem").value<QObject*>();
        QVERIFY(handle != nullptr);
        QCOMPARE(
            QQmlProperty(handle, "color").read().value<QColor>(),
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost")
                ->theme()
                ->textMuted());
    }

    // The texts of the dialog can be selected and copied: read-only text
    // with the mouse selection, not Labels.
    void TheShownTextsAreSelectable() {
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());

        QQuickItem* entry = nullptr;
        QTRY_VERIFY((entry = VisualChild(
                         Dialog()->property("contentItem").value<QQuickItem*>(),
                         "fileEntry")));
        ExpectSelectable(entry, entry->property("text").toString());

        Dialog()->setProperty("outputDirectory", Dir_.filePath("selectable"));
        QVERIFY(QMetaObject::invokeMethod(
            Window_->findChild<QObject*>("createButton"), "clicked"));
        QVERIFY(Dialog()->property("done").toBool());
        const QString zip = Dialog()
                                ->property("report")
                                .value<QObject*>()
                                ->property("zipPath")
                                .toString();
        QVERIFY(!zip.isEmpty());
        auto* saved = Window_->findChild<QQuickItem*>("zipPathText");
        QVERIFY(saved != nullptr);
        ExpectSelectable(saved, zip);
    }

    // Create hides when the zip is written. A press of the keyboard on it
    // leaves the keyboard on Close (the Cancel button in the done state), not
    // on the window (19-ux.md, "Фокус").
    void CreateByTheKeyboardLeavesTheKeyboardOnClose() {
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY_WITH_TIMEOUT(Dialog()->property("visible").toBool(),
                                 TIMEOUT_MS);
        Dialog()->setProperty("outputDirectory", Dir_.filePath("keyboard"));
        auto* create = Window_->findChild<QQuickItem*>("createButton");
        QVERIFY(create != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(create->isVisible() && create->isEnabled(),
                                 TIMEOUT_MS);
        create->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(create->hasActiveFocus(), TIMEOUT_MS);

        QTest::keyClick(Window_, Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(Dialog()->property("done").toBool(),
                                 TIMEOUT_MS);
        auto* close = Window_->findChild<QQuickItem*>("cancelButton");
        QVERIFY(close != nullptr);
        QCOMPARE(close->property("text").toString(), QString("Close"));
        QVERIFY(!create->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(Window_->activeFocusItem(), close,
                                  TIMEOUT_MS);
    }

    // At uiFontSize 26 the dialog keeps its buttons and its text inside its
    // card, and no text of it is cut: the dialog is as high as its content
    // (or as the window allows, and then it scrolls).
    void TheDialogAtAGreatFontKeepsItsContentInside() {
        auto* singleton =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        singleton->theme()->followFonts({{"uiFontSize", 26}});
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        auto* create = Window_->findChild<QQuickItem*>("createButton");
        auto* cancel = Window_->findChild<QQuickItem*>("cancelButton");
        QVERIFY(create != nullptr && cancel != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(create->isVisible() && create->width() > 0,
                                 TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window_, "font26"));
        const auto inside = [&](const QQuickItem* item) {
            const QRectF card(Dialog()->property("x").toDouble(),
                              Dialog()->property("y").toDouble(),
                              Dialog()->property("width").toDouble(),
                              Dialog()->property("height").toDouble());
            return card.contains(item->mapRectToScene(item->boundingRect()));
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (const QQuickItem* button : {create, cancel}) {
                    // The buttons are as high as their text.
                    const QFontMetricsF metrics(
                        button->property("font").value<QFont>());
                    if (button->height() < metrics.height() ||
                        !inside(button)) {
                        return false;
                    }
                }
                return true;
            }(),
            TIMEOUT_MS);
        QList<QQuickItem*> todo{Window_->contentItem()};
        while (!todo.isEmpty()) {
            const QQuickItem* item = todo.takeLast();
            todo.append(item->childItems());
            // The text of the dialog: what lies in its card.
            if (item->isVisible() && inside(item) &&
                item->metaObject()->indexOfProperty("truncated") >= 0) {
                QVERIFY2(!item->property("truncated").toBool(),
                         qPrintable(item->objectName() + ": " +
                                    item->property("text").toString()));
            }
        }
    }

    void TheDialogListsTheFilesAndWritesTheZip() {
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        // about.txt and description.txt are always there; the log is listed.
        const QVariantList files = Dialog()->property("fileList").toList();
        QCOMPARE(files.size(), 1);
        QVERIFY(files.first().toMap().value("text").toString().startsWith(
            "logs/roostd.log ("));

        const QString output = Dir_.filePath("out");
        Dialog()->setProperty("outputDirectory", output);
        const QString description =
            QString::fromUtf8("Не открывается сессия ✓");
        Dialog()->setProperty("description", description);
        QVERIFY(testing::SaveSnapshot(Window_, "form"));
        QVERIFY(QMetaObject::invokeMethod(
            Window_->findChild<QObject*>("createButton"), "clicked"));
        QVERIFY(Dialog()->property("done").toBool());

        auto* report = Dialog()->property("report").value<QObject*>();
        QVERIFY(report != nullptr);
        const QString zip = report->property("zipPath").toString();
        QVERIFY2(zip.startsWith(output + "/roost-bug-") && zip.endsWith(".zip"),
                 qPrintable(zip));
        QVERIFY(QFile::exists(zip));
        QCOMPARE(Window_->findChild<QQuickItem*>("zipPathText")
                     ->property("text")
                     .toString(),
                 "Saved: " + zip);
        QVERIFY(Window_->findChild<QQuickItem*>("showButton")->isVisible());
        QVERIFY(Window_->findChild<QQuickItem*>("issueButton")->isVisible());
        QVERIFY(testing::SaveSnapshot(Window_, "done"));

        const QString unzip = QStandardPaths::findExecutable("unzip");
        if (unzip.isEmpty()) {
            QSKIP(
                "unzip is not installed: the zip is written, its content is "
                "not checked");
        }
        QProcess process;
        process.start(unzip, {"-p", zip, "*/description.txt"});
        QVERIFY(process.waitForFinished(30000));
        QCOMPARE(QString::fromUtf8(process.readAllStandardOutput()),
                 description);
        process.start(unzip, {"-p", zip, "*/logs/roostd.log"});
        QVERIFY(process.waitForFinished(30000));
        QCOMPARE(process.readAllStandardOutput(),
                 QByteArray("roostd says hello\n"));
        process.start(unzip, {"-t", zip});
        QVERIFY(process.waitForFinished(30000));
        QCOMPARE(process.exitCode(), 0);
        QStringList left = QDir(output).entryList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
        QCOMPARE(left.size(), 1);
    }

    // The box is painted from the tokens (not by the palette of Fusion), and
    // the keyboard on it draws the ring of `focus`; Tab reaches it.
    void TheSettingsBoxIsPaintedWithTheTokensAndHasTheRing() {
        const Theme* theme =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost")
                ->theme();
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        auto* box = Window_->findChild<QQuickItem*>("includeSettingsBox");
        QVERIFY(box != nullptr);
        // The description has the keyboard at open and takes Tab as text, so
        // the way out is Shift+Tab.
        for (int step = 0; step < 300 && !box->hasActiveFocus(); ++step) {
            QTest::keyClick(Window_, Qt::Key_Backtab, Qt::ShiftModifier);
        }
        QTRY_VERIFY_WITH_TIMEOUT(box->hasActiveFocus(), TIMEOUT_MS);
        auto* ring = box->findChild<QQuickItem*>("focusRing");
        QVERIFY(ring != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(ring->isVisible(), TIMEOUT_MS);
        QCOMPARE(QQmlProperty(ring, "border.width").read().toInt(),
                 theme->cursorRingWidth());
        QCOMPARE(QQmlProperty(ring, "border.color").read().value<QColor>(),
                 theme->focus());
        auto* indicator = box->property("indicator").value<QObject*>();
        QVERIFY(indicator != nullptr);
        QCOMPARE(QQmlProperty(indicator, "color").read().value<QColor>(),
                 theme->inputBackground());
        QCOMPARE(QQmlProperty(indicator, "border.color").read().value<QColor>(),
                 theme->textMuted());
        QTest::keyClick(Window_, Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(box->property("checked").toBool(), TIMEOUT_MS);
        QCOMPARE(QQmlProperty(indicator, "color").read().value<QColor>(),
                 theme->primary());
    }

    // The ring of the keyboard of "Include settings" is whole: the scroll
    // view of the form clips what lies outside it.
    void TheRingOfTheSettingsBoxIsInsideTheScrollView() {
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        auto* box = Window_->findChild<QQuickItem*>("includeSettingsBox");
        QVERIFY(box != nullptr);
        for (int step = 0; step < 300 && !box->hasActiveFocus(); ++step) {
            QTest::keyClick(Window_, Qt::Key_Backtab, Qt::ShiftModifier);
        }
        QTRY_VERIFY_WITH_TIMEOUT(box->hasActiveFocus(), TIMEOUT_MS);
        auto* ring = box->findChild<QQuickItem*>("focusRing");
        QVERIFY(ring != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(ring->isVisible(), TIMEOUT_MS);
        auto* scroll = Dialog()->property("contentItem").value<QQuickItem*>();
        QVERIFY(scroll != nullptr);
        const QRectF visible = scroll->mapRectToScene(scroll->boundingRect());
        const QRectF shown = ring->mapRectToScene(ring->boundingRect());
        QVERIFY2(visible.contains(shown),
                 qPrintable(QString("the ring %1,%2 %3x%4 is not inside the "
                                    "scroll view %5,%6 %7x%8")
                                .arg(shown.x())
                                .arg(shown.y())
                                .arg(shown.width())
                                .arg(shown.height())
                                .arg(visible.x())
                                .arg(visible.y())
                                .arg(visible.width())
                                .arg(visible.height())));
    }

    void TheSettingsBoxAddsTheStoreFiles() {
        QFile store(Dir_.filePath("config/sessions.json"));
        QVERIFY(store.open(QIODevice::WriteOnly));
        store.write("{}");
        store.close();
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        QCOMPARE(Dialog()->property("fileList").toList().size(), 1);
        Dialog()->setProperty("includeSettings", true);
        QVERIFY(QMetaObject::invokeMethod(
            Window_->findChild<QObject*>("includeSettingsBox"), "toggled"));
        QCOMPARE(Dialog()->property("fileList").toList().size(), 2);
    }

    void AFailedCreateShowsTheErrorAndNoZip() {
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        QFile blocker(Dir_.filePath("blocker"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        Dialog()->setProperty("outputDirectory", Dir_.filePath("blocker/out"));
        QVERIFY(QMetaObject::invokeMethod(
            Window_->findChild<QObject*>("createButton"), "clicked"));
        QVERIFY(!Dialog()->property("done").toBool());
        QVERIFY(!Window_->findChild<QQuickItem*>("errorText")
                     ->property("text")
                     .toString()
                     .isEmpty());
    }

    // The error and the saved zip are heard when they appear: the keyboard is
    // on the button, not on the text.
    void TheErrorAndTheSavedZipAreAnnounced() {
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY_WITH_TIMEOUT(Dialog()->property("visible").toBool(),
                                 TIMEOUT_MS);
        const testing::Announcements announced;

        QFile blocker(Dir_.filePath("blocker"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        Dialog()->setProperty("outputDirectory", Dir_.filePath("blocker/out"));
        QVERIFY(QMetaObject::invokeMethod(
            Window_->findChild<QObject*>("createButton"), "clicked"));
        auto* errorText = Window_->findChild<QQuickItem*>("errorText");
        const QString error = errorText->property("text").toString();
        QVERIFY(!error.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(error), TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(error),
                 QAccessible::AnnouncementPoliteness::Assertive);

        Dialog()->setProperty("outputDirectory", Dir_.filePath("announced"));
        QVERIFY(QMetaObject::invokeMethod(
            Window_->findChild<QObject*>("createButton"), "clicked"));
        QVERIFY(Dialog()->property("done").toBool());
        const QString saved = Window_->findChild<QQuickItem*>("zipPathText")
                                  ->property("text")
                                  .toString();
        QVERIFY(saved.startsWith("Saved: "));
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(saved), TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(saved),
                 QAccessible::AnnouncementPoliteness::Polite);
    }

    // A second press that fails with the same words is a failure again: it is
    // announced, though the text did not change.
    void ASecondFailureWithTheSameWordsIsAnnouncedAgain() {
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY_WITH_TIMEOUT(Dialog()->property("visible").toBool(),
                                 TIMEOUT_MS);
        const testing::Announcements announced;
        QFile blocker(Dir_.filePath("blocker"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        Dialog()->setProperty("outputDirectory", Dir_.filePath("blocker/out"));

        QVERIFY(QMetaObject::invokeMethod(
            Window_->findChild<QObject*>("createButton"), "clicked"));
        const QString error = Window_->findChild<QQuickItem*>("errorText")
                                  ->property("text")
                                  .toString();
        QVERIFY(!error.isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(announced.CountOf(error), 1, TIMEOUT_MS);

        QVERIFY(QMetaObject::invokeMethod(
            Window_->findChild<QObject*>("createButton"), "clicked"));

        QCOMPARE(Window_->findChild<QQuickItem*>("errorText")
                     ->property("text")
                     .toString(),
                 error);
        QTRY_COMPARE_WITH_TIMEOUT(announced.CountOf(error), 2, TIMEOUT_MS);
    }

    void AReopenedDialogShowsNoOldError() {
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        QFile blocker(Dir_.filePath("blocker"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        Dialog()->setProperty("outputDirectory", Dir_.filePath("blocker/out"));
        QVERIFY(QMetaObject::invokeMethod(
            Window_->findChild<QObject*>("createButton"), "clicked"));
        auto* errorText = Window_->findChild<QQuickItem*>("errorText");
        QVERIFY(errorText->isVisible());
        QVERIFY(!errorText->property("text").toString().isEmpty());

        QVERIFY(QMetaObject::invokeMethod(Dialog(), "close"));
        QTRY_VERIFY(!Dialog()->property("visible").toBool());
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        QVERIFY(errorText->property("text").toString().isEmpty());
        QVERIFY(!errorText->isVisible());
    }

    // At the least height of the window the keyboard on the last control of
    // the body scrolls it into view, and a reopened dialog starts at the top.
    void TheKeyboardIsScrolledIntoViewAndAReopenStartsAtTheTop() {
        Window_->setHeight(Window_->minimumHeight());
        QTRY_COMPARE_WITH_TIMEOUT(Window_->height(), Window_->minimumHeight(),
                                  TIMEOUT_MS);
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        auto* box = Window_->findChild<QQuickItem*>("includeSettingsBox");
        QVERIFY(box != nullptr);
        auto* body = Dialog()->property("contentItem").value<QQuickItem*>();
        QVERIFY(body != nullptr);
        auto* flick = body->property("contentItem").value<QQuickItem*>();
        QVERIFY(flick != nullptr);
        // The dialog is clamped to the window once the form has its size.
        QTRY_VERIFY_WITH_TIMEOUT(
            Dialog()->property("height").toDouble() <= Window_->height(),
            TIMEOUT_MS);
        // At the very least the body is lower than the box itself: the window
        // gets what the box and its ring need, still lower than the form.
        const int lack = int(2 * box->height() - body->height());
        if (lack > 0) {
            Window_->setHeight(Window_->minimumHeight() + lack);
            QTRY_VERIFY_WITH_TIMEOUT(body->height() >= 2 * box->height(),
                                     TIMEOUT_MS);
        }
        QVERIFY(flick->property("contentHeight").toDouble() >
                flick->property("height").toDouble());
        for (int step = 0; step < 300 && !box->hasActiveFocus(); ++step) {
            QTest::keyClick(Window_, Qt::Key_Backtab, Qt::ShiftModifier);
        }
        QTRY_VERIFY_WITH_TIMEOUT(box->hasActiveFocus(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(flick->property("contentY").toDouble() > 0,
                                 TIMEOUT_MS);
        const QPointF top = box->mapToItem(body, QPointF(0, 0));
        QVERIFY2(top.y() >= 0 && top.y() + box->height() <= body->height(),
                 qPrintable(QString("box y=%1 h=%2, body h=%3")
                                .arg(top.y())
                                .arg(box->height())
                                .arg(body->height())));

        QVERIFY(QMetaObject::invokeMethod(Dialog(), "close"));
        QTRY_VERIFY(!Dialog()->property("visible").toBool());
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        QCOMPARE(flick->property("contentY").toDouble(), 0.0);
    }

    // Tab as on a Mac with Full Keyboard Access off walks the form: the field,
    // the box, Create, Cancel, and back (issue 736).
    void TabWalksTheWholeFormWithoutFullKeyboardAccess() {
        const testing::ScopedTabFocusTextControls textControlsOnly;
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        auto* field = Window_->findChild<QQuickItem*>("descriptionField");
        QVERIFY(field != nullptr);
        field->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
        for (const char* name :
             {"includeSettingsBox", "createButton", "cancelButton"}) {
            QTest::keyClick(Window_, Qt::Key_Tab);
            auto* item = Window_->findChild<QQuickItem*>(name);
            QVERIFY(item != nullptr);
            QTRY_VERIFY_WITH_TIMEOUT(item->hasActiveFocus(), TIMEOUT_MS);
        }
        for (const char* name :
             {"createButton", "includeSettingsBox", "descriptionField"}) {
            QTest::keyClick(Window_, Qt::Key_Backtab, Qt::ShiftModifier);
            auto* item = Window_->findChild<QQuickItem*>(name);
            QVERIFY(item != nullptr);
            QTRY_VERIFY_WITH_TIMEOUT(item->hasActiveFocus(), TIMEOUT_MS);
        }
        QVERIFY(field->property("text").toString().isEmpty());
    }

    // The error of Create sits under the box: in a low window it is scrolled
    // into view when it comes.
    void AnErrorIsScrolledIntoView() {
        Window_->setHeight(Window_->minimumHeight());
        QTRY_COMPARE_WITH_TIMEOUT(Window_->height(), Window_->minimumHeight(),
                                  TIMEOUT_MS);
        QMetaObject::invokeMethod(Window_, "reportBug");
        QTRY_VERIFY(Dialog()->property("visible").toBool());
        auto* body = Dialog()->property("contentItem").value<QQuickItem*>();
        QVERIFY(body != nullptr);
        auto* flick = body->property("contentItem").value<QQuickItem*>();
        QVERIFY(flick != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            Dialog()->property("height").toDouble() <= Window_->height(),
            TIMEOUT_MS);
        // The body is lower than the error line, still lower than the form.
        auto* box = Window_->findChild<QQuickItem*>("includeSettingsBox");
        QVERIFY(box != nullptr);
        const int lack = int(2 * box->height() - body->height());
        if (lack > 0) {
            Window_->setHeight(Window_->minimumHeight() + lack);
            QTRY_VERIFY_WITH_TIMEOUT(body->height() >= 2 * box->height(),
                                     TIMEOUT_MS);
        }
        QFile blocker(Dir_.filePath("blocker"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        Dialog()->setProperty("outputDirectory", Dir_.filePath("blocker/out"));
        QVERIFY(QMetaObject::invokeMethod(
            Window_->findChild<QObject*>("createButton"), "clicked"));
        auto* errorText = Window_->findChild<QQuickItem*>("errorText");
        QVERIFY(errorText != nullptr);
        QVERIFY(flick->property("contentHeight").toDouble() >
                flick->property("height").toDouble());
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const QPointF at = errorText->mapToItem(body, QPointF(0, 0));
                return errorText->isVisible() &&
                       flick->property("contentY").toDouble() > 0 &&
                       at.y() >= 0 &&
                       at.y() + errorText->height() <= body->height();
            }(),
            TIMEOUT_MS);
    }
};

QTEST_MAIN(BugReportDialogTest)
#include "bug_report_dialog_test.moc"
