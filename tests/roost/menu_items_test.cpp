// The state of the items of the macOS bar (Main.qml) in the shell's window,
// against the real roostd with the built-in plugins: Undo and Redo are
// enabled while there is an edit for them, an item whose command is for some
// panels (Copy: the terminal's, Search Sessions: the list's) is disabled while
// another one has the keyboard, the title of a toggle says what it will do,
// Cut and Delete are a text field's with a selection it may change, Full
// Screen names and changes the key window, and the item "Settings…" has the
// key of the table. The bar is macOS's: the test is built there only; the
// native side (the key equivalent of "Settings…" in AppKit) needs a window
// server, the GUI tests. HOME, ROOST_SOCKET and ROOST_CONFIG are temporary.

#include <QDir>
#include <QQmlComponent>
#include <QQmlExtensionPlugin>
#include <QQmlListReference>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QTest>

#include <memory>
#include <optional>

#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "roost/bottom_panels.hpp"
#include "roost/native_menu_bar.hpp"
#include "roost/status_items.hpp"

using namespace roost;
using namespace roost::testing;
using namespace Qt::StringLiterals;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// NSEventModifierFlags of AppKit (NSEvent.h).
constexpr quint64 NS_SHIFT = 1ULL << 17U;
constexpr quint64 NS_CONTROL = 1ULL << 18U;
constexpr quint64 NS_COMMAND = 1ULL << 20U;

// A key equivalent as text, for QCOMPARE to show: the code of the character
// and the mask; "none" for nothing.
QString Shown(const std::optional<native_menu::KeyEquivalent>& equivalent) {
    if (!equivalent) {
        return u"none"_s;
    }
    QStringList codes;
    for (const QChar character : equivalent->Key) {
        codes.append(u"U+%1"_s.arg(static_cast<uint>(character.unicode()), 4,
                                   16, QChar(u'0')));
    }
    return u"%1 mask 0x%2"_s.arg(codes.join(u' '),
                                 QString::number(equivalent->Modifiers, 16));
}

}  // namespace

class MenuItemsTest : public SessionsWindow {
    Q_OBJECT

private:
    // A user keymap.json, there before the daemon starts or replaced while it
    // runs.
    bool WriteKeymap(const QByteArray& json) {
        if (!QDir().mkpath(Dir_->filePath("config"))) {
            return false;
        }
        QSaveFile file(Dir_->filePath("config/keymap.json"));
        return file.open(QIODevice::WriteOnly) && file.write(json) >= 0 &&
               file.commit();
    }

    // The menus of the bar, in its order.
    QList<QObject*> Menus() {
        QList<QObject*> menus;
        auto* const loader = Root()->findChild<QObject*>("menuBarLoader");
        QObject* const bar = loader == nullptr
                                 ? nullptr
                                 : loader->property("item").value<QObject*>();
        if (bar == nullptr) {
            return menus;
        }
        const QQmlListReference list(bar, "menus");
        for (qsizetype i = 0; i < list.count(); ++i) {
            menus.append(list.at(i));
        }
        return menus;
    }

    // The item of the bar whose command, else whose objectName, is `name`.
    QQuickItem* Item(const QString& name) {
        for (QObject* menu : Menus()) {
            for (int i = 0; i < menu->property("count").toInt(); ++i) {
                QQuickItem* item = nullptr;
                QMetaObject::invokeMethod(menu, "itemAt",
                                          Q_RETURN_ARG(QQuickItem*, item),
                                          Q_ARG(int, i));
                if (item != nullptr &&
                    (item->property("commandId").toString() == name ||
                     item->objectName() == name)) {
                    return item;
                }
            }
        }
        return nullptr;
    }

    bool Enabled(const QString& name) {
        QQuickItem* const item = Item(name);
        return item != nullptr && item->isEnabled();
    }

    QString Title(const QString& name) {
        QQuickItem* const item = Item(name);
        return item == nullptr
                   ? QString()
                   : item->property("text").toString().section('\t', 0, 0);
    }

    // A text field of the window with the keyboard and `text` in it.
    QQuickItem* Field(const QString& properties) {
        QQmlComponent component(Engine_.get());
        component.setData(
            ("import QtQuick\nimport QtQuick.Controls\nTextField { " +
             properties + " }")
                .toUtf8(),
            QUrl());
        auto* const field = qobject_cast<QQuickItem*>(component.create());
        if (field == nullptr) {
            qWarning("%s", qPrintable(component.errorString()));
            return nullptr;
        }
        field->setParentItem(Window()->contentItem());
        field->setParent(Window()->contentItem());
        field->forceActiveFocus();
        return field;
    }

