// The panel chat.view of the plugin chat (plugins/chat/qml/ChatPanel.qml): the
// real built plugin and its module RoostChat, the real window with the sessions
// list beside the panel (the panel's `session` is linked to the list), the real
// roostd. The agent is `fixchat`, a plugin of the case whose backend is
// tests/helpers/fixture_backend: it answers fixchat.chat.* from chat.json and
// records every call in chat.calls; the events fixchat.chat.<session>.* and
// fixchat.chat.runtime are published through its command fixture.notify
// (bus.publish). `chat` is the id of the plugin of the panel, so the agent of
// the fixture cannot be called that (an agent id equals its plugin id).
// Every warning fails a case.

#include <QAccessible>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QMetaMethod>
#include <QMimeData>
#include <QPainter>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQmlExtensionPlugin>
#include <QQmlIncubator>
#include <QQmlProperty>
#include <QQuickTextDocument>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextList>
#include <cmath>

#include <algorithm>
#include <memory>
#include <optional>

#include "helpers/announcements.hpp"
#include "helpers/chat_fixture.hpp"
#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/theme.hpp"
#include "roost/palette_model.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

const QString CHAT = QStringLiteral("chat.view");
const QString ONE = QStringLiteral("fc-1");
const QString TWO = QStringLiteral("fc-2");
const QString FB = QStringLiteral("fb-1");
const QString FP = QStringLiteral("fp-1");
const QString PREFIX = QStringLiteral("fixchat.chat.");
// The time of the footer's work (Boot sets the clock), 2026-09-21: past, so
// a footer on the machine's clock would have dropped every finished entry.
constexpr qint64 NOW_MS = 1'790'000'000'000;
// The record time of the context categories of the tests, epoch seconds.
constexpr qint64 READ_AT = NOW_MS / 1000 - 60;

QJsonArray ItemsOf(const QString& file) {
    return QJsonDocument::fromJson(
               ReadFile(QStringLiteral(FIXTURES_DIR "/chat/") + file))
        .array();
}

// The items of a fixture file numbered from `first`.
QJsonArray FromSeq(QJsonArray items, int first) {
    for (int i = 0; i < items.size(); ++i) {
        QJsonObject item = items.at(i).toObject();
        item.insert("seq", first + i);
        item.insert(
            "id",
            QString("%1-%2").arg(item.value("id").toString()).arg(first + i));
        items[i] = item;
    }
    return items;
}

QJsonObject Message(int seq, const QString& kind, const QString& text) {
    return {{"id", QString("m%1").arg(seq)},
            {"seq", seq},
            {"kind", kind},
            {"text", text}};
}

// `count` messages numbered from `first`, in the order of their `seq`.
QJsonArray Messages(int first, int count) {
    QJsonArray items;
    for (int seq = first; seq < first + count; ++seq) {
        items.append(Message(seq, seq % 2 == 0 ? "user" : "assistant",
                             QString("Message number %1").arg(seq)));
    }
    return items;
}

QJsonObject Tool(int seq, const QString& status) {
    return {{"id", QString("t%1").arg(seq)},
            {"seq", seq},
            {"kind", "tool"},
            {"name", "Bash"},
            {"toolKind", "execute"},
            {"title", "make check"},
            {"input", QJsonObject{{"command", "make check"}}},
            {"status", status}};
}

// The Item of the delegate of a tool, from its pill.
QQuickItem* ToolRowOf(QQuickItem* pill) {
    return pill->parentItem()->parentItem();
}

// What the accessibility API says of an item.
QAccessibleInterface* AccessibleOf(QQuickItem* item) {
    return QAccessible::queryAccessibleInterface(item);
}

QJsonObject Snapshot(const QJsonArray& items, const QString& state = "idle",
                     const QString& runtime = "ready", bool more = false) {
    return {{"rev", 1},
            {"items", items},
            {"more", more},
            {"status", QJsonObject{{"state", state}}},
            {"runtime", QJsonObject{{"state", runtime}}}};
}

// The dialog of a `status` as the backend sends it (chat_dialogs.hpp).
QJsonObject DialogStatus(int rev, const QJsonObject& dialog) {
    return {{"rev", rev},
            {"state", "blocked"},
            {"detail", "permission prompt"},
            {"dialog", dialog}};
}

QJsonObject PermissionDialog(const QString& id = "1") {
    return {{"id", id},
            {"kind", "permission"},
            {"tool", "Bash"},
            {"summary", "npm test -- --watch=false"},
            {"description", "Run the unit tests"},
            {"suggestions", QJsonArray{"Bash(npm test:*)"}}};
}

QJsonObject QuestionDialog() {
    const auto option = [](const char* label, const char* description) {
        return QJsonObject{{"label", label}, {"description", description}};
    };
    return {{"id", "2"},
            {"kind", "question"},
            {"tool", "AskUserQuestion"},
            {"questions",
             QJsonArray{
                 QJsonObject{{"question", "Which color?"},
                             {"header", "Color"},
                             {"multiSelect", false},
                             {"options", QJsonArray{option("red", "Warm"),
                                                    option("blue", "Cold")}}},
                 QJsonObject{{"question", "Which sizes?"},
                             {"header", "Size"},
                             {"multiSelect", true},
                             {"options", QJsonArray{option("small", ""),
                                                    option("large", "")}}}}}};
}

// The command of the window that "Open Settings" runs, as Main.qml registers
// it: not a panel's, so it is the window's. It keeps the args of the last run.
const QByteArray WINDOW_SETTINGS = R"(
import QtQml
import Roost.Api
QtObject {
    property int runs: 0
    property string last: ""
    function add() {
        return Roost.commands.registerCommand("shell.settings", args => {
            last = JSON.stringify(args)
            ++runs
        })
    }
}
)";

QJsonObject Result(const QJsonValue& value) { return {{"result", value}}; }

// The dark theme for the pictures of the panel: the test theme of ResolveTheme
// lays these tokens over the default ones.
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
    "line": "#2b3540", "controlBorder": "#6b7a8a", "selectedBackground": "#1c2f4d",
    "focus": "#7fb0ff", "primary": "#3d78d8",
    "primaryHover": "#4a86e8", "hoverBackground": "#212a34",
    "pressedBackground": "#2a3542", "codeBackground": "#232d38", "promptBackground": "#1c2f4d",
    "stateWorking": "#6fcf8a",
    "primaryText": "#ffffff", "terminalBackground": "#11161c",
    "terminalForeground": "#d6dde4"
})";

QJsonObject Failure(const QString& message) {
    return {{"error", QJsonObject{{"code", -32603}, {"message", message}}}};
}

}  // namespace

// What the window would open in a browser: the handler of the schemes.
class UrlSink : public QObject {
    Q_OBJECT

public:
    QStringList Urls;

    UrlSink() {
        QDesktopServices::setUrlHandler("https", this, "Opened");
        QDesktopServices::setUrlHandler("ftp", this, "Opened");
    }
    ~UrlSink() override {
        QDesktopServices::unsetUrlHandler("https");
        QDesktopServices::unsetUrlHandler("ftp");
    }

public slots:
    void Opened(const QUrl& url) { Urls.append(url.toString()); }
};

class ChatPanelTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;
    // A picture of the chat panel in ROOST_TEST_SNAPSHOTS, for a person to
    // look at; without it nothing is saved.
    bool SaveCapture(const QString& step) {
        const QString directory = qEnvironmentVariable("ROOST_TEST_SNAPSHOTS");
        if (directory.isEmpty()) {
            return true;
        }
        if (!QDir().mkpath(directory)) {
            return false;
        }
        // The window, cropped to the panel: the panel has no fill of its own.
        const QImage image = Window()->grabWindow();
        const QRectF area = Panel()->mapRectToScene(
            QRectF(0, 0, Panel()->width(), Panel()->height()));
        return image.copy(area.toRect().intersected(image.rect()))
            .save(QDir(directory).filePath(
                QStringLiteral("%1-%2.png")
                    .arg(QTest::currentTestFunction(), step)));
    }

    QString PluginDir(const QString& agent = "fixchat") const {
        return Dir_->filePath("plugins/" + agent);
    }

    // The plugin of the agent fixchat: the fixture backend, the chat commands
    // (internal, as the real ones), the sessions it lists (helpers/
    // chat_fixture.hpp). Another agent has the chat commands of its own, or
    // none (`chat` false), and only the sessions; the commands fixture.* are
    // the first one's.
    bool WriteAgent(const QString& agent, const QStringList& ids,
                    bool chat = true) const {
        return WriteChatAgent(PluginDir(agent), agent, ids, chat);
    }

    // What the backend answers to the chat commands from now on.
    void Answers(const QJsonObject& answers, const QString& agent = "fixchat") {
        QVERIFY(WriteChatAnswers(PluginDir(agent), answers));
    }

    // The calls the backend has had, {verb, args}, oldest first, those of
    // `verb` when it is given.
    QList<QJsonObject> Calls(const QString& verb = {},
                             const QString& agent = "fixchat") const {
        return ChatCalls(PluginDir(agent), verb);
    }

    QStringList Verbs(const QString& agent = "fixchat") const {
        QStringList verbs;
        for (const QJsonObject& call : Calls({}, agent)) {
            verbs.append(call.value("verb").toString());
        }
        return verbs;
    }

    // The backend publishes `name` (a part after fixchat.chat.).
    void Publish(const QString& name, const QJsonObject& payload) {
        QVERIFY(PublishFromBackend(*Api_, PREFIX + name, payload));
    }

    // The barrier of a check that something did not happen: a command that
    // goes the way of the panel's, on the same connection and behind it.
    void Barrier() {
        const QFuture<rpc::Result> run =
            Api_->Commands().Run("fixture.echo", QJsonValue());
        QTRY_VERIFY_WITH_TIMEOUT(run.isFinished(), TIMEOUT_MS);
        QVERIFY(run.result().has_value());
    }

    QQuickItem* Panel() { return PanelByInstance("chat"); }
    QObject* Model() {
        return Panel() == nullptr ? nullptr
                                  : Panel()->property("chat").value<QObject*>();
    }
    // The first item of that name, also one that a Loader made (findChild
    // follows the QObject parents, which a Loader's item does not have).
    QQuickItem* Named(const QString& name) {
        const QList<QQuickItem*> items = ItemsNamed(name);
        return items.isEmpty() ? nullptr : items.first();
    }
    QQuickItem* In(const char* name) {
        return Panel() == nullptr ? nullptr
                                  : Panel()->findChild<QQuickItem*>(name);
    }
    QQuickItem* Feed() { return In("chatFeed"); }
    int Rows() {
        auto* model = qobject_cast<QAbstractListModel*>(Model());
        return model == nullptr ? -1 : model->rowCount();
    }

    // The rows of the model as "seq:kind", for the message of a failure.
    QString Described() {
        auto* model = qobject_cast<QAbstractListModel*>(Model());
        if (model == nullptr) {
            return QStringLiteral("no model");
        }
        QStringList rows;
        const QHash<int, QByteArray> roles = model->roleNames();
        for (int row = 0; row < model->rowCount(); ++row) {
            QStringList fields;
            for (const char* name : {"seq", "kind", "id"}) {
                fields.append(
                    model->data(model->index(row), roles.key(name)).toString());
            }
            rows.append(fields.join(':'));
        }
        return rows.join(' ');
    }

    // The delegate of the row, null when the list has not made it.
    QQuickItem* RowItem(int row) {
        QQuickItem* item = nullptr;
        QMetaObject::invokeMethod(Feed(), "itemAtIndex",
                                  Q_RETURN_ARG(QQuickItem*, item),
                                  Q_ARG(int, row));
        return item;
    }

    // The texts of the rows the feed has made.
    QStringList Texts() {
        QStringList texts;
        for (QQuickItem* item : ItemsNamed("chatRowText")) {
            texts.append(item->property("text").toString());
        }
        return texts;
    }

    // Whether the text of a row that the feed has made satisfies `test`.
    template <typename TTest>
    bool AnyText(TTest test) {
        const QStringList texts = Texts();
        return std::any_of(texts.begin(), texts.end(), test);
    }

    // Whether the item is on screen: visible, with a size, inside the panel.
    bool Shown(const QQuickItem* item) {
        if (item == nullptr || !item->isVisible() || item->width() <= 0 ||
            item->height() <= 0) {
            return false;
        }
        const QRectF rect = Panel()->mapRectFromItem(
            item, QRectF(0, 0, item->width(), item->height()));
        return QRectF(0, 0, Panel()->width(), Panel()->height())
            .contains(rect.center());
    }

    bool Enabled(const char* name) {
        QQuickItem* item = In(name);
        return item != nullptr && item->isEnabled();
    }

    void Click(QQuickItem* item) {
        QVERIFY(item != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(item), TIMEOUT_MS);
        const QPointF center =
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          center.toPoint());
    }

    // A click on an item of a card that is laid out again. Until the frame
    // after another question is shown or a field goes away, the items keep
    // the places of the old layout: the options of the new question lie over
    // the tabs and take a click aimed at a tab (#1000), and an item that moves
    // gets a click where it was. Waits for frames until the item has the same
    // place in two of them one after another.
    // The buttons of the bar under the input are such items too: they are
    // visible before the bar has its place, and move again when it finds how
    // much text fits.
    void ClickWhenStill(QQuickItem* item) {
        QVERIFY(item != nullptr);
        QPointF place(-1, -1);
        int rested = 0;
        while (rested < 2) {
            NextFrame();
            if (QTest::currentTestFailed()) {
                return;
            }
            const QPointF now = item->mapToScene(QPointF());
            rested = now == place ? rested + 1 : 0;
            place = now;
        }
        Click(item);
    }

    // The bar under the input stands still with the words that fit. It is shown
    // before it is laid out, and takes the words for its width after that.
    void WaitForBar() {
        const QQuickItem* bar = In("chatFooter");
        QVERIFY(bar != nullptr);
        const auto place = [&] {
            return bar->mapRectToScene(bar->boundingRect());
        };
        QElapsedTimer timer;
        timer.start();
        QRectF before;
        do {
            QVERIFY2(!timer.hasExpired(TIMEOUT_MS), "the bar does not settle");
            before = place();
            NextFrame();
            if (QTest::currentTestFailed()) {
                return;
            }
        } while (bar->width() <= 0 || place() != before ||
                 bar->property("level") != bar->property("fitting"));
        // The frame with the words of this step.
        NextFrame();
    }

    // Opens the context menu of the item: a right click at its centre.
    void RightClick(QQuickItem* item) {
        QVERIFY(item != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(item), TIMEOUT_MS);
        const QPointF center =
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
        QTest::mouseClick(Window(), Qt::RightButton, Qt::NoModifier,
                          center.toPoint());
    }

    // The TextEdit of the assistant message whose text holds `phrase`; null
    // when none of the rows the feed has made does.
    QQuickItem* AssistantText(const QString& phrase) {
        for (QQuickItem* item : ItemsNamed("chatRowText")) {
            if (item->property("text").toString().contains(phrase)) {
                return item;
            }
        }
        return nullptr;
    }

    // Clicks the centre of a popup's item: Shown() (Click()) measures against
    // Panel(), which a popup (the window's overlay, not the panel) is not
    // inside.
    void ClickInWindow(QQuickItem* item) {
        QVERIFY(item != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            item->isVisible() && item->width() > 0 && item->height() > 0,
            TIMEOUT_MS);
        const QPointF center =
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          center.toPoint());
    }

    // The key column of the menu bar for a command, as the palette has it.
    QString PaletteKeyOf(const QString& commandId) {
        PaletteModel palette;
        palette.SetApi(Api_.get());
        (void)QTest::qWaitFor([&] { return palette.rowOf(commandId) >= 0; },
                              TIMEOUT_MS);
        return palette.menuKeyOf(commandId);
    }

    // The colours of the window.
    QObject* Theme() {
        auto* const singleton =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        return singleton == nullptr ? nullptr : singleton->theme();
    }

    // The context menu of `text` (its own chatRowMenu, declared inside it):
    // a popup is not a QQuickItem (so it is not among childItems(), unlike
    // chatRowText) but is a QObject child of the TextEdit that declares it,
    // wherever the view that made the delegate parents the TextEdit itself.
    QObject* OpenRowMenu(QQuickItem* text) {
        QObject* menu = text->findChild<QObject*>("chatRowMenu");
        return menu != nullptr && menu->property("visible").toBool() ? menu
                                                                     : nullptr;
    }

    // Selects [from, to) of a message's TextEdit and waits for it to be there.
    void Select(QQuickItem* assistant, int from, int to,
                const QString& expected) {
        QMetaObject::invokeMethod(assistant, "select", Q_ARG(int, from),
                                  Q_ARG(int, to));
        QTRY_COMPARE_WITH_TIMEOUT(
            assistant->property("selectedText").toString(), expected,
            TIMEOUT_MS);
    }

    // The TextEdit of the message that holds `phrase`, on screen.
    QQuickItem* ShownAssistant(const QString& phrase) {
        QQuickItem* assistant = nullptr;
        [&] {
            QTRY_VERIFY_WITH_TIMEOUT(
                (assistant = AssistantText(phrase)) != nullptr &&
                    Shown(assistant),
                TIMEOUT_MS);
        }();
        return assistant;
    }

    // The first button and "Answer in terminal" of the line side by side.
    // The row is laid out a frame after the text comes: until then the two lie
    // on each other, and a click goes to the one on top.
    bool LineButtonsApart() {
        QQuickItem* primary = In("chatLinePrimary");
        QQuickItem* answer = In("chatLineAnswer");
        return primary != nullptr && answer != nullptr && Shown(primary) &&
               Shown(answer) &&
               primary->mapToScene(QPointF(0, 0)).x() + primary->width() <=
                   answer->mapToScene(QPointF(0, 0)).x();
    }

    // The paste key of the platform: Cmd+V on macOS, Ctrl+V elsewhere, which
    // is how Qt reads Qt::ControlModifier on each.
    void Paste() { QTest::keyClick(Window(), Qt::Key_V, Qt::ControlModifier); }

    // The thumbnails over the input: the delegates of a Repeater are children
    // of the Flow as items, not as objects, so they are found by the items.
    QList<QQuickItem*> Thumbnails() {
        QList<QQuickItem*> found;
        if (QQuickItem* flow = In("chatImages")) {
            for (QQuickItem* item : flow->childItems()) {
                if (item->objectName() == "chatImage") {
                    found.append(item);
                }
            }
        }
        return found;
    }

    void Type(const char* text) {
        for (const char* letter = text; *letter != '\0'; ++letter) {
            QTest::keyClick(Window(), *letter);
        }
    }

    // An item of the header of the layout (PanelHeader) of the slot `instance`.
    QQuickItem* HeaderOf(const char* instance, const char* name) {
        QQuickItem* slot = SlotByInstance(instance);
        return slot == nullptr ? nullptr : slot->findChild<QQuickItem*>(name);
    }

    // The text of the title of the header; empty while it is not there.
    QString TitleText() {
        const QQuickItem* title = HeaderOf("chat", "panelHeaderTitle");
        return title == nullptr ? QString()
                                : title->property("text").toString();
    }

    // The window's layout of Boot with a terminal panel after the chat, linked
    // to the same list, so that both show the same session.
    void AddTerminal() {
        LayoutNode list;
        list.Instance = "list";
        list.Panel = LIST;
        LayoutNode chat;
        chat.Instance = "chat";
        chat.Panel = CHAT;
        chat.Links.insert(
            "session", {.From = "list", .Output = "selected", .Problem = {}});
        LayoutNode terminal;
        terminal.Instance = "terminal";
        terminal.Panel = TERMINAL;
        terminal.Links.insert(
            "session", {.From = "list", .Output = "selected", .Problem = {}});
        Layout layout;
        layout.Root.Kind = ELayoutNodeKind::Split;
        layout.Root.Horizontal = true;
        layout.Root.Children = {std::move(list), std::move(chat),
                                std::move(terminal)};
        layout.Root.Sizes = {LayoutSize::Px(320), LayoutSize::Rest(),
                             LayoutSize::Rest()};
        Shell_->SetLayout(layout);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("terminal") != nullptr &&
                                     Panel() != nullptr &&
                                     Panel()->width() > 200 &&
                                     PanelByInstance("terminal")->width() > 200,
                                 TIMEOUT_MS);
    }

    // The window with the list and the panel linked to it; the sessions of
    // the fixture are listed. `answers` is what the backend answers; `others`
    // adds the agent fixchat2 (chat, session FB) and fixplain (no chat, FP).
    void Boot(const QJsonObject& answers, bool others = false) {
        FailOnWarnings();
        SessionsWindow::Boot(
            others ? 8 : 6, FAKE_CLAUDE, false, [this, others] {
                return WriteAgent("fixchat", {ONE, TWO}) &&
                       (!others || (WriteAgent("fixchat2", {FB}) &&
                                    WriteAgent("fixplain", {FP}, false)));
            });
        if (QTest::currentTestFailed()) {
            return;
        }
        Answers(answers);
        LayoutNode list;
        list.Instance = "list";
        list.Panel = LIST;
        LayoutNode chat;
        chat.Instance = "chat";
        chat.Panel = CHAT;
        chat.Links.insert(
            "session", {.From = "list", .Output = "selected", .Problem = {}});
        Layout layout;
        layout.Root.Kind = ELayoutNodeKind::Split;
        layout.Root.Horizontal = true;
        layout.Root.Children = {std::move(list), std::move(chat)};
        layout.Root.Sizes = {LayoutSize::Px(320), LayoutSize::Rest()};
        Shell_->SetLayout(layout);
        QTRY_VERIFY_WITH_TIMEOUT(
            PanelByInstance("list") != nullptr && Panel() != nullptr,
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Panel()->width() > 200 && Panel()->height() > 200, TIMEOUT_MS);
        SetWorkClock(NOW_MS);
    }

    // The clock of the footer's work (ChatWork.clock), ms since the epoch: the
    // stay of a finished entry runs on it, not on the machine's.
    void SetWorkClock(qint64 ms) {
        QQuickItem* work = In("chatWork");
        QVERIFY(work != nullptr);
        const QJSValue clock =
            qmlEngine(work)->evaluate(QString("(() => %1)").arg(ms));
        QVERIFY(clock.isCallable());
        QVERIFY(work->setProperty("clock", QVariant::fromValue(clock)));
    }

    // The list opens the session, as the click of a notification does: the
    // panel gets it through its link.
    void Select(const QString& id, const QString& agent = "fixchat") {
        const QFuture<rpc::Result> run = Api_->Commands().Run(
            "sessions.open", QJsonObject{{"agent", agent}, {"id", id}});
        QTRY_VERIFY_WITH_TIMEOUT(run.isFinished(), TIMEOUT_MS);
        QVERIFY(run.result().has_value());
        QTRY_COMPARE_WITH_TIMEOUT(SelectedOf("list"), id, TIMEOUT_MS);
    }

    // Selected, and the snapshot of the session is in.
    void Open(const QString& id = ONE) {
        Select(id);
        QTRY_VERIFY_WITH_TIMEOUT(
            Model() != nullptr && Model()->property("loaded").toBool(),
            TIMEOUT_MS);
    }

    // The text of the line of the runtime; empty when it is not shown.
    QString Line() {
        QQuickItem* text = In("chatRuntimeText");
        return text == nullptr || !Shown(text)
                   ? QString()
                   : text->property("text").toString();
    }

    // The frame after the change, in which the layout has settled.
    void NextFrame() {
        QSignalSpy swapped(Window(), SIGNAL(frameSwapped()));
        Window()->update();
        QVERIFY(swapped.wait(TIMEOUT_MS) || !swapped.isEmpty());
    }

    // settings.expandThoughts of the plugin's document, and the panel has
    // heard it.
    void ExpandThoughts(bool on) {
        const QFuture<rpc::Result> writing = Api_->Store().Set(
            QStringLiteral("chat"),
            QJsonObject{{"settings", QJsonObject{{"expandThoughts", on}}}});
        QTRY_VERIFY_WITH_TIMEOUT(writing.isFinished(), TIMEOUT_MS);
        QVERIFY(writing.result().has_value());
        QTRY_COMPARE_WITH_TIMEOUT(Panel()->property("expandThoughts").toBool(),
                                  on, TIMEOUT_MS);
    }

    // settings.claudeStatusLine of the plugin's document, and the panel has
    // heard it.
    void ShowStatusLine(bool on = true) {
        const QFuture<rpc::Result> writing = Api_->Store().Set(
            QStringLiteral("chat"),
            QJsonObject{{"settings", QJsonObject{{"claudeStatusLine", on}}}});
        QTRY_VERIFY_WITH_TIMEOUT(writing.isFinished(), TIMEOUT_MS);
        QVERIFY(writing.result().has_value());
        QTRY_COMPARE_WITH_TIMEOUT(
            Panel()->property("claudeStatusLine").toBool(), on, TIMEOUT_MS);
    }

    // A snapshot whose status has all that the bar shows.
    static QJsonObject BarSnapshot(int contextPercent = 66, int fiveHour = 4,
                                   int sevenDay = 1) {
        QJsonObject snapshot = Snapshot(Messages(0, 2), "idle");
        const auto window = [](int used, int resetsIn) {
            return QJsonObject{{"usedPercentage", used},
                               {"resetsAt", NOW_MS / 1000 + resetsIn}};
        };
        snapshot["status"] = QJsonObject{
            {"state", "idle"},
            {"model", "claude-opus-5-6"},
            {"modelName", "Opus 5.6"},
            {"effort", "high"},
            {"mode", "auto"},
            {"context", QJsonObject{{"tokens", contextPercent * 4000},
                                    {"cacheRead", 263000},
                                    {"window", 1000000},
                                    {"compactWindow", 400000},
                                    {"usedPercentage", contextPercent}}},
            {"limits",
             QJsonObject{
                 {"fiveHour", window(fiveHour, 3 * 3600 + 9 * 60)},
                 {"sevenDay", window(sevenDay, 6 * 86400 + 14 * 3600)}}}};
        return snapshot;
    }

    // BarSnapshot() of an agent that switches the model and the effort.
    static QJsonObject ModelStatus(const QString& state = "idle") {
        QJsonObject status = BarSnapshot()["status"].toObject();
        status["state"] = state;
        status["models"] =
            QJsonArray{"fable", "opus", "sonnet", "haiku", "default"};
        status["efforts"] =
            QJsonArray{"low", "medium", "high", "xhigh", "max", "auto"};
        return status;
    }

    static QJsonObject ModelSnapshot(const QString& state = "idle") {
        QJsonObject snapshot = BarSnapshot();
        snapshot["status"] = ModelStatus(state);
        return snapshot;
    }

    static QJsonObject Switching(const QString& kind, const QString& to,
                                 const QString& state,
                                 const QString& text = {}) {
        QJsonObject change{{"kind", kind}, {"to", to}, {"state", state}};
        if (!text.isEmpty()) {
            change["text"] = text;
        }
        return change;
    }

    // An item of the model card: a row of a Repeater is no QObject child.
    QQuickItem* InModelCard(const QString& name) {
        QObject* card = Panel()->findChild<QObject*>("chatModelPopup");
        if (card == nullptr) {
            return nullptr;
        }
        const std::function<QQuickItem*(QQuickItem*)> find =
            [&](QQuickItem* item) -> QQuickItem* {
            if (item->objectName() == name && item->isVisible()) {
                return item;
            }
            for (QQuickItem* child : item->childItems()) {
                if (QQuickItem* found = find(child)) {
                    return found;
                }
            }
            return nullptr;
        };
        return find(card->property("contentItem").value<QQuickItem*>());
    }

    bool HasKeyboard(const QString& inCard) {
        QQuickItem* item = InModelCard(inCard);
        return item != nullptr && item->hasActiveFocus();
    }

    void OpenModelCard() {
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterModel")), TIMEOUT_MS);
        ClickWhenStill(In("chatFooterModel"));
        QTRY_VERIFY_WITH_TIMEOUT(CardOpen("chatModelPopup"), TIMEOUT_MS);
        NextFrame();
    }

    void ClickInModelCard(const QString& name) {
        QQuickItem* item = InModelCard(name);
        QVERIFY2(item != nullptr, qPrintable(name));
        ClickWhenStill(item);
    }

    bool CardEnabled(const QString& name) {
        QQuickItem* item = InModelCard(name);
        return item != nullptr && item->isEnabled();
    }

    // The arguments of the calls of `verb`.
    QList<QJsonObject> Asked(const QString& verb) const {
        QList<QJsonObject> asked;
        for (const QJsonObject& call : Calls(verb)) {
            asked.append(call.value("args").toObject());
        }
        return asked;
    }

    // The time the cards count the resets from.
    void SetBarClock() {
        QQuickItem* bar = In("chatFooter");
        QVERIFY(bar != nullptr);
        const QJSValue clock =
            qmlEngine(bar)->evaluate(QString("(() => %1)").arg(NOW_MS));
        QVERIFY(clock.isCallable());
        QVERIFY(bar->setProperty("clock", QVariant::fromValue(clock)));
    }

    bool CardOpen(const char* name) {
        QObject* card = Panel()->findChild<QObject*>(name);
        return card != nullptr && card->property("opened").toBool();
    }

    bool CardClosed(const char* name) {
        QObject* card = Panel()->findChild<QObject*>(name);
        return card != nullptr && !card->property("visible").toBool();
    }

    QString NameOf(const char* object) {
        QAccessibleInterface* accessible =
            QAccessible::queryAccessibleInterface(In(object));
        return accessible == nullptr ? QString()
                                     : accessible->text(QAccessible::Name);
    }

    // The texts of a card.
    QStringList CardTexts(const char* name) {
        QStringList texts;
        QObject* card = Panel()->findChild<QObject*>(name);
        if (card == nullptr) {
            return texts;
        }
        const std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
            if (item->isVisible() && item->property("text").isValid()) {
                texts.append(item->property("text").toString());
            }
            for (QQuickItem* child : item->childItems()) {
                walk(child);
            }
        };
        walk(card->property("contentItem").value<QQuickItem*>());
        return texts;
    }

    // Whether the thought of the row, made by the feed, shows its text.
    bool Unfolded(int row) {
        QQuickItem* item = RowItem(row);
        return item != nullptr && item->property("unfolded").toBool() &&
               item->findChild<QQuickItem*>("chatThought") != nullptr;
    }

    // Home, then a click on the line of the thought in the first row.
    void UnfoldTheFirstThought() {
        Feed()->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(Feed()->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Home);
        QQuickItem* line = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (line = Named("chatThought")) != nullptr && Shown(line),
            TIMEOUT_MS);
        if (line == nullptr) {
            return;
        }
        Click(line);
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") != nullptr,
                                 TIMEOUT_MS);
    }

    // settings.json of the case, before Boot: a small font keeps the column of
    // the feed (100 characters of it) narrower than any window of CI.
    bool WriteSettings(const QJsonObject& settings) {
        if (!QDir().mkpath(Dir_->filePath("config"))) {
            return false;
        }
        QFile file(Dir_->filePath("config/settings.json"));
        if (!file.open(QIODevice::WriteOnly)) {
            return false;
        }
        file.write(QJsonDocument(settings).toJson());
        return true;
    }

    // The width of the text of the column: 100 characters of the row font.
    qreal ColumnText() {
        return 100 * QFontMetricsF(Theme()->property("rowFont").value<QFont>())
                         .averageCharWidth();
    }

    // The panel is wider than the column, with room to spare.
    void WaitForAWidePanel() {
        Window()->resize(1400, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() > ColumnText() + 200,
                                 TIMEOUT_MS);
    }

    // The tool pill of the tool with this title.
    QQuickItem* PillOf(const QString& title) {
        for (QQuickItem* item : ItemsNamed("chatToolTitle")) {
            // The text of the title may be cut: the row has the whole one.
            QQuickItem* pill = item->parentItem()->parentItem();
            const QVariant whole = ToolRowOf(pill)->property("line");
            if ((whole.isValid()
                     ? whole.toString()
                     : item->property("text").toString()) == title) {
                return pill;
            }
        }
        return nullptr;
    }

    // 150 messages, the first 40 tall: the feed at its top, with the focus.
    void BootTallThenShort() {
        QJsonArray items;
        for (int seq = 0; seq < 150; ++seq) {
            items.append(
                Message(seq, seq % 2 == 0 ? "user" : "assistant",
                        QString("Message %1 ").arg(seq) +
                            QString("word ").repeated(seq < 40 ? 300 : 1)));
        }
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 150, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(149)), TIMEOUT_MS);
        QQuickItem* feed = Feed();
        feed->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(feed->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Home);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(0)), TIMEOUT_MS);
    }

    // The background work of a session as the backend sends it in `status`: a
    // foreground and a background subagent, a shell that exited with an error
    // a moment ago, a stopped one that left the list long ago (a backend does
    // not send it; the panel drops it too), a monitor and a shell that runs.
    // Their calls are the
    // tools at seq 60, 0, 120 and 100 of the feed, `t<seq>`.
    static QJsonArray BackgroundWork() {
        const qint64 now = NOW_MS;
        return {QJsonObject{{"id", "t60"},
                            {"kind", "agent"},
                            {"background", false},
                            {"title", "Review the diff"},
                            {"type", "reviewer"},
                            {"startedAt", now - 125'000},
                            {"step", "Read /src/main.cpp"}},
                QJsonObject{{"id", "t0"},
                            {"kind", "agent"},
                            {"background", true},
                            {"title", "Write the tests"},
                            {"startedAt", now - 5'000}},
                QJsonObject{{"id", "t120"},
                            {"kind", "shell"},
                            {"background", true},
                            {"title", "make check"},
                            {"startedAt", now - 60'000},
                            {"endedAt", now - 1'000},
                            {"outcome", "exit 2"},
                            {"failed", true}},
                QJsonObject{{"id", "t110"},
                            {"kind", "shell"},
                            {"background", true},
                            {"title", "sleep 600"},
                            {"startedAt", now - 900'000},
                            {"endedAt", now - 600'000},
                            {"outcome", "stopped"},
                            {"failed", false}},
                QJsonObject{{"id", "t100"},
                            {"kind", "monitor"},
                            {"background", true},
                            {"title", "CI of the PR"},
                            {"startedAt", now - 30'000}},
                // Runs; the feed has no call for it.
                QJsonObject{{"id", "t90"},
                            {"kind", "shell"},
                            {"background", true},
                            {"title", "npm run dev"},
                            {"startedAt", now - 20'000}}};
    }

    // 140 items: the tools of BackgroundWork() among messages.
    static QJsonObject WorkSnapshot(const QJsonArray& work = BackgroundWork()) {
        QJsonArray items;
        for (int seq = 0; seq < 140; ++seq) {
            items.append(seq == 0 || seq == 60 || seq == 100 || seq == 120
                             ? Tool(seq, "pending")
                             : Message(seq, seq % 2 == 0 ? "user" : "assistant",
                                       QString("Message number %1").arg(seq)));
        }
        QJsonObject snapshot = Snapshot(items, "working");
        snapshot["status"] = QJsonObject{{"state", "working"}, {"work", work}};
        return snapshot;
    }

    QString TextOf(const char* name) {
        QQuickItem* item = In(name);
        return item == nullptr ? QString() : item->property("text").toString();
    }

    // "Open Subagent Chat" that is on the screen: every tool row has one.
    QQuickItem* SubagentButton() {
        for (QQuickItem* item : ItemsNamed("chatToolSubagent")) {
            if (item->isVisible()) {
                return item;
            }
        }
        return nullptr;
    }

    QObject* WorkPopup() {
        return Panel()->findChild<QObject*>("chatWorkPopup");
    }
    bool WorkOpen() {
        return WorkPopup() != nullptr &&
               WorkPopup()->property("opened").toBool();
    }
    QQuickItem* WorkList() {
        const QList<QQuickItem*> lists = ItemsNamed("chatWorkList");
        return lists.isEmpty() ? nullptr : lists.first();
    }
    QStringList WorkTexts(const QString& name) {
        QStringList texts;
        for (QQuickItem* item : ItemsNamed(name)) {
            texts.append(item->property("text").toString());
        }
        return texts;
    }

    // Tab from the input reaches the footer button, with its ring, and Enter
    // opens the list.
    void OpenWorkList(const char* button) {
        QQuickItem* item = In(button);
        QVERIFY(item != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(item), TIMEOUT_MS);
        WaitForBar();
        QQuickItem* input = In("chatInput");
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        for (int press = 0; press < 12 && !item->hasActiveFocus(); ++press) {
            QTest::keyClick(Window(), Qt::Key_Tab);
        }
        QTRY_VERIFY_WITH_TIMEOUT(item->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(item->property("visualFocus").toBool());
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(WorkOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            WorkList() != nullptr && WorkList()->hasActiveFocus(), TIMEOUT_MS);
    }

    int WorkCursor() { return WorkList()->property("currentIndex").toInt(); }
    qreal WorkContentHeight() {
        return WorkList()->property("contentHeight").toReal();
    }
    // The popup is as high as its rows and its padding.
    bool WorkPopupFits() {
        return WorkOpen() && WorkList() != nullptr &&
               qFuzzyCompare(
                   WorkPopup()->property("height").toReal(),
                   WorkContentHeight() +
                       WorkPopup()->property("topPadding").toReal() +
                       WorkPopup()->property("bottomPadding").toReal());
    }
    static constexpr qreal WORK_ROW_HEIGHT = 48;

    // The strip with the last prompt of the user: shown, or not.
    bool PinnedShown() { return Shown(In("chatPinnedPrompt")); }

    bool ToEndShown() { return Shown(In("chatToEnd")); }

    bool FeedAtEnd() {
        QVariant atEnd;
        QMetaObject::invokeMethod(Feed(), "isAtEnd",
                                  Q_RETURN_ARG(QVariant, atEnd));
        return atEnd.toBool();
    }

    // The row 41 after BootPrompt(0), higher than a line.
    void PublishTallAnswer() {
        Publish(ONE + ".items",
                {{"rev", 2},
                 {"items", QJsonArray{Message(
                               41, "assistant",
                               "Later " + QString("word ").repeated(300))}}});
    }

    // The view goes to the top of the feed by Home; the input keeps the keys.
    void ScrollToTopKeepingTheInput() {
        QQuickItem* feed = Feed();
        feed->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(feed->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Home);
        QTRY_VERIFY_WITH_TIMEOUT(!FeedAtEnd(), TIMEOUT_MS);
        QQuickItem* input = In("chatInput");
        QVERIFY(input != nullptr);
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
    }

    // The row at the top of the view.
    int TopRow() {
        int top = -1;
        QMetaObject::invokeMethod(
            Feed(), "indexAt", Q_RETURN_ARG(int, top), Q_ARG(double, 0),
            Q_ARG(double, Feed()->property("contentY").toDouble() + 1));
        return top;
    }

    // `before` short answers, the prompt, then 40 tall answers. The prompt is
    // the row `before`.
    void BootPrompt(int before = 0,
                    const QString& prompt = "Fix the build please") {
        QJsonArray items;
        for (int seq = 0; seq < before; ++seq) {
            items.append(
                Message(seq, "assistant", QString("Early %1").arg(seq)));
        }
        items.append(Message(before, "user", prompt));
        for (int seq = before + 1; seq < before + 41; ++seq) {
            items.append(Message(
                seq, "assistant",
                QString("Part %1 ").arg(seq) + QString("word ").repeated(300)));
        }
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), before + 41, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(before + 40)), TIMEOUT_MS);
    }

    // One Cocoa-like swipe over the feed: ScrollBegin, 15 updates, 300 of
    // momentum, ScrollEnd, a frame after each event. `outside` is the most
    // the view got past an end of the content (0 or less: within).
    void Swipe(int pixelsY, double& outside) {
        QQuickItem* feed = Feed();
        const auto prop = [&](const char* name) {
            return feed->property(name).toDouble();
        };
        const auto watch = [&] {
            const double top = prop("originY");
            const double bottom =
                std::max(top, top + prop("contentHeight") - prop("height"));
            outside = std::max(
                {outside, prop("contentY") - bottom, top - prop("contentY")});
        };
        const QPointF at =
            feed->mapToScene(QPointF(feed->width() / 2, feed->height() / 2));
        const QPointF global = Window()->mapToGlobal(at);
        quint64 time = 1000;
        const auto send = [&](QPoint pixels, Qt::ScrollPhase phase) {
            // As qnsview_mouse.mm builds it for a device with precise deltas.
            QWheelEvent wheel(at, global, pixels, pixels * 2, Qt::NoButton,
                              Qt::NoModifier, phase, true,
                              Qt::MouseEventSynthesizedBySystem);
            wheel.setTimestamp(time += 8);
            QGuiApplication::sendEvent(Window(), &wheel);
            NextFrame();
            watch();
        };
        send(QPoint(), Qt::ScrollBegin);
        for (int step = 0; step < 15; ++step) {
            send(QPoint(0, pixelsY), Qt::ScrollUpdate);
        }
        for (int step = 0; step < 300; ++step) {
            send(QPoint(0, pixelsY), Qt::ScrollMomentum);
        }
        send(QPoint(), Qt::ScrollEnd);
        QTRY_VERIFY_WITH_TIMEOUT((watch(), !feed->property("moving").toBool()),
                                 TIMEOUT_MS);
    }

    // The answer of claude.chat.commands for the commands `names`, each with
    // the description "About <name>".
    static QJsonObject CommandsAnswer(const QStringList& names) {
        QJsonArray commands;
        for (const QString& name : names) {
            commands.append(
                QJsonObject{{"name", name}, {"description", "About " + name}});
        }
        return Result(QJsonObject{{"commands", commands}});
    }

    // The same names as the slash commands the panel keeps.
    static QStringList SlashCommandNames(const QVariantList& commands) {
        QStringList names;
        for (const QVariant& command : commands) {
            names.append(command.toMap().value("name").toString());
        }
        return names;
    }

    QObject* SlashPopup() {
        return Panel() == nullptr
                   ? nullptr
                   : Panel()->findChild<QObject*>("chatSlashSuggestions");
    }

    bool SlashOpened() {
        QObject* popup = SlashPopup();
        return popup != nullptr && popup->property("opened").toBool();
    }

    // The names the list offers now.
    QStringList SlashShown() {
        QObject* popup = SlashPopup();
        return popup == nullptr
                   ? QStringList()
                   : SlashCommandNames(popup->property("model").toList());
    }

    // The panel has the answer of the backend with `count` commands.
    bool SlashAnswered(qsizetype count) {
        return Panel() != nullptr &&
               Panel()->property("slashCommands").toList().size() == count;
    }

    // The chat of the first session, the focus in the input, the backend
    // answering the commands with `names`.
    void BootSlash(const QStringList& names) {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())},
              {"columns", Result(QJsonValue())},
              {"commands", CommandsAnswer(names)}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
    }

    // An agent with all the cards, a backend that names only `Review`.
    // The `rev` of the last status that PublishCategories() sent.
    int CategoriesRev_ = 1;

    void BootCards(const QJsonObject& snapshot = ModelSnapshot()) {
        Boot({{"open", Result(snapshot)},
              {"send", Result(QJsonValue())},
              {"columns", Result(QJsonValue())},
              {"commands", CommandsAnswer({"Review"})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
    }

    // Types `text` and sends it: Enter with no row of the suggestions chosen.
    void TypeAndSend(const QString& text) {
        Type(qPrintable(text));
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), text, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
    }

    // Runs the command titled `title` from the palette.
    void RunFromPalette(const char* title) {
        QTest::keyClick(Window(), Qt::Key_P,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(
            ThePaletteIsOpen() && ThePaletteField()->hasActiveFocus(),
            TIMEOUT_MS);
        Type(title);
        QTRY_COMPARE_WITH_TIMEOUT(
            ThePaletteField()->property("text").toString(),
            QString(">") + title, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
    }

    static QStringList SlashNames() {
        return {"Review", "compact", "doctor",
                "config", "cost",    "reload-plugins"};
    }

    QString InputText() { return In("chatInput")->property("text").toString(); }
    static QString TextOfItem(const QQuickItem* item) {
        return item == nullptr ? QString() : item->property("text").toString();
    }

private slots:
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
        // The feed makes the delegates of its cache buffer asynchronously (a
        // resize or a scroll starts them): an engine destroyed with some in
        // the incubator warns "still in the process of being created".
        if (HasWindow() && Window() != nullptr) {
            (void)QTest::qWaitFor(
                [&] {
                    return Window()
                               ->incubationController()
                               ->incubatingObjectCount() == 0;
                },
                TIMEOUT_MS);
        }
        Teardown();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
    }

    // The least size of the panel comes from the font of the interface: at
    // uiFontSize 26 it is what twelve lines and thirty-two letters of that
    // font ask, not a number of pixels.
    void TheLeastSizeOfThePanelFollowsTheFont() {
        Boot({{"open", Result(Snapshot(QJsonArray{}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        const auto least = [&](const char* name) {
            return Panel()->property(name).toDouble();
        };
        const double width = least("minimumWidth");
        const double height = least("minimumHeight");
        const QFuture<rpc::Result> writing = Api_->Store().Set(
            QStringLiteral("settings"), QJsonObject{{"uiFontSize", 26}});
        QTRY_VERIFY_WITH_TIMEOUT(writing.isFinished(), TIMEOUT_MS);
        QVERIFY(writing.result());
        roost::Theme theme;
        theme.followFonts({{"uiFontSize", 26}});
        const QFontMetricsF metrics(theme.rowFont());
        // The header is the slot's, not the panel's: the panel wants the
        // twelve lines and its padding only.
        QTRY_VERIFY_WITH_TIMEOUT(
            least("minimumHeight") >= 2 * roost::Theme::panelPadding() +
                                          12 * metrics.lineSpacing() &&
                least("minimumWidth") >= 2 * roost::Theme::panelPadding() +
                                             32 * metrics.averageCharWidth(),
            TIMEOUT_MS);
        QVERIFY(least("minimumHeight") > height);
        QVERIFY(least("minimumWidth") > width);
    }

    // The header of the layout shows the title the list gives the session,
    // then the line, then the feed: the chat has no head of its own.
    void TheHeaderShowsTheTitleOfTheSessionAboveALineAboveTheFeed() {
        Boot({{"open", Result(Snapshot(QJsonArray{}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(TitleText(), QStringLiteral("Chat ") + ONE,
                                  TIMEOUT_MS);
        QVERIFY(In("chatHead") == nullptr && In("chatTitle") == nullptr);
        QQuickItem* slot = SlotByInstance("chat");
        QQuickItem* head = HeaderOf("chat", "panelHeader");
        QQuickItem* title = HeaderOf("chat", "panelHeaderTitle");
        QQuickItem* line = In("chatHeadSeparator");
        QQuickItem* feed = Feed();
        QVERIFY(head != nullptr && title != nullptr && line != nullptr &&
                feed != nullptr);
        // A heading for a screen reader.
        QCOMPARE(AccessibleOf(title)->role(), QAccessible::Heading);
        // The header is over the panel, not in it.
        QTRY_VERIFY_WITH_TIMEOUT(head->isVisible() && head->height() > 0 &&
                                     Shown(line) && Shown(feed),
                                 TIMEOUT_MS);
        QVERIFY(head->boundingRect().contains(
            head->mapRectFromItem(title, title->boundingRect())));
        // The panel starts under the header; one pixel of the colour of the
        // line is the first thing in it, over the feed.
        QCOMPARE(line->height(), 1.0);
        const qreal headBottom =
            head->mapToItem(slot, QPointF(0, head->height())).y();
        const qreal lineTop = line->mapToItem(slot, QPointF(0, 0)).y();
        const qreal feedTop = feed->mapToItem(slot, QPointF(0, 0)).y();
        QCOMPARE(Panel()->mapToItem(slot, QPointF(0, 0)).y(), headBottom);
        QVERIFY2(lineTop >= headBottom, "the line is under the header");
        QVERIFY2(feedTop >= lineTop + 1, "the feed is under the line");
        QCOMPARE(line->property("color").value<QColor>(),
                 Theme()->property("line").value<QColor>());
    }

    // The same header for the chat and the terminal, so that the title does
    // not move when a terminal is replaced by a chat: the same height, the
    // same place of the title in it (20 from the left) and the same line of
    // state and cwd.
    void TheHeaderOfTheChatIsTheHeaderOfTheTerminal() {
        Boot({{"open", Result(Snapshot(QJsonArray{}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        AddTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        Select(ONE);
        QTRY_VERIFY_WITH_TIMEOUT(
            HeaderOf("chat", "panelHeaderTitle") != nullptr &&
                HeaderOf("terminal", "panelHeaderTitle") != nullptr &&
                !TitleText().isEmpty(),
            TIMEOUT_MS);
        QQuickItem* chatHead = HeaderOf("chat", "panelHeader");
        QQuickItem* chatTitle = HeaderOf("chat", "panelHeaderTitle");
        QQuickItem* termHead = HeaderOf("terminal", "panelHeader");
        QQuickItem* termTitle = HeaderOf("terminal", "panelHeaderTitle");
        QTRY_COMPARE_WITH_TIMEOUT(termTitle->property("text").toString(),
                                  TitleText(), TIMEOUT_MS);
        // state · cwd under the title, in both, before anything is measured:
        // the line moves the title.
        QQuickItem* chatMeta = HeaderOf("chat", "panelHeaderSubtitle");
        QQuickItem* termMeta = HeaderOf("terminal", "panelHeaderSubtitle");
        QVERIFY(chatMeta != nullptr && termMeta != nullptr);
        const QString meta = QStringLiteral("idle \u00b7 /");
        QTRY_COMPARE_WITH_TIMEOUT(chatMeta->property("text").toString(), meta,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(termMeta->property("text").toString(), meta,
                                  TIMEOUT_MS);
        QCOMPARE(chatHead->height(), termHead->height());
        QVERIFY(chatHead->height() >= 76);
        const QPointF chatAt = chatTitle->mapToItem(chatHead, QPointF(0, 0));
        const QPointF termAt = termTitle->mapToItem(termHead, QPointF(0, 0));
        QCOMPARE(chatAt.x(), 20.0);
        QCOMPARE(chatAt, termAt);
        // The panel starts under the header, with no head of its own.
        QCOMPARE(Panel()->mapToItem(SlotByInstance("chat"), QPointF(0, 0)).y(),
                 chatHead->height());
    }

    // A rename in the list is news of a row: the title follows it, and the
    // agent's own title comes back with the name cleared.
    void TheTitleFollowsARenameInTheList() {
        Boot({{"open", Result(Snapshot(QJsonArray{}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(TitleText(), QStringLiteral("Chat ") + ONE,
                                  TIMEOUT_MS);
        const auto rename = [&](const QString& name) {
            return QMetaObject::invokeMethod(
                ModelOf("list"), "rename",
                Q_ARG(QVariant,
                      QVariant(QVariantMap{{"agent", "fixchat"}, {"id", ONE}})),
                Q_ARG(QString, name));
        };
        QVERIFY(rename("Given name"));
        QTRY_COMPARE_WITH_TIMEOUT(TitleText(), QStringLiteral("Given name"),
                                  TIMEOUT_MS);
        QVERIFY(rename(QString()));
        QTRY_COMPARE_WITH_TIMEOUT(TitleText(), QStringLiteral("Chat ") + ONE,
                                  TIMEOUT_MS);
    }

    // Another listed session in the same panel: its own title.
    void TheTitleFollowsTheSessionTheListSelects() {
        Boot({{"open", Result(Snapshot(QJsonArray{}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(TitleText(), QStringLiteral("Chat ") + ONE,
                                  TIMEOUT_MS);
        Select(TWO);
        QTRY_COMPARE_WITH_TIMEOUT(TitleText(), QStringLiteral("Chat ") + TWO,
                                  TIMEOUT_MS);
    }

    // A session that the list does not have shows its id.
    void TheHeadShowsTheIdWhenTheListHasNoTitle() {
        Boot({{"open", Result(Snapshot(QJsonArray{}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(TitleText(), QStringLiteral("Chat ") + ONE,
                                  TIMEOUT_MS);
        Panel()->setProperty("session",
                             QVariantMap{{"agent", "fixchat"}, {"id", "gone"}});
        QTRY_COMPARE_WITH_TIMEOUT(TitleText(), QStringLiteral("gone"),
                                  TIMEOUT_MS);
    }

    // A long title is cut with an ellipsis and stays inside the head.
    void ALongTitleElidesInsideTheHeader() {
        Boot({{"open", Result(Snapshot(QJsonArray{}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        Panel()->setProperty(
            "session",
            QVariantMap{{"agent", "fixchat"},
                        {"id", QString("a-very-long-id-").repeated(30)}});
        QTRY_VERIFY_WITH_TIMEOUT(
            HeaderOf("chat", "panelHeaderTitle") != nullptr &&
                HeaderOf("chat", "panelHeaderTitle")
                    ->property("truncated")
                    .toBool(),
            TIMEOUT_MS);
        QVERIFY(HeaderOf("chat", "panelHeaderTitle")->width() <=
                HeaderOf("chat", "panelHeader")->width());
    }

    void TheSnapshotAndTheItemsAreShown() {
        QJsonArray items = FromSeq(ItemsOf("claude_plain_turn.items.json"), 0);
        for (const QJsonValue& item :
             FromSeq(ItemsOf("claude_tool_call.items.json"), 3)) {
            items.append(item);
        }
        items.append(QJsonObject{
            {"id", "edit"},
            {"seq", 4},
            {"kind", "tool"},
            {"name", "Edit"},
            {"toolKind", "edit"},
            {"title", "a.txt"},
            {"input", QJsonObject{}},
            {"status", "completed"},
            {"diffs", QJsonArray{QJsonObject{{"path", "a.txt"},
                                             {"oldText", "one\ntwo\n"},
                                             {"newText", "one\nthree\n"}}}}});
        items.append(Message(5, "assistant", "A **bold** word and `code`."));
        const int count = static_cast<int>(items.size());
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY2_WITH_TIMEOUT(Rows() == count, qPrintable(Described()),
                                  TIMEOUT_MS);
        // The open went once, for the session.
        QCOMPARE(Calls("open").size(), 1);
        QCOMPARE(Calls("open").first().value("args").toObject(),
                 (QJsonObject{{"session", ONE}}));
        // The feed shows the end of the list, the way a chat does.
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(count - 1)), TIMEOUT_MS);
        // The markdown is laid out: bold and code are not left as marks.
        QTRY_VERIFY_WITH_TIMEOUT(AnyText([](const QString& text) {
                                     return text.contains("bold") &&
                                            !text.contains("**bold**");
                                 }),
                                 TIMEOUT_MS);
        QVERIFY(ItemsNamed("chatToolName").size() >= 1);
        QVERIFY(Shown(In("chatInput")));
        QVERIFY(!Shown(In("chatRuntimeLine")));
        QVERIFY(testing::SaveSnapshot(Window(), "snapshot"));

        // A new item comes with an event and stays at the end of the view.
        Publish(ONE + ".items",
                {{"rev", 2},
                 {"items",
                  QJsonArray{Message(6, "assistant", "A later answer.")}}});
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), count + 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(count)), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(AnyText([](const QString& text) {
                                     return text.contains("A later answer.");
                                 }),
                                 TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "later"));
    }

    // The plan is a card: its counts, a row for each entry with its state, no
    // marks in the text; a new plan goes to the end of the feed and the card
    // of the old one is gone.
    void ThePlanIsACardWithARowForEachEntry() {
        const auto plan = [](int seq, const QString& second) {
            return QJsonObject{
                {"id", "plan"},
                {"seq", seq},
                {"kind", "plan"},
                {"entries",
                 QJsonArray{QJsonObject{{"content", "Find why"},
                                        {"status", "completed"}},
                            QJsonObject{{"content", "Guard the include"},
                                        {"status", second}},
                            QJsonObject{{"content", "Run the tests"},
                                        {"status", "pending"}}}}};
        };
        Boot({{"open", Result(Snapshot(QJsonArray{Message(0, "user", "Fix it"),
                                                  plan(1, "in_progress")}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatPlanEntry").size(), 3,
                                  TIMEOUT_MS);
        const auto states = [this] {
            QStringList states;
            for (QQuickItem* row : ItemsNamed("chatPlanEntry")) {
                states.append(row->property("entryText").toString() + ":" +
                              row->property("entryStatus").toString());
            }
            return states;
        };
        QCOMPARE(states(), (QStringList{"Find why:completed",
                                        "Guard the include:in_progress",
                                        "Run the tests:pending"}));
        QCOMPARE(ItemsNamed("chatPlanTitle").size(), 1);
        QCOMPARE(ItemsNamed("chatPlanTitle")[0]->property("text").toString(),
                 "Plan 1/3");
        // No marks of the old text form anywhere.
        for (QQuickItem* item : Panel()->findChildren<QQuickItem*>()) {
            const QString text = item->property("text").toString();
            QVERIFY2(!text.contains("[x]") && !text.contains("[~]"),
                     qPrintable(text));
        }
        QVERIFY(testing::SaveSnapshot(Window(), "plan"));

        // The gap to the item above is the spacing of the feed; the icons are
        // a line of the text high; a pending box is `textSecondary`.
        QQuickItem* card = RowItem(1);
        QVERIFY(card != nullptr);
        QCOMPARE(card->y() - (RowItem(0)->y() + RowItem(0)->height()),
                 Feed()->property("spacing").toReal());
        const QList<QQuickItem*> rows = ItemsNamed("chatPlanEntry");
        QCOMPARE(rows[2]->property("iconColor").value<QColor>(),
                 Theme()->property("textSecondary").value<QColor>());
        QVERIFY(qAbs(rows[2]->property("iconSize").toReal() -
                     rows[2]->height()) <= 1);

        // A later item, then the update: the plan is the last row, once.
        Publish(ONE + ".items",
                {{"rev", 2},
                 {"items", QJsonArray{Message(2, "assistant", "Later.")}}});
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 3, TIMEOUT_MS);
        QJsonObject emptied = plan(1, "in_progress");
        emptied["entries"] = QJsonArray{};
        QJsonObject moved = plan(3, "completed");
        moved["id"] = "plan3";
        Publish(ONE + ".items",
                {{"rev", 3}, {"items", QJsonArray{emptied, moved}}});
        QTRY_COMPARE_WITH_TIMEOUT(Described().endsWith("3:plan:plan3"), true,
                                  TIMEOUT_MS);
        // The last row is the card (the feed keeps a delegate that left in
        // its pool, so the whole window has more titles than the feed shows).
        const auto lastTitle = [this] {
            QQuickItem* row = RowItem(2);
            QQuickItem* title =
                row == nullptr ? nullptr
                               : row->findChild<QQuickItem*>("chatPlanTitle");
            return title == nullptr ? QString()
                                    : title->property("text").toString();
        };
        QTRY_COMPARE_WITH_TIMEOUT(lastTitle(), QString("Plan 2/3"), TIMEOUT_MS);
        QVERIFY(RowItem(1)->findChild<QQuickItem*>("chatPlanTitle") == nullptr);
        QCOMPARE(Rows(), 3);
        QVERIFY(Described().endsWith("3:plan:plan3"));
        QVERIFY(testing::SaveSnapshot(Window(), "plan_last"));
    }

    // An empty plan is no card; a long entry wraps in a narrow panel and is
    // not cut.
    void AnEmptyPlanIsNoCardAndALongEntryWraps() {
        const auto plan = [](int seq, const QJsonArray& entries) {
            return QJsonObject{{"id", QString("plan%1").arg(seq)},
                               {"seq", seq},
                               {"kind", "plan"},
                               {"entries", entries}};
        };
        const QString longText =
            "Guard the include by platform so that both builds find the right "
            "header, and keep the macOS path as it was before the merge";
        Boot(
            {{"open",
              Result(Snapshot(QJsonArray{
                  Message(0, "user", "Fix it"), plan(1, QJsonArray{}),
                  plan(2, QJsonArray{QJsonObject{{"content", longText},
                                                 {"status", "in_progress"}},
                                     QJsonObject{{"content", "Short"},
                                                 {"status", "pending"}}})}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatPlanEntry").size(), 2,
                                  TIMEOUT_MS);
        QCOMPARE(ItemsNamed("chatPlanTitle").size(), 1);
        QCOMPARE(Rows(), 2);
        Window()->resize(360, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(
            ItemsNamed("chatPlanEntry")[0]->height() >
                ItemsNamed("chatPlanEntry")[1]->height() * 1.5,
            TIMEOUT_MS);
        QQuickItem* row = ItemsNamed("chatPlanEntry")[0];
        QQuickItem* text = row->childItems().last();
        QCOMPARE(text->property("text").toString(), longText);
        QVERIFY(!text->property("truncated").toBool());
        QVERIFY(text->property("lineCount").toInt() >= 2);
        QVERIFY(text->height() <= row->height());
        // The card holds the last row.
        QVERIFY(RowItem(1)->height() >=
                row->parentItem()->y() + row->parentItem()->height());
        QVERIFY(testing::SaveSnapshot(Window(), "plan_narrow"));
    }

    // The code of a fence with a language gets the colours of the theme in the
    // HTML of the message (the default theme: accent, text secondary); the
    // code of a fence with none stays as it was.
    void TheCodeOfAFenceThatNamesALanguageIsColoured() {
        QJsonArray items;
        items.append(Message(1, "assistant", "```cpp\nint x;  // note\n```"));
        items.append(Message(2, "assistant", "```\nint y;  // other\n```"));
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY2_WITH_TIMEOUT(Rows() == 2, qPrintable(Described()),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(AnyText([](const QString& text) {
                                     return text.contains("note") &&
                                            text.contains("color:#225fc2") &&
                                            text.contains("color:#5a6a7a");
                                 }),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(AnyText([](const QString& text) {
                                     return text.contains("other") &&
                                            !text.contains("color:#225fc2") &&
                                            !text.contains("color:#5a6a7a");
                                 }),
                                 TIMEOUT_MS);
    }

    // The document of a message's TextEdit.
    static QTextDocument* DocumentOf(QQuickItem* assistant) {
        auto* const document =
            assistant->property("textDocument").value<QQuickTextDocument*>();
        return document == nullptr ? nullptr : document->textDocument();
    }

    // The text of the item of that name, or "<missing>".
    QString TextOfNamed(const QString& name) {
        QQuickItem* const item = Named(name);
        return item == nullptr ? QStringLiteral("<missing>")
                               : item->property("text").toString();
    }

    // The place of `item` in `base`, in the coordinates of `base`.
    static QRectF PlaceIn(QQuickItem* base, QQuickItem* item) {
        return base->mapRectFromItem(
            item, QRectF(0, 0, item->width(), item->height()));
    }

    // The TextEdit of the first message, once it has `count` cards of code.
    void WaitForCards(int count, QQuickItem*& assistant) {
        QTRY_VERIFY_WITH_TIMEOUT(
            (assistant = ShownAssistant("Before")) != nullptr &&
                ItemsNamed("chatCodeCopy").size() == count,
            TIMEOUT_MS);
    }

    // The card of code is the plate behind the text, the language and Copy over
    // it, each inside the padding, and the lines under the header.
    void ACodeBlockHasItsPlateItsLanguageAndCopyInsideItsPadding() {
        QJsonArray items;
        items.append(
            Message(1, "assistant",
                    "Before.\n\n```cpp\nint x;  // note\n```\n\nAfter."));
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = nullptr;
        WaitForCards(1, assistant);
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* plate = Named("chatCodeBackground");
        QQuickItem* language = Named("chatCodeLanguage");
        QQuickItem* copy = Named("chatCodeCopy");
        QQuickItem* icon = Named("chatCodeCopyIcon");
        QVERIFY(plate != nullptr && language != nullptr && copy != nullptr &&
                icon != nullptr);
        QCOMPARE(plate->property("color").value<QColor>(),
                 Theme()->property("codeBackground").value<QColor>());
        QCOMPARE(language->property("text").toString(), QString("cpp"));
        QCOMPARE(TextOfNamed("chatCodeCopyLabel"), QString("Copy"));
        const qreal padding = Theme()->property("panelGap").toReal();
        QCOMPARE(padding, 12.0);
        // The language and Copy: 12 from the top of the plate, and from its
        // sides.
        QVERIFY2(PlaceIn(plate, language).top() >= padding,
                 qPrintable(QString::number(PlaceIn(plate, language).top())));
        QVERIFY2(PlaceIn(plate, copy).top() >= padding,
                 qPrintable(QString::number(PlaceIn(plate, copy).top())));
        QVERIFY(PlaceIn(plate, language).left() >= padding);
        QVERIFY(PlaceIn(plate, copy).right() <= plate->width() - padding + 0.5);
        // The lines start under the header: the first character of the code.
        const int at = static_cast<int>(
            DocumentOf(assistant)->toPlainText().indexOf("int x"));
        QVERIFY(at >= 0);
        QRectF first;
        QMetaObject::invokeMethod(assistant, "positionToRectangle",
                                  Q_RETURN_ARG(QRectF, first), Q_ARG(int, at));
        const qreal code = assistant->mapRectToItem(plate, first).top();
        QVERIFY2(code >= PlaceIn(plate, language).bottom(),
                 qPrintable(QString::number(code)));
        QVERIFY2(code >= PlaceIn(plate, copy).bottom(),
                 qPrintable(QString::number(code)));
        // The text is inside the padding at the sides, the prose outside the
        // plate.
        QVERIFY(assistant->mapRectToItem(plate, first).left() >= padding);
        const QRectF plateInText = PlaceIn(assistant, plate);
        QRectF before;
        QMetaObject::invokeMethod(assistant, "positionToRectangle",
                                  Q_RETURN_ARG(QRectF, before), Q_ARG(int, 0));
        QVERIFY(before.bottom() <= plateInText.top());
        QRectF after;
        QMetaObject::invokeMethod(
            assistant, "positionToRectangle", Q_RETURN_ARG(QRectF, after),
            Q_ARG(int, DocumentOf(assistant)->characterCount() - 2));
        QVERIFY(after.top() >= plateInText.bottom());
    }

    // A fence with no language has the plate and Copy in its corner, and no
    // line of the header: the lines start at the padding.
    void ABlockWithoutALanguageHasNoHeader() {
        QJsonArray items;
        items.append(Message(1, "assistant",
                             "Before.\n\n```\nplain text\n```\n\n```cpp\nint "
                             "y;\n```"));
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = nullptr;
        WaitForCards(2, assistant);
        if (QTest::currentTestFailed()) {
            return;
        }
        const QList<QQuickItem*> plates = ItemsNamed("chatCodeBackground");
        QCOMPARE(plates.size(), 2);
        const qreal padding = Theme()->property("panelGap").toReal();
        const auto codeTop = [&](QQuickItem* plate, const QString& word) {
            const int at = static_cast<int>(
                DocumentOf(assistant)->toPlainText().indexOf(word));
            QRectF rect;
            QMetaObject::invokeMethod(assistant, "positionToRectangle",
                                      Q_RETURN_ARG(QRectF, rect),
                                      Q_ARG(int, at));
            return assistant->mapRectToItem(plate, rect).top();
        };
        const qreal plain = codeTop(plates.at(0), "plain");
        const qreal named = codeTop(plates.at(1), "int y");
        // The first line is under Copy (in the corner), and the block with a
        // language is taller above its code by the line of the language.
        QQuickItem* plainCopy = ItemsNamed("chatCodeCopy").at(0);
        QVERIFY2(plain >= padding &&
                     plain >= PlaceIn(plates.at(0), plainCopy).bottom(),
                 qPrintable(QString::number(plain)));
        QVERIFY2(PlaceIn(plates.at(0), plainCopy).top() < padding,
                 qPrintable(QString::number(plain)));
        QVERIFY2(named > plain + 4, qPrintable(QString::number(named)));
        // One label, for the block that has a language; both have Copy.
        int labels = 0;
        for (QQuickItem* item : ItemsNamed("chatCodeLanguage")) {
            labels += item->isVisible() ? 1 : 0;
        }
        QCOMPARE(labels, 1);
        QCOMPARE(ItemsNamed("chatCodeCopy").size(), 2);
        QVERIFY(Shown(ItemsNamed("chatCodeCopy").first()));
    }

    // Copy puts the code on the clipboard as it is, not the HTML of the block
    // and not the text of the message, and does not take the keyboard from
    // the input.
    void CopyPutsTheCodeAndNothingElseOnTheClipboard() {
        QJsonArray items;
        items.append(Message(
            1, "assistant",
            "Before.\n\n```cpp\n#include <a>\n  if (a && b) {}\n```\n"));
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        {
            QQuickItem* assistant = nullptr;
            WaitForCards(1, assistant);
            if (QTest::currentTestFailed()) {
                return;
            }
        }
        QQuickItem* input = In("chatInput");
        QVERIFY(input != nullptr);
        input->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        QGuiApplication::clipboard()->setText("old");
        Click(Named("chatCodeCopy"));
        QTRY_COMPARE_WITH_TIMEOUT(QGuiApplication::clipboard()->text(),
                                  QString("#include <a>\n  if (a && b) {}"),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextOfNamed("chatCodeCopyLabel"),
                                  QString("Copied"), TIMEOUT_MS);
        QVERIFY(input->hasActiveFocus());
    }

    // A code block inside the first item of a list does not cut the list: one
    // list, numbered 1, 2, 3.
    void AListWithACodeBlockInItemOneKeepsItsNumbers() {
        QJsonArray items;
        items.append(
            Message(1, "assistant",
                    "Before the steps:\n\n1. Build it:\n\n   ```sh\n   "
                    "cmake --build build\n   ```\n\n2. Test it.\n3. "
                    "Ship it."));
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (assistant = AssistantText("Ship it")) != nullptr &&
                ItemsNamed("chatCodeCopy").size() == 1,
            TIMEOUT_MS);
        QSet<QTextList*> lists;
        QList<int> numbers;
        for (QTextBlock block = DocumentOf(assistant)->begin(); block.isValid();
             block = block.next()) {
            if (QTextList* list = block.textList()) {
                lists.insert(list);
                numbers.append(list->itemNumber(block));
            }
        }
        QCOMPARE(lists.size(), 1);
        // The items are 1, 2, 3 (counted from 0): the block of code is in the
        // first and is no item of its own.
        QVERIFY2((numbers == QList<int>{0, 1, 2}) ||
                     (numbers == QList<int>{0, 0, 1, 2}),
                 qPrintable(QString::number(numbers.size())));
    }

    // Selecting across the prose and the block and copying gives both.
    void ASelectionAcrossTheProseAndABlockCopiesBoth() {
        QJsonArray items;
        items.append(
            Message(1, "assistant",
                    "Before.\n\n```cpp\nint x;  // note\n```\n\nAfter."));
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = nullptr;
        WaitForCards(1, assistant);
        if (QTest::currentTestFailed()) {
            return;
        }
        QMetaObject::invokeMethod(assistant, "selectAll");
        QTRY_VERIFY_WITH_TIMEOUT(
            assistant->property("selectedText").toString().contains("After."),
            TIMEOUT_MS);
        QGuiApplication::clipboard()->setText("old");
        QMetaObject::invokeMethod(assistant, "copy");
        const QString copied = QGuiApplication::clipboard()->text();
        QVERIFY2(copied.contains("Before.") && copied.contains("int x;") &&
                     copied.contains("After."),
                 qPrintable(copied));
    }

    // A block that opens while the message streams does not make the TextEdit
    // again: it is the same item, and a selection made before stays.
    void ABlockOpeningWhileTheMessageStreamsKeepsTheTextEditAndTheSelection() {
        QJsonArray items;
        items.append(Message(1, "assistant", "Intro line.\n\nSecond"));
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QPointer<QQuickItem> assistant;
        QTRY_VERIFY_WITH_TIMEOUT(
            (assistant = AssistantText("Intro")) != nullptr, TIMEOUT_MS);
        Select(assistant, 0, 5, "Intro");
        QVERIFY(ItemsNamed("chatCodeCopy").isEmpty());
        int rev = 2;
        const QList<QPair<QString, QString>> steps{
            {"Intro line.\n\nSecond paragraph\n\n```cpp\nint", "int"},
            {"Intro line.\n\nSecond paragraph\n\n```cpp\nint x;\n```\n\nAfter",
             "After"},
            {"Intro line.\n\nSecond paragraph\n\n```cpp\nint x;\n```\n\nAfter "
             "and more.\n\n```sh\nls\n```",
             "ls"}};
        for (const auto& [text, tail] : steps) {
            Publish(ONE + ".items",
                    {{"rev", rev++},
                     {"items", QJsonArray{Message(1, "assistant", text)}}});
            QTRY_VERIFY_WITH_TIMEOUT(
                assistant.isNull() ||
                    DocumentOf(assistant)->toPlainText().contains(tail),
                TIMEOUT_MS);
            QVERIFY2(!assistant.isNull(), "the TextEdit was made again");
        }
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatCodeCopy").size(), 2,
                                  TIMEOUT_MS);
        QCOMPARE(AssistantText("Intro"), assistant);
        QCOMPARE(assistant->property("selectedText").toString(),
                 QString("Intro"));
    }

    // The card is as wide as the message: a short message keeps the size of
    // its content when the TextEdit narrows, and the card still follows it, in
    // both directions.
    void TheCardOfACodeBlockFollowsTheWidthOfAShortMessage() {
        QJsonArray items;
        items.append(Message(1, "assistant", "Before.\n\n```cpp\nint x;\n```"));
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = nullptr;
        WaitForCards(1, assistant);
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto cardFollows = [&] {
            QQuickItem* const plate = Named("chatCodeBackground");
            return plate != nullptr &&
                   qAbs(PlaceIn(assistant, plate).right() -
                        assistant->width()) < 1.0 &&
                   qAbs(PlaceIn(assistant, Named("chatCodeCopy")).right() +
                        Theme()->property("panelGap").toReal() -
                        assistant->width()) < 1.0;
        };
        QTRY_VERIFY_WITH_TIMEOUT(cardFollows(), TIMEOUT_MS);
        // The text stops at its column on a wide window: start from a panel
        // narrower than the column, where the width follows the window.
        Window()->resize(480, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() < 300, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(cardFollows(), TIMEOUT_MS);
        const qreal narrow = assistant->width();
        Window()->resize(Window()->width() + 300, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(assistant->width() > narrow + 50, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(cardFollows(), TIMEOUT_MS);
        const qreal wide = assistant->width();
        Window()->resize(Window()->width() - 300, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(assistant->width() < wide - 50, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(cardFollows(), TIMEOUT_MS);
    }

    // A delta of a streaming message puts the selection back, and does not take
    // the keyboard from the input for it.
    void ADeltaOfAStreamingMessageDoesNotTakeTheKeyboardFromTheInput() {
        QJsonArray items;
        items.append(Message(1, "assistant", "Intro line.\n\nSecond"));
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (assistant = AssistantText("Intro")) != nullptr, TIMEOUT_MS);
        Select(assistant, 0, 5, "Intro");
        QQuickItem* input = In("chatInput");
        QVERIFY(input != nullptr);
        input->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        Publish(ONE + ".items",
                {{"rev", 2},
                 {"items", QJsonArray{Message(1, "assistant",
                                              "Intro line.\n\nSecond part")}}});
        QTRY_VERIFY_WITH_TIMEOUT(
            DocumentOf(assistant)->toPlainText().contains("Second part"),
            TIMEOUT_MS);
        // The selection is back (the text is set again in the same call), and
        // the keyboard is where the person put it.
        QCOMPARE(assistant->property("selectedText").toString(),
                 QString("Intro"));
        QVERIFY(input->hasActiveFocus());
    }

    void TheCodeBlocksAreDrawnInTheLightAndTheDarkTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("scene");
        for (const char* scene :
             {"mixed", "list", "plain", "long", "narrow", "bigfont", "resized",
              "longline", "longlang", "quote"}) {
            QTest::newRow(qPrintable(QStringLiteral("light-%1").arg(scene)))
                << false << QString(scene);
            QTest::newRow(qPrintable(QStringLiteral("dark-%1").arg(scene)))
                << true << QString(scene);
        }
    }

    // The blocks of code of a message, for a person to look at
    // (ROOST_TEST_SNAPSHOTS names the directory).
    void TheCodeBlocksAreDrawnInTheLightAndTheDarkTheme() {
        QFETCH(bool, dark);
        QFETCH(QString, scene);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            settings["theme"] = "test";
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        if (scene == "bigfont") {
            settings["uiFontSize"] = 32.5;
            settings["terminalFont"] = QJsonObject{{"size", 32.5}};
        }
        QVERIFY(QDir().mkpath(Dir_->filePath("config")));
        QFile file(Dir_->filePath("config/settings.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(settings).toJson());
        file.close();
        QJsonArray items;
        if (scene == "list") {
            items.append(
                Message(1, "assistant",
                        "To build it:\n\n1. Configure:\n\n   ```sh\n   cmake "
                        "--preset dev\n   ```\n\n2. Build the test:\n\n   "
                        "```sh\n   cmake --build build/dev --target "
                        "chat_panel_test\n   ```\n\n3. Run it with no "
                        "language on the block:\n\n   ```\n   ctest --preset "
                        "dev\n   ```\n\nThen look at the output."));
        } else if (scene == "plain") {
            items.append(
                Message(1, "assistant",
                        "```\nsrc/core/pty.cpp:12:10: fatal error: "
                        "'pty.h' file not found\n1 error "
                        "generated.\n```\n\nA second block, short:\n\n```\n"
                        "x\n```"));
        } else if (scene == "long") {
            items.append(Message(
                1, "assistant",
                "A line that wraps:\n\n```sh\ncmake --build build/dev --target "
                "chat_panel_test --parallel 4 -- VERBOSE=1 "
                "CXX_FLAGS=-Wall,-Wextra,-Werror,-Wno-unused "
                "LD_FLAGS=-fuse-ld=lld ctest --preset dev --output-on-failure "
                "--timeout 600\n```\n\nDone."));
        } else if (scene == "longline") {
            items.append(Message(1, "assistant",
                                 "An unbroken line:\n\n```\n" +
                                     QString(160, 'x') +
                                     "\nshort\n```\n\nAfter it."));
        } else if (scene == "longlang") {
            items.append(Message(
                1, "assistant",
                "A long name:\n\n```a-language-with-a-name-that-is-much-"
                "longer-than-the-card-of-a-short-line-and-it-goes-on-and-on-"
                "and-on-and-on-and-on-and-on\nx\n```\n\nAfter "
                "it."));
        } else if (scene == "quote") {
            items.append(
                Message(1, "assistant",
                        "> Quoted:\n>\n> ```sh\n> make -j4\n> ```\n>\n> and "
                        "text.\n\nA nested list:\n\n- one\n  - two:\n\n    "
                        "```cpp\n    int x;\n    ```\n\n  - three\n\nEnd."));
        } else {
            items.append(
                Message(1, "assistant",
                        "Guard the include by platform:\n\n```cpp\n#if "
                        "defined(__APPLE__)\n#include <util.h>  // openpty on "
                        "macOS\n#else\n#include <pty.h>\n#endif\n```\n\nThen "
                        "rebuild."));
            if (scene != "bigfont" && scene != "resized") {
                items.append(Message(2, "assistant",
                                     "```\nsrc/core/pty.cpp:12:10: fatal "
                                     "error: 'pty.h' file not "
                                     "found\n1 error generated.\n```"));
                items.append(Message(
                    3, "assistant",
                    "```sh\ncmake --build build/dev --target chat_panel_test "
                    "--parallel 4\nctest --preset dev\n```"));
            }
        }
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        if (scene == "narrow") {
            // The panel is 260 wide at the least: the window is the sidebar
            // and that.
            Window()->resize(480, Window()->height());
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() < 300, TIMEOUT_MS);
        } else if (scene == "resized") {
            // Narrower than it was made: the card follows.
            const qreal before = Panel()->width();
            QTRY_VERIFY_WITH_TIMEOUT(ItemsNamed("chatCodeCopy").size() >= 1,
                                     TIMEOUT_MS);
            Window()->resize(Window()->width() - 200, Window()->height());
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() < before - 100,
                                     TIMEOUT_MS);
        } else if (scene == "bigfont") {
            // As wide as the screen of the machine lets it: a window of CI
            // may stay narrower than 1500, so the panel is only waited to grow.
            const qreal before = Panel()->width();
            Window()->resize(1500, 1100);
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() > before, TIMEOUT_MS);
        }
        QTRY_VERIFY_WITH_TIMEOUT(ItemsNamed("chatCodeCopy").size() >= 1,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(AnyText([](const QString& html) {
                                     return html.contains("color:#") ||
                                            html.contains("cmake") ||
                                            html.contains("pty.h") ||
                                            html.contains("xxxxxxxx") ||
                                            html.contains("After it");
                                 }),
                                 TIMEOUT_MS);
        QVERIFY(SaveCapture(
            QStringLiteral("%1-%2").arg(dark ? "dark" : "light", scene)));
    }

    void TheTerminalNoteIsDrawnInTheLightAndTheDarkTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    // A dialog of the terminal that has no card: the line of the state says
    // that the answer is in the terminal (ROOST_TEST_SNAPSHOTS names the
    // directory).
    void TheTerminalNoteIsDrawnInTheLightAndTheDarkTheme() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            settings["theme"] = "test";
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        QVERIFY(QDir().mkpath(Dir_->filePath("config")));
        QFile file(Dir_->filePath("config/settings.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(settings).toJson());
        file.close();
        Boot({{"open", Result(Snapshot(Messages(0, 3), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        Publish(ONE + ".status", {{"rev", 2},
                                  {"state", "blocked"},
                                  {"detail", "permission prompt"}});
        QTRY_COMPARE_WITH_TIMEOUT(
            In("chatStateText")->property("text").toString(),
            QString("Waiting for an answer in the terminal"), TIMEOUT_MS);
        QVERIFY(Shown(In("chatStateAnswer")));
        QVERIFY(SaveCapture(dark ? "dark" : "light"));
    }

    void ScrollingUpAsksForOlderHistory() {
        Boot({{"open",
               Result(Snapshot(Messages(100, 200), "idle", "ready", true))},
              {"history:100", Result(QJsonObject{{"rev", 1},
                                                 {"items", Messages(0, 100)},
                                                 {"more", false}})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 200, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(199)), TIMEOUT_MS);
        // At the end: nothing is asked for.
        Barrier();
        QVERIFY(Calls("history").isEmpty());

        // Home on the feed goes to its top: the page before the first item.
        QQuickItem* feed = Feed();
        feed->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(feed->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Home);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("history").size(), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 300, TIMEOUT_MS);
        const QList<QJsonObject> asked = Calls("history");
        QCOMPARE(asked.size(), 1);
        QCOMPARE(
            asked.first().value("args").toObject(),
            (QJsonObject{{"session", ONE}, {"before", 100}, {"limit", 200}}));
        // What the person looked at stays where it was: the first row of the
        // snapshot (seq 100, row 100 now) is at the top, not the new page.
        const auto topRow = [&] {
            int top = -1;
            QMetaObject::invokeMethod(
                Feed(), "indexAt", Q_RETURN_ARG(int, top), Q_ARG(double, 0),
                Q_ARG(double, Feed()->property("contentY").toDouble() + 1));
            return top;
        };
        QTRY_COMPARE_WITH_TIMEOUT(topRow(), 100, TIMEOUT_MS);
        // The older page was the last one: no further ask.
        QTest::keyClick(Window(), Qt::Key_Home);
        Barrier();
        QCOMPARE(Calls("history").size(), 1);
        QVERIFY(Model()->property("more").toBool() == false);
    }

    // A trackpad swipe as macOS sends it: fingers down with no delta, pixel
    // deltas from the system, a momentum, the end. The list estimates the
    // rows it has not made from the ones it has, so the end it guesses at
    // the start of the swipe is not the real one.
    void ATrackpadSwipeStopsAtTheLastItem() {
        BootTallThenShort();
        if (QTest::currentTestFailed()) {
            return;
        }
        double outside = -1e9;
        const double before = Feed()->property("contentY").toDouble();
        Swipe(-120, outside);
        QVERIFY(Feed()->property("contentY").toDouble() > before);
        QVERIFY2(outside <= 0.5, qPrintable(QString::number(outside)));
        QVERIFY(Shown(RowItem(149)));
    }

    // One Home reaches the first row of a feed of tall rows: the list has
    // measured only the first screenful, and its originY is still an
    // estimate when the key comes.
    void OneHomeReachesTheFirstRowOfATallFeed() {
        BootTallThenShort();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Shown(RowItem(0)));
        QTRY_VERIFY_WITH_TIMEOUT(
            Feed()->property("contentY").toDouble() -
                    Feed()->property("originY").toDouble() <=
                0.5,
            TIMEOUT_MS);
        // Down to the end and Home again.
        QTest::keyClick(Window(), Qt::Key_End);
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Home);
        QTRY_VERIFY_WITH_TIMEOUT(
            Shown(RowItem(0)) &&
                Feed()->property("contentY").toDouble() -
                        Feed()->property("originY").toDouble() <=
                    0.5,
            TIMEOUT_MS);
    }

    void ThePromptThatScrolledOutIsPinnedAtTheTopOfTheFeed() {
        BootPrompt();
        if (QTest::currentTestFailed()) {
            return;
        }
        // The feed is at its end, the prompt is far above: the strip shows it.
        QTRY_VERIFY_WITH_TIMEOUT(PinnedShown(), TIMEOUT_MS);
        QCOMPARE(In("chatPinnedPromptText")->property("text").toString(),
                 QString("Fix the build please"));
        // The feed does not show through the rounded corners of the strip:
        // the panel's colour is under all of it.
        QQuickItem* strip = In("chatPinnedPrompt");
        QQuickItem* backing = In("chatPinnedBacking");
        QVERIFY(backing != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(backing), TIMEOUT_MS);
        QCOMPARE(backing->property("color").value<QColor>(),
                 Theme()->property("panelBackground").value<QColor>());
        QCOMPARE(backing->mapRectToScene(
                     QRectF(0, 0, backing->width(), backing->height())),
                 strip->mapRectToScene(
                     QRectF(0, 0, strip->width(), strip->height())));

        // Back at the top the prompt is in view and the strip is gone.
        QQuickItem* feed = Feed();
        feed->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(feed->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Home);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(0)), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!PinnedShown(), TIMEOUT_MS);

        // The answer scrolled past it again.
        QTest::keyClick(Window(), Qt::Key_End);
        QTRY_VERIFY_WITH_TIMEOUT(PinnedShown(), TIMEOUT_MS);
    }

    void TheToEndButtonIsHiddenAtTheEndOfTheFeed() {
        BootPrompt(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        QVERIFY(In("chatToEnd") != nullptr);
        QVERIFY(!ToEndShown());
    }

    void TheToEndButtonIsShownWhileTheFeedIsScrolledUp() {
        BootPrompt(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        ScrollToTopKeepingTheInput();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(ToEndShown(), TIMEOUT_MS);
        // The accessible name holds the visible label (WCAG 2.5.3).
        QAccessibleInterface* accessible =
            QAccessible::queryAccessibleInterface(In("chatToEnd"));
        QVERIFY(accessible != nullptr &&
                accessible->text(QAccessible::Name).contains("Latest"));
        // The arrow is the Tabler arrow-down, not a font glyph.
        QQuickItem* arrow =
            In("chatToEnd")->findChild<QQuickItem*>("chatToEndIcon");
        QVERIFY(arrow != nullptr);
        QVERIFY(arrow->property("paths").toString().contains("M12 5l0 14"));
        QVERIFY(arrow->property("paths").toString().contains("M18 13l-6 6"));
        QCOMPARE(In("chatToEnd")->property("tip").toString(),
                 QString("Latest"));
    }

    void TheToEndButtonDoesNotFlickerWhileTheFeedFollowsTheEnd() {
        BootPrompt(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        QQuickItem* button = In("chatToEnd");
        QVERIFY(button != nullptr);
        int shown = 0;
        QObject::connect(button, &QQuickItem::visibleChanged, button,
                         [&] { shown += button->isVisible() ? 1 : 0; });

        // The last message grows, then items are appended: the view follows.
        int rev = 2;
        for (int step = 0; step < 40; ++step) {
            Publish(ONE + ".items",
                    {{"rev", rev++},
                     {"items", QJsonArray{Message(40, "assistant",
                                                  QString("Part 40 ") +
                                                      QString("word ").repeated(
                                                          300 + step * 20))}}});
        }
        for (int seq = 41; seq < 49; ++seq) {
            Publish(ONE + ".items",
                    {{"rev", rev++},
                     {"items", QJsonArray{Message(
                                   seq, "assistant",
                                   QString("Tall %1 ").arg(seq) +
                                       QString("word ").repeated(300))}}});
        }
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 49, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(48)), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        QCOMPARE(shown, 0);
    }

    void AClickOnTheToEndButtonScrollsToTheEndAndFollowsNewItems() {
        BootPrompt(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        ScrollToTopKeepingTheInput();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(ToEndShown(), TIMEOUT_MS);
        Click(In("chatToEnd"));
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!ToEndShown(), TIMEOUT_MS);
        QVERIFY(In("chatInput")->hasActiveFocus());

        // The feed follows again: a new item stays in view at the end.
        Publish(ONE + ".items",
                {{"rev", 2},
                 {"items",
                  QJsonArray{Message(50, "assistant", "A later answer.")}}});
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 42, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(41)), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        QVERIFY(!ToEndShown());
    }

    // A message that comes while the view is still moving at the end of the
    // feed: the feed goes on following.
    void AMessageDuringASwipeAtTheEndIsFollowed() {
        BootPrompt(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        QQuickItem* feed = Feed();
        const QPointF at =
            feed->mapToScene(QPointF(feed->width() / 2, feed->height() / 2));
        quint64 time = 1000;
        const auto send = [&](int pixelsY, Qt::ScrollPhase phase) {
            const QPoint pixels(0, pixelsY);
            QWheelEvent wheel(at, Window()->mapToGlobal(at), pixels, pixels * 2,
                              Qt::NoButton, Qt::NoModifier, phase, true,
                              Qt::MouseEventSynthesizedBySystem);
            wheel.setTimestamp(time += 8);
            QGuiApplication::sendEvent(Window(), &wheel);
            NextFrame();
        };
        // Up and back to the end, the fingers still on the trackpad.
        send(0, Qt::ScrollBegin);
        for (int step = 0; step < 5; ++step) {
            send(20, Qt::ScrollUpdate);
        }
        for (int step = 0; step < 20; ++step) {
            send(-20, Qt::ScrollUpdate);
        }
        QVERIFY(feed->property("moving").toBool());
        QVERIFY(FeedAtEnd());

        PublishTallAnswer();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 42, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!FeedAtEnd(), TIMEOUT_MS);
        QVERIFY(feed->property("moving").toBool());
        send(0, Qt::ScrollEnd);

        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        QVERIFY(Shown(RowItem(41)));
    }

    // The same with the button of the mouse held on the scroll bar.
    void AMessageDuringAPressOfTheScrollBarAtTheEndIsFollowed() {
        BootPrompt(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        QQuickItem* bar = nullptr;
        for (QQuickItem* child : Feed()->childItems()) {
            if (child->inherits("QQuickScrollBar")) {
                bar = child;
            }
        }
        QVERIFY(bar != nullptr);
        const QPoint grip =
            bar->mapToScene(QPointF(bar->width() / 2, bar->height() - 4))
                .toPoint();
        QTest::mousePress(Window(), Qt::LeftButton, Qt::NoModifier, grip);
        QVERIFY(bar->property("pressed").toBool());
        QVERIFY(FeedAtEnd());

        PublishTallAnswer();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 42, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!FeedAtEnd(), TIMEOUT_MS);
        QTest::mouseRelease(Window(), Qt::LeftButton, Qt::NoModifier, grip);

        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        QVERIFY(Shown(RowItem(41)));
    }

    // Who scrolled up to read stays there when a message comes.
    void AMessageDoesNotMoveAFeedThatIsScrolledUp() {
        BootPrompt(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        double outside = 0;
        Swipe(2, outside);
        QVERIFY(!FeedAtEnd());
        const int row = TopRow();

        PublishTallAnswer();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 42, TIMEOUT_MS);
        for (int frame = 0; frame < 5; ++frame) {
            NextFrame();
        }
        QCOMPARE(TopRow(), row);
        QVERIFY(ToEndShown());
    }

    // The strip shows the text as the bubble does: no tags, no ">" marks.
    void ThePinnedPromptHasNoPasteTagsAndNoQuoteMarks() {
        BootPrompt(0,
                   "<pasted_content id=\"5cd8\">\n> log 1\nlog 2\n"
                   "</pasted_content id=\"5cd8\">\n> why?");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PinnedShown(), TIMEOUT_MS);
        QCOMPARE(In("chatPinnedPromptText")->property("text").toString(),
                 QString("log 1 log 2 why?"));
    }

    void AClickOnThePinnedPromptScrollsToItAndKeepsTheInput() {
        BootPrompt(5);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PinnedShown(), TIMEOUT_MS);
        QQuickItem* input = In("chatInput");
        QVERIFY(input != nullptr);
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);

        Click(In("chatPinnedPrompt"));
        // The prompt, not the beginning of the chat, is at the top.
        QTRY_COMPARE_WITH_TIMEOUT(TopRow(), 5, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!PinnedShown(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(5)), TIMEOUT_MS);
        QVERIFY(input->hasActiveFocus());
    }

    void APageStepIsShortOfTheStripOverTheTopOfTheFeed() {
        BootPrompt(5);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PinnedShown(), TIMEOUT_MS);
        QQuickItem* feed = Feed();
        feed->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(feed->hasActiveFocus(), TIMEOUT_MS);
        const double step = feed->height() - In("chatPinnedPrompt")->height();
        const double before = feed->property("contentY").toDouble();
        QTest::keyClick(Window(), Qt::Key_PageUp);
        QCOMPARE(feed->property("contentY").toDouble(), before - step);
    }

    void AnEmptyLineInThePromptIsNotShownInTheStrip() {
        BootPrompt(0, "Fix it\n\nsecond para");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PinnedShown(), TIMEOUT_MS);
        QCOMPARE(In("chatPinnedPromptText")->property("text").toString(),
                 QString("Fix it  second para"));
    }

    void TheStripIsHiddenInAFeedShorterThanTwoOfItsHeights() {
        BootPrompt(5);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PinnedShown(), TIMEOUT_MS);
        QQuickItem* feed = Feed();
        const double strip = In("chatPinnedPrompt")->height();
        // A small panel: the input takes its height, the feed is what is left.
        QQuickItem* input = In("chatInput");
        input->setProperty("text", QString("line\n").repeated(12));
        Window()->resize(Window()->width(), 160);
        QTRY_VERIFY_WITH_TIMEOUT(feed->height() < 2 * strip, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!PinnedShown(), TIMEOUT_MS);
        // PageDown from the input goes down, not up.
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        const double last = feed->property("originY").toDouble() +
                            feed->property("contentHeight").toDouble() -
                            feed->height();
        feed->setProperty("contentY", last - 3 * feed->height());
        const double before = feed->property("contentY").toDouble();
        QTest::keyClick(Window(), Qt::Key_PageDown);
        const double after = feed->property("contentY").toDouble();
        QVERIFY2(after > before || after >= last - 1,
                 qPrintable(QString("%1 -> %2").arg(before).arg(after)));
    }

    void ThereIsNoPinnedPromptBeforeTheFirstOne() {
        Boot({{"open", Result(Snapshot({Message(1, "assistant", "Hello")}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(0)), TIMEOUT_MS);
        QVERIFY(!PinnedShown());
        // A prompt that comes while the answer is shown is in view at the end.
        Publish(
            ONE + ".items",
            {{"rev", 2}, {"items", QJsonArray{Message(2, "user", "Next")}}});
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(1)), TIMEOUT_MS);
        QVERIFY(!PinnedShown());
    }

    // The runtime of the reader is one line above an empty panel, whatever
    // the state: what the line says, and the two ways out, which are the
    // settings of the plugin and the terminal. The question, the download and
    // Cancel are on the settings page, not here.
    void EachRuntimeIsOneLineAboveAnEmptyPanel() {
        Boot({{"open", Result(Snapshot({}, "idle", "consent"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        // The chat has the session and its snapshot before the event comes.
        Open();
        // The list has the keyboard, as when the person is in it.
        QQuickItem* view = ListViewOf("list");
        QVERIFY(view != nullptr);
        view->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(view->hasActiveFocus(), TIMEOUT_MS);
        struct Case {
            QJsonObject Runtime;
            QString Text;
        };
        const QList<Case> cases{
            {{{"state", "consent"}, {"downloadBytes", 52428800}},
             "Chat needs the Claude ACP adapter."},
            {{{"state", "declined"}},
             "Chat is off: the Claude ACP adapter is not downloaded."},
            {{{"state", "installing"}, {"adapterVersion", "1.2.3"}},
             "Downloading Claude ACP adapter 1.2.3…"},
            {{{"state", "failed"}, {"problem", "sha256 mismatch"}},
             "Chat could not start: sha256 mismatch"}};
        for (const Case& one : cases) {
            const QString state = one.Runtime.value("state").toString();
            Publish("runtime", one.Runtime);
            QTRY_COMPARE_WITH_TIMEOUT(Line(), one.Text, TIMEOUT_MS);
            QCOMPARE(In("chatLinePrimary")->property("text").toString(),
                     QString("Open Settings"));
            QCOMPARE(In("chatLineAnswer")->property("text").toString(),
                     QString("Answer in terminal"));
            QTRY_VERIFY_WITH_TIMEOUT(LineButtonsApart(), TIMEOUT_MS);
            // Empty below the line: no input, no feed, no card.
            QVERIFY(!Shown(In("chatInput")));
            QVERIFY(!Shown(Feed()));
            QVERIFY(Panel()
                        ->findChildren<QQuickItem*>(
                            QRegularExpression(QStringLiteral("^chatAdapter")))
                        .isEmpty());
            QVERIFY(In("chatRuntimeLine")->height() * 4 < Panel()->height());
            // Not modal, and the keyboard did not move to the panel.
            QVERIFY(!Panel()->hasActiveFocus());
            QVERIFY(view->hasActiveFocus());
            QVERIFY(testing::SaveSnapshot(Window(), qPrintable(state)));
        }
        // The panel has no answer to the question: no call of setup.
        Barrier();
        QVERIFY(Calls("setup").isEmpty());
    }

    void TheInstallLineShowsTheShareOnceTheSizeIsKnown_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    // The share of the download: none before `downloadBytes`, the same text as
    // the settings page gives for the same bytes (AdapterDownload.js), the
    // digits of one width. Pictures: ROOST_TEST_SNAPSHOTS.
    void TheInstallLineShowsTheShareOnceTheSizeIsKnown() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
            QVERIFY(QDir().mkpath(Dir_->filePath("config")));
            QFile file(Dir_->filePath("config/settings.json"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QJsonDocument(QJsonObject{{"theme", "test"}}).toJson());
            file.close();
        }
        Boot({{"open", Result(Snapshot({}, "idle", "installing"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        const QString head = "Downloading Claude ACP adapter 1.2.3…";
        Publish("runtime",
                {{"state", "installing"}, {"adapterVersion", "1.2.3"}});
        QTRY_COMPARE_WITH_TIMEOUT(Line(), head, TIMEOUT_MS);
        // The size is not known: no share, though bytes came.
        Publish("runtime", {{"state", "installing"},
                            {"adapterVersion", "1.2.3"},
                            {"receivedBytes", 100}});
        Barrier();
        QCOMPARE(Line(), head);
        // The same bytes as the settings page test: 420 of 1000 is 42%.
        Publish("runtime", {{"state", "installing"},
                            {"adapterVersion", "1.2.3"},
                            {"downloadBytes", 1000},
                            {"receivedBytes", 420}});
        QTRY_COMPARE_WITH_TIMEOUT(Line(), head + " 42%", TIMEOUT_MS);
        const QFont font =
            qvariant_cast<QFont>(In("chatRuntimeText")->property("font"));
        QCOMPARE(font.featureValue(QFont::Tag("tnum")), 1U);
        QVERIFY(testing::SaveSnapshot(Window(), dark ? "dark" : "light"));
        Publish("runtime", {{"state", "installing"},
                            {"adapterVersion", "1.2.3"},
                            {"downloadBytes", 1000},
                            {"receivedBytes", 800}});
        QTRY_COMPARE_WITH_TIMEOUT(Line(), head + " 80%", TIMEOUT_MS);
    }

    // "Open Settings" is the command of the window with the plugin of the
    // panel, as Main.qml registers it; the panel asks nothing of the backend.
    void OpenSettingsRunsTheWindowCommandWithThePlugin() {
        Boot({{"open", Result(Snapshot({}, "idle", "consent"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QQmlComponent component(Engine_.get());
        component.setData(WINDOW_SETTINGS, QUrl());
        std::unique_ptr<QObject> window(component.create());
        QVERIFY2(window != nullptr, qPrintable(component.errorString()));
        QVariant added;
        QVERIFY(QMetaObject::invokeMethod(window.get(), "add",
                                          Q_RETURN_ARG(QVariant, added)));
        QVERIFY(added.toBool());
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Line(),
                                  QString("Chat needs the Claude ACP "
                                          "adapter."),
                                  TIMEOUT_MS);
        Click(In("chatLinePrimary"));
        QTRY_COMPARE_WITH_TIMEOUT(window->property("runs").toInt(), 1,
                                  TIMEOUT_MS);
        QCOMPARE(window->property("last").toString(),
                 QString(R"({"plugin":"chat"})"));
        Barrier();
        QVERIFY(Calls("setup").isEmpty());
    }

    // The line is one element whose text and action change, so the change of
    // the runtime under the keyboard does not take it away.
    void ARuntimeChangeKeepsTheKeyboardOnTheLine() {
        Boot({{"open", Result(Snapshot({}, "idle", "consent"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(
            Line(), QString("Chat needs the Claude ACP adapter."), TIMEOUT_MS);
        SlotByInstance("chat")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatLinePrimary")->hasActiveFocus(),
                                 TIMEOUT_MS);
        for (const char* state : {"installing", "failed"}) {
            Publish("runtime", {{"state", state}, {"problem", "x"}});
            QTRY_VERIFY_WITH_TIMEOUT(
                Line().startsWith(QString(state) == "failed" ? "Chat could not"
                                                             : "Downloading"),
                TIMEOUT_MS);
            QVERIFY(Shown(In("chatLinePrimary")));
            QVERIFY(In("chatLinePrimary")->hasActiveFocus());
        }
    }

    // The end of the reader's setup shows the feed. The keyboard goes to the
    // input only when it was in the panel.
    void ReadyDoesNotTakeTheKeyboardFromAnotherPanel() {
        Boot({{"open", Result(Snapshot({}, "idle", "installing"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* view = ListViewOf("list");
        QVERIFY(view != nullptr);
        view->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(view->hasActiveFocus(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Line().startsWith("Downloading"), TIMEOUT_MS);
        Publish("runtime", {{"state", "ready"}});
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatInput")), TIMEOUT_MS);
        QVERIFY(Line().isEmpty());
        // Settled: the move that the panel queues has run.
        Barrier();
        QVERIFY(view->hasActiveFocus());
        QVERIFY(!In("chatInput")->hasActiveFocus());
    }

    void ReadyMovesTheKeyboardFromTheLineToTheInput() {
        Boot({{"open", Result(Snapshot({}, "idle", "installing"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Line().startsWith("Downloading"), TIMEOUT_MS);
        SlotByInstance("chat")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatLinePrimary")->hasActiveFocus(),
                                 TIMEOUT_MS);
        Publish("runtime", {{"state", "ready"}});
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
    }

    void TabRightAfterTheLineAppearsIsNotTakenBack() {
        Boot({{"open", Result(Snapshot({}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        SlotByInstance("chat")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        // The runtime goes to the consent under the keyboard, and the panel's
        // move of the keyboard to the line is still queued when Tab comes.
        const QVariantMap consent{{"state", "consent"}};
        QVERIFY(QMetaObject::invokeMethod(Model(), "applyRuntime",
                                          Q_ARG(QVariantMap, consent)));
        SlotByInstance("chat")->forceActiveFocus();
        QVERIFY(In("chatLinePrimary")->hasActiveFocus());
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatLineAnswer")->hasActiveFocus(),
                                 TIMEOUT_MS);
        // The queued move does not take the keyboard back.
        Barrier();
        QVERIFY(In("chatLineAnswer")->hasActiveFocus());
    }

    // The move of the keyboard that the runtime change queued must not take it
    // from a popup of the panel that opened in the same turn (#841).
    void ARuntimeChangeQueuedBeforeAPopupOpensDoesNotTakeTheKeyboardFromIt() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (assistant = AssistantText("Message number 1")) != nullptr &&
                Shown(assistant),
            TIMEOUT_MS);
        SlotByInstance("chat")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QObject* menu = assistant->findChild<QObject*>("chatRowMenu");
        QVERIFY(menu != nullptr);
        // No turn of the loop between the two: the queued move runs after the
        // popup has opened.
        const QVariantMap consent{{"state", "consent"}};
        QVERIFY(QMetaObject::invokeMethod(Model(), "applyRuntime",
                                          Q_ARG(QVariantMap, consent)));
        QVERIFY(QMetaObject::invokeMethod(menu, "popup"));
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("activeFocus").toBool(),
                                 TIMEOUT_MS);
        Barrier();
        QVERIFY(menu->property("activeFocus").toBool());
    }

    // "Answer in terminal" is on every line, not only on the refusals: with
    // the chat in the slot of the terminal, it is the only way to the terminal
    // until the reader is ready.
    void AnswerInTerminalIsOnEveryRuntimeLine() {
        Boot({{"open", Result(Snapshot({}, "idle", "consent"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        // A chat alone would give its place to the terminal.
        AddTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QSignalSpy activated(PanelByInstance("list"), SIGNAL(activated()));
        QTRY_VERIFY_WITH_TIMEOUT(Line().startsWith("Chat needs"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(LineButtonsApart(), TIMEOUT_MS);
        Click(In("chatLineAnswer"));
        QTRY_COMPARE_WITH_TIMEOUT(activated.count(), 1, TIMEOUT_MS);
        Publish("runtime",
                {{"state", "installing"}, {"adapterVersion", "1.2.3"}});
        QTRY_VERIFY_WITH_TIMEOUT(Line().startsWith("Downloading"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(LineButtonsApart(), TIMEOUT_MS);
        Click(In("chatLineAnswer"));
        QTRY_COMPARE_WITH_TIMEOUT(activated.count(), 2, TIMEOUT_MS);
        QCOMPARE(SelectedOf("list"), ONE);
    }

    // An open that the backend refuses is the only line with Retry: it closes
    // and opens again. The settings of the plugin cannot help it.
    void AnOpenThatFailsShowsRetryInTheLine() {
        Boot({{"open", Failure("no such session")}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Select(ONE);
        QTRY_COMPARE_WITH_TIMEOUT(
            Line(), QString("Chat could not start: no such session"),
            TIMEOUT_MS);
        QVERIFY(!Shown(In("chatInput")));
        QCOMPARE(In("chatLinePrimary")->property("text").toString(),
                 QString("Retry"));
        QTRY_VERIFY_WITH_TIMEOUT(LineButtonsApart(), TIMEOUT_MS);
        QCOMPARE(Verbs(), (QStringList{"open"}));
        Click(In("chatLinePrimary"));
        // The count of opens does not grow: close, then open.
        QTRY_COMPARE_WITH_TIMEOUT(
            Verbs(), (QStringList{"open", "close", "open"}), TIMEOUT_MS);
        QCOMPARE(Calls("close").first().value("args").toObject(),
                 (QJsonObject{{"session", ONE}}));
    }

    void SendGoesToTheBackendAndClearsTheInput() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* input = In("chatInput");
        QVERIFY(!Enabled("chatSend"));
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        Type("hello");
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text").toString(),
                                  QString("hello"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        Click(In("chatSend"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        QCOMPARE(Calls("send").first().value("args").toObject(),
                 (QJsonObject{{"session", ONE}, {"text", "hello"}}));
        QTRY_VERIFY_WITH_TIMEOUT(input->property("text").toString().isEmpty(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Enabled("chatSend"), TIMEOUT_MS);

        // Enter sends too; Shift+Enter is a new line.
        Type("a");
        QTest::keyClick(Window(), Qt::Key_Return, Qt::ShiftModifier);
        Type("b");
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text").toString(),
                                  QString("a\nb"), TIMEOUT_MS);
        QCOMPARE(Calls("send").size(), 1);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 2, TIMEOUT_MS);
        QCOMPARE(Calls("send").last().value("args").toObject().value("text"),
                 QJsonValue("a\nb"));
    }

    // The text typed for a session stays with it: another session has its
    // own, an empty one without a draft, and a send clears only its own.
    void EachSessionKeepsItsOwnDraft() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open(ONE);
        QQuickItem* input = In("chatInput");
        QVERIFY(input != nullptr);
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        Type("alpha");
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("alpha"), TIMEOUT_MS);

        Open(TWO);
        QTRY_VERIFY_WITH_TIMEOUT(InputText().isEmpty(), TIMEOUT_MS);
        input = In("chatInput");
        QVERIFY(input != nullptr);
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        Type("beta");
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("beta"), TIMEOUT_MS);

        Open(ONE);
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("alpha"), TIMEOUT_MS);
        Open(TWO);
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("beta"), TIMEOUT_MS);

        Open(ONE);
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("alpha"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        Click(In("chatSend"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        QCOMPARE(Calls("send").first().value("args").toObject(),
                 (QJsonObject{{"session", ONE}, {"text", "alpha"}}));
        QTRY_VERIFY_WITH_TIMEOUT(InputText().isEmpty(), TIMEOUT_MS);

        Open(TWO);
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("beta"), TIMEOUT_MS);
        Open(ONE);
        QTRY_VERIFY_WITH_TIMEOUT(InputText().isEmpty(), TIMEOUT_MS);
    }

    // The answer of a send that comes after the person left the session (or
    // came back to it) takes the sent text out of the draft or the field.
    void ASendAnsweredAfterTheSwitchClearsItsOwnDraft() {
        const QString gate = Dir_->filePath("release-draft-send");
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", QJsonObject{{"result", QJsonValue()},
                                   {"holdUntilFile", gate}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open(ONE);
        QQuickItem* input = In("chatInput");
        if (input == nullptr) {
            return;
        }
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        Type("alpha");
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("alpha"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        Click(In("chatSend"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);

        // Away and back before the answer: the draft is back in the field.
        Select(TWO);
        QTRY_VERIFY_WITH_TIMEOUT(InputText().isEmpty(), TIMEOUT_MS);
        Select(ONE);
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("alpha"), TIMEOUT_MS);
        // Away again, and the answer comes while another session is shown.
        Select(TWO);
        QTRY_VERIFY_WITH_TIMEOUT(InputText().isEmpty(), TIMEOUT_MS);
        QFile release(gate);
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        Open(ONE);
        QTRY_VERIFY_WITH_TIMEOUT(InputText().isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Enabled("chatSend"), TIMEOUT_MS);
        QCOMPARE(Calls("send").size(), 1);
    }

    // The answer comes while the session is shown again (new chat model): the
    // field is cleared, so that the next Enter sends nothing a second time.
    void ASendAnsweredAfterTheReturnClearsTheField() {
        const QString gate = Dir_->filePath("release-return-send");
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", QJsonObject{{"result", QJsonValue()},
                                   {"holdUntilFile", gate}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open(ONE);
        QQuickItem* input = In("chatInput");
        if (input == nullptr) {
            return;
        }
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        Type("alpha");
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("alpha"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        Click(In("chatSend"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        Select(TWO);
        QTRY_VERIFY_WITH_TIMEOUT(InputText().isEmpty(), TIMEOUT_MS);
        Select(ONE);
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("alpha"), TIMEOUT_MS);
        QFile release(gate);
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_VERIFY_WITH_TIMEOUT(InputText().isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Enabled("chatSend"), TIMEOUT_MS);
        QCOMPARE(Calls("send").size(), 1);
    }

    // "Not sent: " is put before an error, but not before one that cannot
    // tell whether the message went.
    void ASendThatFailsKeepsTheTextAndSaysWhy_data() {
        QTest::addColumn<QJsonObject>("failure");
        QTest::addColumn<QString>("shown");
        QTest::newRow("not sent")
            << Failure("nothing to send to") << "Not sent: nothing to send to";
        const QString maybe =
            "May not have been sent: Claude asks a question in the terminal. "
            "Check there before you send it again.";
        QTest::newRow("unconfirmed")
            << QJsonObject{{"error",
                            QJsonObject{
                                {"code", -32603},
                                {"message", maybe},
                                {"data", QJsonObject{{"unconfirmed", true}}}}}}
            << maybe;
    }

    void ASendThatFailsKeepsTheTextAndSaysWhy() {
        QFETCH(QJsonObject, failure);
        QFETCH(QString, shown);
        const testing::Announcements announcements;
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", failure}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        Type("hi");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatActionError")), TIMEOUT_MS);
        QCOMPARE(In("chatActionError")->property("text").toString(), shown);
        QTRY_VERIFY_WITH_TIMEOUT(announcements.Texts().contains(shown),
                                 TIMEOUT_MS);
        QCOMPARE(In("chatInput")->property("text").toString(), QString("hi"));
    }

    void APastedImageIsAThumbnailAndGoesWithTheSend() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QImage red(16, 8, QImage::Format_RGB32);
        red.fill(Qt::red);
        QGuiApplication::clipboard()->setImage(red);
        QVERIFY(Thumbnails().isEmpty());
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        QVERIFY(Shown(Thumbnails().first()));
        QVERIFY(In("chatInput")->property("text").toString().isEmpty());
        QVERIFY(!Shown(In("chatActionError")));
        Type("look");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        Click(In("chatSend"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        const QJsonObject args = Calls("send").first().value("args").toObject();
        QCOMPARE(args.value("text").toString(), QString("look"));
        const QJsonArray images = args.value("images").toArray();
        QCOMPARE(images.size(), 1);
        QCOMPARE(images.at(0).toObject().value("mime").toString(),
                 QString("image/png"));
        const QImage sent = QImage::fromData(QByteArray::fromBase64(
            images.at(0).toObject().value("data").toString().toLatin1()));
        QCOMPARE(sent.size(), red.size());
        QCOMPARE(sent.pixelColor(3, 3), QColor(Qt::red));
        // Sent: the thumbnail goes with the text.
        QTRY_VERIFY_WITH_TIMEOUT(Thumbnails().isEmpty(), TIMEOUT_MS);
    }

    // The picture alone is a message: Send is on, and `text` is not in the
    // call. With nothing in the field and no picture it stays off.
    void APictureWithNoTextIsAMessage() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(!Enabled("chatSend"));
        QImage green(8, 8, QImage::Format_RGB32);
        green.fill(Qt::green);
        QGuiApplication::clipboard()->setImage(green);
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        Click(In("chatSend"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        const QJsonObject args = Calls("send").first().value("args").toObject();
        QVERIFY(!args.contains("text"));
        QCOMPARE(args.value("images").toArray().size(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(Thumbnails().isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Enabled("chatSend"), TIMEOUT_MS);
    }

    // A user item with the path of its picture shows it in the feed; one with
    // no path shows the text.
    void TheFeedShowsThePictureOfAUserMessage() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("a b#.png");
        QImage red(40, 20, QImage::Format_RGB32);
        red.fill(Qt::red);
        QVERIFY(red.save(path, "PNG"));
        QJsonObject withPath = Message(0, "user", "[image]");
        withPath.insert("imagePath", path);
        Boot({{"open", Result(Snapshot(
                           QJsonArray{withPath, Message(1, "user", "[image]"),
                                      Message(2, "assistant", "ok")},
                           "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 3, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatRowImage").size(), 2,
                                  TIMEOUT_MS);
        const auto visible = [this](const char* name) {
            QList<QQuickItem*> found;
            for (QQuickItem* item : ItemsNamed(name)) {
                if (item->isVisible()) {
                    found.append(item);
                }
            }
            return found;
        };
        QCOMPARE(visible("chatRowImage").size(), 1);
        QQuickItem* shown = visible("chatRowImage").first();
        // Image.Ready; the 2:1 file fills the picture box, which is its size.
        QTRY_COMPARE_WITH_TIMEOUT(shown->property("status").toInt(), 1,
                                  TIMEOUT_MS);
        QCOMPARE(shown->width(), 40.0);
        QCOMPARE(shown->height(), 20.0);
        QCOMPARE(shown->property("paintedWidth").toDouble(), shown->width());
        QCOMPARE(shown->property("paintedHeight").toDouble(), shown->height());
        QVERIFY(Shown(shown));
        // The row with no path keeps its text; the one with a path has none.
        QStringList texts;
        for (QQuickItem* text : visible("chatRowText")) {
            texts.append(text->property("text").toString());
        }
        QCOMPARE(texts.count("[image]"), 1);
    }

    // The picture of a message has a 1 px frame of the border of a control, and
    // a click on it opens the file (the signal; the viewer is off in a test).
    void ThePictureOfAMessageIsFramedAndAClickOpensIt() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("shot.png");
        QImage white(40, 20, QImage::Format_RGB32);
        white.fill(Qt::white);
        QVERIFY(white.save(path, "PNG"));
        QJsonObject withPath = Message(0, "user", "[image]");
        withPath.insert("imagePath", path);
        Boot({{"open", Result(Snapshot(
                           QJsonArray{withPath, Message(1, "assistant", "ok")},
                           "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Panel()->setProperty("openExternally", false);
        QSignalSpy opened(Panel(), SIGNAL(imageOpened(QUrl)));
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 2, TIMEOUT_MS);
        QQuickItem* frame = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (QQuickItem* item : ItemsNamed("chatRowImageFrame")) {
                    if (item->isVisible()) {
                        frame = item;
                    }
                }
                return frame != nullptr;
            }(),
            TIMEOUT_MS);
        if (frame == nullptr) {
            return;
        }
        QObject* border = frame->property("border").value<QObject*>();
        QVERIFY(border != nullptr);
        QCOMPARE(border->property("width").toInt(), 1);
        QCOMPARE(border->property("color").value<QColor>(),
                 Theme()->property("controlBorder").value<QColor>());
        QQuickItem* picture = nullptr;
        for (QQuickItem* item : ItemsNamed("chatRowImage")) {
            if (item->isVisible()) {
                picture = item;
            }
        }
        QVERIFY(picture != nullptr);
        QCOMPARE(frame->width(), picture->width());
        QCOMPARE(frame->height(), picture->height());
        QCOMPARE(frame->mapToScene(QPointF(0, 0)),
                 picture->mapToScene(QPointF(0, 0)));
        // One node for the assistive technology: the button, named by what it
        // does.
        QAccessibleInterface* button =
            QAccessible::queryAccessibleInterface(frame);
        QVERIFY(button != nullptr);
        QCOMPARE(button->text(QAccessible::Name), QStringLiteral("Open image"));
        QCOMPARE(button->role(), QAccessible::Button);
        QAccessibleInterface* image =
            QAccessible::queryAccessibleInterface(picture);
        QVERIFY(image == nullptr || image->state().invisible ||
                image->text(QAccessible::Name).isEmpty());
        QVERIFY(opened.isEmpty());
        Click(frame);
        QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, TIMEOUT_MS);
        QCOMPARE(opened.first().first().toUrl(), QUrl::fromLocalFile(path));
    }

    // The preview of a pasted picture over the input has the same frame.
    void ThePastedPreviewIsFramed() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QImage white(40, 20, QImage::Format_RGB32);
        white.fill(Qt::white);
        QGuiApplication::clipboard()->setImage(white);
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        QQuickItem* thumb = Thumbnails().first();
        QQuickItem* frame = thumb->findChild<QQuickItem*>("chatImageFrame");
        QQuickItem* picture = thumb->findChild<QQuickItem*>("chatImagePicture");
        QVERIFY(frame != nullptr && picture != nullptr);
        QObject* border = frame->property("border").value<QObject*>();
        QVERIFY(border != nullptr);
        QCOMPARE(border->property("width").toInt(), 1);
        QCOMPARE(border->property("color").value<QColor>(),
                 Theme()->property("controlBorder").value<QColor>());
        QTRY_COMPARE_WITH_TIMEOUT(frame->width(), picture->width(), TIMEOUT_MS);
        QCOMPARE(frame->height(), picture->height());
        QCOMPARE(frame->mapToScene(QPointF(0, 0)),
                 picture->mapToScene(QPointF(0, 0)));
    }

    // A picture wider than 2:1 is drawn lower than a box: the frame is the
    // size of what is drawn, not of the box, and the remove button sits on
    // its top right corner.
    void TheFrameOfAWidePreviewFollowsTheDrawnPicture() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QImage wide(1600, 300, QImage::Format_RGB32);
        wide.fill(Qt::white);
        QGuiApplication::clipboard()->setImage(wide);
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        QQuickItem* thumb = Thumbnails().first();
        QQuickItem* frame = thumb->findChild<QQuickItem*>("chatImageFrame");
        QQuickItem* picture = thumb->findChild<QQuickItem*>("chatImagePicture");
        QQuickItem* remove = thumb->findChild<QQuickItem*>("chatImageRemove");
        if (frame == nullptr || picture == nullptr || remove == nullptr) {
            QFAIL("the preview has no frame, picture or remove button");
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(picture->property("status").toInt() == 1,
                                 TIMEOUT_MS);
        const double paintedWidth =
            picture->property("paintedWidth").toDouble();
        const double paintedHeight =
            picture->property("paintedHeight").toDouble();
        QTRY_COMPARE_WITH_TIMEOUT(frame->width(), paintedWidth, TIMEOUT_MS);
        QCOMPARE(frame->height(), paintedHeight);
        QVERIFY(paintedHeight <
                picture->property("sourceSize").toSize().height());
        QCOMPARE(frame->mapToScene(QPointF(0, 0)),
                 picture->mapToScene(QPointF(0, 0)));
        // The button is on the right edge and the top edge of the picture, half
        // over it.
        const QPointF corner = frame->mapToScene(QPointF(frame->width(), 0));
        const QPointF centre = remove->mapToScene(
            QPointF(remove->width() / 2, remove->height() / 2));
        QCOMPARE(centre.x(), corner.x());
        QCOMPARE(centre.y(), corner.y());
        QCOMPARE(thumb->height(), paintedHeight + remove->height() / 2);
    }

    // The picture of a message shows the mouse over it (a ring of the hover
    // colour) and says what a click does.
    void ThePictureOfAMessageReactsToTheMouse() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("shot.png");
        QImage white(400, 200, QImage::Format_RGB32);
        white.fill(Qt::white);
        QPainter(&white).fillRect(QRect(40, 40, 160, 40), QColor("#3d78d8"));
        QVERIFY(white.save(path, "PNG"));
        QJsonObject withPath = Message(2, "user", "[image]");
        withPath.insert("imagePath", path);
        Boot({{"open", Result(Snapshot(
                           QJsonArray{Message(0, "user", "Look at this."),
                                      Message(1, "assistant", "Sure."),
                                      withPath, Message(3, "assistant", "ok")},
                           "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* frame = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (QQuickItem* item : ItemsNamed("chatRowImageFrame")) {
                    if (item->isVisible()) {
                        frame = item;
                    }
                }
                return frame != nullptr;
            }(),
            TIMEOUT_MS);
        if (frame == nullptr) {
            return;
        }
        QQuickItem* ring = frame->findChild<QQuickItem*>("chatRowImageHover");
        if (ring == nullptr) {
            QFAIL("the frame has no hover ring");
            return;
        }
        QVERIFY(!ring->isVisible());
        const QPoint inside =
            frame->mapToScene(QPointF(frame->width() / 2, frame->height() / 2))
                .toPoint();
        QTest::mouseMove(Window(), inside + QPoint(-3, 0));
        QTest::mouseMove(Window(), inside);
        QTRY_VERIFY_WITH_TIMEOUT(ring->isVisible(), TIMEOUT_MS);
        QObject* border = ring->property("border").value<QObject*>();
        QVERIFY(border != nullptr);
        QCOMPARE(border->property("color").value<QColor>(),
                 Theme()->property("hoverBackground").value<QColor>());
        QObject* line = frame->property("border").value<QObject*>();
        QTRY_COMPARE_WITH_TIMEOUT(line->property("color").value<QColor>(),
                                  Theme()->property("text").value<QColor>(),
                                  TIMEOUT_MS);
        QQmlProperty tip(frame, "ToolTip.visible", qmlContext(frame));
        QQmlProperty tipText(frame, "ToolTip.text", qmlContext(frame));
        QVERIFY(tip.isValid() && tipText.isValid());
        QTRY_VERIFY_WITH_TIMEOUT(tip.read().toBool(), TIMEOUT_MS);
        QCOMPARE(tipText.read().toString(), QStringLiteral("Open image"));
        QVERIFY(SaveCapture("hover"));
        QTest::mouseMove(Window(), QPoint(2, 2));
        QTRY_VERIFY_WITH_TIMEOUT(!ring->isVisible(), TIMEOUT_MS);
    }

    void FramedPicturesAreDrawnInTheLightAndTheDarkTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    // For a person to look at: a small and a large picture in the feed and a
    // preview over the input (ROOST_TEST_SNAPSHOTS names the directory).
    void FramedPicturesAreDrawnInTheLightAndTheDarkTheme() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            QVERIFY(QDir().mkpath(Dir_->filePath("config")));
            QFile file(Dir_->filePath("config/settings.json"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QJsonDocument(QJsonObject{{"theme", "test"}}).toJson());
            file.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        // A white page with a few blocks of colour: no text, no prompt.
        const auto make = [&](const QString& name, int w, int h) {
            QImage image(w, h, QImage::Format_RGB32);
            image.fill(Qt::white);
            QPainter painter(&image);
            painter.fillRect(QRect(w / 10, h / 10, w / 3, h / 8),
                             QColor("#3d78d8"));
            painter.fillRect(QRect(w / 10, h / 3, w * 4 / 5, h / 6),
                             QColor("#e6edf3"));
            painter.fillRect(QRect(w / 10, h / 2 + h / 8, w / 2, h / 6),
                             QColor("#6fcf8a"));
            painter.end();
            const QString path = Dir_->filePath(name);
            if (!image.save(path, "PNG")) {
                return QString();
            }
            return path;
        };
        const QString small = make("small.png", 120, 60);
        const QString large = make("large.png", 1600, 1200);
        QVERIFY(!small.isEmpty() && !large.isEmpty());
        QJsonObject a = Message(0, "user", "[image]");
        a.insert("imagePath", small);
        QJsonObject b = Message(2, "user", "[image]");
        b.insert("imagePath", large);
        Boot(
            {{"open", Result(Snapshot(
                          QJsonArray{a, Message(1, "assistant", "Both are in."),
                                     b, Message(3, "assistant", "ok")},
                          "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        Window()->resize(900, 900);
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 4, TIMEOUT_MS);
        In("chatInput")->forceActiveFocus();
        QImage white(400, 200, QImage::Format_RGB32);
        white.fill(Qt::white);
        QGuiApplication::clipboard()->setImage(white);
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                int ready = 0;
                for (QQuickItem* item : ItemsNamed("chatRowImage")) {
                    ready += item->isVisible() &&
                             item->property("status").toInt() == 1;
                }
                return ready == 2;
            }(),
            TIMEOUT_MS);
        QQuickItem* preview =
            Thumbnails().first()->findChild<QQuickItem*>("chatImagePicture");
        if (preview == nullptr) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(preview->property("status").toInt() == 1,
                                 TIMEOUT_MS);
        QVERIFY(SaveCapture(dark ? "framed-dark" : "framed-light"));
    }

    void FramedPicturesAreDrawnNarrowInALargeFontAndWide_data() {
        QTest::addColumn<int>("width");
        QTest::addColumn<double>("font");
        QTest::addColumn<int>("pasteWidth");
        QTest::newRow("narrow") << 610 << 13.0 << 400;
        QTest::newRow("large-font") << 1040 << 26.0 << 400;
        QTest::newRow("wide-preview") << 900 << 13.0 << 1600;
    }

    // For a person to look at: the same feed in a narrow panel, in a large
    // font (the picture is bounded by 14 rows) and with a preview wider than
    // 2:1.
    void FramedPicturesAreDrawnNarrowInALargeFontAndWide() {
        QFETCH(int, width);
        QFETCH(double, font);
        QFETCH(int, pasteWidth);
        QVERIFY(WriteSettings({{"uiFontSize", font}}));
        const auto make = [&](const QString& name, int w, int h) {
            QImage image(w, h, QImage::Format_RGB32);
            image.fill(Qt::white);
            QPainter painter(&image);
            painter.fillRect(QRect(w / 10, h / 10, w / 3, h / 8),
                             QColor("#3d78d8"));
            painter.fillRect(QRect(w / 10, h / 3, w * 4 / 5, h / 6),
                             QColor("#e6edf3"));
            painter.end();
            const QString path = Dir_->filePath(name);
            return image.save(path, "PNG") ? path : QString();
        };
        const QString large = make("large.png", 1600, 1200);
        QVERIFY(!large.isEmpty());
        QJsonObject a = Message(0, "user", "[image]");
        a.insert("imagePath", large);
        Boot({{"open", Result(Snapshot(
                           QJsonArray{a, Message(1, "assistant", "Got it.")},
                           "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        Window()->resize(width, 900);
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 2, TIMEOUT_MS);
        In("chatInput")->forceActiveFocus();
        QImage pasted(pasteWidth, pasteWidth == 1600 ? 300 : 200,
                      QImage::Format_RGB32);
        pasted.fill(Qt::white);
        QGuiApplication::clipboard()->setImage(pasted);
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                int ready = 0;
                for (QQuickItem* item : ItemsNamed("chatRowImage")) {
                    ready += item->isVisible() &&
                             item->property("status").toInt() == 1;
                }
                return ready == 1;
            }(),
            TIMEOUT_MS);
        QQuickItem* preview =
            Thumbnails().first()->findChild<QQuickItem*>("chatImagePicture");
        if (preview == nullptr) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(preview->property("status").toInt() == 1,
                                 TIMEOUT_MS);
        // Nothing of the feed is cut at the right edge of the panel.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (QQuickItem* item : ItemsNamed("chatRowImageFrame")) {
                    if (item->isVisible() &&
                        item->mapToItem(Panel(), QPointF(item->width(), 0))
                                .x() > Panel()->width()) {
                        return false;
                    }
                }
                return true;
            }(),
            TIMEOUT_MS);
        QVERIFY(SaveCapture(QTest::currentDataTag()));
    }

    // The picture of a sent message fills its bubble: the bubble is as big
    // as the picture, scaled down to the column (the aspect kept), and no
    // `[image]` text shows next to a picture that is there.
    void TheBubbleOfAPictureFollowsThePicture() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage small(40, 20, QImage::Format_RGB32);
        small.fill(Qt::red);
        QVERIFY(small.save(dir.filePath("small.png"), "PNG"));
        QImage big(3000, 1500, QImage::Format_RGB32);
        big.fill(Qt::blue);
        QVERIFY(big.save(dir.filePath("big.png"), "PNG"));
        QJsonObject one = Message(0, "user", "[image]");
        one.insert("imagePath", dir.filePath("small.png"));
        QJsonObject two = Message(1, "user", "[image]");
        two.insert("imagePath", dir.filePath("big.png"));
        // A file that is not a picture: the text is its placeholder.
        QJsonObject broken = Message(2, "user", "[image]");
        broken.insert("imagePath", dir.filePath("none.png"));
        Boot(
            {{"open", Result(Snapshot(QJsonArray{one, two, broken}, "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        // The row of the missing file warns, for sure, once.
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression("Cannot open: .*none\\.png"));
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 3, TIMEOUT_MS);
        const auto bubbleOf = [](QQuickItem* picture) {
            for (QQuickItem* up = picture->parentItem(); up != nullptr;
                 up = up->parentItem()) {
                if (up->objectName() == "chatRequestBubble") {
                    return up;
                }
            }
            return static_cast<QQuickItem*>(nullptr);
        };
        QQuickItem* smallBubble = nullptr;
        QQuickItem* bigBubble = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (QQuickItem* picture : ItemsNamed("chatRowImage")) {
                    if (picture->property("status").toInt() != 1) {
                        continue;
                    }
                    (picture->property("implicitWidth").toDouble() == 40
                         ? smallBubble
                         : bigBubble) = bubbleOf(picture);
                }
                return smallBubble != nullptr && bigBubble != nullptr;
            }(),
            TIMEOUT_MS);
        // QVERIFY does not tell the analyzer that the pointers are set.
        if (smallBubble == nullptr || bigBubble == nullptr) {
            QFAIL("The pictures are not found");
        }
        // The small one at its own size, with no room round it.
        QCOMPARE(smallBubble->width(), 40.0);
        QCOMPARE(smallBubble->height(), 20.0);
        // The big one is scaled to the column, 2:1 as the file.
        const qreal most = smallBubble->property("most").toDouble();
        QTRY_COMPARE_WITH_TIMEOUT(bigBubble->width(), most, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(bigBubble->height(), most / 2, TIMEOUT_MS);
        // A picture that is there is not also a text; one that is not gets
        // its text.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                int texts = 0;
                for (QQuickItem* text : ItemsNamed("chatRowText")) {
                    texts += text->isVisible() &&
                             text->property("text").toString() == "[image]";
                }
                return texts == 1;
            }(),
            TIMEOUT_MS);
    }

    // A picture bigger than it is shown is decoded at the size it is shown
    // (not kept whole), and a square one is capped in height with the aspect
    // kept; the real 16-pixel picture of a typed message stays as it is.
    void ABigPictureIsDecodedAtTheSizeItIsShown() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage big(4000, 4000, QImage::Format_RGB32);
        big.fill(Qt::blue);
        QVERIFY(big.save(dir.filePath("big.png"), "PNG"));
        QFile real(dir.filePath("real.png"));
        QVERIFY(real.open(QIODevice::WriteOnly));
        // The picture of the real record typed_image_real.jsonl.
        QFile record(QStringLiteral(FIXTURES_DIR) +
                     "/claude_acp/typed_image_real.jsonl");
        QVERIFY(record.open(QIODevice::ReadOnly));
        const QByteArray data = QJsonDocument::fromJson(record.readLine())
                                    .object()
                                    .value("message")
                                    .toObject()
                                    .value("content")
                                    .toArray()
                                    .at(1)
                                    .toObject()
                                    .value("source")
                                    .toObject()
                                    .value("data")
                                    .toString()
                                    .toLatin1();
        real.write(QByteArray::fromBase64(data));
        real.close();
        QJsonObject one = Message(0, "user", "[image]");
        one.insert("imagePath", dir.filePath("big.png"));
        QJsonObject two = Message(1, "user", "[image]");
        two.insert("imagePath", dir.filePath("real.png"));
        Boot({{"open", Result(Snapshot(QJsonArray{one, two}, "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 2, TIMEOUT_MS);
        QQuickItem* bigPicture = nullptr;
        QQuickItem* smallPicture = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                bigPicture = smallPicture = nullptr;
                for (QQuickItem* picture : ItemsNamed("chatRowImage")) {
                    if (picture->property("status").toInt() != 1 ||
                        !picture->isVisible()) {
                        continue;
                    }
                    (picture->property("natural").toSizeF().width() == 16
                         ? smallPicture
                         : bigPicture) = picture;
                }
                return bigPicture != nullptr && smallPicture != nullptr;
            }(),
            TIMEOUT_MS);
        // QVERIFY does not tell the analyzer that the pointers are set.
        if (smallPicture == nullptr || bigPicture == nullptr) {
            QFAIL("The pictures are not found");
        }
        QCOMPARE(smallPicture->width(), 16.0);
        QCOMPARE(smallPicture->height(), 16.0);
        QCOMPARE(bigPicture->property("natural").toSizeF(), QSizeF(4000, 4000));
        QTRY_VERIFY_WITH_TIMEOUT(
            bigPicture->height() < 4000 && bigPicture->height() > 0 &&
                bigPicture->property("status").toInt() == 1,
            TIMEOUT_MS);
        QCOMPARE(bigPicture->width(), bigPicture->height());
        // Decoded at about the size it is shown (the device pixel ratio is 1
        // offscreen), not the 4000 pixels of the file.
        QTRY_VERIFY_WITH_TIMEOUT(
            bigPicture->property("implicitHeight").toDouble() <=
                bigPicture->height() + 1,
            TIMEOUT_MS);
    }

    // The marks of the pictures are taken off a text by the backend; a text
    // that is left empty is no bubble.
    void AUserMessageWithNoTextAndNoPictureTakesNoRoom() {
        Boot(
            {{"open", Result(Snapshot(QJsonArray{Message(0, "user", ""),
                                                 Message(1, "assistant", "ok")},
                                      "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 2, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!ItemsNamed("chatRequestBubble").isEmpty(),
                                 TIMEOUT_MS);
        for (QQuickItem* bubble : ItemsNamed("chatRequestBubble")) {
            QVERIFY(!bubble->isVisible());
            // The row has no height and nothing in it takes focus: the feed
            // moves by scrolling and by the tool pills (Tab), not by rows, so
            // there is no step on it.
            QCOMPARE(bubble->parentItem()->height(), 0.0);
            QVERIFY(!bubble->parentItem()->activeFocusOnTab());
        }
    }

    // The pasted pictures stand in the column of the input, and the button
    // that removes one is at its corner, not over its middle.
    void ThePastedPicturesAreInTheColumnAndTheButtonDoesNotHideThem() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        Window()->resize(1500, 900);
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QImage blue(400, 300, QImage::Format_RGB32);
        blue.fill(Qt::blue);
        QGuiApplication::clipboard()->setImage(blue);
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        QQuickItem* thumb = Thumbnails().first();
        QQuickItem* field = In("chatInputField");
        QQuickItem* remove = thumb->findChild<QQuickItem*>("chatImageRemove");
        QQuickItem* picture = thumb->findChild<QQuickItem*>("chatImagePicture");
        QVERIFY(field != nullptr && remove != nullptr && picture != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(thumb), TIMEOUT_MS);
        const auto sceneRect = [](QQuickItem* item) {
            return item->mapRectToScene(
                QRectF(0, 0, item->width(), item->height()));
        };
        // The layout has settled: the picture is read and the row sits just
        // over the input.
        QTRY_VERIFY_WITH_TIMEOUT(
            picture->property("status").toInt() == 1 &&
                qAbs(sceneRect(thumb).bottom() - sceneRect(field).top()) < 40,
            TIMEOUT_MS);
        const QRectF column = sceneRect(field);
        const QRectF at = sceneRect(thumb);
        QVERIFY2(at.left() >= column.left() - 0.5 &&
                     at.right() <= column.right() + 0.5,
                 qPrintable(
                     QStringLiteral("thumb %1 field %2")
                         .arg(QDebug::toString(at), QDebug::toString(column))));
        // The input is centered; the thumbnails start where its text starts.
        QVERIFY2(at.left() <= column.left() + 24, "not aligned with the input");
        const QRectF button = sceneRect(remove);
        const QRectF pic = sceneRect(picture);
        QVERIFY(!button.contains(pic.center()));
        // The button covers a corner of the picture at most, not a half.
        const QRectF covered = button.intersected(pic);
        QVERIFY(covered.width() * covered.height() <=
                pic.width() * pic.height() / 8);
        QVERIFY(pic.width() >= 48 && pic.height() >= 48);
    }

    void ThePicturesOfTheChatAreDrawnInTheLightAndTheDarkTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    // The input with a pasted picture, and a feed with a sent one, for a
    // person to look at (ROOST_TEST_SNAPSHOTS names the directory).
    void ThePicturesOfTheChatAreDrawnInTheLightAndTheDarkTheme() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            QVERIFY(QDir().mkpath(Dir_->filePath("config")));
            QFile file(Dir_->filePath("config/settings.json"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(R"({"theme": "test"})");
            file.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QImage wide(900, 420, QImage::Format_RGB32);
        QPainter painter(&wide);
        painter.fillRect(wide.rect(), QColor("#3a86c8"));
        painter.fillRect(QRect(0, 280, 900, 140), QColor("#2f9e6d"));
        painter.setBrush(QColor("#f2c14e"));
        painter.drawEllipse(QPoint(720, 110), 60, 60);
        painter.end();
        QVERIFY(wide.save(dir.filePath("wide.png"), "PNG"));
        QJsonObject picture = Message(1, "user", "[image]");
        picture.insert("imagePath", dir.filePath("wide.png"));
        Boot({{"open",
               Result(Snapshot(
                   QJsonArray{Message(0, "user", "Look at this"), picture,
                              Message(2, "assistant", "I see a landscape.")},
                   "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        Window()->resize(1500, 900);
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 3, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (QQuickItem* picture : ItemsNamed("chatRowImage")) {
                    if (picture->property("status").toInt() == 1) {
                        return true;
                    }
                }
                return false;
            }(),
            TIMEOUT_MS);
        QVERIFY(SaveCapture(
            QStringLiteral("feed-%1").arg(dark ? "dark" : "light")));
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QGuiApplication::clipboard()->setImage(wide);
        Paste();
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 2, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(Thumbnails().last()), TIMEOUT_MS);
        QVERIFY(SaveCapture(
            QStringLiteral("input-%1").arg(dark ? "dark" : "light")));
    }

    void AThumbnailIsRemovedByItsButton() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QImage blue(4, 4, QImage::Format_RGB32);
        blue.fill(Qt::blue);
        QGuiApplication::clipboard()->setImage(blue);
        Paste();
        Paste();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 2, TIMEOUT_MS);
        Click(Thumbnails().first()->findChild<QQuickItem*>("chatImageRemove"));
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        // The keyboard is in the input again.
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        Type("x");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        Click(In("chatSend"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        QCOMPARE(Calls("send")
                     .first()
                     .value("args")
                     .toObject()
                     .value("images")
                     .toArray()
                     .size(),
                 1);
    }

    void AnImageOverTheLimitIsNotAddedAndSaysWhy() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        // Noise does not compress: its PNG is about as big as its pixels.
        QImage noise(1500, 1500, QImage::Format_RGB32);
        quint32 state = 12345;
        for (int y = 0; y < noise.height(); ++y) {
            auto* line = reinterpret_cast<quint32*>(noise.scanLine(y));
            for (int x = 0; x < noise.width(); ++x) {
                state = state * 1664525U + 1013904223U;
                line[x] = state | 0xff000000U;
            }
        }
        QGuiApplication::clipboard()->setImage(noise);
        Paste();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatActionError")) &&
                                     In("chatActionError")
                                         ->property("text")
                                         .toString()
                                         .startsWith("Image not added: it is "),
                                 30000);
        QVERIFY(Thumbnails().isEmpty());
    }

    // The thumbnails that went are the ones to remove, whatever the field says
    // when the answer comes: a person who typed on during the send still sees
    // their text, and a picture pasted meanwhile stays for the next message.
    void OnlyTheSentThumbnailsGoWhateverTheTextBecame() {
        const QString gate = Dir_->filePath("release-send");
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", QJsonObject{{"result", QJsonValue()},
                                   {"holdUntilFile", gate}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QImage red(8, 8, QImage::Format_RGB32);
        red.fill(Qt::red);
        QGuiApplication::clipboard()->setImage(red);
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        Type("a");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        Click(In("chatSend"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        // The send is held: more text, and another picture.
        In("chatInput")->forceActiveFocus();
        Type("b");
        QImage blue(8, 8, QImage::Format_RGB32);
        blue.fill(Qt::blue);
        QGuiApplication::clipboard()->setImage(blue);
        Paste();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 2, TIMEOUT_MS);
        QFile release(gate);
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        QCOMPARE(In("chatInput")->property("text").toString(), QString("ab"));
    }

    // Edit > Paste of the window menu goes to pasteFromMenu of the field, which
    // is what Main.qml calls: a picture on the clipboard is a thumbnail, as
    // with the key.
    void ThePasteOfTheMenuTakesAPicture() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QImage green(8, 8, QImage::Format_RGB32);
        green.fill(Qt::green);
        QGuiApplication::clipboard()->setImage(green);
        QVERIFY(QMetaObject::invokeMethod(In("chatInput"), "pasteFromMenu"));
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        // Text on the clipboard is a text, as before.
        QGuiApplication::clipboard()->setText("words");
        QVERIFY(QMetaObject::invokeMethod(In("chatInput"), "pasteFromMenu"));
        QTRY_COMPARE_WITH_TIMEOUT(In("chatInput")->property("text").toString(),
                                  QString("words"), TIMEOUT_MS);
        QCOMPARE(Thumbnails().size(), 1);
    }

    // A picture over 2048 px on a side is made smaller before it is encoded:
    // a photo does not hit the limit, and the encoding is quick.
    void ABigPictureIsScaledDownToTheLongSide() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QImage wide(5000, 1000, QImage::Format_RGB32);
        wide.fill(Qt::red);
        QGuiApplication::clipboard()->setImage(wide);
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        Click(In("chatSend"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        const QJsonArray images = Calls("send")
                                      .first()
                                      .value("args")
                                      .toObject()
                                      .value("images")
                                      .toArray();
        const QImage sent = QImage::fromData(QByteArray::fromBase64(
            images.at(0).toObject().value("data").toString().toLatin1()));
        QCOMPARE(sent.width(), 2048);
        QVERIFY(std::abs(sent.height() - 410) <= 1);
    }

    // Text on the clipboard with the picture (a range of cells) is a paste of
    // text: the field takes it itself.
    void TextWithAnImageIsPastedAsText() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        auto* data = new QMimeData;
        data->setText("cells");
        data->setImageData(QImage(4, 4, QImage::Format_RGB32));
        QGuiApplication::clipboard()->setMimeData(data);
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(In("chatInput")->property("text").toString(),
                                  QString("cells"), TIMEOUT_MS);
        QVERIFY(Thumbnails().isEmpty());
    }

    void InterruptIsOnlyForAWorkingSession() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "working"))},
              {"interrupt", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatInterrupt"), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "working"));
        Click(In("chatInterrupt"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("interrupt").size(), 1, TIMEOUT_MS);
        QCOMPARE(Calls("interrupt").first().value("args").toObject(),
                 (QJsonObject{{"session", ONE}}));

        // Not working: idle, done, failed and blocked all turn it off.
        int rev = 1;
        for (const char* state : {"idle", "done", "failed", "blocked"}) {
            Publish(ONE + ".status", {{"rev", ++rev}, {"state", "working"}});
            QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatInterrupt"), TIMEOUT_MS);
            Publish(ONE + ".status", {{"rev", ++rev}, {"state", state}});
            QTRY_VERIFY_WITH_TIMEOUT(!Enabled("chatInterrupt"), TIMEOUT_MS);
        }
    }

    QQuickItem* Card() { return In("chatDialogCard"); }

    // The dialog goes in as a `status`; the card is its last item of the feed.
    void ShowDialog(const QJsonObject& dialog, int rev) {
        Publish(ONE + ".status", DialogStatus(rev, dialog));
        QTRY_VERIFY_WITH_TIMEOUT(Shown(Card()), TIMEOUT_MS);
        // The card is laid out in the frame after it appears; a click before
        // it lands where the buttons were.
        NextFrame();
    }
    QJsonObject LastAnswer() {
        return Calls("answer").last().value("args").toObject();
    }

    // A permission card: Allow, Allow always and Deny with a message send the
    // choice of the person with the id of the card, and the card goes with the
    // status that has no dialog.
    void APermissionCardSendsTheChoice() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))},
              {"answer", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QVERIFY(!Shown(Card()));
        ShowDialog(PermissionDialog(), 2);
        QCOMPARE(In("chatDialogTitle")->property("text").toString(),
                 QString("Claude asks permission to use Bash"));
        // 21-ui.md: the title of a dialog card is `groupFont`.
        QCOMPARE(In("chatDialogTitle")->property("font").value<QFont>(),
                 Theme()->property("groupFont").value<QFont>());
        QCOMPARE(In("chatDialogSummary")->property("text").toString(),
                 QString("npm test -- --watch=false"));
        QVERIFY(Shown(In("chatDialogAllowAlways")));
        QVERIFY(testing::SaveSnapshot(Window(), "dialog_permission"));

        Click(In("chatDialogAllow"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("answer").size(), 1, TIMEOUT_MS);
        QCOMPARE(LastAnswer(),
                 (QJsonObject{{"session", ONE},
                              {"dialog", "1"},
                              {"answer", QJsonObject{{"choice", "allow"}}}}));
        // The card is busy until the reply of the first answer is in: a click
        // before that is no answer.
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatDialogAllowAlways"), TIMEOUT_MS);
        Click(In("chatDialogAllowAlways"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("answer").size(), 2, TIMEOUT_MS);
        QCOMPARE(LastAnswer().value("answer").toObject(),
                 (QJsonObject{{"choice", "allowAlways"}}));
        In("chatDialogMessage")->forceActiveFocus();
        Type("no");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatDialogDeny"), TIMEOUT_MS);
        Click(In("chatDialogDeny"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("answer").size(), 3, TIMEOUT_MS);
        QCOMPARE(LastAnswer().value("answer").toObject(),
                 (QJsonObject{{"choice", "deny"}, {"message", "no"}}));

        Publish(ONE + ".status", {{"rev", 3}, {"state", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(!Shown(Card()), TIMEOUT_MS);
    }

    // Without suggestions in the request there is no Allow always.
    void ARequestWithNoSuggestionHasNoAllowAlways() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QJsonObject dialog = PermissionDialog();
        dialog.insert("suggestions", QJsonArray{});
        ShowDialog(dialog, 2);
        QVERIFY(!Shown(In("chatDialogAllowAlways")));
        QVERIFY(Shown(In("chatDialogAllow")));
    }

    void AnEditCardShowsItsDiff() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog(
            {{"id", "3"},
             {"kind", "permission"},
             {"tool", "Edit"},
             {"summary", "/work/p1/a.txt"},
             {"suggestions", QJsonArray{"mode acceptEdits"}},
             {"diffs", QJsonArray{QJsonObject{{"path", "/work/p1/a.txt"},
                                              {"oldText", "one\ntwo\n"},
                                              {"newText", "one\nthree\n"}}}}},
            2);
        QTRY_VERIFY_WITH_TIMEOUT(!ItemsNamed("chatDialogDiffRow").isEmpty(),
                                 TIMEOUT_MS);
        QStringList rows;
        for (QQuickItem* row : ItemsNamed("chatDialogDiffRow")) {
            rows.append(row->property("text").toString());
        }
        QVERIFY2(rows.contains("-two") && rows.contains("+three"),
                 qPrintable(rows.join('|')));
        QVERIFY(testing::SaveSnapshot(Window(), "dialog_edit"));
    }

    // The answer on the card is a draft of the session too: another session
    // and back, the picks and the text are there.
    void TheAnswerOnACardOutlivesASwitchOfSession() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog(QuestionDialog(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatDialogOption").size(), 4,
                                  TIMEOUT_MS);
        Click(ItemsNamed("chatDialogOption").at(1));
        QTRY_COMPARE_WITH_TIMEOUT(Card()->property("shown").toInt(), 1,
                                  TIMEOUT_MS);
        ClickWhenStill(ItemsNamed("chatDialogOption").at(2));
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatDialogSubmit"), TIMEOUT_MS);
        Open(TWO);
        QTRY_VERIFY_WITH_TIMEOUT(!Shown(Card()), TIMEOUT_MS);
        Open(ONE);
        ShowDialog(QuestionDialog(), 3);
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatDialogSubmit"), TIMEOUT_MS);
        QCOMPARE(Card()->property("shown").toInt(), 1);
    }

    // A question: Submit waits for an answer of each question; a single select
    // takes one option, a multi select several, Other takes free text.
    void AQuestionCardSendsItsAnswers() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))},
              {"answer", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog(QuestionDialog(), 2);
        QVERIFY(!Enabled("chatDialogSubmit"));
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatDialogOption").size(), 4,
                                  TIMEOUT_MS);
        const QList<QQuickItem*> options = ItemsNamed("chatDialogOption");
        const QList<QQuickItem*> tabs = ItemsNamed("chatDialogTab");
        QCOMPARE(tabs.size(), 2);
        Click(options.at(0));
        QVERIFY(!Enabled("chatDialogSubmit"));
        // The pick moved the card to the second question.
        QTRY_COMPARE_WITH_TIMEOUT(Card()->property("shown").toInt(), 1,
                                  TIMEOUT_MS);
        ClickWhenStill(options.at(2));
        Click(options.at(3));
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatDialogSubmit"), TIMEOUT_MS);
        // A single select takes one option: blue replaces red.
        ClickWhenStill(tabs.at(0));
        QTRY_COMPARE_WITH_TIMEOUT(Card()->property("shown").toInt(), 0,
                                  TIMEOUT_MS);
        ClickWhenStill(options.at(1));
        QTRY_VERIFY_WITH_TIMEOUT(!options.at(0)->property("checked").toBool(),
                                 TIMEOUT_MS);
        ClickWhenStill(tabs.at(1));
        QTRY_COMPARE_WITH_TIMEOUT(Card()->property("shown").toInt(), 1,
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatDialogSubmit"), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "dialog_question"));
        // Other on the multi select adds a text to the labels.
        const QList<QQuickItem*> others = ItemsNamed("chatDialogOther");
        const double contentBefore =
            Feed()->property("contentHeight").toDouble();
        Click(others.at(1));
        QTRY_VERIFY_WITH_TIMEOUT(Shown(ItemsNamed("chatDialogOtherText").at(1)),
                                 TIMEOUT_MS);
        // The field grows the card, and the feed then pins the new end (a
        // queued call): the Submit button moves under a click made before
        // that. Wait until the feed has grown and rests at its end.
        QTRY_VERIFY_WITH_TIMEOUT(
            Feed()->property("contentHeight").toDouble() > contentBefore &&
                !Feed()->property("pinQueued").toBool() && FeedAtEnd(),
            TIMEOUT_MS);
        ItemsNamed("chatDialogOtherText").at(1)->forceActiveFocus();
        Type("huge");
        QVERIFY(testing::SaveSnapshot(Window(), "dialog_question_other"));
        Click(In("chatDialogSubmit"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("answer").size(), 1, TIMEOUT_MS);
        QCOMPARE(
            LastAnswer().value("answer").toObject(),
            (QJsonObject{{"choice", "submit"},
                         {"answers", QJsonObject{{"Which color?", "blue"},
                                                 {"Which sizes?",
                                                  "small, large, huge"}}}}));
    }

    void AskCardWrap_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("scene");
        for (const char* scene : {"default", "narrow", "bigfont-narrow"}) {
            QTest::newRow(qPrintable(QStringLiteral("light-%1").arg(scene)))
                << false << QString(scene);
            QTest::newRow(qPrintable(QStringLiteral("dark-%1").arg(scene)))
                << true << QString(scene);
        }
    }

    // #984: the texts are those of the real AskUserQuestion in the picture of
    // the issue; every option text wraps and lies inside the card.
    void AskCardWrap() {
        QFETCH(bool, dark);
        QFETCH(QString, scene);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            settings["theme"] = "test";
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        if (scene.startsWith("bigfont")) {
            settings["uiFontSize"] = 26;
        }
        QVERIFY(QDir().mkpath(Dir_->filePath("config")));
        QFile file(Dir_->filePath("config/settings.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(settings).toJson());
        file.close();
        const auto option = [](const QString& label,
                               const QString& description) {
            return QJsonObject{{"label", label}, {"description", description}};
        };
        const QJsonObject dialog{
            {"id", "9"},
            {"kind", "question"},
            {"tool", "AskUserQuestion"},
            {"questions",
             QJsonArray{
                 QJsonObject{
                     {"question",
                      QString::fromUtf8(
                          "Что дизайнер roost делает? Нужно для промпта: от "
                          "этого зависят инструменты и что он сдаёт.")},
                     {"header", QString::fromUtf8("Роль")},
                     {"multiSelect", false},
                     {"options",
                      QJsonArray{
                          option(QString::fromUtf8(
                                     "Автор и ревьюер (Recommended)"),
                                 QString::fromUtf8(
                                     "Проектирует новый UI (спека в ишью + "
                                     "макет на QML со скринами) и отдельно "
                                     "смотрит скрины UI-PR на визуальные "
                                     "дефекты.")),
                          option(QString::fromUtf8("Только автор макетов"),
                                 QString::fromUtf8(
                                     "Спеки и макеты новых экранов до "
                                     "реализации. Ревью скринов остаётся "
                                     "opus-ревьюеру с roost-review.")),
                          option(QString::fromUtf8("Только визуальный ревьюер"),
                                 QString::fromUtf8(
                                     "Смотрит скрины PR по "
                                     "18-style/21-ui/ux.md. Дёшево, но новые "
                                     "экраны по-прежнему проектирую я."))}}},
                 QJsonObject{
                     {"question",
                      QString::fromUtf8(
                          "Где хранить определение агента designer?")},
                     {"header", QString::fromUtf8("Где")},
                     {"multiSelect", false},
                     {"options",
                      QJsonArray{
                          option(
                              QString::fromUtf8("В репо roost (Recommended)"),
                              QString::fromUtf8(
                                  ".claude/agents/designer.md, версия в git, "
                                  "видна всем, кто откроет репо; правка — "
                                  "через PR.")),
                          option(QString::fromUtf8("У тебя в ~/.claude/agents"),
                                 QString::fromUtf8(
                                     "Приватно, работает во всех проектах, но "
                                     "промпт будет про roost — в других "
                                     "проектах мешает."))}}}}}};
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        // Tall enough that the whole card is in the picture.
        if (scene.endsWith("narrow")) {
            Window()->resize(360, 1500);
            QTRY_VERIFY_WITH_TIMEOUT(
                Panel()->width() <=
                    Panel()->property("minimumWidth").toReal() + 1,
                TIMEOUT_MS);
            // The window as narrow as its layout lets it: the picture is the
            // window, not the content past its edge.
            Window()->resize(Window()->minimumWidth(), 1500);
            QTRY_COMPARE_WITH_TIMEOUT(Window()->width(),
                                      Window()->minimumWidth(), TIMEOUT_MS);
            qInfo() << "window" << Window()->width();
        } else {
            Window()->resize(Window()->width(), 1000);
        }
        ShowDialog(dialog, 2);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatDialogOption").size(), 5,
                                  TIMEOUT_MS);
        const QList<QQuickItem*> options = ItemsNamed("chatDialogOption");
        QMetaObject::invokeMethod(
            Card(), "pick", Q_ARG(QVariant, 0),
            Q_ARG(QVariant, options.at(0)->property("text")),
            Q_ARG(QVariant, true));
        QMetaObject::invokeMethod(
            Card(), "pick", Q_ARG(QVariant, 1),
            Q_ARG(QVariant, options.at(3)->property("text")),
            Q_ARG(QVariant, true));
        QTRY_VERIFY_WITH_TIMEOUT(
            !Feed()->property("pinQueued").toBool() && FeedAtEnd(), TIMEOUT_MS);
        // The texts of every option lie inside the card and wrap by words.
        // The questions are tabs: each option is looked at on its own tab.
        QQuickItem* card = Card();
        const qreal scale = Theme()->property("fontScale").toReal();
        const qreal space = Theme()->property("space").toReal();
        for (QQuickItem* box : options) {
            QMetaObject::invokeMethod(
                Card(), "showTab",
                Q_ARG(QVariant, options.indexOf(box) < 3 ? 0 : 1),
                Q_ARG(QVariant, false));
            QTRY_VERIFY_WITH_TIMEOUT(Shown(box), TIMEOUT_MS);
            QQuickItem* label = box->findChild<QQuickItem*>("checkBoxLabel");
            QQuickItem* note =
                box->findChild<QQuickItem*>("checkBoxDescription");
            QVERIFY(label != nullptr && note != nullptr);
            for (QQuickItem* text : {label, note}) {
                const QRectF place = PlaceIn(card, text);
                QVERIFY2(place.left() >= 0 && place.right() <= card->width(),
                         qPrintable(QString("%1 %2..%3 of %4")
                                        .arg(text->objectName())
                                        .arg(place.left())
                                        .arg(place.right())
                                        .arg(card->width())));
                // The lines are not wider than the text item: it wraps.
                QVERIFY2(text->property("paintedWidth").toReal() <=
                             text->width() + 0.5,
                         qPrintable(text->objectName()));
                // Not elided: the text is as tall as its lines need.
                QVERIFY2(text->height() + 0.5 >=
                             text->property("lineCount").toInt() *
                                 text->property("lineHeight").toReal(),
                         qPrintable(text->objectName()));
            }
            QVERIFY(PlaceIn(card, note).top() >= PlaceIn(card, label).bottom());
            // The option holds both texts and the box is on the first line.
            QVERIFY(box->height() >= label->height() + note->height());
            // The air above and below the texts follows the font like the
            // box: its ring does not come to the neighbour's text.
            const qreal air =
                qRound(Theme()->property("spaceSmall").toReal() * scale);
            QVERIFY2(
                PlaceIn(box, label).top() >= air - 0.5 &&
                    box->height() - PlaceIn(box, note).bottom() >= air - 0.5,
                qPrintable(
                    QString("air %1: top %2, bottom %3")
                        .arg(air)
                        .arg(PlaceIn(box, label).top())
                        .arg(box->height() - PlaceIn(box, note).bottom())));
            QQuickItem* indicator =
                box->property("indicator").value<QQuickItem*>();
            QVERIFY(indicator != nullptr);
            const QRectF dot = PlaceIn(box, indicator);
            const QRectF first = PlaceIn(box, label);
            const qreal lineHeight =
                label->height() / label->property("lineCount").toInt();
            QVERIFY(qAbs(dot.center().y() - (first.top() + lineHeight / 2)) <=
                    1.0);
            // The gap to the text follows the font like the box does.
            QCOMPARE_NE(first.left(), 0.0);
            QVERIFY(qAbs(first.left() - dot.right() - qRound(space * scale)) <=
                    1.0);
            // The screen reader hears the label, then the description.
            QAccessibleInterface* accessible = AccessibleOf(box);
            QCOMPARE(accessible->text(QAccessible::Name),
                     box->property("text").toString());
            QCOMPARE(accessible->text(QAccessible::Description),
                     box->property("description").toString());
        }
        QMetaObject::invokeMethod(Card(), "showTab", Q_ARG(QVariant, 0),
                                  Q_ARG(QVariant, false));
        QTRY_VERIFY_WITH_TIMEOUT(Shown(options.at(1)), TIMEOUT_MS);
        options.at(1)->forceActiveFocus(Qt::TabFocusReason);
        if (scene != "default") {
            // The long description does not fit one line of the narrow card.
            QVERIFY(options.at(0)
                        ->findChild<QQuickItem*>("checkBoxDescription")
                        ->property("lineCount")
                        .toInt() > 1);
            QVERIFY(options.at(0)->height() >
                    Theme()->property("controlHeight").toReal());
        }
        qInfo() << "panel" << Panel()->width() << "card" << card->width()
                << "minimum" << Panel()->property("minimumWidth").toReal();
        NextFrame();
        QVERIFY(testing::SaveSnapshot(
            Window(),
            QStringLiteral("%1-%2").arg(dark ? "dark" : "light", scene)));
    }

    // #984, tabs: the questions of QuestionDialog() (Color single, Size
    // multi), `count` of them, the ones past two get their own headers.
    static QJsonObject TabbedDialog(int count, const char* id = "2") {
        QJsonObject dialog = QuestionDialog();
        QJsonArray questions = dialog.value("questions").toArray();
        for (const char* header : {"Shape", "Material"}) {
            QJsonObject more = questions.at(0).toObject();
            more["header"] = header;
            more["question"] = QStringLiteral("Which %1?").arg(header);
            questions.append(more);
        }
        while (questions.size() > count) {
            questions.removeLast();
        }
        dialog["questions"] = questions;
        dialog["id"] = id;
        return dialog;
    }

    QString NameOf(QQuickItem* item) {
        return AccessibleOf(item)->text(QAccessible::Name);
    }

    // Two questions or more are tabs, the header of each is its tab and the
    // reader says if it has an answer; one question has no strip.
    void TwoQuestionsAreTabsAndOneIsNot() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog(TabbedDialog(2), 2);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatDialogTab").size(), 2,
                                  TIMEOUT_MS);
        const QList<QQuickItem*> tabs = ItemsNamed("chatDialogTab");
        QQuickItem* strip = In("chatDialogTabs");
        QVERIFY(strip != nullptr && Shown(strip));
        QCOMPARE(AccessibleOf(strip)->role(), QAccessible::PageTabList);
        QCOMPARE(NameOf(strip), QString("Questions"));
        QCOMPARE(AccessibleOf(tabs.at(0))->role(), QAccessible::PageTab);
        QCOMPARE(NameOf(tabs.at(0)), QString("Color, not answered"));
        QCOMPARE(NameOf(tabs.at(1)), QString("Size, not answered"));
        const QList<QQuickItem*> questions = ItemsNamed("chatDialogQuestion");
        QCOMPARE(questions.size(), 2);
        QVERIFY(questions.at(0)->isVisible());
        QVERIFY(!questions.at(1)->isVisible());
        // Tab, not the header line, carries the header.
        QCOMPARE(Card()->property("shown").toInt(), 0);
        const QList<QQuickItem*> options = ItemsNamed("chatDialogOption");
        QMetaObject::invokeMethod(
            Card(), "pick", Q_ARG(QVariant, 0),
            Q_ARG(QVariant, options.at(0)->property("text")),
            Q_ARG(QVariant, true));
        QTRY_COMPARE_WITH_TIMEOUT(NameOf(tabs.at(0)),
                                  QString("Color, answered"), TIMEOUT_MS);
        QCOMPARE(NameOf(tabs.at(1)), QString("Size, not answered"));
        // A new dialog starts at its first tab again.
        QCOMPARE(Card()->property("shown").toInt(), 1);
        ShowDialog(TabbedDialog(1, "3"), 3);
        QTRY_COMPARE_WITH_TIMEOUT(Card()->property("shown").toInt(), 0,
                                  TIMEOUT_MS);
        QVERIFY(!strip->isVisible());
        QVERIFY(ItemsNamed("chatDialogTab").isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatDialogQuestion").size(), 1,
                                  TIMEOUT_MS);
        QVERIFY(ItemsNamed("chatDialogQuestion").at(0)->isVisible());
    }

    // The strip is one stop of Tab; on it the arrows and Home / End show the
    // other questions and keep the keyboard on the strip, with no wrap.
    void TheArrowKeysMoveBetweenTheTabs() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog(TabbedDialog(3), 2);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatDialogTab").size(), 3,
                                  TIMEOUT_MS);
        const QList<QQuickItem*> tabs = ItemsNamed("chatDialogTab");
        tabs.at(0)->forceActiveFocus(Qt::TabFocusReason);
        const auto at = [&](int shown) {
            QTRY_COMPARE_WITH_TIMEOUT(Card()->property("shown").toInt(), shown,
                                      TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(
                Window()->activeFocusItem() == tabs.at(shown), TIMEOUT_MS);
        };
        QTest::keyClick(Window(), Qt::Key_Left);
        at(0);
        QTest::keyClick(Window(), Qt::Key_Right);
        at(1);
        QTest::keyClick(Window(), Qt::Key_Right);
        at(2);
        QTest::keyClick(Window(), Qt::Key_Right);
        at(2);
        QTest::keyClick(Window(), Qt::Key_Home);
        at(0);
        QTest::keyClick(Window(), Qt::Key_End);
        at(2);
        QTest::keyClick(Window(), Qt::Key_Left);
        at(1);
        // Only the current tab is a stop of Tab.
        QVERIFY(tabs.at(1)->property("activeFocusOnTab").toBool());
        QVERIFY(!tabs.at(0)->property("activeFocusOnTab").toBool());
        QVERIFY(!tabs.at(2)->property("activeFocusOnTab").toBool());
        // A click shows a tab; the keyboard stays on the strip if it was
        // there, and is not taken if it was elsewhere.
        ClickWhenStill(tabs.at(2));
        at(2);
        ItemsNamed("chatDialogOption")
            .at(0)
            ->forceActiveFocus(Qt::TabFocusReason);
        ClickWhenStill(tabs.at(0));
        QTRY_COMPARE_WITH_TIMEOUT(Card()->property("shown").toInt(), 0,
                                  TIMEOUT_MS);
        QVERIFY(!tabs.contains(Window()->activeFocusItem()));
    }

    // In the field of Other the arrows move the cursor, not the tab.
    void TheArrowKeysInOthersFieldMoveTheCursor() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog(TabbedDialog(2), 2);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatDialogTab").size(), 2,
                                  TIMEOUT_MS);
        QMetaObject::invokeMethod(Card(), "showTab", Q_ARG(QVariant, 1),
                                  Q_ARG(QVariant, false));
        QMetaObject::invokeMethod(Card(), "setOther", Q_ARG(QVariant, 1),
                                  Q_ARG(QVariant, true));
        QQuickItem* field = ItemsNamed("chatDialogOtherText").at(1);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(field), TIMEOUT_MS);
        field->forceActiveFocus();
        Type("ab");
        QTest::keyClick(Window(), Qt::Key_Left);
        QTRY_COMPARE_WITH_TIMEOUT(field->property("cursorPosition").toInt(), 1,
                                  TIMEOUT_MS);
        QCOMPARE(Card()->property("shown").toInt(), 1);
        QCOMPARE(Window()->activeFocusItem(), field);
    }

    // A pick of a single select shows the next question with no answer, the
    // keyboard goes with it; a multi select, Other and a question that is the
    // only one left do not move the card.
    void APickOfASingleSelectShowsTheNextQuestion() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog(TabbedDialog(3), 2);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatDialogOption").size(), 6,
                                  TIMEOUT_MS);
        const QList<QQuickItem*> options = ItemsNamed("chatDialogOption");
        // Questions: Color (0, 1), Size multi (2, 3), Shape (4, 5).
        options.at(0)->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(Window(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(Card()->property("shown").toInt(), 1,
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Window()->activeFocusItem() == options.at(2),
                                 TIMEOUT_MS);
        // A multi select stays: the person is still choosing.
        QTest::keyClick(Window(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(options.at(2)->property("checked").toBool(),
                                 TIMEOUT_MS);
        QCOMPARE(Card()->property("shown").toInt(), 1);
        // Back to the first, change the answer: the next with no answer is
        // the third, after the second that has one.
        QMetaObject::invokeMethod(Card(), "showTab", Q_ARG(QVariant, 0),
                                  Q_ARG(QVariant, false));
        QMetaObject::invokeMethod(
            Card(), "pick", Q_ARG(QVariant, 0),
            Q_ARG(QVariant, options.at(1)->property("text")),
            Q_ARG(QVariant, true));
        QTRY_COMPARE_WITH_TIMEOUT(Card()->property("shown").toInt(), 2,
                                  TIMEOUT_MS);
        // The last one with no answer is answered: no question is left, the
        // card stays.
        QMetaObject::invokeMethod(
            Card(), "pick", Q_ARG(QVariant, 2),
            Q_ARG(QVariant, options.at(4)->property("text")),
            Q_ARG(QVariant, true));
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatDialogSubmit"), TIMEOUT_MS);
        QCOMPARE(Card()->property("shown").toInt(), 2);
        // Other of a single select is a pick that does not move the card.
        QMetaObject::invokeMethod(Card(), "setOther", Q_ARG(QVariant, 0),
                                  Q_ARG(QVariant, true));
        QCOMPARE(Card()->property("shown").toInt(), 2);
    }

    // Submit is off until every question has an answer; Other on with an
    // empty field is not an answer.
    void SubmitWaitsForEveryQuestionOfTheTabs() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))},
              {"answer", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog(TabbedDialog(2), 2);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatDialogOption").size(), 4,
                                  TIMEOUT_MS);
        const QList<QQuickItem*> options = ItemsNamed("chatDialogOption");
        const QList<QQuickItem*> tabs = ItemsNamed("chatDialogTab");
        QVERIFY(!Enabled("chatDialogSubmit"));
        Click(options.at(0));
        QTRY_COMPARE_WITH_TIMEOUT(Card()->property("shown").toInt(), 1,
                                  TIMEOUT_MS);
        QVERIFY(!Enabled("chatDialogSubmit"));
        QMetaObject::invokeMethod(Card(), "setOther", Q_ARG(QVariant, 1),
                                  Q_ARG(QVariant, true));
        QCOMPARE(NameOf(tabs.at(1)), QString("Size, not answered"));
        QVERIFY(!Enabled("chatDialogSubmit"));
        ClickWhenStill(options.at(2));
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatDialogSubmit"), TIMEOUT_MS);
        QCOMPARE(NameOf(tabs.at(1)), QString("Size, answered"));
        // The last answer hides the field of Other and the button moves up.
        ClickWhenStill(In("chatDialogSubmit"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("answer").size(), 1, TIMEOUT_MS);
        QCOMPARE(
            LastAnswer().value("answer").toObject(),
            (QJsonObject{{"choice", "submit"},
                         {"answers", QJsonObject{{"Which color?", "red"},
                                                 {"Which sizes?", "small"}}}}));
    }

    // The tabs that do not fit a row go on the next one, none is cut off.
    void TheTabsWrapInANarrowPanel() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        Window()->resize(Window()->width(), 1000);
        ShowDialog(TabbedDialog(4), 2);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatDialogTab").size(), 4,
                                  TIMEOUT_MS);
        const QList<QQuickItem*> tabs = ItemsNamed("chatDialogTab");
        QQuickItem* strip = In("chatDialogTabs");
        const auto rows = [&] {
            QSet<int> tops;
            for (QQuickItem* tab : tabs) {
                const QRectF place = PlaceIn(strip, tab);
                if (place.left() < 0 || place.right() > strip->width() ||
                    place.bottom() > strip->height()) {
                    return -1;
                }
                tops.insert(qRound(place.top()));
            }
            return int(tops.size());
        };
        QTRY_COMPARE_WITH_TIMEOUT(rows(), 1, TIMEOUT_MS);
        Window()->resize(360, 1500);
        QTRY_VERIFY_WITH_TIMEOUT(
            Panel()->width() <= Panel()->property("minimumWidth").toReal() + 1,
            TIMEOUT_MS);
        Window()->resize(Window()->minimumWidth(), 1500);
        QTRY_COMPARE_WITH_TIMEOUT(Window()->width(), Window()->minimumWidth(),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(rows() > 1, TIMEOUT_MS);
    }

    void AskCardTabs_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("scene");
        for (const char* scene :
             {"initial", "answered", "narrow", "bigfont-narrow", "other",
              "four-narrow", "one", "longheader-narrow"}) {
            QTest::newRow(qPrintable(QStringLiteral("light-%1").arg(scene)))
                << false << QString(scene);
            QTest::newRow(qPrintable(QStringLiteral("dark-%1").arg(scene)))
                << true << QString(scene);
        }
    }

    // #984, tabs, the pictures: the two questions of the picture of the
    // issue; "four" adds Color and Size of QuestionDialog() to show the tabs
    // wrapping; "one" is the first question alone, with no tabs.
    void AskCardTabs() {
        QFETCH(bool, dark);
        QFETCH(QString, scene);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            settings["theme"] = "test";
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        if (scene.startsWith("bigfont")) {
            settings["uiFontSize"] = 26;
        }
        QVERIFY(QDir().mkpath(Dir_->filePath("config")));
        QFile file(Dir_->filePath("config/settings.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(settings).toJson());
        file.close();
        const auto option = [](const QString& label,
                               const QString& description) {
            return QJsonObject{{"label", label}, {"description", description}};
        };
        QJsonArray questions{
            QJsonObject{
                {"question", QString::fromUtf8(
                                 "Что дизайнер roost делает? Нужно для "
                                 "промпта: от этого зависят инструменты и что "
                                 "он сдаёт.")},
                {"header", QString::fromUtf8("Роль")},
                {"multiSelect", false},
                {"options",
                 QJsonArray{
                     option(QString::fromUtf8("Автор и ревьюер (Recommended)"),
                            QString::fromUtf8(
                                "Проектирует новый UI (спека в ишью + макет на "
                                "QML со скринами) и отдельно смотрит скрины "
                                "UI-PR на визуальные дефекты.")),
                     option(QString::fromUtf8("Только автор макетов"),
                            QString::fromUtf8(
                                "Спеки и макеты новых экранов до реализации. "
                                "Ревью скринов остаётся opus-ревьюеру с "
                                "roost-review.")),
                     option(QString::fromUtf8("Только визуальный ревьюер"),
                            QString::fromUtf8(
                                "Смотрит скрины PR по 18-style/21-ui/ux.md. "
                                "Дёшево, но новые экраны по-прежнему "
                                "проектирую я."))}}},
            QJsonObject{
                {"question",
                 QString::fromUtf8("Где хранить определение агента designer?")},
                {"header", QString::fromUtf8("Где")},
                {"multiSelect", false},
                {"options",
                 QJsonArray{
                     option(QString::fromUtf8("В репо roost (Recommended)"),
                            QString::fromUtf8(
                                ".claude/agents/designer.md, версия в git, "
                                "видна всем, кто откроет репо; правка — через "
                                "PR.")),
                     option(
                         QString::fromUtf8("У тебя в ~/.claude/agents"),
                         QString::fromUtf8(
                             "Приватно, работает во всех проектах, но промпт "
                             "будет про roost — в других проектах "
                             "мешает."))}}}};
        if (scene == "four-narrow") {
            for (const QJsonValue& extra :
                 QuestionDialog().value("questions").toArray()) {
                questions.append(extra);
            }
        } else if (scene == "one") {
            questions.removeLast();
        } else if (scene == "longheader-narrow") {
            // A header past the width of the card is cut with an ellipsis.
            QJsonObject first = questions.at(0).toObject();
            first["header"] = QString::fromUtf8(
                "Что именно делает дизайнер roost в проекте целиком");
            questions.replace(0, first);
        }
        const QJsonObject dialog{{"id", "9"},
                                 {"kind", "question"},
                                 {"tool", "AskUserQuestion"},
                                 {"questions", questions}};
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        if (scene.endsWith("narrow")) {
            Window()->resize(360, 1500);
            QTRY_VERIFY_WITH_TIMEOUT(
                Panel()->width() <=
                    Panel()->property("minimumWidth").toReal() + 1,
                TIMEOUT_MS);
            Window()->resize(Window()->minimumWidth(), 1500);
            QTRY_COMPARE_WITH_TIMEOUT(Window()->width(),
                                      Window()->minimumWidth(), TIMEOUT_MS);
        } else {
            Window()->resize(Window()->width(), 1000);
        }
        ShowDialog(dialog, 2);
        QTRY_VERIFY_WITH_TIMEOUT(!ItemsNamed("chatDialogOption").isEmpty(),
                                 TIMEOUT_MS);
        const QList<QQuickItem*> options = ItemsNamed("chatDialogOption");
        if (scene != "initial" && scene != "one") {
            // The pick of the first question shows the second.
            QMetaObject::invokeMethod(
                Card(), "pick", Q_ARG(QVariant, 0),
                Q_ARG(QVariant, options.at(0)->property("text")),
                Q_ARG(QVariant, true));
            QTRY_COMPARE_WITH_TIMEOUT(Card()->property("shown").toInt(), 1,
                                      TIMEOUT_MS);
        }
        if (scene == "other") {
            QMetaObject::invokeMethod(Card(), "setOther", Q_ARG(QVariant, 1),
                                      Q_ARG(QVariant, true));
            QTRY_VERIFY_WITH_TIMEOUT(
                ItemsNamed("chatDialogOtherText").at(1)->isVisible(),
                TIMEOUT_MS);
            ItemsNamed("chatDialogOtherText").at(1)->forceActiveFocus();
            Type("In the repo, but in docs/agents");
        } else if (scene == "one") {
            options.at(1)->forceActiveFocus(Qt::TabFocusReason);
        } else if (scene != "initial") {
            QList<QQuickItem*> tabs = ItemsNamed("chatDialogTab");
            QTRY_VERIFY_WITH_TIMEOUT(
                !(tabs = ItemsNamed("chatDialogTab")).isEmpty(), TIMEOUT_MS);
            const int shown = Card()->property("shown").toInt();
            tabs.at(shown)->forceActiveFocus(Qt::TabFocusReason);
        }
        QTRY_VERIFY_WITH_TIMEOUT(
            !Feed()->property("pinQueued").toBool() && FeedAtEnd(), TIMEOUT_MS);
        qInfo() << "panel" << Panel()->width() << "card" << Card()->width();
        NextFrame();
        QVERIFY(testing::SaveSnapshot(
            Window(),
            QStringLiteral("tabs-%1-%2").arg(dark ? "dark" : "light", scene)));
    }

    void APlanCardApprovesOrKeepsPlanning() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))},
              {"answer", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog({{"id", "4"},
                    {"kind", "plan"},
                    {"tool", "ExitPlanMode"},
                    {"plan", "1. Read the code\n2. Change it\n3. Test it"}},
                   2);
        QCOMPARE(In("chatDialogPlan")->property("text").toString(),
                 QString("1. Read the code\n2. Change it\n3. Test it"));
        QVERIFY(testing::SaveSnapshot(Window(), "dialog_plan"));
        Click(In("chatDialogApprove"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("answer").size(), 1, TIMEOUT_MS);
        QCOMPARE(LastAnswer().value("answer").toObject(),
                 (QJsonObject{{"choice", "approve"}}));
        In("chatDialogMessage")->forceActiveFocus();
        Type("more");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatDialogKeepPlanning"), TIMEOUT_MS);
        Click(In("chatDialogKeepPlanning"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("answer").size(), 2, TIMEOUT_MS);
        QCOMPARE(
            LastAnswer().value("answer").toObject(),
            (QJsonObject{{"choice", "keepPlanning"}, {"message", "more"}}));
    }

    // A refused answer is told on the card, which stays.
    void ARefusedAnswerIsToldOnTheCard() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))},
              {"answer",
               QJsonObject{{"error",
                            QJsonObject{{"code", -32602},
                                        {"message", "the dialog is gone"}}}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog(PermissionDialog(), 2);
        Click(In("chatDialogAllow"));
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatDialogError")), TIMEOUT_MS);
        QVERIFY(In("chatDialogError")
                    ->property("text")
                    .toString()
                    .contains("the dialog is gone"));
        QVERIFY(Shown(Card()));
    }

    // The card takes the keyboard when it appears only if the chat had it, and
    // Enter answers nothing: it works on the button that has the focus.
    void TheCardDoesNotStealTheKeyboardAndEnterIsNotAllow() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))},
              {"answer", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        // The keyboard is outside the chat.
        Panel()->setFocus(false);
        QTRY_VERIFY_WITH_TIMEOUT(!Panel()->hasActiveFocus(), TIMEOUT_MS);
        ShowDialog(PermissionDialog("1"), 2);
        QVERIFY(!Card()->hasActiveFocus());
        // The keyboard is in the chat.
        In("chatInput")->forceActiveFocus();
        ShowDialog(PermissionDialog("2"), 3);
        QTRY_VERIFY_WITH_TIMEOUT(Card()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "dialog_focused"));
        QTest::keyClick(Window(), Qt::Key_Return);
        QTest::keyClick(Window(), Qt::Key_Enter);
        Barrier();
        QVERIFY(Calls("answer").isEmpty());
    }

    // A command of many lines is in the card whole: nothing elided, the card
    // scrolls inside; the flags that widen what Allow allows are lines of it.
    void ALongCommandIsInTheCardWholeWithItsFlags() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QString command;
        for (int i = 0; i < 400; ++i) {
            command += QStringLiteral("echo line%1 && ").arg(i);
        }
        command += QStringLiteral("rm -rf /tmp/the-last-word");
        QJsonObject dialog = PermissionDialog();
        dialog.insert("summary", command);
        dialog.insert("noSandbox", true);
        dialog.insert("inBackground", true);
        ShowDialog(dialog, 2);
        QQuickItem* summary = In("chatDialogSummary");
        QCOMPARE(summary->property("text").toString(), command);
        QVERIFY(!summary->property("truncated").toBool());
        QVERIFY(summary->property("lineCount").toInt() > 24);
        // The card scrolls: the code area is shorter than the command.
        QQuickItem* code = In("chatDialogCode");
        QVERIFY(code->height() < summary->height());
        QVERIFY(code->property("contentHeight").toDouble() >=
                summary->height());
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatDialogNoSandbox")), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatDialogInBackground")),
                                 TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "dialog_long_command"));
    }

    // What a file tool does beyond its diff is a line of the card.
    void AFileCardSaysWhatItsDiffDoesNot_data() {
        QTest::addColumn<QString>("flag");
        QTest::addColumn<QString>("line");
        QTest::addColumn<QString>("shown");
        QTest::addColumn<bool>("dark");
        for (const bool dark : {false, true}) {
            const QByteArray theme = dark ? " dark" : " light";
            QTest::newRow("replace all" + theme)
                << "replaceAll" << "chatDialogReplaceAll"
                << "Replaces every occurrence (replace_all)" << dark;
            QTest::newRow("existing file" + theme)
                << "replacesFile" << "chatDialogReplacesFile"
                << "Replaces the existing file" << dark;
            QTest::newRow("unknown file" + theme)
                << "mayReplaceFile" << "chatDialogReplacesFile"
                << "Creates or replaces the file" << dark;
        }
    }

    void AFileCardSaysWhatItsDiffDoesNot() {
        QFETCH(QString, flag);
        QFETCH(QString, line);
        QFETCH(QString, shown);
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
            QVERIFY(WriteSettings({{"theme", "test"}}));
        }
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        const bool edit = flag == "replaceAll";
        ShowDialog(
            {{"id", "3"},
             {"kind", "permission"},
             {"tool", edit ? "Edit" : "Write"},
             {"summary", "/work/p1/a.txt"},
             {"suggestions", QJsonArray{"mode acceptEdits"}},
             {"diffs", QJsonArray{QJsonObject{{"path", "/work/p1/a.txt"},
                                              {"oldText", edit ? "one\n" : ""},
                                              {"newText", "three\n"}}}},
             {flag, true}},
            2);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In(qPrintable(line))), TIMEOUT_MS);
        QCOMPARE(In(qPrintable(line))->property("text").toString(), shown);
        QVERIFY(testing::SaveSnapshot(
            Window(),
            QStringLiteral("dialog_%1_%2").arg(flag, dark ? "dark" : "light")));
    }

    // One choice is a radio button, several are check boxes.
    void ASingleChoiceIsRadioAndMultiChoiceIsCheckBoxes() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog(QuestionDialog(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatDialogOption").size(), 4,
                                  TIMEOUT_MS);
        const QList<QQuickItem*> options = ItemsNamed("chatDialogOption");
        QVERIFY(options.at(0)->property("round").toBool());
        QVERIFY(options.at(1)->property("round").toBool());
        QVERIFY(!options.at(2)->property("round").toBool());
        QVERIFY(!options.at(3)->property("round").toBool());
    }

    // The placeholder of the input while a card waits fits the field at a large
    // font.
    void ThePlaceholderWhileACardWaitsFitsAtALargeFont() {
        QVERIFY(WriteSettings({{"uiFontSize", 26}}));
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog(PermissionDialog(), 2);
        QQuickItem* input = In("chatInput");
        QTRY_VERIFY_WITH_TIMEOUT(input->property("placeholderText")
                                     .toString()
                                     .startsWith("Answer above"),
                                 TIMEOUT_MS);
        const QFontMetricsF metrics(input->property("font").value<QFont>());
        const qreal text = metrics.horizontalAdvance(
            input->property("placeholderText").toString());
        const qreal room = input->width() -
                           input->property("leftPadding").toReal() -
                           input->property("rightPadding").toReal();
        QVERIFY2(text <= room,
                 qPrintable(QString("%1 > %2").arg(text).arg(room)));
        QVERIFY(
            testing::SaveSnapshot(Window(), "dialog_placeholder_large_font"));
    }

    // Tab to Allow, Enter answers the first dialog. The next dialog does not
    // bring the keyboard back to a button: Enter does not allow it, and the
    // keyboard is in the chat input after the first card goes.
    void EnterNeverAllowsTheNextUnreadCard() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))},
              {"answer", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        ShowDialog(PermissionDialog("1"), 2);
        QTRY_VERIFY_WITH_TIMEOUT(Card()->hasActiveFocus(), TIMEOUT_MS);
        for (int i = 0; i < 4 && !In("chatDialogAllow")->hasActiveFocus();
             ++i) {
            QTest::keyClick(Window(), Qt::Key_Tab);
            Barrier();
        }
        QTRY_VERIFY_WITH_TIMEOUT(In("chatDialogAllow")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("answer").size(), 1, TIMEOUT_MS);

        Publish(ONE + ".status", {{"rev", 3}, {"state", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(!Shown(Card()), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        ShowDialog(PermissionDialog("2"), 4);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTest::keyClick(Window(), Qt::Key_Enter);
        Barrier();
        QVERIFY(!In("chatDialogAllow")->hasActiveFocus());
        QCOMPARE(Calls("answer").size(), 1);
    }

    // A second dialog replaces the card under the mouse: a click right after
    // the swap answers nothing, and a click after the guard answers the dialog
    // the card shows, with its id.
    void ACardThatSwapsDoesNotTakeAClickAimedAtTheOldDialog() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))},
              {"answer", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowDialog(PermissionDialog("A"), 2);
        // A guard that does not end by itself during the test, so that the
        // checks below are no race against it; it is ended below.
        Card()->setProperty("swapGuardMs", 3600000);
        ShowDialog(PermissionDialog("B"), 3);
        QTRY_COMPARE_WITH_TIMEOUT(Card()->property("dialogId").toString(),
                                  QString("B"), TIMEOUT_MS);
        QVERIFY(!Enabled("chatDialogAllow"));
        Click(In("chatDialogAllow"));
        Barrier();
        QVERIFY(Calls("answer").isEmpty());

        // A running Timer restarts with its new interval: the guard ends.
        Card()->setProperty("swapGuardMs", 1);
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatDialogAllow"), TIMEOUT_MS);
        Click(In("chatDialogAllow"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("answer").size(), 1, TIMEOUT_MS);
        QCOMPARE(LastAnswer().value("dialog").toString(), QString("B"));
    }

    void TheDialogCardsAreDrawnInTheLightAndTheDarkTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("scene");
        for (const char* scene : {"permission", "edit", "question", "plan",
                                  "narrow", "bigfont", "focused"}) {
            QTest::newRow(qPrintable(QStringLiteral("light-%1").arg(scene)))
                << false << QString(scene);
            QTest::newRow(qPrintable(QStringLiteral("dark-%1").arg(scene)))
                << true << QString(scene);
        }
    }

    // The cards for a person to look at (ROOST_TEST_SNAPSHOTS names the
    // directory); it checks only that the scene is there.
    void TheDialogCardsAreDrawnInTheLightAndTheDarkTheme() {
        QFETCH(bool, dark);
        QFETCH(QString, scene);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            settings["theme"] = "test";
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        if (scene == "bigfont") {
            settings["uiFontSize"] = 32.5;
            settings["terminalFont"] = QJsonObject{{"size", 32.5}};
        }
        QVERIFY(WriteSettings(settings));
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        if (scene == "narrow") {
            Window()->resize(360, Window()->height());
        }
        QJsonObject dialog = PermissionDialog();
        if (scene == "edit") {
            dialog = {
                {"id", "3"},
                {"kind", "permission"},
                {"tool", "Edit"},
                {"summary", "src/core/pty.cpp"},
                {"suggestions", QJsonArray{"mode acceptEdits"}},
                {"diffs",
                 QJsonArray{QJsonObject{
                     {"path", "src/core/pty.cpp"},
                     {"oldText", "#include <pty.h>\nint a;\n"},
                     {"newText", "#include <util.h>\nint a;\nint b;\n"}}}}};
        } else if (scene == "question" || scene == "bigfont") {
            dialog = QuestionDialog();
        } else if (scene == "plan") {
            dialog = {{"id", "4"},
                      {"kind", "plan"},
                      {"tool", "ExitPlanMode"},
                      {"plan", "1. Read the code\n2. Change it\n3. Test it"}};
        }
        if (scene == "focused") {
            In("chatInput")->forceActiveFocus();
        }
        ShowDialog(dialog, 2);
        if (scene == "focused") {
            // Tab from the card to its first button.
            QTest::keyClick(Window(), Qt::Key_Tab);
            QTRY_VERIFY_WITH_TIMEOUT(
                In("chatDialogMessage")->hasActiveFocus() ||
                    In("chatDialogAllow")->hasActiveFocus(),
                TIMEOUT_MS);
            if (In("chatDialogMessage")->hasActiveFocus()) {
                QTest::keyClick(Window(), Qt::Key_Tab);
            }
            QTRY_VERIFY_WITH_TIMEOUT(In("chatDialogAllow")->hasActiveFocus(),
                                     TIMEOUT_MS);
        }
        NextFrame();
        QVERIFY(testing::SaveSnapshot(
            Window(),
            QStringLiteral("%1-%2").arg(dark ? "dark" : "light", scene)));
    }

    // The rectangle of an item in the coordinates of the feed.
    QRectF InFeed(QQuickItem* item) {
        if (item == nullptr) {
            return {};
        }
        return Feed()->mapRectFromItem(
            item, QRectF(0, 0, item->width(), item->height()));
    }

    // Stop and Send are inside the field, at its right edge, Stop left of
    // Send, and keep their keys: Enter sends, a click on Send sends, a click
    // on Stop interrupts.
    void StopAndSendSitInsideTheFieldAndKeepTheirKeys() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "working"))},
              {"send", Result(QJsonValue())},
              {"interrupt", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatInterrupt")), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatSend")), TIMEOUT_MS);
        NextFrame();
        const QRectF field = InFeed(In("chatInputField"));
        const QRectF stop = InFeed(In("chatInterrupt"));
        const QRectF send = InFeed(In("chatSend"));
        QVERIFY(field.contains(stop));
        QVERIFY(field.contains(send));
        QVERIFY(stop.right() <= send.left());
        // The text is left of both, inside the field as well.
        const QRectF text = InFeed(In("chatInput"));
        QVERIFY(field.contains(text));
        QVERIFY(text.right() <= stop.left() + 1);
        // Send is round; the buttons are one size, from the token.
        QVERIFY(In("chatSend")->property("round").toBool());
        QVERIFY(send.width() >= Theme()->property("iconButtonSize").toReal());
        QVERIFY(testing::SaveSnapshot(Window(), "input_working"));

        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        Type("by the key");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        QCOMPARE(Calls("send").at(0).value("args").toObject().value("text"),
                 QJsonValue("by the key"));

        QTRY_COMPARE_WITH_TIMEOUT(In("chatInput")->property("text").toString(),
                                  QString(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        Type("by the click");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        Click(In("chatSend"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 2, TIMEOUT_MS);
        QCOMPARE(Calls("send").at(1).value("args").toObject().value("text"),
                 QJsonValue("by the click"));

        Click(In("chatInterrupt"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("interrupt").size(), 1, TIMEOUT_MS);
    }

    // Stop is there only while a turn runs, and Tab goes from the field to
    // Stop, then to Send, in the order of the eye.
    void StopIsHiddenWhenIdleAndTabGoesFieldStopSend() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "working"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatInterrupt")), TIMEOUT_MS);
        In("chatInput")->forceActiveFocus();
        Type("x");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInterrupt")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatSend")->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(In("chatSend")->property("visualFocus").toBool());
        Publish(ONE + ".status", {{"rev", 2}, {"state", "idle"}});
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatInterrupt")->isVisible(), TIMEOUT_MS);
    }

    // On a wide window the column of the feed is in the middle: the room at
    // its left and right is the same, and it is 100 characters of the row font
    // and 16 wide. The field is the width of the text above it, on the same
    // edges (the text's edges, 8 inside the column).
    void TheInputIsInTheColumnOnAWideWindow() {
        QVERIFY(WriteSettings({{"uiFontSize", 8}}));
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        WaitForAWidePanel();
        const qreal column = ColumnText() + 16;
        QQuickItem* text = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (text = AssistantText("<p")) != nullptr &&
                qAbs(InFeed(text).width() - (column - 16)) <= 1.5,
            TIMEOUT_MS);
        const qreal feedWidth = Feed()->width();
        const qreal freeLeft = InFeed(text).left() - 8;
        const qreal freeRight = feedWidth - (InFeed(text).right() + 8);
        QVERIFY2(freeLeft > 50, qPrintable(QString::number(freeLeft)));
        QVERIFY2(qAbs(freeLeft - freeRight) <= 1.5,
                 qPrintable(QString("%1 %2").arg(freeLeft).arg(freeRight)));
        QTRY_VERIFY2_WITH_TIMEOUT(
            qAbs(InFeed(In("chatInputField")).left() - InFeed(text).left()) <=
                    1.5 &&
                qAbs(InFeed(In("chatInputField")).right() -
                     InFeed(text).right()) <= 1.5,
            qPrintable(QString("%1 %2 / %3 %4")
                           .arg(InFeed(In("chatInputField")).left())
                           .arg(InFeed(In("chatInputField")).right())
                           .arg(InFeed(text).left())
                           .arg(InFeed(text).right())),
            TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "input_wide"));
    }

    // "Working…" is on a line of its own above the field while a turn runs,
    // in the column, and goes with the turn.
    void WorkingIsAboveTheFieldWhileATurnRuns() {
        QVERIFY(WriteSettings({{"uiFontSize", 8}}));
        Boot({{"open", Result(Snapshot(Messages(0, 2), "working"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        WaitForAWidePanel();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatStateText")), TIMEOUT_MS);
        QCOMPARE(In("chatStateText")->property("text").toString(),
                 QString("Working…"));
        QVERIFY(Shown(In("chatStateIcon")));
        QTRY_VERIFY_WITH_TIMEOUT(InFeed(In("chatStateText")).bottom() <=
                                     InFeed(In("chatInputField")).top() + 0.5,
                                 TIMEOUT_MS);
        // The icon starts at the left edge of the field, and the line ends
        // in the column; the layout may still settle after the window grew.
        QTRY_VERIFY2_WITH_TIMEOUT(
            qAbs(InFeed(In("chatStateIcon")).left() -
                 InFeed(In("chatInputField")).left()) <= 1.5 &&
                InFeed(In("chatStateText")).right() <=
                    InFeed(In("chatInputField")).right() + 1.5,
            qPrintable(QString("%1 %2 %3")
                           .arg(InFeed(In("chatStateIcon")).left())
                           .arg(InFeed(In("chatInputField")).left())
                           .arg(InFeed(In("chatStateText")).right())),
            TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "state_working"));
        Publish(ONE + ".status", {{"rev", 2}, {"state", "idle"}});
        QTRY_VERIFY_WITH_TIMEOUT(!Shown(In("chatStateText")), TIMEOUT_MS);
    }

    // The "to end" button is round and in the middle of the column.
    void TheToEndButtonIsInTheMiddleOfTheColumn() {
        QVERIFY(WriteSettings({{"uiFontSize", 8}}));
        BootPrompt(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForAWidePanel();
        ScrollToTopKeepingTheInput();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(ToEndShown(), TIMEOUT_MS);
        NextFrame();
        const QRectF button = InFeed(In("chatToEnd"));
        QVERIFY(qAbs(button.center().x() - Feed()->width() / 2) <= 1.5);
        QVERIFY(In("chatToEnd")->property("round").toBool());
        QCOMPARE(button.width(), button.height());
        QVERIFY(testing::SaveSnapshot(Window(), "to_end_wide"));
    }

    // At a large font the buttons are as far from the frame of the field on
    // every side, and the ring of the focus (2 + cursorRingWidth out) and the
    // 1 px frame fit in it.
    void SendIsAsFarFromTheFrameOnEverySideAtALargeFont() {
        QVERIFY(WriteSettings({{"uiFontSize", 26}}));
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatSend")), TIMEOUT_MS);
        QQuickItem* field = In("chatInputField");
        QQuickItem* send = In("chatSend");
        const auto gaps = [&] {
            const QRectF at = field->mapRectFromItem(
                send, QRectF(0, 0, send->width(), send->height()));
            return QList<qreal>{at.top(), field->height() - at.bottom(),
                                field->width() - at.right()};
        };
        const qreal ring = 2 + Theme()->property("cursorRingWidth").toInt() + 1;
        QTRY_VERIFY2_WITH_TIMEOUT(
            qAbs(gaps().at(0) - gaps().at(2)) <= 0.5 &&
                qAbs(gaps().at(1) - gaps().at(2)) <= 0.5 &&
                gaps().at(2) >= ring,
            qPrintable(QString("%1 %2 %3")
                           .arg(gaps().at(0))
                           .arg(gaps().at(1))
                           .arg(gaps().at(2))),
            TIMEOUT_MS);
        // The buttons really grew: the field is more than the least height.
        QVERIFY(send->height() >
                Theme()->property("iconButtonSize").toInt() * 1.5);
        QVERIFY(testing::SaveSnapshot(Window(), "input_large_font"));
    }

    // The footer and the status line start at the left edge of the field, in
    // the column, on a wide window; the mode is not cut.
    void TheFooterAndTheStatusLineAreInTheColumnOfTheField() {
        QVERIFY(WriteSettings({{"uiFontSize", 8}}));
        const QJsonArray rows = OneRow({Span("main ", 2), Span("3 changed")});
        QJsonObject snapshot =
            WithStatusLine(StatusLineOf(rows), Messages(0, 2));
        snapshot["status"] = QJsonObject{{"state", "idle"},
                                         {"model", "claude-opus-5-5"},
                                         {"mode", "acceptEdits"},
                                         {"statusLine", StatusLineOf(rows)}};
        Boot({{"open", Result(snapshot)}, {"columns", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowStatusLine();
        WaitForAWidePanel();
        QTRY_VERIFY_WITH_TIMEOUT(
            Shown(In("chatFooterMode")) && Shown(In("chatStatusLine")),
            TIMEOUT_MS);
        WaitForBar();
        const auto left = [&](const char* name) {
            return In(name)->mapToItem(Panel(), QPointF()).x();
        };
        const qreal edge = left("chatInputField");
        QTRY_VERIFY2_WITH_TIMEOUT(
            qAbs(left("chatFooter") - edge) <= 0.5 &&
                qAbs(left("chatStatusLine") - edge) <= 0.5,
            qPrintable(QString("%1 %2 %3")
                           .arg(edge)
                           .arg(left("chatFooter"))
                           .arg(left("chatStatusLine"))),
            TIMEOUT_MS);
        // In the column: not past the right edge of the field.
        const auto right = [&](const char* name) {
            return In(name)
                ->mapToItem(Panel(), QPointF(In(name)->width(), 0))
                .x();
        };
        QVERIFY(right("chatFooter") <= right("chatInputField") + 0.5);
        QVERIFY(right("chatStatusLine") <= right("chatInputField") + 0.5);
        // The mode has the width its text needs.
        QQuickItem* mode = In("chatFooterModeText");
        QVERIFY(!mode->property("truncated").toBool());
        QVERIFY(mode->width() >= mode->property("implicitWidth").toDouble());
        QVERIFY(testing::SaveSnapshot(Window(), "footer_column"));
    }

    // The round "to end" button has a frame of its own colour in both themes:
    // `line` is too faint over a block of code in the dark one.
    void TheToEndButtonHasAFrameOfTheControlBorder() {
        BootPrompt(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        ScrollToTopKeepingTheInput();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(ToEndShown(), TIMEOUT_MS);
        QQuickItem* button = In("chatToEnd");
        QQuickItem* background =
            button->property("background").value<QQuickItem*>();
        QVERIFY(background != nullptr);
        QCOMPARE(
            QQmlProperty(background, "border.color").read().value<QColor>(),
            Theme()->property("controlBorder").value<QColor>());
        QCOMPARE(QQmlProperty(background, "border.width").read().toInt(), 1);
    }

    void SendIsOffWhileTheSessionIsBlocked() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* input = In("chatInput");
        input->forceActiveFocus();
        Type("answer");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        Publish(ONE + ".status", {{"rev", 2},
                                  {"state", "blocked"},
                                  {"detail", "permission prompt"}});
        QTRY_VERIFY_WITH_TIMEOUT(!Enabled("chatSend"), TIMEOUT_MS);
        // The text stays, and Enter does not send.
        QCOMPARE(input->property("text").toString(), QString("answer"));
        QTest::keyClick(Window(), Qt::Key_Return);
        Barrier();
        QVERIFY(Calls("send").isEmpty());
        QVERIFY(!Enabled("chatInterrupt"));
        QCOMPARE(In("chatStateText")->property("text").toString(),
                 QString("Waiting for an answer in the terminal"));
        QCOMPARE(input->property("placeholderText").toString(),
                 QString("Sending is off while a dialog is open"));
        QVERIFY(testing::SaveSnapshot(Window(), "blocked"));
        // The request of the hook comes: the card replaces the note.
        ShowDialog(PermissionDialog(), 3);
        QTRY_COMPARE_WITH_TIMEOUT(
            In("chatStateText")->property("text").toString(),
            QString("Waiting for you: permission prompt"), TIMEOUT_MS);
        // The request is gone and the session still waits: the note is back.
        Publish(ONE + ".status", {{"rev", 4},
                                  {"state", "blocked"},
                                  {"detail", "permission prompt"}});
        QTRY_COMPARE_WITH_TIMEOUT(
            In("chatStateText")->property("text").toString(),
            QString("Waiting for an answer in the terminal"), TIMEOUT_MS);
        // The other names of the dialog: the field says the same, the state
        // line is the note.
        Publish(ONE + ".status",
                {{"rev", 5}, {"state", "blocked"}, {"detail", "input needed"}});
        Publish(
            ONE + ".status",
            {{"rev", 6}, {"state", "blocked"}, {"detail", "sandbox request"}});
        Barrier();
        QCOMPARE(input->property("placeholderText").toString(),
                 QString("Sending is off while a dialog is open"));
        QCOMPARE(In("chatStateText")->property("text").toString(),
                 QString("Waiting for an answer in the terminal"));
        // Working again: it can be sent.
        Publish(ONE + ".status", {{"rev", 7}, {"state", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
    }

    // `blocked` without a dialog (the agent asked in plain text): the input
    // works, and the way to the terminal stays.
    void ABlockedSessionWithoutADialogTakesAMessage() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "blocked"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* input = In("chatInput");
        input->forceActiveFocus();
        Type("answer");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        QCOMPARE(input->property("placeholderText").toString(),
                 QString("Message"));
        QVERIFY(Shown(In("chatStateAnswer")));
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
    }

    // The spans of a coloured status line of two rows, as the backend sends
    // them.
    // Rows of one row: QJsonArray{QJsonArray{...}} is a copy, not a nest, to
    // a clang before 20 (CWG 2137), as Apple clang 17 of the CI.
    static QJsonArray OneRow(const QJsonArray& spans) {
        QJsonArray rows;
        rows.append(spans);
        return rows;
    }
    static QJsonObject StatusLineOf(const QJsonArray& rows, int padding = 0) {
        return {{"rows", rows}, {"padding", padding}};
    }
    static QJsonObject Span(const QString& text, const QJsonValue& fg = {},
                            const QString& href = {}, bool bold = false,
                            bool dim = false) {
        QJsonObject span{{"t", text}};
        if (!fg.isNull()) {
            span.insert("fg", fg);
        }
        if (!href.isEmpty()) {
            span.insert("href", href);
        }
        if (bold) {
            span.insert("b", true);
        }
        if (dim) {
            span.insert("d", true);
        }
        return span;
    }
    static QJsonObject WithStatusLine(const QJsonObject& line,
                                      const QJsonArray& items = {}) {
        QJsonObject snapshot = Snapshot(items, "idle");
        snapshot["status"] = QJsonObject{{"state", "idle"},
                                         {"model", "claude-opus-5-5"},
                                         {"statusLine", line}};
        return snapshot;
    }
    QString PlainOfRow(int row) {
        const QList<QQuickItem*> rows = ItemsNamed("chatStatusLineRow");
        return row < rows.size() ? rows.at(row)->property("plain").toString()
                                 : QString();
    }

    // Under the input, a row for each line of the output of the command, drawn
    // from what the backend cut: the colours of the theme, a text that is
    // selectable, a link of http or https that opens and one of another
    // scheme that does not; none without a status line; the width of the
    // column goes to the backend as COLUMNS.
    void TheStatusLineIsDrawnUnderTheInput() {
        UrlSink sink;
        const QJsonArray rows{
            QJsonArray{Span("main ", 2, {}, true), Span("3 changed", 3),
                       Span(" docs", {}, "https://h/d"),
                       Span(" bad", {}, "ftp://h/f")},
            QJsonArray{Span("context ", {}, {}, false, true),
                       Span("42%", "#ff8800")}};
        Boot({{"open", Result(WithStatusLine(StatusLineOf(rows)))},
              {"columns", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowStatusLine();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatStatusLine")), TIMEOUT_MS);
        QCOMPARE(ItemsNamed("chatStatusLineRow").size(), 2);
        QCOMPARE(PlainOfRow(0), QString("main 3 changed docs bad"));
        QCOMPARE(PlainOfRow(1), QString("context 42%"));
        // Under the input and the footer.
        QQuickItem* line = In("chatStatusLine");
        QVERIFY(line->mapToItem(Panel(), QPointF()).y() >=
                In("chatInput")->mapToItem(Panel(), QPointF()).y() +
                    In("chatInput")->height());
        QVERIFY(line->mapToItem(Panel(), QPointF()).y() >=
                In("chatFooter")->mapToItem(Panel(), QPointF()).y() +
                    In("chatFooter")->height());
        const QList<QQuickItem*> texts = ItemsNamed("chatStatusLineText");
        QCOMPARE(texts.size(), 2);
        const QString html = texts.at(1)->property("text").toString();
        QVERIFY(html.contains("#ff8800"));
        QVERIFY(texts.at(0)->property("text").toString().contains(
            "font-weight:600"));
        QVERIFY(texts.at(0)->property("selectByMouse").toBool());
        QVERIFY(!texts.at(0)->property("activeFocusOnPress").toBool());
        const auto clickOn = [&](int at) {
            QRectF rect;
            QMetaObject::invokeMethod(texts.at(0), "positionToRectangle",
                                      Q_RETURN_ARG(QRectF, rect),
                                      Q_ARG(int, at));
            QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                              texts.at(0)->mapToScene(rect.center()).toPoint());
        };
        QTest::ignoreMessage(QtInfoMsg, QRegularExpression("link .*ftp://h/f"));
        clickOn(21);
        clickOn(16);
        QTRY_COMPARE_WITH_TIMEOUT(sink.Urls, QStringList{"https://h/d"},
                                  TIMEOUT_MS);
        // The width of the column in characters reaches the backend.
        QTRY_VERIFY_WITH_TIMEOUT(!Calls("columns").isEmpty(), TIMEOUT_MS);
        const QJsonObject args =
            Calls("columns").last().value("args").toObject();
        QCOMPARE(args.value("session").toString(), ONE);
        QVERIFY(args.value("columns").toInt() > 10);
        // The setting is gone: no row.
        Publish(ONE + ".status", {{"rev", 2}, {"state", "idle"}});
        QTRY_VERIFY_WITH_TIMEOUT(!Shown(In("chatStatusLine")), TIMEOUT_MS);
    }

    // Copy of the status line: a selection made with the mouse takes the
    // keyboard, so the key of Copy puts it on the clipboard; a selection that
    // the program makes does not take it from the input; a printable key goes
    // back to the input.
    void TheSelectionOfTheStatusLineIsCopiedByTheKeyOfCopy() {
        const QJsonArray rows = OneRow({Span("copyme and more")});
        Boot({{"open", Result(WithStatusLine(StatusLineOf(rows)))},
              {"columns", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowStatusLine();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatStatusLine")), TIMEOUT_MS);
        QQuickItem* input = In("chatInput");
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        QQuickItem* text = ItemsNamed("chatStatusLineText").at(0);
        QGuiApplication::clipboard()->setText("before");

        // The program selects: the keyboard stays in the input.
        QMetaObject::invokeMethod(text, "select", Q_ARG(int, 0), Q_ARG(int, 3));
        QTRY_COMPARE_WITH_TIMEOUT(text->property("selectedText").toString(),
                                  QString("cop"), TIMEOUT_MS);
        QVERIFY(input->hasActiveFocus());
        QMetaObject::invokeMethod(text, "deselect");

        // The person selects with the mouse.
        const auto point = [&](int at) {
            QRectF rect;
            QMetaObject::invokeMethod(text, "positionToRectangle",
                                      Q_RETURN_ARG(QRectF, rect),
                                      Q_ARG(int, at));
            // Just left of the character: the position before it.
            return text->mapToScene(QPointF(rect.left() + 1, rect.center().y()))
                .toPoint();
        };
        QTest::mouseMove(Window(), point(0));
        QTest::mousePress(Window(), Qt::LeftButton, Qt::NoModifier, point(0));
        QTest::mouseMove(Window(), point(4));
        QTest::mouseMove(Window(), point(7));
        QTest::mouseRelease(Window(), Qt::LeftButton, Qt::NoModifier, point(7));
        QTRY_VERIFY_WITH_TIMEOUT(
            text->property("selectedText").toString().startsWith("copyme"),
            TIMEOUT_MS);
        const QString selected = text->property("selectedText").toString();
        QTRY_VERIFY_WITH_TIMEOUT(text->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_C, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(QGuiApplication::clipboard()->text(),
                                  selected, TIMEOUT_MS);

        // A letter goes to the input, which takes the keyboard.
        QTest::keyClick(Window(), Qt::Key_X);
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text").toString(),
                                  QString("x"), TIMEOUT_MS);
    }

    // A status that arrives with other rows rebuilds them: the row that held
    // the keyboard after a selection hands it back to the input, so what is
    // typed next is not lost.
    void TheKeyboardGoesBackToTheInputWhenTheRowUnderASelectionIsReplaced() {
        const QJsonArray rows = OneRow({Span("copyme and more")});
        Boot({{"open", Result(WithStatusLine(StatusLineOf(rows)))},
              {"columns", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowStatusLine();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatStatusLine")), TIMEOUT_MS);
        QQuickItem* input = In("chatInput");
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        QQuickItem* text = ItemsNamed("chatStatusLineText").at(0);
        const auto point = [&](int at) {
            QRectF rect;
            QMetaObject::invokeMethod(text, "positionToRectangle",
                                      Q_RETURN_ARG(QRectF, rect),
                                      Q_ARG(int, at));
            return text->mapToScene(QPointF(rect.left() + 1, rect.center().y()))
                .toPoint();
        };
        QTest::mouseMove(Window(), point(0));
        QTest::mousePress(Window(), Qt::LeftButton, Qt::NoModifier, point(0));
        QTest::mouseMove(Window(), point(4));
        QTest::mouseMove(Window(), point(7));
        QTest::mouseRelease(Window(), Qt::LeftButton, Qt::NoModifier, point(7));
        QTRY_VERIFY_WITH_TIMEOUT(text->hasActiveFocus(), TIMEOUT_MS);

        // The same status with another text: the rows are made anew.
        const QJsonArray later = OneRow({Span("another row")});
        Publish(ONE + ".status", {{"rev", 2},
                                  {"state", "idle"},
                                  {"model", "claude-opus-5-5"},
                                  {"statusLine", StatusLineOf(later)}});
        QTRY_COMPARE_WITH_TIMEOUT(PlainOfRow(0), QString("another row"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_X);
        QTest::keyClick(Window(), Qt::Key_Y);
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text").toString(),
                                  QString("xy"), TIMEOUT_MS);
    }

    // A row wider than the column is cut with an ellipsis at its end; a short
    // one has none. The padding is room at both sides.
    void ALongRowEndsInAnEllipsis() {
        const QJsonArray rows{QJsonArray{Span(QString(400, 'x'))},
                              QJsonArray{Span("short")}};
        Boot({{"open", Result(WithStatusLine(StatusLineOf(rows, 2)))},
              {"columns", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowStatusLine();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatStatusLine")), TIMEOUT_MS);
        const QList<QQuickItem*> ellipses =
            ItemsNamed("chatStatusLineEllipsis");
        QCOMPARE(ellipses.size(), 2);
        QTRY_VERIFY_WITH_TIMEOUT(ellipses.at(0)->isVisible(), TIMEOUT_MS);
        QVERIFY(!ellipses.at(1)->isVisible());
        const QList<QQuickItem*> texts = ItemsNamed("chatStatusLineText");
        // The view is inside the padding, at both sides.
        QQuickItem* view = texts.at(0)->parentItem();
        QVERIFY(view->x() > 0);
        QVERIFY(view->width() < In("chatStatusLine")->width());
        QVERIFY(view->x() + view->width() <=
                In("chatStatusLine")->width() - view->x() + 1);
    }

    void TheStatusLineIsDrawnInTheLightAndTheDarkTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("scene");
        for (const char* scene :
             {"colours", "long", "bigfont", "narrow", "narrowlong"}) {
            QTest::newRow(qPrintable(QStringLiteral("light-%1").arg(scene)))
                << false << QString(scene);
            QTest::newRow(qPrintable(QStringLiteral("dark-%1").arg(scene)))
                << true << QString(scene);
        }
    }

    // For a person to look at (ROOST_TEST_SNAPSHOTS names the directory).
    void TheStatusLineIsDrawnInTheLightAndTheDarkTheme() {
        QFETCH(bool, dark);
        QFETCH(QString, scene);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            settings["theme"] = "test";
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        if (scene == "bigfont") {
            settings["uiFontSize"] = 32.5;
            settings["terminalFont"] = QJsonObject{{"size", 32.5}};
        }
        QVERIFY(QDir().mkpath(Dir_->filePath("config")));
        QFile file(Dir_->filePath("config/settings.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(settings).toJson());
        file.close();
        QJsonArray rows{
            QJsonArray{Span("[Opus 5.5] ", 6, {}, true), Span("roost", 4),
                       Span(" on ", {}, {}, false, true), Span("main", 2),
                       Span(" +3 ", 3), Span("-1", 1)},
            QJsonArray{Span("context ", {}, {}, false, true), Span("42%", 3),
                       Span(" cost ", {}, {}, false, true),
                       Span("$0.31", "#ff8800"), Span(" "),
                       Span("PR #890", 12,
                            "https://github.com/zexUlt/roost/pull/890")},
            QJsonArray{Span("bold", 5, {}, true), Span(" plain "),
                       Span("grey", 8), Span(" white", 15)}};
        if (scene == "long" || scene == "narrowlong") {
            rows = {QJsonArray{Span("~/work/a/very/long/path/that/does/not/fit/"
                                    "in/the/column/of/the/chat/panel/at/all/"
                                    "and/it/goes/on/and/on/and/on/and/on ",
                                    4),
                               Span("main", 2)},
                    QJsonArray{Span("short")}};
        }
        QJsonArray items;
        items.append(Message(1, "assistant", "Done. The tests pass."));
        QJsonObject snapshot = WithStatusLine(StatusLineOf(rows, 1), items);
        // With all that the bar shows, to see the two together.
        QJsonObject status = BarSnapshot()["status"].toObject();
        status["statusLine"] = StatusLineOf(rows, 1);
        snapshot["status"] = status;
        Boot({{"open", Result(snapshot)}, {"columns", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        ShowStatusLine();
        if (scene == "narrow" || scene == "narrowlong") {
            Window()->resize(480, Window()->height());
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() < 300, TIMEOUT_MS);
        } else if (scene == "bigfont") {
            const qreal before = Panel()->width();
            Window()->resize(1500, 1100);
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() > before, TIMEOUT_MS);
        }
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatStatusLine")), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!PlainOfRow(0).isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterContext")), TIMEOUT_MS);
        QVERIFY(SaveCapture(
            QStringLiteral("%1-%2").arg(dark ? "dark" : "light", scene)));
    }

    // The bar shows the permission mode and the model with its effort, both
    // to be read only; what the status does not say has no item.
    void TheFooterShowsTheModeAndTheModel() {
        QJsonObject snapshot = Snapshot(Messages(0, 2), "idle");
        snapshot["status"] = QJsonObject{{"state", "idle"},
                                         {"model", "claude-opus-5-5"},
                                         {"modelName", "Opus 5.5"},
                                         {"mode", "acceptEdits"}};
        Boot({{"open", Result(snapshot)}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterMode")), TIMEOUT_MS);
        QCOMPARE(In("chatFooterMode")->property("text").toString(),
                 QString("Accept edits"));
        QCOMPARE(NameOf("chatFooterMode"),
                 QString("Permission mode Accept edits"));
        QVERIFY(!In("chatFooterMode")->activeFocusOnTab());
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterModel")), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterModelText"),
                                  QString("Opus 5.5"), TIMEOUT_MS);
        QCOMPARE(NameOf("chatFooterModel"), QString("Model Opus 5.5"));
        QVERIFY(!In("chatFooterModel")->activeFocusOnTab());
        // No context and no limits: nothing in their places.
        QVERIFY(!In("chatFooterContext")->isVisible());
        QVERIFY(!In("chatFooterUsage")->isVisible());
        QVERIFY(testing::SaveSnapshot(Window(), "footer"));
        // Later records: another mode; the default mode has no label and,
        // with nothing else, there is no bar.
        Publish(ONE + ".status", {{"rev", 2},
                                  {"state", "idle"},
                                  {"modelName", "Sonnet 5.5"},
                                  {"effort", "xhigh"},
                                  {"mode", "plan"}});
        QTRY_COMPARE_WITH_TIMEOUT(
            In("chatFooterMode")->property("text").toString(), QString("Plan"),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterModelText"),
                                  QString("Sonnet 5.5 · xHigh"), TIMEOUT_MS);
        QCOMPARE(NameOf("chatFooterModel"),
                 QString("Model Sonnet 5.5, effort xHigh"));
        Publish(ONE + ".status",
                {{"rev", 3}, {"state", "idle"}, {"mode", "default"}});
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatFooter")->isVisible(), TIMEOUT_MS);
        Publish(ONE + ".status",
                {{"rev", 4}, {"state", "idle"}, {"mode", "dream"}});
        QTRY_COMPARE_WITH_TIMEOUT(
            In("chatFooterMode")->property("text").toString(), QString("dream"),
            TIMEOUT_MS);
    }

    // No mode and no work: no footer row.
    void TheFooterIsHiddenWithNoModeAndNoWork() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatInput")), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatFooter")->isVisible(), TIMEOUT_MS);
    }

    // The footer counts what runs: the subagents, shells and monitors of the
    // status that have not ended. A finished shell is in the list for a while,
    // but is no part of the count; when no shell runs it is shown as finished,
    // in the colour of an error if it failed. With no work, or nothing that
    // ended a moment ago, the buttons and the row are gone.
    void TheFooterCountsTheBackgroundWork() {
        Boot({{"open", Result(WorkSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterAgents")), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterAgentsText"),
                                  QString("2 agents"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterTasks")), TIMEOUT_MS);
        // The shell that failed is not counted: one runs.
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterShellsText"),
                                  QString("1 shell"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterMonitorsText"),
                                  QString("1 monitor"), TIMEOUT_MS);
        QVERIFY(In("chatFooterAgents")->property("activeFocusOnTab").toBool());
        QVERIFY(testing::SaveSnapshot(Window(), "footer_work"));
        // The foreground subagent ends, the shell that failed and the one that
        // runs are gone from the list.
        const QJsonArray all = BackgroundWork();
        QJsonArray rest{all.at(1), all.at(4)};
        Publish(ONE + ".status",
                {{"rev", 2}, {"state", "working"}, {"work", rest}});
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterAgentsText"),
                                  QString("1 agent"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatFooterShellsText")->isVisible(),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterMonitorsText"),
                                  QString("1 monitor"), TIMEOUT_MS);
        // The only shell is the one that failed a moment ago.
        Publish(ONE + ".status", {{"rev", 3},
                                  {"state", "working"},
                                  {"work", QJsonArray{all.at(2), all.at(4)}}});
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatFooterAgents")->isVisible(),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterShellsText"),
                                  QString("1 shell failed"), TIMEOUT_MS);
        QVERIFY(In("chatFooterShellsText")->property("color") !=
                In("chatFooterMonitorsText")->property("color"));
        // Only the monitor is left.
        Publish(ONE + ".status", {{"rev", 4},
                                  {"state", "working"},
                                  {"work", QJsonArray{all.at(4)}}});
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatFooterShellsText")->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(In("chatFooterTasks")->isVisible());
        // Nothing runs, or all that is there ended long ago: no footer row.
        Publish(ONE + ".status", {{"rev", 5},
                                  {"state", "working"},
                                  {"work", QJsonArray{all.at(3)}}});
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatFooterTasks")->isVisible(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatFooter")->isVisible(), TIMEOUT_MS);
    }

    static QJsonObject EndedShell(const QString& id, qint64 endedAgo,
                                  const QString& outcome, bool failed) {
        const qint64 now = NOW_MS;
        return QJsonObject{{"id", id},
                           {"kind", "shell"},
                           {"background", true},
                           {"title", id},
                           {"startedAt", now - 60'000},
                           {"endedAt", now - endedAgo},
                           {"outcome", outcome},
                           {"failed", failed}};
    }

    // The words of finished shells tell how many failed, were stopped and
    // are done, not "all failed" when one did.
    void TheFooterTellsHowTheFinishedShellsEnded() {
        Boot({{"open", Result(WorkSnapshot(
                           {EndedShell("a", 1'000, "exit 2", true),
                            EndedShell("b", 1'000, "ended", false)}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterShellsText"),
                                  QString("2 shells: 1 failed, 1 done"),
                                  TIMEOUT_MS);
        Publish(
            ONE + ".status",
            {{"rev", 2},
             {"state", "working"},
             {"work", QJsonArray{EndedShell("a", 1'000, "stopped", false)}}});
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterShellsText"),
                                  QString("1 shell stopped"), TIMEOUT_MS);
    }

    // An entry that crosses the end of its stay while the list is open leaves
    // the list at the next tick of the clock.
    void AFinishedEntryLeavesTheOpenListWhenItsStayEnds() {
        Boot({{"open", Result(WorkSnapshot(
                           {EndedShell("a", 28'500, "ended", false),
                            EndedShell("b", 1'000, "ended", false)}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        OpenWorkList("chatFooterTasks");
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatWorkRow").size(), 2,
                                  TIMEOUT_MS);
        // 2 s later: the stay of "a" (1.5 s of it were left) is over.
        SetWorkClock(NOW_MS + 2'000);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatWorkRow").size(), 1,
                                  TIMEOUT_MS);
        QVERIFY(WorkOpen());
    }

    // In a narrow panel the bar gives way step by step, in one row: first the
    // word of the mode, then the effort, then the words of the work, then the
    // number of a limit that is far from its end. The name of the model is
    // not cut.
    void TheBarGivesWayInANarrowPanelStepByStep() {
        QJsonObject snapshot = BarSnapshot(86, 4, 1);
        QJsonObject status = snapshot["status"].toObject();
        status["work"] = BackgroundWork();
        snapshot["status"] = status;
        Boot({{"open", Result(snapshot)}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* bar = In("chatFooter");
        SetWorkClock(NOW_MS);
        Window()->resize(1300, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(bar->property("level").toInt() == 0,
                                 TIMEOUT_MS);
        const QStringList order{"chatFooterMode", "chatFooterModel",
                                "chatFooterContext", "chatFooterUsage"};
        QList<int> seen;
        for (int width = 1300; width >= 560; width -= 10) {
            Window()->resize(width, Window()->height());
            WaitForBar();
            if (QTest::currentTestFailed()) {
                return;
            }
            const int level = bar->property("level").toInt();
            if (!seen.contains(level)) {
                seen.append(level);
            }
            const auto visible = [this](const char* name) {
                return In(name)->isVisible();
            };
            QCOMPARE(visible("chatFooterModeText"), level < 1);
            QCOMPARE(
                TextOf("chatFooterModelText"),
                level < 2 ? QString("Opus 5.6 · High") : QString("Opus 5.6"));
            QVERIFY2(!In("chatFooterModelText")->property("truncated").toBool(),
                     qPrintable(QString::number(width)));
            // Near its end the context keeps its number.
            QCOMPARE(TextOf("chatFooterContextText"), QString("86%"));
            QCOMPARE(visible("chatFooterUsageText"), level < 4);
            qreal at = bar->mapToScene(QPointF()).x() - 0.5;
            for (const QString& name : order) {
                QQuickItem* item = In(name.toLatin1().constData());
                QVERIFY2(item->mapToScene(QPointF()).x() >= at,
                         qPrintable(name + " " + QString::number(width)));
                at = item->mapToScene(QPointF()).x() + item->width() - 0.5;
            }
            QVERIFY2(at <= bar->mapToScene(QPointF()).x() + bar->width() + 1,
                     qPrintable(QString::number(width)));
        }
        QVERIFY2(seen.size() >= 4, qPrintable(QString::number(seen.size())));
        // The last step: one button for the work, with the number of its
        // entries, that opens the list of all of them.
        Window()->resize(585, Window()->height());
        QTRY_COMPARE_WITH_TIMEOUT(bar->property("level").toInt(), 5,
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterWork")), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterWorkText"), QString("5"),
                                  TIMEOUT_MS);
        OpenWorkList("chatFooterWork");
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(WorkList()->property("count").toInt(), 5);
    }

    // Tab from the input to a button of the bar.
    void TabTo(const char* button) {
        QQuickItem* input = In("chatInput");
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In(button)), TIMEOUT_MS);
        WaitForBar();
        for (int press = 0; press < 12 && !In(button)->hasActiveFocus();
             ++press) {
            QTest::keyClick(Window(), Qt::Key_Tab);
        }
        QTRY_VERIFY_WITH_TIMEOUT(In(button)->hasActiveFocus(), TIMEOUT_MS);
    }

    void ABarButtonHiddenUnderTheKeyboardGivesItToTheInput_data() {
        QTest::addColumn<QString>("button");
        QTest::addColumn<QString>("field");
        QTest::addColumn<QString>("card");
        QTest::addColumn<bool>("open");
        for (const bool open : {false, true}) {
            const char* state = open ? "card open" : "card closed";
            QTest::addRow("context, %s", state)
                << "chatFooterContext" << "context" << "chatContextPopup"
                << open;
            QTest::addRow("limits, %s", state)
                << "chatFooterUsage" << "limits" << "chatUsagePopup" << open;
        }
    }

    // After `/compact` the status has no context: the button with the keyboard,
    // or the one its card goes back to, is gone.
    void ABarButtonHiddenUnderTheKeyboardGivesItToTheInput() {
        QFETCH(QString, button);
        QFETCH(QString, field);
        QFETCH(QString, card);
        QFETCH(bool, open);
        Boot({{"open", Result(BarSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        const QByteArray name = button.toLatin1();
        TabTo(name.constData());
        if (QTest::currentTestFailed()) {
            return;
        }
        if (open) {
            QTest::keyClick(Window(), Qt::Key_Return);
            QTRY_VERIFY_WITH_TIMEOUT(CardOpen(card.toLatin1().constData()),
                                     TIMEOUT_MS);
        }
        QJsonObject status = BarSnapshot()["status"].toObject();
        status.remove(field);
        status["rev"] = 2;
        Publish(ONE + ".status", status);
        QTRY_VERIFY_WITH_TIMEOUT(!In(name.constData())->isVisible(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed(card.toLatin1().constData()),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_X);
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("x"), TIMEOUT_MS);
    }

    // The keyboard that a hidden button did not have stays where it is.
    void ABarButtonHiddenWithoutTheKeyboardDoesNotTakeIt() {
        Boot({{"open", Result(BarSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        TabTo("chatFooterUsage");
        if (QTest::currentTestFailed()) {
            return;
        }
        QJsonObject status = BarSnapshot()["status"].toObject();
        status.remove("context");
        status["rev"] = 2;
        Publish(ONE + ".status", status);
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatFooterContext")->isVisible(),
                                 TIMEOUT_MS);
        NextFrame();
        QVERIFY(In("chatFooterUsage")->hasActiveFocus());
    }

    // A status with all that the bar shows and this work, with `rev`.
    void PublishWork(const QJsonArray& work, int rev) {
        QJsonObject status = BarSnapshot(86)["status"].toObject();
        status["work"] = work;
        status["rev"] = rev;
        Publish(ONE + ".status", status);
    }

    void TheKeyboardOfAWorkButtonFollowsTheWorkAsTheBarNarrows_data() {
        QTest::addColumn<QString>("button");
        QTest::addColumn<bool>("listOpen");
        for (const char* button : {"chatFooterAgents", "chatFooterTasks"}) {
            QTest::addRow("%s", button) << QString(button) << false;
            QTest::addRow("%s, list open", button) << QString(button) << true;
        }
    }

    // The buttons of the work merge into one in a narrow panel, and part again
    // in a wide one: the keyboard goes to what took the place of its button,
    // and to the input when no work is left.
    void TheKeyboardOfAWorkButtonFollowsTheWorkAsTheBarNarrows() {
        QFETCH(QString, button);
        QFETCH(bool, listOpen);
        QJsonObject snapshot = BarSnapshot(86, 4, 1);
        QJsonObject status = snapshot["status"].toObject();
        status["work"] = BackgroundWork();
        snapshot["status"] = status;
        Boot({{"open", Result(snapshot)}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        Window()->resize(1300, Window()->height());
        const QByteArray name = button.toLatin1();
        TabTo(name.constData());
        if (QTest::currentTestFailed()) {
            return;
        }
        if (listOpen) {
            QTest::keyClick(Window(), Qt::Key_Return);
            QTRY_VERIFY_WITH_TIMEOUT(
                WorkList() != nullptr && WorkList()->hasActiveFocus(),
                TIMEOUT_MS);
        }
        Window()->resize(585, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterWork")), TIMEOUT_MS);
        if (listOpen) {
            QTest::keyClick(Window(), Qt::Key_Escape);
            QTRY_VERIFY_WITH_TIMEOUT(!WorkOpen(), TIMEOUT_MS);
        }
        QTRY_VERIFY_WITH_TIMEOUT(In("chatFooterWork")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(WorkOpen(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!WorkOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatFooterWork")->hasActiveFocus(),
                                 TIMEOUT_MS);
        Window()->resize(1300, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatFooterWork")->isVisible(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatFooterAgents")->hasActiveFocus(),
                                 TIMEOUT_MS);
        status["work"] = QJsonArray{};
        status["rev"] = 2;
        Publish(ONE + ".status", status);
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatFooterAgents")->isVisible(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
    }

    // Two chats in one window: the bar of the first one leaves alone the button
    // of the second one that is hidden with the keyboard on it.
    void AHiddenWorkButtonKeepsTheKeyboardInItsOwnChat() {
        QJsonObject snapshot = BarSnapshot(86, 4, 1);
        QJsonObject status = snapshot["status"].toObject();
        status["work"] = BackgroundWork();
        snapshot["status"] = status;
        Boot({{"open", Result(snapshot)}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Window()->resize(2000, Window()->height());
        Layout layout = Shell_->CurrentLayout();
        LayoutNode second;
        second.Instance = "chat2";
        second.Panel = CHAT;
        second.Links.insert(
            "session", {.From = "list", .Output = "selected", .Problem = {}});
        layout.Root.Children.push_back(std::move(second));
        layout.Root.Sizes.push_back(LayoutSize::Rest());
        Shell_->SetLayout(layout);
        Open();
        const auto inSecond = [this](const char* name) {
            QQuickItem* panel = PanelByInstance("chat2");
            return panel == nullptr ? nullptr
                                    : panel->findChild<QQuickItem*>(name);
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            inSecond("chatFooterAgents") != nullptr &&
                inSecond("chatFooterAgents")->isVisible() &&
                Shown(In("chatFooterAgents")),
            TIMEOUT_MS);
        inSecond("chatFooterAgents")->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(inSecond("chatFooterAgents")->hasActiveFocus(),
                                 TIMEOUT_MS);
        Window()->resize(850, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterWork")) &&
                                     inSecond("chatFooterWork")->isVisible(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(inSecond("chatFooterWork")->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    // The one button of the work warns when a button of a kind would: not
    // while another of its kind runs. The screen reader hears how many failed.
    void TheMergedWorkButtonWarnsAsTheButtonsOfTheKindsDo() {
        const auto entry = [](const QString& id, bool failed,
                              const QString& kind = "shell") {
            QJsonObject one{{"id", id},
                            {"kind", kind},
                            {"title", id},
                            {"startedAt", NOW_MS - 60'000}};
            if (failed) {
                one["endedAt"] = NOW_MS - 1'000;
                one["outcome"] = "exit 2";
                one["failed"] = true;
            }
            return one;
        };
        Boot({{"open", Result(BarSnapshot(86))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        SetWorkClock(NOW_MS);
        Window()->resize(585, Window()->height());
        // With a subagent and a monitor that run, so that the buttons of the
        // kinds do not fit and are merged.
        const QJsonObject agent = entry("agent", false, "agent");
        const QJsonObject monitor = entry("monitor", false, "monitor");
        PublishWork({agent, monitor, entry("run", false), entry("bad", true)},
                    2);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterWork")), TIMEOUT_MS);
        QCOMPARE(NameOf("chatFooterWork"),
                 QString("4 background tasks, show the list"));
        const QColor plain =
            In("chatFooterWorkText")->property("color").value<QColor>();
        QCOMPARE(plain, Theme()->property("textSecondary").value<QColor>());
        PublishWork({agent, monitor, entry("bad", true), entry("worse", true)},
                    3);
        QTRY_COMPARE_WITH_TIMEOUT(
            NameOf("chatFooterWork"),
            QString("4 background tasks, 2 failed, show the list"), TIMEOUT_MS);
        QCOMPARE(In("chatFooterWorkText")->property("color").value<QColor>(),
                 Theme()->property("error").value<QColor>());
    }

    // The context and the plan limit are buttons with a percentage; near
    // their ends they are told by a triangle and in words, not by colour
    // alone, and the fullest limit takes the place of the 5-hour one.
    void TheBarTellsTheContextAndTheLimitNearTheirEnds() {
        Boot({{"open", Result(BarSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterContext")), TIMEOUT_MS);
        WaitForBar();
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterContextText"),
                                  QString("66%"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterUsageText"),
                                  QString("5h 4%"), TIMEOUT_MS);
        QCOMPARE(NameOf("chatFooterContext"), QString("Context 66% used"));
        QCOMPARE(NameOf("chatFooterUsage"), QString("5-hour limit 4% used"));
        const auto paths = [this](const char* name) {
            return In(name)->property("paths").toString();
        };
        QCOMPARE(paths("chatFooterContext"), QString());
        const QString clock = paths("chatFooterUsage");
        QJsonObject status = BarSnapshot(86, 4, 85)["status"].toObject();
        status["rev"] = 2;
        Publish(ONE + ".status", status);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterUsageText"),
                                  QString("7d 85%"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterContextText"),
                                  QString("86%"), TIMEOUT_MS);
        WaitForBar();
        QVERIFY(!paths("chatFooterContext").isEmpty());
        QCOMPARE(paths("chatFooterContext"), paths("chatFooterUsage"));
        QVERIFY(paths("chatFooterUsage") != clock);
        // After `/compact` the status has no context until the next answer.
        status.remove("context");
        status["rev"] = 3;
        Publish(ONE + ".status", status);
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatFooterContext")->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(In("chatFooterUsage")->isVisible());
    }

    // The cards go up over the chat without dimming it; Escape and a press
    // outside close them and the keyboard goes back to where it was.
    void TheCardsOfTheBarCloseAndGiveTheKeyboardBack() {
        Boot({{"open", Result(BarSnapshot(86, 4, 85))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        SetBarClock();
        QQuickItem* input = In("chatInput");
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterContext")), TIMEOUT_MS);
        WaitForBar();
        for (const auto& [button, card] :
             {std::pair{"chatFooterContext", "chatContextPopup"},
              std::pair{"chatFooterUsage", "chatUsagePopup"}}) {
            ClickWhenStill(In(button));
            QTRY_VERIFY_WITH_TIMEOUT(CardOpen(card), TIMEOUT_MS);
            QVERIFY(
                !Panel()->findChild<QObject*>(card)->property("dim").toBool());
            QTest::keyClick(Window(), Qt::Key_Escape);
            QTRY_VERIFY_WITH_TIMEOUT(CardClosed(card), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
            ClickWhenStill(In(button));
            QTRY_VERIFY_WITH_TIMEOUT(CardOpen(card), TIMEOUT_MS);
            QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                              QPoint(4, 4));
            QTRY_VERIFY_WITH_TIMEOUT(CardClosed(card), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        }
        // From the input the keys reach the two buttons, and a card opened by
        // Enter or Space gives the keyboard back to its button.
        for (const auto& [button, card, key] :
             {std::tuple{"chatFooterContext", "chatContextPopup",
                         Qt::Key_Return},
              std::tuple{"chatFooterUsage", "chatUsagePopup", Qt::Key_Space}}) {
            for (int step = 0; step < 5 && !In(button)->hasActiveFocus();
                 ++step) {
                QTest::keyClick(Window(), Qt::Key_Tab);
            }
            QTRY_VERIFY_WITH_TIMEOUT(In(button)->hasActiveFocus(), TIMEOUT_MS);
            QTest::keyClick(Window(), key);
            QTRY_VERIFY_WITH_TIMEOUT(CardOpen(card), TIMEOUT_MS);
            QTest::keyClick(Window(), Qt::Key_Escape);
            QTRY_VERIFY_WITH_TIMEOUT(CardClosed(card), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(In(button)->hasActiveFocus(), TIMEOUT_MS);
        }
    }

    // What the cards say, and "Compact…": the command is put into the input
    // and not sent; a draft stays after it.
    void TheCardsSayTheContextAndTheLimitsAndCompactIsPutIntoTheInput() {
        Boot({{"open", Result(BarSnapshot(86, 4, 85))},
              {"send", Result(QJsonValue())},
              {"commands", CommandsAnswer({"compact"})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        SetBarClock();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterUsage")), TIMEOUT_MS);
        ClickWhenStill(In("chatFooterUsage"));
        QTRY_VERIFY_WITH_TIMEOUT(CardOpen("chatUsagePopup"), TIMEOUT_MS);
        QStringList texts = CardTexts("chatUsagePopup");
        for (const char* text :
             {"5-hour limit", "Resets in 3h 9m", "Weekly limit", "85%",
              "Resets in 6d 14h", "Shared by all sessions of your account."}) {
            QVERIFY2(texts.contains(text), qPrintable(texts.join(" | ")));
        }
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed("chatUsagePopup"), TIMEOUT_MS);
        ClickWhenStill(In("chatFooterContext"));
        QTRY_VERIFY_WITH_TIMEOUT(CardOpen("chatContextPopup"), TIMEOUT_MS);
        texts = CardTexts("chatContextPopup");
        for (const char* text :
             {"344k of 400k tokens", "86%",
              "Claude Code compacts the conversation soon.", "Read from cache",
              "263k", "Model window", "1M"}) {
            QVERIFY2(texts.contains(text), qPrintable(texts.join(" | ")));
        }
        QQuickItem* input = In("chatInput");
        input->setProperty("text", "keep the plan");
        QQuickItem* compact = In("chatContextCompact");
        QTRY_VERIFY_WITH_TIMEOUT(compact->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed("chatContextPopup"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            InputText(), QString("/compact keep the plan"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(Calls("send").isEmpty());
    }

    // A card that does not fit over the bar is cut to the room and scrolls,
    // with the button that has the keyboard in view. No window of the panel's
    // least height is that short, so the case gives the card its room.
    void ATallCardOfTheBarScrolls() {
        Boot({{"open", Result(BarSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterContext")), TIMEOUT_MS);
        ClickWhenStill(In("chatFooterContext"));
        QTRY_VERIFY_WITH_TIMEOUT(CardOpen("chatContextPopup"), TIMEOUT_MS);
        QObject* card = Panel()->findChild<QObject*>("chatContextPopup");
        QVERIFY(card->setProperty("room", 100));
        auto* view = card->property("contentItem").value<QQuickItem*>();
        QTRY_VERIFY_WITH_TIMEOUT(
            card->property("height").toDouble() <= 100 &&
                view->property("contentHeight").toDouble() > view->height(),
            TIMEOUT_MS);
        // Scrolled to the button, which is under the rest of the card.
        QQuickItem* compact = In("chatContextCompact");
        QTRY_VERIFY_WITH_TIMEOUT(
            view->property("contentY").toDouble() > 0 &&
                compact->mapToItem(view, QPointF(0, compact->height())).y() <=
                    view->height() + 0.5 &&
                compact->mapToItem(view, QPointF()).y() >= 0,
            TIMEOUT_MS);
        // Up goes back to the top of the card.
        const qreal bottom = view->property("contentY").toDouble();
        QTest::keyClick(Window(), Qt::Key_Up);
        QTRY_VERIFY_WITH_TIMEOUT(view->property("contentY").toDouble() < bottom,
                                 TIMEOUT_MS);
    }

private:
    // `count`: the number of the answer that gave the rows.
    static QJsonObject CategoriesOf(const QString& state, bool rows = false,
                                    int count = 1) {
        QJsonObject categories{{"state", state}};
        if (rows) {
            const auto row = [](const char* name, const char* tokens) {
                return QJsonObject{{"name", name}, {"tokens", tokens}};
            };
            categories["rows"] =
                QJsonArray{row("System prompt", "2.7k"),
                           row("System tools", "7k"),
                           row("MCP server instructions", "239"),
                           row("Memory files", "14.4k"),
                           row("Skills", "6.7k"),
                           row("Messages", "232.7k")};
            categories["at"] = READ_AT;
            categories["count"] = count;
        }
        return categories;
    }

    static QJsonObject CategoriesStatus(const QJsonObject& categories,
                                        const QString& state = "idle") {
        QJsonObject status = ModelStatus(state);
        status["categories"] = categories;
        return status;
    }

    void PublishCategories(const QJsonObject& categories,
                           const QString& state = "idle") {
        QJsonObject status = CategoriesStatus(categories, state);
        status["rev"] = ++CategoriesRev_;
        Publish(ONE + ".status", status);
    }

    void BootCategories(const QJsonObject& readContext = Result(QJsonValue())) {
        CategoriesRev_ = 1;
        QJsonObject snapshot = BarSnapshot();
        snapshot["status"] = CategoriesStatus(CategoriesOf("idle"));
        Boot({{"open", Result(snapshot)}, {"readContext", readContext}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        SetBarClock();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterContext")), TIMEOUT_MS);
        WaitForBar();
    }

    void OpenContextCard() {
        ClickWhenStill(In("chatFooterContext"));
        QTRY_VERIFY_WITH_TIMEOUT(CardOpen("chatContextPopup"), TIMEOUT_MS);
        NextFrame();
    }

    QString ButtonText() {
        return In("chatContextCategories")->property("text").toString();
    }

private slots:
    // Nothing is sent by itself; a click asks once, the rows come with the
    // time they were read, and a failure leaves the rest of the card.
    void TheContextCardReadsTheCategoriesWhenAsked() {
        const testing::Announcements announcements;
        BootCategories();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenContextCard();
        QQuickItem* button = In("chatContextCategories");
        QCOMPARE(ButtonText(), QString("Show Categories"));
        // U+2060 keeps the command in one line.
        QVERIFY(CardTexts("chatContextPopup")
                    .contains(QString("Claude gets the answer of /context with "
                                      "your next message, about 1k tokens.")
                                  .replace(QString("/"), QString("/\u2060"))));
        Barrier();
        QVERIFY(Calls("readContext").isEmpty());
        ClickWhenStill(button);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("readContext").size(), 1, TIMEOUT_MS);
        QCOMPARE(Calls("readContext").first().value("args").toObject(),
                 (QJsonObject{{"session", ONE}}));
        PublishCategories(CategoriesOf("pending"));
        QTRY_COMPARE_WITH_TIMEOUT(ButtonText(), QString("Reading Categories…"),
                                  TIMEOUT_MS);
        NextFrame();
        ClickWhenStill(button);
        Barrier();
        QCOMPARE(Calls("readContext").size(), 1);
        QVERIFY(CardOpen("chatContextPopup"));
        PublishCategories(CategoriesOf("idle", true));
        QTRY_COMPARE_WITH_TIMEOUT(ButtonText(), QString("Update Categories"),
                                  TIMEOUT_MS);
        const QString header =
            "By category, estimated at " +
            QDateTime::fromSecsSinceEpoch(READ_AT).toString("HH:mm");
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatContextEstimated"), header,
                                  TIMEOUT_MS);
        const QStringList texts = CardTexts("chatContextPopup");
        for (const char* text : {"System prompt", "2.7k",
                                 "MCP server instructions", "239", "232.7k"}) {
            QVERIFY2(texts.contains(text), qPrintable(texts.join(" | ")));
        }
        QVERIFY(announcements.Texts().contains("Categories updated"));
        NextFrame();
        ClickWhenStill(button);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("readContext").size(), 2, TIMEOUT_MS);
        PublishCategories(CategoriesOf("pending", true));
        QTRY_COMPARE_WITH_TIMEOUT(ButtonText(), QString("Reading Categories…"),
                                  TIMEOUT_MS);
        PublishCategories(CategoriesOf("failed"));
        const QString error =
            "Could not read the categories. Open the terminal to see "
            "/context.";
        QTRY_VERIFY_WITH_TIMEOUT(In("chatContextCategoriesError")->isVisible(),
                                 TIMEOUT_MS);
        QCOMPARE(TextOf("chatContextCategoriesError"),
                 QString(error).replace(QString("/"), QString("/\u2060")));
        QCOMPARE(announcements.PolitenessOf(error),
                 QAccessible::AnnouncementPoliteness::Assertive);
        QCOMPARE(ButtonText(), QString("Show Categories"));
        QVERIFY(CardTexts("chatContextPopup").contains("Read from cache"));
        QVERIFY(In("chatContextCompact")->isEnabled());
    }

    // By the keys: the button keeps the keyboard while it reads and as the
    // card grows; one that goes off gives it to "Compact…".
    void TheCategoriesButtonKeepsTheKeyboard() {
        BootCategories();
        if (QTest::currentTestFailed()) {
            return;
        }
        TabTo("chatFooterContext");
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(CardOpen("chatContextPopup"), TIMEOUT_MS);
        QQuickItem* compact = In("chatContextCompact");
        QQuickItem* button = In("chatContextCategories");
        QTRY_VERIFY_WITH_TIMEOUT(compact->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(button->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("readContext").size(), 1, TIMEOUT_MS);
        PublishCategories(CategoriesOf("pending"));
        QTRY_COMPARE_WITH_TIMEOUT(ButtonText(), QString("Reading Categories…"),
                                  TIMEOUT_MS);
        QVERIFY(button->hasActiveFocus());
        QTest::keyClick(Window(), Qt::Key_Space);
        Barrier();
        QCOMPARE(Calls("readContext").size(), 1);
        PublishCategories(CategoriesOf("idle", true));
        QTRY_COMPARE_WITH_TIMEOUT(ButtonText(), QString("Update Categories"),
                                  TIMEOUT_MS);
        QVERIFY(button->hasActiveFocus());
        PublishCategories(CategoriesOf("idle", true), "working");
        QTRY_VERIFY_WITH_TIMEOUT(compact->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(!button->isEnabled());
        QCOMPARE(TextOf("chatContextCategoriesNote"),
                 QString("Claude is working. Read the categories when it is "
                         "done."));
        ClickWhenStill(button);
        Barrier();
        QCOMPARE(Calls("readContext").size(), 1);
    }

    // A dialog of the terminal locks the read too; an agent that does not
    // tell its categories has no button.
    void TheCategoriesAreLockedByADialogAndAbsentWithoutData() {
        BootCategories();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenContextCard();
        QJsonObject status = CategoriesStatus(CategoriesOf("idle"), "blocked");
        status["detail"] = "dialog open";
        status["rev"] = ++CategoriesRev_;
        Publish(ONE + ".status", status);
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatContextCategories")->isEnabled(),
                                 TIMEOUT_MS);
        QCOMPARE(TextOf("chatContextCategoriesNote"),
                 QString("Answer the dialog first."));
        status.remove("categories");
        status["rev"] = ++CategoriesRev_;
        Publish(ONE + ".status", status);
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatContextCategories")->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(!In("chatContextCategoriesNote")->isVisible());
        QVERIFY(In("chatContextCompact")->isVisible());
    }

    void AReadThatTheBackendRefusesSaysWhy_data() {
        QTest::addColumn<bool>("narrow");
        QTest::newRow("wide") << false;
        QTest::newRow("narrow") << true;
    }
    void AReadThatTheBackendRefusesSaysWhy() {
        QFETCH(bool, narrow);
        const testing::Announcements announcements;
        BootCategories(Failure("Claude is working"));
        if (QTest::currentTestFailed()) {
            return;
        }
        if (narrow) {
            Window()->resize(585, Window()->height());
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() < 300, TIMEOUT_MS);
            NextFrame();
        }
        OpenContextCard();
        ClickWhenStill(In("chatContextCategories"));
        const QString refusal = "Categories not read: Claude is working";
        QQuickItem* note = In("chatContextCategoriesRefusal");
        QVERIFY(note != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(note->isVisible() && note->height() > 0,
                                 TIMEOUT_MS);
        QCOMPARE(TextOf("chatContextCategoriesRefusal"), refusal);
        QVERIFY(!In("chatActionError")->isVisible());
        QCOMPARE(announcements.PolitenessOf(refusal),
                 QAccessible::AnnouncementPoliteness::Assertive);
        // A new try takes it away before its own answer says it again.
        QSignalSpy changes(Panel(), SIGNAL(categoriesRefusalChanged()));
        NextFrame();
        ClickWhenStill(In("chatContextCategories"));
        QTRY_COMPARE_WITH_TIMEOUT(changes.count(), 2, TIMEOUT_MS);
        QCOMPARE(announcements.Texts().count(refusal), 2);
        // The card of another session does not have it.
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed("chatContextPopup"), TIMEOUT_MS);
        Open(TWO);
        QTRY_VERIFY_WITH_TIMEOUT(
            Panel()->property("categoriesRefusal").toString().isEmpty(),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterContext")), TIMEOUT_MS);
        OpenContextCard();
        QVERIFY(!In("chatContextCategoriesRefusal")->isVisible());
    }

    // "May not have been sent", and then the answer came or failed to come:
    // one thing is said, the last one.
    void AnAnswerTakesTheRefusalAway() {
        BootCategories(QJsonObject{
            {"error",
             QJsonObject{{"code", -32000},
                         {"message", "May not have been sent"},
                         {"data", QJsonObject{{"unconfirmed", true}}}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenContextCard();
        const auto refused = [&] {
            ClickWhenStill(In("chatContextCategories"));
            QTRY_VERIFY_WITH_TIMEOUT(
                In("chatContextCategoriesRefusal")->isVisible(), TIMEOUT_MS);
            NextFrame();
        };
        refused();
        // The read that may go on does not take it away.
        PublishCategories(CategoriesOf("pending"));
        QTRY_COMPARE_WITH_TIMEOUT(
            ButtonText(), QString("Reading Categories\u2026"), TIMEOUT_MS);
        QVERIFY(In("chatContextCategoriesRefusal")->isVisible());
        PublishCategories(CategoriesOf("idle", true, 1));
        QTRY_VERIFY_WITH_TIMEOUT(
            !In("chatContextCategoriesRefusal")->isVisible(), TIMEOUT_MS);
        NextFrame();
        refused();
        PublishCategories(CategoriesOf("failed", true, 1));
        QTRY_VERIFY_WITH_TIMEOUT(
            In("chatContextCategoriesError")->isVisible() &&
                !In("chatContextCategoriesRefusal")->isVisible(),
            TIMEOUT_MS);
        NextFrame();
        refused();
        QVERIFY(!In("chatContextCategoriesError")->isVisible());
    }

    // With the card closed the refusal is said over the input.
    void ARefusalAfterTheCardIsClosedIsSaidOverTheInput() {
        BootCategories(Failure("Claude is working"));
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(QMetaObject::invokeMethod(
            Panel()->property("chat").value<QObject*>(), "readContext"));
        QTRY_VERIFY_WITH_TIMEOUT(In("chatActionError")->isVisible(),
                                 TIMEOUT_MS);
        QCOMPARE(TextOf("chatActionError"),
                 QString("Categories not read: Claude is working"));
    }

    // "Categories updated" is for an answer that came, not for a read that
    // the backend dropped; the same numbers once more are an answer too.
    void OnlyANewAnswerIsSaidAsAnUpdate() {
        const testing::Announcements announcements;
        BootCategories();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenContextCard();
        const auto publish = [&](const QString& state, int count) {
            PublishCategories(CategoriesOf(state, count > 0, count));
            QTRY_COMPARE_WITH_TIMEOUT(
                ButtonText(),
                QString(state == "pending" ? "Reading Categories\u2026"
                        : count > 0        ? "Update Categories"
                                           : "Show Categories"),
                TIMEOUT_MS);
        };
        const auto said = [&] {
            return announcements.Texts().count("Categories updated");
        };
        publish("pending", 0);
        publish("idle", 0);
        QCOMPARE(said(), 0);
        publish("pending", 0);
        publish("idle", 1);
        QCOMPARE(said(), 1);
        publish("pending", 1);
        publish("idle", 1);
        QCOMPARE(said(), 1);
        publish("pending", 1);
        publish("idle", 2);
        QCOMPARE(said(), 2);
        // Counted while the read still goes.
        publish("pending", 2);
        PublishCategories(CategoriesOf("pending", true, 3));
        publish("idle", 3);
        QTRY_COMPARE_WITH_TIMEOUT(said(), 3, TIMEOUT_MS);
    }

    // The backend takes no model and no effort while it reads.
    void TheModelAndTheEffortWaitForTheRead() {
        BootCategories();
        if (QTest::currentTestFailed()) {
            return;
        }
        PublishCategories(CategoriesOf("pending"));
        OpenModelCard();
        QTRY_VERIFY_WITH_TIMEOUT(InModelCard("chatModelReading") != nullptr,
                                 TIMEOUT_MS);
        QCOMPARE(InModelCard("chatModelReading")->property("text").toString(),
                 QString("Wait for the categories to be read."));
        QVERIFY(!CardEnabled("chatModelChoiceOpus"));
        QVERIFY(!CardEnabled("chatEffort_low"));
        PublishCategories(CategoriesOf("idle", true));
        QTRY_VERIFY_WITH_TIMEOUT(CardEnabled("chatModelChoiceOpus"),
                                 TIMEOUT_MS);
        QVERIFY(CardEnabled("chatEffort_low"));
        QVERIFY(InModelCard("chatModelReading") == nullptr);
    }

    // The card of `/effort` opened during the read: the keyboard goes to the
    // levels when they can be chosen.
    void TheKeyboardOfEffortWaitsForTheRead() {
        BootCategories();
        if (QTest::currentTestFailed()) {
            return;
        }
        PublishCategories(CategoriesOf("pending"));
        QTRY_VERIFY_WITH_TIMEOUT(Panel()
                                     ->findChild<QObject*>("chatFooter")
                                     ->property("effortLocked")
                                     .toBool(),
                                 TIMEOUT_MS);
        In("chatInput")->setProperty("text", "/effort");
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(CardOpen("chatModelPopup"), TIMEOUT_MS);
        PublishCategories(CategoriesOf("idle", true));
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chatEffort_high"), TIMEOUT_MS);
    }

    // The rows outlive a restart, so a time of another day has its date.
    void TheTimeOfAnotherDayHasItsDate() {
        BootCategories();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenContextCard();
        const auto header = [](qint64 at, const char* format) {
            return "By category, estimated at " +
                   QDateTime::fromSecsSinceEpoch(at).toString(format);
        };
        PublishCategories(CategoriesOf("idle", true));
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatContextEstimated"),
                                  header(READ_AT, "HH:mm"), TIMEOUT_MS);
        QJsonObject yesterday = CategoriesOf("idle", true, 2);
        yesterday["at"] = READ_AT - 86400;
        PublishCategories(yesterday);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatContextEstimated"),
                                  header(READ_AT - 86400, "d MMM HH:mm"),
                                  TIMEOUT_MS);
    }

    // In a card that is cut to its room, the list that comes leaves the
    // button with the keyboard in view, and the keys reach the top.
    void TheCategoriesScrollInATightCard() {
        BootCategories();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenContextCard();
        QObject* card = Panel()->findChild<QObject*>("chatContextPopup");
        QVERIFY(card->setProperty("room", 160));
        auto* view = card->property("contentItem").value<QQuickItem*>();
        QQuickItem* button = In("chatContextCategories");
        QTRY_VERIFY_WITH_TIMEOUT(In("chatContextCompact")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(button->hasActiveFocus(), TIMEOUT_MS);
        const auto inView = [&] {
            return button->mapToItem(view, QPointF()).y() >= 0 &&
                   button->mapToItem(view, QPointF(0, button->height())).y() <=
                       view->height() + 0.5;
        };
        const double before = view->property("contentHeight").toDouble();
        PublishCategories(CategoriesOf("idle", true));
        QTRY_VERIFY_WITH_TIMEOUT(
            view->property("contentHeight").toDouble() > before + 100 &&
                inView(),
            TIMEOUT_MS);
        const double bottom = view->property("contentY").toDouble();
        QTest::keyClick(Window(), Qt::Key_Up);
        QTRY_VERIFY_WITH_TIMEOUT(view->property("contentY").toDouble() < bottom,
                                 TIMEOUT_MS);
    }

    void TheCategoriesAreSeen_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("scene");
        for (const bool dark : {false, true}) {
            for (const char* scene :
                 {"before", "reading", "list", "error", "narrow", "bigfont",
                  "locked", "refusal", "models"}) {
                QTest::addRow("%s %s", dark ? "dark" : "light", scene)
                    << dark << QString(scene);
            }
        }
    }

    // Pictures only, for a person: ROOST_TEST_SNAPSHOTS.
    void TheCategoriesAreSeen() {
        QFETCH(bool, dark);
        QFETCH(QString, scene);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (dark) {
            UseDarkTheme(themeFile, settings);
        }
        if (scene == "bigfont") {
            settings["uiFontSize"] = 26;
        }
        QVERIFY(WriteSettings(settings));
        BootCategories(scene == "refusal" ? Failure("Claude is working")
                                          : Result(QJsonValue()));
        if (QTest::currentTestFailed()) {
            return;
        }
        if (scene == "narrow" || scene == "refusal") {
            Window()->resize(585, Window()->height());
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() < 300, TIMEOUT_MS);
        } else if (scene == "bigfont") {
            Window()->resize(1400, 1000);
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() > 700, TIMEOUT_MS);
        }
        NextFrame();
        if (scene == "models") {
            PublishCategories(CategoriesOf("pending"));
            OpenModelCard();
            QTRY_VERIFY_WITH_TIMEOUT(InModelCard("chatModelReading") != nullptr,
                                     TIMEOUT_MS);
        } else {
            OpenContextCard();
        }
        const bool rows =
            scene == "list" || scene == "narrow" || scene == "bigfont";
        if (scene == "locked") {
            PublishCategories(CategoriesOf("idle"), "working");
            QTRY_VERIFY_WITH_TIMEOUT(!In("chatContextCategories")->isEnabled(),
                                     TIMEOUT_MS);
        } else if (scene == "refusal") {
            ClickWhenStill(In("chatContextCategories"));
            QTRY_VERIFY_WITH_TIMEOUT(
                In("chatContextCategoriesRefusal")->isVisible(), TIMEOUT_MS);
        } else if (scene != "before" && scene != "models") {
            PublishCategories(CategoriesOf(scene == "reading" ? "pending"
                                           : scene == "error" ? "failed"
                                                              : "idle",
                                           rows));
            QTRY_VERIFY_WITH_TIMEOUT(
                scene == "reading" ? ButtonText() == "Reading Categories…"
                : scene == "error"
                    ? In("chatContextCategoriesError")->isVisible()
                    : ButtonText() == "Update Categories",
                TIMEOUT_MS);
        }
        NextFrame();
        NextFrame();
        QVERIFY(testing::SaveSnapshot(
            Window(), QStringLiteral("categories-%1-%2")
                          .arg(dark ? "dark" : "light", scene)));
    }

    // The dark theme for a picture; `settings` go to WriteSettings().
    void UseDarkTheme(std::optional<ScopedEnv>& themeFile,
                      QJsonObject& settings) {
        QFile theme(Dir_->filePath("dark-theme.json"));
        QVERIFY(theme.open(QIODevice::WriteOnly));
        theme.write(DARK_THEME);
        theme.close();
        themeFile.emplace("ROOST_TEST_THEME_FILE",
                          Dir_->filePath("dark-theme.json").toUtf8());
        settings["theme"] = "test";
    }

    void TheStatesOfTheModelCardAreSeenInTheDark_data() {
        QTest::addColumn<QString>("state");
        for (const char* state : {"working", "pending", "waiting"}) {
            QTest::addRow("%s", state) << QString(state);
        }
    }

    // Pictures only, for a person: ROOST_TEST_SNAPSHOTS.
    void TheStatesOfTheModelCardAreSeenInTheDark() {
        QFETCH(QString, state);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        UseDarkTheme(themeFile, settings);
        QVERIFY(WriteSettings(settings));
        QJsonObject snapshot =
            ModelSnapshot(state == "waiting" ? "blocked" : "working");
        if (state != "working") {
            QJsonObject status = snapshot["status"].toObject();
            status["switching"] = Switching(
                "model", "sonnet", state,
                state == "waiting" ? "A dialog is open in the terminal"
                                   : QString());
            snapshot["status"] = status;
        }
        Boot({{"open", Result(snapshot)}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        if (state == "pending") {
            QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterModelText"),
                                      QString("Switching to Sonnet…"),
                                      TIMEOUT_MS);
            NextFrame();
        } else {
            OpenModelCard();
        }
        QVERIFY(testing::SaveSnapshot(Window(), state));
    }

    void ACardCommandTypedInTheInputOpensItsCard_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("card");
        for (const auto& [text, card] :
             {std::pair{"/model", "chatModelPopup"},
              std::pair{"/effort", "chatModelPopup"},
              std::pair{"/context", "chatContextPopup"},
              std::pair{"/usage", "chatUsagePopup"},
              std::pair{"/cost", "chatUsagePopup"}}) {
            QTest::addRow("%s", text + 1) << QString(text) << QString(card);
        }
        QTest::addRow("spaces") << " /context  " << "chatContextPopup";
    }

    void ACardCommandTypedInTheInputOpensItsCard() {
        QFETCH(QString, text);
        QFETCH(QString, card);
        BootCards();
        if (QTest::currentTestFailed()) {
            return;
        }
        TypeAndSend(text);
        if (QTest::currentTestFailed()) {
            return;
        }
        const QByteArray name = card.toUtf8();
        QTRY_VERIFY_WITH_TIMEOUT(CardOpen(name.constData()), TIMEOUT_MS);
        QCOMPARE(InputText(), QString());
        if (text == "/effort") {
            QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chatEffort_high"),
                                     TIMEOUT_MS);
        } else if (text == "/model") {
            QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chatModelChoiceOpus"),
                                     TIMEOUT_MS);
        }
        Barrier();
        QVERIFY(Calls("send").isEmpty());
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed(name.constData()), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
    }

    void ACardCommandChosenInTheSuggestionsOpensItsCard() {
        BootCards();
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/eff");
        QTRY_VERIFY_WITH_TIMEOUT(SlashOpened(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Down);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("/effort "), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(CardOpen("chatModelPopup"), TIMEOUT_MS);
        Barrier();
        QVERIFY(Calls("send").isEmpty());
    }

    // The commands of the cards are listed before the agent names its own: the
    // answer that comes then does not take the choice away, an edit does.
    void ACommandStaysChosenWhenTheAgentNamesItsOwn() {
        BootCards();
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/eff");
        QTRY_VERIFY_WITH_TIMEOUT(SlashOpened(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlashAnswered(1), TIMEOUT_MS);
        const auto current = [this] {
            return SlashPopup()->property("currentIndex").toInt();
        };
        QTest::keyClick(Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(current(), 0, TIMEOUT_MS);
        // What the answer of the backend does.
        QVERIFY(Panel()->setProperty(
            "slashCommands",
            QVariantList{QVariantMap{{"name", "efficiency"},
                                     {"description", "Of the agent"}}}));
        QTRY_COMPARE_WITH_TIMEOUT(
            SlashShown(), (QStringList{"efficiency", "effort"}), TIMEOUT_MS);
        QCOMPARE(current(), 1);
        Type("o");
        QTRY_COMPARE_WITH_TIMEOUT(SlashShown(), QStringList{"effort"},
                                  TIMEOUT_MS);
        QCOMPARE(current(), -1);
        QTest::keyClick(Window(), Qt::Key_Down);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("/effort "), TIMEOUT_MS);
        QVERIFY(Calls("send").isEmpty());
    }

    void ACardCommandThatIsAMessageGoesToTheAgent_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QJsonObject>("snapshot");
        const QJsonObject bare = Snapshot(Messages(0, 2), "idle");
        QJsonObject noEfforts = ModelSnapshot();
        QJsonObject status = noEfforts["status"].toObject();
        status.remove("efforts");
        noEfforts["status"] = status;
        QTest::addRow("argument") << "/model opus" << ModelSnapshot();
        for (const char* text : {"/model", "/context", "/usage"}) {
            QTest::addRow("no data %s", text + 1) << QString(text) << bare;
        }
        QTest::addRow("no models") << "/model" << BarSnapshot();
        QTest::addRow("no efforts") << "/effort" << noEfforts;
    }

    void ACardCommandThatIsAMessageGoesToTheAgent() {
        QFETCH(QString, text);
        QFETCH(QJsonObject, snapshot);
        BootCards(snapshot);
        if (QTest::currentTestFailed()) {
            return;
        }
        TypeAndSend(text);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        QCOMPARE(Calls("send").first().value("args").toObject().value("text"),
                 QJsonValue(text));
    }

    void ACardCommandWithAPictureIsAMessage() {
        BootCards();
        if (QTest::currentTestFailed()) {
            return;
        }
        QImage red(16, 8, QImage::Format_RGB32);
        red.fill(Qt::red);
        QGuiApplication::clipboard()->setImage(red);
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        TypeAndSend("/context");
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        const QJsonObject args = Calls("send").first().value("args").toObject();
        QCOMPARE(args.value("text"), QJsonValue("/context"));
        QCOMPARE(args.value("images").toArray().size(), 1);
        QVERIFY(CardClosed("chatContextPopup"));
    }

    void TheCommandsOfTheCardsAreSuggestedWhenTheCardIsThere() {
        BootCards();
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/");
        QTRY_COMPARE_WITH_TIMEOUT(SlashShown(),
                                  (QStringList{"Review", "model", "effort",
                                               "context", "usage", "cost"}),
                                  TIMEOUT_MS);
    }

    void ACardCommandOfThePaletteOpensItsCard_data() {
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("card");
        QTest::addRow("model") << "Change Model" << "chatModelPopup";
        QTest::addRow("effort") << "Change Effort" << "chatModelPopup";
        QTest::addRow("context") << "Show Context" << "chatContextPopup";
        QTest::addRow("usage") << "Show Plan Usage" << "chatUsagePopup";
    }

    // From the input and from the list: the keyboard goes back where it was.
    void ACardCommandOfThePaletteOpensItsCard() {
        QFETCH(QString, title);
        QFETCH(QString, card);
        BootCards();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QByteArray name = card.toUtf8();
        for (const bool fromList : {false, true}) {
            QQuickItem* from = In("chatInput");
            if (fromList) {
                PanelByInstance("list")->forceActiveFocus();
                QTRY_VERIFY_WITH_TIMEOUT(
                    PanelByInstance("list")->hasActiveFocus(), TIMEOUT_MS);
                from = Window()->activeFocusItem();
            }
            RunFromPalette(qPrintable(title));
            if (QTest::currentTestFailed()) {
                return;
            }
            QTRY_VERIFY_WITH_TIMEOUT(CardOpen(name.constData()), TIMEOUT_MS);
            if (title == "Change Effort") {
                QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chatEffort_high"),
                                         TIMEOUT_MS);
            }
            QTest::keyClick(Window(), Qt::Key_Escape);
            QTRY_VERIFY_WITH_TIMEOUT(CardClosed(name.constData()), TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(Window()->activeFocusItem(), from,
                                      TIMEOUT_MS);
        }
        QVERIFY(Root()->property("shownProblems").toStringList().isEmpty());
    }

    void ACardCommandWithNoCardSaysWhy() {
        BootCards(Snapshot(Messages(0, 2), "idle"));
        if (QTest::currentTestFailed()) {
            return;
        }
        RunFromPalette("Show Context");
        QTRY_VERIFY_WITH_TIMEOUT(Root()
                                     ->property("shownProblems")
                                     .toStringList()
                                     .join(' ')
                                     .contains("no context to show"),
                                 TIMEOUT_MS);
        QVERIFY(CardClosed("chatContextPopup"));
    }

    void ACardCommandOpensTheCardOfTheChatWithTheKeyboard() {
        BootCards();
        if (QTest::currentTestFailed()) {
            return;
        }
        LayoutNode list;
        list.Instance = "list";
        list.Panel = LIST;
        LayoutNode chat;
        chat.Instance = "chat";
        chat.Panel = CHAT;
        chat.Links.insert(
            "session", {.From = "list", .Output = "selected", .Problem = {}});
        LayoutNode other = chat;
        other.Instance = "other";
        Layout layout;
        layout.Root.Kind = ELayoutNodeKind::Split;
        layout.Root.Horizontal = true;
        layout.Root.Children = {std::move(list), std::move(chat),
                                std::move(other)};
        layout.Root.Sizes = {LayoutSize::Px(320), LayoutSize::Rest(),
                             LayoutSize::Rest()};
        Shell_->SetLayout(layout);
        const auto in = [this](const char* instance, const char* name) {
            QQuickItem* panel = PanelByInstance(instance);
            return panel == nullptr ? nullptr
                                    : panel->findChild<QObject*>(name);
        };
        const auto opened = [&in](const char* instance) {
            const QObject* card = in(instance, "chatContextPopup");
            return card != nullptr && card->property("opened").toBool();
        };
        // Both have the context of the session.
        for (const char* instance : {"chat", "other"}) {
            QTRY_VERIFY_WITH_TIMEOUT(
                in(instance, "chatFooterContext") != nullptr &&
                    in(instance, "chatFooterContext")
                        ->property("visible")
                        .toBool(),
                TIMEOUT_MS);
        }
        for (const auto& [mine, theirs] :
             {std::pair{"other", "chat"}, std::pair{"chat", "other"}}) {
            auto* input = qobject_cast<QQuickItem*>(in(mine, "chatInput"));
            QVERIFY(input != nullptr);
            input->forceActiveFocus();
            QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
            RunFromPalette("Show Context");
            if (QTest::currentTestFailed()) {
                return;
            }
            QTRY_VERIFY_WITH_TIMEOUT(opened(mine), TIMEOUT_MS);
            QVERIFY(!opened(theirs));
            QTest::keyClick(Window(), Qt::Key_Escape);
            QTRY_VERIFY_WITH_TIMEOUT(!opened(mine) && input->hasActiveFocus(),
                                     TIMEOUT_MS);
        }
    }

    // From the terminal and the list the card is of the chat of their session,
    // not of the chat of another one that comes first in the layout.
    void ACardCommandFromAnotherPanelKeepsToItsSession() {
        BootCards();
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto leaf = [](const char* instance, const QString& panel,
                             bool linked) {
            LayoutNode node;
            node.Instance = instance;
            node.Panel = panel;
            if (linked) {
                node.Links.insert(
                    "session",
                    {.From = "list", .Output = "selected", .Problem = {}});
            }
            return node;
        };
        const auto show = [&](bool withChat) {
            Window()->resize(2000, Window()->height());
            Layout layout;
            layout.Root.Kind = ELayoutNodeKind::Split;
            layout.Root.Horizontal = true;
            layout.Root.Children.push_back(leaf("list", LIST, false));
            layout.Root.Children.push_back(leaf("other", CHAT, false));
            layout.Root.Children.push_back(leaf("terminal", TERMINAL, true));
            layout.Root.Sizes = {LayoutSize::Px(320), LayoutSize::Rest(),
                                 LayoutSize::Rest()};
            if (withChat) {
                layout.Root.Children.push_back(leaf("chat", CHAT, true));
                layout.Root.Sizes.push_back(LayoutSize::Rest());
            }
            Shell_->SetLayout(layout);
        };
        const auto card = [this](const char* instance, const char* name) {
            QQuickItem* panel = PanelByInstance(instance);
            const QObject* found =
                panel == nullptr ? nullptr : panel->findChild<QObject*>(name);
            return found != nullptr && found->property("opened").toBool();
        };
        const auto ready = [this](const char* instance) {
            QQuickItem* panel = PanelByInstance(instance);
            const auto* button =
                panel == nullptr
                    ? nullptr
                    : panel->findChild<QQuickItem*>("chatFooterModel");
            return button != nullptr && button->isVisible();
        };
        show(true);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("other") != nullptr &&
                                     PanelByInstance("terminal") != nullptr,
                                 TIMEOUT_MS);
        PanelByInstance("other")->setProperty(
            "session", QVariantMap{{"agent", "fixchat"}, {"id", TWO}});
        QTRY_VERIFY_WITH_TIMEOUT(ready("chat") && ready("other"), TIMEOUT_MS);
        for (const char* from : {"terminal", "list"}) {
            PanelByInstance(from)->forceActiveFocus();
            QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(from)->hasActiveFocus(),
                                     TIMEOUT_MS);
            RunFromPalette("Change Model");
            if (QTest::currentTestFailed()) {
                return;
            }
            QTRY_VERIFY_WITH_TIMEOUT(card("chat", "chatModelPopup"),
                                     TIMEOUT_MS);
            QVERIFY(!card("other", "chatModelPopup"));
            QTest::keyClick(Window(), Qt::Key_Escape);
            QTRY_VERIFY_WITH_TIMEOUT(!card("chat", "chatModelPopup"),
                                     TIMEOUT_MS);
        }
        // With no chat of the session only the limits of the account open.
        show(false);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("chat") == nullptr,
                                 TIMEOUT_MS);
        PanelByInstance("terminal")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        RunFromPalette("Change Model");
        QTRY_VERIFY_WITH_TIMEOUT(Root()
                                     ->property("shownProblems")
                                     .toStringList()
                                     .join(' ')
                                     .contains("run Open Chat first"),
                                 TIMEOUT_MS);
        QVERIFY(!card("other", "chatModelPopup"));
        RunFromPalette("Show Plan Usage");
        QTRY_VERIFY_WITH_TIMEOUT(card("other", "chatUsagePopup"), TIMEOUT_MS);
    }

    void TheCardCommandsAreSeenInThePalette_data() {
        QTest::addColumn<bool>("dark");
        QTest::addRow("light") << false;
        QTest::addRow("dark") << true;
    }

    // Pictures only, for a person: ROOST_TEST_SNAPSHOTS.
    void TheCardCommandsAreSeenInThePalette() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (dark) {
            UseDarkTheme(themeFile, settings);
            QVERIFY(WriteSettings(settings));
        }
        BootCards();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTest::keyClick(Window(), Qt::Key_P,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(
            ThePaletteIsOpen() && ThePaletteField()->hasActiveFocus(),
            TIMEOUT_MS);
        // Tall enough for the commands of the plugin in one picture.
        Window()->resize(Window()->width(), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(Window()->contentItem()->height(), 1000.0,
                                  TIMEOUT_MS);
        Type("chat.");
        NextFrame();
        QVERIFY(testing::SaveSnapshot(Window(), dark ? "dark" : "light"));
    }

    // The card of the model: every choice goes to the command of the agent,
    // also the value that is marked.
    void TheModelCardSwitchesTheModelAndTheEffort() {
        Boot({{"open", Result(ModelSnapshot())},
              {"setModel", Result(QJsonValue())},
              {"setEffort", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* input = In("chatInput");
        input->forceActiveFocus();
        OpenModelCard();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!Panel()
                     ->findChild<QObject*>("chatModelPopup")
                     ->property("dim")
                     .toBool());
        const QStringList texts = CardTexts("chatModelPopup");
        for (const char* text :
             {"Fable", "Opus", "5.6", "Sonnet", "Haiku", "Default", "Effort",
              "New sessions will use your choice too, except Max. "
              "After a model change the next reply re-reads the "
              "whole conversation."}) {
            QVERIFY2(texts.contains(text), qPrintable(texts.join(" | ")));
        }
        QVERIFY(
            InModelCard("chatModelChoiceOpus")->property("chosen").toBool());
        QVERIFY(InModelCard("chatEffort_high")->property("current").toBool());
        ClickInModelCard("chatModelChoiceSonnet");
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed("chatModelPopup"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("setModel").size(), 1, TIMEOUT_MS);
        QCOMPARE(Asked("setModel").first(),
                 (QJsonObject{{"session", ONE}, {"model", "sonnet"}}));
        // What is shown may be behind: `auto` was chosen since the answer, or
        // "Opus" is an older Opus than the alias gives.
        OpenModelCard();
        ClickInModelCard("chatModelChoiceOpus");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(Calls("setModel").size(), 2, TIMEOUT_MS);
        QCOMPARE(Asked("setModel").last().value("model").toString(),
                 QString("opus"));
        OpenModelCard();
        ClickInModelCard("chatEffort_high");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(Calls("setEffort").size(), 1, TIMEOUT_MS);
        QCOMPARE(Asked("setEffort").first(),
                 (QJsonObject{{"session", ONE}, {"effort", "high"}}));
        QVERIFY(Calls("send").isEmpty());
    }

    // While Claude works the model stays and the effort can change; with a
    // dialog in the terminal neither can.
    void AWorkingSessionKeepsItsModel() {
        Boot({{"open", Result(ModelSnapshot("working"))},
              {"setEffort", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        OpenModelCard();
        if (QTest::currentTestFailed()) {
            return;
        }
        for (const char* row : {"Fable", "Sonnet", "Default"}) {
            QVERIFY2(!CardEnabled(QStringLiteral("chatModelChoice") + row),
                     row);
        }
        QStringList texts = CardTexts("chatModelPopup");
        QVERIFY2(texts.contains("The model can change when Claude is done."),
                 qPrintable(texts.join(" | ")));
        QVERIFY(TextOfItem(InModelCard("chatModelNote"))
                    .startsWith("Effort changes from your next message. "));
        ClickInModelCard("chatModelChoiceSonnet");
        Barrier();
        QVERIFY(CardOpen("chatModelPopup"));
        QVERIFY(Calls("setModel").isEmpty());
        QVERIFY(testing::SaveSnapshot(Window(), "working"));
        ClickInModelCard("chatEffort_max");
        QTRY_COMPARE_WITH_TIMEOUT(Calls("setEffort").size(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed("chatModelPopup"), TIMEOUT_MS);
        QJsonObject status = ModelStatus("blocked");
        status["detail"] = "permission prompt";
        status["rev"] = 2;
        Publish(ONE + ".status", status);
        OpenModelCard();
        QTRY_VERIFY_WITH_TIMEOUT(!CardEnabled("chatEffort_low"), TIMEOUT_MS);
        QVERIFY(!CardEnabled("chatModelChoiceSonnet"));
        texts = CardTexts("chatModelPopup");
        QVERIFY2(texts.contains("Answer the dialog first."),
                 qPrintable(texts.join(" | ")));
    }

    // `switching` of the status: the button says it, nothing else can be
    // chosen, a question waits in the terminal, a refusal is an error of the
    // chat, a change is said to the screen reader.
    void TheSwitchShowsInTheBarAndTheCard() {
        const testing::Announcements announcements;
        Boot({{"open", Result(ModelSnapshot())},
              {"setModel", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        // The card has "Answer in terminal": a chat alone would give its
        // place to the terminal. Wider, so that the chat keeps the width of
        // its footer with the terminal beside it.
        Window()->setWidth(1600);
        AddTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QSignalSpy activated(PanelByInstance("list"), SIGNAL(activated()));
        const auto publish = [this](int rev, const QJsonObject& change,
                                    const QString& state = "idle",
                                    const QString& model = "Opus 5.6") {
            QJsonObject status = ModelStatus(state);
            status["rev"] = rev;
            status["modelName"] = model;
            if (!change.isEmpty()) {
                status["switching"] = change;
            }
            Publish(ONE + ".status", status);
        };
        publish(2, Switching("model", "sonnet", "pending"));
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterModelText"),
                                  QString("Switching to Sonnet…"), TIMEOUT_MS);
        QCOMPARE(NameOf("chatFooterModel"),
                 QString("Model Opus 5.6, effort High, Switching to Sonnet…"));
        QVERIFY(testing::SaveSnapshot(Window(), "pending"));
        OpenModelCard();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!CardEnabled("chatModelChoiceHaiku"));
        QVERIFY(!CardEnabled("chatEffort_low"));
        ClickInModelCard("chatEffort_low");
        Barrier();
        QVERIFY(Calls("setEffort").isEmpty());
        const QString question = "A dialog is open in the terminal";
        publish(3, Switching("model", "sonnet", "waiting", question),
                "blocked");
        QTRY_VERIFY_WITH_TIMEOUT(InModelCard("chatModelAnswer") != nullptr,
                                 TIMEOUT_MS);
        QCOMPARE(TextOfItem(InModelCard("chatModelWaiting")), question);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterModelText"),
                                  QString("Waiting in terminal"), TIMEOUT_MS);
        NextFrame();
        QVERIFY(testing::SaveSnapshot(Window(), "waiting"));
        ClickInModelCard("chatModelAnswer");
        QTRY_COMPARE_WITH_TIMEOUT(activated.count(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed("chatModelPopup"), TIMEOUT_MS);
        publish(4, Switching("model", "sonnet", "failed", "No such model"));
        const QString refused = "Model not changed: No such model";
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatActionError"), refused,
                                  TIMEOUT_MS);
        QCOMPARE(announcements.PolitenessOf(refused),
                 QAccessible::AnnouncementPoliteness::Assertive);
        QCOMPARE(announcements.CountOf(refused), 1);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterModelText"),
                                  QString("Opus 5.6 · High"), TIMEOUT_MS);
        publish(5, Switching("model", "sonnet", "pending"));
        publish(6, {}, "idle", "Sonnet 5.6");
        QTRY_VERIFY_WITH_TIMEOUT(
            announcements.Texts().contains("Model changed to Sonnet 5.6"),
            TIMEOUT_MS);
    }

    // The command itself fails: the reason is where the errors of the chat are.
    void ASwitchThatTheBackendRefusesSaysWhy() {
        Boot({{"open", Result(ModelSnapshot())},
              {"setModel", Failure("Claude is working")}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        OpenModelCard();
        ClickInModelCard("chatModelChoiceHaiku");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            TextOf("chatActionError"),
            QString("Model not changed: Claude is working"), TIMEOUT_MS);
    }

    // The answer came while the person was at another session: it is said to
    // them when they are back, once.
    void ARefusalOfAChoiceIsSaidAfterAVisitToAnotherSession() {
        Boot({{"open", Result(ModelSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        // The chat of the session before may still be the one that is loaded.
        const auto visit = [this](const QString& id) {
            const qsizetype before = Calls("open").size();
            Select(id);
            QTRY_COMPARE_WITH_TIMEOUT(Calls("open").size(), before + 1,
                                      TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(
                Model() != nullptr && Model()->property("loaded").toBool(),
                TIMEOUT_MS);
        };
        Open();
        OpenModelCard();
        ClickInModelCard("chatModelChoiceSonnet");
        QTRY_COMPARE_WITH_TIMEOUT(Calls("setModel").size(), 1, TIMEOUT_MS);
        visit(TWO);
        QJsonObject snapshot = ModelSnapshot();
        QJsonObject status = ModelStatus();
        status["switching"] =
            Switching("model", "sonnet", "failed", "No such model");
        snapshot["status"] = status;
        Answers({{"open", Result(snapshot)}});
        visit(ONE);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatActionError"),
                                  QString("Model not changed: No such model"),
                                  TIMEOUT_MS);
        visit(TWO);
        QCOMPARE(In("chatActionError")->property("text").toString(), QString());
        visit(ONE);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterModel")), TIMEOUT_MS);
        QCOMPARE(In("chatActionError")->property("text").toString(), QString());
    }

    // The backend keeps a refused switch: a chat that is opened afterwards
    // did not see it go and says nothing of it.
    void ARefusalOfBeforeTheChatWasOpenedIsNotSaid() {
        const testing::Announcements announcements;
        const QJsonObject refused =
            Switching("model", "sonnet", "failed", "No such model");
        QJsonObject snapshot = ModelSnapshot();
        QJsonObject status = ModelStatus();
        status["switching"] = refused;
        snapshot["status"] = status;
        Boot({{"open", Result(snapshot)}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        // The barrier: the next status, with the same refusal, is shown.
        status["effort"] = "low";
        status["rev"] = 2;
        Publish(ONE + ".status", status);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterModelText"),
                                  QString("Opus 5.6 · Low"), TIMEOUT_MS);
        QCOMPARE(In("chatActionError")->property("text").toString(), QString());
        QCOMPARE(announcements.CountOf("Model not changed: No such model"), 0);
    }

    // A status that changes something else leaves the keyboard where it is.
    void AStatusLeavesTheKeyboardOnTheChoice_data() {
        QTest::addColumn<QString>("state");
        QTest::addColumn<Qt::Key>("key");
        QTest::addColumn<QString>("choice");
        QTest::newRow("a model")
            << "idle" << Qt::Key_Down << "chatModelChoiceSonnet";
        QTest::newRow("a level")
            << "working" << Qt::Key_Left << "chatEffort_medium";
    }
    void AStatusLeavesTheKeyboardOnTheChoice() {
        QFETCH(QString, state);
        QFETCH(Qt::Key, key);
        QFETCH(QString, choice);
        Boot({{"open", Result(ModelSnapshot(state))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        TabTo("chatFooterModel");
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(
            HasKeyboard(state == "idle" ? "chatModelChoiceOpus"
                                        : "chatEffort_high"),
            TIMEOUT_MS);
        QTest::keyClick(Window(), key);
        QVERIFY(HasKeyboard(choice));
        QJsonObject status = ModelStatus(state);
        QJsonObject context = status["context"].toObject();
        context["usedPercentage"] = 71;
        status["context"] = context;
        status["rev"] = 2;
        Publish(ONE + ".status", status);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterContextText"),
                                  QString("71%"), TIMEOUT_MS);
        // What the status put off is done by the next frame.
        NextFrame();
        QVERIFY(HasKeyboard(choice));
    }

    // The choices under the keyboard go with another model or another list:
    // the keyboard stays in the card.
    void TheKeyboardStaysInTheCardWhenTheChoicesGo() {
        Boot({{"open", Result(ModelSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        TabTo("chatFooterModel");
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chatModelChoiceOpus"),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Down);
        QVERIFY(HasKeyboard("chatModelChoiceSonnet"));
        // Only the list of models changes.
        QJsonObject status = ModelStatus();
        status["models"] = QJsonArray{"opus", "haiku"};
        status["rev"] = 2;
        Publish(ONE + ".status", status);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chatModelChoiceOpus"),
                                 TIMEOUT_MS);
        for (int press = 0; press < 8 && !HasKeyboard("chatEffort_high");
             ++press) {
            QTest::keyClick(Window(), Qt::Key_Down);
        }
        QVERIFY(HasKeyboard("chatEffort_high"));
        // A model with no effort: the levels go.
        status["modelName"] = "Haiku 4.5";
        status.remove("efforts");
        status.remove("effort");
        status["rev"] = 3;
        Publish(ONE + ".status", status);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chatModelChoiceHaiku"),
                                 TIMEOUT_MS);
    }

    void AQuestionOfTheSwitchHasTheKeyboard_data() {
        QTest::addColumn<bool>("open");
        QTest::addRow("the card is open") << true;
        QTest::addRow("the card opens") << false;
    }

    void AQuestionOfTheSwitchHasTheKeyboard() {
        QFETCH(bool, open);
        QJsonObject status = ModelStatus("blocked");
        status["switching"] =
            Switching("model", "sonnet", open ? "pending" : "waiting");
        QJsonObject snapshot = ModelSnapshot();
        snapshot["status"] = status;
        Boot({{"open", Result(snapshot)}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QSignalSpy activated(PanelByInstance("list"), SIGNAL(activated()));
        TabTo("chatFooterModel");
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(CardOpen("chatModelPopup"), TIMEOUT_MS);
        if (open) {
            status["switching"] = Switching("model", "sonnet", "waiting");
            status["rev"] = 2;
            Publish(ONE + ".status", status);
        }
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chatModelAnswer"), TIMEOUT_MS);
        QVERIFY(
            InModelCard("chatModelAnswer")->property("visualFocus").toBool());
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(activated.count(), 1, TIMEOUT_MS);
    }

    // A working session opens the card on the effort: the repeats of the
    // Enter that opened it choose nothing.
    void AHeldEnterLeavesTheCardOpen() {
        Boot({{"open", Result(ModelSnapshot("working"))},
              {"setEffort", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        TabTo("chatFooterModel");
        QTest::keyPress(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chatEffort_high"), TIMEOUT_MS);
        for (const Qt::Key key : {Qt::Key_Return, Qt::Key_Enter}) {
            QKeyEvent repeat(QEvent::KeyPress, key, Qt::NoModifier, QString(),
                             true);
            QCoreApplication::sendEvent(Window(), &repeat);
        }
        QTest::keyRelease(Window(), Qt::Key_Return);
        Barrier();
        QVERIFY(CardOpen("chatModelPopup"));
        QVERIFY(Calls("setEffort").isEmpty());
        // A press of its own chooses.
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("setEffort").size(), 1, TIMEOUT_MS);
    }

    void TheModelCardIsDrivenByTheKeyboard() {
        Boot({{"open", Result(ModelSnapshot())},
              {"setModel", Result(QJsonValue())},
              {"setEffort", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        TabTo("chatFooterModel");
        const auto press = [this](Qt::Key key) {
            QTest::keyClick(Window(), key);
        };
        const auto open = [&] {
            QTRY_VERIFY_WITH_TIMEOUT(In("chatFooterModel")->hasActiveFocus(),
                                     TIMEOUT_MS);
            press(Qt::Key_Return);
            QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chatModelChoiceOpus"),
                                     TIMEOUT_MS);
        };
        open();
        press(Qt::Key_Up);
        QVERIFY(HasKeyboard("chatModelChoiceFable"));
        press(Qt::Key_Down);
        press(Qt::Key_Down);
        QVERIFY(HasKeyboard("chatModelChoiceSonnet"));
        press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed("chatModelPopup"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("setModel").size(), 1, TIMEOUT_MS);
        QCOMPARE(Asked("setModel").first().value("model").toString(),
                 QString("sonnet"));
        open();
        // Opus, Sonnet, Haiku, Default, the level of now.
        for (int step = 0; step < 4; ++step) {
            press(Qt::Key_Down);
        }
        QVERIFY(HasKeyboard("chatEffort_high"));
        press(Qt::Key_Right);
        QVERIFY(HasKeyboard("chatEffort_xhigh"));
        press(Qt::Key_Left);
        press(Qt::Key_Left);
        QVERIFY(HasKeyboard("chatEffort_medium"));
        NextFrame();
        QVERIFY(testing::SaveSnapshot(Window(), "effort_focus"));
        press(Qt::Key_Up);
        QVERIFY(HasKeyboard("chatModelChoiceDefault"));
        press(Qt::Key_Down);
        press(Qt::Key_Left);
        press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed("chatModelPopup"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("setEffort").size(), 1, TIMEOUT_MS);
        QCOMPARE(Asked("setEffort").first().value("effort").toString(),
                 QString("medium"));
        open();
        press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed("chatModelPopup"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatFooterModel")->hasActiveFocus(),
                                 TIMEOUT_MS);
        // Work that starts takes the rows away: the keyboard goes to the
        // levels.
        open();
        QJsonObject status = ModelStatus("working");
        status["rev"] = 2;
        Publish(ONE + ".status", status);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chatEffort_high"), TIMEOUT_MS);
        // The button goes: so does the card, and the input takes the keyboard.
        status.remove("modelName");
        status["rev"] = 3;
        Publish(ONE + ".status", status);
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed("chatModelPopup"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
    }

    // An agent that lists no models: the model is text, not a button.
    void AnAgentWithNoModelsShowsTheModelAsText() {
        Boot({{"open", Result(BarSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterModel")), TIMEOUT_MS);
        WaitForBar();
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatFooterModelText"),
                                  QString("Opus 5.6 · High"), TIMEOUT_MS);
        // The buttons are placed by the words they have now: none lies on
        // another or beyond the bar.
        const auto right = [this](const char* name) {
            return In(name)->x() + In(name)->width();
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            right("chatFooterContext") <= In("chatFooterUsage")->x() &&
                right("chatFooterUsage") <= In("chatFooter")->width() + 0.5,
            TIMEOUT_MS);
        QCOMPARE(In("chatFooterModel")->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::NoFocus));
        ClickWhenStill(In("chatFooterModel"));
        Barrier();
        QVERIFY(!Panel()
                     ->findChild<QObject*>("chatModelPopup")
                     ->property("visible")
                     .toBool());
    }

    // In a narrow panel the card is no wider than the bar and the levels wrap;
    // with a large font it scrolls to what has the keyboard. Pictures:
    // ROOST_TEST_SNAPSHOTS.
    void TheModelCardFitsThePanel_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("scene");
        for (const bool dark : {false, true}) {
            for (const char* scene : {"wide", "narrow", "bigfont"}) {
                QTest::addRow("%s %s", dark ? "dark" : "light", scene)
                    << dark << QString(scene);
            }
        }
    }

    void TheModelCardFitsThePanel() {
        QFETCH(bool, dark);
        QFETCH(QString, scene);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (dark) {
            UseDarkTheme(themeFile, settings);
        }
        if (scene == "bigfont") {
            settings["uiFontSize"] = 26;
        }
        QVERIFY(WriteSettings(settings));
        Boot({{"open", Result(ModelSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        if (scene == "narrow") {
            Window()->resize(585, Window()->height());
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() < 300, TIMEOUT_MS);
        } else if (scene == "bigfont") {
            Window()->resize(1400, 800);
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() > 700, TIMEOUT_MS);
        }
        TabTo("chatFooterModel");
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(HasKeyboard("chatModelChoiceOpus"),
                                 TIMEOUT_MS);
        QObject* card = Panel()->findChild<QObject*>("chatModelPopup");
        auto* view = card->property("contentItem").value<QQuickItem*>();
        QVERIFY(card->property("width").toDouble() <=
                In("chatFooter")->width() + 0.5);
        const auto inView = [&](const QString& name) {
            QQuickItem* item = InModelCard(name);
            return item != nullptr &&
                   item->mapToItem(view, QPointF()).y() >= 0 &&
                   item->mapToItem(view, QPointF(0, item->height())).y() <=
                       view->height() + 0.5 &&
                   item->mapToItem(view, QPointF(item->width(), 0)).x() <=
                       view->width() + 0.5;
        };
        QTRY_VERIFY_WITH_TIMEOUT(inView("chatModelChoiceOpus"), TIMEOUT_MS);
        NextFrame();
        const QString step =
            QStringLiteral("%1-%2").arg(dark ? "dark" : "light", scene);
        QVERIFY(testing::SaveSnapshot(Window(), step));
        for (int press = 0; press < 4; ++press) {
            QTest::keyClick(Window(), Qt::Key_Down);
        }
        QVERIFY(HasKeyboard("chatEffort_high"));
        QTRY_VERIFY_WITH_TIMEOUT(inView("chatEffort_high"), TIMEOUT_MS);
        for (const char* level : {"low", "auto"}) {
            QQuickItem* item =
                InModelCard(QStringLiteral("chatEffort_") + level);
            QVERIFY(item->mapToItem(view, QPointF()).x() >= 0);
            QVERIFY(item->mapToItem(view, QPointF(item->width(), 0)).x() <=
                    view->width() + 0.5);
        }
        NextFrame();
        QVERIFY(testing::SaveSnapshot(Window(), step + "-effort"));
    }

    // The status line of Claude Code is off by default: not shown, and the
    // backend is told no width, so it does not run the command. The setting
    // turns it on and off again.
    void TheStatusLineIsShownOnlyWithItsSetting() {
        const QJsonArray rows = OneRow({Span("main ", 2), Span("3 changed")});
        Boot({{"open", Result(WithStatusLine(StatusLineOf(rows)))},
              {"columns", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatInput")), TIMEOUT_MS);
        QVERIFY(!In("chatStatusLine")->isVisible());
        ShowStatusLine();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatStatusLine")), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Calls("columns").isEmpty(), TIMEOUT_MS);
        const auto last = [this] {
            return Calls("columns")
                .last()
                .value("args")
                .toObject()
                .value("columns")
                .toInt();
        };
        QVERIFY(last() > 10);
        // The first call was not 0 or a narrow 1: off sent nothing.
        QVERIFY(Calls("columns")
                    .first()
                    .value("args")
                    .toObject()
                    .value("columns")
                    .toInt() > 10);
        ShowStatusLine(false);
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatStatusLine")->isVisible(),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(last(), 0, TIMEOUT_MS);
    }

    void TheBarIsDrawnInTheLightAndTheDarkTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("scene");
        for (const char* scene :
             {"idle", "context", "usage", "near", "nearcard", "narrow",
              "narrownear", "bigfont", "bigcard", "focus"}) {
            for (const bool dark : {false, true}) {
                QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(
                    dark ? "dark" : "light", scene)))
                    << dark << QString(scene);
            }
        }
    }

    // The pictures of the bar and of its cards, for the eyes.
    void TheBarIsDrawnInTheLightAndTheDarkTheme() {
        QFETCH(bool, dark);
        QFETCH(QString, scene);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            settings["theme"] = "test";
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        if (scene == "bigfont" || scene == "bigcard") {
            settings["uiFontSize"] = 26;
        }
        QVERIFY(WriteSettings(settings));
        const bool near = scene.contains("near");
        QJsonObject snapshot = BarSnapshot(near ? 86 : 66, near ? 96 : 4);
        if (scene == "bigfont" || scene == "narrow") {
            QJsonObject status = snapshot["status"].toObject();
            status["work"] = BackgroundWork();
            snapshot["status"] = status;
        }
        Boot({{"open", Result(snapshot)}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        if (scene.startsWith("narrow")) {
            Window()->resize(585, 600);
        } else if (scene == "bigfont" || scene == "bigcard") {
            Window()->resize(1300, 1000);
        } else {
            Window()->resize(1060, 620);
        }
        SetBarClock();
        NextFrame();
        NextFrame();
        if (scene == "focus") {
            TabTo("chatFooterContext");
            if (QTest::currentTestFailed()) {
                return;
            }
        }
        const char* button =
            scene == "context" || scene == "nearcard" || scene == "bigcard"
                ? "chatFooterContext"
            : scene == "usage" ? "chatFooterUsage"
                               : nullptr;
        if (button != nullptr) {
            ClickWhenStill(In(button));
            QTRY_VERIFY_WITH_TIMEOUT(
                CardOpen(scene == "usage" ? "chatUsagePopup"
                                          : "chatContextPopup"),
                TIMEOUT_MS);
        }
        NextFrame();
        NextFrame();
        QVERIFY(SaveCapture(
            QStringLiteral("%1-%2").arg(scene, dark ? "dark" : "light")));
    }

    // The list opens from the footer by Enter, shows a row per entry in
    // sections, moves by Up and Down, and Enter scrolls the feed to the call
    // of the row under the cursor and closes it, the keyboard back on the
    // button.
    void TheWorkListIsDrivenByTheKeys() {
        Boot({{"open", Result(WorkSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 140, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        OpenWorkList("chatFooterAgents");
        QTRY_COMPARE_WITH_TIMEOUT(
            WorkTexts("chatWorkTitle"),
            (QStringList{"Review the diff", "Write the tests"}), TIMEOUT_MS);
        QCOMPARE(WorkTexts("chatWorkMeta"),
                 (QStringList{"reviewer · foreground · Read /src/main.cpp",
                              "agent · background"}));
        QCOMPARE(WorkCursor(), 0);
        QVERIFY(testing::SaveSnapshot(Window(), "work_list"));
        QTest::keyClick(Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(WorkCursor(), 1, TIMEOUT_MS);
        // The cursor stops at the last row.
        QTest::keyClick(Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(WorkCursor(), 1, TIMEOUT_MS);
        // Escape gives the keyboard back to the button.
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!WorkOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatFooterAgents")->hasActiveFocus(),
                                 TIMEOUT_MS);
        // The first row of the other button, the shell that failed.
        OpenWorkList("chatFooterTasks");
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!WorkOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(120)), TIMEOUT_MS);
        QVERIFY(!Shown(RowItem(0)));
    }

    // Enter on a subagent of the list shows its chat in place of the session's:
    // no input, the keyboard on the feed, the session not counted as seen. Esc
    // and the button go back, with the draft as it was. A call of the feed has
    // a button for its subagent too.
    void TheChatOfASubagentIsShownInPlaceOfTheSessions() {
        const QJsonObject own = Result(WorkSnapshot());
        QJsonObject call = Tool(1, "completed");
        call["name"] = "Bash";
        call["output"] = "42 tests passed";
        QJsonObject snapshot =
            Snapshot({Message(0, "user", "Write the tests of the parser."),
                      call, Message(2, "assistant", "The tests are written.")},
                     "working");
        QJsonObject status = BarSnapshot()["status"].toObject();
        status["state"] = "working";
        snapshot["status"] = status;
        const QJsonObject other = Result(snapshot);
        const auto lastOpened = [this] {
            const QList<QJsonObject> calls = Calls("open");
            return calls.isEmpty() ? QString()
                                   : calls.last()
                                         .value("args")
                                         .toObject()
                                         .value("session")
                                         .toString();
        };
        Boot({{"open", own}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 140, TIMEOUT_MS);
        QVERIFY(!Shown(In("chatSubagentHead")));
        In("chatInput")->setProperty("text", "a draft");
        OpenWorkList("chatFooterAgents");
        QTest::keyClick(Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(WorkCursor(), 1, TIMEOUT_MS);
        Answers({{"open", other}});
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 3, TIMEOUT_MS);
        QCOMPARE(lastOpened(), ONE + "--t0");
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatSubagentHead")), TIMEOUT_MS);
        QCOMPARE(TextOf("chatSubagentTitle"), "Subagent: Write the tests");
        QVERIFY(!In("chatInput")->isVisible());
        QVERIFY(!Panel()->property("showsSession").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(Feed()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "subagent"));
        // Its context is shown, with no way to compact: that is typed into the
        // input of the session.
        WaitForBar();
        ClickWhenStill(In("chatFooterContext"));
        QTRY_VERIFY_WITH_TIMEOUT(CardOpen("chatContextPopup"), TIMEOUT_MS);
        QVERIFY(!In("chatContextCompact")->isVisible());
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(CardClosed("chatContextPopup"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Feed()->hasActiveFocus(), TIMEOUT_MS);

        Answers({{"open", own}});
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 140, TIMEOUT_MS);
        QCOMPARE(lastOpened(), ONE);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(In("chatInput")->property("text").toString(), "a draft");
        QVERIFY(!In("chatSubagentHead")->isVisible());

        // From the call in the feed, and back by the button.
        QJsonObject agent = Tool(140, "pending");
        agent["name"] = "Agent";
        agent["title"] = "Review the diff";
        Publish(ONE + ".items", {{"rev", 2}, {"items", QJsonArray{agent}}});
        QTRY_VERIFY_WITH_TIMEOUT(SubagentButton() != nullptr && FeedAtEnd(),
                                 TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "subagent_call"));
        Answers({{"open", other}});
        // The feed may have the row and still move it to its place.
        ClickWhenStill(SubagentButton());
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 3, TIMEOUT_MS);
        QCOMPARE(lastOpened(), ONE + "--t140");
        QCOMPARE(TextOf("chatSubagentTitle"), "Subagent: Review the diff");
        Answers({{"open", own}});
        ClickWhenStill(In("chatSubagentBack"));
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 140, TIMEOUT_MS);

        // Another session is shown with its own chat.
        Answers({{"open", other}});
        OpenWorkList("chatFooterAgents");
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(lastOpened(), ONE + "--t60", TIMEOUT_MS);
        Open(TWO);
        QTRY_COMPARE_WITH_TIMEOUT(lastOpened(), TWO, TIMEOUT_MS);
        QVERIFY(!In("chatSubagentHead")->isVisible());
    }

    // In a narrow panel the word that the main chat waits leaves half of the
    // line to the title, and both end inside the panel.
    void TheHeadOfASubagentFitsANarrowPanel_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }
    void TheHeadOfASubagentFitsANarrowPanel() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            QVERIFY(QDir().mkpath(Dir_->filePath("config")));
            QFile file(Dir_->filePath("config/settings.json"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QJsonDocument(QJsonObject{{"theme", "test"}}).toJson());
            file.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        QJsonObject agent = Tool(1, "pending");
        agent["name"] = "Agent";
        agent["title"] =
            "Review the diff of the parser and of everything that calls it";
        Boot({{"open", Result(Snapshot({Message(0, "user", "Go"), agent}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 2, TIMEOUT_MS);
        Window()->resize(640, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() < 330, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SubagentButton() != nullptr, TIMEOUT_MS);
        ClickWhenStill(SubagentButton());
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatSubagentHead")), TIMEOUT_MS);
        Api_->Bus().Publish("session.stateChanged",
                            QJsonObject{{"agent", "fixchat"},
                                        {"id", ONE},
                                        {"state", "blocked"},
                                        {"title", "Chat fc-1"},
                                        {"cwd", "/"}});
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatSubagentWaiting")), TIMEOUT_MS);
        const QQuickItem* head = In("chatSubagentHead");
        QTRY_VERIFY_WITH_TIMEOUT(
            In("chatSubagentTitle")->width() >= head->width() / 3 &&
                In("chatSubagentWaiting")->x() +
                        In("chatSubagentWaiting")->width() <=
                    head->width() + 0.5,
            TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), dark ? "dark" : "light"));
    }

    // With room beside the column of the feed the running subagents are in a
    // window there and not in the footer; without it they are in the footer.
    // The window is driven by the keys, and one that goes away with the
    // keyboard in it gives it to the input.
    void TheSubagentsAreInAWindowBesideTheFeedWhenThereIsRoom_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }
    void TheSubagentsAreInAWindowBesideTheFeedWhenThereIsRoom() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            QVERIFY(QDir().mkpath(Dir_->filePath("config")));
            QFile file(Dir_->filePath("config/settings.json"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QJsonDocument(QJsonObject{{"theme", "test"}}).toJson());
            file.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        Boot({{"open", Result(WorkSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 140, TIMEOUT_MS);
        const auto beside = [this] { return Shown(In("chatSubagentsWindow")); };
        const auto list = [this] {
            const QList<QQuickItem*> lists = ItemsNamed("chatSubagentsList");
            return lists.isEmpty() ? nullptr : lists.first();
        };
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterAgents")), TIMEOUT_MS);
        QVERIFY(!beside());
        const int narrow = Window()->width();
        Window()->resize(1700, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(beside(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatFooterAgents")->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(In("chatFooterTasks")->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(
            WorkTexts("chatWorkTitle"),
            (QStringList{"Review the diff", "Write the tests"}), TIMEOUT_MS);
        // Beside the column, inside the feed, as high as its rows.
        const QRectF frame =
            In("chatSubagentsWindow")
                ->mapRectToItem(Feed(),
                                In("chatSubagentsWindow")->boundingRect());
        const qreal columnEnd = Feed()->property("columnLeft").toReal() +
                                Feed()->property("column").toReal();
        QVERIFY(frame.left() >= columnEnd);
        QVERIFY(frame.right() < Feed()->width());
        QVERIFY(frame.height() > 2 * WORK_ROW_HEIGHT);
        QVERIFY(frame.height() < 3 * WORK_ROW_HEIGHT);
        QVERIFY(testing::SaveSnapshot(Window(), dark ? "dark" : "light"));

        // Tab goes from the feed to the window.
        Feed()->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(Feed()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(
            testing::SaveSnapshot(Window(), dark ? "feed_dark" : "feed_light"));
        for (int press = 0; press < 12 && !list()->hasActiveFocus(); ++press) {
            QTest::keyClick(Window(), Qt::Key_Tab);
        }
        QTRY_VERIFY_WITH_TIMEOUT(list()->hasActiveFocus(), TIMEOUT_MS);
        const auto cursor = [&] {
            return list()->property("currentIndex").toInt();
        };
        QTest::keyClick(Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(cursor(), 1, TIMEOUT_MS);
        QVERIFY(
            testing::SaveSnapshot(Window(), dark ? "keys_dark" : "keys_light"));

        // A new step of a subagent leaves the cursor on its entry, and a long
        // list where it was scrolled to.
        const auto publish = [&](int rev, const QString& step, int more) {
            QJsonArray work = BackgroundWork();
            QJsonObject first = work.first().toObject();
            first["step"] = step;
            work[0] = first;
            for (int at = 0; at < more; ++at) {
                work.append(QJsonObject{
                    {"id", QString("more%1").arg(at)},
                    {"kind", "agent"},
                    {"background", true},
                    {"title", QString("Read a long list of files, part %1, "
                                      "and say what each is for")
                                  .arg(at)},
                    {"startedAt", NOW_MS}});
            }
            Publish(ONE + ".status",
                    QJsonObject{
                        {"rev", rev}, {"state", "working"}, {"work", work}});
        };
        const auto step = [&] { return WorkTexts("chatWorkMeta").join('|'); };
        publish(2, "Step two", 0);
        QTRY_VERIFY_WITH_TIMEOUT(step().contains("Step two"), TIMEOUT_MS);
        QCOMPARE(cursor(), 1);
        publish(3, "Step three", 18);
        QTRY_COMPARE_WITH_TIMEOUT(list()->property("count").toInt(), 20,
                                  TIMEOUT_MS);
        for (int press = 0; press < 14; ++press) {
            QTest::keyClick(Window(), Qt::Key_Down);
        }
        QTRY_COMPARE_WITH_TIMEOUT(cursor(), 15, TIMEOUT_MS);
        const auto scrolled = [&] {
            return list()->property("contentY").toDouble();
        };
        // The list follows the cursor in its next frames: it rests when the row
        // of the cursor is whole in view.
        QTRY_VERIFY_WITH_TIMEOUT(
            scrolled() + list()->height() >= 16 * WORK_ROW_HEIGHT, TIMEOUT_MS);
        QVERIFY(
            testing::SaveSnapshot(Window(), dark ? "long_dark" : "long_light"));
        const double before = scrolled();
        QSignalSpy replaced(list(), SIGNAL(modelChanged()));
        publish(4, "Step four", 18);
        QTRY_COMPARE_WITH_TIMEOUT(replaced.count(), 1, TIMEOUT_MS);
        QCOMPARE(cursor(), 15);
        QCOMPARE(scrolled(), before);
        publish(5, "Step five", 0);
        QTRY_COMPARE_WITH_TIMEOUT(list()->property("count").toInt(), 2,
                                  TIMEOUT_MS);
        // The entry of the cursor is gone: the first one.
        QCOMPARE(cursor(), 0);
        QTest::keyClick(Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(cursor(), 1, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatSubagentTitle"),
                                  QString("Subagent: Write the tests"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Feed()->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);

        // The room goes: back to the footer, the keyboard to the input.
        QTRY_VERIFY_WITH_TIMEOUT(beside(), TIMEOUT_MS);
        list()->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(list()->hasActiveFocus(), TIMEOUT_MS);
        Window()->resize(narrow, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(!beside(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatFooterAgents")), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);

        // The last subagent ends: no empty window.
        Window()->resize(1700, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(beside(), TIMEOUT_MS);
        list()->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(list()->hasActiveFocus(), TIMEOUT_MS);
        Publish(ONE + ".status", {{"rev", 2}, {"state", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(!beside(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
    }

    // The button of a finished subagent is a stop of Tab between its pill and
    // the next one, both ways, and Enter opens the chat.
    void TabReachesTheButtonOfAFinishedSubagent() {
        QJsonObject agent = FoldedRead(1);
        agent["name"] = "Agent";
        agent["title"] = "Review the diff";
        Boot({{"open",
               Result(Snapshot({FoldedRead(0), agent, FoldedRead(2)}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 3, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(2)), TIMEOUT_MS);
        const auto focused = [this] {
            const QQuickItem* item = Window()->activeFocusItem();
            return item == nullptr ? QString() : item->objectName();
        };
        const auto press = [this](Qt::Key key,
                                  Qt::KeyboardModifiers with = {}) {
            QTest::keyClick(Window(), key, with);
        };
        Feed()->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(Feed()->hasActiveFocus(), TIMEOUT_MS);
        press(Qt::Key_Tab);
        QCOMPARE(FocusedPill(), 0);
        press(Qt::Key_Tab);
        QCOMPARE(focused(), "chatToolPill");
        press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(SubagentButton() != nullptr, TIMEOUT_MS);
        press(Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(focused(), "chatToolSubagent", TIMEOUT_MS);
        press(Qt::Key_Tab);
        QCOMPARE(FocusedPill(), 2);
        press(Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(focused(), "chatToolSubagent");
        press(Qt::Key_Backtab, Qt::ShiftModifier);
        QCOMPARE(focused(), "chatToolPill");
        press(Qt::Key_Tab);
        QCOMPARE(focused(), "chatToolSubagent");
        press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(TextOf("chatSubagentTitle"),
                                  QString("Subagent: Review the diff"),
                                  TIMEOUT_MS);
    }

    // Each button opens its own list: the subagents, or the shells and the
    // monitors, the latter in sections.
    void EachWorkButtonOpensItsOwnList_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void EachWorkButtonOpensItsOwnList() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            QVERIFY(QDir().mkpath(Dir_->filePath("config")));
            QFile file(Dir_->filePath("config/settings.json"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QJsonDocument(QJsonObject{{"theme", "test"}}).toJson());
            file.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        Boot({{"open", Result(WorkSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 140, TIMEOUT_MS);
        OpenWorkList("chatFooterAgents");
        QTRY_COMPARE_WITH_TIMEOUT(
            WorkTexts("chatWorkTitle"),
            (QStringList{"Review the diff", "Write the tests"}), TIMEOUT_MS);
        QCOMPARE(WorkList()->property("count").toInt(), 2);
        // The picture is of a popup that has its height: SaveSnapshot then
        // waits for a swapped frame.
        QTRY_COMPARE_WITH_TIMEOUT(WorkContentHeight(), 2 * WORK_ROW_HEIGHT,
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(WorkPopupFits(), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(),
                                      dark ? "agents-dark" : "agents-light"));
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!WorkOpen(), TIMEOUT_MS);
        OpenWorkList("chatFooterTasks");
        QTRY_COMPARE_WITH_TIMEOUT(
            WorkTexts("chatWorkTitle"),
            (QStringList{"make check", "npm run dev", "CI of the PR"}),
            TIMEOUT_MS);
        QCOMPARE(WorkTexts("chatWorkMeta"),
                 (QStringList{"exit 2", "running", "running"}));
        QTRY_VERIFY_WITH_TIMEOUT(
            WorkContentHeight() > 3 * WORK_ROW_HEIGHT && WorkPopupFits(),
            TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(),
                                      dark ? "shells-dark" : "shells-light"));
    }

    // The shells and monitors list has headers only while its rows are of both
    // kinds; with shells alone it has none, and the popup is as high as rows.
    void AListOfOneKindOfRowsHasNoHeaders() {
        Boot({{"open", Result(WorkSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 140, TIMEOUT_MS);
        OpenWorkList("chatFooterTasks");
        QTRY_COMPARE_WITH_TIMEOUT(WorkList()->property("count").toInt(), 3,
                                  TIMEOUT_MS);
        // Two headers over the three rows.
        QTRY_VERIFY_WITH_TIMEOUT(WorkContentHeight() > 3 * WORK_ROW_HEIGHT,
                                 TIMEOUT_MS);
        // The monitor is gone: shells alone, no header on the list.
        const QJsonArray all = BackgroundWork();
        Publish(ONE + ".status", {{"rev", 2},
                                  {"state", "working"},
                                  {"work", QJsonArray{all.at(2), all.at(5)}}});
        QTRY_COMPARE_WITH_TIMEOUT(WorkList()->property("count").toInt(), 2,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(WorkContentHeight(), 2 * WORK_ROW_HEIGHT,
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(WorkPopupFits(), TIMEOUT_MS);
    }

    // The list that follows one with headers is as high as its own rows.
    void TheListThatFollowsOneWithHeadersFitsItsRows() {
        Boot({{"open", Result(WorkSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 140, TIMEOUT_MS);
        OpenWorkList("chatFooterTasks");
        QTRY_VERIFY_WITH_TIMEOUT(
            WorkContentHeight() > 3 * WORK_ROW_HEIGHT && WorkPopupFits(),
            TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!WorkOpen(), TIMEOUT_MS);
        OpenWorkList("chatFooterAgents");
        QTRY_COMPARE_WITH_TIMEOUT(WorkList()->property("count").toInt(), 2,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(WorkContentHeight(), 2 * WORK_ROW_HEIGHT,
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(WorkPopupFits(), TIMEOUT_MS);
    }

    // The cursor of the shells list goes over the border of its sections, from
    // the shells to the monitor and back.
    void TheShellsListCursorCrossesTheSectionBorder() {
        Boot({{"open", Result(WorkSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 140, TIMEOUT_MS);
        OpenWorkList("chatFooterTasks");
        QTRY_COMPARE_WITH_TIMEOUT(
            WorkTexts("chatWorkTitle"),
            (QStringList{"make check", "npm run dev", "CI of the PR"}),
            TIMEOUT_MS);
        QCOMPARE(WorkCursor(), 0);
        QTest::keyClick(Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(WorkCursor(), 1, TIMEOUT_MS);
        // The monitor, the first row of the second section.
        QTest::keyClick(Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(WorkCursor(), 2, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Up);
        QTRY_COMPARE_WITH_TIMEOUT(WorkCursor(), 1, TIMEOUT_MS);
        // Enter on the monitor shows its call.
        QTest::keyClick(Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(WorkCursor(), 2, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!WorkOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(100)), TIMEOUT_MS);
    }

    // Escape gives the keyboard back to the button that opened the list, and
    // the list is named by what it holds.
    void TheShellsListReturnsTheFocusAndIsNamedByItsKinds() {
        Boot({{"open", Result(WorkSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 140, TIMEOUT_MS);
        OpenWorkList("chatFooterTasks");
        QAccessibleInterface* shells = AccessibleOf(WorkList());
        QVERIFY(shells != nullptr);
        QCOMPARE(shells->text(QAccessible::Name),
                 QString("Shells and monitors"));
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!WorkOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatFooterTasks")->hasActiveFocus(),
                                 TIMEOUT_MS);
        OpenWorkList("chatFooterAgents");
        QAccessibleInterface* agents = AccessibleOf(WorkList());
        QVERIFY(agents != nullptr);
        QCOMPARE(agents->text(QAccessible::Name), QString("Subagents"));
    }

    // Escape and a click outside close the list; a click on a row acts as
    // Enter on it.
    void TheWorkListClosesByEscapeAndByAClickOutside() {
        Boot({{"open", Result(WorkSnapshot())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 140, TIMEOUT_MS);
        OpenWorkList("chatFooterAgents");
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!WorkOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatFooterAgents")->hasActiveFocus(),
                                 TIMEOUT_MS);
        // The click outside closes and scrolls nothing.
        OpenWorkList("chatFooterAgents");
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          QPoint(4, 4));
        QTRY_VERIFY_WITH_TIMEOUT(!WorkOpen(), TIMEOUT_MS);
        QVERIFY(FeedAtEnd());
        // A click on the row of the monitor shows its call.
        OpenWorkList("chatFooterTasks");
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatWorkRow").size(), 3,
                                  TIMEOUT_MS);
        QQuickItem* monitor = ItemsNamed("chatWorkRow").last();
        QTRY_VERIFY_WITH_TIMEOUT(monitor->height() > 0, TIMEOUT_MS);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          monitor
                              ->mapToScene(QPointF(monitor->width() / 2,
                                                   monitor->height() / 2))
                              .toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(!WorkOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(100)), TIMEOUT_MS);
        QVERIFY(!FeedAtEnd());
    }

    void AnswerInTerminalRunsTheCommandOfTheList() {
        QJsonArray items{Message(0, "user", "Do it"), Tool(1, "waiting")};
        Boot({{"open", Result(Snapshot(items, "blocked"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        // A chat alone would give its place to the terminal.
        AddTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QSignalSpy activated(PanelByInstance("list"), SIGNAL(activated()));
        // Two buttons: on the tool that waits and on the state line.
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatStateAnswer")), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            ItemsNamed("chatToolAnswer").size() == 1 &&
                Shown(ItemsNamed("chatToolAnswer").first()),
            TIMEOUT_MS);
        QCOMPARE(In("chatStateAnswer")->property("text").toString(),
                 QString("Answer in terminal"));
        QVERIFY(testing::SaveSnapshot(Window(), "answer"));
        Click(In("chatStateAnswer"));
        QTRY_COMPARE_WITH_TIMEOUT(activated.count(), 1, TIMEOUT_MS);
        Click(ItemsNamed("chatToolAnswer").first());
        QTRY_COMPARE_WITH_TIMEOUT(activated.count(), 2, TIMEOUT_MS);
        // The session stays the one of the chat; no approve or deny buttons.
        QCOMPARE(SelectedOf("list"), ONE);
        // The tool is answered: its button goes.
        Publish(ONE + ".items",
                {{"rev", 2}, {"items", QJsonArray{Tool(1, "completed")}}});
        QTRY_VERIFY_WITH_TIMEOUT(
            ItemsNamed("chatToolAnswer").isEmpty() ||
                !Shown(ItemsNamed("chatToolAnswer").first()),
            TIMEOUT_MS);
    }

    void AProblemOfTheSessionIsShownAboveTheFeed() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QVERIFY(!Shown(In("chatProblem")));
        Publish(ONE + ".status", {{"rev", 2},
                                  {"state", "idle"},
                                  {"problem", "history_read_failed"}});
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatProblem")), TIMEOUT_MS);
        QVERIFY(In("chatProblem")
                    ->findChild<QQuickItem*>()
                    ->property("text")
                    .toString()
                    .contains("history_read_failed"));
        QVERIFY(Panel()->mapFromItem(In("chatProblem"), QPointF(0, 0)).y() <
                Panel()->mapFromItem(Feed(), QPointF(0, 0)).y());
        QVERIFY(testing::SaveSnapshot(Window(), "problem"));
        // Gone with the problem.
        Publish(ONE + ".status", {{"rev", 3}, {"state", "idle"}});
        QTRY_VERIFY_WITH_TIMEOUT(!Shown(In("chatProblem")), TIMEOUT_MS);
    }

    void TheKeyboardWalksThePanelAndSurvivesItsButtons() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        // What the panel shows changing does not take the keyboard from the
        // list.
        QQuickItem* view = ListViewOf("list");
        view->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(view->hasActiveFocus(), TIMEOUT_MS);
        Publish(ONE + ".status", {{"rev", 2}, {"state", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatInterrupt"), TIMEOUT_MS);
        QVERIFY(!Panel()->hasActiveFocus());
        QVERIFY(view->hasActiveFocus());

        // The slot, as the focus commands of the layout give the panel the
        // keyboard, lands in the input.
        SlotByInstance("chat")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        Type("go");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        // Tab leaves the field and goes to Stop (the turn runs), then to Send,
        // with the ring; Enter presses it.
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInterrupt")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatSend")->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(In("chatSend")->property("visualFocus").toBool());
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        // The button turned itself off: the keyboard is not left nowhere.
        QTRY_VERIFY_WITH_TIMEOUT(!Enabled("chatSend"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        // Shift+Tab goes back through the panel to the feed, which has a ring.
        QTest::keyClick(Window(), Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(Feed()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(Shown(In("chatFeedRing")));

        // Send goes off under the keyboard: the state turns blocked.
        In("chatInput")->forceActiveFocus();
        Type("x");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInterrupt")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatSend")->hasActiveFocus(), TIMEOUT_MS);
        Publish(ONE + ".status",
                {{"rev", 3}, {"state", "blocked"}, {"detail", "input needed"}});
        QTRY_VERIFY_WITH_TIMEOUT(!Enabled("chatSend"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
    }

    void AnotherSessionClosesTheOldOneAndShowsOnlyItsItems() {
        Boot({{"open", Result(Snapshot(Messages(0, 2)))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open(ONE);
        QCOMPARE(Rows(), 2);
        Answers({{"open", Result(Snapshot(Messages(10, 3)))}});
        Select(TWO);
        QTRY_COMPARE_WITH_TIMEOUT(
            Verbs(), (QStringList{"open", "close", "open"}), TIMEOUT_MS);
        QCOMPARE(Calls("close").first().value("args").toObject(),
                 (QJsonObject{{"session", ONE}}));
        QCOMPARE(Calls("open").last().value("args").toObject(),
                 (QJsonObject{{"session", TWO}}));
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 3, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Texts().contains("Message number 12"),
                                 TIMEOUT_MS);
        // An event of the old session is not this one's.
        Publish(ONE + ".items",
                {{"rev", 2}, {"items", QJsonArray{Message(2, "user", "old")}}});
        Publish(
            TWO + ".items",
            {{"rev", 2}, {"items", QJsonArray{Message(13, "user", "new")}}});
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 4, TIMEOUT_MS);
        QVERIFY(!Texts().contains("old"));
    }

    // A picture pasted for one session does not go to the next one.
    void AnotherSessionDropsThePastedPictures() {
        Boot({{"open", Result(Snapshot(Messages(0, 2)))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open(ONE);
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        QImage red(8, 8, QImage::Format_RGB32);
        red.fill(Qt::red);
        QGuiApplication::clipboard()->setImage(red);
        Paste();
        QTRY_COMPARE_WITH_TIMEOUT(Thumbnails().size(), 1, TIMEOUT_MS);
        Select(TWO);
        QTRY_COMPARE_WITH_TIMEOUT(
            Verbs(), (QStringList{"open", "close", "open"}), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Thumbnails().isEmpty(), TIMEOUT_MS);
    }

    void AClosedPanelSendsClose() {
        Boot({{"open", Result(Snapshot(Messages(0, 2)))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QCOMPARE(Verbs(), (QStringList{"open"}));
        // The panel leaves the layout: the loader destroys it, and it closes
        // what it opened while its commands still have an owner.
        LayoutNode list;
        list.Instance = "list";
        list.Panel = LIST;
        Layout only;
        only.Root = std::move(list);
        Shell_->SetLayout(only);
        QTRY_COMPARE_WITH_TIMEOUT(Verbs(), (QStringList{"open", "close"}),
                                  TIMEOUT_MS);
        QCOMPARE(Calls("close").first().value("args").toObject(),
                 (QJsonObject{{"session", ONE}}));
    }

    void TheQueuedMoveOfTheKeyboardSurvivesTheDeathOfThePanel() {
        Boot({{"open", Result(Snapshot({}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        SlotByInstance("chat")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        // The state changes under the keyboard and the panel leaves the layout
        // in the same turn: the queued move runs with the panel gone.
        const QVariantMap consent{{"state", "consent"}};
        QVERIFY(QMetaObject::invokeMethod(Model(), "applyRuntime",
                                          Q_ARG(QVariantMap, consent)));
        LayoutNode list;
        list.Instance = "list";
        list.Panel = LIST;
        Layout only;
        only.Root = std::move(list);
        Shell_->SetLayout(only);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("chat") == nullptr,
                                 TIMEOUT_MS);
        // The queued call was posted before the barrier's round trip, so the
        // barrier runs it; a warning from it fails the test.
        Barrier();
    }

    void HidingThePanelKeepsTheChatOpen() {
        Boot({{"open", Result(Snapshot(Messages(0, 2)))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QObject* model = Model();
        Panel()->setVisible(false);
        NextFrame();
        Panel()->setVisible(true);
        NextFrame();
        // The barrier goes behind any close or open the panel would have sent.
        Barrier();
        QCOMPARE(Verbs(), (QStringList{"open"}));
        QCOMPARE(Model(), model);
    }

    void ThePicturesOfAnAnswerAreNeverFetched() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        const QString url =
            QString("http://127.0.0.1:%1/x.png").arg(server.serverPort());
        const QString text =
            QString(
                "<span style=\"background-image: url(%1)\">styled</span>\n\n"
                "<table background=\"%1\"><tr><td>cell</td></tr></table>\n\n"
                "<img src=\"%1\"> <im<img src=\"%1\">g src=\"%1\">\n\n"
                "![a](%1) ![b][r] ![r]\n\n[r]: %1\n\n"
                "Use `code span` here\n\n```\nfenced block\n```\n\nENDMARK")
                .arg(url);
        Boot({{"open", Result(Snapshot({Message(0, "assistant", text)}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        // The barrier is the delegate that has laid out the whole answer.
        QTRY_VERIFY_WITH_TIMEOUT(
            Texts().size() == 1 && Texts().first().contains("ENDMARK"),
            TIMEOUT_MS);
        NextFrame();
        Barrier();
        // Let the window run the fetches it has queued, if any.
        QCoreApplication::processEvents();
        QVERIFY(!server.hasPendingConnections());
        const QString html = Texts().first();
        // Raw HTML is text, never a tag.
        QVERIFY2(!html.contains("<img") && !html.contains("<table") &&
                     !html.contains("<span style=\"background"),
                 qPrintable(html));
        QVERIFY(html.contains("code span"));
        // Code is laid out in a font of its own, not the one of the text.
        QVERIFY2(html.contains(QRegularExpression(
                     "<span style=\" font-family:[^>]*>code span")),
                 qPrintable(html));
        QVERIFY(html.contains("fenced block"));
        QVERIFY(testing::SaveSnapshot(Window(), "markdown"));
    }

    void PicturesByReferenceAreNotShown() {
        const QString text =
            "![b][r] and ![r] and ![a](file:///nonexistent/a.png) and "
            "<img src=\"file:///nonexistent/i.png\">\n\n"
            "[r]: file:///nonexistent/p.png";
        Boot({{"open", Result(Snapshot({Message(0, "assistant", text)}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(
            Texts().size() == 1 && Texts().first().contains(" and "),
            TIMEOUT_MS);
        // No `![` that the markdown would take for a picture, and so no
        // fetch of the address by the window (a warning would fail the case).
        const QRegularExpression picture(R"((^|[^\\])!\[)");
        QVERIFY2(!picture.match(Texts().first()).hasMatch(),
                 qPrintable(Texts().first()));
        QVERIFY(!Texts().first().contains("<img"));
        QVERIFY(testing::SaveSnapshot(Window(), "pictures"));
    }

    void ASessionOfAnotherAgentNeverMakesAForeignPair() {
        Boot({{"open", Result(Snapshot(Messages(0, 2)))}}, true);
        if (QTest::currentTestFailed()) {
            return;
        }
        Answers({{"open", Result(Snapshot(Messages(10, 3)))}}, "fixchat2");
        Open(ONE);
        Select(FB, "fixchat2");
        QTRY_COMPARE_WITH_TIMEOUT(Verbs("fixchat2"), (QStringList{"open"}),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Verbs(), (QStringList{"open", "close"}),
                                  TIMEOUT_MS);
        Select(TWO);
        QTRY_COMPARE_WITH_TIMEOUT(Verbs("fixchat2"),
                                  (QStringList{"open", "close"}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Verbs(), (QStringList{"open", "close", "open"}), TIMEOUT_MS);
        Barrier();
        // Each backend got its own sessions only, and nothing more.
        QCOMPARE(Verbs("fixchat2"), (QStringList{"open", "close"}));
        QCOMPARE(Verbs(), (QStringList{"open", "close", "open"}));
        for (const QJsonObject& call : Calls({}, "fixchat2")) {
            QCOMPARE(call.value("args").toObject().value("session").toString(),
                     FB);
        }
        QCOMPARE(Calls("open").at(0).value("args").toObject(),
                 (QJsonObject{{"session", ONE}}));
        QCOMPARE(Calls("close").first().value("args").toObject(),
                 (QJsonObject{{"session", ONE}}));
        QCOMPARE(Calls("open").at(1).value("args").toObject(),
                 (QJsonObject{{"session", TWO}}));
    }

    void AnAgentWithoutAChatHasOnlyTheWayToTheTerminal() {
        Boot({}, true);
        if (QTest::currentTestFailed()) {
            return;
        }
        Select(FP, "fixplain");
        QTRY_COMPARE_WITH_TIMEOUT(Line(), QString("This agent has no chat."),
                                  TIMEOUT_MS);
        QVERIFY(!Shown(In("chatLinePrimary")));
        QVERIFY(!Shown(In("chatInput")));
        // The terminal is the way left, and the keyboard goes to it, not to
        // nowhere.
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatLineAnswer")), TIMEOUT_MS);
        SlotByInstance("chat")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatLineAnswer")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "nochat"));
    }

    void LongAnswersAreNotCutAtFourThousand() {
        const QString text = QString(20000, 'a') + " end";
        Boot({{"open", Result(Snapshot({Message(0, "assistant", text),
                                        Message(1, "user", text)}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        // "</p>" of Text is "</span></p>" of a TextEdit (its own re-serialized
        // document, not the literal string that was assigned): a close tag
        // right after " end" either way, so not cut.
        QTRY_VERIFY_WITH_TIMEOUT(Texts().size() == 2 &&
                                     Texts().at(0).contains(" end</") &&
                                     Texts().at(1).endsWith(" end"),
                                 TIMEOUT_MS);
    }

    void TheInputKeepsItsWidthAndTheButtonsAreOneSize() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatSend")), TIMEOUT_MS);
        NextFrame();
        QVERIFY(In("chatInputField") != nullptr);
        const qreal field = In("chatInputField")->width();
        const qreal button = In("chatSend")->width();
        QVERIFY(field > 100);
        QCOMPARE(In("chatSend")->height(), button);
        QVERIFY(testing::SaveSnapshot(Window(), "width_idle"));

        // Typing, a long line, the sending of it, a working session: the
        // field and the button stay as they were.
        In("chatInput")->forceActiveFocus();
        Type("a rather long line of text that grows the field");
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        NextFrame();
        QCOMPARE(In("chatInputField")->width(), field);
        QCOMPARE(In("chatSend")->width(), button);
        {
            QQmlExpression set(qmlContext(Panel()), Panel(),
                               "ChatDrafts.setSending(shownDraftKey, true)");
            set.evaluate();
            QVERIFY2(!set.hasError(), qPrintable(set.error().toString()));
        }
        QTRY_COMPARE_WITH_TIMEOUT(In("chatSend")->property("tip").toString(),
                                  QString("Sending…"), TIMEOUT_MS);
        NextFrame();
        QCOMPARE(In("chatInputField")->width(), field);
        QCOMPARE(In("chatSend")->width(), button);
        QVERIFY(testing::SaveSnapshot(Window(), "width_sending"));
        {
            QQmlExpression set(qmlContext(Panel()), Panel(),
                               "ChatDrafts.setSending(shownDraftKey, false)");
            set.evaluate();
            QVERIFY2(!set.hasError(), qPrintable(set.error().toString()));
        }
        Publish(ONE + ".status", {{"rev", 2}, {"state", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatInterrupt")), TIMEOUT_MS);
        NextFrame();
        QCOMPARE(In("chatInputField")->width(), field);
        QCOMPARE(In("chatInterrupt")->width(), button);
        QCOMPARE(In("chatSend")->width(), button);
        QVERIFY(testing::SaveSnapshot(Window(), "width_working"));
    }

    void ToolCardsKeepTheirDetailsInTheCard() {
        const QString longName =
            "mcp__some_server__a_tool_with_a_name_that_cannot_fit_a_card";
        QJsonObject edit = Tool(1, "completed");
        edit["name"] = "Edit";
        edit["title"] = "Edit a.txt";
        edit["diffs"] = QJsonArray{QJsonObject{{"path", "a.txt"},
                                               {"oldText", "one\ntwo\n"},
                                               {"newText", "one\nthree\n"}}};
        QJsonObject cut = Tool(2, "completed");
        cut["name"] = longName;
        cut["title"] = "a title that is long as well";
        cut["output"] = "line one\nline two";
        cut["truncated"] = true;
        Boot({{"open",
               Result(Snapshot({Message(0, "user", "go"), edit, cut}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(RowItem(2) != nullptr && RowItem(1) != nullptr,
                                 TIMEOUT_MS);
        QStringList rows;
        for (QQuickItem* item : ItemsNamed("chatDiffRow")) {
            rows.append(item->property("text").toString());
        }
        // The path is the title of the card: not the first line of the diff.
        QVERIFY2(!rows.contains("a.txt"), qPrintable(rows.join('|')));
        QVERIFY2(rows.contains("+three"), qPrintable(rows.join('|')));
        // The name of a tool stays in the card.
        for (QQuickItem* name : ItemsNamed("chatToolName")) {
            QQuickItem* card =
                RowItem(name->property("text").toString() == longName ? 2 : 1);
            if (card != nullptr) {
                QVERIFY(name->mapRectToItem(card, QRectF(0, 0, name->width(),
                                                         name->height()))
                            .right() <= card->width());
            }
        }
        QVERIFY(testing::SaveSnapshot(Window(), "tools"));
        // The mark of a cut output is a line of its own, shown once the
        // successful tool is unfolded. Only the card with a cut output shows
        // the mark.
        Click(PillOf("a title that is long as well"));
        const auto shownCut = [this] {
            QList<QQuickItem*> shown;
            for (QQuickItem* item : ItemsNamed("chatToolCut")) {
                if (Shown(item)) {
                    shown.append(item);
                }
            }
            return shown;
        };
        QTRY_COMPARE_WITH_TIMEOUT(shownCut().size(), 1, TIMEOUT_MS);
        QCOMPARE(shownCut().first()->property("text").toString(),
                 QString("(output cut)"));
        QVERIFY(testing::SaveSnapshot(Window(), "tools"));
    }

    // The text of the feed stops at 100 characters of the row font, in the
    // middle of the feed, however wide the window is, as the tool
    // output does.
    void TheTextStopsAtTheColumnOnAWideWindow() {
        QVERIFY(WriteSettings({{"uiFontSize", 8}}));
        const QString words = QString("word ").repeated(60);
        QJsonObject bash = Tool(4, "failed");
        bash["title"] = "a very long command " + QString("x").repeated(300);
        bash["output"] = QString("output ").repeated(40);
        Boot({{"open",
               Result(Snapshot(
                   {Message(0, "user", words), Message(1, "assistant", words),
                    QJsonObject{{"id", "plan"},
                                {"seq", 2},
                                {"kind", "plan"},
                                {"entries", QJsonArray{QJsonObject{
                                                {"content", words},
                                                {"status", "pending"}}}}},
                    Message(3, "notice", words), bash}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        WaitForAWidePanel();
        const qreal column = ColumnText();
        // The message is rich text (HTML), the request plain.
        QQuickItem* assistant = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((assistant = AssistantText("<p")) != nullptr &&
                                     assistant->width() > column - 2 &&
                                     !ItemsNamed("chatToolOutput").isEmpty() &&
                                     !ItemsNamed("chatPlanEntry").isEmpty(),
                                 TIMEOUT_MS);
        for (QQuickItem* text : ItemsNamed("chatRowText")) {
            QVERIFY2(
                text->width() <= column + 1,
                qPrintable(QString("%1 > %2").arg(text->width()).arg(column)));
        }
        QVERIFY(assistant->width() <= column + 1);
        for (QQuickItem* entry : ItemsNamed("chatPlanEntry")) {
            QVERIFY(entry->width() <= column + 1);
        }
        QQuickItem* pill = Named("chatToolPill");
        QVERIFY(pill != nullptr);
        QVERIFY(pill->width() <= column + 17);
        // The output block has the edges of the text of the column, as the
        // pill and the message have.
        QQuickItem* output = Named("chatToolOutput");
        QVERIFY(output != nullptr);
        QQuickItem* body = Named("chatToolBody");
        QVERIFY(body != nullptr);
        QVERIFY(output->width() <= column + 1);
        const QPointF bodyLeft = body->mapToScene(QPointF(0, 0));
        const QPointF textLeft = assistant->mapToScene(QPointF(0, 0));
        const QPointF pillLeft = pill->mapToScene(QPointF(0, 0));
        QVERIFY2(qAbs(bodyLeft.x() - textLeft.x()) <= 1,
                 qPrintable(
                     QString("%1 vs %2").arg(bodyLeft.x()).arg(textLeft.x())));
        QVERIFY(qAbs(bodyLeft.x() - pillLeft.x()) <= 1);
        QVERIFY2(qAbs(bodyLeft.x() + body->width() -
                      (textLeft.x() + assistant->width())) <= 1,
                 qPrintable(QString("%1 vs %2")
                                .arg(bodyLeft.x() + body->width())
                                .arg(textLeft.x() + assistant->width())));
    }

    // A long line of the output wraps inside the narrower block: every
    // character is in the text, and the text is not wider than the block.
    void ALongOutputLineWrapsInTheColumnBlock() {
        QJsonObject bash = Tool(2, "failed");
        const QString line = QString("0123456789").repeated(30);
        bash["output"] = line;
        Boot({{"open", Result(Snapshot({bash}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        WaitForAWidePanel();
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatToolOutput") != nullptr &&
                                     Shown(Named("chatToolOutput")),
                                 TIMEOUT_MS);
        QQuickItem* output = Named("chatToolOutput");
        QCOMPARE(output->property("text").toString(), line);
        QVERIFY(output->property("lineCount").toInt() > 1);
        QVERIFY(output->property("contentWidth").toReal() <=
                output->width() + 1);
        QVERIFY(!output->property("truncated").toBool());
    }

    // A pasted block of a request is an inset and a "> " line a bar, with no
    // tags and no id in the bubble; a paste that is a quote itself (text copied
    // from a terminal) has the bar inside the inset and no ">" at all.
    void APastedBlockAndAQuoteInARequestHaveNoMarkup_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<int>("fontSize");
        QTest::newRow("light") << false << 0;
        QTest::newRow("dark") << true << 0;
        QTest::newRow("large") << false << 26;
    }

    void APastedBlockAndAQuoteInARequestHaveNoMarkup() {
        QFETCH(bool, dark);
        QFETCH(int, fontSize);
        if (fontSize > 0) {
            QVERIFY(WriteSettings({{"uiFontSize", fontSize}}));
        }
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            QVERIFY(WriteSettings({{"theme", "test"}}));
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        Boot({{"open",
               Result(Snapshot({Message(
                   0, "user",
                   "<pasted_content id=\"5cd8\">\n"
                   "> The build finished with `3 warnings` and no errors, so\n"
                   "> the next step is to run the whole suite once more and\n"
                   "> `compare the timings` with the run from yesterday "
                   "morning\n"
                   "> before anything is merged into the main branch.\n"
                   "</pasted_content id=\"5cd8\">\nwhy is it slower?")}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        if (fontSize > 0) {
            // The column of 100 letters of the large font is wider than 2400.
            Window()->resize(3200, Window()->height());
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() > ColumnText() + 200,
                                     TIMEOUT_MS);
        } else {
            WaitForAWidePanel();
        }
        const auto visibleCount = [&](const char* name) {
            int count = 0;
            for (QQuickItem* item : ItemsNamed(name)) {
                count += item->isVisible() ? 1 : 0;
            }
            return count;
        };
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatRowText").size(), 2,
                                  TIMEOUT_MS);
        QStringList shown;
        for (QQuickItem* text : ItemsNamed("chatRowText")) {
            const QString shownText = text->property("text").toString();
            QVERIFY(!shownText.contains("<pasted_content"));
            for (const QString& line : shownText.split('\n')) {
                QVERIFY2(!line.startsWith('>'), qPrintable(line));
            }
            shown.append(shownText);
        }
        QVERIFY(shown.at(0).startsWith("The build finished"));
        QVERIFY(shown.at(0).contains("`3 warnings`"));
        QCOMPARE(shown.at(1), "why is it slower?");
        QCOMPARE(visibleCount("chatPastedBlock"), 1);
        QCOMPARE(visibleCount("chatQuoteBar"), 1);
        // The bar is inside the inset.
        QQuickItem* inset = ItemsNamed("chatPastedBlock").first();
        QQuickItem* bar = nullptr;
        for (QQuickItem* item : ItemsNamed("chatQuoteBar")) {
            bar = item->isVisible() ? item : bar;
        }
        QVERIFY(bar != nullptr);
        QVERIFY(inset->boundingRect().contains(
            inset->mapRectFromItem(bar, bar->boundingRect())));
        QVERIFY(testing::SaveSnapshot(
            Window(), QString::fromLatin1(QTest::currentDataTag())));
    }

    // A prompt that waits in the queue of Claude Code (`status.queued`) is a
    // request bubble under the last message, marked "Queued", until the status
    // loses it.
    void AWaitingPromptIsAQueuedBubbleUnderTheLastMessage_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void AWaitingPromptIsAQueuedBubbleUnderTheLastMessage() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            QVERIFY(WriteSettings({{"theme", "test"}}));
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        QJsonObject snapshot = Snapshot(
            {Message(0, "user", "Fix it"), Message(1, "assistant", "Working.")},
            "working");
        snapshot["status"] = QJsonObject{
            {"state", "working"},
            {"queued",
             QJsonArray{QJsonObject{{"text", "Then update the notes."}}}}};
        Boot({{"open", Result(snapshot)}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        WaitForAWidePanel();
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatQueuedBubble").size(), 1,
                                  TIMEOUT_MS);
        QQuickItem* bubble = ItemsNamed("chatQueuedBubble").first();
        QQuickItem* label = ItemsNamed("chatQueuedLabel").first();
        QCOMPARE(label->property("text").toString(), QString("Queued"));
        QCOMPARE(label->property("color").value<QColor>(),
                 Theme()->property("textMuted").value<QColor>());
        QCOMPARE(bubble->property("color").value<QColor>(),
                 Theme()->property("promptBackground").value<QColor>());
        // Under the last message, at the right edge like a request.
        qreal assistantBottom = 0;
        for (QQuickItem* text : ItemsNamed("chatRowText")) {
            assistantBottom =
                qMax(assistantBottom, text->mapToItem(Feed(), QPointF()).y());
        }
        QVERIFY(bubble->mapToItem(Feed(), QPointF()).y() > assistantBottom);
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(bubble->mapToItem(Feed(), QPointF(bubble->width(), 0)).x() -
                 (Feed()->property("columnLeft").toReal() +
                  Feed()->property("column").toReal() - 8)) <= 1.5,
            TIMEOUT_MS);
        QVERIFY(!bubble->activeFocusOnTab());
        QVERIFY(AccessibleOf(bubble->parentItem())
                    ->text(QAccessible::Name)
                    .contains("Queued"));
        QVERIFY(testing::SaveSnapshot(Window(),
                                      dark ? "queued_dark" : "queued_light"));
        // The message came: the status has no queue now.
        Publish(ONE + ".status", {{"rev", 2}, {"state", "working"}});
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatQueuedBubble").size(), 0,
                                  TIMEOUT_MS);
    }

    // A request is a bubble that ends at the right edge of the column; a long
    // one is at most 85 % of it; the colour and the radius are the tokens.
    void ARequestIsABubbleAtTheRightOfTheColumn() {
        QVERIFY(WriteSettings({{"uiFontSize", 8}}));
        Boot({{"open",
               Result(Snapshot(
                   {Message(0, "user", "Fix it"),
                    Message(1, "assistant", "Done."),
                    Message(2, "user", QString("word ").repeated(60))}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        WaitForAWidePanel();
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatRequestBubble").size(), 2,
                                  TIMEOUT_MS);
        const qreal column = ColumnText() + 16;
        QList<QQuickItem*> bubbles = ItemsNamed("chatRequestBubble");
        std::sort(bubbles.begin(), bubbles.end(),
                  [](QQuickItem* a, QQuickItem* b) {
                      return a->width() < b->width();
                  });
        QQuickItem* shortOne = bubbles.first();
        QQuickItem* longOne = bubbles.last();
        for (QQuickItem* bubble : bubbles) {
            const qreal right =
                bubble->mapToItem(Feed(), QPointF(bubble->width(), 0)).x();
            QTRY_VERIFY_WITH_TIMEOUT(
                qAbs(
                    bubble->mapToItem(Feed(), QPointF(bubble->width(), 0)).x() -
                    ((Feed()->width() - column) / 2 + column - 8)) <= 1.5,
                TIMEOUT_MS);
            QVERIFY2(right < Feed()->width() - 100, "not at the feed's edge");
            QCOMPARE(bubble->property("color").value<QColor>(),
                     Theme()->property("promptBackground").value<QColor>());
            QCOMPARE(bubble->property("radius").toReal(),
                     Theme()->property("bubbleRadius").toReal());
        }
        QVERIFY(shortOne->width() < column / 2);
        QVERIFY(longOne->width() <= (column - 16) * 0.85 + 1);
        QVERIFY(longOne->width() > (column - 16) * 0.8);
        QVERIFY(testing::SaveSnapshot(Window(), "bubble"));
    }

    // A tool is a pill as wide as its content; a long path gives way in the
    // middle and the pill stays inside the column.
    void AToolPillIsAsWideAsItsContent() {
        QVERIFY(WriteSettings({{"uiFontSize", 8}}));
        QJsonObject read = Tool(1, "completed");
        read["name"] = "Read";
        read["title"] = "Read src/a.cpp";
        const QString longPath = "/very/long/path/" +
                                 QString("directory/").repeated(20) +
                                 "file_name.cpp";
        QJsonObject longOne = Tool(2, "completed");
        longOne["name"] = "Read";
        // The title as the agent gives it: the verb, then the path.
        longOne["title"] = "Read " + longPath;
        Boot({{"open",
               Result(Snapshot({Message(0, "user", "go"), read, longOne}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        WaitForAWidePanel();
        QTRY_VERIFY_WITH_TIMEOUT(
            PillOf("src/a.cpp") != nullptr && PillOf(longPath) != nullptr,
            TIMEOUT_MS);
        QQuickItem* shortPill = PillOf("src/a.cpp");
        QQuickItem* longPill = PillOf(longPath);
        const qreal column = ColumnText() + 16;
        QVERIFY(shortPill->width() < column / 2);
        QTRY_VERIFY_WITH_TIMEOUT(longPill->width() > column * 0.9 &&
                                     longPill->width() <= column - 16 + 1,
                                 TIMEOUT_MS);
        // The title is cut to the pill, at its start: the file name stays,
        // and the name of the tool stays whole.
        QQuickItem* title = longPill->findChild<QQuickItem*>("chatToolTitle");
        QVERIFY(title->property("truncated").toBool());
        const QString shown = title->property("text").toString();
        QVERIFY2(shown.endsWith("file_name.cpp"), qPrintable(shown));
        QVERIFY2(shown.size() < longPath.size(), qPrintable(shown));
        // The verb is in the name of the tool only.
        QVERIFY2(!shown.contains("Read"), qPrintable(shown));
        QVERIFY(title
                    ->mapRectToItem(
                        longPill, QRectF(0, 0, title->width(), title->height()))
                    .right() <= longPill->width());
        QVERIFY(testing::SaveSnapshot(Window(), "pills"));
    }

    // An edit is folded to its counts; a click unfolds the diff, another one
    // folds it again.
    void AnEditShowsItsCountsFolded() {
        QJsonObject edit = Tool(1, "completed");
        edit["name"] = "Edit";
        edit["title"] = "Edit a.txt";
        edit["diffs"] =
            QJsonArray{QJsonObject{{"path", "a.txt"},
                                   {"oldText", "one\ntwo\nfour\n"},
                                   {"newText", "one\nthree\nfive\nsix\n"}}};
        Boot({{"open", Result(Snapshot({Message(0, "user", "go"), edit}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(
            Named("chatToolAdded") != nullptr && Shown(Named("chatToolAdded")),
            TIMEOUT_MS);
        QCOMPARE(Named("chatToolAdded")->property("text").toString(), "+3");
        QCOMPARE(Named("chatToolRemoved")->property("text").toString(),
                 QString::fromUtf8("\u22122"));
        QVERIFY(!Shown(Named("chatToolBody")));
        QVERIFY(testing::SaveSnapshot(Window(), "edit_folded"));
        Click(Named("chatToolPill"));
        QTRY_VERIFY_WITH_TIMEOUT(Shown(Named("chatToolBody")), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "edit_open"));
        Click(Named("chatToolPill"));
        QTRY_VERIFY_WITH_TIMEOUT(!Shown(Named("chatToolBody")), TIMEOUT_MS);
    }

    // A failed tool shows its output without a click, in an error outline; a
    // successful one keeps its output folded until the pill is clicked.
    void AFailedToolShowsItsOutputUnfolded() {
        QJsonObject failed = Tool(1, "failed");
        failed["title"] = "make fail";
        failed["output"] = "fatal error: 'pty.h' file not found";
        QJsonObject fine = Tool(2, "completed");
        fine["title"] = "make ok";
        fine["output"] = "all fine here";
        Boot({{"open",
               Result(Snapshot({Message(0, "user", "go"), failed, fine}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        const auto outputOf = [this](const QString& text) -> QQuickItem* {
            for (QQuickItem* item : ItemsNamed("chatToolOutput")) {
                if (item->property("text").toString() == text) {
                    return item;
                }
            }
            return nullptr;
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            outputOf("fatal error: 'pty.h' file not found") != nullptr &&
                Shown(outputOf("fatal error: 'pty.h' file not found")),
            TIMEOUT_MS);
        QVERIFY(PillOf("make fail") != nullptr && PillOf("make ok") != nullptr);
        QCOMPARE(QQmlProperty(PillOf("make fail"), "border.color")
                     .read()
                     .value<QColor>(),
                 Theme()->property("error").value<QColor>());
        QVERIFY(!Shown(outputOf("all fine here")));
        // A click on a failed pill folds nothing.
        Click(PillOf("make fail"));
        QVERIFY(Shown(outputOf("fatal error: 'pty.h' file not found")));
        QVERIFY(testing::SaveSnapshot(Window(), "failed"));
        Click(PillOf("make ok"));
        QTRY_VERIFY_WITH_TIMEOUT(Shown(outputOf("all fine here")), TIMEOUT_MS);
    }

    // A pill that is folded takes Tab as a button does, Enter and Space
    // unfold and fold it, and it says so to the accessibility API.
    void AFoldedPillTakesTheKeyboardAndUnfoldsByEnterAndSpace() {
        QJsonObject fine = Tool(1, "completed");
        fine["title"] = "make ok";
        fine["output"] = "all fine here";
        Boot({{"open", Result(Snapshot({Message(0, "user", "go"), fine}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* pill = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (pill = PillOf("make ok")) != nullptr && Shown(pill), TIMEOUT_MS);
        QQuickItem* feed = Feed();
        feed->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(feed->hasActiveFocus(), TIMEOUT_MS);
        // The way a person gets there: Tab from the feed.
        for (int tab = 0; tab < 4 && !pill->hasActiveFocus(); ++tab) {
            QTest::keyClick(Window(), Qt::Key_Tab);
        }
        QTRY_VERIFY_WITH_TIMEOUT(pill->hasActiveFocus(), TIMEOUT_MS);
        // The ring is shown, the state is on the accessibility API.
        QQuickItem* ring = pill->findChild<QQuickItem*>("chatToolRing");
        QVERIFY(ring != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(ring->isVisible(), TIMEOUT_MS);
        // One ring at a time: the feed has none while a pill has the keyboard.
        QVERIFY(!Shown(In("chatFeedRing")));
        QCOMPARE(ring->property("color").value<QColor>(),
                 QColor(Qt::transparent));
        QCOMPARE(QQmlProperty(ring, "border.color").read().value<QColor>(),
                 Theme()->property("focus").value<QColor>());
        QAccessibleInterface* accessible = AccessibleOf(pill);
        QVERIFY(accessible != nullptr);
        QCOMPARE(accessible->role(), QAccessible::Button);
        QVERIFY(accessible->state().expandable);
        QVERIFY(!accessible->state().expanded);
        QVERIFY(!Shown(Named("chatToolBody")));
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(Named("chatToolBody")), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(AccessibleOf(pill)->state().expanded,
                                 TIMEOUT_MS);
        QVERIFY(pill->hasActiveFocus());
        QTest::keyClick(Window(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!Shown(Named("chatToolBody")), TIMEOUT_MS);
        QVERIFY(!AccessibleOf(pill)->state().expanded);
        QTest::keyClick(Window(), Qt::Key_Enter);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(Named("chatToolBody")), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(Window(), "pill_focused"));
    }

    // A pill that has nothing to fold or is open anyway is no button: it
    // has no press action, takes no Tab, and a press changes nothing (so an
    // `unfolded` that survives a later change of its status cannot happen).
    void APillThatCannotUnfoldIsNoButton() {
        QJsonObject failed = Tool(1, "failed");
        failed["title"] = "make fail";
        failed["output"] = "boom";
        QJsonObject waiting = Tool(2, "waiting");
        waiting["title"] = "make wait";
        waiting["output"] = "choose";
        QJsonObject running = Tool(3, "pending");
        running["title"] = "make run";
        running["output"] = "so far";
        QJsonObject bare = Tool(4, "completed");
        bare["title"] = "make bare";
        Boot({{"open", Result(Snapshot({Message(0, "user", "go"), failed,
                                        waiting, running, bare}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        for (const char* title :
             {"make fail", "make wait", "make run", "make bare"}) {
            QQuickItem* pill = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (pill = PillOf(title)) != nullptr && Shown(pill), TIMEOUT_MS);
            QAccessibleInterface* accessible = AccessibleOf(pill);
            QVERIFY(accessible != nullptr);
            QVERIFY2(accessible->role() != QAccessible::Button, title);
            QVERIFY2(accessible->actionInterface() == nullptr ||
                         !accessible->actionInterface()->actionNames().contains(
                             QAccessibleActionInterface::pressAction()),
                     title);
            QVERIFY2(!accessible->state().expandable, title);
            QVERIFY2(!pill->activeFocusOnTab(), title);
            Click(pill);
            QVERIFY2(!ToolRowOf(pill)->property("unfolded").toBool(), title);
        }
        // The output of the ones that have it is there without a click.
        QTRY_COMPARE_WITH_TIMEOUT(
            [this] {
                int shown = 0;
                for (QQuickItem* item : ItemsNamed("chatToolOutput")) {
                    shown += Shown(item) ? 1 : 0;
                }
                return shown;
            }(),
            3, TIMEOUT_MS);
    }

    // A tool that runs shows what it has printed so far, unfolded; once it
    // succeeds it is folded.
    void ARunningToolShowsItsOutputUnfolded() {
        QJsonObject running = Tool(1, "pending");
        running["title"] = "make run";
        running["output"] = "so far so good";
        Boot({{"open", Result(Snapshot({Message(0, "user", "go"), running}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatToolOutput") != nullptr &&
                                     Shown(Named("chatToolOutput")),
                                 TIMEOUT_MS);
        QCOMPARE(Named("chatToolOutput")->property("text").toString(),
                 QString("so far so good"));
        // It takes no keyboard and shows no chevron: there is nothing to do.
        QQuickItem* pill = PillOf("make run");
        QVERIFY(!pill->activeFocusOnTab());
        QQuickItem* chevron = pill->findChild<QQuickItem*>("chatToolChevron");
        QVERIFY(chevron != nullptr && !chevron->isVisible());
    }

    // A folded pill shows that it unfolds: a chevron that turns down when it
    // has, and the hover background of a row; one that is open shows none.
    void AFoldedPillHasAChevronAndAHoverBackground() {
        QJsonObject fine = Tool(1, "completed");
        fine["title"] = "make ok";
        fine["output"] = "all fine here";
        QJsonObject failed = Tool(2, "failed");
        failed["title"] = "make fail";
        failed["output"] = "boom";
        Boot({{"open",
               Result(Snapshot({Message(0, "user", "go"), fine, failed}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* pill = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (pill = PillOf("make ok")) != nullptr && Shown(pill), TIMEOUT_MS);
        QQuickItem* chevron = pill->findChild<QQuickItem*>("chatToolChevron");
        QVERIFY(chevron != nullptr);
        QVERIFY(chevron->isVisible());
        QCOMPARE(chevron->rotation(), 0.0);
        QCOMPARE(pill->property("color").value<QColor>(),
                 Theme()->property("surface").value<QColor>());
        const QPointF centre =
            pill->mapToScene(QPointF(pill->width() / 2, pill->height() / 2));
        QTest::mouseMove(Window(), centre.toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(
            pill->property("color").value<QColor>(),
            Theme()->property("hoverBackground").value<QColor>(), TIMEOUT_MS);
        Click(pill);
        QTRY_COMPARE_WITH_TIMEOUT(chevron->rotation(), 90.0, TIMEOUT_MS);
        // The failed one is open and has no chevron, nor a hover.
        QQuickItem* open = PillOf("make fail");
        QQuickItem* openChevron =
            open->findChild<QQuickItem*>("chatToolChevron");
        QVERIFY(openChevron != nullptr && !openChevron->isVisible());
        QTest::mouseMove(Window(), open->mapToScene(QPointF(open->width() / 2,
                                                            open->height() / 2))
                                       .toPoint());
        QTest::mouseMove(Window(), QPoint(2, 2));
        QCOMPARE(open->property("color").value<QColor>(),
                 Theme()->property("surface").value<QColor>());
    }

    // The path that is cut keeps its file name and its full text is the
    // tooltip of the pill.
    void ACutPathKeepsItsFileNameAndHasTheFullPathAsATooltip() {
        QVERIFY(WriteSettings({{"uiFontSize", 8}}));
        const QString path = "/very/long/path/" +
                             QString("directory/").repeated(20) +
                             "file_name.cpp";
        QJsonObject read = Tool(1, "completed");
        read["name"] = "Read";
        read["title"] = "Read " + path;
        Boot({{"open", Result(Snapshot({Message(0, "user", "go"), read}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        Window()->resize(480, Window()->height());
        QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() < 300, TIMEOUT_MS);
        QQuickItem* pill = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((pill = Named("chatToolTitle")) != nullptr &&
                                     Shown(pill) &&
                                     pill->property("truncated").toBool(),
                                 TIMEOUT_MS);
        const QString shown = pill->property("text").toString();
        QVERIFY2(shown.endsWith("file_name.cpp"), qPrintable(shown));
        QVERIFY2(shown != path, qPrintable(shown));
        QQuickItem* whole = pill->parentItem()->parentItem();
        QTest::mouseMove(
            Window(),
            whole->mapToScene(QPointF(whole->width() / 2, whole->height() / 2))
                .toPoint());
        QQmlProperty tip(whole, "ToolTip.visible", qmlContext(whole));
        QQmlProperty tipText(whole, "ToolTip.text", qmlContext(whole));
        QVERIFY(tip.isValid() && tipText.isValid());
        QTRY_VERIFY_WITH_TIMEOUT(tip.read().toBool(), TIMEOUT_MS);
        QCOMPARE(tipText.read().toString(), path);
    }

    // The name and the path are of one size (the name DemiBold), the room in
    // the pill grows with the font, on the grid of 4, and the last word does
    // not touch the edge.
    void TheTypeAndTheRoomOfAPillFollowTheFont_data() {
        QTest::addColumn<double>("size");
        QTest::newRow("base") << 13.0;
        QTest::newRow("double") << 26.0;
    }
    void TheTypeAndTheRoomOfAPillFollowTheFont() {
        QFETCH(double, size);
        QVERIFY(WriteSettings({{"uiFontSize", size}}));
        QJsonObject running = Tool(1, "pending");
        running["title"] = "ctest --preset dev -R pty";
        Boot({{"open", Result(Snapshot({Message(0, "user", "go"), running}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* pill = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (pill = PillOf("ctest --preset dev -R pty")) != nullptr &&
                Shown(pill),
            TIMEOUT_MS);
        const QFont nameFont =
            Named("chatToolName")->property("font").value<QFont>();
        const QFont titleFont =
            Named("chatToolTitle")->property("font").value<QFont>();
        QCOMPARE(nameFont.pixelSize(), titleFont.pixelSize());
        QCOMPARE(nameFont.pointSizeF(), titleFont.pointSizeF());
        QCOMPARE(nameFont.weight(), QFont::DemiBold);
        const qreal line =
            QFontMetricsF(Theme()->property("metaFont").value<QFont>())
                .height();
        QCOMPARE(std::fmod(pill->height(), 4.0), 0.0);
        // The pill is the line and 40 % of it above and below, rounded to the
        // grid of 4 upwards: the numbers of the product, from its own metrics.
        const qreal padY = std::round(line * 0.4);
        QCOMPARE(pill->height(), 4.0 * std::ceil((line + 2 * padY) / 4.0));
        QVERIFY2(pill->height() >= line + 2 * padY,
                 qPrintable(QString("%1 < %2 + 2 * %3")
                                .arg(pill->height())
                                .arg(line)
                                .arg(padY)));
        QQuickItem* status = Named("chatToolStatus");
        const QRectF last = status->mapRectToItem(
            pill, QRectF(0, 0, status->width(), status->height()));
        const qreal right = pill->width() - last.right();
        QQuickItem* icon =
            Named("chatToolName")->parentItem()->childItems().first();
        const qreal left = icon->mapToItem(pill, QPointF(0, 0)).x();
        QCOMPARE(std::fmod(left, 4.0), 0.0);
        QVERIFY2(qAbs(left - right) <= 1.5,
                 qPrintable(QString("%1 vs %2").arg(left).arg(right)));
        QVERIFY2(left >= 0.6 * line,
                 qPrintable(QString("%1 < 0.6 * %2").arg(left).arg(line)));
    }

    // A tool that is folded with a body, named by the number of its seq.
    static QJsonObject FoldedRead(int seq) {
        QJsonObject read = Tool(seq, "completed");
        read["name"] = "Read";
        read["title"] = QString("Read file_%1.cpp").arg(seq);
        read["output"] = "text";
        return read;
    }

    // The seq of the pill that has the keyboard, -1 when it is not a pill.
    int FocusedPill() {
        QQuickItem* item = Window()->activeFocusItem();
        if (item == nullptr || item->objectName() != "chatToolPill") {
            return -1;
        }
        return ToolRowOf(item)
            ->property("line")
            .toString()
            .section('_', 1)
            .section('.', 0, 0)
            .toInt();
    }

    // Tab goes through the folded pills in the order of the feed, also when
    // the history came in above them, and leaves the feed after the last one.
    void TabGoesThroughThePillsInTheOrderOfTheFeed() {
        QJsonArray items;
        for (int seq = 100; seq < 130; ++seq) {
            items.append(FoldedRead(seq));
        }
        Boot({{"open", Result(Snapshot(items, "idle", "ready", true))},
              {"history:100",
               Result(QJsonObject{{"rev", 1},
                                  {"items",
                                   [] {
                                       QJsonArray older;
                                       for (int seq = 0; seq < 100; ++seq) {
                                           older.append(FoldedRead(seq));
                                       }
                                       return older;
                                   }()},
                                  {"more", false}})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 30, TIMEOUT_MS);
        QQuickItem* feed = Feed();
        feed->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(feed->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Home);
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 130, TIMEOUT_MS);
        // Page up and down a little, so that rows are made and pooled.
        QTest::keyClick(Window(), Qt::Key_PageDown);
        QTest::keyClick(Window(), Qt::Key_PageUp);
        // The list may rest with the point just under its top in the spacing
        // between two rows (a page step on estimated heights lands anywhere),
        // where indexAt() is -1: look down the spacing to the first row.
        const auto topRow = [&] {
            const double contentY = Feed()->property("contentY").toDouble();
            for (int dy = 1; dy <= 1 + roost::Theme::rowGap() + 1; ++dy) {
                int top = -1;
                QMetaObject::invokeMethod(
                    Feed(), "indexAt", Q_RETURN_ARG(int, top), Q_ARG(double, 0),
                    Q_ARG(double, contentY + dy));
                if (top >= 0) {
                    return top;
                }
            }
            return -1;
        };
        // The state the flake was: the view rests with its top point in the
        // spacing under the first row. The keyboard must still find the pills.
        QTRY_VERIFY_WITH_TIMEOUT(topRow() >= 0 && RowItem(topRow()) != nullptr,
                                 TIMEOUT_MS);
        const QQuickItem* first = RowItem(topRow());
        Feed()->setProperty("contentY", first->y() + first->height() + 1);
        QTRY_VERIFY_WITH_TIMEOUT(topRow() >= 0, TIMEOUT_MS);
        // Tab from the feed: the pills in the order of their rows, none twice.
        QList<int> seen;
        for (int tab = 0; tab < 40; ++tab) {
            QTest::keyClick(Window(), Qt::Key_Tab);
            QTRY_VERIFY_WITH_TIMEOUT(Window()->activeFocusItem() != feed,
                                     TIMEOUT_MS);
            const int pill = FocusedPill();
            if (pill < 0) {
                break;
            }
            seen.append(pill);
        }
        QVERIFY2(seen.size() >= 2, "Tab reached no pill");
        for (int at = 1; at < seen.size(); ++at) {
            QVERIFY2(seen.at(at) == seen.at(at - 1) + 1,
                     qPrintable(QString("%1 after %2")
                                    .arg(seen.at(at))
                                    .arg(seen.at(at - 1))));
        }
    }

    // The keyboard of a pill that scrolls out of view and goes back to the
    // pool lands on the feed, not nowhere.
    void AFocusedPillThatScrollsOutLeavesTheKeyboardOnTheFeed() {
        QJsonArray items;
        for (int seq = 0; seq < 60; ++seq) {
            items.append(FoldedRead(seq));
        }
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 60, TIMEOUT_MS);
        QQuickItem* feed = Feed();
        feed->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(feed->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Home);
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(FocusedPill() >= 0, TIMEOUT_MS);
        const int first = FocusedPill();
        QPointer<QQuickItem> pill = Window()->activeFocusItem();
        // Away: the end of the feed, a page of rows later.
        QTest::keyClick(Window(), Qt::Key_End);
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            pill.isNull() || !Shown(pill) || FocusedPill() != first,
            TIMEOUT_MS);
        // The keyboard is on the feed, deliberately, not on nothing.
        QTRY_VERIFY_WITH_TIMEOUT(Window()->activeFocusItem() == feed,
                                 TIMEOUT_MS);
    }

    // The room around the text of a request grows with the font, on the grid
    // of 4: the big text does not touch the edge of the bubble.
    void TheRoomInARequestBubbleFollowsTheFont_data() {
        QTest::addColumn<double>("size");
        QTest::newRow("base") << 13.0;
        QTest::newRow("double") << 26.0;
    }
    void TheRoomInARequestBubbleFollowsTheFont() {
        QFETCH(double, size);
        QVERIFY(WriteSettings({{"uiFontSize", size}}));
        Boot({{"open", Result(Snapshot({Message(0, "user", "Fix it")}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* text = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (text = Named("chatRowText")) != nullptr && Shown(text),
            TIMEOUT_MS);
        QQuickItem* bubble = Named("chatRequestBubble");
        QVERIFY(bubble != nullptr);
        const qreal line =
            QFontMetricsF(Theme()->property("rowFont").value<QFont>()).height();
        // The text is in a column of the parts: its place is in the bubble.
        const qreal left = text->mapToItem(bubble, QPointF()).x();
        QCOMPARE(std::fmod(left, 4.0), 0.0);
        QVERIFY2(left >= 0.5 * line - 2,
                 qPrintable(QString("%1 < 0.5 * %2").arg(left).arg(line)));
        // The same room on the right and below the text.
        QTRY_COMPARE_WITH_TIMEOUT(bubble->width(), text->width() + 2 * left,
                                  TIMEOUT_MS);
        QCOMPARE(bubble->height(), text->height() + 2 * left);
    }

    // A pill is as wide as its content also when the command is cut: the
    // word after it is next to it, not at the far end of the column.
    void ACutCommandLeavesNoGapBeforeTheStatus() {
        QJsonObject failed = Tool(1, "failed");
        failed["title"] =
            "cmake --build build/dev --target chat_panel_test --parallel 4 -- "
            "VERBOSE=1 CXX_FLAGS=-Wall " +
            QString("EXTRA_FLAGS=-Wextra ").repeated(12);
        failed["output"] = "boom";
        Boot({{"open", Result(Snapshot({Message(0, "user", "go"), failed}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* title = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((title = Named("chatToolTitle")) != nullptr &&
                                     Shown(title) &&
                                     title->property("truncated").toBool(),
                                 TIMEOUT_MS);
        QQuickItem* status = Named("chatToolStatus");
        QVERIFY(Shown(status));
        const qreal end =
            title
                ->mapToItem(
                    status->parentItem(),
                    QPointF(title->property("contentWidth").toReal(), 0))
                .x();
        const qreal gap = status->x() - end;
        // The gap of the row and the slack of the elision: it cuts the middle,
        // so it may stop short by a letter on each side. Not the far end of
        // the column.
        const qreal letter =
            QFontMetricsF(Theme()->property("metaFont").value<QFont>())
                .averageCharWidth();
        const qreal spacing = ToolRowOf(title->parentItem()->parentItem())
                                  ->property("gap")
                                  .toReal();
        QVERIFY2(
            gap <= spacing + 2 * letter,
            qPrintable(
                QString("%1 > %2 + 2 * %3").arg(gap).arg(spacing).arg(letter)));
        QVERIFY2(gap >= 0, qPrintable(QString::number(gap)));
    }

    // The counts of an edit are of the whole diff, not of the rows that the
    // card shows (it stops at 60).
    void TheCountsOfALongEditAreOfAllItsLines() {
        QString added;
        for (int line = 0; line < 100; ++line) {
            added += QString("line %1\n").arg(line);
        }
        QJsonObject edit = Tool(1, "completed");
        edit["name"] = "Edit";
        edit["title"] = "Edit a.txt";
        edit["diffs"] = QJsonArray{QJsonObject{
            {"path", "a.txt"}, {"oldText", "gone\n"}, {"newText", added}}};
        Boot({{"open", Result(Snapshot({Message(0, "user", "go"), edit}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(
            Named("chatToolAdded") != nullptr && Shown(Named("chatToolAdded")),
            TIMEOUT_MS);
        QCOMPARE(Named("chatToolAdded")->property("text").toString(), "+100");
        QCOMPARE(Named("chatToolRemoved")->property("text").toString(),
                 QString::fromUtf8("\u22121"));
        // The card shows the 60 rows and a line for the rest.
        Click(Named("chatToolPill"));
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatDiffRow").size(), 61,
                                  TIMEOUT_MS);
    }

    // The strip with the pinned prompt lies in the column, at the edge of
    // the bubble, in its colour; its lines are no longer than the column.
    void ThePinnedPromptIsInTheColumnOnAWideWindow() {
        QVERIFY(WriteSettings({{"uiFontSize", 8}}));
        BootPrompt(0, QString("word ").repeated(60));
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForAWidePanel();
        QTRY_VERIFY_WITH_TIMEOUT(PinnedShown(), TIMEOUT_MS);
        QQuickItem* strip = In("chatPinnedPrompt");
        QQuickItem* text = In("chatPinnedPromptText");
        const qreal column = ColumnText();
        const qreal left = (Feed()->width() - (column + 16)) / 2;
        QTRY_VERIFY2_WITH_TIMEOUT(
            qAbs(strip->mapToItem(Feed(), QPointF(strip->width(), 0)).x() -
                 (left + column + 8)) <= 1.5,
            qPrintable(QString::number(strip->width())), TIMEOUT_MS);
        QVERIFY(qAbs(strip->mapToItem(Feed(), QPointF(0, 0)).x() -
                     (left + 8)) <= 1.5);
        QVERIFY(text->width() <= column);
        QCOMPARE(strip->property("color").value<QColor>(),
                 Theme()->property("promptBackground").value<QColor>());
        QVERIFY(testing::SaveSnapshot(Window(), "pinned_wide"));
    }

    // Thinking is one line, not a block of text, and starts with its mark.
    void ThinkingIsOneMutedLine() {
        const QString thought =
            QString("A long thought that goes on ").repeated(40);
        Boot({{"open", Result(Snapshot({Message(0, "user", "go"),
                                        Message(1, "thinking", thought)}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(AnyText([](const QString& text) {
                                     return text.startsWith("Thought: A long");
                                 }),
                                 TIMEOUT_MS);
        QQuickItem* line = AssistantText("Thought: A long");
        QCOMPARE(line->property("lineCount").toInt(), 1);
        QVERIFY(line->property("truncated").toBool());
        // Muted, and with the bulb before it.
        QCOMPARE(line->property("color").value<QColor>(),
                 Theme()->property("textMuted").value<QColor>());
        QQuickItem* bulb = nullptr;
        for (QQuickItem* sibling : line->parentItem()->childItems()) {
            if (sibling->property("paths").isValid()) {
                bulb = sibling;
            }
        }
        QVERIFY(bulb != nullptr);
        QVERIFY(
            bulb->property("paths").toString().contains("M9 16a5 5 0 1 1 6 0"));
        QCOMPARE(bulb->property("color").value<QColor>(),
                 Theme()->property("textMuted").value<QColor>());
        QVERIFY(testing::SaveSnapshot(Window(), "thinking"));
    }

    // A thought is folded at first; a click, Enter and Space unfold it to the
    // whole text in the muted markdown, and fold it again.
    void AThoughtUnfoldsToItsWholeText() {
        const QString thought =
            QString("A long thought that goes on. ").repeated(12) +
            "It ends with **the answer**.";
        Boot({{"open", Result(Snapshot({Message(0, "user", "go"),
                                        Message(1, "thinking", thought)}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* line = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (line = Named("chatThought")) != nullptr && Shown(line),
            TIMEOUT_MS);
        if (line == nullptr) {
            return;
        }
        QVERIFY(Named("chatThoughtText") == nullptr);
        QVERIFY(Shown(Named("chatThoughtChevron")));
        QAccessibleInterface* access = AccessibleOf(line);
        QVERIFY(access != nullptr);
        QCOMPARE(access->role(), QAccessible::Button);
        QVERIFY(access->state().expandable);
        QVERIFY(!access->state().expanded);
        const auto unfolded = [this] {
            QQuickItem* text = Named("chatThoughtText");
            return text != nullptr && Shown(text) &&
                   DocumentOf(text)->toPlainText().endsWith(
                       "It ends with the answer.");
        };
        Click(line);
        QTRY_VERIFY_WITH_TIMEOUT(unfolded(), TIMEOUT_MS);
        QVERIFY(access->state().expanded);
        QQuickItem* text = Named("chatThoughtText");
        QVERIFY(text->property("lineCount").toInt() > 1);
        QVERIFY(text->property("selectByMouse").toBool());
        QCOMPARE(text->property("color").value<QColor>(),
                 Theme()->property("textSecondary").value<QColor>());
        // A selection of the thought is quoted as one of an answer is, and
        // goes with the text when it is folded.
        QVERIFY(QMetaObject::invokeMethod(text, "selectAll"));
        QTRY_VERIFY_WITH_TIMEOUT(Shown(In("chatQuoteButton")), TIMEOUT_MS);
        Click(line);
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") == nullptr,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatQuoteButton")->isVisible(),
                                 TIMEOUT_MS);
        // The keyboard that was in the text is on the line.
        QVERIFY(line->hasActiveFocus());
        NextFrame();
        QVERIFY(testing::SaveSnapshot(Window(), "thought_focused"));
        for (const Qt::Key key : {Qt::Key_Return, Qt::Key_Space}) {
            QTest::keyClick(Window(), key);
            QTRY_VERIFY_WITH_TIMEOUT(unfolded(), TIMEOUT_MS);
            QTest::keyClick(Window(), key);
            QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") == nullptr,
                                     TIMEOUT_MS);
        }
    }

    // A thought without a text is no button, and Tab passes it by on its way
    // through the pills and the thoughts in the order of the rows.
    void AnEmptyThoughtDoesNotUnfoldAndTakesNoTab() {
        Boot({{"open", Result(Snapshot({Message(0, "user", "go"), FoldedRead(1),
                                        Message(2, "thinking", ""),
                                        Message(3, "thinking", "A thought."),
                                        FoldedRead(4)}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("chatThought").size(), 2,
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(4)), TIMEOUT_MS);
        QQuickItem* empty = RowItem(2)->findChild<QQuickItem*>("chatThought");
        QQuickItem* full = RowItem(3)->findChild<QQuickItem*>("chatThought");
        QVERIFY(empty != nullptr && full != nullptr);
        QVERIFY(!RowItem(2)
                     ->findChild<QQuickItem*>("chatThoughtChevron")
                     ->isVisible());
        QCOMPARE(AccessibleOf(empty)->role(), QAccessible::StaticText);
        const qreal height = RowItem(2)->height();
        Click(empty);
        QVERIFY(Named("chatThoughtText") == nullptr);
        QCOMPARE(RowItem(2)->height(), height);
        Feed()->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(Feed()->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(FocusedPill(), 1, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(full->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(FocusedPill(), 4, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(full->hasActiveFocus(), TIMEOUT_MS);
        // Nor is it expanded for a screen reader when the setting unfolds.
        ExpandThoughts(true);
        QTRY_VERIFY_WITH_TIMEOUT(Unfolded(3), TIMEOUT_MS);
        QVERIFY(!AccessibleOf(empty)->state().expanded);
    }

    // Unfolding scrolls just enough for the whole text: the last line of a
    // long feed shows it, a text taller than the feed leaves the line at the
    // top, clear of the pinned prompt. What comes later moves neither.
    void UnfoldingTheLastThoughtShowsItsText_data() {
        QTest::addColumn<int>("sentences");
        QTest::newRow("short") << 20;
        QTest::newRow("tall") << 400;
    }

    void UnfoldingTheLastThoughtShowsItsText() {
        QFETCH(int, sentences);
        QJsonArray items = Messages(0, 41);
        items.append(
            Message(41, "thinking",
                    QString("A thought to read. ").repeated(sentences) +
                        "\n\n```cpp\nint x;\n```"));
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* line = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((line = Named("chatThought")) != nullptr &&
                                     Shown(line) && FeedAtEnd(),
                                 TIMEOUT_MS);
        if (line == nullptr) {
            return;
        }
        Click(line);
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") != nullptr,
                                 TIMEOUT_MS);
        NextFrame();
        QQuickItem* text = Named("chatThoughtText");
        const qreal top = line->mapToItem(Feed(), QPointF()).y();
        const qreal bottom =
            text->mapToItem(Feed(), QPointF(0, text->height())).y();
        QQuickItem* pinned = In("chatPinnedPrompt");
        const qreal covered = pinned->isVisible() ? pinned->height() : 0;
        QVERIFY2(top >= covered, qPrintable(QString::number(top)));
        if (bottom > Feed()->height()) {
            QCOMPARE(sentences, 400);
            // At the top, with at most the room of the pinned prompt above.
            QVERIFY2(top <= pinned->height() + 8,
                     qPrintable(QString::number(top)));
        } else {
            QCOMPARE(sentences, 20);
            // No further than the text needs.
            QVERIFY2(bottom >= Feed()->height() - 8,
                     qPrintable(QString::number(bottom)));
        }
        const qreal at = line->mapToScene(QPointF()).y();
        Publish(ONE + ".items",
                {{"rev", 2},
                 {"items",
                  QJsonArray{Message(42, "assistant", "A later answer.")}}});
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 43, TIMEOUT_MS);
        NextFrame();
        QCOMPARE(line->mapToScene(QPointF()).y(), at);
    }

    // With the setting every thought is unfolded: the one of the snapshot, one
    // that comes later and one from the history. A person still folds one,
    // until the setting is switched or its row is reused.
    void TheSettingUnfoldsEveryThought() {
        QJsonArray items{
            Message(100, "thinking", "A thought of the snapshot.")};
        for (const QJsonValue& item : Messages(101, 60)) {
            items.append(item);
        }
        Boot({{"open", Result(Snapshot(items, "idle", "ready", true))},
              {"history:100",
               Result(QJsonObject{
                   {"rev", 1},
                   {"items",
                    QJsonArray{Message(99, "thinking", "An older thought.")}},
                   {"more", false}})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpandThoughts(true);
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        Publish(
            ONE + ".items",
            {{"rev", 2},
             {"items", QJsonArray{Message(161, "thinking", "A new one.")}}});
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 62, TIMEOUT_MS);
        // Unfolding by the setting does not stop the following.
        QTRY_VERIFY_WITH_TIMEOUT(Unfolded(61) && FeedAtEnd(), TIMEOUT_MS);

        Feed()->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(Feed()->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Home);
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 63, TIMEOUT_MS);
        // The page is in before the feed is put back to what was read: a Home
        // sent between the two would be undone.
        QTRY_COMPARE_WITH_TIMEOUT(TopRow(), 1, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Home);
        QTRY_VERIFY_WITH_TIMEOUT(Unfolded(0) && Unfolded(1), TIMEOUT_MS);

        QQuickItem* line = RowItem(0)->findChild<QQuickItem*>("chatThought");
        Click(line);
        QTRY_VERIFY_WITH_TIMEOUT(!Unfolded(0), TIMEOUT_MS);
        QVERIFY(Unfolded(1));
        line->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(line->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(Unfolded(0), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!Unfolded(0), TIMEOUT_MS);

        // Switching the setting drops what the person did. The keyboard of a
        // text that goes is on its line.
        QQuickItem* text = Named("chatThoughtText");
        QVERIFY(text != nullptr);
        text->forceActiveFocus(Qt::OtherFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(text->hasActiveFocus(), TIMEOUT_MS);
        ExpandThoughts(false);
        QTRY_VERIFY_WITH_TIMEOUT(
            Window()->activeFocusItem() != nullptr &&
                Window()->activeFocusItem()->objectName() == "chatThought",
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") == nullptr,
                                 TIMEOUT_MS);
        ExpandThoughts(true);
        QTRY_VERIFY_WITH_TIMEOUT(Unfolded(0) && Unfolded(1), TIMEOUT_MS);

        // A row that went to the pool comes back unfolded.
        Click(RowItem(0)->findChild<QQuickItem*>("chatThought"));
        QTRY_VERIFY_WITH_TIMEOUT(!Unfolded(0), TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(Feed(), "positionViewAtEnd"));
        QTRY_VERIFY_WITH_TIMEOUT(Unfolded(62), TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(Feed(), "positionViewAtBeginning"));
        QTRY_VERIFY_WITH_TIMEOUT(Unfolded(0), TIMEOUT_MS);
        QVERIFY(SaveCapture("expanded"));
    }

    // A feed that fits whole once the thoughts are folded follows again, also
    // when the person had scrolled up in it.
    void FoldingByTheSettingFollowsAFeedThatThenFits() {
        const QString thought = QString("A thought to read. ").repeated(40);
        QJsonArray items;
        for (int seq = 0; seq < 6; ++seq) {
            items.append(Message(seq, "thinking", thought));
        }
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpandThoughts(true);
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(5)) && FeedAtEnd(), TIMEOUT_MS);
        ScrollToTopKeepingTheInput();
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpandThoughts(false);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(5)) && FeedAtEnd(), TIMEOUT_MS);
        Publish(ONE + ".items", {{"rev", 2}, {"items", Messages(6, 60)}});
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 66, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(65)) && FeedAtEnd(), TIMEOUT_MS);
    }

    // A panel that is made anew takes the saved setting.
    void ANewPanelTakesTheSavedSetting() {
        Boot({{"open",
               Result(Snapshot({Message(0, "thinking", "A thought.")}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpandThoughts(true);
        const Layout both = Shell_->CurrentLayout();
        LayoutNode list;
        list.Instance = "list";
        list.Panel = LIST;
        Layout only;
        only.Root = std::move(list);
        const QPointer<QQuickItem> old = Panel();
        Shell_->SetLayout(only);
        QTRY_VERIFY_WITH_TIMEOUT(old == nullptr, TIMEOUT_MS);
        Shell_->SetLayout(both);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("list") != nullptr &&
                                     Panel() != nullptr &&
                                     Panel()->width() > 200,
                                 TIMEOUT_MS);
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Unfolded(0), TIMEOUT_MS);
    }

    // Switching the setting keeps the row at the top of the view where it is,
    // and a feed at its end stays there while the thought grows.
    void SwitchingTheThoughtsKeepsThePlace_data() {
        QTest::addColumn<bool>("end");
        // The row at the top of the view when it is not at the end: a message
        // between thoughts, or a thought that is partly above the view.
        QTest::addColumn<int>("top");
        QTest::newRow("message") << false << 21;
        QTest::newRow("thought") << false << 20;
        QTest::newRow("end") << true << -1;
    }

    void SwitchingTheThoughtsKeepsThePlace() {
        QFETCH(bool, end);
        QFETCH(int, top);
        const QString thought = QString("A thought to read. ").repeated(40);
        QJsonArray items;
        for (int seq = 0; seq < 40; ++seq) {
            items.append(seq % 2 == 0
                             ? Message(seq, "thinking", thought)
                             : Message(seq, "assistant",
                                       QString("Message number %1").arg(seq)));
        }
        items.append(Message(40, "thinking", thought));
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(40)) && FeedAtEnd(), TIMEOUT_MS);
        QQuickItem* feed = Feed();
        int row = -1;
        qreal at = 0;
        if (!end) {
            feed->forceActiveFocus(Qt::TabFocusReason);
            QTRY_VERIFY_WITH_TIMEOUT(feed->hasActiveFocus(), TIMEOUT_MS);
            // A key of the person: the feed no longer follows.
            QTest::keyClick(Window(), Qt::Key_PageUp);
            QVERIFY(QMetaObject::invokeMethod(feed, "positionViewAtIndex",
                                              Q_ARG(int, top), Q_ARG(int, 0)));
            feed->setProperty("contentY",
                              feed->property("contentY").toDouble() + 6);
            NextFrame();
            row = TopRow();
            QCOMPARE(row, top);
            QVERIFY(!FeedAtEnd());
            at = RowItem(row)->mapToItem(feed, QPointF()).y();
        }
        const auto kept = [&] {
            NextFrame();
            if (end) {
                return FeedAtEnd();
            }
            return TopRow() == row &&
                   qAbs(RowItem(row)->mapToItem(feed, QPointF()).y() - at) < 1;
        };
        for (const bool on : {true, false, true}) {
            ExpandThoughts(on);
            QVERIFY2(
                kept(),
                qPrintable(
                    QString("row %1 at %2, on %3").arg(row).arg(at).arg(on)));
        }
        if (end) {
            Publish(ONE + ".items",
                    {{"rev", 2},
                     {"items", QJsonArray{Message(40, "thinking",
                                                  thought.repeated(3))}}});
            QTRY_VERIFY_WITH_TIMEOUT(
                RowItem(40)->height() > feed->height() / 2 && FeedAtEnd(),
                TIMEOUT_MS);
        }
    }

    // In a feed that fits whole, unfolding does not move the line and stops
    // the following: what comes later does not push the thought away. Folding
    // the thought, or going to the end, follows again.
    void AnUnfoldedThoughtStopsTheFollowing_data() {
        QTest::addColumn<bool>("fold");
        QTest::newRow("fold") << true;
        QTest::newRow("end") << false;
    }

    void AnUnfoldedThoughtStopsTheFollowing() {
        QFETCH(bool, fold);
        Boot({{"open",
               Result(Snapshot({Message(0, "user", "go"),
                                Message(1, "thinking", "A thought.")}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* line = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (line = Named("chatThought")) != nullptr && Shown(line),
            TIMEOUT_MS);
        if (line == nullptr) {
            return;
        }
        NextFrame();
        const qreal at = line->mapToScene(QPointF()).y();
        Click(line);
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") != nullptr,
                                 TIMEOUT_MS);
        NextFrame();
        QCOMPARE(line->mapToScene(QPointF()).y(), at);
        if (fold) {
            Click(line);
            QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") == nullptr,
                                     TIMEOUT_MS);
        }
        Publish(ONE + ".items", {{"rev", 2}, {"items", Messages(2, 60)}});
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 62, TIMEOUT_MS);
        if (!fold) {
            NextFrame();
            QCOMPARE(line->mapToScene(QPointF()).y(), at);
            Feed()->forceActiveFocus(Qt::OtherFocusReason);
            QTest::keyClick(Window(), Qt::Key_End);
            QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
            Publish(ONE + ".items", {{"rev", 3}, {"items", Messages(62, 20)}});
            QTRY_COMPARE_WITH_TIMEOUT(Rows(), 82, TIMEOUT_MS);
        }
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(Rows() - 1)) && FeedAtEnd(),
                                 TIMEOUT_MS);
    }

    // The keyboard in the text of a thought that goes to the pool goes to
    // the feed.
    void APooledThoughtTextGivesTheKeyboardToTheFeed() {
        QJsonArray items{Message(0, "thinking", "A thought.")};
        for (int seq = 1; seq < 60; ++seq) {
            items.append(FoldedRead(seq));
        }
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        UnfoldTheFirstThought();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* text = Named("chatThoughtText");
        QVERIFY(QMetaObject::invokeMethod(text, "selectAll"));
        QTRY_VERIFY_WITH_TIMEOUT(text->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(Feed(), "positionViewAtEnd"));
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") == nullptr,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Window()->activeFocusItem(), Feed(),
                                  TIMEOUT_MS);
    }

    // Folding while the keyboard is elsewhere leaves nothing in the thought
    // to come back to.
    void FoldingFromOutsideLeavesTheKeyboardOfTheFeedOnIt() {
        Boot({{"open",
               Result(Snapshot({Message(0, "thinking", "A thought.")}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        UnfoldTheFirstThought();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* text = Named("chatThoughtText");
        QVERIFY(QMetaObject::invokeMethod(text, "selectAll"));
        QTRY_VERIFY_WITH_TIMEOUT(text->hasActiveFocus(), TIMEOUT_MS);
        QQuickItem* list = PanelByInstance("list");
        list->forceActiveFocus(Qt::OtherFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(!Feed()->hasActiveFocus(), TIMEOUT_MS);
        Click(Named("chatThought"));
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") == nullptr,
                                 TIMEOUT_MS);
        Feed()->forceActiveFocus(Qt::OtherFocusReason);
        QTRY_COMPARE_WITH_TIMEOUT(Window()->activeFocusItem(), Feed(),
                                  TIMEOUT_MS);
    }

    // A thought or a pill that had the keyboard of the feed, and no longer
    // has it, does not take it back when it goes to the pool.
    void APooledRowDoesNotTakeTheKeyboardFromAnotherPanel_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("thought") << "chatThought";
        QTest::newRow("tool") << "chatToolPill";
    }

    void APooledRowDoesNotTakeTheKeyboardFromAnotherPanel() {
        QFETCH(QString, name);
        Boot({{"open",
               Result(Snapshot({name == "chatThought"
                                    ? Message(0, "thinking", "A thought.")
                                    : FoldedRead(0)}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* row = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((row = Named(name)) != nullptr && Shown(row),
                                 TIMEOUT_MS);
        if (row == nullptr) {
            return;
        }
        row->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(row->hasActiveFocus(), TIMEOUT_MS);
        QQuickItem* list = PanelByInstance("list");
        list->forceActiveFocus(Qt::OtherFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(!row->hasActiveFocus(), TIMEOUT_MS);
        QQuickItem* kept = Window()->activeFocusItem();
        Publish(ONE + ".items", {{"rev", 2}, {"items", Messages(1, 79)}});
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 80, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(79)) && RowItem(0) == nullptr,
                                 TIMEOUT_MS);
        NextFrame();
        QCOMPARE(Window()->activeFocusItem(), kept);
    }

    // The button of the selection of a thought follows it when a pill above
    // unfolds.
    void TheQuoteButtonFollowsTheThoughtDown() {
        Boot({{"open",
               Result(Snapshot(
                   {FoldedRead(0), Message(1, "thinking", "A thought.")}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* line = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (line = Named("chatThought")) != nullptr && Shown(line),
            TIMEOUT_MS);
        if (line == nullptr) {
            return;
        }
        Click(line);
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* text = Named("chatThoughtText");
        QVERIFY(QMetaObject::invokeMethod(text, "selectAll"));
        QQuickItem* quote = In("chatQuoteButton");
        QTRY_VERIFY_WITH_TIMEOUT(Shown(quote), TIMEOUT_MS);
        const auto gap = [&] {
            return quote->mapToScene(QPointF()).y() -
                   text->mapToScene(QPointF()).y();
        };
        NextFrame();
        const qreal before = gap();
        const qreal textAt = text->mapToScene(QPointF()).y();
        Click(Named("chatToolPill"));
        QTRY_VERIFY_WITH_TIMEOUT(text->mapToScene(QPointF()).y() > textAt,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(gap(), before, TIMEOUT_MS);
    }

    // The ring of the text of a thought is the ring of an answer: room of 4
    // above the text, the same edges, clear of the scroll bar.
    void TheRingOfAThoughtTextIsThatOfAnAnswer() {
        QJsonArray items = Messages(0, 41);
        items.append(Message(41, "thinking", "A thought."));
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        // A narrow panel: the column is the whole width, under the bar.
        Window()->resize(640, Window()->height());
        Open();
        QQuickItem* line = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((line = Named("chatThought")) != nullptr &&
                                     Shown(line) && FeedAtEnd(),
                                 TIMEOUT_MS);
        if (line == nullptr) {
            return;
        }
        Click(line);
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* text = Named("chatThoughtText");
        QVERIFY(QMetaObject::invokeMethod(text, "selectAll"));
        QQuickItem* ring = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (ring = Named("chatThoughtTextRing")) != nullptr &&
                ring->isVisible(),
            TIMEOUT_MS);
        if (ring == nullptr) {
            return;
        }
        NextFrame();
        QQuickItem* answer = RowItem(39)->findChild<QQuickItem*>("chatRowRing");
        QVERIFY(answer != nullptr);
        QCOMPARE(ring->x(), answer->x());
        QCOMPARE(ring->width(), answer->width());
        QCOMPARE(ring->y(), text->parentItem()->y() - 4);
        QCOMPARE(ring->height(), text->height() + 8);
    }

    // The line of a thought is 24 high for the mouse.
    void TheLineOfAThoughtIsATargetOf24() {
        Boot({{"open",
               Result(Snapshot({Message(0, "user", "go"),
                                Message(1, "thinking", "A thought.")}))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* line = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (line = Named("chatThought")) != nullptr && Shown(line),
            TIMEOUT_MS);
        if (line == nullptr) {
            return;
        }
        NextFrame();
        // Above the line folds and unfolds; below it, only while folded: the
        // unfolded text lies there.
        bool unfolded = false;
        for (const int off : {-11, -11, 11, -11}) {
            const QPointF at = line->mapToScene(
                QPointF(line->width() / 2, line->height() / 2 + off));
            QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                              at.toPoint());
            unfolded = !unfolded;
            QTRY_VERIFY_WITH_TIMEOUT(
                (Named("chatThoughtText") != nullptr) == unfolded, TIMEOUT_MS);
        }
    }

    // A thought that went out of view comes back folded.
    void APooledThoughtIsFoldedAgain() {
        QJsonArray items{Message(0, "thinking", "A thought.")};
        for (int seq = 1; seq < 60; ++seq) {
            items.append(FoldedRead(seq));
        }
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 60, TIMEOUT_MS);
        Feed()->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(Feed()->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Home);
        QQuickItem* line = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (line = Named("chatThought")) != nullptr && Shown(line),
            TIMEOUT_MS);
        if (line == nullptr) {
            return;
        }
        Click(line);
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") != nullptr,
                                 TIMEOUT_MS);
        Feed()->forceActiveFocus(Qt::OtherFocusReason);
        QTest::keyClick(Window(), Qt::Key_End);
        QTRY_VERIFY_WITH_TIMEOUT(FeedAtEnd(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") == nullptr,
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Home);
        QTRY_VERIFY_WITH_TIMEOUT(RowItem(0) != nullptr && Shown(RowItem(0)),
                                 TIMEOUT_MS);
        NextFrame();
        QVERIFY(Named("chatThoughtText") == nullptr);
    }

    void TheFeedIsDrawnInTheLightAndTheDarkTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<QString>("scene");
        for (const char* scene : {"mixed",
                                  "narrow",
                                  "bigfont",
                                  "longrequest",
                                  "longpath",
                                  "failed",
                                  "edit",
                                  "thinking",
                                  "unfolded",
                                  "editopen",
                                  "waiting",
                                  "focused",
                                  "pinned",
                                  "bigbubble",
                                  "cut",
                                  "inputidle",
                                  "inputrunning",
                                  "inputbigidle",
                                  "inputbigrunning",
                                  "inputfooter",
                                  "thoughtfolded",
                                  "thoughtopen",
                                  "thoughtnarrow",
                                  "thoughtlast",
                                  "thoughtring",
                                  "thoughtringnarrow"}) {
            QTest::newRow(qPrintable(QStringLiteral("light-%1").arg(scene)))
                << false << QString(scene);
            QTest::newRow(qPrintable(QStringLiteral("dark-%1").arg(scene)))
                << true << QString(scene);
        }
    }

    // The feed for a person to look at (ROOST_TEST_SNAPSHOTS names the
    // directory); it checks only that the scene is there.
    void TheFeedIsDrawnInTheLightAndTheDarkTheme() {
        QFETCH(bool, dark);
        QFETCH(QString, scene);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            settings["theme"] = "test";
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        if (scene == "bigfont" || scene == "bigbubble") {
            settings["uiFontSize"] = 32.5;
            settings["terminalFont"] = QJsonObject{{"size", 32.5}};
        }
        if (scene.startsWith("inputbig")) {
            settings["uiFontSize"] = 26;
            settings["terminalFont"] = QJsonObject{{"size", 26}};
        }
        QVERIFY(WriteSettings(settings));
        const auto tool = [](int seq, const QString& status,
                             const QString& name, const QString& title,
                             const QString& output = QString()) {
            QJsonObject item = Tool(seq, status);
            item["name"] = name;
            item["title"] = title;
            if (!output.isEmpty()) {
                item["output"] = output;
            }
            return item;
        };
        const QString error =
            "src/core/pty.cpp:12:10: fatal error: 'pty.h' file not found\n"
            "   12 | #include <pty.h>\n"
            "      |          ^~~~~~~\n"
            "1 error generated.";
        QJsonObject edit =
            tool(4, "completed", "Edit", "Edit src/core/pty.cpp");
        edit["diffs"] = QJsonArray{
            QJsonObject{{"path", "src/core/pty.cpp"},
                        {"oldText", "#include <pty.h>\nint a;\n"},
                        {"newText",
                         "#if defined(__APPLE__)\n#include <util.h>\n#else\n"
                         "#include <pty.h>\n#endif\nint a;\n"}}};
        const QJsonObject plan{
            {"id", "plan"},
            {"seq", 6},
            {"kind", "plan"},
            {"entries",
             QJsonArray{
                 QJsonObject{{"content", "Find why the Linux build fails"},
                             {"status", "completed"}},
                 QJsonObject{{"content", "Guard the include by platform"},
                             {"status", "in_progress"}},
                 QJsonObject{{"content", "Run the pty tests"},
                             {"status", "pending"}}}}};
        QJsonArray items;
        if (scene == "longrequest") {
            items = {Message(0, "user",
                             "The build fails on Linux after the last merge. "
                             "Find why, fix it, then run the pty tests, and "
                             "also check that the macOS build still works "
                             "with the guard, and write down in the commit "
                             "message why the header differs between the two "
                             "platforms, so that nobody removes the guard "
                             "later by mistake."),
                     Message(1, "assistant", "On it."),
                     Message(2, "user", "Short one.")};
        } else if (scene == "longpath") {
            items = {Message(0, "user", "Read it"),
                     tool(1, "completed", "Read",
                          "Read /Users/someone/work/project/src/core/platform/"
                          "linux/terminal/pty_support/pty_open_helpers.cpp"),
                     tool(2, "completed", "Read", "Read src/a.cpp"),
                     tool(3, "failed", "Bash",
                          "cmake --build build/dev --target chat_panel_test "
                          "--parallel 4 -- VERBOSE=1 CXX_FLAGS=-Wall",
                          error)};
        } else if (scene == "failed") {
            items = {
                Message(0, "user", "Build it"),
                tool(1, "failed", "Bash", "cmake --build build/dev -j4", error),
                Message(2, "assistant", "The header is missing.")};
        } else if (scene == "edit") {
            edit["seq"] = 1;
            items = {Message(0, "user", "Guard the include"), edit,
                     Message(2, "assistant", "Guarded.")};
        } else if (scene == "unfolded") {
            items = {Message(0, "user", "Run the check"),
                     tool(1, "completed", "Bash", "ctest --preset dev -R pty",
                          "1/1 Test #1: pty_test ........ Passed  0.42 sec\n"
                          "100% tests passed, 0 tests failed out of 1"),
                     tool(2, "completed", "Read", "Read src/core/pty.cpp",
                          "#include <pty.h>"),
                     Message(3, "assistant", "The pty test passes.")};
        } else if (scene == "editopen") {
            edit["seq"] = 1;
            items = {Message(0, "user", "Guard the include"), edit,
                     Message(2, "assistant", "Guarded.")};
        } else if (scene == "waiting") {
            items = {Message(0, "user", "Clean the build"),
                     tool(1, "waiting", "Bash", "rm -rf build/dev",
                          "Remove build/dev and everything in it?")};
        } else if (scene == "focused") {
            items = {Message(0, "user", "Read it"),
                     tool(1, "completed", "Read", "Read src/core/pty.cpp",
                          "#include <pty.h>"),
                     tool(2, "completed", "Bash", "ctest --preset dev",
                          "100% tests passed")};
        } else if (scene == "pinned") {
            items = {Message(0, "user",
                             "The build fails on Linux after the last merge. "
                             "Find why, fix it, then run the pty tests, and "
                             "also check that the macOS build still works "
                             "with the guard, and write down in the commit "
                             "message why the header differs between the two "
                             "platforms.")};
            for (int seq = 1; seq < 14; ++seq) {
                items.append(Message(
                    seq, "assistant",
                    QString("Part %1. ").arg(seq) +
                        QString("The guard is by platform. ").repeated(12)));
            }
        } else if (scene == "bigbubble") {
            items = {Message(0, "user",
                             "The build fails on Linux after the last merge. "
                             "Find why, fix it, then run the pty tests, and "
                             "also check that the macOS build still works."),
                     Message(1, "assistant", "On it."),
                     Message(2, "user", "Short one.")};
        } else if (scene == "cut") {
            QJsonObject cut = tool(1, "completed", "Bash", "ctest --preset dev",
                                   "line 1\nline 2\nline 3\nline 4");
            cut["truncated"] = true;
            items = {Message(0, "user", "Run it"), cut};
        } else if (scene == "thoughtlast") {
            items = Messages(0, 40);
            items.append(Message(40, "thinking",
                                 QString("A thought to read. ").repeated(20)));
        } else if (scene.startsWith("thought")) {
            items = {
                Message(0, "user", "Why does it fail?"),
                Message(1, "assistant", "Let me look at the include."),
                Message(2, "thinking",
                        "**Checking the header.** `pty.h` is Linux-only; "
                        "macOS declares `openpty` in `util.h`, so the include "
                        "needs a guard by platform before anything else in "
                        "`pty.cpp` is touched."),
                tool(3, "completed", "Read", "Read src/core/pty.cpp",
                     "#include <pty.h>")};
        } else if (scene == "thinking") {
            items = {Message(0, "user", "Why does it fail?"),
                     Message(1, "thinking",
                             "The error is a missing header: pty.h is "
                             "Linux-only, macOS has openpty in util.h, so the "
                             "include needs a guard by platform before "
                             "anything else is touched in this file."),
                     Message(2, "thinking", "")};
        } else {
            items = {
                Message(0, "user",
                        "The build fails on Linux after the last merge. Find "
                        "why, fix it, then run the pty tests."),
                Message(1, "thinking",
                        "The error is a missing header: pty.h is Linux-only, "
                        "macOS has openpty in util.h."),
                tool(2, "completed", "Read", "Read src/core/pty.cpp",
                     "#include <pty.h>"),
                tool(3, "failed", "Bash", "cmake --build build/dev -j4", error),
                Message(4, "assistant",
                        "The Linux build fails because `pty.cpp` includes "
                        "`<pty.h>`, which exists only on Linux; macOS "
                        "declares `openpty` in `<util.h>`. I'll guard the "
                        "include by platform:\n\n```cpp\n#if "
                        "defined(__APPLE__)\n#include <util.h>  // openpty on "
                        "macOS\n#else\n#include <pty.h>\n#endif\n```\n\n"
                        "Then I'll rebuild and run the **pty** tests."),
                edit,
                plan,
                tool(7, "pending", "Bash", "ctest --preset dev -R pty")};
            edit["seq"] = 5;
            items[5] = edit;
        }
        const bool input = scene.startsWith("input");
        QJsonObject snapshot =
            Snapshot(items, scene.endsWith("running") ? "working" : "idle");
        if (scene == "inputfooter") {
            snapshot["status"] = QJsonObject{
                {"state", "idle"},
                {"model", "claude-opus-5-5"},
                {"mode", "acceptEdits"},
                {"statusLine",
                 StatusLineOf(QJsonArray{
                     QJsonArray{Span("main ", 2, {}, true),
                                Span("3 changed", 3)},
                     QJsonArray{Span("context ", {}, {}, false, true),
                                Span("42%")}})}};
        }
        Boot({{"open", Result(snapshot)}, {"columns", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        const int count = static_cast<int>(items.size());
        if (scene == "thoughtnarrow" || scene == "thoughtringnarrow") {
            Window()->resize(640, Window()->height());
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() < 450, TIMEOUT_MS);
        } else if (scene == "narrow") {
            Window()->resize(480, Window()->height());
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() < 300, TIMEOUT_MS);
        } else if (scene == "bigfont" || scene == "bigbubble" ||
                   scene.startsWith("inputbig")) {
            const qreal before = Panel()->width();
            Window()->resize(1500, 1100);
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() > before, TIMEOUT_MS);
        } else {
            // A running input scene is shorter than its feed, so that the
            // "to end" button shows.
            Window()->resize(1240, scene == "inputrunning" ? 560 : 800);
            QTRY_VERIFY_WITH_TIMEOUT(Panel()->width() > 700, TIMEOUT_MS);
        }
        QTRY_VERIFY2_WITH_TIMEOUT(Rows() == count, qPrintable(Described()),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(count - 1)), TIMEOUT_MS);
        if (scene == "unfolded" || scene == "editopen" || scene == "cut") {
            // The pill of the tool the scene is about, unfolded by a click.
            QQuickItem* pill = scene == "unfolded"
                                   ? PillOf("ctest --preset dev -R pty")
                               : scene == "cut" ? PillOf("ctest --preset dev")
                                                : Named("chatToolPill");
            Click(pill);
            QTRY_VERIFY_WITH_TIMEOUT(Shown(Named("chatToolBody")), TIMEOUT_MS);
        } else if (scene.startsWith("thought") && scene != "thoughtfolded") {
            Click(Named("chatThought"));
            QTRY_VERIFY_WITH_TIMEOUT(Named("chatThoughtText") != nullptr,
                                     TIMEOUT_MS);
            if (scene.startsWith("thoughtring")) {
                QVERIFY(QMetaObject::invokeMethod(Named("chatThoughtText"),
                                                  "selectAll"));
            }
        } else if (scene == "focused") {
            QQuickItem* pill = PillOf("src/core/pty.cpp");
            Feed()->forceActiveFocus(Qt::TabFocusReason);
            QTRY_VERIFY_WITH_TIMEOUT(Feed()->hasActiveFocus(), TIMEOUT_MS);
            for (int tab = 0; tab < 4 && !pill->hasActiveFocus(); ++tab) {
                QTest::keyClick(Window(), Qt::Key_Tab);
            }
            QTRY_VERIFY_WITH_TIMEOUT(pill->hasActiveFocus(), TIMEOUT_MS);
        } else if (scene == "pinned") {
            QTRY_VERIFY_WITH_TIMEOUT(PinnedShown(), TIMEOUT_MS);
        } else if (input) {
            // A line in the field; the running scenes are away from the end,
            // so that the "to end" button is there.
            if (scene.endsWith("running")) {
                ScrollToTopKeepingTheInput();
                if (QTest::currentTestFailed()) {
                    return;
                }
            }
            In("chatInput")->forceActiveFocus();
            QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(),
                                     TIMEOUT_MS);
            Type("Also check the macOS build");
            QTRY_COMPARE_WITH_TIMEOUT(
                In("chatInput")->property("text").toString(),
                QString("Also check the macOS build"), TIMEOUT_MS);
        }
        NextFrame();
        NextFrame();
        QVERIFY(SaveCapture(
            QStringLiteral("%1-%2").arg(dark ? "dark" : "light", scene)));
    }

    void AReconnectClosesTheStaleOneAndOpensAgain() {
        Boot({{"open", Result(Snapshot(Messages(0, 2)))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QCOMPARE(Verbs(), (QStringList{"open"}));
        StopDaemon();
        QTRY_COMPARE_WITH_TIMEOUT(Root()->property("connection").toString(),
                                  QString("disconnected"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Panel()->property("wanted").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(StartDaemon());
        QTRY_COMPARE_WITH_TIMEOUT(Root()->property("connection").toString(),
                                  QString("connected"), 30000);
        // The close that could not be sent goes at the return, then the open.
        QTRY_COMPARE_WITH_TIMEOUT(
            Verbs(), (QStringList{"open", "close", "open"}), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Model() != nullptr && Model()->property("loaded").toBool(),
            TIMEOUT_MS);
    }

    void ThousandsOfItemsKeepTheDelegatesFew() {
        QJsonArray items = Messages(0, 200);
        Boot({{"open", Result(Snapshot(items))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QElapsedTimer timer;
        timer.start();
        for (int page = 1; page < 25; ++page) {
            Publish(ONE + ".items",
                    {{"rev", page + 1}, {"items", Messages(page * 200, 200)}});
        }
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), 5000, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(Shown(RowItem(4999)), TIMEOUT_MS);
        // The view makes the rows it shows (and a margin), not the 5000.
        const int made = static_cast<int>(Feed()
                                              ->property("contentItem")
                                              .value<QQuickItem*>()
                                              ->childItems()
                                              .size());
        qInfo().noquote() << "5000 items: the feed holds" << made
                          << "delegates;" << timer.elapsed() << "ms to fill";
        QVERIFY2(made < 150, qPrintable(QString::number(made)));
        QVERIFY(testing::SaveSnapshot(Window(), "long"));
    }

    void QuotingAPhraseWithTheKeyPutsItInTheInputAfterTheCursor() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (assistant = AssistantText("Message number 1")) != nullptr &&
                Shown(assistant),
            TIMEOUT_MS);
        assistant->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(assistant->hasActiveFocus(), TIMEOUT_MS);
        // "Message number 1": "number" is [8, 14).
        QMetaObject::invokeMethod(assistant, "select", Q_ARG(int, 8),
                                  Q_ARG(int, 14));
        QTRY_COMPARE_WITH_TIMEOUT(
            assistant->property("selectedText").toString(), QString("number"),
            TIMEOUT_MS);
        // The key of the platform: Cmd+Shift+Y on macOS, Ctrl+Shift+Y.
        QTest::keyClick(Window(), Qt::Key_Y,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QQuickItem* input = In("chatInput");
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text").toString(),
                                  QString("> number\n\n"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(input->property("cursorPosition").toInt(),
                 input->property("text").toString().size());
    }

    void TheContextMenuItemQuotesTheSameWay() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (assistant = AssistantText("Message number 1")) != nullptr &&
                Shown(assistant),
            TIMEOUT_MS);
        assistant->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(assistant->hasActiveFocus(), TIMEOUT_MS);
        QMetaObject::invokeMethod(assistant, "select", Q_ARG(int, 8),
                                  Q_ARG(int, 14));
        QTRY_COMPARE_WITH_TIMEOUT(
            assistant->property("selectedText").toString(), QString("number"),
            TIMEOUT_MS);
        RightClick(assistant);
        QObject* menu = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((menu = OpenRowMenu(assistant)) != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* quoteItem = nullptr;
        QVERIFY(QMetaObject::invokeMethod(menu, "itemAt",
                                          Q_RETURN_ARG(QQuickItem*, quoteItem),
                                          Q_ARG(int, 1)));
        QVERIFY(quoteItem != nullptr);
        QCOMPARE(quoteItem->objectName(), QString("chatQuoteMenuItem"));
        ClickInWindow(quoteItem);
        QQuickItem* input = In("chatInput");
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text").toString(),
                                  QString("> number\n\n"), TIMEOUT_MS);
    }

    void TheButtonBySelectionQuotesTheSameWay() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (assistant = AssistantText("Message number 1")) != nullptr &&
                Shown(assistant),
            TIMEOUT_MS);
        assistant->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(assistant->hasActiveFocus(), TIMEOUT_MS);
        QMetaObject::invokeMethod(assistant, "select", Q_ARG(int, 8),
                                  Q_ARG(int, 14));
        QTRY_COMPARE_WITH_TIMEOUT(
            assistant->property("selectedText").toString(), QString("number"),
            TIMEOUT_MS);
        // The colours of code coming in anywhere (ChatMarkdown.revision)
        // run the binding of the text again; on a slow or fast machine that
        // may land between the selection and the click, and the selection
        // must stay.
        QObject* markdown = qmlEngine(assistant)->singletonInstance<QObject*>(
            "RoostChat", "ChatMarkdown");
        QVERIFY(markdown != nullptr);
        QVERIFY(QMetaObject::invokeMethod(markdown, "revisionChanged"));
        Barrier();
        QQuickItem* button = In("chatQuoteButton");
        QVERIFY(button != nullptr);
        // Ready: the selection is there, the button is shown with a size, and
        // it has stood on the same place over a frame (the click goes to where
        // it is on screen, not to where it was).
        QPointF seen;
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const QPointF now = button->mapToScene(QPointF(0, 0));
                const bool still = now == seen;
                seen = now;
                return still && button->isVisible() && button->width() > 0 &&
                       button->height() > 0 &&
                       assistant->property("selectedText").toString() ==
                           "number";
            }(),
            TIMEOUT_MS);
        Click(button);
        QQuickItem* input = In("chatInput");
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text").toString(),
                                  QString("> number\n\n"), TIMEOUT_MS);
    }

    void TwoQuotesFromTwoMessagesAccumulateAndSendSendsBoth() {
        Boot({{"open", Result(Snapshot(Messages(0, 4), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* first = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (first = AssistantText("Message number 1")) != nullptr &&
                Shown(first),
            TIMEOUT_MS);
        first->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(first->hasActiveFocus(), TIMEOUT_MS);
        // "Message number 1": "Message" is [0, 7).
        QMetaObject::invokeMethod(first, "select", Q_ARG(int, 0),
                                  Q_ARG(int, 7));
        QTRY_COMPARE_WITH_TIMEOUT(first->property("selectedText").toString(),
                                  QString("Message"), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Y,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QQuickItem* input = In("chatInput");
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text").toString(),
                                  QString("> Message\n\n"), TIMEOUT_MS);

        QQuickItem* second = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (second = AssistantText("Message number 3")) != nullptr &&
                Shown(second),
            TIMEOUT_MS);
        second->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(second->hasActiveFocus(), TIMEOUT_MS);
        // "Message number 3": "number" is [8, 14).
        QMetaObject::invokeMethod(second, "select", Q_ARG(int, 8),
                                  Q_ARG(int, 14));
        QTRY_COMPARE_WITH_TIMEOUT(second->property("selectedText").toString(),
                                  QString("number"), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Y,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text").toString(),
                                  QString("> Message\n\n> number\n\n"),
                                  TIMEOUT_MS);

        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        input->setProperty("cursorPosition",
                           input->property("text").toString().size());
        Type("hi");
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text").toString(),
                                  QString("> Message\n\n> number\n\nhi"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Enabled("chatSend"), TIMEOUT_MS);
        Click(In("chatSend"));
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        QCOMPARE(Calls("send").first().value("args").toObject().value("text"),
                 QJsonValue("> Message\n\n> number\n\nhi"));
    }

    void TheQuoteKeyWithNoSelectionDoesNothingAndWritesNothing() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = ShownAssistant("Message number 1");
        QVERIFY(assistant != nullptr);
        QQuickItem* input = In("chatInput");
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(assistant->property("selectedText").toString().isEmpty());
        QTest::keyClick(Window(), Qt::Key_Y,
                        Qt::ControlModifier | Qt::ShiftModifier);
        // The command that would have gone to roostd comes back behind this.
        Barrier();
        QVERIFY(Root()->property("shownProblems").toStringList().isEmpty());
        QVERIFY(input->property("text").toString().isEmpty());
        // The same through the palette's route (a failure of it is shown in
        // the strip): no argument, no selection.
        const QFuture<rpc::Result> run =
            Api_->Commands().RunByPerson("chat.quote", QJsonValue());
        QTRY_VERIFY_WITH_TIMEOUT(run.isFinished(), TIMEOUT_MS);
        Barrier();
        QVERIFY(Root()->property("shownProblems").toStringList().isEmpty());
        QVERIFY(input->property("text").toString().isEmpty());
    }

    // The chat is off by default: with no chat panel in the layout the key
    // does nothing, and roostd (the plugin has no backend) never hears of it.
    void TheQuoteKeyWithNoChatPanelDoesNothing() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Layout layout;
        layout.Root.Kind = ELayoutNodeKind::Leaf;
        layout.Root.Instance = "list";
        layout.Root.Panel = LIST;
        Shell_->SetLayout(layout);
        QTRY_VERIFY_WITH_TIMEOUT(Panel() == nullptr, TIMEOUT_MS);
        QQuickItem* view = ListViewOf("list");
        QVERIFY(view != nullptr);
        view->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(view->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Y,
                        Qt::ControlModifier | Qt::ShiftModifier);
        const QFuture<rpc::Result> run =
            Api_->Commands().RunByPerson("chat.quote", QJsonValue());
        QTRY_VERIFY_WITH_TIMEOUT(run.isFinished(), TIMEOUT_MS);
        // The answer of roostd, were it asked, comes behind this.
        Barrier();
        QVERIFY(run.result().has_value());
        QVERIFY(Root()->property("shownProblems").toStringList().isEmpty());
    }

    // The palette takes the keyboard, so a selection that goes with it is no
    // use to the command it runs.
    void ThePaletteQuotesTheSelectionOfAMessage() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = ShownAssistant("Message number 1");
        QVERIFY(assistant != nullptr);
        Select(assistant, 8, 14, "number");
        QTest::keyClick(Window(), Qt::Key_P,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QObject* palette = Root()->findChild<QObject*>("commandPalette");
        QVERIFY(palette != nullptr);
        QQuickItem* field = palette->findChild<QQuickItem*>("paletteField");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            palette->property("visible").toBool() && field->hasActiveFocus(),
            TIMEOUT_MS);
        Type("Quote in Reply");
        QTRY_COMPARE_WITH_TIMEOUT(field->property("text").toString(),
                                  QString(">Quote in Reply"), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(In("chatInput")->property("text").toString(),
                                  QString("> number\n\n"), TIMEOUT_MS);
        QVERIFY(Root()->property("shownProblems").toStringList().isEmpty());
    }

    void ASelectionInAnotherMessageTakesTheOldOneAway() {
        Boot({{"open", Result(Snapshot(Messages(0, 4), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* first = ShownAssistant("Message number 1");
        QQuickItem* second = ShownAssistant("Message number 3");
        QVERIFY(first != nullptr && second != nullptr);
        Select(first, 8, 14, "number");
        Select(second, 0, 7, "Message");
        QTRY_VERIFY_WITH_TIMEOUT(
            first->property("selectedText").toString().isEmpty(), TIMEOUT_MS);
        QCOMPARE(Panel()->property("quoteSource").value<QObject*>(),
                 static_cast<QObject*>(second));
    }

    void TextTypedInAMessageGoesToTheInputAndTheMessageShowsItsRing() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = ShownAssistant("Message number 1");
        QVERIFY(assistant != nullptr);
        Select(assistant, 8, 14, "number");
        QTRY_VERIFY_WITH_TIMEOUT(assistant->hasActiveFocus(), TIMEOUT_MS);
        QQuickItem* ring =
            assistant->parentItem()->findChild<QQuickItem*>("chatRowRing");
        QVERIFY(ring != nullptr);
        QVERIFY(ring->isVisible());
        QVERIFY(ring->width() > 0 && ring->height() > 0);
        Type("hi");
        QQuickItem* input = In("chatInput");
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text").toString(),
                                  QString("hi"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(!ring->isVisible());
    }

    void TabReachesTheQuoteButtonAndSpaceQuotes() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = ShownAssistant("Message number 1");
        QVERIFY(assistant != nullptr);
        Select(assistant, 8, 14, "number");
        QTRY_VERIFY_WITH_TIMEOUT(assistant->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Tab);
        QQuickItem* button = In("chatQuoteButton");
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(button->hasActiveFocus(), TIMEOUT_MS);
        // The button stays where the keyboard is, not on an invisible item.
        QVERIFY(button->isVisible());
        QTest::keyClick(Window(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(In("chatInput")->property("text").toString(),
                                  QString("> number\n\n"), TIMEOUT_MS);
    }

    void ASelectionSurvivesTheColoursOfCodeComingInSomewhere() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = ShownAssistant("Message number 1");
        QVERIFY(assistant != nullptr);
        Select(assistant, 8, 14, "number");
        QObject* markdown = qmlEngine(assistant)->singletonInstance<QObject*>(
            "RoostChat", "ChatMarkdown");
        QVERIFY(markdown != nullptr);
        // The binding of every message runs again, as when code is coloured.
        QVERIFY(QMetaObject::invokeMethod(markdown, "revisionChanged"));
        Barrier();
        QCOMPARE(assistant->property("selectedText").toString(),
                 QString("number"));
    }

    void AClickOnAMessageLeavesTheKeyboardInTheInput() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"send", Result(QJsonValue())}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = ShownAssistant("Message number 1");
        QVERIFY(assistant != nullptr);
        QQuickItem* input = In("chatInput");
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        Click(assistant);
        QVERIFY(input->hasActiveFocus());
        Type("a");
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text").toString(),
                                  QString("a"), TIMEOUT_MS);
    }

    // A click on a link of an answer opens the link, as the window would in a
    // browser (the handler of the scheme stands in for it); a scheme other
    // than http, https and mailto is not opened.
    void AClickOnALinkOfAnAnswerOpensIt() {
        UrlSink sink;
        Boot({{"open", Result(Snapshot(
                           QJsonArray{Message(1, "assistant",
                                              "see [the files](ftp://h/f) and "
                                              "[the docs](https://h/d) now")},
                           "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = ShownAssistant("the docs");
        QVERIFY(assistant != nullptr);
        const auto clickOn = [&](const QString& phrase) {
            const int at = static_cast<int>(
                QString("see the files and the docs now").indexOf(phrase));
            QRectF rect;
            QMetaObject::invokeMethod(assistant, "positionToRectangle",
                                      Q_RETURN_ARG(QRectF, rect),
                                      Q_ARG(int, at + 2));
            const QPointF point = assistant->mapToScene(rect.center());
            QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                              point.toPoint());
        };
        QTest::ignoreMessage(QtInfoMsg, QRegularExpression("link .*ftp://h/f"));
        clickOn("the files");
        clickOn("the docs");
        QTRY_COMPARE_WITH_TIMEOUT(sink.Urls, QStringList{"https://h/d"},
                                  TIMEOUT_MS);
    }

    void ADragSelectionTakesTheKeyboardForItsKeys() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = ShownAssistant("Message number 1");
        QVERIFY(assistant != nullptr);
        QQuickItem* input = In("chatInput");
        input->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(input->hasActiveFocus(), TIMEOUT_MS);
        const QPointF from = assistant->mapToScene(QPointF(1, 5));
        const QPointF to =
            assistant->mapToScene(QPointF(assistant->width() / 2, 5));
        QTest::mousePress(Window(), Qt::LeftButton, Qt::NoModifier,
                          from.toPoint());
        QTest::mouseMove(Window(), to.toPoint());
        QTest::mouseRelease(Window(), Qt::LeftButton, Qt::NoModifier,
                            to.toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(
            !assistant->property("selectedText").toString().isEmpty() &&
                assistant->hasActiveFocus(),
            TIMEOUT_MS);
    }

    void CopyInTheMenuNeedsASelectionJustAsQuoteDoes() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = ShownAssistant("Message number 1");
        QVERIFY(assistant != nullptr);
        RightClick(assistant);
        QObject* menu = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((menu = OpenRowMenu(assistant)) != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* copy = nullptr;
        QQuickItem* quote = nullptr;
        QVERIFY(QMetaObject::invokeMethod(
            menu, "itemAt", Q_RETURN_ARG(QQuickItem*, copy), Q_ARG(int, 0)));
        QVERIFY(QMetaObject::invokeMethod(
            menu, "itemAt", Q_RETURN_ARG(QQuickItem*, quote), Q_ARG(int, 1)));
        QCOMPARE(copy->objectName(), QString("chatCopyMenuItem"));
        QVERIFY(!copy->isEnabled());
        QVERIFY(!quote->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(menu, "close"));
        QTRY_VERIFY_WITH_TIMEOUT(OpenRowMenu(assistant) == nullptr, TIMEOUT_MS);
        Select(assistant, 8, 14, "number");
        RightClick(assistant);
        QTRY_VERIFY_WITH_TIMEOUT((menu = OpenRowMenu(assistant)) != nullptr,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(copy->isEnabled() && quote->isEnabled(),
                                 TIMEOUT_MS);
    }

    // The menu of a message is a RoostMenu (21-ui.md, "Всплывающие окна"):
    // the card, the radius, the padding, the height of a row and the colour
    // of a key are the values of the style (18-style.md), and the rows show
    // the keys of their commands.
    void TheMenuOfAMessageLooksLikeRoostMenuAndShowsTheKeys() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = ShownAssistant("Message number 1");
        QVERIFY(assistant != nullptr);
        Select(assistant, 8, 14, "number");
        RightClick(assistant);
        QObject* menu = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((menu = OpenRowMenu(assistant)) != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(QString::fromLatin1(menu->metaObject()->className())
                    .startsWith("RoostMenu"));
        QObject* const theme = Theme();
        QVERIFY(theme != nullptr);
        // The card: the last rectangle of the background.
        auto* const background =
            menu->property("background").value<QQuickItem*>();
        QQuickItem* const card = background->childItems().last();
        QCOMPARE(card->property("radius").toInt(), 6);
        QCOMPARE(card->property("color").value<QColor>(),
                 theme->property("surface").value<QColor>());
        QCOMPARE(menu->property("padding").toInt(), 4);
        const auto row = [menu](int index) {
            QQuickItem* item = nullptr;
            QMetaObject::invokeMethod(menu, "itemAt",
                                      Q_RETURN_ARG(QQuickItem*, item),
                                      Q_ARG(int, index));
            return item;
        };
        QQuickItem* const copy = row(0);
        QQuickItem* const quote = row(1);
        QVERIFY(copy != nullptr && quote != nullptr);
        QCOMPARE(copy->implicitHeight(), 34.0);
        QCOMPARE(quote->implicitHeight(), 34.0);
        const auto keyText = [](QQuickItem* item) {
            return item->findChild<QQuickItem*>("menuRowKey");
        };
        QCOMPARE(keyText(quote)->property("color").value<QColor>(),
                 theme->property("textMuted").value<QColor>());
        QCOMPARE(keyText(copy)->property("text").toString(),
                 QKeySequence(QKeySequence::Copy)
                     .toString(QKeySequence::NativeText));
        QCOMPARE(keyText(quote)->property("text").toString(),
                 PaletteKeyOf("chat.quote"));
        QVERIFY(!PaletteKeyOf("chat.quote").isEmpty());
        QCOMPARE(quote->property("text").toString(), QString("Quote in Reply"));
        QVERIFY(SaveSnapshot(Window(), "menu"));
    }

    // A rebound key shows in the menu: the plugin reads the live keymap, not
    // the key of its manifest.
    void TheMenuShowsTheReboundKeyOfQuote() {
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = ShownAssistant("Message number 1");
        QVERIFY(assistant != nullptr);
        Select(assistant, 8, 14, "number");
        const QString before = PaletteKeyOf("chat.quote");
        RightClick(assistant);
        QObject* menu = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((menu = OpenRowMenu(assistant)) != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* quote = nullptr;
        QVERIFY(QMetaObject::invokeMethod(
            menu, "itemAt", Q_RETURN_ARG(QQuickItem*, quote), Q_ARG(int, 1)));
        const auto shownKey = [quote] {
            return quote->findChild<QQuickItem*>("menuRowKey")
                ->property("text")
                .toString();
        };
        QCOMPARE(shownKey(), before);
        const QFuture<rpc::Result> set = Api_->Keymap().SetCommand(
            "chat.quote", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+Q"},
                                                 {"mac", "Cmd+Alt+Q"}}});
        QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        QVERIFY(set.result().has_value());
        QTRY_VERIFY_WITH_TIMEOUT(PaletteKeyOf("chat.quote") != before &&
                                     !PaletteKeyOf("chat.quote").isEmpty(),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(quote->findChild<QQuickItem*>("menuRowKey")
                                      ->property("text")
                                      .toString(),
                                  PaletteKeyOf("chat.quote"), TIMEOUT_MS);
        QVERIFY(PaletteKeyOf("chat.quote").contains("Q"));
    }

    // The feed is longer than its view and follows its end, as in a chat that
    // is read: the button must not move the view (the row does not grow for
    // it) and lies inside the view.
    void TheButtonOnTheLastLineStaysInsideTheFeedAndDoesNotMoveIt() {
        QJsonArray items;
        for (int seq = 1; seq < 80; seq += 2) {
            items.append(
                Message(seq, "assistant", "Filler " + QString::number(seq)));
        }
        items.append(
            Message(81, "assistant", "First line.\n\nLast line here."));
        items.append(Message(83, "assistant", "One line only"));
        Boot({{"open", Result(Snapshot(items, "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* feed = Feed();
        const auto atEnd = [feed] {
            return feed->property("contentHeight").toReal() > feed->height() &&
                   feed->property("contentY").toReal() + feed->height() >=
                       feed->property("contentHeight").toReal() +
                           feed->property("originY").toReal() - 1;
        };
        // "Last" is [12, 16) of the first message (a block break counts one),
        // "One" [0, 3) of the second.
        const struct {
            QString Phrase;
            int From;
            int To;
        } cases[] = {{"Last line", 12, 16}, {"One line", 0, 3}};
        for (const auto& one : cases) {
            QTRY_VERIFY_WITH_TIMEOUT(atEnd(), TIMEOUT_MS);
            QQuickItem* assistant = ShownAssistant(one.Phrase);
            QVERIFY(assistant != nullptr);
            const qreal before = feed->property("contentY").toReal();
            Select(assistant, one.From, one.To,
                   one.Phrase.left(one.To - one.From));
            QQuickItem* button = In("chatQuoteButton");
            QVERIFY(button != nullptr);
            QTRY_VERIFY_WITH_TIMEOUT(button->isVisible(), TIMEOUT_MS);
            // The view has had its frames and the pin its turn.
            NextFrame();
            Barrier();
            NextFrame();
            QCOMPARE(feed->property("contentY").toReal(), before);
            const QRectF viewport = feed->mapRectToScene(
                QRectF(0, 0, feed->width(), feed->height()));
            const QRectF where = button->mapRectToScene(
                QRectF(0, 0, button->width(), button->height()));
            QVERIFY2(viewport.contains(where),
                     qPrintable(QString("%1: button %2,%3 %4x%5 in feed "
                                        "%6,%7 %8x%9")
                                    .arg(one.Phrase)
                                    .arg(where.x())
                                    .arg(where.y())
                                    .arg(where.width())
                                    .arg(where.height())
                                    .arg(viewport.x())
                                    .arg(viewport.y())
                                    .arg(viewport.width())
                                    .arg(viewport.height())));
        }
    }

    void ACodeBlockQuotedFromTheFeedKeepsItsFenceAndLanguage() {
        QJsonArray items;
        items.append(Message(1, "assistant", "Run:\n\n```sh\nmake check\n```"));
        Boot({{"open", Result(Snapshot(items, "idle"))}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* assistant = ShownAssistant("make check");
        QVERIFY(assistant != nullptr);
        assistant->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(assistant->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(assistant, "selectAll"));
        QTRY_VERIFY_WITH_TIMEOUT(
            !assistant->property("selectedText").toString().isEmpty(),
            TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Y,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(
            In("chatInput")->property("text").toString(),
            QString("> Run:\n>\n> ```sh\n> make check\n> ```\n\n"), TIMEOUT_MS);
    }

    void SlashAtTheStartOfTheInputListsTheCommandsOfTheSession() {
        BootSlash(SlashNames());
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/");
        QTRY_VERIFY_WITH_TIMEOUT(SlashOpened(), TIMEOUT_MS);
        QCOMPARE(SlashShown(), SlashNames());
        QCOMPARE(Calls("commands").size(), 1);
        QCOMPARE(Calls("commands").first().value("args").toObject(),
                 (QJsonObject{{"session", ONE}}));
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("suggestionDetail").size(),
                                  SlashNames().size(), TIMEOUT_MS);
        QCOMPARE(ItemsNamed("suggestionDetail").first()->property("text"),
                 QVariant("About Review"));
        // The rows show the slash; the descriptions start at one x.
        QStringList shown;
        for (const QQuickItem* name : ItemsNamed("suggestionName")) {
            shown.append(name->property("text").toString());
        }
        QStringList want;
        for (const QString& name : SlashNames()) {
            want.append("/" + name);
        }
        shown.sort();
        want.sort();
        QCOMPARE(shown, want);
        const QList<QQuickItem*> details = ItemsNamed("suggestionDetail");
        for (const QQuickItem* detail : details) {
            QCOMPARE(detail->mapToScene(QPointF(0, 0)).x(),
                     details.first()->mapToScene(QPointF(0, 0)).x());
        }
    }

    void TheNameTypedFiltersPrefixMatchesBeforeSubsequenceOnes() {
        BootSlash(SlashNames());
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/");
        QTRY_VERIFY_WITH_TIMEOUT(SlashAnswered(SlashNames().size()),
                                 TIMEOUT_MS);
        // "doctor" holds c, o in order but does not begin with them, so it
        // comes after config and cost, which it precedes in the backend's list.
        Type("co");
        QTRY_COMPARE_WITH_TIMEOUT(
            SlashShown(), (QStringList{"compact", "config", "cost", "doctor"}),
            TIMEOUT_MS);
        Type("m");
        QTRY_COMPARE_WITH_TIMEOUT(SlashShown(), (QStringList{"compact"}),
                                  TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(In("chatInput"), "clear"));
        // Capitals match too.
        Type("/RE");
        QTRY_COMPARE_WITH_TIMEOUT(SlashShown(),
                                  (QStringList{"Review", "reload-plugins"}),
                                  TIMEOUT_MS);
    }

    void TheListIsHiddenByASpaceByNoMatchAndByLeavingTheSlash() {
        BootSlash(SlashNames());
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/co");
        QTRY_VERIFY_WITH_TIMEOUT(SlashOpened(), TIMEOUT_MS);
        Type(" ");
        QTRY_VERIFY_WITH_TIMEOUT(!SlashOpened(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Backspace);
        QTRY_VERIFY_WITH_TIMEOUT(SlashOpened(), TIMEOUT_MS);
        Type("zz");
        QTRY_VERIFY_WITH_TIMEOUT(!SlashOpened(), TIMEOUT_MS);
        QVERIFY(SlashShown().isEmpty());
        QVERIFY(QMetaObject::invokeMethod(In("chatInput"), "clear"));
        Type("a/");
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("a/"), TIMEOUT_MS);
        QVERIFY(!SlashOpened());
    }

    void DownThenEnterInsertsTheCommandAndDoesNotSend() {
        BootSlash(SlashNames());
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/co");
        QTRY_COMPARE_WITH_TIMEOUT(SlashShown().size(), 4, TIMEOUT_MS);
        // No row is chosen yet; Down chooses the first.
        QCOMPARE(SlashPopup()->property("currentIndex").toInt(), -1);
        QTest::keyClick(Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(
            SlashPopup()->property("currentIndex").toInt(), 0, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("/compact "),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!SlashOpened(), TIMEOUT_MS);
        QVERIFY(In("chatInput")->hasActiveFocus());
        Barrier();
        QVERIFY(Calls("send").isEmpty());
        // The text is a message now: Enter sends it.
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
    }

    void TabInsertsTheChosenCommandAndUpGoesBack() {
        BootSlash(SlashNames());
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/co");
        QTRY_COMPARE_WITH_TIMEOUT(SlashShown().size(), 4, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Down);
        QTest::keyClick(Window(), Qt::Key_Down);
        QTest::keyClick(Window(), Qt::Key_Up);
        QTest::keyClick(Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(
            SlashPopup()->property("currentIndex").toInt(), 1, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("/config "), TIMEOUT_MS);
        QVERIFY(In("chatInput")->hasActiveFocus());
    }

    void TabWithNoRowChosenLeavesTheInputAsBefore() {
        BootSlash(SlashNames());
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/co");
        QTRY_VERIFY_WITH_TIMEOUT(SlashOpened(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(!In("chatInput")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QCOMPARE(InputText(), QString("/co"));
    }

    void EscClosesOnlyTheListUntilTheNextEdit() {
        BootSlash(SlashNames());
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/co");
        QTRY_VERIFY_WITH_TIMEOUT(SlashOpened(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!SlashOpened(), TIMEOUT_MS);
        QCOMPARE(InputText(), QString("/co"));
        QVERIFY(In("chatInput")->hasActiveFocus());
        Barrier();
        QVERIFY(!SlashOpened());
        Type("m");
        QTRY_VERIFY_WITH_TIMEOUT(SlashOpened(), TIMEOUT_MS);
    }

    void EnterWithNoRowChosenSendsTheText() {
        BootSlash(SlashNames());
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/co");
        QTRY_VERIFY_WITH_TIMEOUT(SlashOpened(), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("send").size(), 1, TIMEOUT_MS);
        QCOMPARE(Calls("send").first().value("args").toObject().value("text"),
                 QJsonValue("/co"));
    }

    void AClickOnARowInsertsTheCommand() {
        BootSlash(SlashNames());
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/co");
        QTRY_COMPARE_WITH_TIMEOUT(SlashShown().size(), 4, TIMEOUT_MS);
        QQuickItem* list = nullptr;
        QQuickItem* row = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (list = ItemsNamed("suggestionList").value(0),
             list != nullptr &&
                 QMetaObject::invokeMethod(list, "itemAtIndex",
                                           Q_RETURN_ARG(QQuickItem*, row),
                                           Q_ARG(int, 1)) &&
                 row != nullptr && row->height() > 0),
            TIMEOUT_MS);
        const QPointF center =
            row->mapToScene(QPointF(row->width() / 2, row->height() / 2));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          center.toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("/config "), TIMEOUT_MS);
        Barrier();
        QVERIFY(Calls("send").isEmpty());
    }

    void EachNewSlashAsksTheBackendAgainButNotEachKey() {
        BootSlash(SlashNames());
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/");
        QTRY_VERIFY_WITH_TIMEOUT(SlashAnswered(SlashNames().size()),
                                 TIMEOUT_MS);
        Type("co");
        Barrier();
        QCOMPARE(Calls("commands").size(), 1);
        // The built-ins arrived at the backend after the first answer.
        QStringList more = SlashNames();
        more.append("model");
        Answers({{"commands", CommandsAnswer(more)}});
        QVERIFY(QMetaObject::invokeMethod(In("chatInput"), "clear"));
        Type("/mo");
        QTRY_COMPARE_WITH_TIMEOUT(Calls("commands").size(), 2, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SlashShown(), (QStringList{"model"}),
                                  TIMEOUT_MS);
    }

    void AnotherSessionShowsItsOwnCommandsForTheSlashThatIsTyped() {
        BootSlash(SlashNames());
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/");
        QTRY_COMPARE_WITH_TIMEOUT(SlashShown(), SlashNames(), TIMEOUT_MS);
        Answers({{"open", Result(Snapshot(Messages(10, 3), "idle"))},
                 {"close", Result(QJsonValue())},
                 {"commands", CommandsAnswer({"only-here", "other"})}});
        Select(TWO);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("open").size(), 2, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Model() != nullptr && Model()->property("loaded").toBool(),
            TIMEOUT_MS);
        // The slash was the first session's draft: the second one starts
        // empty, and its own slash gets the list of the new session.
        QTRY_VERIFY_WITH_TIMEOUT(InputText().isEmpty(), TIMEOUT_MS);
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        Type("/");
        QTRY_COMPARE_WITH_TIMEOUT(
            SlashShown(), (QStringList{"only-here", "other"}), TIMEOUT_MS);
    }

    void ALongListScrollsToKeepTheChosenRowInView() {
        QStringList names;
        for (int number = 0; number < 30; ++number) {
            names.append(
                QStringLiteral("cmd%1").arg(number, 2, 10, QChar('0')));
        }
        BootSlash(names);
        if (QTest::currentTestFailed()) {
            return;
        }
        Type("/");
        QTRY_COMPARE_WITH_TIMEOUT(SlashShown().size(), 30, TIMEOUT_MS);
        QQuickItem* list = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((list = ItemsNamed("suggestionList").value(0),
                                  list != nullptr && list->height() > 0),
                                 TIMEOUT_MS);
        // Fewer than all the rows are in the list's height.
        QVERIFY(list->property("contentHeight").toDouble() >
                list->height() + 1);
        QCOMPARE(list->property("contentY").toDouble(), 0.0);
        for (int step = 0; step < 20; ++step) {
            QTest::keyClick(Window(), Qt::Key_Down);
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            SlashPopup()->property("currentIndex").toInt(), 19, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                QQuickItem* row = nullptr;
                if (!QMetaObject::invokeMethod(list, "itemAtIndex",
                                               Q_RETURN_ARG(QQuickItem*, row),
                                               Q_ARG(int, 19)) ||
                    row == nullptr) {
                    return false;
                }
                const qreal top = list->property("contentY").toDouble();
                return top > 0 && row->y() >= top - 0.5 &&
                       row->y() + row->height() <= top + list->height() + 0.5;
            }(),
            TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(InputText(), QString("/cmd19 "), TIMEOUT_MS);
    }

    void TheSlashListIsDrawnInTheLightAndTheDarkTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    // The list over the input with a row chosen, for a person to look at
    // (ROOST_TEST_SNAPSHOTS names the directory).
    void TheSlashListIsDrawnInTheLightAndTheDarkTheme() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
            QVERIFY(QDir().mkpath(Dir_->filePath("config")));
            QFile file(Dir_->filePath("config/settings.json"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QJsonDocument(QJsonObject{{"theme", "test"}}).toJson());
            file.close();
        }
        QJsonArray commands;
        for (const auto& [name, text] :
             {std::pair{"compact", "Clear history but keep a summary"},
              std::pair{"config", "Open the settings"},
              std::pair{"cost", "Show the token usage of the session"},
              std::pair{"review",
                        "Review a pull request for correctness, "
                        "style and tests, line by line, and say "
                        "what to change before it is merged"},
              std::pair{"plugin:deploy:staging", "Deploy"}}) {
            commands.append(QJsonObject{{"name", name}, {"description", text}});
        }
        Boot({{"open", Result(Snapshot(Messages(0, 2), "idle"))},
              {"columns", Result(QJsonValue())},
              {"commands", Result(QJsonObject{{"commands", commands}})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        In("chatInput")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("chatInput")->hasActiveFocus(), TIMEOUT_MS);
        Type("/");
        QTRY_COMPARE_WITH_TIMEOUT(SlashShown().size(), 5, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Down);
        QTest::keyClick(Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(
            SlashPopup()->property("currentIndex").toInt(), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("suggestionDetail").size(), 5,
                                  TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(
            Window(), QStringLiteral("slash-%1").arg(dark ? "dark" : "light")));
    }
};

// ROOST_TEST_PART=K/N (tests/CMakeLists.txt): only every N-th case, from the
// K-th on.
int main(int argc, char** argv) {
    const QGuiApplication app(argc, argv);
    // As QTEST_MAIN does.
    QCoreApplication::setAttribute(Qt::AA_Use96Dpi, true);
    QTEST_SET_MAIN_SOURCE_PATH
    ChatPanelTest test;
    QStringList arguments = QCoreApplication::arguments();
    if (const QString part = qEnvironmentVariable("ROOST_TEST_PART");
        !part.isEmpty()) {
        const int first = part.section('/', 0, 0).toInt();
        const int parts = part.section('/', 1, 1).toInt();
        if (first < 1 || first > parts) {
            qFatal("ROOST_TEST_PART is not K/N: %s", qPrintable(part));
        }
        const QMetaObject& meta = ChatPanelTest::staticMetaObject;
        int index = 0;
        for (int i = meta.methodOffset(); i < meta.methodCount(); ++i) {
            const QMetaMethod method = meta.method(i);
            const QString name = QString::fromLatin1(method.name());
            // What Qt Test takes for a case.
            if (method.methodType() != QMetaMethod::Slot ||
                method.access() != QMetaMethod::Private ||
                method.returnMetaType().id() != QMetaType::Void ||
                method.parameterCount() != 0 || name.endsWith("_data") ||
                name == "init" || name == "cleanup") {
                continue;
            }
            if (index++ % parts == first - 1) {
                arguments.append(name);
            }
        }
    }
    return QTest::qExec(&test, arguments);
}

#include "chat_panel_test.moc"
