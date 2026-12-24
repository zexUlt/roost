// The menus of the macOS bar and the tooltips of the toolbar (Main.qml,
// PaletteModel, ToolbarButton.qml) in the shell's window, against the real
// roostd with the built-in plugins: every command of plugins.list that has a
// menu has an item there, under the menu, group and short title that its
// manifest declares, with the key that the window's keymap table gives it in
// the key column (after a tab: Qt makes it the key equivalent of the native
// item), a change of keymap.json changes the text, an item runs the command
// the way a person does. The press of a key that a native item has is decided
// as Cocoa gets it (MenuPress): MenuKeyFilter's decision on the key-down of
// AppKit, then the window or the item; a key that keymap.json moved to one
// panel, a key that a dialog holds and the Cmd+W of the settings window do
// not run the item. A toolbar button carries the key in its tooltip. The
// expected text is written here from the manifests and the table, not read
// from the model. HOME, ROOST_SOCKET and ROOST_CONFIG are temporary.

#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlExtensionPlugin>
#include <QQmlListReference>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>

#include <optional>

#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"

#ifdef Q_OS_MACOS
#include "helpers/key_down_macos.hpp"
#endif

using namespace roost;
using namespace roost::testing;
using namespace Qt::StringLiterals;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

#ifdef Q_OS_MACOS
// Virtual key codes of the keyboard (kVK_ANSI_* of Carbon's Events.h).
constexpr quint16 MAC_COMMA = 0x2B;
constexpr quint16 MAC_E = 0x0E;
constexpr quint16 MAC_W = 0x0D;
#endif

// The menus of the bar, in the order of the bar, and the `menu` of a command
// that has no item.
const QStringList MENUS{"roost", "Session", "Edit", "View", "Window", "Help"};
const QString NO_MENU = "none";

#ifdef Q_OS_MACOS
// The title of the item of a toggle in a window as it opens (the log hidden,
// the lists shown, the list neither compact nor on its archive): what the
// item will do, in place of the declared title.
QString ToggleTitle(const QString& command) {
    static const QHash<QString, QString> TITLES{
        {"logs.togglePanel", "Show Log"},
        {"terminal.toggleShell", "Show Shell"},
        {"layout.toggleLists", "Hide Lists"},
        {"sessions.toggleCompact", "Compact List"},
        {"sessions.toggleArchive", "Show Archive"},
    };
    return TITLES.value(command);
}
#endif

// The window's own commands have a menu and a text of their own in the bar.
QString FixedTitle(const QString& command) {
    static const QHash<QString, QString> TITLES{
        {"shell.about", "About roost"},
        {"shell.settings", "Settings…"},
        {"shell.palette", "Command Palette…"},
        {"shell.reportBug", "Report a Bug…"},
        {"terminal.copy", "Copy"},
        {"terminal.paste", "Paste"},
    };
    return TITLES.value(command);
}

QString FixedMenu(const QString& command) {
    static const QHash<QString, QString> FIXED_MENUS{
        {"shell.about", "roost"},  {"shell.settings", "roost"},
        {"shell.palette", "View"}, {"shell.reportBug", "Help"},
        {"terminal.copy", "Edit"}, {"terminal.paste", "Edit"},
    };
    return FIXED_MENUS.value(command);
}

// A key of the table as the key column of the menu shows it: QKeySequence's
// own parse of the text, with the names of macOS's modifiers made Qt's there
// (Qt's Control is Command, its Meta the Control key), and the table's names
// of the page keys made Qt's (PgUp, PgDown). "" for a key the column cannot
// show: one Qt does not parse, and on macOS Delete, whose native key
// equivalent would be Backspace's.
QString Column(QString key) {
    key.replace("PageUp", "PgUp").replace("PageDown", "PgDown");
    // The menu shows the table's Enter as Return, the key it binds (Qt's
    // Enter is the one of the numpad).
    if (key == "Enter" || key.endsWith("+Enter")) {
        key.replace("Enter", "Return");
    }
#ifdef Q_OS_MACOS
    if (key.endsWith("+Delete") || key == "Delete") {
        return {};
    }
    key.replace("Ctrl", "Meta").replace("Cmd", "Ctrl");
#endif
    const QKeySequence sequence =
        QKeySequence::fromString(key, QKeySequence::PortableText);
    if (sequence.isEmpty() || sequence[0].key() == Qt::Key_unknown) {
        return {};
    }
    return sequence.toString(QKeySequence::NativeText);
}

}  // namespace

