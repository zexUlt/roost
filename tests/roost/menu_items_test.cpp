// The state of the items of the macOS bar (Main.qml) in the shell's window,
// against the real roostd with the built-in plugins: Undo and Redo are
// enabled while there is an edit for them, an item whose command is for some
// panels (Copy: the terminal's, Search Sessions: the list's) is disabled while
// another one has the keyboard, the title of a toggle says what it will do,
// Cut and Delete are a text field's with a selection it may change, the Edit
// menu acts in the key window, Full Screen names and changes the key window,
// only About and Settings have a text that Qt takes a role from, and the item
// "Settings…" has the key of the table. The bar is macOS's: the test is built
// there only; the native side (the key equivalent of "Settings…" and the
// items AppKit moves in its menus) needs a window server, the GUI tests.
// HOME, ROOST_SOCKET and ROOST_CONFIG are temporary.

#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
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

// Whether the Cocoa plugin of Qt 6.12 gives a native item of the bar with
// this text a role, and with it a place in the application menu or the
// system's Edit menu: detectMenuRole of qcocoamenuitem.mm, written out from
// its table roleMap. The text is the item's whole text, the key after the
// tab too, without '&'; any case. About at the start or the end; Config,
// Preference, Options, Setting, Setup, Quit and Exit at the start; Cut, Copy,
// Paste and Select All as the whole text.
bool QtGivesARole(QString text) {
    text.remove(u'&');
    for (const char* const start : {"About", "Config", "Preference", "Options",
                                    "Setting", "Setup", "Quit", "Exit"}) {
        if (text.startsWith(QLatin1StringView(start), Qt::CaseInsensitive)) {
            return true;
        }
    }
    if (text.endsWith("About"_L1, Qt::CaseInsensitive)) {
        return true;
    }
    for (const char* const whole : {"Cut", "Copy", "Paste", "Select All"}) {
        if (text.compare(QLatin1StringView(whole), Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

// The title that the native item shows (QCocoaMenuItem::mergeText: the text
// before the tab), as a person reads it: without the invisible U+2060.
QString ShownTitle(const QString& text) {
    return text.section(u'\t', 0, 0).remove(QChar(0x2060));
}

// A plugin of the case, as palette_test writes one: a manifest without a
// backend, in the plugins directory of the daemon.
bool WritePlugin(const QDir& plugins, const QString& id,
                 const QJsonArray& commands) {
    const QDir directory(plugins.filePath(id));
    if (!directory.mkpath(".")) {
        return false;
    }
    const QJsonObject manifest{
        {"id", id},
        {"version", "1"},
        {"api", "0"},
        {"contributes", QJsonObject{{"commands", commands}}}};
    QSaveFile file(directory.filePath("plugin.json"));
    return file.open(QIODevice::WriteOnly) &&
           file.write(QJsonDocument(manifest).toJson()) > 0 && file.commit();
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
        return item == nullptr ? QString()
                               : ShownTitle(item->property("text").toString());
    }

    // The objectNames of the items of the bar whose text Qt gives a role.
    QStringList ItemsWithARole() {
        QStringList names;
        for (QObject* menu : Menus()) {
            for (int i = 0; i < menu->property("count").toInt(); ++i) {
                QQuickItem* item = nullptr;
                QMetaObject::invokeMethod(menu, "itemAt",
                                          Q_RETURN_ARG(QQuickItem*, item),
                                          Q_ARG(int, i));
                if (item != nullptr &&
                    QtGivesARole(item->property("text").toString())) {
                    names.append(item->objectName());
                }
            }
        }
        return names;
    }

    // A control of type `type` in `window` (the main one by default) with the
    // keyboard.
    QQuickItem* Control(const QString& type, const QString& properties,
                        QQuickWindow* window = nullptr) {
        if (window == nullptr) {
            window = Window();
        }
        QQmlComponent component(Engine_.get());
        component.setData(("import QtQuick\nimport QtQuick.Controls\n" + type +
                           " { " + properties + " }")
                              .toUtf8(),
                          QUrl());
        auto* const control = qobject_cast<QQuickItem*>(component.create());
        if (control == nullptr) {
            qWarning("%s", qPrintable(component.errorString()));
            return nullptr;
        }
        control->setParentItem(window->contentItem());
        control->setParent(window->contentItem());
        control->forceActiveFocus();
        return control;
    }

    // A text field of the window with the keyboard and `text` in it.
    QQuickItem* Field(const QString& properties,
                      QQuickWindow* window = nullptr) {
        return Control(u"TextField"_s, properties, window);
    }

    bool Trigger(const QString& name) {
        QQuickItem* const item = Item(name);
        return item != nullptr && QMetaObject::invokeMethod(item, "triggered");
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

    // A text that Qt would take a role from keeps its title and loses the
    // role; any other text stays as it is.
    void ATextKeepsItsTitleWithoutARole_data() {
        QTest::addColumn<QString>("text");
        QTest::newRow("Exit Full Screen") << u"Exit Full Screen\t⌃⌘F"_s;
        QTest::newRow("Quit Session") << u"Quit Session"_s;
        QTest::newRow("About This Plugin") << u"About This Plugin"_s;
        QTest::newRow("Options…") << u"Options…\t⇧⌘O"_s;
        QTest::newRow("Settings for plugin X") << u"Settings for plugin X"_s;
        QTest::newRow("ends with About") << u"What Is This About"_s;
        QTest::newRow("Copy") << u"Copy"_s;
        QTest::newRow("mnemonic") << u"&&Quit"_s;
    }

    void ATextKeepsItsTitleWithoutARole() {
        QFETCH(QString, text);
        QVERIFY(QtGivesARole(text));
        const QString kept = NativeMenuBar::withoutRole(text);
        QVERIFY2(!QtGivesARole(kept), qPrintable(kept));
        QCOMPARE(ShownTitle(kept), ShownTitle(text));
        QCOMPARE(kept.section(u'\t', 1), text.section(u'\t', 1));
        for (const QString& other :
             {u"Zoom"_s, u"Split Right\t⌘D"_s, u"Show Log"_s}) {
            QCOMPARE(NativeMenuBar::withoutRole(other), other);
        }
    }

    // Only "About roost" and "Settings…" go to the application menu by
    // their text: not the commands of a plugin titled as Qt's roles are, in
    // every menu, nor "Exit Full Screen", which went into Quit (Cmd+Q left
    // full screen, and Quit stayed hidden after it).
    void OnlyAboutAndSettingsTakeARoleFromTheirText() {
        FailOnWarnings();
        const auto command = [](const QString& id, const QString& title,
                                const QString& menu) {
            return QJsonObject{{"id", id}, {"title", title}, {"menu", menu}};
        };
        const QList<QPair<QString, QString>> titles{
            {"px.quit", "Quit Session"},
            {"px.about", "About This Plugin"},
            {"px.options", u"Options…"_s},
            {"px.settings", "Settings for plugin X"},
            {"px.copy", "Copy"},
        };
        QVERIFY(WritePlugin(
            QDir(Dir_->filePath("plugins")), "px",
            {command("px.quit", "Quit Session", "Session"),
             command("px.about", "About This Plugin", "Help"),
             command("px.options", u"Options…"_s, "View"),
             command("px.settings", "Settings for plugin X", "Window"),
             command("px.copy", "Copy", "Edit")}));
        // The window's own Copy without its key is "Copy" alone.
        QVERIFY(WriteKeymap(
            R"([{"mac": "Cmd+C", "when": "terminal.view", "command": null},
                {"mac": "Cmd+C", "when": "terminal.shell", "command": null}])"));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        for (const auto& [id, title] : titles) {
            QTRY_COMPARE_WITH_TIMEOUT(Title(id), title, TIMEOUT_MS);
        }
        QTRY_VERIFY_WITH_TIMEOUT(
            !Item("copyMenuItem")->property("text").toString().contains(u'\t'),
            TIMEOUT_MS);
        QCOMPARE(Title("copyMenuItem"), "Copy");
        const QStringList applicationMenu{"aboutMenuItem", "settingsMenuItem"};
        QCOMPARE(ItemsWithARole(), applicationMenu);
        QVERIFY(Trigger("fullScreenMenuItem"));
        QTRY_COMPARE_WITH_TIMEOUT(Window()->visibility(), QWindow::FullScreen,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Title("fullScreenMenuItem"),
                                  "Exit Full Screen", TIMEOUT_MS);
        QCOMPARE(ItemsWithARole(), applicationMenu);
        QVERIFY(Trigger("fullScreenMenuItem"));
        QTRY_VERIFY_WITH_TIMEOUT(Window()->visibility() != QWindow::FullScreen,
                                 TIMEOUT_MS);
    }

    // Qt titles the item of the application menu that "Settings…" goes to
    // from the source "Preferences..." through the translators, context
    // QMenuBar, then MAC_APPLICATION_MENU (qcocoamenuitem.mm,
    // qt_mac_applicationmenu_string): "Settings…", as macOS 13 and later.
    void TheApplicationMenuSaysSettings() {
        native_menu::UseSettingsTitle();
        native_menu::UseSettingsTitle();
        const char* const source = "Preferences...";
        QCOMPARE(QCoreApplication::translate("QMenuBar", source),
                 QString::fromLatin1(source));
        QCOMPARE(QCoreApplication::translate("MAC_APPLICATION_MENU", source),
                 u"Settings…"_s);
        QCOMPARE(QCoreApplication::translate("MAC_APPLICATION_MENU", "Quit %1"),
                 u"Quit %1"_s);
    }

    // The Edit menu acts on the text field with the keyboard in the key
    // window, the settings window too: Select All, Copy, Cut and Paste do it
    // there, and Cut is enabled as its selection says.
    void TheEditMenuActsInTheKeyWindow() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(QMetaObject::invokeMethod(Root(), "openSettings",
                                          Q_ARG(QVariant, QVariant())));
        auto* const settings =
            Root()->findChild<QQuickWindow*>("settingsWindow");
        QVERIFY(settings != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(settings->isVisible(), TIMEOUT_MS);
        settings->requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(settings->isActive(), TIMEOUT_MS);
        QQuickItem* const field = Field(R"(text: "one two")", settings);
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(settings->activeFocusItem(), field);
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("selectAllMenuItem"), TIMEOUT_MS);
        QVERIFY(Enabled("copyMenuItem"));
        QVERIFY(Enabled("pasteMenuItem"));
        QVERIFY(!Enabled("cutMenuItem"));
        QVERIFY(Trigger("selectAllMenuItem"));
        QTRY_COMPARE_WITH_TIMEOUT(field->property("selectedText").toString(),
                                  "one two", TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("cutMenuItem"), TIMEOUT_MS);
        QGuiApplication::clipboard()->clear();
        QVERIFY(Trigger("copyMenuItem"));
        QTRY_COMPARE_WITH_TIMEOUT(QGuiApplication::clipboard()->text(),
                                  "one two", TIMEOUT_MS);
        QCOMPARE(field->property("text").toString(), "one two");
        QVERIFY(Trigger("cutMenuItem"));
        QTRY_COMPARE_WITH_TIMEOUT(field->property("text").toString(), "",
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Enabled("cutMenuItem"), TIMEOUT_MS);
        QVERIFY(Trigger("pasteMenuItem"));
        QTRY_COMPARE_WITH_TIMEOUT(field->property("text").toString(), "one two",
                                  TIMEOUT_MS);
    }

    // A ComboBox has selectAll but neither copy nor paste: it is no text
    // field, and the Edit menu does not call them on it (a TypeError did).
    // Copy and Paste are the terminal's, disabled outside it.
    void AComboBoxIsNoTextField() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const combo =
            Control(u"ComboBox"_s, R"(model: ["one", "two"])");
        QVERIFY(combo != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(combo->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(!Enabled("copyMenuItem"));
        QVERIFY(!Enabled("pasteMenuItem"));
        QVERIFY(!Enabled("selectAllMenuItem"));
        QVERIFY(!Enabled("cutMenuItem"));
        QVERIFY(!Enabled("deleteMenuItem"));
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

    // Delete, the forward delete, has no key equivalent: Qt's form of it
    // (the delete character) is the Backspace key's, and an item with
    // Cmd+Alt+Delete would run on Cmd+Alt+Backspace. Its item has no key in
    // the key column; the palette shows the key.
    void TheForwardDeleteHasNoKeyEquivalent() {
        const QString column =
            QKeySequence(Qt::ControlModifier | Qt::AltModifier | Qt::Key_Delete)
                .toString(QKeySequence::NativeText);
        QVERIFY(!column.isEmpty());
        QCOMPARE(Shown(native_menu::KeyEquivalentOf(column)), u"none"_s);
        FailOnWarnings();
        QVERIFY(WriteKeymap(
            R"([{"mac": "Cmd+Alt+Delete", "command": "layout.rotate"}])"));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject* const model = Root()->findChild<QObject*>("menuModel");
        QVERIFY(model != nullptr);
        const auto keyOf = [model](const char* method) {
            QString key;
            QMetaObject::invokeMethod(model, method, Q_RETURN_ARG(QString, key),
                                      Q_ARG(QString, "layout.rotate"));
            return key;
        };
        QTRY_COMPARE_WITH_TIMEOUT(keyOf("keyOf"), "Cmd+Alt+Delete", TIMEOUT_MS);
        QCOMPARE(keyOf("menuKeyOf"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(Item("layout.rotate") != nullptr, TIMEOUT_MS);
        QCOMPARE(Item("layout.rotate")->property("text").toString(),
                 "Rotate Split");
    }
};

QTEST_MAIN(MenuItemsTest)
#include "menu_items_test.moc"
