// PaletteModel::BuildEntries on hand-written plugins.list and keymap tables:
// the mark "captures input" for both platforms, whatever the host, the text
// of the conflicts, and the place of a command in the macOS menu bar (its
// menu, group and title, the key of the key column). Pure data: no window, no
// daemon.

#include <QJsonArray>
#include <QJsonObject>
#include <QKeySequence>
#include <QTest>

#include <vector>

#include "roost/palette_model.hpp"

using namespace roost;
using namespace Qt::StringLiterals;

namespace {

QJsonObject Plugin(const QString& id, const QStringList& commands,
                   const QJsonArray& keybindings = {}) {
    QJsonArray declared;
    for (const QString& command : commands) {
        declared.append(QJsonObject{{"id", command}, {"title", command}});
    }
    return {{"id", id},
            {"contributes", QJsonObject{{"commands", declared},
                                        {"keybindings", keybindings}}}};
}

// A plugin whose commands are declared as written (with menu, menuGroup,
// menuTitle).
QJsonObject PluginOf(const QString& id, const QJsonArray& commands) {
    return {{"id", id}, {"contributes", QJsonObject{{"commands", commands}}}};
}

// The key column of the menu for a key of the table, as Qt writes the key
// equivalent of a native item: QKeySequence's own parse of the text, with the
// names of macOS's modifiers made Qt's there (Qt's Control is Command, its
// Meta the Control key).
QString Column(QString key, EPlatform platform) {
    if (platform == EPlatform::Mac) {
        key.replace("Ctrl", "Meta").replace("Cmd", "Ctrl");
    }
    return QKeySequence::fromString(key, QKeySequence::PortableText)
        .toString(QKeySequence::NativeText);
}

QJsonObject Contribution(const QString& command, const QString& key) {
    return {{"command", command}, {"key", key}};
}

QJsonObject Row(const QString& key, const QString& command,
                const QString& source, const QString& when = {}) {
    QJsonObject row{{"key", key}, {"command", command}, {"source", source}};
    if (!when.isEmpty()) {
        row.insert("when", when);
    }
    return row;
}

QJsonObject Plugins(const QJsonArray& plugins) {
    return {{"plugins", plugins}};
}

QJsonObject Table(const QJsonArray& bindings) {
    return {{"bindings", bindings}};
}

const PaletteModel::Entry* Find(const std::vector<PaletteModel::Entry>& entries,
                                const QString& command) {
    for (const PaletteModel::Entry& entry : entries) {
        if (entry.CommandId == command) {
            return &entry;
        }
    }
    return nullptr;
}

int Count(const QString& text, const QString& part) {
    return static_cast<int>(text.count(part));
}

}  // namespace