class MenuBarTest : public SessionsWindow {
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

    struct Declared {
        QString Id;
        QString Title;
        QString Menu;
    };

    // The commands of the manifests in the window's copy of plugins.list,
    // with the title and the menu of their item: the fixed ones', else the
    // declared ones, Session where none or another is declared.
    QList<Declared> Commands() {
        QList<Declared> found;
        for (const QJsonValue& plugin :
             Api_->Plugins().Plugins().value("plugins").toArray()) {
            for (const QJsonValue& value : plugin.toObject()
                                               .value("contributes")
                                               .toObject()
                                               .value("commands")
                                               .toArray()) {
                const QJsonObject command = value.toObject();
                // Run by commands.run only: the window shows none (#800).
                if (command.value("internal").toBool()) {
                    continue;
                }
                const QString id = command.value("id").toString();
                QString title = FixedTitle(id);
                if (title.isEmpty()) {
                    title = command.value("menuTitle")
                                .toString(command.value("title").toString());
                }
                QString menu = FixedMenu(id);
                if (menu.isEmpty()) {
                    menu = command.value("menu").toString();
                    if (menu != NO_MENU &&
                        (!MENUS.contains(menu) || menu == "roost")) {
                        menu = "Session";
                    }
                }
                found.append({.Id = id, .Title = title, .Menu = menu});
            }
        }
        return found;
    }

    // The keys that the window's table gives a command, as the palette shows
    // them: a key of one panel type has the type in parentheses.
    QString KeysOf(const QString& command) {
        QStringList keys;
        for (const QJsonValue& value :
             Api_->Keymap().Table().value("bindings").toArray()) {
            const QJsonObject binding = value.toObject();
            if (binding.value("command").toString() != command) {
                continue;
            }
            const QString when = binding.value("when").toString();
            const QString key = binding.value("key").toString();
            keys.append(when.isEmpty()
                            ? key
                            : QStringLiteral("%1 (%2)").arg(key, when));
        }
        return keys.join(", ");
    }

    // The key of the key column of a command, of the keys the column can
    // show: its first such key in the table without a panel type, else its
    // first such key; "" for none.
    QString ColumnOf(const QString& command) {
        QString first;
        for (const QJsonValue& value :
             Api_->Keymap().Table().value("bindings").toArray()) {
            const QJsonObject binding = value.toObject();
            if (binding.value("command").toString() != command) {
                continue;
            }
            const QString column = Column(binding.value("key").toString());
            if (column.isEmpty()) {
                continue;
            }
            if (binding.value("when").toString().isEmpty()) {
                return column;
            }
            if (first.isEmpty()) {
                first = column;
            }
        }
        return first;
    }

    // The text of the item of a command: the title, and after a tab the key
    // of the key column if it has one. No mark of the palette's (a key of
    // keymap.json, a conflict): the title of a native item is no place for
    // it.
    QString TextOf(const Declared& command) {
        QString text = command.Title;
        const QString column = ColumnOf(command.Id);
        if (!column.isEmpty()) {
            text += "\t" + column;
        }
        return text;
    }

    // The rows of the model of the window (unfiltered), by command.
    QAbstractItemModel* Model() {
        return Root()->findChild<QAbstractItemModel*>("menuModel");
    }

