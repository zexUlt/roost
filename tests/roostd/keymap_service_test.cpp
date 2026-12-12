#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>

#include <unistd.h>

#include <memory>

#include "core/protocol.hpp"
#include "core/rpc_client.hpp"
#include "helpers/roostd_process.hpp"

using namespace roost;

namespace {

constexpr int TIMEOUT_MS = 10000;
constexpr qsizetype MAX_FILE_BYTES = 1024 * 1024;
// For the checks that nothing more comes, after an event that shows the daemon
// has handled the change: longer than the delay of the service (100 ms) by a
// good margin, so what would come after the first event is in by then. A state
// that is expected is awaited with QTRY, not with this.
constexpr int SETTLE_MS = 600;
// The three writes of a chunked file are within the delay of the service (100
// ms) when they took less than this. That bounds the writer only: a daemon
// kept off the CPU for longer than the delay between two of its file events
// can still publish twice. Closing that needs a debounce the test can set.
constexpr qint64 CHUNKS_WITHIN_MS = 40;
const QJsonValue UNBIND{QJsonValue::Null};

QJsonObject Binding(const QString& key, const QString& command,
                    const QString& source, const QString& when = {},
                    const QJsonValue& args = QJsonValue::Undefined) {
    QJsonObject binding{{"key", key}, {"command", command}, {"source", source}};
    if (!when.isEmpty()) {
        binding.insert("when", when);
    }
    if (!args.isUndefined()) {
        binding.insert("args", args);
    }
    return binding;
}

QJsonObject Plugin(const QString& id, const QJsonArray& commands,
                   const QJsonArray& keybindings) {
    QJsonArray declared;
    for (const QJsonValue& command : commands) {
        declared.append(QJsonObject{{"id", command}, {"title", command}});
    }
    return {{"id", id},
            {"version", "1"},
            {"api", "0"},
            {"contributes", QJsonObject{{"commands", declared},
                                        {"keybindings", keybindings}}}};
}

}  // namespace

// The real roostd, with two plugins that bind keys, over a temporary
// ROOST_CONFIG.
class KeymapServiceTest : public QObject {
    Q_OBJECT

private:
    QString KeymapPath() const {
        return Daemon_->ConfigPath() + "/keymap.json";
    }