class PaletteEntriesTest : public QObject {
    Q_OBJECT

private slots:
    // Ctrl with a letter and, on macOS, Alt with a letter are what the
    // terminal needs, if the key is active in the terminal.
    void CapturesInput_data() {
        QTest::addColumn<int>("platform");
        QTest::addColumn<QString>("key");
        QTest::addColumn<QString>("when");
        QTest::addColumn<bool>("captures");

        const int mac = static_cast<int>(EPlatform::Mac);
        const int linux = static_cast<int>(EPlatform::Linux);
        QTest::newRow("mac Alt+K") << mac << "Alt+K" << "" << true;
        QTest::newRow("linux Alt+K") << linux << "Alt+K" << "" << false;
        QTest::newRow("linux Ctrl+K") << linux << "Ctrl+K" << "" << true;
        QTest::newRow("mac Ctrl+K") << mac << "Ctrl+K" << "" << true;
        QTest::newRow("linux Ctrl+K in the terminal")
            << linux << "Ctrl+K" << "terminal.view" << true;
        QTest::newRow("mac Alt+K in the terminal")
            << mac << "Alt+K" << "terminal.view" << true;
        QTest::newRow("linux Ctrl+K in another panel")
            << linux << "Ctrl+K" << "sessions.list" << false;
        QTest::newRow("mac Alt+K in another panel")
            << mac << "Alt+K" << "sessions.list" << false;
        QTest::newRow("linux Ctrl+Backslash")
            << linux << "Ctrl+\\" << "" << false;
        QTest::newRow("mac Alt+Backslash") << mac << "Alt+\\" << "" << false;
        QTest::newRow("mac Cmd+K") << mac << "Cmd+K" << "" << false;
        QTest::newRow("mac Cmd+Alt+Z") << mac << "Cmd+Alt+Z" << "" << false;
        QTest::newRow("mac Alt+Left in the terminal")
            << mac << "Alt+Left" << "terminal.view" << true;
        QTest::newRow("mac Cmd+Left in the terminal")
            << mac << "Cmd+Left" << "terminal.view" << true;
        QTest::newRow("mac Cmd+Backspace in the terminal")
            << mac << "Cmd+Backspace" << "terminal.view" << true;
        QTest::newRow("linux Ctrl+Left") << linux << "Ctrl+Left" << "" << true;
        QTest::newRow("mac Alt+Left in another panel")
            << mac << "Alt+Left" << "sessions.list" << false;
        QTest::newRow("mac Shift+Left in the terminal")
            << mac << "Shift+Left" << "terminal.view" << false;
        QTest::newRow("mac Cmd+PageUp in the terminal")
            << mac << "Cmd+PageUp" << "terminal.view" << false;
    }

    void CapturesInput() {
        QFETCH(int, platform);
        QFETCH(QString, key);
        QFETCH(QString, when);
        QFETCH(bool, captures);
        const auto entries =
            PaletteModel::BuildEntries(Plugins({Plugin("pa", {"pa.run"})}),
                                       Table({Row(key, "pa.run", "pa", when)}),
                                       static_cast<EPlatform>(platform));
        const PaletteModel::Entry* entry = Find(entries, "pa.run");
        QVERIFY(entry != nullptr);
        QCOMPARE(entry->CapturesInput, captures);
    }

