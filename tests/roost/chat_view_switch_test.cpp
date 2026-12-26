// The setting `openInChat` of the plugin chat (#804): what a session opens in
// at the terminal of the default layout, the TUI of its agent or the panel
// chat.view. The real window with the default layout (the sessions list and
// the terminal), the real roostd, the real built plugins. `fixchat` is an agent
// with the capability `chat` (a fixture backend answers its chat commands);
// `claude` behind a fake `claude` has none, so its sessions stay in the
// terminal. Every warning fails a case.

#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QQmlExpression>
#include <QQmlExtensionPlugin>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>

#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "roost/layout_commands.hpp"
#include "roost/layout_model.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

const QString ONE = QStringLiteral("fc-1");
const QString TWO = QStringLiteral("fc-2");
const QString TERMINAL_VIEW = QStringLiteral("terminal.view");
const QString CHAT_VIEW = QStringLiteral("chat.view");
const QString SLOT = QStringLiteral("terminal");

// The dark theme for the pictures, as in panel_header_test.cpp.
const QByteArray DARK_THEME = R"({
    "windowBackground": "#11161c", "windowText": "#e6edf3",
    "controlBackground": "#1b222a", "inputBackground": "#151b22",
    "panelBackground": "#1a2129", "overlayBackground": "#f21a2129",
    "text": "#e6edf3", "textStrong": "#e6edf3",
    "textSecondary": "#a9b6c3", "textMuted": "#93a1b0",
    "accent": "#7fb0ff", "accentTint": "#1c2f4d",
    "selection": "#2a4a7a", "cursorFocused": "#1e2a3a",
    "cursorUnfocused": "#1a222b", "warning": "#e0b36a",
    "error": "#ff7b80", "canvas": "#11161c", "surface": "#1a2129",
    "line": "#2b3540", "selectedBackground": "#1c2f4d",
    "focus": "#7fb0ff", "primary": "#3d78d8",
    "primaryHover": "#4a86e8", "hoverBackground": "#212a34",
    "pressedBackground": "#2a3542", "codeBackground": "#232d38",
    "promptBackground": "#1c2f4d", "stateWorking": "#6fcf8a",
    "primaryText": "#ffffff", "terminalBackground": "#11161c",
    "terminalForeground": "#d6dde4"
})";

// A key of the terminal, in keymap.json: it runs a command of the fixture.
const QByteArray KEYMAP =
    R"([{"key": "Ctrl+Alt+Y", "command": "fixture.echo",
         "when": "terminal.view"}])"
    "\n";

QJsonObject Blocked() {
    return {{"rev", 1},
            {"items", QJsonArray{QJsonObject{{"id", "m0"},
                                             {"seq", 0},
                                             {"kind", "assistant"},
                                             {"text", "Shall I go on?"}}}},
            {"more", false},
            {"status", QJsonObject{{"state", "blocked"}}},
            {"runtime", QJsonObject{{"state", "ready"}}}};
}

}  // namespace

// Watches the terminal panel that the chat has taken the place of: the sessions
// it was given, and the states its terminal went through.
class TerminalWatch : public QObject {
    Q_OBJECT

public:
    explicit TerminalWatch(QQuickItem* panel) : Panel_(panel) {
        connect(panel, SIGNAL(sessionChanged()), this, SLOT(OnSession()));
        connect(panel->findChild<QQuickItem*>("terminal"),
                SIGNAL(statusChanged()), this, SLOT(OnStatus()));
    }
    QStringList Sessions;  // ids it was given, never empty ones
    QStringList Statuses;

private slots:
    void OnSession() {
        QVariant session = Panel_->property("session");
        if (session.metaType() == QMetaType::fromType<QJSValue>()) {
            session = session.value<QJSValue>().toVariant();
        }
        const QString id = session.toMap().value("id").toString();
        if (!id.isEmpty()) {
            Sessions << id;
        }
    }
    void OnStatus() {
        Statuses << Panel_->findChild<QQuickItem*>("terminal")
                        ->property("status")
                        .toString();
    }

private:
    QQuickItem* Panel_;
};

class ChatViewSwitchTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;
    std::optional<ScopedEnv> Theme_;

    QString PluginDir() const { return Dir_->filePath("plugins/fixchat"); }

    static bool Save(const QString& path, const QJsonObject& json) {
        QSaveFile file(path);
        return file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(json).toJson()) >= 0 && file.commit();
    }

    // The plugin of the agent `fixchat` (a chat), two sessions, and the answers
    // of its chat commands: a session that is blocked, open from the first
    // call.
    bool WriteFixchat() const {
        QDir directory(PluginDir());
        if (!directory.mkpath(".") ||
            !QFile::link(QStringLiteral(FIXTURE_BACKEND_PATH),
                         directory.filePath("backend"))) {
            return false;
        }
        QJsonArray commands{
            QJsonObject{{"id", "fixture.notify"}, {"title", "fixture.notify"}},
            QJsonObject{{"id", "fixture.echo"}, {"title", "fixture.echo"}}};
        for (const char* verb :
             {"open", "close", "history", "send", "interrupt", "setup"}) {
            commands.append(
                QJsonObject{{"id", QString("fixchat.chat.") + verb},
                            {"title", QString("fixchat.chat.") + verb},
                            {"internal", true}});
        }
        const QJsonObject manifest{
            {"id", "fixchat"},
            {"version", "1"},
            {"api", "0"},
            {"backend", QJsonObject{{"command", QJsonArray{"backend"}}}},
            {"contributes",
             QJsonObject{
                 {"commands", commands},
                 {"agents", QJsonArray{QJsonObject{
                                {"id", "fixchat"},
                                {"capabilities",
                                 QJsonArray{"chat", "nativeTuiAttach"}}}}}}}};
        QJsonArray sessions;
        for (const QString& id : {ONE, TWO}) {
            sessions.append(QJsonObject{{"id", id},
                                        {"state", "idle"},
                                        {"title", "Chat " + id},
                                        {"cwd", "/"}});
        }
        const QJsonObject agent{
            {"agent.listSessions",
             QJsonObject{{"fixchat", QJsonObject{{"result", sessions}}}}}};
        const QJsonObject chat{
            {"open", QJsonObject{{"result", Blocked()}}},
            {"close", QJsonObject{{"result", QJsonValue::Null}}},
            {"send",
             QJsonObject{{"result", QJsonValue::Null},
                         {"holdUntilFile", Dir_->filePath("release-send")}}}};
        QFile keymap(Dir_->filePath("config/keymap.json"));
        return QDir().mkpath(Dir_->filePath("config")) &&
               Save(directory.filePath("plugin.json"), manifest) &&
               Save(directory.filePath("agent.json"), agent) &&
               Save(directory.filePath("chat.json"), chat) &&
               keymap.open(QIODevice::WriteOnly) &&
               keymap.write(KEYMAP) == KEYMAP.size();
    }

    // The calls the backend has had of the chat verb.
    int Calls(const QString& verb) const {
        int count = 0;
        for (const QByteArray& line :
             ReadFile(PluginDir() + "/chat.calls").split('\n')) {
            count += QJsonDocument::fromJson(line)
                         .object()
                         .value("verb")
                         .toString() == verb;
        }
        return count;
    }

    // `claude` declares the capability `chat` now; the cases take it away to
    // have an agent that has no chat.
    void Boot(bool claudeWithoutChat = true, bool twoLists = false) {
        FailOnWarnings();
        ClaudeWithoutChat_ = claudeWithoutChat;
        SessionsWindow::Boot(6, FAKE_CLAUDE, false, [this, twoLists] {
            return WriteFixchat() && (!twoLists || SeedTwoLists());
        });
    }

    // Two lists, each with the terminal it feeds, in a layout document written
    // before roostd starts.
    bool SeedTwoLists() const {
        const auto terminal = [](const QString& instance, const QString& list) {
            LayoutNode node;
            node.Instance = instance;
            node.Panel = TERMINAL_VIEW;
            node.Links = {
                {"session",
                 {.From = list, .Output = "selected", .Problem = {}}}};
            return node;
        };
        const auto listLeaf = [](const QString& instance) {
            LayoutNode node;
            node.Instance = instance;
            node.Panel = "sessions.list";
            return node;
        };
        LayoutNode root;
        root.Kind = ELayoutNodeKind::Split;
        root.Horizontal = true;
        root.Children = {listLeaf("list"), terminal(SLOT, "list"),
                         listLeaf("list-2"), terminal("terminal-2", "list-2")};
        root.Sizes = {LayoutSize::Px(200), LayoutSize::Rest(),
                      LayoutSize::Px(200), LayoutSize::Rest()};
        QSaveFile file(Dir_->filePath("config/layout.json"));
        return file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(LayoutToJson(Layout{.Root = root}))
                              .toJson()) >= 0 &&
               file.commit();
    }

    // The panel has the keyboard in its slot.
    bool HasKeyboard(const QString& instance) {
        return SlotByInstance(instance) != nullptr &&
               SlotByInstance(instance)->hasActiveFocus();
    }

    const LayoutNode* LeafOf(const QString& instance) {
        return FindLeaf(Shell_->CurrentLayout().Root, instance);
    }

    // The setting, as the page of the plugin writes it.
    void SetOpenInChat(bool on) {
        const QFuture<rpc::Result> run = Api_->Store().Patch(
            "chat", QJsonObject{{"settings", QJsonObject{{"openInChat", on}}}});
        QTRY_VERIFY_WITH_TIMEOUT(run.isFinished(), TIMEOUT_MS);
        QVERIFY(run.result().has_value());
    }

    // The list opens the session, as the click of a notification does: the
    // terminal slot gets it through its link.
    void Select(const QString& agent, const QString& id) {
        // The list drops the command while it is replacing its rows.
        QTRY_VERIFY_WITH_TIMEOUT(RowOfId("list", id) >= 0, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            !PanelByInstance("list")->property("resetting").toBool(),
            TIMEOUT_MS);
        const QFuture<rpc::Result> run = Api_->Commands().Run(
            "sessions.open", QJsonObject{{"agent", agent}, {"id", id}});
        QTRY_VERIFY_WITH_TIMEOUT(run.isFinished(), TIMEOUT_MS);
        QVERIFY(run.result().has_value());
        QTRY_COMPARE_WITH_TIMEOUT(SelectedOf("list"), id, TIMEOUT_MS);
    }

    QQuickItem* TheSlot() { return SlotByInstance(SLOT); }
    QQuickItem* Chat() {
        return TheSlot() == nullptr
                   ? nullptr
                   : TheSlot()->property("otherPanel").value<QQuickItem*>();
    }
    QString ShownType() {
        return TheSlot() == nullptr
                   ? QString()
                   : TheSlot()->property("shownType").toString();
    }
    static bool IsShown(const QQuickItem* item) {
        return item != nullptr && item->isVisible() && item->width() > 0 &&
               item->height() > 0;
    }
    // The id of the session a panel was given; empty without one.
    static QString SessionOf(const QQuickItem* panel) {
        QVariant session = panel->property("session");
        if (session.metaType() == QMetaType::fromType<QJSValue>()) {
            session = session.value<QJSValue>().toVariant();
        }
        return session.toMap().value("id").toString();
    }
    // The terminal shows the session; the chat is not there.
    bool TerminalShows(const QString& id) {
        return ShownType() == TERMINAL_VIEW && IsShown(PanelByInstance(SLOT)) &&
               SessionOf(PanelByInstance(SLOT)) == id &&
               (Chat() == nullptr ||
                (!IsShown(Chat()) && SessionOf(Chat()).isEmpty()));
    }
    // The chat shows the session; the terminal holds none.
    bool ChatShows(const QString& id) {
        return ShownType() == CHAT_VIEW && IsShown(Chat()) &&
               SessionOf(Chat()) == id && !IsShown(PanelByInstance(SLOT)) &&
               SessionOf(PanelByInstance(SLOT)).isEmpty();
    }
    // The sessions the window says it shows (window.shownSessions).
    QJsonArray ShownSessions() {
        if (!WindowMethods_) {
            WindowMethods_ = std::make_unique<WindowMethods>(*Api_, *Window());
        }
        const QFuture<rpc::Result> run =
            Api_->Dispatch().Call("window.shownSessions", {}, Window());
        if (!QTest::qWaitFor([&] { return run.isFinished(); }, TIMEOUT_MS) ||
            !run.result()) {
            return {};
        }
        return run.result()->toObject().value("sessions").toArray();
    }
    void WaitForTheChatSlot() {
        QTRY_VERIFY_WITH_TIMEOUT(Chat() != nullptr, TIMEOUT_MS);
    }

    // The key of ChatPanel.draftKey.
    static QString DraftKey(const QString& id) { return "fixchat\n" + id; }

    static QQuickItem* InputOf(QQuickItem* chat) {
        return chat == nullptr ? nullptr
                               : chat->findChild<QQuickItem*>("chatInput");
    }
    static QString TextOf(QQuickItem* chat) {
        QQuickItem* input = InputOf(chat);
        return input == nullptr ? QString()
                                : input->property("text").toString();
    }
    // Puts the text into the field of the chat, as typing does.
    static void Enter(QQuickItem* chat, const QString& text) {
        QVERIFY(InputOf(chat) != nullptr);
        QVERIFY(QMetaObject::invokeMethod(InputOf(chat), "insert",
                                          Q_ARG(int, 0), Q_ARG(QString, text)));
    }
    static int ImagesOf(QQuickItem* chat) {
        QVariant images = chat->property("images");
        if (images.metaType() == QMetaType::fromType<QJSValue>()) {
            images = images.value<QJSValue>().toVariant();
        }
        return static_cast<int>(images.toList().size());
    }
    static void PasteImage(QQuickItem* chat) {
        QImage picture(8, 8, QImage::Format_RGB32);
        picture.fill(Qt::red);
        QGuiApplication::clipboard()->setImage(picture);
        QVERIFY(QMetaObject::invokeMethod(chat, "pasteImage"));
        QTRY_COMPARE_WITH_TIMEOUT(ImagesOf(chat), 1, TIMEOUT_MS);
    }

    // The drafts of the document of the plugin chat, as roostd keeps them.
    QJsonObject StoredDrafts() {
        const QFuture<rpc::Result> run = Api_->Store().Get("chat");
        if (!QTest::qWaitFor([&] { return run.isFinished(); }, TIMEOUT_MS) ||
            !run.result()) {
            return {};
        }
        return run.result()
            ->toObject()
            .value("document")
            .toObject()
            .value("drafts")
            .toObject();
    }
    QString StoredText(const QString& id) {
        return StoredDrafts()
            .value(DraftKey(id))
            .toObject()
            .value("text")
            .toString();
    }

    // The setting off, session ONE, the chat of it by the command.
    void OpenTheChatOfOne() {
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
    }

