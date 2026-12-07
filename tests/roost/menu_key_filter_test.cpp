// The keys that the shell's MenuKeyFilter hands to the key window before
// AppKit looks for a menu item with them (native_menu::HoldsKeyDown), decided
// on key-downs of AppKit as the keyboard makes them, with the window's table
// from the real roostd and the built-in plugins. A key of the table is held
// whatever form AppKit gives it: with Shift (the item has the letter in lower
// case), Backspace (0x7F in the event, 0x08 in the item), with Option (the
// typed character is another), on the Russian layout (the letter by its
// position). A key the table does not bind keeps its item. HOME, ROOST_SOCKET
// and ROOST_CONFIG are temporary. The hand-on to the key window itself needs
// a window server: the GUI tests.

#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QSaveFile>
#include <QTest>

#include <optional>

#include "helpers/key_down_macos.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "terminal/physical_keys.hpp"

using namespace roost;
using namespace roost::testing;
using namespace Qt::StringLiterals;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// Virtual key codes of the keyboard (kVK_ANSI_*, kVK_Delete of Carbon's
// Events.h).
constexpr quint16 MAC_C = 0x08;
constexpr quint16 MAC_D = 0x02;
constexpr quint16 MAC_E = 0x0E;
constexpr quint16 MAC_J = 0x26;
constexpr quint16 MAC_SLASH = 0x2C;
constexpr quint16 MAC_Q = 0x0C;
constexpr quint16 MAC_Y = 0x10;
constexpr quint16 MAC_Z = 0x06;
constexpr quint16 MAC_RIGHT_BRACKET = 0x1E;
constexpr quint16 MAC_BACKSPACE = 0x33;

// Qt's names of the Mac's modifiers: Control is the Command key, Alt the
// Option key.
constexpr Qt::KeyboardModifiers CMD = Qt::ControlModifier;
constexpr Qt::KeyboardModifiers CMD_SHIFT =
    Qt::ControlModifier | Qt::ShiftModifier;
constexpr Qt::KeyboardModifiers CMD_OPTION =
    Qt::ControlModifier | Qt::AltModifier;

}  // namespace

class MenuKeyFilterTest : public SessionsWindow {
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

    // The keys of the table on macOS, as keymap.json writes them.
    QStringList MacKeysOf(const QString& command) {
        QStringList keys;
        for (const QJsonValue& value :
             Api_->Keymap().Table().value("bindings").toArray()) {
            const QJsonObject binding = value.toObject();
            if (binding.value("command").toString() == command) {
                keys.append(binding.value("key").toString());
            }
        }
        return keys;
    }

    bool Held(const KeyDown& key) {
        return HeldByTheMenuKeyFilter(key, Api_->Keymap());
    }

    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

private slots:
    void init() {
        // A layout is observed in a static of the process: every case starts
        // on a Latin one, told by the presses only (no answer of the OS, as
        // without OsLayoutWatch).
        SetOsLayout(ELayoutScript::Unknown);
        SetNonLatinLayout(false);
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
        SetOsLayout(ELayoutScript::Unknown);
        SetNonLatinLayout(false);
    }

    void AKeyOfTheTableIsHeldInTheFormAppKitGivesIt_data() {
        QTest::addColumn<QString>("command");
        QTest::addColumn<QString>("key");
        QTest::addColumn<quint16>("keyCode");
        QTest::addColumn<QString>("characters");
        QTest::addColumn<QString>("ignoring");
        QTest::addColumn<Qt::KeyboardModifiers>("modifiers");
        // Shift: the letter in upper case in the event, in lower case in the
        // item.
        QTest::newRow("Cmd+Shift+D") << "layout.splitDown" << "Cmd+Shift+D"
                                     << MAC_D << "D" << "D" << CMD_SHIFT;
        // Option: the typed character is another (Ω), the key is Z.
        QTest::newRow("Cmd+Alt+Z") << "layout.undo" << "Cmd+Alt+Z" << MAC_Z
                                   << u"Ω"_s << "z" << CMD_OPTION;
        // Option with Shift: the typed character (¸) is no letter, so the
        // position of the key does not name it; the key is the one without
        // the modifiers but Shift, Z.
        QTest::newRow("Cmd+Alt+Shift+Z")
            << "layout.redo" << "Cmd+Alt+Shift+Z" << MAC_Z << u"¸"_s << "Z"
            << (CMD_OPTION | Qt::ShiftModifier);
        // Backspace: the delete character in the event.
        QTest::newRow("Cmd+Backspace")
            << "sessions.archive" << "Cmd+Backspace" << MAC_BACKSPACE << "\x7f"
            << "\x7f" << CMD;
        QTest::newRow("Cmd+Shift+Backspace")
            << "claude.remove" << "Cmd+Shift+Backspace" << MAC_BACKSPACE
            << "\x7f" << "\x7f" << CMD_SHIFT;
        // Shift on a symbol: the shifted character in the event.
        QTest::newRow("Cmd+Shift+]")
            << "layout.nextTab" << "Cmd+Shift+]" << MAC_RIGHT_BRACKET << "}"
            << "}" << CMD_SHIFT;
        // A plain letter, which Qt's own check of the menu found too.
        QTest::newRow("Cmd+C") << "terminal.copy" << "Cmd+C" << MAC_C << "c"
                               << "c" << CMD;
    }