    // As main() makes them, next to the shell: the status items give
    // logs.togglePanel its handler, the bottom panels show the log.
    void WithTheLog() {
        Items_ = std::make_unique<StatusItems>(*Root(), *Loader_);
        Bottom_ = std::make_unique<BottomPanels>(
            *Root(), *Loader_, *Singleton_->bottomPanel(), *Api_);
    }

    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;
    std::unique_ptr<StatusItems> Items_;
    std::unique_ptr<BottomPanels> Bottom_;

private slots:
    void init() {
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }

    void cleanup() {
        // As main() does: the controllers before the loader and the engine.
        Bottom_.reset();
        Items_.reset();
        Teardown();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
    }

    // Undo is enabled while there is an edit to undo, Redo while there is an
    // undone one to redo.
    void UndoAndRedoAreEnabledWhileThereIsAnEdit() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenRow(1);
        QVERIFY(!Enabled("layout.undo"));
        QVERIFY(!Enabled("layout.redo"));
        Api_->Commands().Run("layout.splitRight");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("layout.undo"), TIMEOUT_MS);
        QVERIFY(!Enabled("layout.redo"));
        Api_->Commands().Run("layout.undo");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("layout.redo"), TIMEOUT_MS);
        QVERIFY(!Enabled("layout.undo"));
    }

    // Copy and Paste are the terminal's and Search Sessions the list's: each
    // is disabled while the other panel has the keyboard. A command of the
    // window (Split Right) is enabled in both.
    void AnItemOfAPanelIsDisabledInAnother() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenRow(1);
        QVERIFY(Terminal()->hasActiveFocus());
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("terminal.copy"), TIMEOUT_MS);
        QVERIFY(Enabled("terminal.paste"));
        QVERIFY(!Enabled("sessions.search"));
        QVERIFY(Enabled("layout.splitRight"));
        BackToList();
        QTRY_VERIFY_WITH_TIMEOUT(!Enabled("terminal.copy"), TIMEOUT_MS);
        QVERIFY(!Enabled("terminal.paste"));
        QVERIFY(Enabled("sessions.search"));
        QVERIFY(Enabled("layout.splitRight"));
    }

    // The title of a toggle is what it will do, and changes with the state.
    void TheTitleOfAToggleIsWhatItWillDo() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WithTheLog();
        BackToList();
        QCOMPARE(Title("logs.togglePanel"), "Show Log");
        QCOMPARE(Title("sessions.toggleCompact"), "Compact List");
        QCOMPARE(Title("sessions.toggleArchive"), "Show Archive");
        QCOMPARE(Title("layout.toggleLists"), "Hide Lists");
        Api_->Commands().Run("logs.togglePanel");
        QTRY_COMPARE_WITH_TIMEOUT(Title("logs.togglePanel"), "Hide Log",
                                  TIMEOUT_MS);
        BackToList();
        Api_->Commands().Run("sessions.toggleCompact");
        QTRY_COMPARE_WITH_TIMEOUT(Title("sessions.toggleCompact"),
                                  "Expand List", TIMEOUT_MS);
        Api_->Commands().Run("sessions.toggleArchive");
        QTRY_COMPARE_WITH_TIMEOUT(Title("sessions.toggleArchive"),
                                  "Show Sessions", TIMEOUT_MS);
        Api_->Commands().Run("layout.toggleLists");
        QTRY_COMPARE_WITH_TIMEOUT(Title("layout.toggleLists"), "Show Lists",
                                  TIMEOUT_MS);
    }

    // Cut and Delete are enabled in a text field with a selection that it may
    // change, and do it; not without a selection, in a read-only field, in a
    // password field or in the terminal.
    void CutAndDeleteAreAFieldsWithASelection() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenRow(1);
        QVERIFY(!Enabled("cutMenuItem"));
        QVERIFY(!Enabled("deleteMenuItem"));
        QQuickItem* const field = Field(R"(text: "one two")");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(!Enabled("cutMenuItem"));
        QVERIFY(!Enabled("deleteMenuItem"));
        QVERIFY(QMetaObject::invokeMethod(field, "select", Q_ARG(int, 0),
                                          Q_ARG(int, 4)));
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("deleteMenuItem"), TIMEOUT_MS);
        QVERIFY(Enabled("cutMenuItem"));
        QVERIFY(QMetaObject::invokeMethod(Item("deleteMenuItem"), "triggered"));
        QTRY_COMPARE_WITH_TIMEOUT(field->property("text").toString(), "two",
                                  TIMEOUT_MS);
        QVERIFY(!Enabled("deleteMenuItem"));

        QQuickItem* const readOnly = Field(
            R"(text: "one"; readOnly: true; Component.onCompleted: selectAll())");
        QVERIFY(readOnly != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(readOnly->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(!readOnly->property("selectedText").toString().isEmpty());
        QVERIFY(!Enabled("cutMenuItem"));
        QVERIFY(!Enabled("deleteMenuItem"));

        QQuickItem* const password = Field(
            R"(text: "one"; echoMode: TextInput.Password; Component.onCompleted: selectAll())");
        QVERIFY(password != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(password->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(!Enabled("cutMenuItem"));
        QVERIFY(!Enabled("deleteMenuItem"));
    }

    // Full Screen names the state of the key window and puts that window in
    // full screen: the settings window when it is the key one, not the main
    // window.
    void FullScreenIsTheKeyWindows() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Title("fullScreenMenuItem") == "Enter Full Screen");
        QVERIFY(QMetaObject::invokeMethod(Root(), "openSettings",
                                          Q_ARG(QVariant, QVariant())));
        auto* const settings =
            Root()->findChild<QQuickWindow*>("settingsWindow");
        QVERIFY(settings != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(settings->isVisible(), TIMEOUT_MS);
        settings->requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(settings->isActive(), TIMEOUT_MS);
        QVERIFY(
            QMetaObject::invokeMethod(Item("fullScreenMenuItem"), "triggered"));
        QTRY_COMPARE_WITH_TIMEOUT(settings->visibility(), QWindow::FullScreen,
                                  TIMEOUT_MS);
        QVERIFY(Window()->visibility() != QWindow::FullScreen);
        QTRY_COMPARE_WITH_TIMEOUT(Title("fullScreenMenuItem"),
                                  "Exit Full Screen", TIMEOUT_MS);
        QVERIFY(
            QMetaObject::invokeMethod(Item("fullScreenMenuItem"), "triggered"));
        QTRY_VERIFY_WITH_TIMEOUT(settings->visibility() != QWindow::FullScreen,
                                 TIMEOUT_MS);
    }

    // "Settings…" has the key of the table, which keymap.json moves: the key
    // equivalent that NativeMenuBar gives the native item, in place of the
    // Cmd+, that Qt forces on it.
    void TheSettingsItemHasTheKeyOfTheTable() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject* const model = Root()->findChild<QObject*>("menuModel");
        QVERIFY(model != nullptr);
        const auto keyOf = [model] {
            QString key;
            QMetaObject::invokeMethod(model, "menuKeyOf",
                                      Q_RETURN_ARG(QString, key),
                                      Q_ARG(QString, "shell.settings"));
            return key;
        };
        QCOMPARE(keyOf(), u"⌘,"_s);
        QCOMPARE(Shown(native_menu::KeyEquivalentOf(keyOf())),
                 Shown(native_menu::KeyEquivalent{.Key = ",",
                                                  .Modifiers = NS_COMMAND}));
        QVERIFY(WriteKeymap(
            R"([{"mac": "Cmd+,", "command": null},
                {"mac": "Ctrl+Shift+.", "command": "shell.settings"}])"));
        QTRY_COMPARE_WITH_TIMEOUT(keyOf(), u"⌃⇧."_s, TIMEOUT_MS);
        QCOMPARE(Shown(native_menu::KeyEquivalentOf(keyOf())),
                 Shown(native_menu::KeyEquivalent{
                     .Key = ".", .Modifiers = NS_CONTROL | NS_SHIFT}));
        QVERIFY(WriteKeymap(R"([{"mac": "Cmd+,", "command": null}])"));
        QTRY_COMPARE_WITH_TIMEOUT(keyOf(), QString(), TIMEOUT_MS);
        QCOMPARE(Shown(native_menu::KeyEquivalentOf(keyOf())), u"none"_s);
    }

    // The key equivalents that Qt gives the items (QCocoaMenuItem::sync): a
    // letter in lower case with Shift in the mask, the characters of AppKit
    // for the named keys.
    void TheKeyEquivalentOfAKeyColumn_data() {
        QTest::addColumn<QString>("column");
        QTest::addColumn<QString>("key");
        QTest::addColumn<quint64>("modifiers");
        QTest::newRow("Cmd+Shift+D")
            << u"⇧⌘D"_s << "d" << (NS_SHIFT | NS_COMMAND);
        QTest::newRow("Cmd+Backspace") << u"⌘⌫"_s << "\x08" << NS_COMMAND;
        QTest::newRow("Cmd+Shift+]")
            << u"⇧⌘]"_s << "]" << (NS_SHIFT | NS_COMMAND);
        QTest::newRow("Ctrl+Cmd+F")
            << u"⌃⌘F"_s << "f" << (NS_CONTROL | NS_COMMAND);
        QTest::newRow("Cmd+Right")
            << u"⌘→"_s << QString(QChar(0xF703)) << NS_COMMAND;
    }

    void TheKeyEquivalentOfAKeyColumn() {
        QFETCH(QString, column);
        QFETCH(QString, key);
        QFETCH(quint64, modifiers);
        QCOMPARE(Shown(native_menu::KeyEquivalentOf(column)),
                 Shown(native_menu::KeyEquivalent{.Key = key,
                                                  .Modifiers = modifiers}));
    }
};

QTEST_MAIN(MenuItemsTest)
#include "menu_items_test.moc"