    bool WritePlugin(const QJsonObject& manifest) {
        const QDir directory(Daemon_->PluginsPath() + '/' +
                             manifest.value("id").toString());
        QFile file(directory.filePath("plugin.json"));
        return directory.mkpath(".") && file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(manifest).toJson()) > 0;
    }

    // As an editor saves: a temporary file in the directory, renamed over it.
    bool SaveFile(const QByteArray& bytes) {
        QSaveFile file(KeymapPath());
        return file.open(QIODevice::WriteOnly) && file.write(bytes) > 0 &&
               file.commit();
    }
    bool SaveFile(const QJsonArray& entries) {
        return SaveFile(QJsonDocument(entries).toJson());
    }

    // "alpha" is first in load order, "beta" second.
    bool WritePlugins() {
        QDir().mkpath(Daemon_->ConfigPath());
        return WritePlugin(Plugin("alpha",
                                  {"alpha.new", "alpha.next", "alpha.save"},
                                  {QJsonObject{{"command", "alpha.new"},
                                               {"key", "Ctrl+Shift+N"},
                                               {"mac", "Cmd+N"}},
                                   QJsonObject{{"command", "alpha.next"},
                                               {"key", "J"},
                                               {"when", "sessions.list"}},
                                   QJsonObject{{"command", "alpha.save"},
                                               {"key", "Ctrl+S"}}})) &&
               WritePlugin(Plugin(
                   "beta", {"beta.new", "beta.next", "beta.mac"},
                   {QJsonObject{{"command", "beta.new"},
                                {"key", "Shift+Ctrl+N"}},
                    QJsonObject{{"command", "beta.next"},
                                {"key", "J"},
                                {"when", "beta.transcript"}},
                    QJsonObject{{"command", "beta.mac"}, {"mac", "Cmd+B"}}}));
    }

    // Keys that the plugins have on one platform and not on the other: "gamma"
    // binds Cmd+Alt+X and Ctrl+Alt+X on the Mac only. "omega" is later, so on
    // the Mac its Cmd+Alt+X loses to gamma.y, and omega.x and omega.w have
    // their keys on Linux only: Ctrl+Alt+X, which gamma.z has on the Mac, and
    // Ctrl+Alt+W, which nobody has there.
    bool WriteConflictingPlugins() {
        return WritePlugin(Plugin(
                   "gamma", {"gamma.y", "gamma.z"},
                   {QJsonObject{{"command", "gamma.y"}, {"mac", "Cmd+Alt+X"}},
                    QJsonObject{{"command", "gamma.z"},
                                {"mac", "Ctrl+Alt+X"}}})) &&
               WritePlugin(Plugin("omega", {"omega.x", "omega.w"},
                                  {QJsonObject{{"command", "omega.x"},
                                               {"key", "Ctrl+Alt+X"},
                                               {"mac", "Cmd+Alt+X"}},
                                   QJsonObject{{"command", "omega.w"},
                                               {"key", "Ctrl+Alt+W"},
                                               {"mac", "Cmd+Alt+X"}}}));
    }

    bool Connect() {
        Client_ = std::make_unique<RpcClient>();
        QFuture<rpc::Result> hello = Client_->Connect(Daemon_->SocketPath());
        if (!QTest::qWaitFor([&] { return hello.isFinished(); }, TIMEOUT_MS) ||
            !hello.result()) {
            return false;
        }
        Events_ = std::make_unique<QSignalSpy>(
            Client_.get(), &RpcClient::NotificationReceived);
        return Call("bus.subscribe", {{"pattern", "keymap.*"}}).has_value();
    }

    rpc::Result Call(const QString& method, const QJsonObject& params) {
        QFuture<rpc::Result> future = Client_->Request(method, params);
        if (!QTest::qWaitFor([&] { return future.isFinished(); }, TIMEOUT_MS)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    // What keymap.get answers for the platform.
    QJsonObject Get(const QString& platform) {
        const rpc::Result answer = Call("keymap.get", {{"platform", platform}});
        if (!answer) {
            qWarning().noquote() << "keymap.get:" << answer.error().Message;
            return {};
        }
        return answer->toObject();
    }

    // The payloads of the keymap.changed events so far.
    QList<QJsonObject> Changes() const {
        QList<QJsonObject> changes;
        for (const QList<QVariant>& notification : *Events_) {
            const QJsonObject event =
                notification[1].value<QJsonValue>().toObject();
            if (notification[0] == "bus.event" &&
                event.value("name") == "keymap.changed") {
                changes.append(event.value("payload").toObject());
            }
        }
        return changes;
    }

    // The problems that mention `text`.
    static QStringList ProblemsWith(const QJsonObject& table,
                                    const QString& text) {
        QStringList found;
        for (const QJsonValue& problem : table.value("problems").toArray()) {
            if (problem.toString().contains(text)) {
                found.append(problem.toString());
            }
        }
        return found;
    }

    QByteArray FileBytes() const {
        QFile file(KeymapPath());
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }
    QJsonArray FileEntries() const {
        return QJsonDocument::fromJson(FileBytes()).array();
    }

    // keymap.setCommand; `entries` null unbinds.
    rpc::Result Set(const QString& command, const QJsonValue& entries,
                    const QString& when = {},
                    const QJsonValue& args = QJsonValue::Undefined) {
        QJsonObject params{{"command", command}, {"entries", entries}};
        if (!when.isEmpty()) {
            params.insert("when", when);
        }
        if (!args.isUndefined()) {
            params.insert("args", args);
        }
        return Call("keymap.setCommand", params);
    }

    rpc::Result Reset(const QString& command, const QString& when = {}) {
        QJsonObject params{{"command", command}};
        if (!when.isEmpty()) {
            params.insert("when", when);
        }
        return Call("keymap.resetCommand", params);
    }

    // The commands that the table of the platform binds.
    QStringList CommandsOf(const QString& platform) {
        QStringList commands;
        for (const QJsonValue& binding :
             Get(platform).value("bindings").toArray()) {
            commands.append(binding.toObject().value("command").toString());
        }
        return commands;
    }

    std::unique_ptr<roost::testing::RoostdProcess> Daemon_;
    std::unique_ptr<RpcClient> Client_;
    std::unique_ptr<QSignalSpy> Events_;

private slots:
    void init() {
        Daemon_ = std::make_unique<roost::testing::RoostdProcess>();
        QVERIFY(Daemon_->IsValid());
        QVERIFY(WritePlugins());
    }

    void cleanup() {
        // A case that took the directory's read permission away: the
        // temporary directory cannot be removed with it.
        QFile::setPermissions(Daemon_->ConfigPath(), QFile::ReadOwner |
                                                         QFile::WriteOwner |
                                                         QFile::ExeOwner);
        Events_.reset();
        Client_.reset();
        Daemon_.reset();
    }

    // `repeat` of a key of a plugin is in the table when it is true; that of
    // an entry of the file is there as the file has it, `false` too; a file
    // entry whose `repeat` is not a boolean is a problem.
    void RepeatIsInTheTableWhenTheKeyHasIt() {
        QVERIFY(WritePlugin(Plugin("delta", {"delta.go"},
                                   {QJsonObject{{"command", "delta.go"},
                                                {"key", "Ctrl+Alt+G"},
                                                {"repeat", true}},
                                    QJsonObject{{"command", "delta.go"},
                                                {"key", "Ctrl+Alt+H"},
                                                {"repeat", false}}})));
        QVERIFY(SaveFile(QJsonArray{QJsonObject{{"key", "Ctrl+Alt+J"},
                                                {"command", "alpha.save"},
                                                {"repeat", true}},
                                    QJsonObject{{"key", "Ctrl+Alt+K"},
                                                {"command", "alpha.save"},
                                                {"repeat", "yes"}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        const QJsonObject linux = Get("linux");
        const QJsonArray bindings = linux.value("bindings").toArray();
        QJsonObject repeating = Binding("Ctrl+Alt+G", "delta.go", "delta");
        repeating.insert("repeat", true);
        QJsonObject userRepeating = Binding("Ctrl+Alt+J", "alpha.save", "user");
        userRepeating.insert("repeat", true);
        QVERIFY(bindings.contains(repeating));
        QVERIFY(bindings.contains(Binding("Ctrl+Alt+H", "delta.go", "delta")));
        QVERIFY(bindings.contains(userRepeating));
        QCOMPARE(ProblemsWith(linux, "\"repeat\" is not a boolean").size(), 1);
        QVERIFY(
            !bindings.contains(Binding("Ctrl+Alt+K", "alpha.save", "user")));
    }

    // "delta" has delta.go with a key that repeats and delta.still with one
    // that does not.
    bool WriteRepeatingPlugin() {
        return WritePlugin(Plugin(
            "delta", {"delta.go", "delta.still"},
            {QJsonObject{{"command", "delta.go"},
                         {"key", "Ctrl+Alt+G"},
                         {"repeat", true}},
             QJsonObject{{"command", "delta.still"}, {"key", "Ctrl+Alt+H"}}}));
    }

    // The last entry of the file: the one that setCommand wrote.
    QJsonObject LastEntry() const { return FileEntries().last().toObject(); }

    // A key moved from the settings keeps `repeat` of the command's
    // contribution: the entry that setCommand writes has it, and the table
    // says so; a command whose contribution does not repeat gets no field.
    void SetCommandWritesTheRepeatOfTheContribution() {
        QVERIFY(WriteRepeatingPlugin());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const QJsonArray moved{QJsonObject{{"key", "Ctrl+Alt+J"}}};
        QVERIFY(Set("delta.go", moved).has_value());
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "delta.go"},
                                           {"key", "Ctrl+Alt+J"},
                                           {"repeat", true}}));
        QJsonObject repeating = Binding("Ctrl+Alt+J", "delta.go", "user");
        repeating.insert("repeat", true);
        QTRY_VERIFY_WITH_TIMEOUT(
            Get("linux").value("bindings").toArray().contains(repeating),
            TIMEOUT_MS);

        // The same set again changes nothing.
        const QByteArray before = FileBytes();
        QVERIFY(Set("delta.go", moved).has_value());
        QCOMPARE(FileBytes(), before);

        QVERIFY(Set("delta.still", moved).has_value());
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "delta.still"},
                                           {"key", "Ctrl+Alt+J"}}));
    }

    // `repeat` of the entry that a call replaces is the user's word, and wins
    // over the contribution, `false` as well as `true`.
    void SetCommandKeepsTheRepeatOfTheEntryItReplaces() {
        QVERIFY(WriteRepeatingPlugin());
        QVERIFY(SaveFile(QJsonArray{QJsonObject{{"key", "Ctrl+Alt+Q"},
                                                {"command", "delta.go"},
                                                {"repeat", false}},
                                    QJsonObject{{"key", "Ctrl+Alt+W"},
                                                {"command", "delta.still"},
                                                {"repeat", true}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const QJsonArray moved{QJsonObject{{"key", "Ctrl+Alt+J"}}};
        QVERIFY(Set("delta.go", moved).has_value());
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "delta.go"},
                                           {"key", "Ctrl+Alt+J"},
                                           {"repeat", false}}));
        QVERIFY(Set("delta.still", moved).has_value());
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "delta.still"},
                                           {"key", "Ctrl+Alt+J"},
                                           {"repeat", true}}));
    }

    // A key that the plugins give to the command but another entry of the
    // file holds is written again, and it keeps the `repeat` of the
    // contribution as the keys written the usual way do.
    void SetCommandWritesTheRepeatOfAKeyThatAnotherEntryHolds() {
        QVERIFY(WriteRepeatingPlugin());
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+Alt+G"}, {"command", "delta.still"}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Set("delta.go", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+G"}}})
                    .has_value());
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "delta.go"},
                                           {"key", "Ctrl+Alt+G"},
                                           {"repeat", true}}));
    }

    // The plugins give no args, so a command with args has no contribution to
    // take `repeat` from.
    void SetCommandWithArgsTakesNoRepeatFromTheContribution() {
        QVERIFY(WriteRepeatingPlugin());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Set("delta.go", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+J"}}},
                    {}, QJsonObject{{"n", 1}})
                    .has_value());
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "delta.go"},
                                           {"key", "Ctrl+Alt+J"},
                                           {"args", QJsonObject{{"n", 1}}}}));
    }

    // A key that the call keeps keeps the `repeat` of its entry, the absence
    // of the field too: it is not taken from the contribution, and a call with
    // the same keys does not write the file.
    void SetCommandKeepsAKeyWithoutRepeatAsItIs() {
        QVERIFY(WriteRepeatingPlugin());
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+Alt+Q"}, {"command", "delta.go"}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const QByteArray before = FileBytes();
        QVERIFY(Set("delta.go", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+G"}},
                                           QJsonObject{{"key", "Ctrl+Alt+Q"}}})
                    .has_value());
        QCOMPARE(FileBytes(), before);
    }

    // Each key keeps its own `repeat`; a new key takes that of the last entry
    // of the command in the file.
    void SetCommandKeepsTheRepeatOfEachKey() {
        QVERIFY(WriteRepeatingPlugin());
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+Alt+Q"},
                        {"command", "delta.still"},
                        {"repeat", true}},
            QJsonObject{{"key", "Ctrl+Alt+W"}, {"command", "delta.still"}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const QByteArray before = FileBytes();
        const QJsonArray keys{QJsonObject{{"key", "Ctrl+Alt+H"}},
                              QJsonObject{{"key", "Ctrl+Alt+Q"}},
                              QJsonObject{{"key", "Ctrl+Alt+W"}}};
        QVERIFY(Set("delta.still", keys).has_value());
        QCOMPARE(FileBytes(), before);

        QJsonArray more = keys;
        more.append(QJsonObject{{"key", "Ctrl+Alt+J"}});
        QVERIFY(Set("delta.still", more).has_value());
        const QJsonArray entries = FileEntries();
        QCOMPARE(entries.size(), 3);
        QCOMPARE(entries.at(0).toObject().value("repeat"), QJsonValue(true));
        QVERIFY(!entries.at(1).toObject().contains("repeat"));
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "delta.still"},
                                           {"key", "Ctrl+Alt+J"}}));
    }

    // A key that the plugins give and that the file had with another `repeat`
    // is written, not left to the plugins: the file's word is not lost.
    void SetCommandWritesAContributedKeyWhoseRepeatTheFileChanged() {
        QVERIFY(WriteRepeatingPlugin());
        QVERIFY(SaveFile(QJsonArray{QJsonObject{{"key", "Ctrl+Alt+G"},
                                                {"command", "delta.go"},
                                                {"repeat", false}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Set("delta.go", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+G"}},
                                           QJsonObject{{"key", "Ctrl+Alt+J"}}})
                    .has_value());
        QCOMPARE(FileEntries(), (QJsonArray{QJsonObject{{"key", "Ctrl+Alt+G"},
                                                        {"command", "delta.go"},
                                                        {"repeat", false}},
                                            QJsonObject{{"key", "Ctrl+Alt+J"},
                                                        {"command", "delta.go"},
                                                        {"repeat", false}}}));
    }

    // A `repeat` of a requested entry wins over the rules for its key: `false`
    // on a command whose contribution repeats, `true` where the rules give
    // none, `null` for no field at all; and a key that the plugins give is
    // written when the request's word differs from the contribution's. An entry
    // without the field has the rules as before.
    void SetCommandWritesTheRepeatThatTheEntryAsksFor() {
        QVERIFY(WriteRepeatingPlugin());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Set("delta.go", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+J"},
                                                       {"repeat", false}}})
                    .has_value());
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "delta.go"},
                                           {"key", "Ctrl+Alt+J"},
                                           {"repeat", false}}));
        QJsonObject silent = Binding("Ctrl+Alt+J", "delta.go", "user");
        silent.insert("repeat", false);
        QTRY_VERIFY_WITH_TIMEOUT(
            Get("linux").value("bindings").toArray().contains(silent),
            TIMEOUT_MS);

        QVERIFY(Set("delta.still", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+J"},
                                                          {"repeat", true}}})
                    .has_value());
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "delta.still"},
                                           {"key", "Ctrl+Alt+J"},
                                           {"repeat", true}}));

        // A key of the plugins, once with the field the contribution has not,
        // once with no field: both are written.
        QVERIFY(Set("delta.go", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+G"},
                                                       {"repeat", false}}})
                    .has_value());
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "delta.go"},
                                           {"key", "Ctrl+Alt+G"},
                                           {"repeat", false}}));
        QVERIFY(Set("delta.go",
                    QJsonArray{QJsonObject{{"key", "Ctrl+Alt+G"},
                                           {"repeat", QJsonValue::Null}}})
                    .has_value());
        QCOMPARE(LastEntry(),
                 (QJsonObject{{"command", "delta.go"}, {"key", "Ctrl+Alt+G"}}));

        // The same as the contribution has: nothing is written for the key.
        QVERIFY(Reset("delta.go").has_value());
        const QByteArray before = FileBytes();
        QVERIFY(Set("delta.go", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+G"},
                                                       {"repeat", true}}})
                    .has_value());
        QCOMPARE(FileBytes(), before);

        // No field in the entry: the rules, a new key repeats as the
        // contribution does.
        QVERIFY(Set("delta.go", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+K"}}})
                    .has_value());
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "delta.go"},
                                           {"key", "Ctrl+Alt+K"},
                                           {"repeat", true}}));
    }

    // A `repeat` that is neither a boolean nor null is refused, and the file
    // stays as it is.
    void SetCommandRefusesARepeatThatIsNotABoolean() {
        QVERIFY(WriteRepeatingPlugin());
        const QByteArray text =
            "[ {\"key\":\"Ctrl+K\",\"command\":\"delta.still\"} ]";
        QVERIFY(SaveFile(text));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        for (const QJsonValue& bad : {QJsonValue("yes"), QJsonValue(1)}) {
            const rpc::Result answer =
                Set("delta.go", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+J"},
                                                       {"repeat", bad}}});
            QVERIFY(!answer);
            QCOMPARE(answer.error().Code,
                     static_cast<int>(rpc::EErrorCode::InvalidParams));
            QVERIFY2(answer.error().Message.contains("not a boolean"),
                     qPrintable(answer.error().Message));
            QCOMPARE(FileBytes(), text);
        }
    }

    // "eps.x" repeats on the Mac only (its key is for the Mac).
    bool WriteMacRepeatingPlugin() {
        return WritePlugin(Plugin("eps", {"eps.x"},
                                  {QJsonObject{{"command", "eps.x"},
                                               {"mac", "Ctrl+Alt+K"},
                                               {"repeat", true}}}));
    }

    // The contribution repeats on every platform the written entry applies to,
    // or the entry has no field: a key for Linux or for both is not repeating
    // because the Mac's key of the plugin is.
    void SetCommandTakesNoRepeatForAPlatformThatTheContributionLacks() {
        QVERIFY(WriteMacRepeatingPlugin());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Set("eps.x", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+E"},
                                                    {"mac", QJsonValue::Null}}})
                    .has_value());
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "eps.x"},
                                           {"key", "Ctrl+Alt+E"},
                                           {"mac", QJsonValue::Null}}));
    }

    void SetCommandWritesRepeatForAMacKeyOfAMacRepeatingContribution() {
        QVERIFY(WriteMacRepeatingPlugin());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Set("eps.x", QJsonArray{QJsonObject{{"mac", "Ctrl+Alt+L"}}})
                    .has_value());
        QCOMPARE(LastEntry(), (QJsonObject{{"command", "eps.x"},
                                           {"mac", "Ctrl+Alt+L"},
                                           {"repeat", true}}));
    }

    // The window asks for the keys of a command: those it has now and a new
    // one. roostd writes the new one only (the other is the plugin's already),
    // and the watcher tells both platforms once, as for a hand edit. No file
    // before: the call makes it.
    void SetCreatesTheFileAndTheTableChangesOnce() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QVERIFY(!QFile::exists(KeymapPath()));
        const QJsonObject before = Get("linux");
        QVERIFY(Get("mac").value("bindings").toArray().size() > 0);

        const rpc::Result done =
            Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+S"}},
                                         QJsonObject{{"key", "Ctrl+Alt+S"},
                                                     {"mac", "Cmd+Alt+S"}}});
        if (!done) {
            qWarning().noquote() << done.error().Message;
        }
        QVERIFY(done.has_value());
        QCOMPARE(done.value(), QJsonValue(QJsonValue::Null));
        QCOMPARE(FileEntries(),
                 (QJsonArray{QJsonObject{{"command", "alpha.save"},
                                         {"key", "Ctrl+Alt+S"},
                                         {"mac", "Cmd+Alt+S"}}}));

        QTRY_COMPARE_WITH_TIMEOUT(Changes().size(), 2, TIMEOUT_MS);
        for (QJsonObject change : Changes()) {
            const QString platform = change.value("platform").toString();
            change.remove("platform");
            QCOMPARE(change, Get(platform));
        }
        const QJsonArray linux = Get("linux").value("bindings").toArray();
        QVERIFY(linux.contains(Binding("Ctrl+Alt+S", "alpha.save", "user")));
        QVERIFY(linux.contains(Binding("Ctrl+S", "alpha.save", "alpha")));
        QVERIFY(Get("mac")
                    .value("bindings")
                    .toArray()
                    .contains(Binding("Cmd+Alt+S", "alpha.save", "user")));
        QVERIFY(Get("linux") != before);

        // A barrier for "once": a later, different edit, saved as an editor
        // does. Its events come after any second event of the write above, on
        // the same bus, so when both are in, nothing more is to come from the
        // write: four events, two for each file.
        const QJsonObject edited = Binding("Ctrl+Alt+Z", "alpha.save", "user");
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+Alt+Z"}, {"command", "alpha.save"}}}));
        const auto editEvents = [&] {
            int count = 0;
            for (const QJsonObject& change : Changes()) {
                count += change.value("bindings").toArray().contains(edited);
            }
            return count;
        };
        QTRY_COMPARE_WITH_TIMEOUT(editEvents(), 2, TIMEOUT_MS);
        QCOMPARE(Changes().size(), 4);
        QVERIFY(!Changes().at(0).value("bindings").toArray().contains(edited));
        QVERIFY(!Changes().at(1).value("bindings").toArray().contains(edited));
    }

    // The keys of a command are the ones asked for last: a second call replaces
    // the entries of the first, it does not add to them.
    void SetTwiceReplacesTheEntriesOfTheCommand() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QVERIFY(Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+S"}},
                                             QJsonObject{{"key", "Ctrl+Alt+D"}},
                                             QJsonObject{{"key", "Ctrl+S"}}})
                    .has_value());
        QCOMPARE(FileEntries().size(), 2);
        QVERIFY(Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+F"}},
                                             QJsonObject{{"key", "Ctrl+S"}}})
                    .has_value());

        QCOMPARE(FileEntries(),
                 (QJsonArray{QJsonObject{{"command", "alpha.save"},
                                         {"key", "Ctrl+Alt+F"}}}));
        QTRY_VERIFY_WITH_TIMEOUT(
            Get("linux")
                .value("bindings")
                .toArray()
                .contains(Binding("Ctrl+Alt+F", "alpha.save", "user")),
            TIMEOUT_MS);
        const QJsonArray bindings = Get("linux").value("bindings").toArray();
        QVERIFY(
            !bindings.contains(Binding("Ctrl+Alt+S", "alpha.save", "user")));
        QVERIFY(
            !bindings.contains(Binding("Ctrl+Alt+D", "alpha.save", "user")));
    }

    // Only the entries with the same command, args and when are the command's
    // here; the others keep their content and their order, and the new ones go
    // to the end (the lower entry wins).
    void SetKeepsTheEntriesOfOtherCommandsInOrder() {
        const QJsonArray others{
            QJsonObject{{"key", "Ctrl+K"}, {"command", "alpha.new"}},
            "not an entry",
            QJsonObject{{"key", "Ctrl+J"},
                        {"command", "alpha.save"},
                        {"args", QJsonObject{{"category", "work"}}}},
            QJsonObject{{"key", "Ctrl+H"},
                        {"command", "alpha.save"},
                        {"when", "sessions.list"}},
            QJsonObject{{"mac", "Cmd+B"}, {"command", UNBIND}},
            QJsonObject{{"key", "Ctrl+G"}, {"command", "beta.next"}},
        };
        QJsonArray file = others;
        // The two entries of alpha.save with no args and no when, in the middle
        // and at the end: both go.
        file.insert(
            2, QJsonObject{{"key", "Ctrl+Alt+S"}, {"command", "alpha.save"}});
        file.append(
            QJsonObject{{"key", "Ctrl+Alt+D"}, {"command", "alpha.save"}});
        QVERIFY(SaveFile(file));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+F"}},
                                             QJsonObject{{"key", "Ctrl+S"}}})
                    .has_value());

        QJsonArray expected = others;
        expected.append(
            QJsonObject{{"command", "alpha.save"}, {"key", "Ctrl+Alt+F"}});
        QCOMPARE(FileEntries(), expected);
    }

    // `args` and `when` choose which entries are replaced, and go to the new
    // ones.
    void SetWithWhenAndArgsWritesThemToTheEntries() {
        QVERIFY(SaveFile(QJsonArray{QJsonObject{{"key", "Ctrl+K"},
                                                {"command", "alpha.save"},
                                                {"when", "sessions.list"}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const QJsonObject args{{"category", "work"}};
        QVERIFY(Set("alpha.save",
                    QJsonArray{QJsonObject{{"key", "Ctrl+Alt+S"}}},
                    "sessions.list", args)
                    .has_value());
        QCOMPARE(FileEntries(),
                 (QJsonArray{QJsonObject{{"key", "Ctrl+K"},
                                         {"command", "alpha.save"},
                                         {"when", "sessions.list"}},
                             QJsonObject{{"key", "Ctrl+Alt+S"},
                                         {"command", "alpha.save"},
                                         {"when", "sessions.list"},
                                         {"args", args}}}));
    }

    // Unbind (no entries): the keys that the plugin gave the command go from
    // both platforms, and nothing else does.
    void UnbindRemovesTheBindingOfAContributedCommand() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QVERIFY(CommandsOf("linux").contains("alpha.new"));
        QVERIFY(CommandsOf("mac").contains("alpha.new"));

        QVERIFY(Set("alpha.new", QJsonArray{}).has_value());

        // The same key and mac of the contribution, "command": null.
        QCOMPARE(FileEntries(), (QJsonArray{QJsonObject{{"command", UNBIND},
                                                        {"key", "Ctrl+Shift+N"},
                                                        {"mac", "Cmd+N"}}}));
        QTRY_VERIFY_WITH_TIMEOUT(!CommandsOf("linux").contains("alpha.new"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!CommandsOf("mac").contains("alpha.new"),
                                 TIMEOUT_MS);
        // The other commands keep their keys on the Mac: beta.new has
        // Ctrl+Shift+N there, which is not the key of the removal on the Mac.
        const QJsonArray mac = Get("mac").value("bindings").toArray();
        QVERIFY(mac.contains(Binding("Ctrl+Shift+N", "beta.new", "beta")));
        QVERIFY(mac.contains(Binding("Ctrl+S", "alpha.save", "alpha")));
        QVERIFY(Get("linux")
                    .value("bindings")
                    .toArray()
                    .contains(Binding("Ctrl+S", "alpha.save", "alpha")));
    }

    // The removal has the `when` of the contribution: the key of another panel
    // is not touched.
    void UnbindInAPanelKeepsTheSameKeyOfAnotherPanel() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Set("alpha.next", QJsonArray{}, "sessions.list").has_value());

        QCOMPARE(FileEntries(),
                 (QJsonArray{QJsonObject{{"command", UNBIND},
                                         {"key", "J"},
                                         {"when", "sessions.list"},
                                         {"mac", "J"}}}));
        QTRY_VERIFY_WITH_TIMEOUT(
            !Get("linux")
                 .value("bindings")
                 .toArray()
                 .contains(
                     Binding("J", "alpha.next", "alpha", "sessions.list")),
            TIMEOUT_MS);
        QVERIFY(Get("linux")
                    .value("bindings")
                    .toArray()
                    .contains(
                        Binding("J", "beta.next", "beta", "beta.transcript")));
    }

    // A command that has a key on the Mac only: the entry is the Mac's.
    void UnbindOfAMacOnlyKeyWritesTheMacKey() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QVERIFY(CommandsOf("mac").contains("beta.mac"));

        QVERIFY(Set("beta.mac", QJsonArray{}).has_value());

        QCOMPARE(
            FileEntries(),
            (QJsonArray{QJsonObject{{"command", UNBIND}, {"mac", "Cmd+B"}}}));
        QTRY_VERIFY_WITH_TIMEOUT(!CommandsOf("mac").contains("beta.mac"),
                                 TIMEOUT_MS);
    }

    // Unbind after a rebind: the entries of the rebind go, the contribution is
    // removed.
    void UnbindAlsoTakesTheEntriesOfTheCommand() {
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+Alt+S"}, {"command", "alpha.save"}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Set("alpha.save", QJsonArray{}).has_value());

        QCOMPARE(FileEntries(), (QJsonArray{QJsonObject{{"command", UNBIND},
                                                        {"key", "Ctrl+S"},
                                                        {"mac", "Ctrl+S"}}}));
        QTRY_VERIFY_WITH_TIMEOUT(!CommandsOf("linux").contains("alpha.save"),
                                 TIMEOUT_MS);
    }

    // The keys asked for are all the keys of the command. A key that the
    // plugin gives and that is asked for again is not written; one that is not
    // asked for is removed by an entry at the start of the file, the others
    // are the user's. The entry of the removal goes when the key is asked for
    // again.
    void SetOfTheKeysThePluginGivesWritesNoEntryForThem() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        const QJsonObject own{{"key", "Ctrl+Shift+N"}, {"mac", "Cmd+N"}};

        QVERIFY(Set("alpha.new", QJsonArray{own}).has_value());
        QVERIFY(!QFile::exists(KeymapPath()));

        QVERIFY(Set("alpha.new",
                    QJsonArray{own, QJsonObject{{"key", "Ctrl+Alt+N"}}})
                    .has_value());
        QCOMPARE(FileEntries(),
                 (QJsonArray{QJsonObject{{"command", "alpha.new"},
                                         {"key", "Ctrl+Alt+N"}}}));

        // Not asked for any more: the removal comes before the user's entry.
        QVERIFY(Set("alpha.new", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+N"}}})
                    .has_value());
        QCOMPARE(FileEntries(),
                 (QJsonArray{QJsonObject{{"command", UNBIND},
                                         {"key", "Ctrl+Shift+N"},
                                         {"mac", "Cmd+N"}},
                             QJsonObject{{"command", "alpha.new"},
                                         {"key", "Ctrl+Alt+N"}}}));
        QTRY_VERIFY_WITH_TIMEOUT(
            !Get("mac")
                 .value("bindings")
                 .toArray()
                 .contains(Binding("Cmd+N", "alpha.new", "alpha")),
            TIMEOUT_MS);
        QVERIFY(Get("mac")
                    .value("bindings")
                    .toArray()
                    .contains(Binding("Ctrl+Alt+N", "alpha.new", "user")));

        // Asked for again: the removal of the earlier call goes, nothing else
        // is written.
        QVERIFY(Set("alpha.new", QJsonArray{own}).has_value());
        QCOMPARE(FileEntries(), QJsonArray{});
        QTRY_VERIFY_WITH_TIMEOUT(
            Get("mac")
                .value("bindings")
                .toArray()
                .contains(Binding("Cmd+N", "alpha.new", "alpha")),
            TIMEOUT_MS);
    }

    // Unbind must take the keys of the command on each platform and nothing
    // else. The file here gives Cmd+N on the Mac to beta.next: alpha.new has
    // Ctrl+Shift+N on Linux and Cmd+N on the Mac, beta.new has Ctrl+Shift+N on
    // the Mac. The command does not have Cmd+N now, so the removal is only for
    // Ctrl+Shift+N on Linux (`mac: null`), and beta.new keeps its key on the
    // Mac. When the entry of beta.next goes, Cmd+N is alpha.new's again.
    void UnbindKeepsTheKeysOfOtherCommandsOnBothPlatforms() {
        const QJsonObject other{{"mac", "Cmd+N"}, {"command", "beta.next"}};
        QVERIFY(SaveFile(QJsonArray{other}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Set("alpha.new", QJsonArray{}).has_value());

        const QJsonObject removal{{"command", UNBIND},
                                  {"key", "Ctrl+Shift+N"},
                                  {"mac", QJsonValue::Null}};
        QCOMPARE(FileEntries(), (QJsonArray{removal, other}));
        QTRY_VERIFY_WITH_TIMEOUT(
            Get("mac")
                .value("bindings")
                .toArray()
                .contains(Binding("Cmd+N", "beta.next", "user")),
            TIMEOUT_MS);
        const QJsonArray mac = Get("mac").value("bindings").toArray();
        QVERIFY(mac.contains(Binding("Ctrl+Shift+N", "beta.new", "beta")));
        QTRY_VERIFY_WITH_TIMEOUT(!CommandsOf("linux").contains("alpha.new"),
                                 TIMEOUT_MS);
        QVERIFY(!CommandsOf("mac").contains("alpha.new"));

        // The other entry goes: alpha.new has Cmd+N on the Mac again and stays
        // unbound on Linux, beta.new keeps its key.
        QVERIFY(SaveFile(QJsonArray{removal}));
        QTRY_VERIFY_WITH_TIMEOUT(
            Get("mac")
                .value("bindings")
                .toArray()
                .contains(Binding("Cmd+N", "alpha.new", "alpha")),
            TIMEOUT_MS);
        QVERIFY(!CommandsOf("linux").contains("alpha.new"));
        QVERIFY(Get("mac")
                    .value("bindings")
                    .toArray()
                    .contains(Binding("Ctrl+Shift+N", "beta.new", "beta")));
    }

    // A key that the command has on Linux only: the entry is `key` with
    // `mac: null`, so it takes nothing on the Mac, whoever has the chord there.
    void UnbindOfALinuxOnlyKeyTakesNothingOnTheMac() {
        QVERIFY(WriteConflictingPlugins());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QVERIFY(CommandsOf("linux").contains("omega.x"));
        QVERIFY(!CommandsOf("mac").contains("omega.x"));
        const QJsonArray macBefore = Get("mac").value("bindings").toArray();

        QVERIFY(Set("omega.x", QJsonArray{}).has_value());
        const QJsonObject x{
            {"command", UNBIND}, {"key", "Ctrl+Alt+X"}, {"mac", UNBIND}};
        const QJsonObject w{
            {"command", UNBIND}, {"key", "Ctrl+Alt+W"}, {"mac", UNBIND}};
        QCOMPARE(FileEntries(), QJsonArray{x});
        QVERIFY(Set("omega.w", QJsonArray{}).has_value());
        // The removals of a later call come before the earlier ones.
        QCOMPARE(FileEntries(), (QJsonArray{w, x}));

        QTRY_VERIFY_WITH_TIMEOUT(!CommandsOf("linux").contains("omega.x") &&
                                     !CommandsOf("linux").contains("omega.w"),
                                 TIMEOUT_MS);
        // Every key of every other command is where it was, on the Mac too.
        QCOMPARE(Get("mac").value("bindings").toArray(), macBefore);
        QVERIFY(macBefore.contains(Binding("Ctrl+Alt+X", "gamma.z", "gamma")));
    }

    // The removal of a Linux-only key does not take the same key from another
    // plugin that has it on the Mac only; reset takes the removal away.
    void ALinuxOnlyRemovalLeavesAnotherPluginsMacKey() {
        QVERIFY(WriteConflictingPlugins());
        QVERIFY(WritePlugin(Plugin(
            "zeta", {"zeta.w"},
            {QJsonObject{{"command", "zeta.w"}, {"mac", "Ctrl+Alt+W"}}})));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        const QJsonObject zeta = Binding("Ctrl+Alt+W", "zeta.w", "zeta");
        QVERIFY(Get("mac").value("bindings").toArray().contains(zeta));
        QVERIFY(CommandsOf("linux").contains("omega.w"));

        QVERIFY(Set("omega.w", QJsonArray{}).has_value());
        QTRY_VERIFY_WITH_TIMEOUT(!CommandsOf("linux").contains("omega.w"),
                                 TIMEOUT_MS);
        QVERIFY(Get("mac").value("bindings").toArray().contains(zeta));

        QVERIFY(Reset("omega.w").has_value());
        QCOMPARE(FileEntries(), QJsonArray{});
        QTRY_VERIFY_WITH_TIMEOUT(CommandsOf("linux").contains("omega.w"),
                                 TIMEOUT_MS);
        QVERIFY(Get("mac").value("bindings").toArray().contains(zeta));
    }

    // `mac: null` is an entry for Linux alone; a key for Linux alone can be
    // asked for by setCommand too.
    void SetOfALinuxOnlyKeyWritesMacNull() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        const QJsonObject entry{
            {"command", "alpha.save"}, {"key", "Ctrl+Alt+S"}, {"mac", UNBIND}};
        QVERIFY(Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+S"}},
                                             QJsonObject{{"key", "Ctrl+Alt+S"},
                                                         {"mac", UNBIND}}})
                    .has_value());
        QCOMPARE(FileEntries(), QJsonArray{entry});
        QTRY_VERIFY_WITH_TIMEOUT(
            Get("linux")
                .value("bindings")
                .toArray()
                .contains(Binding("Ctrl+Alt+S", "alpha.save", "user")),
            TIMEOUT_MS);
        for (const QJsonValue& binding :
             Get("mac").value("bindings").toArray()) {
            QVERIFY(binding.toObject().value("source") != "user");
        }
    }

    // `mac: null` leaves the Mac out; without a `key` it binds nothing, which
    // is a problem of the entry on both platforms, as is any other `mac` that
    // is not a string.
    void MacNullIsAnEntryForLinuxAlone() {
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{
                {"key", "Ctrl+K"}, {"mac", UNBIND}, {"command", "alpha.new"}},
            QJsonObject{{"mac", UNBIND}, {"command", "alpha.save"}},
            QJsonObject{
                {"key", "Ctrl+L"}, {"mac", 5}, {"command", "alpha.new"}},
            QJsonObject{
                {"key", "Cmd+Q"}, {"mac", UNBIND}, {"command", "alpha.new"}},
        }));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const QJsonObject linux = Get("linux");
        QVERIFY(linux.value("bindings")
                    .toArray()
                    .contains(Binding("Ctrl+K", "alpha.new", "user")));
        QCOMPARE(linux.value("bindings").toArray().size(), 5);
        const QJsonObject mac = Get("mac");
        QVERIFY(!mac.value("bindings")
                     .toArray()
                     .contains(Binding("Ctrl+K", "alpha.new", "user")));
        for (const QJsonObject& table : {linux, mac}) {
            QCOMPARE(ProblemsWith(table, "keymap.json entry").size(), 3);
            QCOMPARE(ProblemsWith(table,
                                  "entry 1 is ignored: \"mac\" is null and "
                                  "there is no \"key\"")
                         .size(),
                     1);
            QCOMPARE(ProblemsWith(table,
                                  "entry 2 is ignored: \"mac\" is not a "
                                  "string")
                         .size(),
                     1);
            QCOMPARE(ProblemsWith(table, "entry 3 is ignored: \"key\":").size(),
                     1);
        }
    }

    // Set and reset give back what the plugins gave, for both platforms.
    void ResetAfterAnUnbindRestoresTheTable() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        const QJsonObject linux = Get("linux");
        const QJsonObject mac = Get("mac");

        QVERIFY(Set("alpha.new", QJsonArray{}).has_value());
        QTRY_VERIFY_WITH_TIMEOUT(!CommandsOf("mac").contains("alpha.new"),
                                 TIMEOUT_MS);
        QVERIFY(Reset("alpha.new").has_value());
        QCOMPARE(FileEntries(), QJsonArray{});

        QTRY_COMPARE_WITH_TIMEOUT(Get("linux"), linux, TIMEOUT_MS);
        QCOMPARE(Get("mac"), mac);
    }

    // A hand-written removal that takes the key of another command stays: for
    // alpha.new it is the key on Linux, for beta.new the key on the Mac. It
    // is not written for the command that is reset.
    void ResetKeepsARemovalThatTakesAnotherCommandsKey() {
        const QJsonObject byHand{{"key", "Ctrl+Shift+N"}, {"command", UNBIND}};
        const QByteArray text = QJsonDocument(QJsonArray{byHand}).toJson();
        QVERIFY(SaveFile(text));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Reset("alpha.new").has_value());
        QCOMPARE(FileBytes(), text);

        // With an entry of the command beside it, only that goes.
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+Alt+N"}, {"command", "alpha.new"}},
            byHand}));
        QVERIFY(Reset("alpha.new").has_value());
        QCOMPARE(FileEntries(), QJsonArray{byHand});
    }

    // The removals that setCommand wrote have the `when` of the command's
    // contribution, and reset takes those of its `when` only.
    void ResetTakesTheRemovalsOfItsWhenOnly() {
        const QJsonObject removal{{"key", "J"},
                                  {"mac", "J"},
                                  {"when", "sessions.list"},
                                  {"command", UNBIND}};
        const QByteArray text = QJsonDocument(QJsonArray{removal}).toJson();
        QVERIFY(SaveFile(text));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        // No `when`: it is another pair, the removal is not of this reset.
        QVERIFY(Reset("alpha.next").has_value());
        QCOMPARE(FileBytes(), text);
        QVERIFY(Reset("alpha.next", "sessions.list").has_value());
        QCOMPARE(FileEntries(), QJsonArray{});
    }

    // Another entry of the file holds the key that alpha.save gets from its
    // plugin: the command does not have it, so setCommand with no keys takes
    // nothing away and writes nothing for it, however often it is called;
    // when the other entry goes alpha.save has the key again.
    void ASetDoesNotRemoveAKeyThatAnEntryOfAnotherCommandHolds() {
        const QJsonObject other{{"key", "Ctrl+S"}, {"command", "beta.new"}};
        QVERIFY(SaveFile(QJsonArray{other}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        for (int round = 0; round < 3; ++round) {
            QVERIFY(Set("alpha.save", QJsonArray{}).has_value());
        }
        QCOMPARE(FileEntries(), QJsonArray{other});

        QVERIFY(SaveFile(QJsonArray{}));
        QTRY_VERIFY_WITH_TIMEOUT(
            Get("linux")
                .value("bindings")
                .toArray()
                .contains(Binding("Ctrl+S", "alpha.save", "alpha")),
            TIMEOUT_MS);
    }

    // The same with a key of the command's own beside it: adding Ctrl+Alt+K
    // writes that entry and no removal of the shadowed Ctrl+S; the empty set
    // then takes the added key away and leaves the file as it was.
    void AKeyOfTheCommandItHasIsStillRemovedByAnEmptySet() {
        const QJsonObject other{{"key", "Ctrl+S"}, {"command", "beta.new"}};
        QVERIFY(SaveFile(QJsonArray{other}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const QJsonObject added{{"command", "alpha.save"},
                                {"key", "Ctrl+Alt+K"}};
        QVERIFY(
            Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+K"}}})
                .has_value());
        QCOMPARE(FileEntries(), (QJsonArray{other, added}));

        QVERIFY(Set("alpha.save", QJsonArray{}).has_value());
        QCOMPARE(FileEntries(), QJsonArray{other});

        // A key that the command has is removed as before: alpha.new keeps
        // nothing of Ctrl+Shift+N.
        QVERIFY(Set("alpha.new", QJsonArray{}).has_value());
        const QJsonObject removal{
            {"command", UNBIND}, {"key", "Ctrl+Shift+N"}, {"mac", "Cmd+N"}};
        QCOMPARE(FileEntries(), (QJsonArray{removal, other}));
    }

    // Sent in the set, the key is taken from the other entry (written last, it
    // wins); the command then has it, and the empty set removes it as it did.
    void AKeyThatTheCommandTookFromTheOtherEntryIsRemovedAgain() {
        const QJsonObject other{{"key", "Ctrl+S"}, {"command", "beta.new"}};
        QVERIFY(SaveFile(QJsonArray{other}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+S"}}})
                    .has_value());
        QVERIFY(Set("alpha.save", QJsonArray{}).has_value());
        const QJsonObject removal{
            {"command", UNBIND}, {"key", "Ctrl+S"}, {"mac", "Ctrl+S"}};
        QCOMPARE(FileEntries(), (QJsonArray{removal, other}));
    }

    // A removal that the file has for a key that another command's entry
    // holds stays: a repeat of the same set writes nothing and answers
    // {changed: false}; an unrelated key added leaves it in the file, and when
    // the other entry goes the key is nobody's.
    void ARemovalOfAKeyThatAnotherEntryHoldsIsKeptByASet() {
        const QJsonObject removal{
            {"command", UNBIND}, {"key", "Ctrl+S"}, {"mac", "Ctrl+S"}};
        const QJsonObject other{{"key", "Ctrl+S"}, {"command", "beta.new"}};
        QVERIFY(SaveFile(QJsonArray{removal, other}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const rpc::Result same = Set("alpha.save", QJsonArray{});
        QVERIFY(same.has_value());
        QCOMPARE(same->toObject().value("changed"), QJsonValue(false));
        QCOMPARE(FileEntries(), (QJsonArray{removal, other}));

        const QJsonObject added{{"command", "alpha.save"},
                                {"key", "Ctrl+Alt+K"}};
        const rpc::Result add =
            Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+K"}}});
        QVERIFY(add.has_value());
        QVERIFY(add->isNull());
        QCOMPARE(FileEntries(), (QJsonArray{removal, other, added}));

        QVERIFY(Reset("beta.new").has_value());
        QCOMPARE(FileEntries(), (QJsonArray{removal, added}));
        // The table follows the file (the watcher publishes it): Ctrl+S is
        // nobody's, on both platforms.
        for (const QString& platform : {QString("linux"), QString("mac")}) {
            QTRY_VERIFY_WITH_TIMEOUT(
                [&] {
                    for (const QJsonValue& binding :
                         Get(platform).value("bindings").toArray()) {
                        if (binding.toObject().value("key") == "Ctrl+S") {
                            return false;
                        }
                    }
                    return true;
                }(),
                TIMEOUT_MS);
        }
    }

    // Removals that were written twice (by an older roostd) go with one reset.
    void AResetTakesRepeatedRemovals() {
        const QJsonObject removal{
            {"command", UNBIND}, {"key", "Ctrl+S"}, {"mac", "Ctrl+S"}};
        const QJsonObject other{{"key", "Ctrl+S"}, {"command", "beta.new"}};
        QVERIFY(SaveFile(QJsonArray{removal, removal, removal, other}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Reset("alpha.save").has_value());
        QCOMPARE(FileEntries(), QJsonArray{other});
    }

    // A file of a thousand removals of the user's own is answered at once: the
    // daemon does not stall on it, and the file stays as it is.
    void AResetOverAThousandRemovalsAnswers() {
        QJsonArray entries;
        for (int i = 0; i < 1000; ++i) {
            entries.append(QJsonObject{{"key", "Ctrl+K"},
                                       {"command", UNBIND},
                                       {"when", QString("panel.%1").arg(i)}});
        }
        QVERIFY(SaveFile(entries));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        const QByteArray before = FileBytes();

        QElapsedTimer timer;
        timer.start();
        QVERIFY(Reset("alpha.save").has_value());
        qInfo() << "reset over 1000 removals, ms:" << timer.elapsed();
        QCOMPARE(FileBytes(), before);
    }

    // The directory that a write makes is the owner's, as the store's own are
    // (design.md §8), and so is the file; the permissions of a directory that
    // is there are not changed.
    void AWriteMakesTheDirectoryAndTheFileForTheOwnerOnly() {
        const auto others = [](const QString& path) {
            return QFileInfo(path).permissions() &
                   (QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup |
                    QFile::ReadOther | QFile::WriteOther | QFile::ExeOther);
        };
        QVERIFY(QDir(Daemon_->ConfigPath()).removeRecursively());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QVERIFY(!QFileInfo::exists(Daemon_->ConfigPath()));

        QVERIFY(
            Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+S"}}})
                .has_value());

        const QFile::Permissions owner =
            QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;
        QVERIFY(QFileInfo(Daemon_->ConfigPath()).isDir());
        QCOMPARE(
            (QFileInfo(Daemon_->ConfigPath()).permissions() & 0x7000).toInt(),
            owner.toInt());
        QVERIFY(!others(Daemon_->ConfigPath()));
        QCOMPARE((QFileInfo(KeymapPath()).permissions() & 0x7000).toInt(),
                 (QFile::ReadOwner | QFile::WriteOwner).toInt());
        QVERIFY(!others(KeymapPath()));

        // A directory that is there keeps its permissions, and a file that is
        // there is for the owner only after a write.
        QVERIFY(QFile::setPermissions(Daemon_->ConfigPath(),
                                      QFile::ReadOwner | QFile::WriteOwner |
                                          QFile::ExeOwner | QFile::ReadGroup |
                                          QFile::ExeGroup | QFile::ReadOther |
                                          QFile::ExeOther));
        QVERIFY(QFile::setPermissions(KeymapPath(),
                                      QFile::ReadOwner | QFile::WriteOwner |
                                          QFile::ReadGroup | QFile::ReadOther));
        QVERIFY(
            Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+D"}}})
                .has_value());
        // rwxr-xr-x and rw-------, as Qt numbers the bits (0x4000 is the
        // owner's read, 0x0040 the group's, 0x0004 the others').
        QCOMPARE(
            (QFileInfo(Daemon_->ConfigPath()).permissions() & 0x7077).toInt(),
            0x7055);
        QCOMPARE((QFileInfo(KeymapPath()).permissions() & 0x7077).toInt(),
                 0x6000);
    }

    // The limit is for what is written too: a file just under it that grows by
    // the change, and by the indentation the write gives it, is refused, and
    // stays.
    void AWriteThatMakesTheFileOverTheLimitIsRefused() {
        const QByteArray head =
            "[{\"key\":\"Ctrl+K\",\"command\":\"alpha.new\",\"note\":\"";
        const QByteArray tail = "\"}]";
        QByteArray text = head;
        text.append(
            QByteArray(MAX_FILE_BYTES - head.size() - tail.size() - 8, 'x'));
        text.append(tail);
        QVERIFY(text.size() < MAX_FILE_BYTES);
        QVERIFY(SaveFile(text));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const rpc::Result set =
            Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+S"}}});
        QVERIFY(!set);
        QCOMPARE(set.error().Code, -32004);
        QVERIFY2(set.error().Message.contains("1 MiB"),
                 qPrintable(set.error().Message));
        QCOMPARE(FileBytes(), text);
    }

    // Reset takes out the user's entries of the command, and what removed its
    // own keys: the plugins' keys come back. Entries of others are not touched.
    void ResetRemovesTheUserEntriesOfTheCommandOnly() {
        const QJsonArray others{
            QJsonObject{{"key", "Ctrl+K"}, {"command", "alpha.new"}},
            // Removes the key of beta.mac, not of alpha.save.
            QJsonObject{{"mac", "Cmd+B"}, {"command", UNBIND}},
        };
        QJsonArray file = others;
        file.insert(
            1, QJsonObject{{"key", "Ctrl+Alt+S"}, {"command", "alpha.save"}});
        file.append(QJsonObject{
            {"key", "Ctrl+S"}, {"mac", "Ctrl+S"}, {"command", UNBIND}});
        QVERIFY(SaveFile(file));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QVERIFY(Get("linux")
                    .value("bindings")
                    .toArray()
                    .contains(Binding("Ctrl+Alt+S", "alpha.save", "user")));

        QVERIFY(Reset("alpha.save").has_value());

        QCOMPARE(FileEntries(), others);
        QTRY_VERIFY_WITH_TIMEOUT(
            Get("linux")
                .value("bindings")
                .toArray()
                .contains(Binding("Ctrl+S", "alpha.save", "alpha")),
            TIMEOUT_MS);
        QVERIFY(!Get("linux")
                     .value("bindings")
                     .toArray()
                     .contains(Binding("Ctrl+Alt+S", "alpha.save", "user")));
        // The contributions of every other command are as they were.
        QVERIFY(Get("linux")
                    .value("bindings")
                    .toArray()
                    .contains(Binding("Ctrl+K", "alpha.new", "user")));
        QVERIFY(!CommandsOf("mac").contains("beta.mac"));
    }

    // Reset of a command with no entries leaves the file as it is, byte for
    // byte, even a file that would be formatted otherwise.
    void ResetWithNothingToRemoveWritesNothing() {
        const QByteArray text =
            "[ {\"key\":\"Ctrl+K\",   \"command\":\"alpha.new\"} ]";
        QVERIFY(SaveFile(text));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QVERIFY(Reset("alpha.save").has_value());
        QCOMPARE(FileBytes(), text);
        QVERIFY(Reset("no.such.command").has_value());
        QCOMPARE(FileBytes(), text);
    }

    // A file that cannot be parsed back is not rewritten: the user's text is
    // all there is of it.
    void AFileThatDoesNotParseIsLeftAsItIs_data() {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<QString>("reason");
        QTest::newRow("SyntaxError")
            << QByteArray("[ { \"key\": \"Ctrl+K\", // mine\n\"command\": 1 ")
            << "not JSON";
        QTest::newRow("NotAnArray")
            << QByteArray("{\"key\": \"Ctrl+K\"}") << "not an array";
        QTest::newRow("Empty") << QByteArray() << "not JSON";
    }

    void AFileThatDoesNotParseIsLeftAsItIs() {
        QFETCH(QByteArray, text);
        QFETCH(QString, reason);
        QVERIFY(SaveFile(text.isEmpty() ? QByteArray(" ") : text));
        const QByteArray stored = FileBytes();
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const rpc::Result set =
            Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+S"}}});
        QVERIFY(!set);
        QCOMPARE(set.error().Code, -32004);
        QVERIFY2(set.error().Message.contains(reason),
                 qPrintable(set.error().Message));
        QVERIFY(!Set("alpha.save", QJsonArray{}));
        const rpc::Result reset = Reset("alpha.save");
        QVERIFY(!reset);
        QCOMPARE(reset.error().Code, -32004);
        QCOMPARE(FileBytes(), stored);
    }

    // The call answers with the file as it is now, not with what the service
    // read the last time: a file mended since the last event is used, one
    // broken since is refused.
    void TheFileIsReadAtTheCall() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QVERIFY(SaveFile(QByteArray("[")));
        // No wait for the watcher: the write reads the file itself.
        QVERIFY(
            !Set("alpha.save", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+S"}}}));
        QCOMPARE(FileBytes(), QByteArray("["));
    }

    // Nothing is written for a request that the file would not take.
    void ARefusedRequestWritesNothing_data() {
        QTest::addColumn<QString>("command");
        QTest::addColumn<QJsonValue>("entries");
        const auto row = [](const char* name, const QString& command,
                            const QJsonValue& entries) {
            QTest::newRow(name) << command << entries;
        };
        row("KeyThatDoesNotParse", "alpha.save",
            QJsonArray{QJsonObject{{"key", "Ctrl+Nonsense"}}});
        row("MacKeyThatDoesNotParse", "alpha.save",
            QJsonArray{QJsonObject{{"key", "Ctrl+Alt+S"}, {"mac", "Cmd+"}}});
        row("CmdInKey", "alpha.save",
            QJsonArray{QJsonObject{{"key", "Cmd+Alt+S"}}});
        row("NoKeyAtAll", "alpha.save", QJsonArray{QJsonObject{}});
        row("KeyNotAString", "alpha.save", QJsonArray{QJsonObject{{"key", 5}}});
        row("EntryNotAnObject", "alpha.save", QJsonArray{"Ctrl+Alt+S"});
        row("BareKeyWithoutWhen", "alpha.save",
            QJsonArray{QJsonObject{{"key", "J"}}});
        row("OneGoodOneBad", "alpha.save",
            QJsonArray{QJsonObject{{"key", "Ctrl+Alt+S"}},
                       QJsonObject{{"key", "Ctrl+Nonsense"}}});
        row("UnknownCommand", "no.such.command",
            QJsonArray{QJsonObject{{"key", "Ctrl+Alt+S"}}});
        row("EntriesNotAnArray", "alpha.save", QJsonValue("Ctrl+Alt+S"));
        row("EntriesNull", "alpha.save", QJsonValue(QJsonValue::Null));
        row("EntryWithAWhen", "alpha.save",
            QJsonArray{
                QJsonObject{{"key", "Ctrl+Alt+S"}, {"when", "sessions.list"}}});
        row("EntryWithACommand", "alpha.save",
            QJsonArray{
                QJsonObject{{"key", "Ctrl+Alt+S"}, {"command", "alpha.new"}}});
        row("EntryWithArgs", "alpha.save",
            QJsonArray{QJsonObject{{"key", "Ctrl+Alt+S"}, {"args", 1}}});
        row("EntriesMissing", "alpha.save", QJsonValue(QJsonValue::Undefined));
    }

    void ARefusedRequestWritesNothing() {
        QFETCH(QString, command);
        QFETCH(QJsonValue, entries);
        const QByteArray text =
            "[ {\"key\":\"Ctrl+K\",\"command\":\"alpha.new\"} ]";
        QVERIFY(SaveFile(text));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QJsonObject params{{"command", command}};
        if (!entries.isUndefined()) {
            params.insert("entries", entries);
        }
        const rpc::Result answer = Call("keymap.setCommand", params);
        QVERIFY(!answer);
        QCOMPARE(answer.error().Code,
                 static_cast<int>(rpc::EErrorCode::InvalidParams));
        QCOMPARE(FileBytes(), text);
    }

    void SetOfABareKeyWithAWhenIsAccepted() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QVERIFY(Set("alpha.next", QJsonArray{QJsonObject{{"key", "K"}}},
                    "sessions.list")
                    .has_value());
        QTRY_VERIFY_WITH_TIMEOUT(
            Get("linux")
                .value("bindings")
                .toArray()
                .contains(Binding("K", "alpha.next", "user", "sessions.list")),
            TIMEOUT_MS);
    }

    // No file: the keys of the plugins, chosen for the platform that asks.
    void NoFileHasThePluginsKeysOnly() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const QJsonObject linux = Get("linux");
        QCOMPARE(linux.value("bindings").toArray(),
                 (QJsonArray{
                     Binding("Ctrl+Shift+N", "alpha.new", "alpha"),
                     Binding("J", "alpha.next", "alpha", "sessions.list"),
                     Binding("Ctrl+S", "alpha.save", "alpha"),
                     Binding("J", "beta.next", "beta", "beta.transcript"),
                 }));
        // beta.new loses the pair to alpha.new; beta.mac is for the Mac only.
        QCOMPARE(linux.value("problems").toArray().size(), 1);
        QVERIFY(ProblemsWith(linux, "Ctrl+Shift+N of plugin beta is ignored")
                    .size() == 1);

        const QJsonObject mac = Get("mac");
        QCOMPARE(mac.value("bindings").toArray(),
                 (QJsonArray{
                     Binding("Cmd+N", "alpha.new", "alpha"),
                     Binding("J", "alpha.next", "alpha", "sessions.list"),
                     Binding("Ctrl+S", "alpha.save", "alpha"),
                     Binding("Ctrl+Shift+N", "beta.new", "beta"),
                     Binding("J", "beta.next", "beta", "beta.transcript"),
                     Binding("Cmd+B", "beta.mac", "beta"),
                 }));
        QCOMPARE(mac.value("problems").toArray().size(), 0);
        QVERIFY(Changes().isEmpty());
    }

    void PlatformMustBeMacOrLinux() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        for (const QJsonObject& params :
             {QJsonObject{}, QJsonObject{{"platform", "windows"}},
              QJsonObject{{"platform", 1}}}) {
            const rpc::Result answer = Call("keymap.get", params);
            QVERIFY(!answer);
            QCOMPARE(answer.error().Code,
                     static_cast<int>(rpc::EErrorCode::InvalidParams));
        }
    }

    // The pair (key, when) has one entry: the file over the plugins, and of
    // two entries of the file the lower.
    void FileEntryOverridesAContributionAndTheLowerEntryWins() {
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+S"}, {"command", "beta.next"}},
            // The same key as Ctrl+S, written another way: the same pair.
            QJsonObject{{"key", "ctrl+s"},
                        {"command", "alpha.new"},
                        {"args", QJsonObject{{"category", "work"}}}},
            // Another panel: its own pair, next to the plugins' J.
            QJsonObject{
                {"key", "J"}, {"command", "alpha.next"}, {"when", "other"}},
        }));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const QJsonObject table = Get("linux");
        QCOMPARE(table.value("bindings").toArray(),
                 (QJsonArray{
                     Binding("Ctrl+Shift+N", "alpha.new", "alpha"),
                     Binding("J", "alpha.next", "alpha", "sessions.list"),
                     Binding("Ctrl+S", "alpha.new", "user", {},
                             QJsonObject{{"category", "work"}}),
                     Binding("J", "beta.next", "beta", "beta.transcript"),
                     Binding("J", "alpha.next", "user", "other"),
                 }));
        // A contribution that the file covers is no problem.
        QCOMPARE(table.value("problems").toArray().size(), 1);
    }

    // `command: null` removes the pair with the same `when`, at that point of
    // the file: the entries above go, the ones below stay.
    void NullRemovesTheSamePairOnly() {
        QVERIFY(SaveFile(QJsonArray{
            // Another `when` than the key has: nothing to remove.
            QJsonObject{{"key", "Ctrl+S"},
                        {"when", "sessions.list"},
                        {"command", UNBIND}},
            // For the Mac only.
            QJsonObject{{"mac", "Cmd+N"}, {"command", UNBIND}},
            // The J of alpha: the J of beta is in another panel.
            QJsonObject{
                {"key", "J"}, {"when", "sessions.list"}, {"command", UNBIND}},
            // An entry of the file above the one that removes it, and one
            // below that binds the key again.
            QJsonObject{{"key", "Ctrl+K"}, {"command", "alpha.new"}},
            QJsonObject{{"key", "Ctrl+K"}, {"command", UNBIND}},
            QJsonObject{{"key", "Ctrl+L"}, {"command", "alpha.new"}},
            QJsonObject{{"key", "Ctrl+L"}, {"command", UNBIND}},
            QJsonObject{{"key", "Ctrl+L"}, {"command", "alpha.save"}},
        }));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        QCOMPARE(Get("linux").value("bindings").toArray(),
                 (QJsonArray{
                     Binding("Ctrl+Shift+N", "alpha.new", "alpha"),
                     Binding("Ctrl+S", "alpha.save", "alpha"),
                     Binding("J", "beta.next", "beta", "beta.transcript"),
                     Binding("Ctrl+L", "alpha.save", "user"),
                 }));
        const QJsonObject mac = Get("mac");
        QCOMPARE(mac.value("bindings").toArray(),
                 (QJsonArray{
                     Binding("Ctrl+S", "alpha.save", "alpha"),
                     Binding("Ctrl+Shift+N", "beta.new", "beta"),
                     Binding("J", "beta.next", "beta", "beta.transcript"),
                     Binding("Cmd+B", "beta.mac", "beta"),
                     Binding("Ctrl+L", "alpha.save", "user"),
                 }));
        QCOMPARE(mac.value("problems").toArray().size(), 0);
    }

    // A removal binds nothing: a bare key is no problem for it, and it takes
    // away the contribution that has the same pair.
    void RemovalOfABareKeyIsNoProblem() {
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "J"}, {"command", UNBIND}},
            QJsonObject{
                {"key", "J"}, {"when", "sessions.list"}, {"command", UNBIND}},
        }));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const QJsonObject table = Get("linux");
        QCOMPARE(ProblemsWith(table, "keymap.json entry").size(), 0);
        QCOMPARE(table.value("bindings").toArray(),
                 (QJsonArray{
                     Binding("Ctrl+Shift+N", "alpha.new", "alpha"),
                     Binding("Ctrl+S", "alpha.save", "alpha"),
                     Binding("J", "beta.next", "beta", "beta.transcript"),
                 }));
    }

    // A key of the user's on an internal command is a problem and binds
    // nothing, and so is the key a plugin contributes for it.
    void AKeyOnAnInternalCommandIsAProblem() {
        QVERIFY(WritePlugin(QJsonObject{
            {"id", "gamma"},
            {"version", "1"},
            {"api", "0"},
            {"contributes",
             QJsonObject{
                 {"commands", QJsonArray{QJsonObject{{"id", "gamma.send"},
                                                     {"title", "Send"},
                                                     {"internal", true}}}},
                 {"keybindings",
                  QJsonArray{QJsonObject{{"command", "gamma.send"},
                                         {"key", "Ctrl+Alt+Y"}}}}}}}));
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+Alt+Z"},
                        {"command", "gamma.send"},
                        {"args", QJsonObject{{"text", "hi"}}}},
            QJsonObject{{"key", "F5"}, {"command", "alpha.save"}},
        }));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const QJsonObject linux = Get("linux");
        QCOMPARE(ProblemsWith(linux,
                              "keymap.json entry 0 is ignored: the command "
                              "gamma.send is internal: a key cannot run it"),
                 (QStringList{"keymap.json entry 0 is ignored: the command "
                              "gamma.send is internal: a key cannot run it"}));
        QCOMPARE(
            ProblemsWith(linux, "key Ctrl+Alt+Y of plugin gamma is ignored")
                .size(),
            1);
        for (const QJsonValue& binding : linux.value("bindings").toArray()) {
            QVERIFY(binding.toObject().value("command") != "gamma.send");
        }
        QVERIFY(linux.value("bindings")
                    .toArray()
                    .contains(Binding("F5", "alpha.save", "user")));
    }

    void SetOfAnInternalCommandIsRefused() {
        QVERIFY(WritePlugin(QJsonObject{
            {"id", "gamma"},
            {"version", "1"},
            {"api", "0"},
            {"contributes",
             QJsonObject{
                 {"commands", QJsonArray{QJsonObject{{"id", "gamma.send"},
                                                     {"title", "Send"},
                                                     {"internal", true}}}}}}}));
        const QByteArray text =
            "[ {\"key\":\"Ctrl+K\",\"command\":\"alpha.new\"} ]";
        QVERIFY(SaveFile(text));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const rpc::Result answer =
            Set("gamma.send", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+Y"}}});
        QVERIFY(!answer);
        QCOMPARE(answer.error().Code,
                 static_cast<int>(rpc::EErrorCode::InvalidParams));
        QVERIFY(answer.error().Message.contains(
            "the command gamma.send is internal: a key cannot run it"));
        QCOMPARE(FileBytes(), text);
    }

    void BrokenEntriesAreSkippedWithAProblem() {
        QVERIFY(SaveFile(QJsonArray{
            "text",
            QJsonObject{{"command", "alpha.new"}},
            QJsonObject{{"key", 5}, {"command", "alpha.new"}},
            QJsonObject{{"key", "Ctrl+Shift+Q"}},
            QJsonObject{{"key", "Ctrl+Shift+Q"}, {"command", "nobody.has"}},
            QJsonObject{{"key", "Ctrl+Hyper"}, {"command", "alpha.new"}},
            QJsonObject{{"key", "Cmd+Q"}, {"command", "alpha.new"}},
            QJsonObject{
                {"key", "Ctrl+Q"}, {"when", 3}, {"command", "alpha.new"}},
            QJsonObject{{"key", "Q"}, {"command", "alpha.new"}},
            // For the Mac only: nothing on Linux, and no problem.
            QJsonObject{{"mac", "Cmd+Q"}, {"command", "alpha.new"}},
            // Good, after the broken ones.
            QJsonObject{{"key", "F5"}, {"command", "alpha.save"}},
            QJsonObject{{"key", "Q"},
                        {"when", "sessions.list"},
                        {"command", "alpha.save"}},
        }));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        const QJsonObject linux = Get("linux");
        const QJsonArray bindings = linux.value("bindings").toArray();
        QCOMPARE(bindings.size(), 6);
        QCOMPARE(bindings[4], QJsonValue(Binding("F5", "alpha.save", "user")));
        QCOMPARE(bindings[5], QJsonValue(Binding("Q", "alpha.save", "user",
                                                 "sessions.list")));
        // Entries 0-8 are broken, 9 is for the Mac, 10 and 11 are good.
        QCOMPARE(ProblemsWith(linux, "keymap.json entry").size(), 9);
        const QStringList expected{
            "entry 0 is ignored: it is not an object",
            "entry 1 is ignored: it has neither \"key\" nor \"mac\"",
            "entry 2 is ignored: \"key\" is not a string",
            "entry 3 is ignored: \"command\" is neither a string nor null",
            "entry 4 is ignored: no plugin has the command nobody.has",
            "entry 5 is ignored: \"key\":",
            "entry 6 is ignored: \"key\":",
            "entry 7 is ignored: \"when\" is not a string",
            "entry 8 is ignored: Q has no Cmd, Ctrl or Alt",
        };
        for (const QString& text : expected) {
            QCOMPARE(ProblemsWith(linux, text).size(), 1);
        }
        // The Mac has the same broken entries, and the entry 9 is good there.
        const QJsonObject mac = Get("mac");
        QCOMPARE(ProblemsWith(mac, "keymap.json entry").size(), 9);
        QCOMPARE(mac.value("bindings").toArray().size(), 9);
        QCOMPARE(mac.value("bindings").toArray()[6],
                 QJsonValue(Binding("Cmd+Q", "alpha.new", "user")));
    }

    // An entry without `when` whose key a plugin binds for a panel type does
    // not work in that panel: it stays in the table, and keymap.get says where
    // it is shadowed and by what, with the keys compared as the window
    // compares them (Ctrl+Shift+= is Ctrl++). Entries that hold their own
    // `when`, keys that no plugin binds for a panel and a key a plugin binds
    // without `when` are no shadow.
    void AnEntryWithoutWhenShadowedByAPanelKeyIsAProblem() {
        QVERIFY(WritePlugin(Plugin(
            "shadow", {"shadow.list", "shadow.zoom", "shadow.any"},
            {QJsonObject{{"command", "shadow.list"},
                         {"key", "Ctrl+Alt+L"},
                         {"when", "sessions.list"}},
             QJsonObject{{"command", "shadow.zoom"},
                         {"key", "Ctrl++"},
                         {"when", "terminal.view"}},
             QJsonObject{{"command", "shadow.any"}, {"key", "Ctrl+Alt+A"}}})));
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+Alt+L"}, {"command", "alpha.save"}},
            QJsonObject{{"key", "Ctrl+Shift+="}, {"command", "alpha.new"}},
            // Its own panel, and a key no plugin holds for a panel.
            QJsonObject{{"key", "Ctrl+Alt+L"},
                        {"when", "other"},
                        {"command", "alpha.next"}},
            QJsonObject{{"key", "Ctrl+Alt+A"}, {"command", "alpha.save"}},
        }));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        for (const QString& platform : {"linux", "mac"}) {
            const QJsonObject table = Get(platform);
            QCOMPARE(ProblemsWith(table, "does not work").size(), 2);
            QCOMPARE(ProblemsWith(table,
                                  "keymap.json entry 0: Ctrl+Alt+L does not "
                                  "work in sessions.list: shadow.list has it "
                                  "there")
                         .size(),
                     1);
            QCOMPARE(ProblemsWith(table,
                                  "keymap.json entry 1: Ctrl+Shift+= does not "
                                  "work in terminal.view: shadow.zoom has it "
                                  "there")
                         .size(),
                     1);
            // The shadowed entry is still in the table: it works elsewhere.
            const QJsonArray bindings = table.value("bindings").toArray();
            QVERIFY(
                bindings.contains(Binding("Ctrl+Alt+L", "alpha.save", "user")));
            QVERIFY(bindings.contains(
                Binding("Ctrl+Shift+=", "alpha.new", "user")));
        }
    }

    // The plugins hold the key of the entry for one panel type in two spellings
    // (Ctrl++ and Ctrl+Shift+=): one problem for the entry and the panel type.
    void TwoSpellingsOfAPanelKeyAreOneProblem() {
        QVERIFY(WritePlugin(Plugin("spell", {"spell.one", "spell.two"},
                                   {QJsonObject{{"command", "spell.one"},
                                                {"key", "Ctrl++"},
                                                {"when", "terminal.view"}},
                                    QJsonObject{{"command", "spell.two"},
                                                {"key", "Ctrl+Shift+="},
                                                {"when", "terminal.view"}}})));
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+Shift+="}, {"command", "alpha.new"}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        for (const QString& platform : {"linux", "mac"}) {
            const QJsonObject table = Get(platform);
            QCOMPARE(ProblemsWith(table, "does not work").size(), 1);
            QCOMPARE(ProblemsWith(table, "in terminal.view").size(), 1);
        }
    }

    // A command whose own key for a panel type is the key of its entry without
    // `when` is not shadowed by itself.
    void TheSameCommandInAPanelIsNoShadow() {
        QVERIFY(WritePlugin(Plugin("same", {"same.run", "same.other"},
                                   {QJsonObject{{"command", "same.run"},
                                                {"key", "Ctrl+Alt+L"},
                                                {"when", "sessions.list"}},
                                    QJsonObject{{"command", "same.other"},
                                                {"key", "Ctrl+Alt+M"},
                                                {"when", "sessions.list"}}})));
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+Alt+L"}, {"command", "same.run"}},
            // Barrier: another command's key for the panel does shadow.
            QJsonObject{{"key", "Ctrl+Alt+M"}, {"command", "same.run"}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());

        for (const QString& platform : {"linux", "mac"}) {
            const QJsonObject table = Get(platform);
            QCOMPARE(ProblemsWith(table, "does not work").size(), 1);
            QCOMPARE(ProblemsWith(table,
                                  "keymap.json entry 1: Ctrl+Alt+M does "
                                  "not work in sessions.list: "
                                  "same.other has it there")
                         .size(),
                     1);
        }
    }

    // After a save by rename, the editor's way, one event after the delay,
    // with the table of each platform that a window asked for.
    void SavingByRenameGivesOneEventForEachPlatform() {
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+S"}, {"command", "alpha.new"}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        const QJsonObject before = Get("linux");
        QCOMPARE(Get("mac").value("bindings").toArray().size(), 6);

        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+S"}, {"command", "beta.new"}}}));
        QTRY_COMPARE_WITH_TIMEOUT(Changes().size(), 2, TIMEOUT_MS);
        QTest::qWait(SETTLE_MS);
        QCOMPARE(Changes().size(), 2);
        QStringList platforms;
        for (const QJsonObject& change : Changes()) {
            platforms.append(change.value("platform").toString());
        }
        platforms.sort();
        QCOMPARE(platforms, (QStringList{"linux", "mac"}));
        for (QJsonObject change : Changes()) {
            const QString platform = change.value("platform").toString();
            change.remove("platform");
            QCOMPARE(change, Get(platform));
            QVERIFY(change.value("bindings")
                        .toArray()
                        .contains(Binding("Ctrl+S", "beta.new", "user")));
        }
        QVERIFY(Get("linux") != before);

        // A second save is seen too: the file that replaced the old one is
        // watched again.
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+S"}, {"command", "alpha.next"}}}));
        QTRY_COMPARE_WITH_TIMEOUT(Changes().size(), 4, TIMEOUT_MS);
        QTest::qWait(SETTLE_MS);
        QCOMPARE(Changes().size(), 4);
    }

    // A writer that writes in place and not by rename, in chunks that come
    // within the delay of the service: there is one event, for the whole file.
    // Whether the chunks came within the delay depends on the writer being on
    // the CPU, so the writer times itself: a round in which it took long is not
    // the case under test and is done again, until the deadline.
    void ChunksWithinTheDelayGiveOneEvent() {
        QVERIFY(SaveFile(QJsonArray{}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        Get("linux");

        const QByteArray whole =
            R"([{"key": "Ctrl+S", "command": "beta.new"}])";
        const qsizetype third = whole.size() / 3;
        const QJsonObject wholeBinding = Binding("Ctrl+S", "beta.new", "user");
        const QJsonObject closing = Binding("Ctrl+S", "alpha.next", "user");
        QElapsedTimer deadline;
        deadline.start();
        while (!deadline.hasExpired(TIMEOUT_MS)) {
            const qsizetype before = Changes().size();
            QElapsedTimer writing;
            writing.start();
            QFile file(KeymapPath());
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            for (const QByteArray& chunk :
                 {whole.left(third), whole.mid(third, third),
                  whole.mid(2 * third)}) {
                QCOMPARE(file.write(chunk), qsizetype(chunk.size()));
                QVERIFY(file.flush());
            }
            file.close();
            const bool withinTheDelay = writing.elapsed() < CHUNKS_WITHIN_MS;

            // The event of the writes, then the event of a later save by
            // rename. All the writes are over before that save, so the event
            // of the saved file is the last one of the round.
            QTRY_VERIFY_WITH_TIMEOUT(Changes().size() > before, TIMEOUT_MS);
            QVERIFY(SaveFile(QJsonArray{
                QJsonObject{{"key", "Ctrl+S"}, {"command", "alpha.next"}}}));
            QTRY_VERIFY_WITH_TIMEOUT(
                Changes().size() > before + 1 && Changes()
                                                     .last()
                                                     .value("bindings")
                                                     .toArray()
                                                     .contains(closing),
                TIMEOUT_MS);
            if (!withinTheDelay) {
                continue;
            }
            QCOMPARE(Changes().size(), before + 2);
            QVERIFY(Changes()[before]
                        .value("bindings")
                        .toArray()
                        .contains(wholeBinding));
            QCOMPARE(ProblemsWith(Changes()[before], "keymap.json is ignored")
                         .size(),
                     0);
            return;
        }
        QFAIL("the writer was never fast enough to keep within the delay");
    }

    // A writer that pauses between the chunks for longer than the delay may
    // give an event for the half of the file; the half keeps the version
    // before it, and the last event has the whole file.
    void ASlowWriteEndsWithTheWholeFile() {
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+L"}, {"command", "alpha.save"}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        Get("linux");

        QFile file(KeymapPath());
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const QByteArray whole =
            R"([{"key": "Ctrl+S", "command": "beta.new"}])";
        for (qsizetype from = 0; from < whole.size(); from += 10) {
            QCOMPARE(file.write(whole.mid(from, 10)),
                     qsizetype(whole.mid(from, 10).size()));
            QVERIFY(file.flush());
            QTest::qWait(30);
        }
        file.close();
        const auto hasWhole = [this] {
            return !Changes().isEmpty() &&
                   Changes()
                       .last()
                       .value("bindings")
                       .toArray()
                       .contains(Binding("Ctrl+S", "beta.new", "user"));
        };
        QTRY_VERIFY_WITH_TIMEOUT(hasWhole(), TIMEOUT_MS);
        QTest::qWait(SETTLE_MS);
        QVERIFY(hasWhole());
        QCOMPARE(
            ProblemsWith(Changes().last(), "keymap.json is ignored").size(), 0);
        // An event before it is the half of the file: the old table stays.
        for (const QJsonObject& change :
             Changes().first(Changes().size() - 1)) {
            QVERIFY(change.value("bindings")
                        .toArray()
                        .contains(Binding("Ctrl+L", "alpha.save", "user")));
            QCOMPARE(ProblemsWith(change, "the version before it stays").size(),
                     1);
        }
    }

    // The table of a platform that no window asked for is not published.
    void NoEventForAPlatformNobodyAskedFor() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QCOMPARE(Get("linux").value("problems").toArray().size(), 1);
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+S"}, {"command", "beta.new"}}}));
        QTRY_COMPARE_WITH_TIMEOUT(Changes().size(), 1, TIMEOUT_MS);
        QTest::qWait(SETTLE_MS);
        QCOMPARE(Changes().size(), 1);
        QCOMPARE(Changes()[0].value("platform"), QJsonValue("linux"));
    }

    // Rewriting the file with what it had says nothing, and neither do the
    // other documents of the directory.
    void ChangesThatLeaveTheFileAsItWasAreNotPublished() {
        const QJsonArray entries{
            QJsonObject{{"key", "Ctrl+S"}, {"command", "beta.new"}}};
        QVERIFY(SaveFile(entries));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        Get("linux");
        QVERIFY(SaveFile(entries));
        QVERIFY(Call("store.set", {{"plugin", "alpha"},
                                   {"document", QJsonObject{{"a", 1}}}}));
        QTest::qWait(SETTLE_MS);
        QVERIFY(Changes().isEmpty());
        // And the watch is alive.
        QVERIFY(SaveFile(QJsonArray{}));
        QTRY_COMPARE_WITH_TIMEOUT(Changes().size(), 1, TIMEOUT_MS);
    }

    // A file that cannot be used leaves the table of the version before it, and
    // the problem goes with the next good one.
    void BrokenFileKeepsThePreviousTableAndReportsAProblem_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<QString>("problem");
        QTest::newRow("not JSON")
            << QByteArray("[{\"key\": ") << "it is not JSON";
        QTest::newRow("not an array")
            << QByteArray("{\"key\": \"J\"}") << "it is not an array";
        // Valid JSON, one byte over the limit.
        QByteArray big("[");
        big.append(QByteArray(1024 * 1024 - 1, ' ')).append(']');
        QTest::newRow("over 1 MiB") << big << "it is over 1 MiB";
        QByteArray limit("[");
        limit.append(QByteArray(1024 * 1024 - 2, ' ')).append(']');
        QTest::newRow("exactly 1 MiB is read") << limit << QString();
    }

    void BrokenFileKeepsThePreviousTableAndReportsAProblem() {
        QFETCH(QByteArray, bytes);
        QFETCH(QString, problem);
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+S"}, {"command", "beta.new"}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        const QJsonObject good = Get("linux");
        QVERIFY(good.value("bindings")
                    .toArray()
                    .contains(Binding("Ctrl+S", "beta.new", "user")));

        QVERIFY(SaveFile(bytes));
        QTRY_COMPARE_WITH_TIMEOUT(Changes().size(), 1, TIMEOUT_MS);
        const QJsonObject changed = Changes()[0];
        if (problem.isEmpty()) {
            // Whitespace only around an empty array: an empty file.
            QVERIFY(ProblemsWith(changed, "keymap.json is ignored").isEmpty());
            QVERIFY(!changed.value("bindings")
                         .toArray()
                         .contains(Binding("Ctrl+S", "beta.new", "user")));
            return;
        }
        QCOMPARE(changed.value("bindings"), good.value("bindings"));
        const QStringList found = ProblemsWith(changed, problem);
        QCOMPARE(found.size(), 1);
        QVERIFY(found[0].startsWith("keymap.json is ignored: "));
        QVERIFY(found[0].endsWith("; the version before it stays"));
        QJsonObject withoutPlatform = changed;
        withoutPlatform.remove("platform");
        QCOMPARE(Get("linux"), withoutPlatform);

        // The next good file brings back the table and clears the problem.
        QVERIFY(SaveFile(QJsonArray{}));
        QTRY_COMPARE_WITH_TIMEOUT(Changes().size(), 2, TIMEOUT_MS);
        QCOMPARE(ProblemsWith(Changes()[1], "keymap.json is ignored").size(),
                 0);
        QVERIFY(!Changes()[1]
                     .value("bindings")
                     .toArray()
                     .contains(Binding("Ctrl+S", "beta.new", "user")));
    }

    // At start there is no version before: the plugins' keys stand alone.
    void BrokenFileAtStartLeavesThePluginsKeys() {
        QVERIFY(SaveFile(QByteArray("not json")));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        const QJsonObject table = Get("linux");
        QCOMPARE(table.value("bindings").toArray().size(), 4);
        const QStringList found = ProblemsWith(table, "keymap.json is ignored");
        QCOMPARE(found.size(), 1);
        QVERIFY(!found[0].contains("stays"));
    }

    // The file made after the start, in a directory made after it, and
    // deleted: the plugins' keys stand alone again.
    void FileComesAndGoes() {
        QVERIFY(QDir(Daemon_->ConfigPath()).removeRecursively());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QCOMPARE(Get("linux").value("bindings").toArray().size(), 4);

        QVERIFY(QDir().mkpath(Daemon_->ConfigPath()));
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+S"}, {"command", "beta.new"}}}));
        QTRY_COMPARE_WITH_TIMEOUT(Changes().size(), 1, TIMEOUT_MS);
        QVERIFY(Changes()[0]
                    .value("bindings")
                    .toArray()
                    .contains(Binding("Ctrl+S", "beta.new", "user")));

        QVERIFY(QFile::remove(KeymapPath()));
        QTRY_COMPARE_WITH_TIMEOUT(Changes().size(), 2, TIMEOUT_MS);
        QCOMPARE(Changes()[1].value("bindings").toArray().size(), 4);
        QTest::qWait(SETTLE_MS);
        QCOMPARE(Changes().size(), 2);
    }

    // A directory Qt cannot watch (no read permission) is refused by
    // addPaths on every Sync, and every change of the file runs one: the log
    // says so once. The file is watched on its own, and a change to it is the
    // barrier: its event comes after the Sync that one runs.
    void ADirectoryThatCannotBeWatchedIsLoggedOnce() {
#ifndef Q_OS_LINUX
        // inotify refuses a directory that is not readable; kqueue and
        // FSEvents of macOS do not.
        QSKIP("the watch of an unreadable directory fails on Linux only");
#endif
        if (::geteuid() == 0) {
            QSKIP("root reads any directory: the watch does not fail");
        }
        QVERIFY(QDir().mkpath(Daemon_->ConfigPath()));
        QVERIFY(SaveFile(QJsonArray{}));
        QVERIFY(QFile::setPermissions(Daemon_->ConfigPath(),
                                      QFile::WriteOwner | QFile::ExeOwner));
        const QString log = QDir::cleanPath(Daemon_->PluginsPath() +
                                            QStringLiteral("/../roostd.log"));
        QVERIFY(Daemon_->Start(ROOSTD_PATH, {"--log", log}));
        QVERIFY(Connect());
        QCOMPARE(Get("linux").value("bindings").toArray().size(), 4);

        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+S"}, {"command", "beta.new"}}}));
        QTRY_COMPARE_WITH_TIMEOUT(Changes().size(), 1, TIMEOUT_MS);
        QVERIFY(SaveFile(QJsonArray{
            QJsonObject{{"key", "Ctrl+K"}, {"command", "beta.new"}}}));
        QTRY_COMPARE_WITH_TIMEOUT(Changes().size(), 2, TIMEOUT_MS);

        QVERIFY(Daemon_->Stop());
        QFile logFile(log);
        QVERIFY(logFile.open(QIODevice::ReadOnly));
        // The plugin watcher warns of the same directory in its own words.
        QCOMPARE(logFile.readAll().count("; a change in them does not reload"),
                 1);
    }

    // A file under the limit whose table does not fit a frame (a problem for
    // each of its entries): the answer is InternalError, and the daemon lives.
    void TableThatDoesNotFitAFrameIsInternalError() {
        QByteArray bytes("[");
        while (bytes.size() < 1024 * 1024 - 8) {
            bytes.append("{},");
        }
        bytes.append("{}]");
        QVERIFY(bytes.size() <= 1024 * 1024);
        QVERIFY(SaveFile(bytes));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        const rpc::Result answer = Call("keymap.get", {{"platform", "linux"}});
        QVERIFY(!answer);
        QCOMPARE(answer.error().Code,
                 static_cast<int>(rpc::EErrorCode::InternalError));

        // Nothing is published for it either; the next good file is.
        QCOMPARE(Changes().size(), 0);
        QVERIFY(SaveFile(QJsonArray{}));
        QTRY_VERIFY_WITH_TIMEOUT(Call("keymap.get", {{"platform", "linux"}}),
                                 TIMEOUT_MS);
    }

    // The platform is remembered from a good answer; then the file grows to a
    // table that does not fit an event. It is not published, the daemon keeps
    // answering, and the next good file is published.
    void EventThatDoesNotFitAFrameIsNotPublished() {
        QVERIFY(SaveFile(QJsonArray{}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QVERIFY(!Get("linux").isEmpty());

        QByteArray bytes("[");
        while (bytes.size() < 1024 * 1024 - 8) {
            bytes.append("{},");
        }
        bytes.append("{}]");
        QVERIFY(bytes.size() <= 1024 * 1024);
        QVERIFY(SaveFile(bytes));
        // The daemon has read the file once keymap.get says the table is too
        // big; any other failure (a timeout, a lost connection) is not that.
        // An event of the change would go out in the same step, on the same
        // connection, before this answer.
        rpc::Result answer;
        QTRY_VERIFY_WITH_TIMEOUT(
            !(answer = Call("keymap.get", {{"platform", "linux"}})),
            TIMEOUT_MS);
        QCOMPARE(answer.error().Code,
                 static_cast<int>(rpc::EErrorCode::InternalError));
        QCOMPARE(answer.error().Message,
                 QString("the keymap is too big for a frame"));
        QCOMPARE(Changes().size(), 0);

        QVERIFY(SaveFile(QJsonArray{}));
        QTRY_COMPARE_WITH_TIMEOUT(Changes().size(), 1, TIMEOUT_MS);
        QCOMPARE(Changes()[0].value("platform"), QJsonValue("linux"));
    }

    // What a connection asked for is forgotten when it closes: the platform
    // that nobody asks for any more is not published.
    void ClosedConnectionIsForgotten() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(Connect());
        QVERIFY(!Get("mac").isEmpty());
        Events_.reset();
        Client_.reset();

        // A second connection asks for the other platform. roostd says nothing
        // when it has seen the first connection go, so each change is a probe:
        // the daemon publishes the platforms in the order mac, linux, in one
        // step, so the event for linux, which this connection asked for, is the
        // last of the change, and a mac event before it shows that the daemon
        // still remembers the first connection. Then the next change tries
        // again, until the deadline.
        QVERIFY(Connect());
        QVERIFY(!Get("linux").isEmpty());
        QElapsedTimer deadline;
        deadline.start();
        for (int change = 0; !deadline.hasExpired(TIMEOUT_MS); ++change) {
            const qsizetype before = Changes().size();
            // Each file is not the one before it, or nothing is published.
            QVERIFY(SaveFile(change % 2 == 0 ? QJsonArray{QJsonObject{
                                                   {"key", "Ctrl+S"},
                                                   {"command", "beta.new"}}}
                                             : QJsonArray{}));
            QTRY_VERIFY_WITH_TIMEOUT(
                Changes().size() > before &&
                    Changes().last().value("platform") == QJsonValue("linux"),
                TIMEOUT_MS);
            if (Changes().size() == before + 1) {
                return;
            }
        }
        QFAIL("the daemon still publishes for the closed connection");
    }
};

QTEST_GUILESS_MAIN(KeymapServiceTest)
#include "keymap_service_test.moc"
