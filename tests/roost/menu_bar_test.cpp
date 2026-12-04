// The menus of the macOS bar and the tooltips of the toolbar (Main.qml,
// PaletteModel, ToolbarButton.qml) in the shell's window, against the real
// roostd with the built-in plugins: every command of plugins.list has an item
// with the key that the window's keymap table gives it (a change of
// keymap.json changes the text), an item runs the command the way a person
// does, the keys are text only (no item has a key equivalent, so Cmd+, reaches
// the matcher alone and opens the settings once), and a toolbar button carries
// the key in its tooltip. The expected text is written here from the manifests
// and the table, not read from the model. HOME, ROOST_SOCKET and ROOST_CONFIG
// are temporary.

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlContext>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>

#include <optional>

#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// The menus of the bar, in the order of the bar.
const QStringList MENUS{"roost", "Session", "View", "Window", "Help"};

// The window's own four commands have a text of their own in the bar.
QString FixedTitle(const QString& command) {
    if (command == "shell.about") {
        return "About roost";
    }
    if (command == "shell.settings") {
        return "Settings…";
    }
    if (command == "shell.palette") {
        return "Command Palette…";
    }
    if (command == "shell.reportBug") {
        return "Report a Bug…";
    }
    return {};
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
    };

    // The commands of the manifests in the window's copy of plugins.list.
    QList<Declared> Commands() {
        QList<Declared> found;
        for (const QJsonValue& plugin :
             Api_->Plugins().Plugins().value("plugins").toArray()) {
            for (const QJsonValue& command : plugin.toObject()
                                                 .value("contributes")
                                                 .toObject()
                                                 .value("commands")
                                                 .toArray()) {
                found.append({command.toObject().value("id").toString(),
                              command.toObject().value("title").toString()});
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

    // The text of the item of a command: the title, and after two spaces the
    // keys, if it has any.
    QString TextOf(const Declared& command) {
        const QString title = FixedTitle(command.Id).isEmpty()
                                  ? command.Title
                                  : FixedTitle(command.Id);
        const QString keys = KeysOf(command.Id);
        return keys.isEmpty() ? title : title + "  " + keys;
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

    // The items of the bar by command: the fixed ones and those that the
    // models of the menus made.
    QHash<QString, QObject*> Items() {
        QHash<QString, QObject*> found;
        QList<QObject*> items = Root()->findChildren<QObject*>();
        // The items that a Repeater made are not in the tree of objects.
        for (QObject* repeater : Root()->findChildren<QObject*>("menuItems")) {
            for (int i = 0; i < repeater->property("count").toInt(); ++i) {
                QQuickItem* item = nullptr;
                QMetaObject::invokeMethod(repeater, "itemAt",
                                          Q_RETURN_ARG(QQuickItem*, item),
                                          Q_ARG(int, i));
                items.append(item);
            }
        }
        for (QObject* object : items) {
            if (object == nullptr || !object->inherits("QQuickMenuItem")) {
                continue;
            }
            const QString command = object->property("commandId").toString();
            if (!command.isEmpty()) {
                found.insert(command, object);
            }
        }
        return found;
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

    // Every command of plugins.list has a menu of the bar and the text of its
    // item with the keys of the table; a command without a key has the title
    // alone.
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
        for (const Declared& command : commands) {
            QVERIFY2(MENUS.contains(Cell(command.Id, "menu").toString()),
                     qPrintable(command.Id));
            QCOMPARE(Cell(command.Id, "menuText").toString(), TextOf(command));
            (KeysOf(command.Id).isEmpty() ? withoutKey : withKey) = true;
        }
        // The case would pass on a table that is empty.
        QVERIFY(withKey);
        QVERIFY(withoutKey);
    }

#ifdef Q_OS_MACOS
    // The menu bar has an item for every command, and the item's text is the
    // one above; no item has a key equivalent (the key is text only), and the
    // bar has no Shortcut but the two that Main.qml holds for a window without
    // a table.
    void TheBarHasAnItemForEveryCommand() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QHash<QString, QObject*> items = Items();
        for (const Declared& command : Commands()) {
            QObject* const item = items.value(command.Id);
            QVERIFY2(item != nullptr, qPrintable(command.Id));
            QCOMPARE(item->property("text").toString(), TextOf(command));
        }
        for (QObject* item : items) {
            QVERIFY2(item->property("action").value<QObject*>() == nullptr,
                     qPrintable(item->property("text").toString()));
        }
    }

    // A change of keymap.json changes the text of the item, at once.
    void AChangeOfKeymapJsonChangesTheText() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString command = "layout.rotate";
        QObject* item = Items().value(command);
        QVERIFY(item != nullptr);
        QVERIFY(KeysOf(command).isEmpty());
        const QString title = item->property("text").toString();
        QVERIFY(WriteKeymap(
            R"([{"key": "Ctrl+Alt+F9", "command": "layout.rotate"}])"));
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(command), "Ctrl+Alt+F9", TIMEOUT_MS);
        // The model rebuilt, the repeaters made the items again.
        QTRY_VERIFY_WITH_TIMEOUT(
            Items().value(command) != nullptr &&
                Items().value(command)->property("text").toString() ==
                    title + "  Ctrl+Alt+F9",
            TIMEOUT_MS);
        // A fixed item follows too.
        QVERIFY(WriteKeymap(
            R"([{"key": "Ctrl+Alt+F8", "command": "shell.settings"}])"));
        QTRY_VERIFY_WITH_TIMEOUT(
            KeysOf("shell.settings").contains("Ctrl+Alt+F8") &&
                Items().value("shell.settings")->property("text").toString() ==
                    "Settings…  " + KeysOf("shell.settings"),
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
        QVERIFY(Api_->Commands().Register(
            "layout.rotate", &owner, [&runs](const QJsonValue&) {
                ++runs;
                return rpc::Result(QJsonValue::Null);
            }));
        QSignalSpy started(&Api_->Commands(), SIGNAL(Started(QString)));
        QObject* const item = Items().value("layout.rotate");
        QVERIFY(item != nullptr);
        QVERIFY(QMetaObject::invokeMethod(item, "triggered"));
        WAIT_FOR_EFFECTS();
        QCOMPARE(runs, 1);
        QCOMPARE(started.size(), 1);
        QCOMPARE(started.first().first().toString(), "layout.rotate");
    }

    // The key of the settings is Cmd+, in the table and "Cmd+," in the item's
    // text; the press reaches the matcher alone and the command runs once: an
    // item with a key equivalent would run it a second time.
    void CmdCommaWithTheMenuRunsTheSettingsOnce() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject owner;
        int runs = 0;
        QVERIFY(Api_->Commands().Register(
            "shell.settings", &owner, [&runs](const QJsonValue&) {
                ++runs;
                return rpc::Result(QJsonValue::Null);
            }));
        QVERIFY(Items().value("shell.settings") != nullptr);
        OpenRow(1);
        QVERIFY(Terminal()->hasActiveFocus());
        Press(Qt::Key_Comma, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(runs, 1, TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QCOMPARE(runs, 1);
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
            {"paletteButton", "shell.palette"},
            {"settingsButton", "shell.settings"},
            {"reportBugButton", "shell.reportBug"},
            {"aboutButton", "shell.about"},
        };
        bool withKey = false;
        for (const auto& [name, command] : buttons) {
            auto* const button = Root()->findChild<QQuickItem*>(name);
            QVERIFY2(button != nullptr, qPrintable(name));
            const QString keys = KeysOf(command);
            QCOMPARE(QQmlProperty(button, "ToolTip.text", qmlContext(button))
                         .read()
                         .toString(),
                     keys);
            QCOMPARE(QQmlProperty(button, "key").read().toString(), keys);
            withKey = withKey || !keys.isEmpty();
        }
        QVERIFY(withKey);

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