private slots:
    void TheDraftOutlivesThePanelThatGoesWithTheView() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenTheChatOfOne();
        Enter(Chat(), "kept");
        PasteImage(Chat());
        QPointer<QQuickItem> before = Chat();
        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(before.isNull(), TIMEOUT_MS);
        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf(Chat()), QString("kept"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ImagesOf(Chat()), 1, TIMEOUT_MS);
    }

    void TheDraftOutlivesThePanelThatGoesWithTheSession() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenTheChatOfOne();
        Enter(Chat(), "of one");
        PasteImage(Chat());
        QPointer<QQuickItem> before = Chat();
        Select("fixchat", TWO);
        QTRY_VERIFY_WITH_TIMEOUT(before.isNull(), TIMEOUT_MS);
        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(TWO), TIMEOUT_MS);
        QCOMPARE(TextOf(Chat()), QString());
        QCOMPARE(ImagesOf(Chat()), 0);
        OpenTheChatOfOne();
        QTRY_COMPARE_WITH_TIMEOUT(TextOf(Chat()), QString("of one"),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ImagesOf(Chat()), 1, TIMEOUT_MS);
    }

    // The window closes right after the last edit, before the delay of the
    // write is over.
    void TheTextOutlivesTheWindow() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenTheChatOfOne();
        Enter(Chat(), "after a restart");
        CloseWindow();
        OpenWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenTheChatOfOne();
        QTRY_COMPARE_WITH_TIMEOUT(TextOf(Chat()), QString("after a restart"),
                                  TIMEOUT_MS);
    }

    // roostd goes and comes back under a chat that stays: the pictures stay,
    // and what it did not get is written to it.
    void TheDraftOutlivesTheConnection() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        PasteImage(Chat());
        Enter(Chat(), "offline");
        StopDaemon();
        QTRY_VERIFY_WITH_TIMEOUT(!Api_->IsConnected(), TIMEOUT_MS);
        QVERIFY(StartDaemon());
        QTRY_VERIFY_WITH_TIMEOUT(Api_->IsConnected(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(StoredText(ONE), QString("offline"),
                                  TIMEOUT_MS);
        QCOMPARE(TextOf(Chat()), QString("offline"));
        QCOMPARE(ImagesOf(Chat()), 1);
    }

    // The answer of the store is delivered after the person has typed: it does
    // not take the text back. The other draft of the same answer says that it
    // has arrived.
    void ALateAnswerOfTheStoreDoesNotOverwriteWhatWasTyped() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenTheChatOfOne();
        const QFuture<rpc::Result> patch = Api_->Store().Patch(
            "chat",
            QJsonObject{
                {"drafts",
                 QJsonObject{
                     {DraftKey(ONE), QJsonObject{{"text", "stored"}}},
                     {DraftKey(TWO), QJsonObject{{"text", "stored two"}}}}}});
        QTRY_VERIFY_WITH_TIMEOUT(patch.isFinished(), TIMEOUT_MS);
        QVERIFY(patch.result().has_value());
        QCOMPARE(StoredText(ONE), QString("stored"));
        QQmlExpression read(qmlContext(Chat()), Chat(), "ChatDrafts.read()");
        read.evaluate();
        QVERIFY2(!read.hasError(), qPrintable(read.error().toString()));
        Enter(Chat(), "typed");
        QQmlExpression other(qmlContext(Chat()), Chat(),
                             "ChatDrafts.text(\"fixchat\\nfc-2\")");
        QTRY_COMPARE_WITH_TIMEOUT(other.evaluate().toString(),
                                  QString("stored two"), TIMEOUT_MS);
        QCOMPARE(TextOf(Chat()), QString("typed"));
        QTRY_COMPARE_WITH_TIMEOUT(StoredText(ONE), QString("typed"),
                                  TIMEOUT_MS);
    }

    // The panel is gone when the send is answered: the sent draft goes, from
    // the field and from the document.
    void ASendAnsweredAfterThePanelIsGoneClearsTheDraft() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenTheChatOfOne();
        Enter(Chat(), "to send");
        QTRY_COMPARE_WITH_TIMEOUT(StoredText(ONE), QString("to send"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Chat()->property("canSend").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(Chat(), "send"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send"), 1, TIMEOUT_MS);
        QPointer<QQuickItem> before = Chat();
        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(before.isNull(), TIMEOUT_MS);
        QFile release(Dir_->filePath("release-send"));
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_VERIFY_WITH_TIMEOUT(!StoredDrafts().contains(DraftKey(ONE)),
                                 TIMEOUT_MS);
        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QCOMPARE(TextOf(Chat()), QString());
    }

    // A listing may miss a session once: its row goes and comes back, and the
    // draft is still there.
    void TheDraftOutlivesARowThatGoesAndComesBack() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenTheChatOfOne();
        Enter(Chat(), "of a missed session");
        QTRY_COMPARE_WITH_TIMEOUT(StoredText(ONE),
                                  QString("of a missed session"), TIMEOUT_MS);
        Api_->Bus().Publish("session.removed",
                            QJsonObject{{"agent", "fixchat"}, {"id", ONE}});
        QTRY_VERIFY_WITH_TIMEOUT(RowOfId("list", ONE) < 0, TIMEOUT_MS);
        Api_->Bus().Publish("session.stateChanged",
                            QJsonObject{{"agent", "fixchat"},
                                        {"id", ONE},
                                        {"state", "idle"},
                                        {"title", "Chat " + ONE},
                                        {"cwd", "/"}});
        Select("fixchat", TWO);
        OpenTheChatOfOne();
        QTRY_COMPARE_WITH_TIMEOUT(TextOf(Chat()),
                                  QString("of a missed session"), TIMEOUT_MS);
        QCOMPARE(StoredText(ONE), QString("of a missed session"));
    }

    // The session is left and shown again before the send is answered: the
    // message is not sent twice.
    void ASendThatIsNotAnsweredIsNotSentAgain() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenTheChatOfOne();
        Enter(Chat(), "once");
        QTRY_VERIFY_WITH_TIMEOUT(Chat()->property("canSend").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(Chat(), "send"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send"), 1, TIMEOUT_MS);
        QPointer<QQuickItem> before = Chat();
        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(before.isNull(), TIMEOUT_MS);
        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf(Chat()), QString("once"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Chat()->property("sending").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(!Chat()->property("canSend").toBool());
        QFile release(Dir_->filePath("release-send"));
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_COMPARE_WITH_TIMEOUT(TextOf(Chat()), QString(), TIMEOUT_MS);
        QVERIFY(!Chat()->property("sending").toBool());
        QCOMPARE(Calls("send"), 1);
    }

    // A text over 32 Ki characters stays in the window only: every draft of
    // the document must fit in one frame.
    void ALongTextIsNotStored() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenTheChatOfOne();
        const QString longest(32 * 1024, 'x');
        Enter(Chat(), longest);
        QTRY_COMPARE_WITH_TIMEOUT(StoredText(ONE).size(), longest.size(),
                                  TIMEOUT_MS);
        Enter(Chat(), "y");
        QTRY_VERIFY_WITH_TIMEOUT(!StoredDrafts().contains(DraftKey(ONE)),
                                 TIMEOUT_MS);
        QCOMPARE(TextOf(Chat()).size(), longest.size() + 1);
    }

    // The limit of drafts holds on a write: the oldest leaves the document.
    void AWriteKeepsTheNewestDraftsOnly() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QJsonObject seeded;
        for (int i = 1; i <= 50; ++i) {
            seeded.insert(DraftKey(QString("old-%1").arg(i)),
                          QJsonObject{{"text", "old"}, {"at", i}});
        }
        const QFuture<rpc::Result> patch =
            Api_->Store().Patch("chat", QJsonObject{{"drafts", seeded}});
        QTRY_VERIFY_WITH_TIMEOUT(patch.isFinished(), TIMEOUT_MS);
        QVERIFY(patch.result().has_value());
        OpenTheChatOfOne();
        Enter(Chat(), "new");
        QTRY_COMPARE_WITH_TIMEOUT(StoredText(ONE), QString("new"), TIMEOUT_MS);
        const QJsonObject kept = StoredDrafts();
        QCOMPARE(kept.size(), 50);
        QVERIFY(!kept.contains(DraftKey("old-1")));
        QVERIFY(kept.contains(DraftKey("old-2")));
    }

    // A write before the store has answered leaves what is not known yet: the
    // text of a draft whose card was answered, the card of one that was typed
    // into.
    void AWriteBeforeTheStoreAnswersKeepsWhatIsStored() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenTheChatOfOne();
        const QJsonObject draft{{"text", "saved"}, {"card", "{}"}};
        const QFuture<rpc::Result> patch = Api_->Store().Patch(
            "chat",
            QJsonObject{{"drafts", QJsonObject{{DraftKey("a"), draft},
                                               {DraftKey("b"), draft}}}});
        QTRY_VERIFY_WITH_TIMEOUT(patch.isFinished(), TIMEOUT_MS);
        QVERIFY(patch.result().has_value());
        QQmlExpression write(
            qmlContext(Chat()), Chat(),
            "ChatDrafts.read(); ChatDrafts.setCard(\"fixchat\\na\", null); "
            "ChatDrafts.setText(\"fixchat\\nb\", \"typed\", null); "
            "ChatDrafts.flush()");
        write.evaluate();
        QVERIFY2(!write.hasError(), qPrintable(write.error().toString()));
        QTRY_COMPARE_WITH_TIMEOUT(StoredText("b"), QString("typed"),
                                  TIMEOUT_MS);
        const QJsonObject kept = StoredDrafts();
        QCOMPARE(kept.value(DraftKey("a")).toObject().value("text").toString(),
                 QString("saved"));
        QCOMPARE(kept.value(DraftKey("b")).toObject().value("card").toString(),
                 QString("{}"));
    }

    // Two panels of one session show one draft: an edit in one is not undone
    // by the other.
    void TwoPanelsOfASessionShareTheDraft() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        FocusSlot("list");
        QCOMPARE(RunError("chat.open"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(BothShow("chat.view-2", ONE), TIMEOUT_MS);
        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QQuickItem* side = PanelByInstance("chat.view-2");
        Enter(Chat(), "slot");
        QTRY_COMPARE_WITH_TIMEOUT(TextOf(side), QString("slot"), TIMEOUT_MS);
        Enter(side, "side ");
        QTRY_COMPARE_WITH_TIMEOUT(TextOf(Chat()), QString("side slot"),
                                  TIMEOUT_MS);
    }

    // The window reads its own config and socket from the environment: the
    // case's directory, never the user's.
    void init() {
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }
    void cleanup() {
        Teardown();
        Theme_.reset();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
    }

    void WithTheSettingOffASessionOpensInTheTerminal() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        // No chat panel is made, and the chat of the session is never opened.
        QVERIFY(Chat() == nullptr);
        WAIT_FOR_EFFECTS();
        QCOMPARE(Calls("open"), 0);
        QVERIFY(testing::SaveSnapshot(Window(), "off"));
    }

    void WithTheSettingOnASessionOfAChatAgentOpensInTheChat() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("open"), 1, TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "chat"));
        // The window counts the session as seen: no desktop notification.
        QTRY_COMPARE_WITH_TIMEOUT(
            ShownSessions(),
            (QJsonArray{QJsonObject{{"agent", "fixchat"}, {"id", ONE}}}),
            TIMEOUT_MS);
    }

    void AnAgentWithoutAChatOpensInTheTerminalWhateverTheSetting() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        Select("claude", ALPHA);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ALPHA), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(PanelByInstance(SLOT)
                                      ->findChild<TerminalItem*>("terminal")
                                      ->status(),
                                  QString("open"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            ShownSessions(),
            (QJsonArray{QJsonObject{{"agent", "claude"}, {"id", ALPHA}}}),
            TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "terminal"));
        // And back and forth between the two kinds of agent.
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        Select("claude", ALPHA);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ALPHA), TIMEOUT_MS);
    }

    void TheSettingChangesTheViewOfTheOpenSessionAtOnce() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);

        SetOpenInChat(true);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);

        // Off: the chat goes, and its session is closed at the backend.
        SetOpenInChat(false);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Chat() == nullptr, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("close"), 1, TIMEOUT_MS);

        // On again: a new chat panel opens the session anew.
        SetOpenInChat(true);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("open"), 2, TIMEOUT_MS);
    }

    void AWindowThatIsOpenedAgainKeepsTheView() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        CloseWindow();
        OpenWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        // The setting is read from the document, not carried by the window.
        WaitForTheChatSlot();
        Select("fixchat", TWO);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(TWO), TIMEOUT_MS);
    }

    void AnswerInTheTerminalShowsTheTerminalUntilAnotherSessionIsChosen() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QQuickItem* answer = Chat()->findChild<QQuickItem*>("chatStateAnswer");
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(answer), TIMEOUT_MS);
        // The keyboard is in the slot, as it is when the person works in it.
        TheSlot()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(TheSlot()->hasActiveFocus(), TIMEOUT_MS);
        const QPointF center = answer->mapToScene(
            QPointF(answer->width() / 2, answer->height() / 2));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          center.toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        // The keyboard is in the terminal, and the chat of the session is
        // closed.
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(SLOT)->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("close"), 1, TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "answer"));

        // Another session of the chat agent is the chat again; and the first
        // one, chosen later, is not the one that was asked for.
        Select("fixchat", TWO);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(TWO), TIMEOUT_MS);
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
    }

    void AKeyOfTheTerminalDoesNotRunInTheChat() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        QSignalSpy started(&Api_->Commands(), &api::CommandService::Started);
        const auto press = [this] {
            QTest::keyClick(Window(), Qt::Key_Y, CONTROL_KEY | Qt::AltModifier);
        };

        // In the terminal of an agent without a chat the key runs.
        Select("claude", ALPHA);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ALPHA), TIMEOUT_MS);
        TheSlot()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(SLOT)->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            !KeyIsUnbound(Qt::Key_Y, CONTROL_KEY | Qt::AltModifier),
            TIMEOUT_MS);
        press();
        QTRY_COMPARE_WITH_TIMEOUT(started.count(), 1, TIMEOUT_MS);

        // In the chat it does not: the slot is of another type then.
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        TheSlot()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(Chat()->hasActiveFocus(), TIMEOUT_MS);
        press();
        WAIT_FOR_EFFECTS();
        QCOMPARE(started.count(), 1);
    }

    // The error of a command, empty when it ran.
    QString RunError(const QString& command) {
        const QFuture<rpc::Result> run = Api_->Commands().Run(command, {});
        if (!QTest::qWaitFor([&] { return run.isFinished(); }, TIMEOUT_MS)) {
            return "timeout";
        }
        return run.result() ? QString() : run.result().error().Message;
    }