    // A command with a key that captures and one that does not is marked.
    void OneKeyOfTwoIsEnoughToCapture() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.run"})}),
            Table({Row("Ctrl+K", "pa.run", "pa", "sessions.list"),
                   Row("Ctrl+J", "pa.run", "pa")}),
            EPlatform::Linux);
        QCOMPARE(Find(entries, "pa.run")->CapturesInput, true);
    }

    // Three plugins bind one key: the one loaded first keeps it. Each row of
    // the conflict says it once, and names every plugin once.
    void AConflictOfThreeNamesEveryLoserOnce() {
        const QString key = "Ctrl+Alt+K";
        const auto entries = PaletteModel::BuildEntries(
            Plugins(
                {Plugin("pa", {"pa.one"}, {Contribution("pa.one", key)}),
                 Plugin("pb", {"pb.two"}, {Contribution("pb.two", key)}),
                 Plugin("pc", {"pc.three"}, {Contribution("pc.three", key)})}),
            Table({Row(key, "pa.one", "pa")}), EPlatform::Linux);
        const QString text =
            "Ctrl+Alt+K is bound by pa, pb and pc: pa keeps it, pb and pc "
            "are ignored";
        for (const QString& command : {"pa.one", "pb.two", "pc.three"}) {
            const PaletteModel::Entry* entry = Find(entries, command);
            QVERIFY(entry != nullptr);
            QCOMPARE(entry->Conflict, text);
        }
    }

    // A loser with two commands on the key is named once, and both of its
    // rows have the sentence.
    void ALoserOfTwoCommandsIsNamedOnce() {
        const QString key = "Ctrl+Alt+K";
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.one"}, {Contribution("pa.one", key)}),
                     Plugin("pb", {"pb.two", "pb.three"},
                            {Contribution("pb.two", key),
                             Contribution("pb.three", key)})}),
            Table({Row(key, "pa.one", "pa")}), EPlatform::Linux);
        for (const QString& command : {"pa.one", "pb.two", "pb.three"}) {
            const QString text = Find(entries, command)->Conflict;
            QCOMPARE(Count(text, "pb is ignored"), 1);
            QCOMPARE(Count(text, "is bound by"), 1);
        }
    }

    // The key is the same but the panel differs: two conflicts, two
    // sentences.
    void TwoKeysTwoSentences() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.one"},
                            {Contribution("pa.one", "Ctrl+Alt+K"),
                             Contribution("pa.one", "Ctrl+Alt+J")}),
                     Plugin("pb", {"pb.two"},
                            {Contribution("pb.two", "Ctrl+Alt+K"),
                             Contribution("pb.two", "Ctrl+Alt+J")})}),
            Table({Row("Ctrl+Alt+K", "pa.one", "pa"),
                   Row("Ctrl+Alt+J", "pa.one", "pa")}),
            EPlatform::Linux);
        const QString text = Find(entries, "pb.two")->Conflict;
        QCOMPARE(Count(text, "is bound by"), 2);
        QVERIFY(text.contains("Ctrl+Alt+K is bound by pa and pb"));
        QVERIFY(text.contains("Ctrl+Alt+J is bound by pa and pb"));
    }

    // A key for any panel that a key of a panel type has too: the first row is
    // marked, with the panel and the command that has the key there. The row
    // of the panel key is not marked, nor is a key nobody holds in a panel.
    void AKeyShadowedByAPanelKeyIsMarked() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.any", "pa.panel", "pa.free"})}),
            Table({Row("Ctrl+Alt+L", "pa.any", "pa"),
                   Row("Ctrl+Alt+L", "pa.panel", "pa", "sessions.list"),
                   Row("Ctrl+Alt+F", "pa.free", "pa")}),
            EPlatform::Linux);
        QCOMPARE(Find(entries, "pa.any")->Shadowed,
                 "Ctrl+Alt+L is shadowed in sessions.list by pa.panel");
        QCOMPARE(Find(entries, "pa.panel")->Shadowed, "");
        QCOMPARE(Find(entries, "pa.free")->Shadowed, "");
    }

    // The keys are compared in the form the window compares them in, and
    // every panel that has the key is named.
    void TheShadowIsFoundInEverySpellingAndPanel() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.any", "pa.one", "pa.two"})}),
            Table({Row("Ctrl+Shift+=", "pa.any", "pa"),
                   Row("Ctrl++", "pa.one", "pa", "terminal.view"),
                   Row("Ctrl+Shift+=", "pa.two", "user", "sessions.list")}),
            EPlatform::Linux);
        QCOMPARE(Find(entries, "pa.any")->Shadowed,
                 "Ctrl+Shift+= is shadowed in terminal.view by pa.one; "
                 "Ctrl+Shift+= is shadowed in sessions.list by pa.two");
    }

    // The key of the same command for a panel type shadows nothing.
    void TheSameCommandInAPanelShadowsNothing() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.any"})}),
            Table({Row("Ctrl+Alt+L", "pa.any", "pa"),
                   Row("Ctrl+Alt+L", "pa.any", "pa", "sessions.list")}),
            EPlatform::Linux);
        QCOMPARE(Find(entries, "pa.any")->Shadowed, "");
    }

    // Each key of a command is shown with its panel: the same key in the list
    // and in any panel are two items, not "Ctrl+Alt+L, Ctrl+Alt+L".
    void EveryKeyIsShownWithItsPanel() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.one"})}),
            Table({Row("Ctrl+Alt+L", "pa.one", "pa", "sessions.list"),
                   Row("Ctrl+Alt+L", "pa.one", "pa"),
                   Row("Ctrl+Alt+J", "pa.one", "user", "terminal.view")}),
            EPlatform::Linux);
        QCOMPARE(Find(entries, "pa.one")->Key,
                 "Ctrl+Alt+L (sessions.list), Ctrl+Alt+L, "
                 "Ctrl+Alt+J (terminal.view)");
    }

    // The text of a menu item: the title, a tab and one key, which Qt puts in
    // the key column of the native item: the first key without a panel type.
    // A command without a key has the title alone.
    void TheMenuTextHasOneKeyAfterATab() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.one", "pa.two"})}),
            Table({Row("Ctrl+Alt+L", "pa.one", "pa", "sessions.list"),
                   Row("Ctrl+Alt+J", "pa.one", "pa"),
                   Row("Ctrl+Alt+K", "pa.one", "pa")}),
            EPlatform::Linux);
        const QString column = Column("Ctrl+Alt+J", EPlatform::Linux);
        QVERIFY(!column.isEmpty());
        QCOMPARE(Find(entries, "pa.one")->MenuKey, column);
        QCOMPARE(Find(entries, "pa.one")->MenuText, "pa.one\t" + column);
        QCOMPARE(Find(entries, "pa.two")->MenuText, "pa.two");
    }

    // A command whose keys all have a panel type shows the first of them.
    void TheKeyOfAPanelIsShownWhenThereIsNoOther() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.one"})}),
            Table({Row("Ctrl+Alt+L", "pa.one", "pa", "sessions.list"),
                   Row("Ctrl+Alt+J", "pa.one", "pa", "terminal.view")}),
            EPlatform::Linux);
        QCOMPARE(Find(entries, "pa.one")->MenuText,
                 "pa.one\t" + Column("Ctrl+Alt+L", EPlatform::Linux));
    }

    // Delete (the forward delete) is no key of the column: the native item
    // would have the Backspace key's equivalent. The next key that the column
    // can show is there, a key of a panel too; the palette keeps every key.
    void AKeyWithoutAnEquivalentOfItsOwnIsNotInTheColumn() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.delete", "pa.both"})}),
            Table({Row("Cmd+Alt+Delete", "pa.delete", "pa"),
                   Row("Cmd+Alt+Delete", "pa.both", "pa"),
                   Row("Cmd+Alt+J", "pa.both", "pa", "terminal.view")}),
            EPlatform::Mac);
        QCOMPARE(Find(entries, "pa.delete")->MenuKey, QString());
        QCOMPARE(Find(entries, "pa.delete")->MenuText, "pa.delete");
        QCOMPARE(Find(entries, "pa.delete")->Key, "Cmd+Alt+Delete");
        QCOMPARE(Find(entries, "pa.both")->MenuKey,
                 Column("Cmd+Alt+J", EPlatform::Mac));
    }

    // On Linux Qt draws the menus itself: Delete has nothing to be confused
    // with, and the column shows it.
    void DeleteIsInTheColumnOfLinux() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.delete"})}),
            Table({Row("Ctrl+Shift+Delete", "pa.delete", "pa")}),
            EPlatform::Linux);
        QVERIFY(!Find(entries, "pa.delete")->MenuKey.isEmpty());
        QCOMPARE(Find(entries, "pa.delete")->MenuKey,
                 Column("Ctrl+Shift+Delete", EPlatform::Linux));
    }

    // On macOS the key column has the glyphs of the menus of macOS, Command
    // and Control in their places.
    void TheKeyColumnOfMacOSHasItsGlyphs() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.split", "pa.list", "pa.tab"})}),
            Table({Row("Cmd+Shift+D", "pa.split", "pa"),
                   Row("Ctrl+\\", "pa.list", "pa"),
                   Row("Cmd+Shift+]", "pa.tab", "pa")}),
            EPlatform::Mac);
        QCOMPARE(Find(entries, "pa.split")->MenuKey,
                 Column("Cmd+Shift+D", EPlatform::Mac));
        QCOMPARE(Find(entries, "pa.list")->MenuKey,
                 Column("Ctrl+\\", EPlatform::Mac));
        QCOMPARE(Find(entries, "pa.tab")->MenuKey,
                 Column("Cmd+Shift+]", EPlatform::Mac));