    QVariant Cell(const QString& command, const QByteArray& role) {
        QAbstractItemModel* const model = Model();
        const int roleId = model->roleNames().key(role, -1);
        for (int row = 0; row < model->rowCount(); ++row) {
            const QModelIndex index = model->index(row, 0);
            if (model->data(index, model->roleNames().key("commandId"))
                    .toString() == command) {
                return model->data(index, roleId);
            }
        }
        return {};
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

    // The items of a menu in its order.
    static QList<QQuickItem*> ItemsOf(QObject* menu) {
        QList<QQuickItem*> items;
        for (int i = 0; i < menu->property("count").toInt(); ++i) {
            QQuickItem* item = nullptr;
            QMetaObject::invokeMethod(
                menu, "itemAt", Q_RETURN_ARG(QQuickItem*, item), Q_ARG(int, i));
            items.append(item);
        }
        return items;
    }

    // A menu as text: an item by its command, a fixed item without one by
    // its objectName, a separator as "-".
    static QStringList Layout(QObject* menu) {
        QStringList layout;
        for (QQuickItem* item : ItemsOf(menu)) {
            if (item == nullptr) {
                layout.append("null");
            } else if (item->inherits("QQuickMenuSeparator")) {
                layout.append("-");
            } else if (const QString command =
                           item->property("commandId").toString();
                       !command.isEmpty()) {
                layout.append(command);
            } else {
                layout.append(item->objectName());
            }
        }
        return layout;
    }

    // The items of the bar by command, with the menu each is in.
    QHash<QString, QPair<QString, QObject*>> Items() {
        QHash<QString, QPair<QString, QObject*>> found;
        for (QObject* menu : Menus()) {
            for (QQuickItem* item : ItemsOf(menu)) {
                const QString command =
                    item == nullptr ? QString()
                                    : item->property("commandId").toString();
                if (!command.isEmpty()) {
                    found.insert(command,
                                 {menu->property("title").toString(), item});
                }
            }
        }
        return found;
    }

    QObject* ItemOf(const QString& command) {
        return Items().value(command).second;
    }

#ifdef Q_OS_MACOS
    // How the press of a key that a native item has went.
    enum class EMenuPress {
        // No enabled item has the key: Cocoa leaves the press to the window.
        NoItem,
        // MenuKeyFilter held the press: it went to the window, as any other.
        Window,
        // The item ran.
        Item,
    };

    // A Cmd+letter press with the native menu bar of macOS, which the
    // offscreen platform has not got: the shell's own decision of
    // MenuKeyFilter on the key-down that AppKit makes of it
    // (native_menu::HoldsKeyDown, before AppKit looks at the menu); held, the
    // key window gets the press (QTest's click stands for [NSWindow
    // sendEvent:], which needs a window server); otherwise the enabled item
    // whose key equivalent is the key (the text after the tab) runs.
    EMenuPress MenuPress(Qt::Key key, Qt::KeyboardModifiers modifiers,
                         quint16 keyCode) {
        const QString character =
            QString(QChar(static_cast<char16_t>(key))).toLower();
        if (HeldByTheMenuKeyFilter({.KeyCode = keyCode,
                                    .Characters = character,
                                    .Ignoring = character,
                                    .Modifiers = modifiers},
                                   Api_->Keymap())) {
            QTest::keyClick(QGuiApplication::focusWindow(), key, modifiers);
            return EMenuPress::Window;
        }
        const QString column = QKeySequence(QKeyCombination(modifiers, key))
                                   .toString(QKeySequence::NativeText);
        QObject* found = nullptr;
        for (QObject* menu : Menus()) {
            for (QQuickItem* item : ItemsOf(menu)) {
                const QString text = item == nullptr
                                         ? QString()
                                         : item->property("text").toString();
                if (item != nullptr && item->isEnabled() &&
                    text.section('\t', 1) == column) {
                    found = item;
                }
            }
        }
        if (found == nullptr) {
            return EMenuPress::NoItem;
        }
        QMetaObject::invokeMethod(found, "triggered");
        return EMenuPress::Item;
    }
#endif

    // Counts the runs of a command in the window (a handler of the test in
    // place of the window's).
    bool Count(const QString& command, QObject& owner, int& runs) {
        return Api_->Commands().Register(
            command, &owner, [&runs](const QJsonValue&) {
                ++runs;
                return rpc::Result(QJsonValue::Null);
            });
    }

    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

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

    // Every command of plugins.list has the menu it declares and the text of
    // its item with the key of the table in the key column; a command
    // without a key has the title alone.
    void EveryCommandHasAMenuAndTheKeysOfTheTable() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QList<Declared> commands = Commands();
        QVERIFY(commands.size() > 20);
        QVERIFY(Model() != nullptr);
        bool withKey = false;
        bool withoutKey = false;
        bool hidden = false;
        for (const Declared& command : commands) {
            QCOMPARE(Cell(command.Id, "menu").toString(), command.Menu);
            QCOMPARE(Cell(command.Id, "menuText").toString(), TextOf(command));
            (KeysOf(command.Id).isEmpty() ? withoutKey : withKey) = true;
            hidden = hidden || command.Menu == NO_MENU;
        }
        // The case would pass on a table that is empty.
        QVERIFY(withKey);
        QVERIFY(withoutKey);
        QVERIFY(hidden);
    }

#ifdef Q_OS_MACOS
    // The menu bar has an item for every command that has a menu, in that
    // menu, and the item's text is the one above; a command of no menu (the
    // cursor of the terminal and of the list) has no item. No item has an
    // Action, whose shortcut would be a Shortcut of Qt before the table.
    void TheBarHasAnItemForEveryCommand() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto items = Items();
        for (const Declared& command : Commands()) {
            const auto item = items.value(command.Id);
            if (command.Menu == NO_MENU) {
                QVERIFY2(item.second == nullptr, qPrintable(command.Id));
                continue;
            }
            QVERIFY2(item.second != nullptr, qPrintable(command.Id));
            QCOMPARE(item.first, command.Menu);
            // A toggle has the title of what it will do.
            Declared shown = command;
            if (const QString toggle = ToggleTitle(command.Id);
                !toggle.isEmpty()) {
                shown.Title = toggle;
            }
            QCOMPARE(item.second->property("text").toString(), TextOf(shown));
        }
        for (const auto& [menu, item] : items) {
            QVERIFY2(item->property("action").value<QObject*>() == nullptr,
                     qPrintable(item->property("text").toString()));
        }
        for (const QString absent :
             {"terminal.lineStart", "terminal.wordLeft", "sessions.next",
              "sessions.foldCategory"}) {
            QVERIFY2(!items.contains(absent), qPrintable(absent));
        }
    }

    // The key is in the key column, not in the title: Qt reads the text
    // after the tab as the key equivalent of the native item.
    void TheKeyIsInTheKeyColumn() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(ItemOf("layout.close")->property("text").toString(),
                 u"Close Panel\t⌘W"_s);
        QCOMPARE(ItemOf("layout.nextTab")->property("text").toString(),
                 u"Show Next Tab\t⇧⌘]"_s);
        QCOMPARE(ItemOf("shell.focusList")->property("text").toString(),
                 u"Focus Session List\t⌃\\"_s);
        QCOMPARE(ItemOf("shell.settings")->property("text").toString(),
                 u"Settings…\t⌘,"_s);
        // Copy and Paste are the window's own items, with the terminal's key.
        QCOMPARE(ItemOf("terminal.copy")->property("text").toString(),
                 u"Copy\t⌘C"_s);
        // A command without a key has no column.
        QCOMPARE(ItemOf("layout.rotate")->property("text").toString(),
                 "Rotate Split");
    }

    // The menus in the order of the bar, their items in the order of the
    // groups that the manifests declare, a separator between two groups and
    // between the items of plugins.list and the window's own.
    void TheMenusOfTheBar() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QStringList titles;
        QHash<QString, QStringList> layouts;
        for (QObject* menu : Menus()) {
            QVERIFY(menu != nullptr);
            titles.append(menu->property("title").toString());
            layouts.insert(titles.back(), Layout(menu));
        }
        QCOMPARE(titles, MENUS);
        QCOMPARE(layouts.value("roost"),
                 QStringList({"shell.about", "shell.settings"}));
        QCOMPARE(
            layouts.value("Edit"),
            QStringList({"chat.quote", "-", "layout.undo", "layout.redo", "-",
                         "cutMenuItem", "terminal.copy", "terminal.paste",
                         "deleteMenuItem", "selectAllMenuItem"}));
        QCOMPARE(
            layouts.value("View"),
            QStringList({"shell.palette", "-", "chat.open", "chat.toggleView",
                         "logs.togglePanel", "layout.toggleLists",
                         "terminal.toggleShell", "-", "chat.model",
                         "chat.effort", "chat.context", "chat.usage", "-",
                         "terminal.fontBigger", "terminal.fontSmaller",
                         "terminal.fontDefault", "-", "fullScreenMenuItem"}));
        QCOMPARE(layouts.value("Session"),
                 QStringList({"claude.newSession",
                              "sessions.newSession",
                              "-",
                              "claude.stop",
                              "claude.remove",
                              "claude.respawn",
                              "claude.respawnAll",
                              "pulls.show",
                              "sessions.pinCategory",
                              "sessions.setCategory",
                              "sessions.rename",
                              "sessions.archive",
                              "-",
                              "sessions.nextTab",
                              "sessions.nextSort",
                              "sessions.toggleArchive",
                              "sessions.toggleCompact",
                              "sessions.search",
                              "sessions.unfoldAll",
                              "-",
                              "sessions.narrower",
                              "sessions.wider",
                              "-",
                              "sessions.nextWaiting"}));
        QCOMPARE(layouts.value("Window"),
                 QStringList({"minimizeMenuItem",
                              "zoomMenuItem",
                              "-",
                              "shell.focusList",
                              "layout.focusLeft",
                              "layout.focusRight",
                              "layout.focusUp",
                              "layout.focusDown",
                              "layout.focusNext",
                              "layout.focusPrevious",
                              "-",
                              "layout.rotate",
                              "layout.swap",
                              "layout.close",
                              "layout.editLinks",
                              "layout.reset",
                              "-",
                              "layout.intoTabs",
                              "layout.outOfTabs",
                              "layout.tabLeft",
                              "layout.tabRight",
                              "layout.nextTab",
                              "layout.previousTab",
                              "-",
                              "layout.moveLeft",
                              "layout.moveRight",
                              "layout.moveUp",
                              "layout.moveDown",
                              "-",
                              "bringAllToFrontMenuItem"}));
        QCOMPARE(layouts.value("Help"),
                 QStringList({"shell.reportBug", "-", "sessions.help"}));
    }

    // A change of keymap.json changes the text of the item, at once, with no
    // mark of keymap.json in it.
    void AChangeOfKeymapJsonChangesTheText() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString command = "layout.rotate";
        QVERIFY(ItemOf(command) != nullptr);
        QVERIFY(KeysOf(command).isEmpty());
        QVERIFY(WriteKeymap(
            R"([{"key": "Ctrl+Alt+F9", "command": "layout.rotate"}])"));
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(command), "Ctrl+Alt+F9", TIMEOUT_MS);
        // The model rebuilt, the repeaters made the items again.
        QTRY_VERIFY_WITH_TIMEOUT(
            ItemOf(command) != nullptr &&
                ItemOf(command)->property("text").toString() ==
                    u"Rotate Split\t⌃⌥F9"_s,
            TIMEOUT_MS);
        // A fixed item follows too.
        QVERIFY(WriteKeymap(
            R"([{"mac": "Cmd+,", "command": null},
                {"mac": "Cmd+.", "command": "shell.settings"}])"));
        QTRY_VERIFY_WITH_TIMEOUT(
            KeysOf("shell.settings") == "Cmd+." &&
                ItemOf("shell.settings")->property("text").toString() ==
                    u"Settings…\t⌘."_s,
            TIMEOUT_MS);
    }

    // An item runs its command as a person does (`Started` is emitted by
    // runByPerson only), and once.
    void AnItemRunsItsCommandAsAPerson() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject owner;
        int runs = 0;
        QVERIFY(Count("layout.rotate", owner, runs));
        QSignalSpy started(&Api_->Commands(), SIGNAL(Started(QString)));
        QObject* const item = ItemOf("layout.rotate");
        QVERIFY(item != nullptr);
        QVERIFY(QMetaObject::invokeMethod(item, "triggered"));
        WAIT_FOR_EFFECTS();
        QCOMPARE(runs, 1);
        QCOMPARE(started.size(), 1);
        QCOMPARE(started.first().first().toString(), "layout.rotate");
    }

    // A Shortcut of Ctrl+, (Qt's Ctrl is Command on macOS): a Shortcut of Qt
    // on a key of the table. Qt asks the focus object with a shortcut
    // override before it tries one.
    QObject* StandInForTheKeyEquivalent() {
        QQmlComponent component(Engine_.get());
        component.setData(
            "import QtQuick\n"
            "Shortcut { property int fired: 0; sequence: \"Ctrl+,\";"
            " context: Qt.ApplicationShortcut; onActivated: ++fired }",
            QUrl());
        QObject* const shortcut = component.create();
        if (shortcut == nullptr) {
            qWarning("%s", qPrintable(component.errorString()));
            return nullptr;
        }
        shortcut->setParent(Window());
        return shortcut;
    }

    // Cmd+, is a key of the table and of the item "Settings…": the matcher
    // runs the command once, neither the item nor a Shortcut does.
    void CmdCommaWithTheMenuRunsTheSettingsOnce() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject owner;
        int runs = 0;
        QVERIFY(Count("shell.settings", owner, runs));
        QObject* const standIn = StandInForTheKeyEquivalent();
        QVERIFY(standIn != nullptr);
        OpenRow(1);
        QVERIFY(Terminal()->hasActiveFocus());
        QCOMPARE(MenuPress(Qt::Key_Comma, Qt::ControlModifier, MAC_COMMA),
                 EMenuPress::Window);
        QTRY_COMPARE_WITH_TIMEOUT(runs, 1, TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QCOMPARE(runs, 1);
        QCOMPARE(standIn->property("fired").toInt(), 0);
    }

    // The key moved to another command in keymap.json: Cmd+, runs that
    // command and not the settings, though a Shortcut would take it.
    void CmdCommaRebuiltInKeymapJsonRunsTheOtherCommand() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject owner;
        int settings = 0;
        int rotates = 0;
        QVERIFY(Count("shell.settings", owner, settings));
        QVERIFY(Count("layout.rotate", owner, rotates));
        QObject* const standIn = StandInForTheKeyEquivalent();
        QVERIFY(standIn != nullptr);
        QVERIFY(
            WriteKeymap(R"([{"mac": "Cmd+,", "command": "layout.rotate"}])"));
        QTRY_VERIFY_WITH_TIMEOUT(
            KeysOf("layout.rotate") == "Cmd+," &&
                !KeysOf("shell.settings").contains("Cmd+,"),
            TIMEOUT_MS);
        OpenRow(1);
        QVERIFY(Terminal()->hasActiveFocus());
        QCOMPARE(MenuPress(Qt::Key_Comma, Qt::ControlModifier, MAC_COMMA),
                 EMenuPress::Window);
        QTRY_COMPARE_WITH_TIMEOUT(rotates, 1, TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QCOMPARE(rotates, 1);
        QCOMPARE(settings, 0);
        QCOMPARE(standIn->property("fired").toInt(), 0);
    }

    // keymap.json moved the key of Close Panel to the terminal alone: the item
    // shows that key, and the key runs the command in the terminal, through the
    // table; in the list, where the table has nothing on it, the item does
    // not run either.
    void AKeyMovedToAPanelIsNotRunByTheItemElsewhere() {
        FailOnWarnings();
        QVERIFY(WriteKeymap(
            R"([{"mac": "Cmd+W", "command": null},
                {"mac": "Cmd+E", "command": "layout.close",
                 "when": "terminal.view"}])"));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf("layout.close"),
                                  "Cmd+E (terminal.view)", TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            ItemOf("layout.close")->property("text").toString(),
            u"Close Panel\t⌘E"_s, TIMEOUT_MS);
        QObject owner;
        int closes = 0;
        QVERIFY(Count("layout.close", owner, closes));
        OpenRow(1);
        QVERIFY(Terminal()->hasActiveFocus());
        QCOMPARE(MenuPress(Qt::Key_E, Qt::ControlModifier, MAC_E),
                 EMenuPress::Window);
        QTRY_COMPARE_WITH_TIMEOUT(closes, 1, TIMEOUT_MS);
        BackToList();
        QCOMPARE(MenuPress(Qt::Key_E, Qt::ControlModifier, MAC_E),
                 EMenuPress::Window);
        WAIT_FOR_EFFECTS();
        QCOMPARE(closes, 1);
    }

    // A dialog holds the keys of the table while it is open: Cmd+W there
    // neither closes through the table nor through the item.
    void AKeyThatADialogHoldsIsNotRunByTheItem() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject owner;
        int closes = 0;
        QVERIFY(Count("layout.close", owner, closes));
        OpenRow(1);
        QVERIFY(Terminal()->hasActiveFocus());
        QCOMPARE(MenuPress(Qt::Key_W, Qt::ControlModifier, MAC_W),
                 EMenuPress::Window);
        QTRY_COMPARE_WITH_TIMEOUT(closes, 1, TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(Root(), "reportBug"));
        QObject* const dialog = Root()->findChild<QObject*>("bugReportDialog");
        QVERIFY(dialog != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(dialog->property("opened").toBool() &&
                                     !Terminal()->hasActiveFocus(),
                                 TIMEOUT_MS);
        QCOMPARE(MenuPress(Qt::Key_W, Qt::ControlModifier, MAC_W),
                 EMenuPress::Window);
        WAIT_FOR_EFFECTS();
        QCOMPARE(closes, 1);
        QVERIFY(dialog->property("visible").toBool());
    }

    // Cmd+W in the settings window closes it (its Shortcut, before the
    // table), and the item "Close Panel", whose key it is, does not close a
    // panel of the main window.
    void CmdWInTheSettingsWindowClosesItNotAPanel() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject owner;
        int closes = 0;
        QVERIFY(Count("layout.close", owner, closes));
        QVERIFY(QMetaObject::invokeMethod(Root(), "openSettings",
                                          Q_ARG(QVariant, QVariant())));
        auto* const settings =
            Root()->findChild<QQuickWindow*>("settingsWindow");
        QVERIFY(settings != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(settings->isVisible(), TIMEOUT_MS);
        settings->requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(QGuiApplication::focusWindow() == settings &&
                                     QGuiApplication::focusObject() != nullptr,
                                 TIMEOUT_MS);
        QCOMPARE(MenuPress(Qt::Key_W, Qt::ControlModifier, MAC_W),
                 EMenuPress::Window);
        QTRY_VERIFY_WITH_TIMEOUT(!settings->isVisible(), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QCOMPARE(closes, 0);
    }

    // The same for the About window: Cmd+W closes it, not a panel of the main
    // window (the window reads its Shortcut before the table).
    void CmdWInTheAboutWindowClosesItNotAPanel() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject owner;
        int closes = 0;
        QVERIFY(Count("layout.close", owner, closes));
        QVERIFY(QMetaObject::invokeMethod(Root(), "openAbout"));
        auto* const about = Root()->findChild<QQuickWindow*>("aboutWindow");
        QVERIFY(about != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(about->isVisible(), TIMEOUT_MS);
        about->requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(QGuiApplication::focusWindow() == about &&
                                     QGuiApplication::focusObject() != nullptr,
                                 TIMEOUT_MS);
        QCOMPARE(MenuPress(Qt::Key_W, Qt::ControlModifier, MAC_W),
                 EMenuPress::Window);
        QTRY_VERIFY_WITH_TIMEOUT(!about->isVisible(), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QCOMPARE(closes, 0);
    }
#endif

    // The tooltip of a toolbar button is the key of its command in the table
    // (the button is in the window on every platform, it shows off macOS);
    // a command without a key on the platform has no tooltip.
    void TheToolbarTooltipCarriesTheKey() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QList<QPair<QString, QString>> buttons{
            {"commandCenter", "shell.palette"},
            {"settingsButton", "shell.settings"},
            {"reportBugButton", "shell.reportBug"},
            {"aboutButton", "shell.about"},
        };
        bool withKey = false;
        for (const auto& [name, command] : buttons) {
            auto* const button = Root()->findChild<QQuickItem*>(name);
            QVERIFY2(button != nullptr, qPrintable(name));
            const QString keys = KeysOf(command);
            // The field of the palette says what it does, then the key and
            // what the key opens (CommandCenter.qml); a button has the key.
            QString expected = keys;
            if (name == "commandCenter" && !keys.isEmpty()) {
                expected = QQmlProperty(button, "text").read().toString() +
                           QStringLiteral(" · ") + keys +
                           (QQmlProperty(button, "sessions").read().toBool()
                                ? QStringLiteral(" commands")
                                : QString());
            }
            QCOMPARE(QQmlProperty(button, "ToolTip.text", qmlContext(button))
                         .read()
                         .toString(),
                     expected);
            QCOMPARE(QQmlProperty(button, "key").read().toString(), keys);
            withKey = withKey || !keys.isEmpty();
        }
        QVERIFY(withKey);

        // The plate of a toolbar button is 34 wide at least, not the 64 of a
        // form button.
        for (const char* name :
             {"settingsButton", "reportBugButton", "aboutButton"}) {
            auto* const button = Root()->findChild<QQuickItem*>(name);
            auto* const plate =
                button->property("background").value<QQuickItem*>();
            QCOMPARE(plate->implicitWidth(), 34.0);
        }

        // A change of keymap.json shows in the tooltip.
        QVERIFY(WriteKeymap(
            R"([{"key": "Ctrl+Alt+F7", "command": "shell.about"}])"));
        auto* const about = Root()->findChild<QQuickItem*>("aboutButton");
        QTRY_VERIFY_WITH_TIMEOUT(KeysOf("shell.about").contains("Ctrl+Alt+F7"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            QQmlProperty(about, "ToolTip.text", qmlContext(about))
                .read()
                .toString(),
            KeysOf("shell.about"), TIMEOUT_MS);
    }
};

QTEST_MAIN(MenuBarTest)
#include "menu_bar_test.moc"