    // A key of the table goes to the window, in any panel type: there the
    // matcher decides it. The key is the table's (the case would pass on
    // another table).
    void AKeyOfTheTableIsHeldInTheFormAppKitGivesIt() {
        QFETCH(QString, command);
        QFETCH(QString, key);
        QFETCH(quint16, keyCode);
        QFETCH(QString, characters);
        QFETCH(QString, ignoring);
        QFETCH(Qt::KeyboardModifiers, modifiers);
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY2(MacKeysOf(command).contains(key),
                 qPrintable(MacKeysOf(command).join(", ")));
        QVERIFY(Held({.KeyCode = keyCode,
                      .Characters = characters,
                      .Ignoring = ignoring,
                      .Modifiers = modifiers}));
    }

    // Cmd+Q is no key of the table: the item "Quit" keeps it. So does a key
    // that keymap.json took from the table.
    void AKeyTheTableDoesNotBindKeepsItsItem() {
        FailOnWarnings();
        QVERIFY(WriteKeymap(R"([{"mac": "Cmd+D", "command": null}])"));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(MacKeysOf("layout.splitRight").isEmpty());
        QVERIFY(!Held({.KeyCode = MAC_Q,
                       .Characters = "q",
                       .Ignoring = "q",
                       .Modifiers = CMD}));
        QVERIFY(!Held({.KeyCode = MAC_D,
                       .Characters = "d",
                       .Ignoring = "d",
                       .Modifiers = CMD}));
        // A key the table has with other modifiers only.
        QVERIFY(!Held({.KeyCode = MAC_E,
                       .Characters = u"´"_s,
                       .Ignoring = "e",
                       .Modifiers = CMD_OPTION}));
    }

    // A key that keymap.json gives a command is held at once, with Shift too.
    void AKeyOfKeymapJsonIsHeld() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const KeyDown cmdShiftY{.KeyCode = MAC_Y,
                                .Characters = "Y",
                                .Ignoring = "Y",
                                .Modifiers = CMD_SHIFT};
        QVERIFY(!Held(cmdShiftY));
        QVERIFY(WriteKeymap(
            R"([{"mac": "Cmd+Shift+Y", "command": "layout.rotate"}])"));
        QTRY_COMPARE_WITH_TIMEOUT(MacKeysOf("layout.rotate"),
                                  QStringList{"Cmd+Shift+Y"}, TIMEOUT_MS);
        QVERIFY(Held(cmdShiftY));
    }

    // On the Russian layout Cmd+D types в: the letter is named by its
    // position, as the matcher names it, and the key is held; Cmd+Q there (й)
    // keeps the item "Quit".
    void ALetterOnTheRussianLayoutIsHeldByItsPosition() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Held({.KeyCode = MAC_D,
                      .Characters = u"в"_s,
                      .Ignoring = u"в"_s,
                      .Modifiers = CMD}));
        QVERIFY(Held({.KeyCode = MAC_D,
                      .Characters = u"В"_s,
                      .Ignoring = u"В"_s,
                      .Modifiers = CMD_SHIFT}));
        QVERIFY(!Held({.KeyCode = MAC_Q,
                       .Characters = u"й"_s,
                       .Ignoring = u"й"_s,
                       .Modifiers = CMD}));
    }

    // AppKit does not move the key equivalent of an item to another key on
    // another layout: an item put in a menu, and the items of the submenu of
    // one, have its localization off (a new item has it on).
    void AnItemKeepsItsKeyEquivalentOnEveryLayout() {
        QCOMPARE(ItemsThatLocalizeKeyEquivalents(), QStringList{"new"});
    }

    // The layout is told by the presses the filter sees, before the window
    // sees them: after a Cyrillic letter the US slash key, which types "."
    // there, is Cmd+/ by its position, as KeyMatcher names it.
    void ASymbolKeyAfterARussianLetterIsHeldByItsPosition() {
        FailOnWarnings();
        QVERIFY(
            WriteKeymap(R"([{"mac": "Cmd+/", "command": "layout.rotate"}])"));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(MacKeysOf("layout.rotate"),
                                  QStringList{"Cmd+/"}, TIMEOUT_MS);
        // A plain letter, not bound: what the filter sees of the layout.
        QVERIFY(!Held({.KeyCode = MAC_J,
                       .Characters = u"о"_s,
                       .Ignoring = u"о"_s,
                       .Modifiers = Qt::NoModifier}));
        QVERIFY(Held({.KeyCode = MAC_SLASH,
                      .Characters = ".",
                      .Ignoring = ".",
                      .Modifiers = CMD}));
    }
};

QTEST_MAIN(MenuKeyFilterTest)
#include "menu_key_filter_test.moc"