#ifdef Q_OS_MACOS
        QCOMPARE(Find(entries, "pa.split")->MenuKey, u"⇧⌘D"_s);
        QCOMPARE(Find(entries, "pa.list")->MenuKey, u"⌃\\"_s);
#endif
    }

    // The marks of the palette are the palette's: the title of the item has
    // none of them (a key of keymap.json, a conflict for the winner and the
    // loser, a shadowed key), though the palette's row has.
    void TheMenuTextHasNoMarksOfThePalette() {
        const QString key = "Ctrl+Alt+K";
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.one"}, {Contribution("pa.one", key)}),
                     Plugin("pb", {"pb.two"}, {Contribution("pb.two", key)}),
                     Plugin("pc", {"pc.three", "pc.any", "pc.panel"})}),
            Table({Row(key, "pa.one", "pa"),
                   Row("Ctrl+Alt+M", "pc.three", "user"),
                   Row("Ctrl+Alt+L", "pc.any", "pc"),
                   Row("Ctrl+Alt+L", "pc.panel", "pc", "sessions.list")}),
            EPlatform::Linux);
        QVERIFY(!Find(entries, "pa.one")->Conflict.isEmpty());
        QVERIFY(!Find(entries, "pb.two")->Conflict.isEmpty());
        QVERIFY(Find(entries, "pc.three")->Overridden);
        QVERIFY(!Find(entries, "pc.any")->Shadowed.isEmpty());
        QCOMPARE(Find(entries, "pa.one")->MenuText,
                 "pa.one\t" + Column(key, EPlatform::Linux));
        QCOMPARE(Find(entries, "pb.two")->MenuText, "pb.two");
        QCOMPARE(Find(entries, "pc.three")->MenuText,
                 "pc.three\t" + Column("Ctrl+Alt+M", EPlatform::Linux));
        const QString column = Column("Ctrl+Alt+L", EPlatform::Linux);
        QCOMPARE(Find(entries, "pc.any")->MenuText, "pc.any\t" + column);
        QCOMPARE(Find(entries, "pc.panel")->MenuText, "pc.panel\t" + column);
    }

    // The item of a command whose every key has a panel type is for those
    // panels (`menuPanels`, each once); a key without one, or no key, makes
    // it the window's.
    void TheMenuPanelsAreThoseOfEveryKey() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({Plugin("pa", {"pa.panels", "pa.mixed", "pa.none"})}),
            Table({Row("Ctrl+Alt+L", "pa.panels", "pa", "sessions.list"),
                   Row("Ctrl+Alt+J", "pa.panels", "pa", "terminal.view"),
                   Row("Ctrl+Alt+K", "pa.panels", "pa", "sessions.list"),
                   Row("Ctrl+Alt+M", "pa.mixed", "pa", "terminal.view"),
                   Row("Ctrl+Alt+N", "pa.mixed", "pa")}),
            EPlatform::Linux);
        QCOMPARE(Find(entries, "pa.panels")->MenuPanels,
                 QStringList({"sessions.list", "terminal.view"}));
        QVERIFY(Find(entries, "pa.mixed")->MenuPanels.isEmpty());
        QVERIFY(Find(entries, "pa.none")->MenuPanels.isEmpty());
    }

    // `&` is no mnemonic in the bar: it is doubled for Qt.
    void AnAmpersandOfTheTitleStays() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({PluginOf(
                "pa",
                {QJsonObject{{"id", "pa.one"}, {"title", "Find & Replace"}}})}),
            Table({}), EPlatform::Linux);
        QCOMPARE(Find(entries, "pa.one")->MenuText, "Find && Replace");
    }

    // A command declares its menu, its group and the short title of its item;
    // the palette keeps the title.
    void ACommandDeclaresItsMenuGroupAndTitle() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({PluginOf(
                "pa", {QJsonObject{{"id", "pa.split"},
                                   {"title", "Split the panel to the right"},
                                   {"menu", "Window"},
                                   {"menuGroup", "panel"},
                                   {"menuTitle", "Split Right"}}})}),
            Table({Row("Ctrl+Alt+D", "pa.split", "pa")}), EPlatform::Linux);
        const PaletteModel::Entry* entry = Find(entries, "pa.split");
        QVERIFY(entry != nullptr);
        QCOMPARE(entry->Menu, "Window");
        QCOMPARE(entry->MenuGroup, "panel");
        QCOMPARE(entry->MenuTitle, "Split Right");
        QCOMPARE(entry->Title, "Split the panel to the right");
        QCOMPARE(entry->MenuText,
                 "Split Right\t" + Column("Ctrl+Alt+D", EPlatform::Linux));
        QVERIFY(!entry->Fixed);
    }

    // A command with `internal: true` is no entry: not in the palette, not in
    // the menu (the menu is built from the same entries).
    void AnInternalCommandIsNoEntry() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({PluginOf("pa", {QJsonObject{{"id", "pa.shown"},
                                                 {"title", "Shown"},
                                                 {"internal", false}},
                                     QJsonObject{{"id", "pa.code"},
                                                 {"title", "Code"},
                                                 {"internal", true}}})}),
            Table({}), EPlatform::Linux);
        QVERIFY(Find(entries, "pa.shown") != nullptr);
        QVERIFY(Find(entries, "pa.code") == nullptr);
    }

    // Without the fields a command is in the menu Session, in the default
    // group, under its title; so is a command that names a menu the bar has
    // not. "none" keeps it out of the bar.
    void TheDefaultsOfTheDeclaration() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({PluginOf(
                "pa",
                {QJsonObject{{"id", "pa.plain"}, {"title", "Plain"}},
                 QJsonObject{
                     {"id", "pa.tools"}, {"title", "Tools"}, {"menu", "Tools"}},
                 QJsonObject{
                     {"id", "pa.roost"}, {"title", "Roost"}, {"menu", "roost"}},
                 QJsonObject{{"id", "pa.hidden"},
                             {"title", "Hidden"},
                             {"menu", "none"}},
                 QJsonObject{{"id", "pa.empty"},
                             {"title", "Empty"},
                             {"menuTitle", ""}}})}),
            Table({}), EPlatform::Linux);
        QCOMPARE(Find(entries, "pa.plain")->Menu, "Session");
        QCOMPARE(Find(entries, "pa.plain")->MenuGroup, "");
        QCOMPARE(Find(entries, "pa.plain")->MenuTitle, "Plain");
        QCOMPARE(Find(entries, "pa.tools")->Menu, "Session");
        // The application menu is the window's own.
        QCOMPARE(Find(entries, "pa.roost")->Menu, "Session");
        QCOMPARE(Find(entries, "pa.hidden")->Menu, "none");
        QCOMPARE(Find(entries, "pa.empty")->MenuText, "Empty");
    }

    // The window's own commands that the bar has as fixed items have their
    // menu and title whatever the manifest says.
    void TheFixedItemsHaveTheirMenuAndTitle() {
        const auto entries = PaletteModel::BuildEntries(
            Plugins({PluginOf(
                "shell",
                {QJsonObject{{"id", "shell.settings"},
                             {"title", "Open the settings"},
                             {"menu", "Help"}},
                 QJsonObject{{"id", "terminal.copy"},
                             {"title", "Copy the selection of the terminal"}},
                 QJsonObject{{"id", "shell.palette"}, {"title", "Palette"}}})}),
            Table({Row("Ctrl+Shift+C", "terminal.copy", "shell",
                       "terminal.view")}),
            EPlatform::Linux);
        QCOMPARE(Find(entries, "shell.settings")->Menu, "roost");
        QCOMPARE(Find(entries, "shell.settings")->MenuText, u"Settings…"_s);
        QVERIFY(Find(entries, "shell.settings")->Fixed);
        QCOMPARE(Find(entries, "terminal.copy")->Menu, "Edit");
        QCOMPARE(Find(entries, "terminal.copy")->MenuText,
                 "Copy\t" + Column("Ctrl+Shift+C", EPlatform::Linux));
        QCOMPARE(Find(entries, "shell.palette")->Menu, "View");
        QCOMPARE(Find(entries, "shell.palette")->MenuTitle,
                 u"Command Palette…"_s);
    }
};

QTEST_MAIN(PaletteEntriesTest)
#include "palette_entries_test.moc"