private:
    // The command chat.toggleView acts on the slot with the keyboard.
    void Toggle() {
        TheSlot()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(TheSlot()->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(RunError("chat.toggleView"), QString());
    }

private slots:
    // A layout that is published again makes new slots; the terminal that was
    // asked for stays.
    // The header of the layout follows the panel that the slot shows: its
    // title and the controls of that panel (`panelControls`); the controls of
    // the panel that is not shown are not in the header.
    void TheHeaderFollowsTheShownPanelWhenTheChatAndTheTerminalSwap() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QQuickItem* const header =
            TheSlot()->findChild<QQuickItem*>("panelHeader");
        QQuickItem* const title =
            TheSlot()->findChild<QQuickItem*>("panelHeaderTitle");
        QVERIFY(header != nullptr && title != nullptr);
        const auto controlsOf = [](QQuickItem* panel) {
            return panel->property("panelControls").value<QQuickItem*>();
        };
        QQuickItem* const chatControls = controlsOf(Chat());
        QQuickItem* const terminalControls = controlsOf(PanelByInstance(SLOT));
        QVERIFY(chatControls != nullptr && terminalControls != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(header->isAncestorOf(chatControls) &&
                                     !header->isAncestorOf(terminalControls),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(title->property("text").toString(),
                                  Chat()->property("panelTitle").toString(),
                                  TIMEOUT_MS);
        QVERIFY(!title->property("text").toString().isEmpty());

        QQuickItem* answer = Chat()->findChild<QQuickItem*>("chatStateAnswer");
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(answer), TIMEOUT_MS);
        const QPointF center = answer->mapToScene(
            QPointF(answer->width() / 2, answer->height() / 2));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          center.toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(header->isAncestorOf(terminalControls) &&
                                     !header->isAncestorOf(chatControls),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            title->property("text").toString(),
            PanelByInstance(SLOT)->property("panelTitle").toString(),
            TIMEOUT_MS);
    }

    void AnswerInTheTerminalSurvivesANewLayout() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QQuickItem* answer = Chat()->findChild<QQuickItem*>("chatStateAnswer");
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(answer), TIMEOUT_MS);
        QMetaObject::invokeMethod(Chat(), "answerInTerminal");
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        QPointer<QQuickItem> before = TheSlot();
        QCOMPARE(RunError("layout.toggleLists"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(before.isNull(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
    }

    void TheToggleOpensTheChatWithTheSettingOffAndGivesItBack() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        QVERIFY(Chat() == nullptr);

        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("open"), 1, TIMEOUT_MS);
        // The keyboard stays in the slot, in the chat now.
        QTRY_VERIFY_WITH_TIMEOUT(Chat()->hasActiveFocus(), TIMEOUT_MS);

        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Chat() == nullptr, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("close"), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(SLOT)->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    void TheToggleShowsTheTerminalWithTheSettingOnAndComesBack() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);

        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        // The setting is still on: the chat panel stays, hidden.
        QVERIFY(Chat() != nullptr);

        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
    }

    // The choice is of the panel and the session: it survives a new layout,
    // and another session goes back to the setting.
    void TheToggleSurvivesANewLayoutAndAnotherSessionGoesBackToTheSetting() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        Toggle();
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);

        TerminalWatch watch(PanelByInstance(SLOT));
        QPointer<QQuickItem> before = TheSlot();
        QCOMPARE(RunError("layout.toggleLists"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(before.isNull(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotHolding(Chat()) == TheSlot(), TIMEOUT_MS);
        // The new layout neither gave the hidden terminal the session nor made
        // the chat again.
        QCOMPARE(watch.Sessions, QStringList());
        QCOMPARE(watch.Statuses, QStringList());
        QTRY_COMPARE_WITH_TIMEOUT(Calls("open"), 1, TIMEOUT_MS);

        // The setting is off: the other session is in the terminal, the chat
        // panel goes, and the first one, chosen again, is not the chosen one.
        // The chat never gets the other session: one open, one close.
        Select("fixchat", TWO);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(TWO), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Chat() == nullptr, TIMEOUT_MS);
        // The barrier: roostd answers in order, so with the answer of the next
        // command on this connection every close sent before it is counted.
        const QFuture<rpc::Result> sentinel =
            Api_->Commands().Run("fixture.echo", "sentinel");
        QTRY_VERIFY_WITH_TIMEOUT(sentinel.isFinished(), TIMEOUT_MS);
        QVERIFY(sentinel.result().has_value());
        QCOMPARE(Calls("close"), 1);
        QCOMPARE(Calls("open"), 1);
        QCOMPARE(watch.Sessions, QStringList{TWO});
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
    }

    void TheToggleDoesNothingForAnAgentWithoutAChat() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("claude", ALPHA);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ALPHA), TIMEOUT_MS);
        TheSlot()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(TheSlot()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(RunError("chat.toggleView").contains("no chat"));
        WAIT_FOR_EFFECTS();
        QVERIFY(TerminalShows(ALPHA));
        QVERIFY(Chat() == nullptr);
    }

    void TheToggleIsInThePalette() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        TheSlot()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(TheSlot()->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_P,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QObject* palette = Root()->findChild<QObject*>("commandPalette");
        QVERIFY(palette != nullptr);
        QQuickItem* field = palette->findChild<QQuickItem*>("paletteField");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            palette->property("visible").toBool() && field->hasActiveFocus(),
            TIMEOUT_MS);
        for (const char* letter = "Switch Between Chat"; *letter != '\0';
             ++letter) {
            QTest::keyClick(Window(), *letter);
        }
        QTRY_VERIFY_WITH_TIMEOUT(
            field->property("text").toString().contains("Switch Between Chat"),
            TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
    }

    // The layout is published again with the chat shown: the terminal that is
    // hidden gets no session of the chat, not even for a moment (its terminal
    // would open the TUI and warm a channel), and the chat is not closed and
    // opened again for each new slot.
    void ANewLayoutWithTheChatShownLeavesTheTerminalAndTheChatAlone() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        TerminalWatch watch(PanelByInstance(SLOT));
        for (int i = 0; i < 4; ++i) {
            QPointer<QQuickItem> before = TheSlot();
            QCOMPARE(RunError("layout.toggleLists"), QString());
            QTRY_VERIFY_WITH_TIMEOUT(before.isNull(), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(SlotHolding(Chat()) == TheSlot(),
                                     TIMEOUT_MS);
        }
        // The barrier: another session opens after everything above, in the
        // order of the backend's calls.
        Select("fixchat", TWO);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(TWO), TIMEOUT_MS);
        QCOMPARE(watch.Sessions, QStringList());
        QCOMPARE(watch.Statuses, QStringList());
        QTRY_COMPARE_WITH_TIMEOUT(Calls("open"), 2, TIMEOUT_MS);
        QCOMPARE(Calls("close"), 1);
    }

    // The agents that have a chat come from the manifests: the real one of
    // claude declares it.
    void ClaudeIsAChatAgentWithItsOwnManifest() {
        Boot(false);
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        QTRY_VERIFY_WITH_TIMEOUT(
            TheSlot()->property("chatAgents").toStringList().contains("claude"),
            TIMEOUT_MS);
    }

    // A command of the Session menu acts on the session of the panel that has
    // the keyboard, a chat too.
    void ASessionCommandRunsWithTheKeyboardInTheChat() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        TheSlot()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(Chat()->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(RunError("sessions.archive"), QString());
    }

    // The chat panels of the layout, by instance id.
    QStringList ChatLeaves() {
        QStringList chats;
        std::vector<const LayoutNode*> pending{&Shell_->CurrentLayout().Root};
        while (!pending.empty()) {
            const LayoutNode* node = pending.back();
            pending.pop_back();
            if (node->Kind == ELayoutNodeKind::Leaf) {
                if (node->Panel == CHAT_VIEW) {
                    chats << node->Instance;
                }
            }
            for (const LayoutNode& child : node->Children) {
                pending.push_back(&child);
            }
        }
        chats.sort();
        return chats;
    }

    void FocusSlot(const QString& instance) {
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(instance) != nullptr,
                                 TIMEOUT_MS);
        SlotByInstance(instance)->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(instance)->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    // The terminal and the chat at `chat` show the session.
    bool BothShow(const QString& chat, const QString& id) {
        QQuickItem* panel = PanelByInstance(chat);
        return panel != nullptr && SessionOf(panel) == id &&
               SessionOf(PanelByInstance(SLOT)) == id && IsShown(panel);
    }

