// The keys of the built-in plugins: a key without `when` and a key with `when`
// must not be one key, because in the panel of that `when` the second one runs
// and the first never does (design.md §16, the lookup tries the pair with
// `when` first). A user entry that does it is told to the user; a built-in
// manifest that does it is a defect, and this test is where it is caught.

#include <QDir>
#include <QStringList>
#include <QTest>

#include "core/key_chord.hpp"
#include "roostd/manifest.hpp"

using namespace roost;

namespace {

PluginManifest Plugin(const QString& id, const QString& command,
                      const QString& key, const QString& when) {
    PluginManifest manifest;
    manifest.Id = id;
    manifest.Directory = "/plugins/" + id;
    manifest.Commands.append(
        {.Id = command, .Title = command, .MenuProblem = {}});
    manifest.Keybindings.append(
        {.Command = command, .Key = key, .Mac = {}, .When = when});
    return manifest;
}

// A line for each key of the registry without `when` that a key with `when`
// has the same MatchForm as.
QStringList Shadowed(const PluginRegistry& registry) {
    QStringList found;
    for (const KeyContribution& any : registry.KeyContributions()) {
        if (!any.When.isEmpty()) {
            continue;
        }
        for (const KeyContribution& panel : registry.KeyContributions()) {
            if (!panel.When.isEmpty() &&
                MatchForm(panel.Chord) == MatchForm(any.Chord)) {
                found.append(QStringLiteral("%1 of %2 is shadowed in %3 by %4 "
                                            "of %5")
                                 .arg(WriteKeyChord(any.Chord), any.Plugin,
                                      panel.When, panel.Command, panel.Plugin));
            }
        }
    }
    return found;
}

}  // namespace

class BuiltinKeysTest : public QObject {
    Q_OBJECT

private slots:
    // Every plugin of the build tree, as the package has them, for each
    // platform: the keys that count there.
    void NoBuiltinKeyWithoutWhenIsShadowedByOneWithWhen_data() {
        QTest::addColumn<int>("platform");
        QTest::newRow("macOS") << static_cast<int>(EPlatform::Mac);
        QTest::newRow("Linux") << static_cast<int>(EPlatform::Linux);
    }

    void NoBuiltinKeyWithoutWhenIsShadowedByOneWithWhen() {
        QFETCH(int, platform);
        const QDir root(ROOST_PLUGINS_DIR);
        const QStringList names =
            root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        PluginRegistry registry(static_cast<EPlatform>(platform));
        for (const QString& name : names) {
            if (!QFile::exists(root.filePath(name + "/plugin.json"))) {
                continue;
            }
            auto manifest = LoadManifest(root.filePath(name));
            QVERIFY2(manifest,
                     qPrintable(manifest ? QString() : manifest.error()));
            registry.Add(*std::move(manifest));
        }
        // The plugins that bind keys were read, or the check is empty.
        QVERIFY(registry.Find("shell") != nullptr);
        QVERIFY(!registry.KeyContributions().empty());
        QVERIFY2(Shadowed(registry).isEmpty(),
                 qPrintable(Shadowed(registry).join('\n')));
        // The key of the session that has waited longest has no `when`, so
        // that it works from the terminal too, and no other key shadows it.
        QStringList nextWaiting;
        for (const KeyContribution& key : registry.KeyContributions()) {
            if (key.Command == "sessions.nextWaiting") {
                QVERIFY(key.When.isEmpty());
                nextWaiting.append(WriteKeyChord(key.Chord));
            }
        }
        QCOMPARE(nextWaiting,
                 QStringList{static_cast<EPlatform>(platform) == EPlatform::Mac
                                 ? "Cmd+Shift+A"
                                 : "Ctrl+Shift+A"});
    }

    // The check itself: a pair that shadows, in two spellings of one key.
    void TheCheckSeesAShadowInAnotherSpelling() {
        PluginRegistry registry(EPlatform::Linux);
        registry.Add(Plugin("any", "any.zoom", "Ctrl++", {}));
        registry.Add(
            Plugin("panel", "panel.zoom", "Ctrl+Shift+=", "terminal.view"));
        registry.Add(
            Plugin("other", "other.zoom", "Ctrl+Alt+Z", "terminal.view"));
        QCOMPARE(Shadowed(registry),
                 (QStringList{"Ctrl++ of any is shadowed in terminal.view by "
                              "panel.zoom of panel"}));
    }
};

QTEST_GUILESS_MAIN(BuiltinKeysTest)
#include "builtin_keys_test.moc"