private:
    // The slot `instance` shows its terminal with the session; its chat, if
    // there is one, holds none.
    bool TerminalIn(const QString& instance, const QString& id) {
        QQuickItem* slot = SlotByInstance(instance);
        if (slot == nullptr ||
            slot->property("shownType").toString() != TERMINAL_VIEW) {
            return false;
        }
        const bool chatLeaf =
            slot->property("panelType").toString() == CHAT_VIEW;
        auto* own = PanelByInstance(instance);
        auto* other = slot->property("otherPanel").value<QQuickItem*>();
        auto* terminal = chatLeaf ? other : own;
        auto* chat = chatLeaf ? own : other;
        return IsShown(terminal) && SessionOf(terminal) == id &&
               (chat == nullptr ||
                (!IsShown(chat) && SessionOf(chat).isEmpty()));
    }

    // The same for the chat.
    bool ChatIn(const QString& instance, const QString& id) {
        QQuickItem* slot = SlotByInstance(instance);
        if (slot == nullptr ||
            slot->property("shownType").toString() != CHAT_VIEW) {
            return false;
        }
        const bool chatLeaf =
            slot->property("panelType").toString() == CHAT_VIEW;
        auto* own = PanelByInstance(instance);
        auto* other = slot->property("otherPanel").value<QQuickItem*>();
        auto* chat = chatLeaf ? own : other;
        auto* terminal = chatLeaf ? other : own;
        return IsShown(chat) && SessionOf(chat) == id &&
               (terminal == nullptr ||
                (!IsShown(terminal) && SessionOf(terminal).isEmpty()));
    }

    // The default layout with the terminal closed and "Split with… Chat" of
    // the list: a chat with no terminal panel in the window.
    void ChatAlone() {
        FocusSlot(SLOT);
        QCOMPARE(RunError("layout.close"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(SLOT) == nullptr, TIMEOUT_MS);
        KeyboardSettled();
        FocusSlot("list");
        SplitFocused(true, CHAT_VIEW);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("chat.view-2") != nullptr,
                                 TIMEOUT_MS);
        KeyboardSettled();
    }

    // An edit of the layout gives the keyboard to a panel a turn of the loop
    // later: waited for, or it takes the keyboard from a later step.
    void KeyboardSettled() {
        auto* view = Root()->findChild<QQuickItem*>("layoutView");
        QVERIFY(view != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(view->property("pendingFocus").toString(),
                                  QString(), TIMEOUT_MS);
    }

    // ChatAlone with the session ONE, switched to the terminal.
    void ChatAloneInTerminal() {
        ChatAlone();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatIn("chat.view-2", ONE), TIMEOUT_MS);
        FocusSlot("chat.view-2");
        QCOMPARE(RunError("chat.toggleView"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(TerminalIn("chat.view-2", ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chat.view-2"), TIMEOUT_MS);
    }

    // The button of the header of the slot that switches the view; null if the
    // slot is not there.
    QQuickItem* SwitchButton(const QString& instance) {
        QQuickItem* const slot = SlotByInstance(instance);
        return slot == nullptr
                   ? nullptr
                   : slot->findChild<QQuickItem*>("panelSwitchView");
    }
    static QString Attached(QQuickItem* item, const QString& expression) {
        return item == nullptr
                   ? QString()
                   : QQmlExpression(qmlContext(item), item, expression)
                         .evaluate()
                         .toString();
    }
    // The button is on screen, on or off as `enabled`, and says `tip`.
    bool SwitchSays(const QString& instance, bool enabled, const QString& tip,
                    const QString& why = {}) {
        QQuickItem* const button = SwitchButton(instance);
        return IsShown(button) && button->isEnabled() == enabled &&
               Attached(button, "Accessible.name") == tip &&
               button->property("tip").toString() == tip &&
               Attached(button, "Accessible.description") == why;
    }
    void ClickSwitch(const QString& instance) {
        QQuickItem* const button = SwitchButton(instance);
        QVERIFY(button != nullptr);
        const QPoint center =
            button
                ->mapToScene(QPointF(button->width() / 2, button->height() / 2))
                .toPoint();
        QTest::mouseMove(Window(), center);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier, center);
    }
    static QRectF SceneRect(QQuickItem* item) {
        return item->mapRectToScene(
            QRectF(0, 0, item->width(), item->height()));
    }
    void UseDarkTheme() {
        QFile theme(Dir_->filePath("dark-theme.json"));
        QVERIFY(theme.open(QIODevice::WriteOnly));
        theme.write(DARK_THEME);
        theme.close();
        Theme_.emplace("ROOST_TEST_THEME_FILE",
                       Dir_->filePath("dark-theme.json").toUtf8());
    }

private slots:
    void TheHeaderButtonSwitchesTheViewBothWays_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void TheHeaderButtonSwitchesTheViewBothWays() {
        QFETCH(bool, dark);
        const QString look = dark ? "dark" : "light";
        if (dark) {
            UseDarkTheme();
        }
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        if (dark) {
            const QFuture<rpc::Result> set = Api_->Store().Set(
                QStringLiteral("settings"), QJsonObject{{"theme", "test"}});
            QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SwitchSays(SLOT, true, "Switch to Chat"),
                                 TIMEOUT_MS);
        FocusSlot(SLOT);
        QVERIFY(testing::SaveSnapshot(Window(), look + "-terminal"));

        ClickSwitch(SLOT);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Chat()->hasActiveFocus(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SwitchSays(SLOT, true, "Switch to Terminal"),
                                 TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), look + "-chat"));

        ClickSwitch(SLOT);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(SLOT)->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SwitchSays(SLOT, true, "Switch to Chat"),
                                 TIMEOUT_MS);
    }

    void TheHeaderButtonLeavesTheKeyboardInTheOtherPanel() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SwitchSays(SLOT, true, "Switch to Chat"),
                                 TIMEOUT_MS);
        // The list has no second view: no button in its header.
        QVERIFY(SwitchButton("list") != nullptr);
        QVERIFY(!SwitchButton("list")->isVisible());
        FocusSlot("list");

        ClickSwitch(SLOT);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("open"), 1, TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QVERIFY(HasKeyboard("list"));

        ClickSwitch(SLOT);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QVERIFY(HasKeyboard("list"));
    }

    // Off, the button says why, and turns on when the reason is gone. The
    // narrow header keeps it.
    void TheHeaderButtonIsOffWithTheReason() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(SwitchSays(SLOT, false, "Switch to Chat",
                                            "this panel shows no session"),
                                 TIMEOUT_MS);
        Select("claude", ALPHA);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ALPHA), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            SwitchSays(SLOT, false, "Switch to Chat",
                       "the agent of this session has no chat"),
            TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "off"));
        ClickSwitch(SLOT);
        WAIT_FOR_EFFECTS();
        QVERIFY(TerminalShows(ALPHA));
        QVERIFY(Chat() == nullptr);
        // The pointer on the button: the tip says why. Away and back, as the
        // case before may have left it there and Qt sends no move in place.
        const QPoint onSwitch =
            SceneRect(SwitchButton(SLOT)).center().toPoint();
        QTest::mouseMove(Window(), onSwitch + QPoint(0, 200));
        QTest::mouseMove(Window(), onSwitch);
        QQuickItem* const off =
            SlotByInstance(SLOT)->findChild<QQuickItem*>("panelSwitchViewOff");
        QTRY_COMPARE_WITH_TIMEOUT(Attached(off, "ToolTip.visible"),
                                  QString("true"), TIMEOUT_MS);
        QCOMPARE(Attached(off, "ToolTip.text"),
                 QString("Switch to Chat\nNot now: the agent of this session "
                         "has no chat"));
        QVERIFY(testing::SaveSnapshot(Window(), "off-tip"));

        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SwitchSays(SLOT, true, "Switch to Chat"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!off->isVisible(), TIMEOUT_MS);

        // A chat beside the terminal of its session, until the terminal goes.
        const QString side = "chat.view-2";
        FocusSlot("list");
        QCOMPARE(RunError("chat.open"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(BothShow(side, ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            SwitchSays(side, false, "Switch to Terminal",
                       "the chat beside the terminal has no other view (use "
                       "Switch Between Chat and Terminal in the terminal "
                       "panel)"),
            TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "side-chat"));
        FocusSlot(SLOT);
        QCOMPARE(RunError("layout.close"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(SLOT) == nullptr, TIMEOUT_MS);
        KeyboardSettled();
        QTRY_VERIFY_WITH_TIMEOUT(SwitchSays(side, true, "Switch to Terminal"),
                                 TIMEOUT_MS);

        QQuickItem* const header =
            SlotByInstance(side)->findChild<QQuickItem*>("panelHeader");
        QVERIFY(header != nullptr);
        QObject* const anchors = header->property("anchors").value<QObject*>();
        const QMetaObject* const meta = anchors->metaObject();
        QVERIFY(meta->property(meta->indexOfProperty("right")).reset(anchors));
        const qreal least = header->property("minimumWidth").toReal();
        header->setWidth(least);
        QTRY_VERIFY_WITH_TIMEOUT(header->property("narrow").toBool(),
                                 TIMEOUT_MS);
        const auto in = [&](const char* name) {
            return header->findChild<QQuickItem*>(name);
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            !in("panelSplit")->isVisible() && !in("panelLinks")->isVisible(),
            TIMEOUT_MS);
        QVERIFY(IsShown(SwitchButton(side)));
        QTRY_VERIFY_WITH_TIMEOUT(
            SceneRect(in("panelClose")).right() <= SceneRect(header).right(),
            TIMEOUT_MS);
        QVERIFY(SceneRect(in("panelHeaderTitle")).right() <=
                SceneRect(SwitchButton(side)).left());
        QVERIFY(SceneRect(SwitchButton(side)).right() <=
                SceneRect(in("panelMenuButton")).left());
        QVERIFY(SceneRect(in("panelMenuButton")).right() <=
                SceneRect(in("panelClose")).left());
        // The controls of the chat stand before the buttons.
        QQuickItem* const controls = PanelByInstance(side)
                                         ->property("panelControls")
                                         .value<QQuickItem*>();
        if (controls != nullptr && controls->width() > 0 &&
            controls->isVisible()) {
            QVERIFY(SceneRect(controls).right() <=
                    SceneRect(SwitchButton(side)).left());
        }
        QVERIFY(testing::SaveSnapshot(Window(), "narrow"));
    }

    void AChatAloneSwitchesToTheTerminalAndBack() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        ChatAlone();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString chat = "chat.view-2";
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatIn(chat, ONE), TIMEOUT_MS);
        FocusSlot(chat);
        QCOMPARE(RunError("chat.toggleView"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(TerminalIn(chat, ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard(chat), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            ShownSessions(),
            (QJsonArray{QJsonObject{{"agent", "fixchat"}, {"id", ONE}}}),
            TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "chat-leaf-terminal"));
        QPointer<QQuickItem> terminal =
            SlotByInstance(chat)->property("otherPanel").value<QQuickItem*>();
        QCOMPARE(RunError("chat.toggleView"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(ChatIn(chat, ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(terminal.isNull(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard(chat), TIMEOUT_MS);
        // The choice goes with another session: it opens in the chat.
        QCOMPARE(RunError("chat.toggleView"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(TerminalIn(chat, ONE), TIMEOUT_MS);
        // And it survives a layout that is published again.
        QCOMPARE(RunError("layout.toggleLists"), QString());
        QCOMPARE(RunError("layout.toggleLists"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(TerminalIn(chat, ONE), TIMEOUT_MS);
        Select("fixchat", TWO);
        QTRY_VERIFY_WITH_TIMEOUT(ChatIn(chat, TWO), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            SlotByInstance(chat)->property("otherPanel").value<QQuickItem*>() ==
                nullptr,
            TIMEOUT_MS);
    }

    void ASplitOffTerminalSwitchesToTheChat() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        // Of the list: a terminal split off a terminal is fed by nothing.
        FocusSlot("list");
        SplitFocused(true, TERMINAL_VIEW);
        const QString split = "terminal.view-2";
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(split) != nullptr, TIMEOUT_MS);
        KeyboardSettled();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        // The setting decides for the terminal of the default layout only.
        QTRY_VERIFY_WITH_TIMEOUT(ChatIn(SLOT, ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalIn(split, ONE), TIMEOUT_MS);
        FocusSlot(split);
        QCOMPARE(RunError("chat.toggleView"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(ChatIn(split, ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard(split), TIMEOUT_MS);
        QCOMPARE(RunError("chat.toggleView"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(TerminalIn(split, ONE), TIMEOUT_MS);
    }

    void AnswerInTerminalOfAChatAloneShowsTheTerminalInPlace() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        ChatAlone();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString chat = "chat.view-2";
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatIn(chat, ONE), TIMEOUT_MS);
        // The keyboard is elsewhere, as after a click of the button.
        FocusSlot("list");
        QMetaObject::invokeMethod(PanelByInstance(chat), "answerInTerminal");
        QTRY_VERIFY_WITH_TIMEOUT(TerminalIn(chat, ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard(chat), TIMEOUT_MS);
    }

    // A new leaf takes the instance id of the closed one, not its choice.
    void AClosedChatLeafForgetsTheTerminal() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        ChatAloneInTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString chat = "chat.view-2";
        QCOMPARE(RunError("layout.close"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(chat) == nullptr, TIMEOUT_MS);
        KeyboardSettled();
        FocusSlot("list");
        SplitFocused(true, CHAT_VIEW);
        QTRY_VERIFY_WITH_TIMEOUT(ChatIn(chat, ONE), TIMEOUT_MS);
    }

    void OpenChatAfterUndoOfTheChatLeafIsAChat() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        ChatAloneInTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString chat = "chat.view-2";
        // The split of the chat, then the close of the terminal.
        QCOMPARE(RunError("layout.undo"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(chat) == nullptr, TIMEOUT_MS);
        QCOMPARE(RunError("layout.undo"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        KeyboardSettled();
        FocusSlot(SLOT);
        QCOMPARE(RunError("chat.open"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(ChatIn(chat, ONE) && TerminalShows(ONE),
                                 TIMEOUT_MS);
    }

    void AChatLeafYieldsTheSessionToATerminalLeaf() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        ChatAloneInTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString chat = "chat.view-2";
        const QString split = "terminal.view-2";
        FocusSlot("list");
        SplitFocused(true, TERMINAL_VIEW);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalIn(split, ONE) && ChatIn(chat, ONE),
                                 TIMEOUT_MS);
        KeyboardSettled();
        QVERIFY(!HasKeyboard(chat));
        // The choice is gone, not held back: the chat stays one.
        FocusSlot(split);
        QCOMPARE(RunError("layout.close"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(split) == nullptr, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ChatIn(chat, ONE), TIMEOUT_MS);
    }

    void AChatLeafOfAnAgentWithoutAChatSwitchesToTheTerminal() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        ChatAlone();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString chat = "chat.view-2";
        Select("claude", ALPHA);
        QTRY_VERIFY_WITH_TIMEOUT(ChatIn(chat, ALPHA), TIMEOUT_MS);
        FocusSlot(chat);
        QCOMPARE(RunError("chat.toggleView"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(TerminalIn(chat, ALPHA), TIMEOUT_MS);
        // There is no chat to go back to.
        const QString error = RunError("chat.toggleView");
        QVERIFY2(error.contains("no chat"), qPrintable(error));
        QVERIFY(TerminalIn(chat, ALPHA));
    }

    void TheSecondOfTwoChatsNamesTheOneThatShowsTheTerminal() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        ChatAlone();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString first = "chat.view-2";
        const QString second = "chat.view-3";
        FocusSlot("list");
        SplitFocused(true, CHAT_VIEW);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(second) != nullptr,
                                 TIMEOUT_MS);
        KeyboardSettled();
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatIn(first, ONE) && ChatIn(second, ONE),
                                 TIMEOUT_MS);
        FocusSlot(first);
        QCOMPARE(RunError("chat.toggleView"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(TerminalIn(first, ONE), TIMEOUT_MS);
        FocusSlot(second);
        const QString error = RunError("chat.toggleView");
        QVERIFY2(error.contains("another chat panel") &&
                     !error.contains("terminal panel"),
                 qPrintable(error));
        QVERIFY(ChatIn(second, ONE));
    }

    // "Split with… Chat" of the menu of the terminal (the command with the
    // panel type, as the menu runs it): the chat is fed by the list as the
    // terminal is.
    void SplitWithChatIsLinkedToTheSelectionOfTheList() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        FocusSlot(SLOT);
        SplitFocused(true, CHAT_VIEW);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("chat.view-2") != nullptr,
                                 TIMEOUT_MS);
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(BothShow("chat.view-2", ONE), TIMEOUT_MS);
        // The selection of the list moves both.
        Select("fixchat", TWO);
        QTRY_VERIFY_WITH_TIMEOUT(BothShow("chat.view-2", TWO), TIMEOUT_MS);
    }

    void TheCommandOpensTheChatBesideTheTerminal() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        // The keyboard is in the list, which shows no session itself: the
        // chat is opened beside the terminal all the same.
        FocusSlot("list");
        const Layout before = Shell_->CurrentLayout();
        QCOMPARE(RunError("chat.open"), QString());
        QTRY_COMPARE_WITH_TIMEOUT(ChatLeaves(), QStringList{"chat.view-2"},
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(BothShow("chat.view-2", ONE), TIMEOUT_MS);
        // The chat has the keyboard, the terminal keeps its session.
        QTRY_VERIFY_WITH_TIMEOUT(
            SlotByInstance("chat.view-2")->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(Shell_->CurrentLayout() != before);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredLayout(), LayoutToJson(Shell_->CurrentLayout()), TIMEOUT_MS);
        Select("fixchat", TWO);
        QTRY_VERIFY_WITH_TIMEOUT(BothShow("chat.view-2", TWO), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "open"));
    }

    void TheKeyOpensTheChatAndASecondPressDoesNotMakeAnother() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        FocusSlot(SLOT);
        // The key of the platform: Cmd+Shift+K on macOS, Ctrl+Shift+K.
        Press(Qt::Key_K, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(ChatLeaves(), QStringList{"chat.view-2"},
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(BothShow("chat.view-2", ONE), TIMEOUT_MS);

        // The keyboard goes back to the terminal; the key finds the chat that
        // is there and takes the keyboard to it, with no second panel.
        FocusSlot(SLOT);
        const Layout opened = Shell_->CurrentLayout();
        QCOMPARE(RunError("chat.open"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(
            SlotByInstance("chat.view-2")->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(Shell_->CurrentLayout(), opened);
        QCOMPARE(SlotCount(), 3);
    }

    void TheLayoutWithTheChatSurvivesARestartOfTheWindow() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(RunError("chat.open"), QString());
        QTRY_COMPARE_WITH_TIMEOUT(ChatLeaves(), QStringList{"chat.view-2"},
                                  TIMEOUT_MS);
        const Layout before = Shell_->CurrentLayout();
        QTRY_COMPARE_WITH_TIMEOUT(StoredLayout(), LayoutToJson(before),
                                  TIMEOUT_MS);
        CloseWindow();
        StopDaemon();
        QVERIFY(StartDaemon());
        OpenWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(Shell_->CurrentLayout(), before, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("chat.view-2") != nullptr,
                                 TIMEOUT_MS);
        Select("fixchat", TWO);
        QTRY_VERIFY_WITH_TIMEOUT(BothShow("chat.view-2", TWO), TIMEOUT_MS);
    }

    // The setting is off: "Answer in terminal" of the chat beside the terminal
    // hands the keyboard to the terminal of the session, not back to the chat.
    void AnswerInTerminalOfTheSideChatGivesTheKeyboardToTheTerminal() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        FocusSlot("list");
        QCOMPARE(RunError("chat.open"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(BothShow("chat.view-2", ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chat.view-2"), TIMEOUT_MS);
        QMetaObject::invokeMethod(PanelByInstance("chat.view-2"),
                                  "answerInTerminal");
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard(SLOT), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QVERIFY(HasKeyboard(SLOT));
        QVERIFY(!HasKeyboard("chat.view-2"));
    }

    // The command in the chat beside the terminal refuses and names the
    // command of the terminal panel.
    void TheToggleInTheSideChatRefusesAndNamesTheCommand() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        FocusSlot("list");
        QCOMPARE(RunError("chat.open"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(BothShow("chat.view-2", ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chat.view-2"), TIMEOUT_MS);
        const QString error = RunError("chat.toggleView");
        QVERIFY2(error.contains("no other view") &&
                     error.contains("Switch Between Chat and Terminal"),
                 qPrintable(error));
        QVERIFY(BothShow("chat.view-2", ONE));
    }

    // The chat between the list and the terminal (it is made by "Split with…
    // Chat" of the list), the window restarted: opening a session still gives
    // the keyboard to the terminal.
    void OpeningASessionGivesTheKeyboardToTheTerminalWithAChatBetween() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        FocusSlot("list");
        SplitFocused(true, CHAT_VIEW);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("chat.view-2") != nullptr,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredLayout(), LayoutToJson(Shell_->CurrentLayout()), TIMEOUT_MS);
        CloseWindow();
        StopDaemon();
        QVERIFY(StartDaemon());
        OpenWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("chat.view-2") != nullptr,
                                 TIMEOUT_MS);
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard(SLOT), TIMEOUT_MS);
        QVERIFY(!HasKeyboard("chat.view-2"));
    }

    // The setting is on, so the terminal slot shows the chat; the chat beside
    // it asks for the terminal: the slot shows it, and has the keyboard.
    void AnswerInTerminalOfTheSideChatShowsTheTerminalOfTheSlot() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        FocusSlot("list");
        SplitFocused(true, CHAT_VIEW);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("chat.view-2") != nullptr,
                                 TIMEOUT_MS);
        // The split hands the keyboard back to the list; it has landed before
        // the session is opened.
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("list"), TIMEOUT_MS);
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SessionOf(PanelByInstance("chat.view-2")),
                                  ONE, TIMEOUT_MS);
        // The keyboard is in the side chat, so the move to the slot is the
        // answer's own.
        FocusSlot("chat.view-2");
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chat.view-2"), TIMEOUT_MS);
        QMetaObject::invokeMethod(PanelByInstance("chat.view-2"),
                                  "answerInTerminal");
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard(SLOT), TIMEOUT_MS);
    }

    // The chat of the session lies on a tab that is not shown: the command
    // brings it up and the keyboard goes to it.
    void TheCommandShowsTheChatThatLiesOnAHiddenTab() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalShows(ONE), TIMEOUT_MS);
        FocusSlot(SLOT);
        QCOMPARE(RunError("chat.open"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(BothShow("chat.view-2", ONE), TIMEOUT_MS);
        // The terminal and the chat in a stack, the terminal shown.
        FocusSlot(SLOT);
        QCOMPARE(RunError("layout.intoTabs"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(!IsShown(PanelByInstance("chat.view-2")),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(PanelByInstance(SLOT)), TIMEOUT_MS);
        FocusSlot(SLOT);
        QCOMPARE(RunError("chat.open"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(PanelByInstance("chat.view-2")),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chat.view-2"), TIMEOUT_MS);
        QCOMPARE(ChatLeaves(), QStringList{"chat.view-2"});
    }

    // The setting is on: the terminal slot shows the chat of the session, and
    // the command gives the keyboard to it instead of opening a second one.
    void WithTheSettingOnTheCommandMakesNoSecondChat() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        for (const QString& from : {QString("list"), SLOT}) {
            FocusSlot(from);
            const Layout before = Shell_->CurrentLayout();
            QCOMPARE(RunError("chat.open"), QString());
            QTRY_VERIFY_WITH_TIMEOUT(Chat()->hasActiveFocus(), TIMEOUT_MS);
            // The barrier: the command has run, the keyboard moved.
            QCOMPARE(Shell_->CurrentLayout(), before);
            QCOMPARE(ChatLeaves(), QStringList());
            QCOMPARE(SlotCount(), 2);
        }
    }

    // The keyboard in a list that feeds nothing: the command takes the first
    // panel that shows a session, as OpenChat does, and with the setting on
    // that is the slot that shows the chat already.
    void WithTheSettingOnAListThatFeedsNothingMakesNoSecondChat() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        SetOpenInChat(true);
        WaitForTheChatSlot();
        Select("fixchat", ONE);
        QTRY_VERIFY_WITH_TIMEOUT(ChatShows(ONE), TIMEOUT_MS);
        FocusSlot(SLOT);
        SplitFocused(true, "sessions.list");
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("sessions.list-2") != nullptr,
                                 TIMEOUT_MS);
        FocusSlot("sessions.list-2");
        const Layout before = Shell_->CurrentLayout();
        QCOMPARE(RunError("chat.open"), QString());
        QTRY_VERIFY_WITH_TIMEOUT(Chat()->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(Shell_->CurrentLayout(), before);
        QCOMPARE(ChatLeaves(), QStringList());
    }

    // Two lists, each with the terminal it feeds: the keyboard in the second
    // list opens the chat beside the terminal of that list.
    void TheChatOfAListWithTheKeyboardIsBesideTheTerminalItFeeds() {
        Boot(true, true);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("terminal-2") != nullptr,
                                 TIMEOUT_MS);
        FocusSlot("list-2");
        QCOMPARE(RunError("chat.open"), QString());
        QTRY_COMPARE_WITH_TIMEOUT(ChatLeaves(), QStringList{"chat.view-2"},
                                  TIMEOUT_MS);
        const LayoutNode* chat = LeafOf("chat.view-2");
        QVERIFY(chat != nullptr);
        QCOMPARE(chat->Links.value("session").From, QString("list-2"));
        QStringList order;
        for (const LayoutNode& child : Shell_->CurrentLayout().Root.Children) {
            order << child.Instance;
        }
        QCOMPARE(order, (QStringList{"list", "terminal", "list-2", "terminal-2",
                                     "chat.view-2"}));
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chat.view-2"), TIMEOUT_MS);
    }
};

QTEST_MAIN(ChatViewSwitchTest)
#include "chat_view_switch_test.moc"
