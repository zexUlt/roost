// The settings window (SettingsWindow.qml, design.md §5), against the real
// roostd: the general section (the document `settings`, edited by patches),
// the settings page of a fixture plugin that a temporary directory holds (its
// document, key `settings`), and the keys: a key is added to a command, taken
// off it, a command is reset, and a key that another command holds asks for
// confirmation, each by key presses and clicks in the window, and read back
// from the table and from keymap.json. ROOST_CONFIG is the directory of
// roostd's own temporary tree, so the real settings and keymap of the user are
// never read. No file is opened: the button of keymap.json is asked to only
// say what it would open.

#include <QAccessible>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUrl>

#include <csignal>

#include <algorithm>
#include <atomic>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <tuple>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "helpers/announcements.hpp"
#include "helpers/chat_fixture.hpp"
#include "helpers/combo_popup.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "helpers/tab_focus_text_controls.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/theme.hpp"
#include "roost/controls_style.hpp"
#include "roost/key_matcher.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/settings_pages.hpp"
#include "terminal/io_thread.hpp"
#include "terminal/renderer.hpp"

using namespace roost;
using namespace roost::api_test;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

const QString FIXTURE = QStringLiteral("settings-fixture");

// The page of the fixture plugin: one field, `note`, in the document of the
// plugin under the key `settings`.
const QByteArray FIXTURE_PAGE = R"(
import QtQuick
import QtQuick.Controls
import Roost.Api
Item {
    id: root
    property string pluginId
    // What the last Roost.call for keys was answered.
    property string answer: ""
    function setKeys(command) {
        Roost.call("keymap.setCommand",
                   {command: command, entries: [{key: "Ctrl+Alt+Y"}]},
                   (error, result) => { answer = error ? error.message : "ok" })
    }
    // The keys through a helper of the settings window, which a page reaches
    // by Window.window: the window's helper is no way round the rule.
    function viaWindow(command) {
        Window.window.setKeys(command, undefined, "", keys => ["Ctrl+Alt+Y"],
                              error => { answer = error ? error.message : "ok" })
    }
    implicitHeight: field.implicitHeight
    TextField {
        id: field
        objectName: "fixtureField"
        anchors.fill: parent
        onEditingFinished: Roost.store.patch(root.pluginId, {settings: {note: text}})
    }
    Component.onCompleted: Roost.store.get(root.pluginId, (error, result) => {
        const settings = error ? null : result.document.settings
        if (settings && settings.note !== undefined) {
            field.text = settings.note
        }
    })
}
)";

// The page of the plugin `gadget`: one row of the shared SettingsRow with
// keywords that its title and help do not have, which the search finds.
const QByteArray SEARCH_PAGE = R"(
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api
Item {
    id: root
    property string pluginId
    implicitHeight: column.implicitHeight
    ColumnLayout {
        id: column
        width: parent.width
        SettingsGroup {
            id: group
            title: "Gadget"
            SettingsRow {
                objectName: "gadgetRow"
                title: "Calibration"
                help: "How the gadget is tuned."
                keywords: "zebra"
                TextField { objectName: "gadgetField" }
            }
            // The control is under the row, not in it.
            SettingsRow {
                objectName: "footerRow"
                title: "Under the row"
                keywords: "yak"
                footer: TextField { objectName: "footerField" }
            }
            // Hidden by its author, with `visible`.
            SettingsRow {
                objectName: "hiddenRow"
                visible: false
                title: "Tucked away"
                keywords: "owl"
                TextField {}
            }
        }
        SettingsGroup {
            objectName: "hiddenGroup"
            visible: false
            title: "Tucked group"
            SettingsRow {
                objectName: "hiddenInGroup"
                title: "Tucked in a group"
                keywords: "owl"
                TextField {}
            }
        }
    }
}
)";

// A page that compiles but is no Item.
const QByteArray NOT_AN_ITEM_PAGE = "import QtQml\nQtObject {}\n";

// A page that does not compile.
const QByteArray BROKEN_PAGE = "import QtQuick\nItem { nonsense }\n";

// The keymap.json of the tests: a key of the user for a command of the fixture.
const QByteArray KEYMAP =
    R"([{"key": "Ctrl+Alt+H", "command": "settings-fixture.hello"}])"
    "\n";

const QString HELLO = FIXTURE + ".hello";
const QString OTHER = FIXTURE + ".other";

// The size of a plugin id whose write does not fit a frame: the write fails.
constexpr qsizetype HUGE_ID_SIZE = 17 * 1024 * 1024;

constexpr bool ON_MAC =
#ifdef Q_OS_MACOS
    true;
#else
    false;
#endif

// The modifier of a key event that is the physical Ctrl key: Qt's Control is
// Command on macOS, its Meta the Control key.
constexpr Qt::KeyboardModifier CTRL =
    ON_MAC ? Qt::MetaModifier : Qt::ControlModifier;

bool WriteFile(const QString& path, const QByteArray& content) {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) &&
           file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           file.write(content) == content.size();
}

// A plugin directory with a manifest and files; `settings` is the value of the
// manifest key `contributes.settings` (nothing when undefined): a path, or the
// object {qml, title}. `name` is the manifest key `name` (none when empty).
bool AddPluginDeclaring(testing::RoostdProcess& daemon, const QString& id,
                        const QJsonValue& settings,
                        const QMap<QString, QByteArray>& files,
                        const QJsonValue& native = QJsonValue::Undefined,
                        const QString& name = QString(),
                        bool experimental = false) {
    QJsonObject contributes{
        {"commands",
         QJsonArray{QJsonObject{{"id", id + ".hello"}, {"title", "Hello"}},
                    QJsonObject{{"id", id + ".other"}, {"title", "Other"}}}},
        {"keybindings",
         QJsonArray{
             QJsonObject{{"command", id + ".hello"}, {"key", "Ctrl+Alt+J"}},
             QJsonObject{{"command", id + ".other"}, {"key", "Ctrl+Alt+O"}}}}};
    if (!settings.isUndefined()) {
        contributes.insert("settings", settings);
    }
    QJsonObject manifest{{"id", id},
                         {"version", "0.1.0"},
                         {"api", "0"},
                         {"contributes", contributes}};
    if (!native.isUndefined()) {
        manifest.insert("native", native);
    }
    if (!name.isEmpty()) {
        manifest.insert("name", name);
    }
    if (experimental) {
        manifest.insert("experimental", true);
    }
    const QString directory = daemon.PluginsPath() + u'/' + id;
    for (auto it = files.begin(); it != files.end(); ++it) {
        if (!WriteFile(directory + u'/' + it.key(), it.value())) {
            return false;
        }
    }
    return WriteFile(directory + "/plugin.json",
                     QJsonDocument(manifest).toJson());
}

// The same with the path of the page (nothing when empty).
bool AddPlugin(testing::RoostdProcess& daemon, const QString& id,
               const QString& settings, const QMap<QString, QByteArray>& files,
               const QJsonValue& native = QJsonValue::Undefined,
               const QString& name = QString(), bool experimental = false) {
    return AddPluginDeclaring(daemon, id,
                              settings.isEmpty()
                                  ? QJsonValue(QJsonValue::Undefined)
                                  : QJsonValue(settings),
                              files, native, name, experimental);
}

// The test theme of the dark pages (a raw string stays out of the class: moc
// loses the class when it meets one in a member).
const char* const DARK_THEME = R"({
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
            "primaryText": "#ffffff", "terminalBackground": "#11161c",
            "terminalForeground": "#d6dde4",
            "searchMatch": "#3a3112"})";

// The built plugin `id` in the plugins directory of the daemon, as built: its
// directory linked, but for `claude`: its manifest is copied and its backend
// is a script that only reads its input (no adapter is run, and no `claude`).
bool AddBuiltIn(testing::RoostdProcess& daemon, const QString& id) {
    const QString built = QStringLiteral(ROOST_PLUGINS_DIR) + u'/' + id;
    const QString target = daemon.PluginsPath() + u'/' + id;
    if (id != "claude") {
        return QDir().mkpath(daemon.PluginsPath()) &&
               QFile::link(built, target);
    }
    QFile manifestFile(built + "/plugin.json");
    if (!manifestFile.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonObject manifest =
        QJsonDocument::fromJson(manifestFile.readAll()).object();
    manifest.insert("backend",
                    QJsonObject{{"command", QJsonArray{"backend/idle"}}});
    if (!WriteFile(target + "/backend/idle", "#!/bin/sh\ncat > /dev/null\n") ||
        !QFile::setPermissions(target + "/backend/idle", QFile::ReadOwner |
                                                             QFile::WriteOwner |
                                                             QFile::ExeOwner)) {
        return false;
    }
    return WriteFile(target + "/plugin.json", QJsonDocument(manifest).toJson());
}

// The first entry of the terminal family box.
QString DefaultFamilyEntry(const Theme& theme) {
    return QStringLiteral("System monospace (%1)")
        .arg(theme.defaultTerminalFont().family());
}

QQuickItem* FindItem(QQuickItem* root, const QString& name) {
    if (root->objectName() == name) {
        return root;
    }
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* found = FindItem(child, name)) {
            return found;
        }
    }
    return nullptr;
}

void FindItems(QQuickItem* root, const QString& name,
               QList<QQuickItem*>& found) {
    if (root->objectName() == name) {
        found.append(root);
    }
    for (QQuickItem* child : root->childItems()) {
        FindItems(child, name, found);
    }
}

QList<QQuickItem*> FindAll(QQuickItem* root, const QString& name) {
    QList<QQuickItem*> found;
    FindItems(root, name, found);
    return found;
}

}  // namespace

using roost::testing::Announcements;

// Does something at once, in the thread of the emitter, when a signal that it
// is connected to is emitted: a test changes the world at an exact point of
// the window's work.
class OnSignal : public QObject {
    Q_OBJECT

public:
    explicit OnSignal(std::function<void()> action)
        : Action_(std::move(action)) {}

public slots:
    void Run() const { Action_(); }

private:
    std::function<void()> Action_;
};

// One window of roost: its own Api (a connection to roostd), engine, loader and
// the settings window with its pages.
struct SettingsWindow {
    std::unique_ptr<api::Api> Api = std::make_unique<api::Api>();
    std::unique_ptr<QQmlEngine> Engine = std::make_unique<QQmlEngine>();
    RoostSingleton* Singleton = nullptr;
    roost::sdk_host::NativePlugins Natives{*Api};
    std::unique_ptr<PluginLoader> Loader;
    std::unique_ptr<QObject> Object;
    std::unique_ptr<SettingsPages> Pages;

    ~SettingsWindow() {
        // As main() does: the pages and the loader before the engine.
        Pages.reset();
        Object.reset();
        Loader.reset();
        Engine.reset();
        Api.reset();
    }

    QQuickWindow* Window() const {
        return qobject_cast<QQuickWindow*>(Object.get());
    }

    QQuickItem* Find(const QString& name) const {
        return FindItem(Window()->contentItem(), name);
    }

    QList<QQuickItem*> FindAll(const QString& name) const {
        QList<QQuickItem*> found;
        FindItems(Window()->contentItem(), name, found);
        return found;
    }

    // The document `settings` as the window has it.
    QJsonObject Document() const {
        return QJsonObject::fromVariantMap(
            Object->property("settingsDocument").toMap());
    }

    // What a user does to the box of the terminal family: types a name, then
    // leaves it.
    bool TypeFamily(const QString& text) const {
        QQuickItem* box = Find("terminalFamilyBox");
        auto* input = box == nullptr
                          ? nullptr
                          : box->property("contentItem").value<QQuickItem*>();
        return input != nullptr && input->setProperty("text", text) &&
               QMetaObject::invokeMethod(input, "editingFinished");
    }

    // What a user does to a text field: types, then leaves it.
    bool Edit(const QString& field, const QString& text) const {
        QQuickItem* item = Find(field);
        return item != nullptr && item->setProperty("text", text) &&
               QMetaObject::invokeMethod(item, "editingFinished");
    }
};

class SettingsWindowTest : public QObject {
    Q_OBJECT

private:
    // A window against roostd; null if it could not be made. `open`: shown at
    // once. `wait`: made when the connection and the plugins are there; with
    // roostd down it is not waited for.
    std::unique_ptr<SettingsWindow> OpenWindow(bool open = true,
                                               bool wait = true) {
        auto window = std::make_unique<SettingsWindow>();
        QSignalSpy connected(window->Api.get(), &api::Api::Connected);
        window->Singleton = window->Engine->singletonInstance<RoostSingleton*>(
            "Roost.Api", "Roost");
        if (window->Singleton == nullptr) {
            return nullptr;
        }
        window->Singleton->setApi(*window->Api);
        window->Api->Connect(Daemon_->SocketPath());
        if (wait && connected.isEmpty() && !connected.wait(TIMEOUT_MS)) {
            return nullptr;
        }
        if (wait &&
            !QTest::qWaitFor([&] { return window->Api->Plugins().IsLoaded(); },
                             TIMEOUT_MS)) {
            return nullptr;
        }
        window->Loader = std::make_unique<PluginLoader>(
            *window->Engine, window->Api->Plugins(), *window->Singleton,
            window->Natives);
        QQmlComponent component(window->Engine.get(), "Roost.Shell",
                                "SettingsWindow");
        window->Object.reset(component.create());
        if (window->Object == nullptr || window->Window() == nullptr) {
            qWarning("%s", qPrintable(component.errorString()));
            return nullptr;
        }
        // No file of the user's is opened by a test.
        window->Object->setProperty("opensFiles", false);
        window->Pages =
            std::make_unique<SettingsPages>(*window->Object, *window->Loader);
        if (open) {
            OpenAt(*window, QVariant());
        }
        return window;
    }

    // A second client that hears every change of the document `settings`: the
    // patches the window wrote. Null if it did not connect.
    std::unique_ptr<api::Api> Listen() {
        auto other = std::make_unique<api::Api>();
        QSignalSpy connected(other.get(), &api::Api::Connected);
        other->Connect(Daemon_->SocketPath());
        if (!(connected.wait(TIMEOUT_MS) || !connected.isEmpty())) {
            return nullptr;
        }
        const QFuture<rpc::Result> read = other->Store().Get("settings");
        return WaitFor(read) ? std::move(other) : nullptr;
    }

    // Keys of the text, one after another, to the focus of the window.
    static void TypeText(QQuickWindow* window, const QString& text) {
        for (const QChar ch : text) {
            QTest::keyClick(window, ch.toLatin1());
        }
    }

    // The next write of the window is a barrier: whatever the window wrote
    // before it has been heard when this returns. The result is how many
    // writes were heard before the barrier, -1 if the barrier was not heard.
    // The barrier is known by its own value (uiFontSize == size), not by being
    // the next change: a slow write before it may be heard after the edit.
    static qsizetype WritesBeforeBarrier(const SettingsWindow& window,
                                         const QSignalSpy& changed, int size) {
        const auto barrier = [&]() -> qsizetype {
            for (qsizetype at = 0; at < changed.size(); ++at) {
                if (changed.at(at).at(1).toJsonObject().value("uiFontSize") ==
                    QJsonValue(size)) {
                    return at;
                }
            }
            return -1;
        };
        if (!window.Edit("uiSizeField", QString::number(size)) ||
            !QTest::qWaitFor([&] { return barrier() >= 0; }, TIMEOUT_MS)) {
            return -1;
        }
        return barrier();
    }

    // The window is on its family box with the keyboard, as after a click in
    // its text. The text is selected, so that the typing replaces it.
    static QQuickItem* FocusFamilyText(const SettingsWindow& window) {
        QQuickItem* box = window.Find("terminalFamilyBox");
        if (box == nullptr ||
            !QTest::qWaitFor([&] { return box->width() > 0; }, TIMEOUT_MS)) {
            return nullptr;
        }
        QTest::mouseClick(
            window.Window(), Qt::LeftButton, Qt::NoModifier,
            box->mapToScene(QPointF(box->width() / 3, box->height() / 2))
                .toPoint());
        auto* input = box->property("contentItem").value<QQuickItem*>();
        if (input == nullptr ||
            !QTest::qWaitFor([&] { return input->hasActiveFocus(); },
                             TIMEOUT_MS)) {
            return nullptr;
        }
        QMetaObject::invokeMethod(input, "selectAll");
        return box;
    }

    bool StartDaemon() { return Daemon_->Start(ROOSTD_PATH); }

    // The directory of the fixture plugin `claude` of the cases of the chat
    // page: the fixture backend plays the chat commands of the agent claude
    // (helpers/chat_fixture.hpp), `claude.chat.runtime` among them.
    QString ClaudeDir() const { return Daemon_->PluginsPath() + "/claude"; }

    // roostd anew with the plugin chat and the fixture `claude`; `runtime` is
    // what claude.chat.runtime answers, `setup` what claude.chat.setup does.
    bool StartWithClaude(const QJsonObject& runtime,
                         const QJsonObject& setup = QJsonObject()) {
        return Daemon_->Stop() && AddBuiltIn(*Daemon_, "chat") &&
               testing::WriteChatAgent(ClaudeDir(), "claude", {}) &&
               testing::WriteChatAnswers(
                   ClaudeDir(), {{"runtime", QJsonObject{{"result", runtime}}},
                                 {"setup", setup}}) &&
               StartDaemon();
    }

    // The window on the page Chat, with its text and the buttons there.
    std::unique_ptr<SettingsWindow> OpenChatPage() {
        auto window = OpenWindow();
        if (!window) {
            return nullptr;
        }
        QMetaObject::invokeMethod(window->Object.get(), "chooseCategory",
                                  Q_ARG(QVariant, QString("plugin:chat")));
        return window;
    }

    // The answers of the fixture backend `claude`: the runtime is ready, and
    // `limitsRelay` is `answer` ({result} or {error}).
    bool AnswerLimits(const QJsonObject& answer) {
        return testing::WriteChatAnswers(
            ClaudeDir(),
            {{"runtime",
              QJsonObject{{"result", QJsonObject{{"state", "ready"}}}}},
             {"limitsRelay", answer}});
    }

    static QJsonObject LimitsResult(const QString& state, bool hasCommand) {
        return {{"result",
                 QJsonObject{{"state", state}, {"hasCommand", hasCommand}}}};
    }

    static QJsonObject LimitsError(const QString& message) {
        return {{"error", QJsonObject{{"code", -32603}, {"message", message}}}};
    }

    static QString TextOf(const SettingsWindow& window, const QString& name) {
        return window.Find(name) == nullptr
                   ? QString()
                   : window.Find(name)->property("text").toString();
    }

    // Off, on and a refusal, drawn for a person to look at, in the light and
    // the dark theme and at a font of 26 (ROOST_TEST_SNAPSHOTS).
    void DrawLimitsRow(const QString& tag) {
        QVERIFY(AnswerLimits(LimitsResult("off", true)));
        auto window = OpenChatPage();
        QVERIFY(window);
        // At a great font the page is long: the picture holds all of it.
        window->Window()->resize(800, tag == "font26" ? 2000 : 900);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("chatLimitsAction") != nullptr &&
                window->Find("chatLimitsAction")->isVisible() &&
                window->Find("chatLimitsAction")->width() > 0,
            TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "off-" + tag));
        QVERIFY(AnswerLimits(LimitsResult("on", true)));
        Click(*window, window->Find("chatLimitsAction"));
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Find("chatLimitsAction")->property("text"),
            QVariant("Turn Off"), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "on-" + tag));
        QVERIFY(AnswerLimits(
            LimitsError("settings.json changed while roost was editing it; "
                        "try again")));
        Click(*window, window->Find("chatLimitsAction"));
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("chatLimitsError")->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "error-" + tag));
    }

    // The row of the dialog plugin in each of its states, for a person to look
    // at (ROOST_TEST_SNAPSHOTS).
    void DrawDialogsRow(const QString& tag) {
        for (const auto& [state, start] :
             {std::pair{"absent", "Not installed."},
              std::pair{"installed", "Installed in Claude Code."},
              std::pair{"stale", "Installed, but out of date"}}) {
            QVERIFY(testing::WriteChatAnswers(
                ClaudeDir(),
                {{"runtime",
                  QJsonObject{{"result", QJsonObject{{"state", "ready"}}}}},
                 {"dialogPlugin",
                  QJsonObject{{"result", QJsonObject{{"state", state}}}}},
                 {"limitsRelay", LimitsResult("off", true)}}));
            auto window = OpenChatPage();
            QVERIFY(window);
            window->Window()->resize(800, 900);
            QTRY_VERIFY_WITH_TIMEOUT(
                window->Find("chatDialogsAction") != nullptr &&
                    window->Find("chatDialogsAction")->isVisible() &&
                    window->Find("chatDialogsAction")->width() > 0 &&
                    TextOf(*window, "chatDialogsText").startsWith(start) &&
                    window->Find("chatLimitsAction")->isVisible(),
                TIMEOUT_MS);
            QVERIFY(TextOf(*window, "chatDialogsText")
                        .contains("adds a skill that lets Claude show files"));
            QVERIFY(testing::SaveSnapshot(
                window->Window(),
                QString("dialogs-row-%1-%2").arg(state, tag)));
        }
    }

    // The text of the section of the adapter; empty when it is not shown.
    static QString AdapterText(const SettingsWindow& window) {
        QQuickItem* section = window.Find("chatAdapterSection");
        QQuickItem* text = window.Find("chatAdapterText");
        return section == nullptr || text == nullptr || !section->isVisible()
                   ? QString()
                   : text->property("text").toString();
    }

    static void PublishRuntime(const SettingsWindow& window,
                               const QJsonObject& runtime) {
        QVERIFY(testing::PublishFromBackend(*window.Api, "claude.chat.runtime",
                                            runtime));
    }

    // The barrier of a check that the page did not ask: a command of the
    // fixture backend on the connection of the window, behind what the page
    // sent; the backend answers in order.
    static void BackendBarrier(const SettingsWindow& window) {
        const QFuture<rpc::Result> run =
            window.Api->Commands().Run("fixture.echo", QJsonValue());
        QVERIFY(WaitFor(run));
        QVERIFY(run.result().has_value());
    }

    QJsonObject Document(const QString& name) const {
        QFile file(Daemon_->ConfigPath() + u'/' + name + u".json");
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        return QJsonDocument::fromJson(file.readAll()).object();
    }

    // The `note` of the fixture's document as the Api of the window has it.
    static QString NoteSeenBy(const SettingsWindow& window) {
        const QFuture<rpc::Result> read = window.Api->Store().Get(FIXTURE);
        if (!WaitFor(read) || !read.result()) {
            return {};
        }
        return read.result()
            ->toObject()
            .value("document")
            .toObject()
            .value("settings")
            .toObject()
            .value("note")
            .toString();
    }

    QString KeymapPath() const {
        return Daemon_->ConfigPath() + "/keymap.json";
    }

    // What a user does to a control: Tab to it, which scrolls the form to it
    // when it is below the visible part (what a font of another size does to
    // the layout), and a click at its middle. `find` is called again after
    // each wait: a table that arrives makes the rows anew, and an item that
    // was found before a wait may be gone after it.
    static void Click(const SettingsWindow& window,
                      const std::function<QQuickItem*()>& find) {
        // The layout gives the control its place after the window is shown.
        QTRY_VERIFY(find() != nullptr && find()->width() > 0 &&
                    find()->height() > 0);
        // A table that has just arrived moves its rows at the polish of the
        // next frame: a click before it lands where the control was.
        QSignalSpy frame(window.Window(), &QQuickWindow::frameSwapped);
        window.Window()->update();
        QVERIFY(frame.wait(TIMEOUT_MS));
        // Found after the wait, and not used across another.
        QQuickItem* item = find();
        QVERIFY(item != nullptr);
        item->forceActiveFocus(Qt::TabFocusReason);
        QQuickItem* scroll = window.Find("settingsScroll");
        QVERIFY(scroll != nullptr);
        const auto middle = [&] {
            QQuickItem* now = find();
            return now == nullptr ? QPointF(-1, -1)
                                  : now->mapToScene(QPointF(now->width() / 2,
                                                            now->height() / 2));
        };
        // The window reveals the control when the focus moves to it, from the
        // layout of that moment. A control that has the focus already moves
        // it to nothing, and a layout that was not ready moves the form to a
        // wrong place: the reveal is asked for again on each try, as the
        // window does on the next move of the focus.
        const auto inView = [&] {
            return scroll
                ->mapRectToScene(
                    QRectF(0, 0, scroll->width(), scroll->height()))
                .contains(middle());
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            inView() || (QMetaObject::invokeMethod(
                             window.Object.get(), "revealFocused",
                             Q_ARG(QVariant, QVariant::fromValue(scroll))),
                         false),
            TIMEOUT_MS);
        QTest::mouseClick(window.Window(), Qt::LeftButton, Qt::NoModifier,
                          middle().toPoint());
    }

    // The control is not part of the rows: it stays as it is.
    static void Click(const SettingsWindow& window, QQuickItem* item) {
        Click(window, std::function<QQuickItem*()>([item] { return item; }));
    }

    // What another program, or a hand edit, leaves in the document: a patch
    // that the window never writes itself.
    static bool PatchSettings(const SettingsWindow& window,
                              const QJsonObject& patch) {
        const QFuture<rpc::Result> writing =
            window.Api->Store().Patch(QStringLiteral("settings"), patch);
        return WaitFor(writing) && writing.result();
    }

    static QString InUseText(const QFont& font) {
        return "In use: " + font.family() + " / " + Theme::sizeText(font);
    }

    // The row of the keys of a command, null when there is none.
    static QQuickItem* KeyRow(const SettingsWindow& window,
                              const QString& command) {
        for (QQuickItem* row : window.FindAll("keymapRow")) {
            if (row->property("modelData").toMap().value("command") ==
                command) {
                return row;
            }
        }
        return nullptr;
    }

    // The keys that the row of a command shows, sorted.
    static QStringList KeysOf(const SettingsWindow& window,
                              const QString& command) {
        QQuickItem* row = KeyRow(window, command);
        QStringList keys;
        if (row != nullptr) {
            for (QQuickItem* key : FindAll(row, "keymapKey")) {
                keys.append(key->property("text").toString());
            }
        }
        keys.sort();
        return keys;
    }

    // The button of the name in the row of a command, null when there is none:
    // found now, and to be found again after any wait.
    static QQuickItem* ButtonOf(const SettingsWindow& window,
                                const QString& command, const QString& button,
                                int index = 0) {
        QQuickItem* row = KeyRow(window, command);
        if (row == nullptr) {
            return nullptr;
        }
        const QList<QQuickItem*> buttons = FindAll(row, button);
        return index < buttons.size() ? buttons.at(index) : nullptr;
    }

    // The keys that the row of a command shows, in the order of the row.
    static QStringList KeysInOrder(const SettingsWindow& window,
                                   const QString& command) {
        QQuickItem* row = KeyRow(window, command);
        QStringList keys;
        if (row != nullptr) {
            for (QQuickItem* key : FindAll(row, "keymapKey")) {
                keys.append(key->property("text").toString());
            }
        }
        return keys;
    }

    // The notes of a row about the keys of its plugins that another entry
    // holds.
    static QStringList HeldNotes(const SettingsWindow& window,
                                 const QString& command) {
        QQuickItem* row = KeyRow(window, command);
        QStringList notes;
        if (row != nullptr) {
            for (QQuickItem* note : FindAll(row, "keymapHeld")) {
                notes.append(note->property("text").toString());
            }
        }
        return notes;
    }

    // The notes of a row about its keys that a key of a panel type shadows.
    static QStringList ShadowNotes(const SettingsWindow& window,
                                   const QString& command) {
        QQuickItem* row = KeyRow(window, command);
        QStringList notes;
        if (row != nullptr) {
            for (QQuickItem* note : FindAll(row, "keymapShadowed")) {
                notes.append(note->property("text").toString());
            }
        }
        return notes;
    }

    // The word "Modified" of a changed row (after the title) is there and
    // shown.
    static bool MarkIsShown(const SettingsWindow& window,
                            const QString& command) {
        QQuickItem* mark = ButtonOf(window, command, "keymapChanged");
        return mark != nullptr && mark->isVisible() && mark->width() > 0;
    }

    // The row of a command is not `changed` and has no Reset button.
    static void VerifyNotChanged(const SettingsWindow& window,
                                 const QString& command) {
        QQuickItem* row = KeyRow(window, command);
        QVERIFY2(row != nullptr, qPrintable(command));
        QQuickItem* reset = ButtonOf(window, command, "resetKeysButton");
        QVERIFY2(reset != nullptr, qPrintable(command));
        QVERIFY2(!reset->isVisible(), qPrintable(command));
        QVERIFY2(!row->property("modelData").toMap().value("changed").toBool(),
                 qPrintable(command));
    }

    // The user has the keyboard on a control (reached by Tab, which is what
    // gives it the focus here) and presses a key. The control is found when
    // it is ready and used with no wait in between.
    static void PressOn(const SettingsWindow& window,
                        const std::function<QQuickItem*()>& find, Qt::Key key) {
        QTRY_VERIFY_WITH_TIMEOUT(find() != nullptr && find()->isVisible() &&
                                     find()->isEnabled() && find()->width() > 0,
                                 TIMEOUT_MS);
        find()->forceActiveFocus(Qt::TabFocusReason);
        QCOMPARE(Focused(window), find());
        QTest::keyClick(window.Window(), key);
    }

    // Another window becomes the active one, and `window` is not: the person
    // went to the main window.
    static void ActivateAnother(const SettingsWindow& window,
                                QQuickWindow& other) {
        other.resize(200, 100);
        other.show();
        other.requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(&other, TIMEOUT_MS));
        QTRY_VERIFY_WITH_TIMEOUT(!window.Window()->isActive(), TIMEOUT_MS);
    }

    static void Reactivate(const SettingsWindow& window) {
        window.Window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window.Window(), TIMEOUT_MS));
    }

    // The item that has the keyboard of the window.
    static QQuickItem* Focused(const SettingsWindow& window) {
        return window.Window()->activeFocusItem();
    }

    // The category that the window shows ("appearance", "keys", "updates",
    // "plugins" or "plugin:<id>").
    static QString ShownKey(const SettingsWindow& window) {
        return window.Object->property("shownKey").toString();
    }

    // What a test does to reach the controls of a category without the
    // keyboard: the window chooses it, as a click on its row does.
    static void Choose(const SettingsWindow& window, const QString& key) {
        QVERIFY(QMetaObject::invokeMethod(window.Object.get(), "chooseCategory",
                                          Q_ARG(QVariant, key)));
        QTRY_COMPARE_WITH_TIMEOUT(ShownKey(window), key, TIMEOUT_MS);
    }

    // The list of the categories has the keyboard: the list itself or its
    // current row (a view hands the focus to the row that is current).
    static bool ListHasKeyboard(const SettingsWindow& window) {
        const QQuickItem* list = window.Find("categoryList");
        const QQuickItem* focused = Focused(window);
        return list != nullptr && focused != nullptr &&
               (focused == list || list->isAncestorOf(focused));
    }

    // The window is on screen with the keyboard, as a user finds it after
    // Cmd+, (shell.settings).
    static bool IsOnScreen(const SettingsWindow& window) {
        return QTest::qWaitForWindowExposed(window.Window(), TIMEOUT_MS) &&
               QTest::qWaitForWindowActive(window.Window(), TIMEOUT_MS);
    }

    // What shell.settings does: the window opens, on the category of `target`.
    static bool OpenAt(const SettingsWindow& window, const QVariant& target) {
        return QMetaObject::invokeMethod(window.Object.get(), "open",
                                         Q_ARG(QVariant, target));
    }

    // The index of the highlighted row of the list of categories, -1 when
    // none: read from the rows themselves, not from the list.
    static int HighlightedRow(const SettingsWindow& window) {
        QList<QQuickItem*> rows = window.FindAll("categoryItem");
        std::ranges::sort(rows, [](const QQuickItem* a, const QQuickItem* b) {
            return a->y() < b->y();
        });
        int found = -1;
        for (int i = 0; i < rows.size(); ++i) {
            if (rows[i]->property("highlighted").toBool()) {
                if (found != -1) {
                    return -2;
                }
                found = i;
            }
        }
        return found;
    }

    // The list highlights the row of the category that is shown, in the list
    // and in the row; the key of the shown one is `key`.
    static void VerifyHighlight(const SettingsWindow& window,
                                const QString& key) {
        QTRY_COMPARE_WITH_TIMEOUT(ShownKey(window), key, TIMEOUT_MS);
        const QQuickItem* list = window.Find("categoryList");
        QVERIFY(list != nullptr);
        const int index = window.Object->property("categoryIndex").toInt();
        QVERIFY(index >= 0);
        QTRY_COMPARE_WITH_TIMEOUT(list->property("currentIndex").toInt(), index,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(HighlightedRow(window), index, TIMEOUT_MS);
    }

    // The titles of the rows of the list of categories, top to bottom.
    static QStringList CategoryTitles(const SettingsWindow& window) {
        QList<QQuickItem*> rows = window.FindAll("categoryItem");
        std::ranges::sort(rows, [](const QQuickItem* a, const QQuickItem* b) {
            return a->y() < b->y();
        });
        QStringList titles;
        for (const QQuickItem* row : rows) {
            titles.append(row->property("text").toString());
        }
        return titles;
    }

    // Whether a page takes room on the form: with a query every page is
    // `visible`, one with no result collapsed.
    static bool OnForm(const SettingsWindow& window, const QString& name) {
        const QQuickItem* item = window.Find(name);
        return item != nullptr && item->isVisible() && item->height() > 0;
    }

    // Whether the page of a category is the one shown.
    static bool PageIsShown(const SettingsWindow& window, const QString& name) {
        return IsShown(window, name);
    }

    // What a user does to a button of a row: reaches it and clicks it.
    static void ClickInRow(const SettingsWindow& window, const QString& command,
                           const QString& button, int index = 0) {
        Click(window, [&]() -> QQuickItem* {
            return ButtonOf(window, command, button, index);
        });
    }

    // The dialog of the capture, as an object (it is no item).
    static QObject* CaptureDialog(const SettingsWindow& window) {
        return window.Object->findChild<QObject*>("keyCaptureDialog");
    }

    static QString DialogText(const SettingsWindow& window,
                              const QString& name) {
        QQuickItem* label = window.Find(name);
        return label == nullptr ? QString()
                                : label->property("text").toString();
    }

    // The click on "Add key" of a command; true when the dialog has opened
    // and the keyboard is in its capture area.
    static bool OpenCapture(const SettingsWindow& window,
                            const QString& command) {
        if (!QTest::qWaitFor(
                [&] {
                    return ButtonOf(window, command, "addKeyButton") != nullptr;
                },
                TIMEOUT_MS)) {
            return false;
        }
        Click(window, [&]() -> QQuickItem* {
            return ButtonOf(window, command, "addKeyButton");
        });
        const auto captures = [&] {
            QQuickItem* capture = window.Find("keyCapture");
            return capture != nullptr && capture->hasActiveFocus();
        };
        return QTest::qWaitFor(captures, TIMEOUT_MS);
    }

    // A key of the user's, as the keyboard sends it: Ctrl+Alt+<letter>.
    static void PressCtrlAlt(const SettingsWindow& window, Qt::Key key) {
        QTest::keyClick(window.Window(), key, CTRL | Qt::AltModifier);
    }

    static bool DialogIsOpen(const SettingsWindow& window) {
        QObject* dialog = CaptureDialog(window);
        return dialog != nullptr && dialog->property("visible").toBool();
    }

    // What the user did to the click of a button of the dialog.
    static void ClickInDialog(const SettingsWindow& window,
                              const QString& name) {
        QQuickItem* button = window.Find(name);
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(button->width() > 0 && button->isVisible(),
                                 TIMEOUT_MS);
        QTest::mouseClick(
            window.Window(), Qt::LeftButton, Qt::NoModifier,
            button
                ->mapToScene(QPointF(button->width() / 2, button->height() / 2))
                .toPoint());
    }

    // Whether the window waits for a write of the keys (the table that
    // follows it is not here yet).
    static bool KeysWriting(const SettingsWindow& window) {
        return window.Object->property("keysWriting").toBool();
    }

    // The button that takes a key off a command, null when there is none.
    static QQuickItem* RemoveButtonOf(const SettingsWindow& window,
                                      const QString& command,
                                      const QString& chord) {
        QQuickItem* row = KeyRow(window, command);
        if (row == nullptr) {
            return nullptr;
        }
        const QList<QQuickItem*> keys = FindAll(row, "keymapKey");
        const QList<QQuickItem*> buttons = FindAll(row, "removeKeyButton");
        for (qsizetype at = 0; at < keys.size() && at < buttons.size(); ++at) {
            if (keys.at(at)->property("text") == chord) {
                return buttons.at(at);
            }
        }
        return nullptr;
    }

    // Whether the button that takes a key off a command is there and enabled.
    static bool IsRemoveEnabled(const SettingsWindow& window,
                                const QString& command, const QString& chord) {
        QQuickItem* button = RemoveButtonOf(window, command, chord);
        return button != nullptr && button->isEnabled();
    }

    // Whether the item of the name is there and shown.
    static bool IsShown(const SettingsWindow& window, const QString& name) {
        QQuickItem* item = window.Find(name);
        return item != nullptr && item->isVisible();
    }

    // Whether the first button of the name in the row of a command is there
    // and enabled.
    static bool IsEnabled(const SettingsWindow& window, const QString& command,
                          const QString& button) {
        QQuickItem* row = KeyRow(window, command);
        const QList<QQuickItem*> buttons =
            row == nullptr ? QList<QQuickItem*>{} : FindAll(row, button);
        return !buttons.isEmpty() && buttons.first()->isEnabled();
    }

    // The bytes of keymap.json.
    QByteArray KeymapBytes() const {
        QFile file(KeymapPath());
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    // The barrier of a test that says nothing was written: a real action of
    // the window after it, whose write the daemon handles after anything the
    // cancelled action could have sent, and whose table the window waits for.
    // HELLO is given Ctrl+Alt+K; what is in the file and the table then is
    // that action and nothing else.
    void NothingBeforeTheBarrierWasWritten(const SettingsWindow& window) {
        BarrierWrite(window);
        QTRY_COMPARE_WITH_TIMEOUT(
            KeysOf(window, HELLO),
            (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J", "Ctrl+Alt+K"}),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(window), TIMEOUT_MS);
        QCOMPARE(KeysOf(window, OTHER), QStringList{"Ctrl+Alt+O"});
        QCOMPARE(HoldersOf(window, "Ctrl+Alt+O"), 1);
        const QList<QJsonObject> entries = EntriesOf(HELLO);
        QCOMPARE(entries.size(), 2);
        QVERIFY(entries.contains(
            QJsonObject{{"command", HELLO}, {"key", "Ctrl+Alt+H"}}));
        QVERIFY(entries.contains(OwnEntry(HELLO, "Ctrl+Alt+K")));
        QCOMPARE(KeymapFile().size(), 2);
    }

    // The same for a file that the test replaced: it is `before` and the
    // barrier's key, in this order, and nothing else.
    void NothingBeforeTheBarrierWasWritten(const SettingsWindow& window,
                                           const QJsonArray& before) {
        BarrierWrite(window);
        QTRY_VERIFY_WITH_TIMEOUT(KeysOf(window, HELLO).contains("Ctrl+Alt+K"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(window), TIMEOUT_MS);
        QJsonArray expected = before;
        expected.append(OwnEntry(HELLO, "Ctrl+Alt+K"));
        QCOMPARE(KeymapFile(), expected);
    }

    // The action of the barrier: HELLO is given Ctrl+Alt+K in the dialog.
    void BarrierWrite(const SettingsWindow& window) {
        QVERIFY(!KeysWriting(window));
        // The dialog closes when the write ends, and the write ends with the
        // table or with `keysWriteTimeout` (3 s) as an error that keeps the
        // dialog open. Two calls to roostd under ASan on a loaded runner can
        // take longer than that: the timeout is a limit for a hang here.
        QVERIFY(
            window.Object->setProperty("keysWriteTimeout", 10 * TIMEOUT_MS));
        QVERIFY(OpenCapture(window, HELLO));
        PressCtrlAlt(window, Qt::Key_K);
        QTRY_VERIFY2_WITH_TIMEOUT(
            !DialogIsOpen(window),
            qPrintable("the dialog says \"" +
                       CaptureDialog(window)->property("problem").toString() +
                       "\", the keys say \"" +
                       window.Object->property("keysError").toString() + "\""),
            TIMEOUT_MS);
    }

    // The entries of keymap.json as the daemon has written them.
    QJsonArray KeymapFile() const {
        QFile file(KeymapPath());
        return file.open(QIODevice::ReadOnly)
                   ? QJsonDocument::fromJson(file.readAll()).array()
                   : QJsonArray{};
    }

    // The entries of the file for one command, those with a key (not the ones
    // that take a key off).
    QList<QJsonObject> EntriesOf(const QString& command) const {
        QList<QJsonObject> entries;
        for (const QJsonValue& value : KeymapFile()) {
            const QJsonObject entry = value.toObject();
            if (entry.value("command") == command) {
                entries.append(entry);
            }
        }
        return entries;
    }

    // The entries that take a key off (`command` null) with the key `chord`,
    // for either platform.
    qsizetype UnbindsOf(const QString& chord) const {
        qsizetype found = 0;
        for (const QJsonValue& value : KeymapFile()) {
            const QJsonObject entry = value.toObject();
            if (entry.value("command").isNull() &&
                (entry.value("key") == chord || entry.value("mac") == chord)) {
                ++found;
            }
        }
        return found;
    }

    // How many keys of the window's table have this text: a key is on one
    // command only.
    static int HoldersOf(const SettingsWindow& window, const QString& chord) {
        int held = 0;
        for (const QVariant& binding :
             window.Object->property("keymap").toList()) {
            held += binding.toMap().value("key") == chord ? 1 : 0;
        }
        return held;
    }

    // The entry that sets one key of the window's platform alone: `mac` on
    // macOS, `key` with "mac": null on Linux (it applies here only).
    static QJsonObject OwnEntry(const QString& command, const QString& chord) {
        return ON_MAC ? QJsonObject{{"command", command}, {"mac", chord}}
                      : QJsonObject{{"command", command},
                                    {"key", chord},
                                    {"mac", QJsonValue::Null}};
    }

    // The entry that keeps a key for the platform that the window is not on:
    // `key` with "mac": null (Linux alone) from a Mac, `mac` from Linux.
    static QJsonObject OtherEntry(const QString& command,
                                  const QString& chord) {
        return ON_MAC ? QJsonObject{{"command", command},
                                    {"key", chord},
                                    {"mac", QJsonValue::Null}}
                      : QJsonObject{{"command", command}, {"mac", chord}};
    }

    std::unique_ptr<testing::RoostdProcess> Daemon_;
    // A test that sets keys leaves keymap.json other than it began.
    bool KeymapEdited_ = false;
    // The window finds keymap.json by ROOST_CONFIG, as roostd does.
    std::unique_ptr<testing::ScopedEnv> Config_;

    // Stops roostd and writes the dark theme file; the path is for the
    // ROOST_TEST_THEME_FILE of the caller.
    QString WriteDarkTheme() {
        if (!Daemon_->Stop()) {
            return {};
        }
        const QString themeFile = Daemon_->ConfigPath() + "/dark-theme.json";
        if (!WriteFile(themeFile, DARK_THEME)) {
            return {};
        }
        return themeFile;
    }

    static QList<std::tuple<QString, QString, QString>> DrawnPages() {
        return {{"appearance", "appearancePage", "appearance"},
                {"keys", "keymapRow", "keys"},
                {"updates", "updatesCheckSwitch", "updates"},
                {"plugins", "pluginRow", "plugins"},
                {"plugin:chat", "openInChatSwitch", "chat"},
                {"plugin:notifications", "customBox", "notifications"},
                {"plugin:keepawake", "enabledSwitch", "keepawake"}};
    }

    bool StartWithTheDrawnPlugins() {
        return AddBuiltIn(*Daemon_, "chat") &&
               AddBuiltIn(*Daemon_, "notifications") &&
               AddBuiltIn(*Daemon_, "keepawake") &&
               // The adapter of the chat is in a known state, so that the page
               // shows its group.
               testing::WriteChatAgent(ClaudeDir(), "claude", {}) &&
               testing::WriteChatAnswers(
                   ClaudeDir(),
                   {{"runtime",
                     QJsonObject{{"result",
                                  QJsonObject{{"state", "consent"},
                                              {"adapterVersion", "0.117.1"},
                                              {"downloadBytes", 184510405}}}}},
                    {"setup", QJsonObject()}}) &&
               StartDaemon();
    }

    // Every page at one size, for a person to look at (ROOST_TEST_SNAPSHOTS
    // names the directory; without it nothing is saved). `narrow`: the window
    // is the narrowest the page allows, not 800.
    void DrawPages(SettingsWindow& window, const QString& prefix,
                   bool narrow = false) {
        QTRY_VERIFY_WITH_TIMEOUT(
            CategoryTitles(window).contains("Keep awake") &&
                CategoryTitles(window).contains("Notifications"),
            TIMEOUT_MS);
        window.Window()->resize(narrow ? MinimumWidth(window) : 800, 900);
        for (const auto& [key, probe, step] : DrawnPages()) {
            Choose(window, key);
            QTRY_VERIFY_WITH_TIMEOUT(IsShown(window, probe), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(window.Find(probe)->width() > 0,
                                     TIMEOUT_MS);
            if (step == "chat") {
                QTRY_VERIFY_WITH_TIMEOUT(!AdapterText(window).isEmpty(),
                                         TIMEOUT_MS);
            }
            if (narrow) {
                ResizeWindow(window, QSize(MinimumWidth(window), 900));
            }
            QVERIFY(WaitForFrames(window));
            // Every page, built-in or a plugin's, is built from the groups
            // and the rows of Roost.Api, and keeps no label column of its own
            // (the Plugins page lists its own rows, with no settings in it).
            if (key != "plugins") {
                int groups = 0;
                int rows = 0;
                QList<QQuickItem*> todo{window.Window()->contentItem()};
                while (!todo.isEmpty()) {
                    const QQuickItem* item = todo.takeLast();
                    todo.append(item->childItems());
                    // A page may have its own type on top of the shared one.
                    const auto is = [&](const char* name) {
                        for (const QMetaObject* meta = item->metaObject();
                             meta != nullptr; meta = meta->superClass()) {
                            if (QByteArray(meta->className())
                                    .startsWith(name)) {
                                return true;
                            }
                        }
                        return false;
                    };
                    if (item->isVisible() && is("SettingsGroup")) {
                        ++groups;
                    }
                    if (item->isVisible() && is("SettingsRow")) {
                        ++rows;
                    }
                }
                QVERIFY2(groups > 0 && rows > 0, qPrintable(step));
                QVERIFY2(window.FindAll("fieldLabel").isEmpty(),
                         qPrintable(step));
            }
            QVERIFY(testing::SaveSnapshot(window.Window(), prefix + step));
        }
    }

    // ---- The search of the settings (SettingsWindow.qml) ----

    // roostd with the `shell` plugin (the key of the search is its) and the
    // plugin `gadget`, whose page has a row with keywords.
    bool StartForSearch() {
        return Daemon_->Stop() && AddBuiltIn(*Daemon_, "shell") &&
               AddPluginDeclaring(*Daemon_, "gadget",
                                  QJsonObject{{"qml", "qml/Settings.qml"},
                                              {"title", "Gadget"}},
                                  {{"qml/Settings.qml", SEARCH_PAGE}}) &&
               StartDaemon();
    }

    // The window of StartForSearch on screen, with its pages and its keymap.
    std::unique_ptr<SettingsWindow> OpenForSearch() {
        auto window = OpenWindow();
        if (!window || !IsOnScreen(*window) ||
            !QTest::qWaitFor(
                [&] {
                    return CategoryTitles(*window).contains("Gadget") &&
                           window->Api->Keymap().IsLoaded() &&
                           window->Find("gadgetRow") != nullptr;
                },
                TIMEOUT_MS)) {
            return nullptr;
        }
        return window;
    }

    // The key of the search, as the table says it: Cmd+F, Ctrl+Shift+F.
    static void PressSearchKey(const SettingsWindow& window) {
        QTest::keyClick(window.Window(), Qt::Key_F,
                        ON_MAC ? Qt::ControlModifier
                               : Qt::ControlModifier | Qt::ShiftModifier);
    }

    static bool SearchHasKeyboard(const SettingsWindow& window) {
        const QQuickItem* focused = Focused(window);
        return focused != nullptr && focused->objectName() == "settingsSearch";
    }

    static bool Searching(const SettingsWindow& window) {
        return window.Object->property("searching").toBool();
    }

    // The rows of the shared type under the item of `page`.
    static QList<QQuickItem*> SettingsRowsOf(QQuickItem* page) {
        QList<QQuickItem*> rows;
        QList<QQuickItem*> todo{page};
        while (!todo.isEmpty()) {
            QQuickItem* item = todo.takeFirst();
            todo.append(item->childItems());
            if (item->property("isSettingsRow").toBool()) {
                rows.append(item);
            }
        }
        return rows;
    }

    // The row of the list of categories with this title.
    static QQuickItem* CategoryRow(const SettingsWindow& window,
                                   const QString& title) {
        for (QQuickItem* row : window.FindAll("categoryItem")) {
            if (row->property("text").toString() == title) {
                return row;
            }
        }
        return nullptr;
    }

    // The number that the row of a category shows with a query, -1 when it
    // shows none.
    static int CountOf(const SettingsWindow& window, const QString& title) {
        const QQuickItem* row = CategoryRow(window, title);
        const QList<QQuickItem*> counts =
            row == nullptr
                ? QList<QQuickItem*>{}
                : FindAll(CategoryRow(window, title), "categoryCount");
        return counts.isEmpty() || !counts.first()->isVisible()
                   ? -1
                   : counts.first()->property("text").toInt();
    }

    static bool IsMuted(const SettingsWindow& window, const QString& title) {
        const QQuickItem* row = CategoryRow(window, title);
        return row != nullptr && row->property("muted").toBool();
    }

    // The words of a row that the query is looked for in, in lower case.
    static QString RowText(const QQuickItem* row) {
        return (row->property("title").toString() + '\n' +
                row->property("help").toString() + '\n' +
                row->property("keywords").toString())
            .toLower();
    }

    static QString ActiveResultTitle(const SettingsWindow& window) {
        const auto* result =
            window.Object->property("activeResult").value<QObject*>();
        return result == nullptr ? QString()
                                 : result->property("title").toString();
    }

private slots:
    // The style of the window, as main() selects it, before the first engine.
    void initTestCase() { roost::SelectControlsStyle(); }

    void init() {
        Daemon_ = std::make_unique<testing::RoostdProcess>();
        QVERIFY(Daemon_->IsValid());
        Config_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_CONFIG", Daemon_->ConfigPath().toUtf8());
        QVERIFY(AddPlugin(*Daemon_, FIXTURE, "qml/Settings.qml",
                          {{"qml/Settings.qml", FIXTURE_PAGE}}));
        QVERIFY(WriteFile(KeymapPath(), KEYMAP));
        QVERIFY(StartDaemon());
    }

    // Only a key set from the window writes keymap.json: after a test that
    // sets none it is the file the test began with, byte for byte.
    void cleanup() {
        QFile file(KeymapPath());
        QVERIFY(file.open(QIODevice::ReadOnly));
        if (!KeymapEdited_) {
            QCOMPARE(file.readAll(), KEYMAP);
        }
        KeymapEdited_ = false;
        Daemon_.reset();
        Config_.reset();
    }

    // The categories are a list on the left: the built-in ones, then one for
    // each plugin with a page, by title. The title is the one of the object
    // form of `contributes.settings`; the string form has none, so the id.
    void TheListShowsTheBuiltInCategoriesAndThePluginsByTitle() {
        QVERIFY(AddPluginDeclaring(*Daemon_, "titled",
                                   QJsonObject{{"qml", "qml/Settings.qml"},
                                               {"title", "Notifications"}},
                                   {{"qml/Settings.qml", FIXTURE_PAGE}}));
        // The roostd of init() has the plugins of the first AddPlugin only.
        Daemon_->Stop();
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(
            CategoryTitles(*window),
            (QStringList{"Appearance", "Keys", "Updates", "Plugins",
                         "Notifications", FIXTURE}),
            TIMEOUT_MS);
        // The first time the window opens on Appearance.
        QCOMPARE(ShownKey(*window), QString("appearance"));
        QTRY_VERIFY_WITH_TIMEOUT(PageIsShown(*window, "appearancePage"),
                                 TIMEOUT_MS);
        QVERIFY(!PageIsShown(*window, "keysPage"));
        QVERIFY(!PageIsShown(*window, "updatesPage"));
        // The row is named for assistive technology by the title.
        for (QQuickItem* row : window->FindAll("categoryItem")) {
            QAccessibleInterface* item =
                QAccessible::queryAccessibleInterface(row);
            QVERIFY(item != nullptr);
            QCOMPARE(item->role(), QAccessible::ListItem);
            QCOMPARE(item->text(QAccessible::Name),
                     row->property("text").toString());
        }
    }

    // A control is named for assistive technology by the label beside it, not
    // left to a reader to guess.
    void TheControlsOfThePagesAreNamedByTheirLabels() {
        auto window = OpenWindow();
        QVERIFY(window);
        const QList<std::pair<QString, QString>> names = {
            {"themeBox", "Theme"},
            {"terminalFamilyBox", "Terminal font"},
            {"terminalSizeField", "Terminal font size"},
            {"uiFamilyBox", "Window font"},
            {"uiSizeField", "Window font size"},
            {"shellScrollbackLinesField", "Shell scrollback lines"},
            {"focusPresetBox", "Focus ring color"},
            {"focusCustomField", "Focus ring color (custom)"},
            {"shellIntegrationSwitch", "Shell integration"},
            {"updatesCheckSwitch", "Check for updates"},
            {"updatesBetaSwitch", "Beta builds"}};
        for (const auto& [objectName, name] : names) {
            QQuickItem* control = window->Find(objectName);
            QVERIFY2(control != nullptr, qPrintable(objectName));
            QAccessibleInterface* accessible =
                QAccessible::queryAccessibleInterface(control);
            QVERIFY2(accessible != nullptr, qPrintable(objectName));
            QCOMPARE(accessible->text(QAccessible::Name), name);
        }
    }

    // Up and Down in the list choose a category and the page follows at once;
    // the ends hold.
    void UpAndDownChangeThePage() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* list = window->Find("categoryList");
        QVERIFY(list != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(list->width() > 0, TIMEOUT_MS);
        list->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(ListHasKeyboard(*window));
        QTRY_VERIFY_WITH_TIMEOUT(PageIsShown(*window, "appearancePage"),
                                 TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Up);
        QCOMPARE(ShownKey(*window), QString("appearance"));
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QCOMPARE(ShownKey(*window), QString("keys"));
        QVERIFY(PageIsShown(*window, "keysPage"));
        QVERIFY(!PageIsShown(*window, "appearancePage"));
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QCOMPARE(ShownKey(*window), QString("updates"));
        QVERIFY(PageIsShown(*window, "updatesPage"));
        QVERIFY(!PageIsShown(*window, "keysPage"));
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QCOMPARE(ShownKey(*window), QString("plugins"));
        QVERIFY(PageIsShown(*window, "pluginsPage"));
        QVERIFY(!PageIsShown(*window, "updatesPage"));
        // The plugin's category is after Plugins.
        QTRY_VERIFY_WITH_TIMEOUT(CategoryTitles(*window).contains(FIXTURE),
                                 TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QCOMPARE(ShownKey(*window), "plugin:" + FIXTURE);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsShown(*window, "pluginSettings"),
                                 TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QCOMPARE(ShownKey(*window), "plugin:" + FIXTURE);
        QTest::keyClick(window->Window(), Qt::Key_Up);
        QCOMPARE(ShownKey(*window), QString("plugins"));
        // The list keeps the keyboard.
        QVERIFY(ListHasKeyboard(*window));
    }

    // A click on a row chooses its category.
    void AClickOnARowChoosesTheCategory() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryTitles(*window).size() == 5,
                                 TIMEOUT_MS);
        QQuickItem* keys = nullptr;
        for (QQuickItem* row : window->FindAll("categoryItem")) {
            if (row->property("text").toString() == "Keys") {
                keys = row;
            }
        }
        QVERIFY(keys != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(keys->width() > 0 && keys->height() > 0,
                                 TIMEOUT_MS);
        QTest::mouseClick(
            window->Window(), Qt::LeftButton, Qt::NoModifier,
            keys->mapToScene(QPointF(keys->width() / 2, keys->height() / 2))
                .toPoint());
        QCOMPARE(ShownKey(*window), QString("keys"));
        QVERIFY(PageIsShown(*window, "keysPage"));
    }

    // Tab goes from the list into the page, through its controls, and from
    // the last of them back to the list; Shift+Tab goes back the same way.
    void TabGoesIntoThePageAndBackToTheList() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* list = window->Find("categoryList");
        QVERIFY(list != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            list->width() > 0 && PageIsShown(*window, "appearancePage"),
            TIMEOUT_MS);
        list->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(ListHasKeyboard(*window));
        // Appearance: the first control of the page, and back.
        // (The theme box is hidden while there is one theme.)
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QCOMPARE(Focused(*window), window->Find("terminalFamilyBox")
                                       ->property("contentItem")
                                       .value<QQuickItem*>());
        QTest::keyClick(window->Window(), Qt::Key_Tab, Qt::ShiftModifier);
        QVERIFY(ListHasKeyboard(*window));
        // Updates, whose page has a switch, a second switch (macOS only) and
        // the button of the check under them: in, on to the second and the
        // button, round to the list, and Shift+Tab from the list to the button.
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QCOMPARE(ShownKey(*window), QString("updates"));
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QCOMPARE(Focused(*window), window->Find("updatesCheckSwitch"));
#ifdef Q_OS_MACOS
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QCOMPARE(Focused(*window), window->Find("updatesBetaSwitch"));
#endif
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QCOMPARE(Focused(*window), window->Find("updatesCheckNowButton"));
        // Round: the search field is the first stop of the window, the list
        // the second.
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QVERIFY(SearchHasKeyboard(*window));
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QVERIFY(ListHasKeyboard(*window));
        QTest::keyClick(window->Window(), Qt::Key_Tab, Qt::ShiftModifier);
        QVERIFY(SearchHasKeyboard(*window));
        QTest::keyClick(window->Window(), Qt::Key_Tab, Qt::ShiftModifier);
        QCOMPARE(Focused(*window), window->Find("updatesCheckNowButton"));
    }

    // "Check Updates" stands under both switches, and its right edge is the
    // line where the controls of all the rows end.
    void TheCheckButtonStandsUnderTheSwitchesOnTheirLine() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(OpenAt(*window, QVariantMap{{"category", "updates"}}));
        QQuickItem* page = window->Find("updatesPage");
        QQuickItem* button = window->Find("updatesCheckNowButton");
        QQuickItem* check = window->Find("updatesCheckSwitch");
        QVERIFY(page != nullptr && button != nullptr && check != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(page->isVisible() && page->width() > 0,
                                 TIMEOUT_MS);
        const auto bottomOf = [page](QQuickItem* item) {
            return item->mapToItem(page, QPointF(0, item->height())).y();
        };
        const auto topOf = [page](QQuickItem* item) {
            return item->mapToItem(page, QPointF(0, 0)).y();
        };
        QTRY_VERIFY_WITH_TIMEOUT(topOf(button) >= bottomOf(check), TIMEOUT_MS);
        QQuickItem* beta = window->Find("updatesBetaSwitch");
        if (beta != nullptr && beta->isVisible()) {
            QVERIFY(topOf(button) >= bottomOf(beta));
        }
        const auto rightOf = [page](QQuickItem* item) {
            return item->mapToItem(page, QPointF(item->width(), 0)).x();
        };
        QTRY_COMPARE_WITH_TIMEOUT(qRound(rightOf(button)),
                                  qRound(rightOf(check)), TIMEOUT_MS);
        // The result of the check stands under the button, in its row.
        QQuickItem* result = window->Find("updatesCheckResult");
        QVERIFY(result != nullptr);
        QVERIFY(topOf(result) >= bottomOf(button));
        QCOMPARE(button->property("text").toString(), QString("Check Updates"));
    }

    // A long result of the check (an error) wraps in its row: the window
    // keeps its width and the button stays on the line of the controls.
    void ALongCheckResultWrapsAndKeepsTheWindowWidth() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(OpenAt(*window, QVariantMap{{"category", "updates"}}));
        QQuickItem* page = window->Find("updatesPage");
        QQuickItem* button = window->Find("updatesCheckNowButton");
        QQuickItem* result = window->Find("updatesCheckResult");
        QVERIFY(page != nullptr && button != nullptr && result != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(page->isVisible() && page->width() > 0,
                                 TIMEOUT_MS);
        // The layouts move at the polish of a frame, and a window whose
        // minimum grows is resized after it: two frames let both happen.
        const auto settle = [&window] {
            for (int i = 0; i < 2; ++i) {
                QSignalSpy frame(window->Window(), &QQuickWindow::frameSwapped);
                window->Window()->update();
                if (!frame.wait(TIMEOUT_MS)) {
                    return false;
                }
            }
            return true;
        };
        QVERIFY(settle());
        const int width = window->Window()->width();
        const int minimumWidth = window->Window()->minimumWidth();
        // The label follows Roost.updates; a long text written by hand, which
        // takes the binding away, stands for a long error from a round.
        QVERIFY(QQmlProperty::write(
            result, "text",
            QString("The check could not reach the release server. ")
                .repeated(8)));
        QVERIFY(settle());
        QVERIFY(result->property("text").toString().size() > 300);
        QCOMPARE(window->Window()->minimumWidth(), minimumWidth);
        QCOMPARE(window->Window()->width(), width);
        QVERIFY(result->property("lineCount").toInt() > 1);
        QQuickItem* check = window->Find("updatesCheckSwitch");
        QVERIFY(check != nullptr);
        QCOMPARE(
            qRound(button->mapToItem(page, QPointF(button->width(), 0)).x()),
            qRound(check->mapToItem(page, QPointF(check->width(), 0)).x()));
    }

    // Tab from the last control of a page with many of them (Appearance:
    // the swatches are its last stop) also returns to the list.
    void TabFromTheLastControlOfAppearanceReturnsToTheList() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* list = window->Find("categoryList");
        QVERIFY(list != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsShown(*window, "appearancePage") &&
                                     window->Find("focusSwatch0") != nullptr &&
                                     window->Find("focusSwatch0")->width() > 0,
                                 TIMEOUT_MS);
        // Tab from the list through the page to the end, as a user does.
        list->forceActiveFocus(Qt::TabFocusReason);
        int presses = 0;
        do {
            QTest::keyClick(window->Window(), Qt::Key_Tab);
            ++presses;
        } while (!ListHasKeyboard(*window) && presses < 40);
        QVERIFY(ListHasKeyboard(*window));
        // It went through the controls, the swatches among them.
        QVERIFY(presses > 5);
    }

    // A window that has just opened has the keyboard in the list: Down
    // chooses a category with nothing done to the focus first.
    void TheListHasTheKeyboardWhenTheWindowOpens() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(ListHasKeyboard(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsShown(*window, "appearancePage"),
                                 TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QCOMPARE(ShownKey(*window), QString("keys"));
        QVERIFY(PageIsShown(*window, "keysPage"));
        QVERIFY(ListHasKeyboard(*window));
    }

    // The keyboard was in a control of the page that a new choice hides: the
    // list takes it, and Up and Down work with no Tab first.
    void TheListTakesTheKeyboardWhenTheCategoryChanges() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            PageIsShown(*window, "appearancePage") &&
                IsShown(*window, "terminalSizeField") &&
                window->Find("terminalSizeField")->width() > 0,
            TIMEOUT_MS);
        QQuickItem* field = window->Find("terminalSizeField");
        field->forceActiveFocus(Qt::TabFocusReason);
        QCOMPARE(Focused(*window), field);
        // A click on the row of Keys.
        QQuickItem* keys = nullptr;
        for (QQuickItem* row : window->FindAll("categoryItem")) {
            if (row->property("text").toString() == "Keys") {
                keys = row;
            }
        }
        QVERIFY(keys != nullptr);
        QTest::mouseClick(
            window->Window(), Qt::LeftButton, Qt::NoModifier,
            keys->mapToScene(QPointF(keys->width() / 2, keys->height() / 2))
                .toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(ShownKey(*window), QString("keys"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListHasKeyboard(*window), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QCOMPARE(ShownKey(*window), QString("updates"));
        QVERIFY(PageIsShown(*window, "updatesPage"));

        // The same when shell.settings names the category of the window that
        // is open, with the keyboard in the page.
        QVERIFY(OpenAt(*window, QVariantMap{{"category", "appearance"}}));
        QTRY_VERIFY_WITH_TIMEOUT(
            PageIsShown(*window, "appearancePage") &&
                window->Find("terminalSizeField")->width() > 0,
            TIMEOUT_MS);
        window->Find("terminalSizeField")->forceActiveFocus(Qt::TabFocusReason);
        QCOMPARE(Focused(*window), window->Find("terminalSizeField"));
        QVERIFY(OpenAt(*window, QVariantMap{{"category", "updates"}}));
        QTRY_COMPARE_WITH_TIMEOUT(ShownKey(*window), QString("updates"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListHasKeyboard(*window), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Up);
        QCOMPARE(ShownKey(*window), QString("keys"));
        QVERIFY(PageIsShown(*window, "keysPage"));
    }

    // The list marks the category that the page shows after the window is
    // hidden and shown again, when the plugins are read once more.
    void TheHighlightFollowsThePageWhenTheWindowOpensAgain() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryTitles(*window).size() == 5,
                                 TIMEOUT_MS);
        Choose(*window, "keys");
        QTRY_VERIFY_WITH_TIMEOUT(PageIsShown(*window, "keysPage"), TIMEOUT_MS);
        window->Window()->hide();
        QTRY_VERIFY_WITH_TIMEOUT(!window->Window()->isVisible(), TIMEOUT_MS);
        // plugins.list is asked at the show: its answer is applied when the
        // property `plugins` is set.
        QSignalSpy applied(window->Object.get(), SIGNAL(pluginsChanged()));
        QVERIFY(OpenAt(*window, QVariant()));
        QTRY_VERIFY_WITH_TIMEOUT(!applied.isEmpty(), TIMEOUT_MS);
        QCOMPARE(ShownKey(*window), QString("keys"));
        const QQuickItem* list = window->Find("categoryList");
        QVERIFY(list != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(list->property("currentIndex").toInt(), 1,
                                  TIMEOUT_MS);
        QVERIFY(PageIsShown(*window, "keysPage"));
        QVERIFY(!PageIsShown(*window, "appearancePage"));
    }

    // The command shell.settings opens on the category that its args name.
    void TheTargetOfShellSettingsOpensItsPage() {
        // A target for a window that was never shown: its page is made by
        // the first show, and chosen at once.
        auto window = OpenWindow(false);
        QVERIFY(window);
        QVERIFY(OpenAt(*window, QVariantMap{{"plugin", FIXTURE}}));
        QTRY_COMPARE_WITH_TIMEOUT(ShownKey(*window), "plugin:" + FIXTURE,
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsShown(*window, "pluginSettings") &&
                                     IsShown(*window, "fixtureField"),
                                 TIMEOUT_MS);
        QVERIFY(!PageIsShown(*window, "appearancePage"));
        // A built-in one, on the window that is shown.
        QVERIFY(OpenAt(*window, QVariantMap{{"category", "keys"}}));
        QTRY_COMPARE_WITH_TIMEOUT(ShownKey(*window), QString("keys"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsShown(*window, "keysPage") &&
                                     !PageIsShown(*window, "pluginSettings"),
                                 TIMEOUT_MS);
        // No args: the category chosen last.
        QVERIFY(OpenAt(*window, QVariant()));
        QTRY_COMPARE_WITH_TIMEOUT(ShownKey(*window), QString("keys"),
                                  TIMEOUT_MS);
        // A category that does not exist: one warning, the choice stays.
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("shell.settings: no such settings category"));
        QVERIFY(OpenAt(*window, QVariantMap{{"category", "nonsense"}}));
        QTRY_COMPARE_WITH_TIMEOUT(ShownKey(*window), QString("keys"),
                                  TIMEOUT_MS);
        // A plugin has no category named like a built-in one, and the other
        // way round.
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("shell.settings: no such settings category"));
        QVERIFY(OpenAt(*window, QVariantMap{{"plugin", "keys"}}));
        QTRY_COMPARE_WITH_TIMEOUT(ShownKey(*window), QString("keys"),
                                  TIMEOUT_MS);
    }

    // The page of one more plugin turns up (a plugin loaded after the window
    // opened): the list gets one more row, after the ones of the fixture.
    static void AddPluginPage(const SettingsWindow& window) {
        QQmlExpression add(qmlContext(window.Object.get()), window.Object.get(),
                           "settingsPages = settingsPages.concat("
                           "[{pluginId: \"zzz-late\", page: null}])");
        add.evaluate();
        QVERIFY2(!add.hasError(), qPrintable(add.error().toString()));
        QTRY_VERIFY_WITH_TIMEOUT(CategoryTitles(window).contains("zzz-late"),
                                 TIMEOUT_MS);
    }

    // The list highlights the row of the category that shell.settings opened,
    // and Up and Down move from it, while the plugins of the window are read
    // and while another page turns up: on a window that was never shown and on
    // a window that is shown again.
    void TheListHighlightsTheOpenedCategory() {
        auto window = OpenWindow(false);
        QVERIFY(window);
        QSignalSpy read(window->Object.get(), SIGNAL(pluginsChanged()));
        QVERIFY(OpenAt(*window, QVariantMap{{"plugin", FIXTURE}}));
        VerifyHighlight(*window, "plugin:" + FIXTURE);
        QTRY_VERIFY_WITH_TIMEOUT(!read.isEmpty(), TIMEOUT_MS);
        VerifyHighlight(*window, "plugin:" + FIXTURE);
        AddPluginPage(*window);
        VerifyHighlight(*window, "plugin:" + FIXTURE);
        QVERIFY(!PageIsShown(*window, "appearancePage"));
        window->Find("categoryList")->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(ListHasKeyboard(*window));
        QTest::keyClick(window->Window(), Qt::Key_Up);
        VerifyHighlight(*window, QString("plugins"));
        QTest::keyClick(window->Window(), Qt::Key_Down);
        VerifyHighlight(*window, "plugin:" + FIXTURE);
        QTest::keyClick(window->Window(), Qt::Key_Down);
        VerifyHighlight(*window, QString("plugin:zzz-late"));
        // Closed and opened again on the plugin: its plugins are read again.
        window->Window()->setVisible(false);
        read.clear();
        QVERIFY(OpenAt(*window, QVariantMap{{"plugin", FIXTURE}}));
        QTRY_VERIFY_WITH_TIMEOUT(!read.isEmpty(), TIMEOUT_MS);
        VerifyHighlight(*window, "plugin:" + FIXTURE);
        // Re-targeted, the window being shown.
        QVERIFY(OpenAt(*window, QVariantMap{{"category", "keys"}}));
        VerifyHighlight(*window, QString("keys"));
        QTest::keyClick(window->Window(), Qt::Key_Down);
        VerifyHighlight(*window, QString("updates"));
        QVERIFY(OpenAt(*window, QVariantMap{{"plugin", FIXTURE}}));
        VerifyHighlight(*window, "plugin:" + FIXTURE);
    }

    // A built-in category: the row follows it while the plugins are read and
    // while another page turns up, and Up and Down move from it.
    void TheListHighlightsABuiltinCategory() {
        auto window = OpenWindow(false);
        QVERIFY(window);
        QSignalSpy read(window->Object.get(), SIGNAL(pluginsChanged()));
        QVERIFY(OpenAt(*window, QVariantMap{{"category", "keys"}}));
        VerifyHighlight(*window, QString("keys"));
        QTRY_VERIFY_WITH_TIMEOUT(!read.isEmpty(), TIMEOUT_MS);
        AddPluginPage(*window);
        VerifyHighlight(*window, QString("keys"));
        window->Find("categoryList")->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(ListHasKeyboard(*window));
        QTest::keyClick(window->Window(), Qt::Key_Down);
        VerifyHighlight(*window, QString("updates"));
        QTest::keyClick(window->Window(), Qt::Key_Up);
        VerifyHighlight(*window, QString("keys"));
        // Closed and opened again on it.
        window->Window()->setVisible(false);
        read.clear();
        QVERIFY(OpenAt(*window, QVariantMap{{"category", "keys"}}));
        QTRY_VERIFY_WITH_TIMEOUT(!read.isEmpty(), TIMEOUT_MS);
        VerifyHighlight(*window, QString("keys"));
        QTest::keyClick(window->Window(), Qt::Key_Down);
        VerifyHighlight(*window, QString("updates"));
    }

    // The command carries its args to the window: the one made by Main.qml.
    void TheCommandCarriesTheCategoryToTheWindow() {
        api::Api api;
        QQmlApplicationEngine engine;
        auto* singleton =
            engine.singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(singleton != nullptr);
        singleton->setApi(api);
        engine.loadFromModule("Roost.Shell", "Main");
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* main = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        QVERIFY(main != nullptr);
        auto* settings = main->findChild<QQuickWindow*>("settingsWindow");
        QVERIFY(settings != nullptr);
        const auto hide = qScopeGuard([settings] { settings->hide(); });
        settings->setProperty("opensFiles", false);
        const QFuture<rpc::Result> run = api.Commands().Run(
            "shell.settings", QJsonObject{{"category", "keys"}});
        QVERIFY(WaitFor(run));
        QVERIFY2(run.result(), qPrintable(Why(run.result())));
        QVERIFY(settings->isVisible());
        QCOMPARE(settings->property("shownKey").toString(), QString("keys"));
    }

    // The window with Appearance chosen, light and dark, for a person to look
    // at (ROOST_TEST_SNAPSHOTS names the directory; without it nothing is
    // saved). The dark theme is the test theme of ResolveTheme.
    void AppearanceIsDrawnInTheLightAndTheDarkTheme() {
        auto light = OpenWindow();
        QVERIFY(light);
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*light, "appearancePage") &&
                                     light->Find("focusSwatch9") != nullptr &&
                                     light->Find("focusSwatch9")->width() > 0 &&
                                     CategoryTitles(*light).size() == 5,
                                 TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(light->Window(), "light"));
        light.reset();

        const QString themeFile = WriteDarkTheme();
        QVERIFY(!themeFile.isEmpty());
        testing::ScopedEnv theme("ROOST_TEST_THEME_FILE", themeFile.toUtf8());
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"theme": "test"})"));
        QVERIFY(StartDaemon());
        auto dark = OpenWindow();
        QVERIFY(dark);
        QTRY_COMPARE_WITH_TIMEOUT(
            dark->Singleton->theme()->property("canvas").value<QColor>(),
            QColor("#11161c"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*dark, "appearancePage") &&
                                     dark->Find("focusSwatch9") != nullptr &&
                                     dark->Find("focusSwatch9")->width() > 0 &&
                                     CategoryTitles(*dark).size() == 5,
                                 TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(dark->Window(), "dark"));
    }

    // The visible rows of the shown page (SettingsRow or a type made on it).
    static QList<QQuickItem*> ShownSettingsRows(const SettingsWindow& window) {
        QList<QQuickItem*> rows;
        QList<QQuickItem*> todo{window.Window()->contentItem()};
        while (!todo.isEmpty()) {
            QQuickItem* item = todo.takeLast();
            todo.append(item->childItems());
            for (const QMetaObject* meta = item->metaObject(); meta != nullptr;
                 meta = meta->superClass()) {
                if (QByteArray(meta->className()).startsWith("SettingsRow")) {
                    // The rows of the keymap have their own columns (keys and
                    // buttons), tested in their own place.
                    if (item->isVisible() && item->width() > 0 &&
                        item->objectName() != "keymapRow") {
                        rows.append(item);
                    }
                    break;
                }
            }
        }
        return rows;
    }

    // The left and the right edge of what the eye takes for the control of a
    // row: the track of a switch and the box of a check box, not the item with
    // its padding; the item for the rest.
    static std::optional<std::pair<qreal, qreal>> ControlEdges(
        const QQuickItem* row) {
        const auto* area = row->property("controlArea").value<QQuickItem*>();
        std::optional<std::pair<qreal, qreal>> edges;
        for (const QQuickItem* control : area->childItems()) {
            if (!control->isVisible() || control->width() <= 0) {
                continue;
            }
            const auto* mark =
                control->property("text").toString().isEmpty()
                    ? control->property("indicator").value<QQuickItem*>()
                    : nullptr;
            const QQuickItem* shown = mark != nullptr ? mark : control;
            const qreal left = shown->mapToScene(QPointF(0, 0)).x();
            const qreal right = left + shown->width();
            edges = edges ? std::pair{std::min(edges->first, left),
                                      std::max(edges->second, right)}
                          : std::pair{left, right};
        }
        return edges;
    }

    // At the default width the control of every row stands right of the text
    // of its row (a long help wraps, the control does not drop under it), and
    // the controls of the page end on one line.
    void TheControlsStandRightOfTheTextOnEveryPage() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddBuiltIn(*Daemon_, "notifications"));
        QVERIFY(AddBuiltIn(*Daemon_, "keepawake"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        QCOMPARE(window->Window()->width(), 800);
        QTRY_VERIFY_WITH_TIMEOUT(
            CategoryTitles(*window).contains("Notifications") &&
                CategoryTitles(*window).contains("Keep awake"),
            TIMEOUT_MS);
        for (const QString& key :
             {"appearance", "keys", "updates", "plugin:notifications",
              "plugin:keepawake"}) {
            Choose(*window, key);
            QTRY_VERIFY_WITH_TIMEOUT(!ShownSettingsRows(*window).isEmpty(),
                                     TIMEOUT_MS);
            // The rows are laid out at the polish of a frame after the page is
            // shown.
            QVERIFY(WaitForFrames(*window));
            std::optional<qreal> lineX;
            int checked = 0;
            for (const QQuickItem* row : ShownSettingsRows(*window)) {
                const auto edges = ControlEdges(row);
                if (!edges) {
                    continue;
                }
                const QString title = row->property("title").toString();
                const auto* titleLabel =
                    row->property("titleLabel").value<QQuickItem*>();
                const auto* helpLabel =
                    row->property("helpLabel").value<QQuickItem*>();
                qreal textRight =
                    titleLabel->mapToScene(QPointF(titleLabel->width(), 0)).x();
                if (helpLabel->isVisible()) {
                    textRight = std::max(
                        textRight,
                        helpLabel->mapToScene(QPointF(helpLabel->width(), 0))
                            .x());
                }
                QVERIFY2(edges->first >= textRight,
                         qPrintable(key + ": " + title +
                                    ": the control is not right of the text"));
                const qreal right = edges->second;
                if (!lineX) {
                    lineX = right;
                }
                QVERIFY2(std::abs(right - *lineX) <= 1,
                         qPrintable(key + ": " + title +
                                    ": the right edge is off the line, " +
                                    QString::number(right) + " against " +
                                    QString::number(*lineX)));
                ++checked;
            }
            QVERIFY2(checked > 0, qPrintable(key));
            if (key != "keys") {
                continue;
            }
            // Every row of the keymap, with keys or without: "Add key" is
            // right of the text, the row is not narrow.
            int keyRows = 0;
            for (const QQuickItem* row : window->FindAll("keymapRow")) {
                if (!row->isVisible() || row->width() <= 0) {
                    continue;
                }
                const QString title = row->property("title").toString();
                const auto* add = row->findChild<QQuickItem*>("addKeyButton");
                QVERIFY2(add != nullptr, qPrintable(title));
                const auto* titleLabel =
                    row->property("titleLabel").value<QQuickItem*>();
                const auto* helpLabel =
                    row->property("helpLabel").value<QQuickItem*>();
                qreal textRight =
                    titleLabel->mapToScene(QPointF(titleLabel->width(), 0)).x();
                if (helpLabel->isVisible()) {
                    textRight = std::max(
                        textRight,
                        helpLabel->mapToScene(QPointF(helpLabel->width(), 0))
                            .x());
                }
                QVERIFY2(add->mapToScene(QPointF(0, 0)).x() >= textRight,
                         qPrintable("keys: " + title +
                                    ": the control is not right of the text"));
                ++keyRows;
            }
            QVERIFY2(keyRows > 0, "keys: no rows");
        }
        // At the least width of the window no control is cut off at the right
        // of its card (the group asks for the width of its widest row).
        ResizeWindow(*window, QSize(MinimumWidth(*window), 900));
        for (const QString& key : {"appearance", "updates"}) {
            Choose(*window, key);
            QTRY_VERIFY_WITH_TIMEOUT(!ShownSettingsRows(*window).isEmpty(),
                                     TIMEOUT_MS);
            QVERIFY(WaitForFrames(*window));
            for (const QQuickItem* row : ShownSettingsRows(*window)) {
                const auto edges = ControlEdges(row);
                // The card of the group, which the row may not outgrow.
                const QQuickItem* card = row->parentItem();
                QVERIFY2(
                    !edges ||
                        edges->second <=
                            card->mapToScene(QPointF(card->width(), 0)).x(),
                    qPrintable(key + ": " + row->property("title").toString() +
                               ": the control is cut off"));
            }
        }
        // One card has one form: where a row goes narrow, all rows of its
        // group do, at the least width and at some widths between.
        for (const int width : {MinimumWidth(*window), 640}) {
            ResizeWindow(*window, QSize(width, 900));
            for (const QString& key :
                 {"appearance", "keys", "updates", "plugin:notifications",
                  "plugin:keepawake"}) {
                Choose(*window, key);
                QTRY_VERIFY_WITH_TIMEOUT(!ShownSettingsRows(*window).isEmpty(),
                                         TIMEOUT_MS);
                QVERIFY(WaitForFrames(*window));
                QHash<const QQuickItem*, QList<const QQuickItem*>> groups;
                for (const QQuickItem* row : ShownSettingsRows(*window)) {
                    groups[row->parentItem()].append(row);
                }
                for (const auto& rows : groups) {
                    for (const QQuickItem* row : rows) {
                        QVERIFY2(
                            row->property("narrow").toBool() ==
                                rows.first()->property("narrow").toBool(),
                            qPrintable(
                                QString("%1 at %2: \"%3\" and "
                                        "\"%4\" are in different "
                                        "forms")
                                    .arg(key)
                                    .arg(width)
                                    .arg(rows.first()
                                             ->property("title")
                                             .toString(),
                                         row->property("title").toString())));
                    }
                }
            }
        }
    }

    void ThePagesAreDrawnForAPerson() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(StartWithTheDrawnPlugins());
        auto window = OpenWindow();
        QVERIFY(window);
        DrawPages(*window, "");
        QVERIFY(!QTest::currentTestFailed());
        // The narrowest window the pages allow.
        DrawPages(*window, "narrow-", true);
    }

    // The same pages in the dark theme.
    void ThePagesAreDrawnInTheDarkTheme() {
        const QString themeFile = WriteDarkTheme();
        QVERIFY(!themeFile.isEmpty());
        testing::ScopedEnv theme("ROOST_TEST_THEME_FILE", themeFile.toUtf8());
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"theme": "test"})"));
        QVERIFY(StartWithTheDrawnPlugins());
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Singleton->theme()->property("canvas").value<QColor>(),
            QColor("#11161c"), TIMEOUT_MS);
        DrawPages(*window, "dark-");
        QVERIFY(!QTest::currentTestFailed());
        DrawPages(*window, "dark-narrow-", true);
    }

    // The text of the window that is cut: a Text that elides what it shows, or
    // a text field whose text is wider than the room inside its paddings (it
    // scrolls, so an end of the text is out of sight).
    static QStringList CutTexts(const SettingsWindow& window) {
        QStringList cut;
        QList<QQuickItem*> todo{window.Window()->contentItem()};
        while (!todo.isEmpty()) {
            const QQuickItem* item = todo.takeLast();
            todo.append(item->childItems());
            if (item->isVisible() && item->width() > 0 &&
                item->metaObject()->indexOfProperty("truncated") >= 0 &&
                item->property("truncated").toBool()) {
                cut.append(item->objectName() + ": " +
                           item->property("text").toString());
            }
            if (item->isVisible() && item->width() > 0 &&
                item->metaObject()->indexOfProperty("echoMode") >= 0 &&
                item->property("contentWidth").toReal() >
                    item->width() - item->property("leftPadding").toReal() -
                        item->property("rightPadding").toReal() + 0.5) {
                cut.append(item->objectName() + ": " +
                           item->property("text").toString() +
                           " (wider than its field)");
            }
        }
        return cut;
    }

    // The window at a size of the font of the interface, with the pages of
    // the drawn plugins, at the default size of the window.
    std::unique_ptr<SettingsWindow> OpenWindowAtFont(int size) {
        if (!Daemon_->Stop() ||
            !WriteFile(Daemon_->ConfigPath() + "/settings.json",
                       QByteArray(R"({"uiFontSize": )") +
                           QByteArray::number(size) + "}") ||
            !StartWithTheDrawnPlugins()) {
            return nullptr;
        }
        auto window = OpenWindow(false);
        if (window && OpenAt(*window, QVariant())) {
            return window;
        }
        return nullptr;
    }

    // At uiFontSize 26, twice the usual, no page of the window cuts its text
    // (a name in the list of the categories, a control that shows a family or
    // a size), no control leaves its card, and at the least width of the page
    // no card is wider than the page. The problems of all pages are gathered
    // and told at the end.
    void NoTextIsCutAtAGreatFontOfTheInterface() {
        auto window = OpenWindowAtFont(26);
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            CategoryTitles(*window).contains("Keep awake") &&
                CategoryTitles(*window).contains("Notifications"),
            TIMEOUT_MS);
        QStringList problems;
        const auto show = [&](const QString& key, const QString& probe,
                              const QString& step) {
            Choose(*window, key);
            QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, probe), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(window->Find(probe)->width() > 0,
                                     TIMEOUT_MS);
            if (step == "chat") {
                QTRY_VERIFY_WITH_TIMEOUT(!AdapterText(*window).isEmpty(),
                                         TIMEOUT_MS);
            }
            QVERIFY(WaitForFrames(*window));
        };
        // At the least width of the page the card is in the scroll area, not
        // under its edge or the window's.
        for (const auto& [key, probe, step] : DrawnPages()) {
            show(key, probe, step);
            ResizeWindow(*window, QSize(MinimumWidth(*window), 900));
            QVERIFY(WaitForFrames(*window));
            const QQuickItem* scroll = window->Find("settingsScroll");
            const qreal viewRight =
                scroll->mapToScene(QPointF(scroll->width(), 0)).x();
            for (const QQuickItem* row : ShownSettingsRows(*window)) {
                const QQuickItem* card = row->parentItem();
                if (card->mapToScene(QPointF(card->width(), 0)).x() >
                    viewRight + 0.5) {
                    problems.append(key + ": \"" +
                                    row->property("title").toString() +
                                    "\": the card is wider than the page");
                }
            }
        }
        // At the default size of the window nothing is cut.
        ResizeWindow(*window, QSize(800, 720));
        for (const auto& [key, probe, step] : DrawnPages()) {
            show(key, probe, step);
            QVERIFY(testing::SaveSnapshot(window->Window(), "font26-" + step));
            if (!QTest::qWaitFor([&] { return CutTexts(*window).isEmpty(); },
                                 TIMEOUT_MS)) {
                problems.append(key + ": cut: " + CutTexts(*window).join("; "));
            }
            for (const QQuickItem* row : ShownSettingsRows(*window)) {
                const auto edges = ControlEdges(row);
                const QQuickItem* card = row->parentItem();
                if (edges &&
                    edges->second >
                        card->mapToScene(QPointF(card->width(), 0)).x()) {
                    problems.append(key + ": \"" +
                                    row->property("title").toString() +
                                    "\": the control is outside its card");
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join("\n")));
    }

    // At the default font and the least size of the window no page cuts a
    // text (the arrow slot of a box is not taken from the text twice).
    void NoTextIsCutAtTheDefaultFontInTheNarrowestWindow() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(StartWithTheDrawnPlugins());
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            CategoryTitles(*window).contains("Keep awake") &&
                CategoryTitles(*window).contains("Notifications"),
            TIMEOUT_MS);
        QStringList problems;
        for (const auto& [key, probe, step] : DrawnPages()) {
            Choose(*window, key);
            QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, probe), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(window->Find(probe)->width() > 0,
                                     TIMEOUT_MS);
            if (step == "chat") {
                QTRY_VERIFY_WITH_TIMEOUT(!AdapterText(*window).isEmpty(),
                                         TIMEOUT_MS);
            }
            ResizeWindow(*window, QSize(MinimumWidth(*window), 900));
            QVERIFY(WaitForFrames(*window));
            // The editable box of the terminal family scrolls a name longer
            // than the least width of the box, as on trunk before this change:
            // not a subject of this test.
            const auto cut = [&] {
                QStringList texts = CutTexts(*window);
                texts.removeIf([](const QString& text) {
                    return text.startsWith(": System monospace");
                });
                return texts;
            };
            if (!QTest::qWaitFor([&] { return cut().isEmpty(); }, TIMEOUT_MS)) {
                problems.append(key + ": cut: " + cut().join("; "));
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join("\n")));
    }

    // The window at a great font: the list of the categories keeps every
    // name whole on every page (a name with the mark "experimental" is the
    // widest row, and the layout rounds each of its texts up).
    void TheCategoriesAreWholeAtAGreatFont() {
        auto window = OpenWindowAtFont(30);
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            CategoryTitles(*window).contains("Keep awake") &&
                CategoryTitles(*window).contains("Notifications"),
            TIMEOUT_MS);
        QVERIFY(WaitForFrames(*window));
        QVERIFY(testing::SaveSnapshot(window->Window(), "font30"));
        for (QQuickItem* row : window->FindAll("categoryItem")) {
            QQuickItem* title = FindItem(row, "categoryTitle");
            QTRY_VERIFY2_WITH_TIMEOUT(
                !title->property("truncated").toBool(),
                qPrintable(row->property("text").toString()), TIMEOUT_MS);
        }
    }

    void TheSectionOfThePluginIsShown() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugin:" + FIXTURE);
        QVERIFY(window->Window()->isVisible());
        QTRY_COMPARE(window->FindAll("pluginSettings").size(), 1);
        QQuickItem* section = window->FindAll("pluginSettings").first();
        QCOMPARE(section->property("pluginId").toString(), FIXTURE);
        QQuickItem* field = window->Find("fixtureField");
        QVERIFY(field != nullptr);
        QVERIFY(field->isVisible());
        // The page is in the section, and the section is as tall as the page.
        QVERIFY(field->parentItem()->parentItem() != nullptr);
        QVERIFY(section->height() > field->height());
        QCOMPARE(window->Pages->PluginIds(), QStringList{FIXTURE});
    }

    // The list of a combo box has a row with the name of each entry: the
    // theme combo takes plain strings, which have no role to read.
    void TheListOfThemesShowsTheirNames() {
        auto window = OpenWindow();
        QVERIFY(window);
        // One theme is no choice: the row is hidden (see the next test).
        QVERIFY(window->Object->setProperty("themeIds",
                                            QStringList{"default", "night"}));
        QQuickItem* box = window->Find("themeBox");
        QVERIFY(box != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(box->width() > 0 && box->height() > 0,
                                 TIMEOUT_MS);
        // The box is below the fold: the keyboard brings it into view.
        box->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(
            box->mapToScene(QPointF(0, box->height())).y() <=
                window->Window()->height(),
            TIMEOUT_MS);
        QCOMPARE(testing::OpenedRowTexts(window->Window(), box, 2, TIMEOUT_MS),
                 (QStringList{"default", "night"}));
        QVERIFY(testing::SaveSnapshot(window->Window(), "theme-list"));
    }

    // The theme box offers one value, "default": the row is hidden while there
    // is one theme, and shows with a second.
    void TheThemeRowIsHiddenWhileThereIsOneTheme() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(OnForm(*window, "appearancePage"), TIMEOUT_MS);
        QQuickItem* row = window->Find("themeRow");
        QVERIFY(row != nullptr);
        QVERIFY(!row->isVisible());
        QVERIFY(window->Object->setProperty("themeIds",
                                            QStringList{"default", "night"}));
        QTRY_VERIFY_WITH_TIMEOUT(row->isVisible(), TIMEOUT_MS);
    }

    // The ring of the focus is drawn 4 px outside of a control; the scroll
    // area of the window must not cut it, at the first control and at the
    // last one of the form. The pictures are for a person to look at.
    void TheRingOfTheFirstAndTheLastControlIsNotCut() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* scroll = window->Find("settingsScroll");
        QVERIFY(scroll != nullptr);
        // Low enough for the form to scroll, as on a small screen.
        window->Window()->setHeight(300);
        QTRY_VERIFY_WITH_TIMEOUT(scroll->height() < 260, TIMEOUT_MS);
        const auto ringIsInside = [&](QQuickItem* control) {
            constexpr qreal ring = 4;
            const QRectF outer =
                control
                    ->mapRectToScene(
                        QRectF(0, 0, control->width(), control->height()))
                    .adjusted(-ring, -ring, ring, ring);
            const QRectF view = scroll->mapRectToScene(
                QRectF(0, 0, scroll->width(), scroll->height()));
            return view.contains(outer);
        };

        QQuickItem* first = window->Find("terminalFamilyBox");
        QVERIFY(first != nullptr);
        first->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(first->property("visualFocus").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ringIsInside(first), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "ring-top"));

        // The last control of the page, scrolled into view to the very end.
        QQuickItem* last = window->Find("focusSwatch9");
        QVERIFY(last != nullptr);
        auto* flickable = scroll->property("contentItem").value<QQuickItem*>();
        QVERIFY(flickable != nullptr);
        QVERIFY(flickable->setProperty(
            "contentY",
            qMax(0.0, flickable->property("contentHeight").toReal() -
                          flickable->height())));
        last->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(last->property("visualFocus").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ringIsInside(last), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "ring-bottom"));
    }

    // The form scrolls: a control below the visible part is reached with the
    // keyboard, which brings it into view with its ring, and then with the
    // mouse.
    void AControlBelowTheVisiblePartIsReached() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* scroll = window->Find("settingsScroll");
        // The last swatch of the focus ring colour: the last control of the
        // Appearance page.
        QQuickItem* check = window->Find("focusSwatch9");
        QVERIFY(scroll != nullptr && check != nullptr);
        window->Window()->setHeight(300);
        QTRY_VERIFY_WITH_TIMEOUT(scroll->height() < 260, TIMEOUT_MS);
        const auto view = [&] {
            return scroll->mapRectToScene(
                QRectF(0, 0, scroll->width(), scroll->height()));
        };
        const auto outer = [&] {
            constexpr qreal ring = 4;
            return check
                ->mapRectToScene(QRectF(0, 0, check->width(), check->height()))
                .adjusted(-ring, -ring, ring, ring);
        };
        // Below the visible part to begin with.
        QVERIFY(!view().contains(outer()));

        check->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(view().contains(outer()), TIMEOUT_MS);
        Click(*window, check);
        QTRY_VERIFY(Document("settings")
                        .value("focusColor")
                        .toObject()
                        .contains("custom"));
    }

    void APluginWithoutAPageHasNoSection() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddPlugin(*Daemon_, "plain", QString(), {}));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugin:" + FIXTURE);
        QTRY_COMPARE(window->FindAll("pluginSettings").size(), 1);
        QCOMPARE(window->Pages->PluginIds(), QStringList{FIXTURE});
        QVERIFY(window->Loader->Problems().isEmpty());
    }

    void ABrokenPageIsAProblemAndHasNoSection() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddPlugin(*Daemon_, "broken", "qml/Settings.qml",
                          {{"qml/Settings.qml", BROKEN_PAGE}}));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugin:" + FIXTURE);
        QTRY_COMPARE(window->FindAll("pluginSettings").size(), 1);
        QCOMPARE(window->Pages->PluginIds(), QStringList{FIXTURE});
        const auto problems = window->Loader->Problems();
        QCOMPARE(problems.size(), 1);
        QCOMPARE(problems.first().Plugin, QStringLiteral("broken"));
        QCOMPARE(problems.first().Panel, QStringLiteral("(settings)"));
    }

    // The root of a page is no Item: CreateSettingsPage fails and disables the
    // page. That is one problem, no section, and no endless refresh: the
    // signal of the loader is counted, and the pages are cut off from it when
    // it comes too often, so that a loop is a failure and not a hang.
    void APageThatIsNoItemIsOneProblemAndNoLoop() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddPlugin(*Daemon_, "noitem", "qml/Settings.qml",
                          {{"qml/Settings.qml", NOT_AN_ITEM_PAGE}}));
        QVERIFY(StartDaemon());
        auto window = OpenWindow(false);
        QVERIFY(window);
        int changes = 0;
        connect(window->Loader.get(), &PluginLoader::SettingsPagesChanged, this,
                [&] {
                    if (++changes == 20) {
                        disconnect(window->Loader.get(),
                                   &PluginLoader::SettingsPagesChanged,
                                   window->Pages.get(), nullptr);
                    }
                });
        QVERIFY(OpenAt(*window, QVariant()));
        Choose(*window, "plugin:" + FIXTURE);
        QTRY_COMPARE(window->FindAll("pluginSettings").size(), 1);
        QVERIFY2(changes < 20, "the pages are refreshed again and again");
        QCOMPARE(window->Pages->PluginIds(), QStringList{FIXTURE});
        auto problems = window->Loader->Problems();
        QCOMPARE(problems.size(), 1);
        QCOMPARE(problems.first().Plugin, QStringLiteral("noitem"));
        QCOMPARE(problems.first().Panel, QStringLiteral("(settings)"));

        // Loaded again, the page fails again: still one problem, no section.
        changes = 0;
        window->Loader->Reload("noitem");
        QVERIFY2(changes < 20, "the pages are refreshed again and again");
        problems = window->Loader->Problems();
        QCOMPARE(problems.size(), 1);
        QCOMPARE(problems.first().Plugin, QStringLiteral("noitem"));
        QCOMPARE(window->Pages->PluginIds(), QStringList{FIXTURE});
        QCOMPARE(window->FindAll("pluginSettings").size(), 1);
    }

    // A page runs the code of its plugin when it is made, so no page is made
    // before the window is shown, also not when a plugin is loaded again.
    void NoPageIsMadeBeforeTheWindowIsShown() {
        auto window = OpenWindow(false);
        QVERIFY(window);
        QVERIFY(!window->Window()->isVisible());
        QCOMPARE(window->Pages->PluginIds(), QStringList());
        QVERIFY(window->Find("fixtureField") == nullptr);
        window->Loader->Reload(FIXTURE);
        QCOMPARE(window->Pages->PluginIds(), QStringList());
        QVERIFY(window->Find("fixtureField") == nullptr);

        QVERIFY(OpenAt(*window, QVariant()));
        QCOMPARE(window->Pages->PluginIds(), QStringList{FIXTURE});
        QTRY_VERIFY(window->Find("fixtureField") != nullptr);
    }

    // An edit of the page is in the document of the plugin under `settings`,
    // and outlives the window and roostd.
    void AnEditOfThePageSurvivesTheWindowAndRoostd() {
        {
            auto window = OpenWindow();
            QVERIFY(window);
            Choose(*window, "plugin:" + FIXTURE);
            QTRY_VERIFY(window->Find("fixtureField") != nullptr);
            QVERIFY(window->Edit("fixtureField", "kept"));
            QTRY_COMPARE(Document(FIXTURE).value("settings").toObject(),
                         (QJsonObject{{"note", "kept"}}));
        }
        // A new window: a new engine, the same roostd.
        {
            auto window = OpenWindow();
            QVERIFY(window);
            QTRY_VERIFY(window->Find("fixtureField") != nullptr);
            QTRY_COMPARE(window->Find("fixtureField")->property("text"),
                         QVariant("kept"));
        }
        // A new roostd on the same directories.
        QVERIFY(Daemon_->Stop());
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY(window->Find("fixtureField") != nullptr);
        QTRY_COMPARE(window->Find("fixtureField")->property("text"),
                     QVariant("kept"));
    }

    // Reload (the developer mode) destroys the page with the plugin's
    // instances and makes a new one, which reads its values again.
    void APageIsMadeAgainWhenThePluginIsReloaded() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugin:" + FIXTURE);
        QTRY_VERIFY(window->Find("fixtureField") != nullptr);
        QVERIFY(window->Edit("fixtureField", "before"));
        QTRY_COMPARE(Document(FIXTURE).value("settings").toObject(),
                     (QJsonObject{{"note", "before"}}));
        QPointer<QQuickItem> old = window->Find("fixtureField");
        // The window has heard of the write: a new page reads it from there.
        QTRY_COMPARE(NoteSeenBy(*window), QStringLiteral("before"));

        window->Loader->Reload(FIXTURE);
        QTRY_VERIFY(old.isNull());
        QTRY_COMPARE(window->FindAll("pluginSettings").size(), 1);
        QTRY_VERIFY(window->Find("fixtureField") != nullptr);
        QTRY_COMPARE(window->Find("fixtureField")->property("text"),
                     QVariant("before"));
    }

    // The general section is the document `settings`; another window hears
    // the change.
    void AnEditOfTheGeneralSectionIsSeenByAnotherApi() {
        auto window = OpenWindow();
        QVERIFY(window);
        api::Api other;
        QSignalSpy connected(&other, &api::Api::Connected);
        other.Connect(Daemon_->SocketPath());
        QVERIFY(connected.wait(TIMEOUT_MS) || !connected.isEmpty());
        // Changes are heard for the documents that have been read.
        const QFuture<rpc::Result> read = other.Store().Get("settings");
        QVERIFY(WaitFor(read));
        QSignalSpy changed(&other.Store(), &api::StoreService::Changed);

        QVERIFY(window->Edit("uiSizeField", "14"));
        QTRY_VERIFY(!changed.isEmpty());
        QCOMPARE(changed.first().at(0).toString(), QStringLiteral("settings"));
        QCOMPARE(changed.first().at(1).toJsonObject().value("uiFontSize"),
                 QJsonValue(14));
        QCOMPARE(Document("settings"), (QJsonObject{{"uiFontSize", 14}}));
    }

    // Two windows edit different keys before either sees the other's: both
    // stay, also inside one nested object.
    void EditsOfDifferentKeysFromTwoWindowsAreBothKept() {
        auto first = OpenWindow();
        auto second = OpenWindow();
        QVERIFY(first);
        QVERIFY(second);
        QVERIFY(first->Edit("uiSizeField", "14"));
        QVERIFY(first->TypeFamily("Courier"));
        QVERIFY(second->Edit("terminalSizeField", "15"));
        QTRY_COMPARE(
            Document("settings"),
            (QJsonObject{{"uiFontSize", 14},
                         {"terminalFont",
                          QJsonObject{{"family", "Courier"}, {"size", 15}}}}));
        // Each window shows what the other wrote.
        QTRY_COMPARE(first->Find("terminalSizeField")->property("text"),
                     QVariant("15"));
        QTRY_COMPARE(second->Find("uiSizeField")->property("text"),
                     QVariant("14"));
    }

    // The text of the family box has the keyboard and nothing is typed while
    // another window writes a family: leaving the box writes nothing back, and
    // the box shows the new family.
    void LeavingAnUntouchedFamilyTextKeepsAChangeFromElsewhere() {
        auto first = OpenWindow();
        auto second = OpenWindow();
        QVERIFY(first);
        QVERIFY(second);
        QQuickItem* box = first->Find("terminalFamilyBox");
        QVERIFY(box != nullptr);
        auto* input = box->property("contentItem").value<QQuickItem*>();
        QVERIFY(input != nullptr);
        // The second window was opened last and has the keyboard.
        box->window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(box->window()));
        input->forceActiveFocus();
        QTRY_VERIFY(input->hasActiveFocus());
        QVERIFY(second->TypeFamily("Courier"));
        QTRY_COMPARE(Document("settings").value("terminalFont").toObject(),
                     (QJsonObject{{"family", "Courier"}}));
        QTRY_COMPARE(
            first->Document().value("terminalFont").toObject().value("family"),
            QJsonValue("Courier"));
        QVERIFY(input->hasActiveFocus());
        QVERIFY(QMetaObject::invokeMethod(input, "editingFinished"));
        // A later write of the first window is the barrier: a write of the
        // family back would come before it.
        QVERIFY(first->Edit("uiSizeField", "14"));
        QTRY_COMPARE(Document("settings").value("uiFontSize"), QJsonValue(14));
        QCOMPARE(Document("settings").value("terminalFont").toObject(),
                 (QJsonObject{{"family", "Courier"}}));
        QTRY_VERIFY(box->property("currentText")
                        .toString()
                        .startsWith(QStringLiteral("Courier")));
    }

    // An empty field is the default: the key goes, the others stay.
    void AnEmptyFieldRemovesItsKey() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(window->Edit("uiSizeField", "14"));
        QVERIFY(window->Edit("terminalSizeField", "15"));
        QTRY_COMPARE(Document("settings").value("uiFontSize"), QJsonValue(14));
        // The window has heard of it: an edit is the difference from that.
        QTRY_COMPARE(window->Document().value("uiFontSize"), QJsonValue(14));
        QVERIFY(window->Edit("uiSizeField", ""));
        QTRY_VERIFY(!Document("settings").contains("uiFontSize"));
        QCOMPARE(Document("settings").value("terminalFont").toObject(),
                 (QJsonObject{{"size", 15}}));
    }

    // The last key of the terminal font that goes takes the object with it.
    void TheLastKeyOfTheTerminalFontTakesTheObjectWithIt() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(window->Edit("terminalSizeField", "15"));
        QVERIFY(window->TypeFamily("Courier"));
        QTRY_COMPARE(Document("settings").value("terminalFont").toObject(),
                     (QJsonObject{{"family", "Courier"}, {"size", 15}}));
        QTRY_COMPARE(window->Document().value("terminalFont").toObject().size(),
                     2);
        QVERIFY(window->Edit("terminalSizeField", ""));
        QTRY_COMPARE(Document("settings").value("terminalFont").toObject(),
                     (QJsonObject{{"family", "Courier"}}));
        QTRY_COMPARE(window->Document().value("terminalFont").toObject().size(),
                     1);
        QVERIFY(window->TypeFamily(""));
        QTRY_VERIFY(!Document("settings").contains("terminalFont"));
    }

    // A write that fails leaves no wrong value in the field, and the reason
    // stays on the screen.
    void AFailedWriteReturnsTheFieldAndShowsTheError() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(window->Edit("uiSizeField", "14"));
        QTRY_COMPARE(window->Document().value("uiFontSize"), QJsonValue(14));
        QVERIFY(Daemon_->Stop());
        QTRY_VERIFY(!window->Singleton->connected());

        QVERIFY(window->Edit("uiSizeField", "20"));
        QTRY_COMPARE(window->Find("uiSizeField")->property("text"),
                     QVariant("14"));
        QTRY_VERIFY(!window->Object->property("error").toString().isEmpty());
        QQuickItem* label = window->Find("settingsError");
        QVERIFY(label != nullptr);
        QVERIFY(label->isVisible());
        QVERIFY(label->property("text").toString().contains(
            window->Object->property("error").toString()));
    }

    // The helper's own order, made fixed: the switch has the keyboard already
    // (a move of the focus to it reveals nothing) and the form is scrolled
    // away from it. The click still reaches it.
    void AClickReachesAControlThatHasTheFocusAndIsOutOfView() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "updates");
        QQuickItem* check = window->Find("updatesCheckSwitch");
        QVERIFY(check != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(check->width() > 0, TIMEOUT_MS);
        ResizeWindow(*window,
                     QSize(MinimumWidth(*window), MinimumHeight(*window)));
        check->forceActiveFocus(Qt::TabFocusReason);
        QQuickItem* flick = window->Find("settingsScroll")
                                ->property("contentItem")
                                .value<QQuickItem*>();
        QTRY_VERIFY_WITH_TIMEOUT(
            flick->property("contentHeight").toDouble() > flick->height() + 20,
            TIMEOUT_MS);
        flick->setProperty(
            "contentY",
            flick->property("contentHeight").toDouble() - flick->height());
        Click(*window, check);
        QTRY_VERIFY_WITH_TIMEOUT(!check->property("checked").toBool(),
                                 TIMEOUT_MS);
    }

    // The switch of the update check is one key of one patch, as the fields
    // are; the other keys stay.
    void TheUpdateSwitchWritesItsKey() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "updates");
        QQuickItem* check = window->Find("updatesCheckSwitch");
        QVERIFY(check != nullptr);
        // No key is the default: on.
        QVERIFY(check->property("checked").toBool());
        QVERIFY(window->Edit("uiSizeField", "14"));
        QTRY_COMPARE(window->Document().value("uiFontSize"), QJsonValue(14));

        Click(*window, check);
        QTRY_COMPARE(Document("settings"),
                     (QJsonObject{{"uiFontSize", 14},
                                  {"updates", QJsonObject{{"check", false}}}}));
        QTRY_VERIFY(!check->property("checked").toBool());
        // Another window hears it, and shows it.
        auto other = OpenWindow();
        QVERIFY(other);
        QTRY_VERIFY(
            !other->Find("updatesCheckSwitch")->property("checked").toBool());

        Click(*window, check);
        QTRY_COMPARE(Document("settings").value("updates"),
                     QJsonValue(QJsonObject{{"check", true}}));
        QTRY_VERIFY(check->property("checked").toBool());
        QTRY_VERIFY(
            other->Find("updatesCheckSwitch")->property("checked").toBool());
        QCOMPARE(Document("settings").value("uiFontSize"), QJsonValue(14));
    }

    // CI publishes the beta package for macOS arm64 only: where there is none,
    // the switch is not shown (the key is still read).
    void TheBetaSwitchIsHiddenWhereThereIsNoBetaPackage() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "updates");
        QQuickItem* beta = window->Find("updatesBetaSwitch");
        QVERIFY(beta != nullptr);
        window->Singleton->updates()->setBetaAvailable(true);
        QTRY_VERIFY_WITH_TIMEOUT(beta->isVisible(), TIMEOUT_MS);
        window->Singleton->updates()->setBetaAvailable(false);
        QTRY_VERIFY_WITH_TIMEOUT(!beta->isVisible(), TIMEOUT_MS);
        QVERIFY(!window->Find("updatesBetaRow")->isVisible());
    }

    // The switch is a track and a knob in the tokens: `primary` and the knob
    // at the right when on, `textMuted` and the knob at the left when off.
    // Derived, no mockup (design.md §18).
    // The switch of the beta builds is the same kind of control: off unless the
    // key is true, one key of one patch beside the others. It is shown on macOS
    // only (Linux has no betas), where the other keys stay as they were.
    void TheBetaSwitchWritesItsKey() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "updates");
        QQuickItem* beta = window->Find("updatesBetaSwitch");
        QVERIFY(beta != nullptr);
#ifdef Q_OS_MACOS
        QVERIFY(beta->isVisible());
#else
        QVERIFY(!beta->isVisible());
        return;
#endif
        // No key is the default: off.
        QVERIFY(!beta->property("checked").toBool());
        QVERIFY(window->Edit("uiSizeField", "14"));
        QTRY_COMPARE(window->Document().value("uiFontSize"), QJsonValue(14));
        Click(*window, window->Find("updatesCheckSwitch"));
        QTRY_COMPARE(Document("settings").value("updates"),
                     QJsonValue(QJsonObject{{"check", false}}));

        Click(*window, beta);
        QTRY_COMPARE(Document("settings"),
                     (QJsonObject{{"uiFontSize", 14},
                                  {"updates", QJsonObject{{"check", false},
                                                          {"beta", true}}}}));
        QTRY_VERIFY(beta->property("checked").toBool());
        QVERIFY(testing::SaveSnapshot(window->Window(), "updates-beta-on"));
        // Another window hears it, and shows it.
        auto other = OpenWindow();
        QVERIFY(other);
        QTRY_VERIFY(
            other->Find("updatesBetaSwitch")->property("checked").toBool());

        Click(*window, beta);
        QTRY_COMPARE(
            Document("settings").value("updates"),
            QJsonValue(QJsonObject{{"check", false}, {"beta", false}}));
        QTRY_VERIFY(!beta->property("checked").toBool());
        QTRY_VERIFY(
            !other->Find("updatesBetaSwitch")->property("checked").toBool());
        QCOMPARE(Document("settings").value("uiFontSize"), QJsonValue(14));
    }

    void TheBetaSwitchShowsTheStoredKey() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"updates": {"beta": true}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "updates");
        QQuickItem* beta = window->Find("updatesBetaSwitch");
        QVERIFY(beta != nullptr);
        // The key is read whether the switch is shown or not.
        QTRY_VERIFY(beta->property("checked").toBool());
    }

    // A write that fails returns the beta switch to the stored value.
    void AFailedWriteReturnsTheBetaSwitch() {
#ifndef Q_OS_MACOS
        QSKIP("the switch is shown on macOS only");
#endif
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "updates");
        QQuickItem* beta = window->Find("updatesBetaSwitch");
        QVERIFY(beta != nullptr);
        QVERIFY(window->Edit("uiSizeField", "14"));
        QTRY_COMPARE(window->Document().value("uiFontSize"), QJsonValue(14));
        QVERIFY(Daemon_->Stop());
        QTRY_VERIFY(!window->Singleton->connected());

        Click(*window, beta);
        QTRY_VERIFY(!window->Object->property("error").toString().isEmpty());
        QTRY_VERIFY(!beta->property("checked").toBool());
        QVERIFY(window->Find("settingsError")->isVisible());
    }

    void TheUpdateSwitchIsDrawnInTheTokens() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "updates");
        QQuickItem* check = window->Find("updatesCheckSwitch");
        QVERIFY(check != nullptr);
        QQuickItem* track = check->findChild<QQuickItem*>("switchTrack");
        QQuickItem* knob = check->findChild<QQuickItem*>("switchKnob");
        QVERIFY(track != nullptr && knob != nullptr);
        const auto color = [](const QQuickItem* item) {
            return item->property("color").value<QColor>();
        };
        const Theme* theme = window->Singleton->theme();
        QTRY_VERIFY_WITH_TIMEOUT(track->width() > 0, TIMEOUT_MS);
        QVERIFY(check->property("checked").toBool());
        QCOMPARE(color(track), theme->primary());
        QCOMPARE(color(knob), theme->surface());
        QCOMPARE(knob->x(), track->width() - knob->width() - 2);
        QVERIFY(testing::SaveSnapshot(window->Window(), "switch-on"));

        Click(*window, check);
        QTRY_VERIFY_WITH_TIMEOUT(!check->property("checked").toBool(),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(color(track), theme->textMuted(), TIMEOUT_MS);
        QCOMPARE(color(knob), theme->surface());
        QTRY_COMPARE_WITH_TIMEOUT(knob->x(), 2.0, TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "switch-off"));
    }

    // The ring of the keyboard focus is around the track, outside with a gap
    // of 2 px, not around the whole control with its padding.
    void TheFocusRingOfTheSwitchIsAroundTheTrack() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "updates");
        QQuickItem* check = window->Find("updatesCheckSwitch");
        QVERIFY(check != nullptr);
        QQuickItem* track = check->findChild<QQuickItem*>("switchTrack");
        QQuickItem* ring = check->findChild<QQuickItem*>("switchRing");
        QVERIFY(check != nullptr && track != nullptr && ring != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(track->width() > 0, TIMEOUT_MS);
        QVERIFY(!ring->isVisible());
        check->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(ring->isVisible(), TIMEOUT_MS);
        const double grow = 2 + window->Singleton->theme()->cursorRingWidth();
        const QRectF expected =
            track->mapRectToScene(QRectF(0, 0, track->width(), track->height()))
                .adjusted(-grow, -grow, grow, grow);
        QCOMPARE(
            ring->mapRectToScene(QRectF(0, 0, ring->width(), ring->height())),
            expected);
        QVERIFY(testing::SaveSnapshot(window->Window(), "switch-focused"));
    }

    void TheUpdateSwitchShowsTheStoredKey() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"updates": {"check": false}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "updates");
        QTRY_VERIFY(
            !window->Find("updatesCheckSwitch")->property("checked").toBool());
    }

    // A write that fails returns the switch to the stored value and shows the
    // reason, as for the fields.
    void AFailedWriteReturnsTheUpdateSwitch() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "updates");
        QQuickItem* check = window->Find("updatesCheckSwitch");
        QVERIFY(check != nullptr);
        QVERIFY(window->Edit("uiSizeField", "14"));
        QTRY_COMPARE(window->Document().value("uiFontSize"), QJsonValue(14));
        QVERIFY(Daemon_->Stop());
        QTRY_VERIFY(!window->Singleton->connected());

        Click(*window, check);
        QTRY_VERIFY(!window->Object->property("error").toString().isEmpty());
        QTRY_VERIFY(check->property("checked").toBool());
        QVERIFY(window->Find("settingsError")->isVisible());
    }

    // The reason of a write that failed is heard when it appears: the keyboard
    // is on the switch, not on the text.
    void TheErrorOfAFailedWriteIsAnnounced() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "updates");
        QQuickItem* check = window->Find("updatesCheckSwitch");
        QVERIFY(check != nullptr);
        QVERIFY(window->Edit("uiSizeField", "14"));
        QTRY_COMPARE(window->Document().value("uiFontSize"), QJsonValue(14));
        QVERIFY(Daemon_->Stop());
        QTRY_VERIFY(!window->Singleton->connected());
        const Announcements announced;

        Click(*window, check);

        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Object->property("error").toString().isEmpty(),
            TIMEOUT_MS);
        // The reason of the write itself: the line may join it with the reason
        // of a read, and each is heard when it comes, not the join.
        const QString text = window->Object->property("error").toString();
        QVERIFY(!text.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(text), TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(text),
                 QAccessible::AnnouncementPoliteness::Assertive);
        QVERIFY(window->Find("settingsError")
                    ->property("text")
                    .toString()
                    .contains(text));
    }

    // The same failure again, with the same words, is heard again; and the
    // reason of a read that is on the line is not said again when a write
    // fails and joins it.
    void ASecondFailedWriteWithTheSameWordsIsAnnouncedAgain() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "updates");
        QQuickItem* check = window->Find("updatesCheckSwitch");
        QVERIFY(check != nullptr);
        QVERIFY(window->Edit("uiSizeField", "14"));
        QTRY_COMPARE(window->Document().value("uiFontSize"), QJsonValue(14));
        const Announcements announced;
        QVERIFY(Daemon_->Stop());
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Object->property("readError").toString().isEmpty(),
            TIMEOUT_MS);
        const QString readError =
            window->Object->property("readError").toString();
        QTRY_COMPARE_WITH_TIMEOUT(announced.CountOf(readError), 1, TIMEOUT_MS);

        Click(*window, check);
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Object->property("error").toString().isEmpty(),
            TIMEOUT_MS);
        const QString error = window->Object->property("error").toString();
        QTRY_COMPARE_WITH_TIMEOUT(announced.CountOf(error), 1, TIMEOUT_MS);
        // The reason of the read was not said again for the write.
        QCOMPARE(announced.CountOf(readError), 1);

        Click(*window, check);
        QTRY_COMPARE_WITH_TIMEOUT(announced.CountOf(error), 2, TIMEOUT_MS);
        QCOMPARE(window->Object->property("error").toString(), error);
        QCOMPARE(announced.CountOf(readError), 1);
    }

    // Opened while roostd is down: the window says why it is empty, and shows
    // the stored values when it is up and connected.
    void AWindowOpenedBeforeRoostdIsUpReadsWhenItConnects() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(
            WriteFile(Daemon_->ConfigPath() + "/settings.json",
                      R"({"uiFontSize": 14, "terminalFont": {"size": 15}})"));
        auto window = OpenWindow(true, false);
        QVERIFY(window);
        QTRY_VERIFY(window->Find("settingsError")->isVisible());
        QCOMPARE(window->Find("uiSizeField")->property("text"), QVariant(""));

        QVERIFY(StartDaemon());
        QTRY_COMPARE(window->Find("uiSizeField")->property("text"),
                     QVariant("14"));
        QCOMPARE(window->Find("terminalSizeField")->property("text"),
                 QVariant("15"));
        QTRY_VERIFY(!window->Find("settingsError")->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(window->FindAll("keymapRow").size(), 2,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(window->FindAll("keymapKey").size(), 3,
                                  TIMEOUT_MS);
    }

    // Text that is no number is no edit: the field goes back to the value.
    void ATextThatIsNoNumberIsNotWritten() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(window->Edit("uiSizeField", "14"));
        QTRY_COMPARE(Document("settings").value("uiFontSize"), QJsonValue(14));
        QTRY_COMPARE(window->Document().value("uiFontSize"), QJsonValue(14));
        QVERIFY(window->Edit("uiSizeField", "big"));
        QCOMPARE(window->Find("uiSizeField")->property("text"), QVariant("14"));
        QCOMPARE(Document("settings").value("uiFontSize"), QJsonValue(14));
    }

    // The keys: a row for each command of the plugins, with its keys from the
    // table of roostd (the user's file and the plugin's among them); the
    // button only says which file it opens.
    void TheKeysAreListedAndTheFileIsOnlyOffered() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(window->FindAll("keymapRow").size(), 2,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QCOMPARE(KeysOf(*window, OTHER), QStringList{"Ctrl+Alt+O"});
        // The row with the user's key is marked as changed; the row that is
        // as the plugin has it is not, and no key carries a word of its own.
        QQuickItem* row = KeyRow(*window, HELLO);
        QVERIFY(row != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(MarkIsShown(*window, HELLO), TIMEOUT_MS);
        QVERIFY(!MarkIsShown(*window, OTHER));
        QVERIFY(FindAll(row, "keymapSource").isEmpty());

        QSignalSpy requested(window->Object.get(),
                             SIGNAL(keymapFileRequested(QUrl)));
        QQuickItem* button = window->Find("openKeymapButton");
        QVERIFY(button != nullptr);
        QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
        QCOMPARE(requested.size(), 1);
        QCOMPARE(requested.first().at(0).toUrl(),
                 QUrl::fromLocalFile(KeymapPath()));
    }

    // A command that the window hides (hiddenCommands) has no row on the Keys
    // page.
    void AHiddenCommandHasNoKeysRow() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(window->FindAll("keymapRow").size(), 2,
                                  TIMEOUT_MS);
        QVERIFY(
            window->Object->setProperty("hiddenCommands", QStringList{HELLO}));
        QTRY_COMPARE_WITH_TIMEOUT(window->FindAll("keymapRow").size(), 1,
                                  TIMEOUT_MS);
        // The row left is rebuilt with the list: its keys come with it.
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
    }

    // A command with `internal: true` has no row on the Keys page, while the
    // other commands of the same plugin keep theirs.
    void AnInternalCommandHasNoKeysRow() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(window->FindAll("keymapRow").size(), 2,
                                  TIMEOUT_MS);
        const QString internal = FIXTURE + ".internal";
        QVariantList plugins = window->Object->property("plugins").toList();
        QVERIFY(!plugins.isEmpty());
        QVariantMap first = plugins.first().toMap();
        QVariantMap contributes = first.value("contributes").toMap();
        QVariantList commands = contributes.value("commands").toList();
        commands.append(QVariantMap{
            {"id", internal}, {"title", "Internal"}, {"internal", true}});
        contributes.insert("commands", commands);
        first.insert("contributes", contributes);
        plugins.first() = first;
        QVERIFY(window->Object->setProperty("plugins", plugins));
        // keyRows is a binding on `plugins`: it is already made.
        const QVariantList rows = window->Object->property("keyRows").toList();
        QVERIFY(!rows.isEmpty());
        QSignalSpy frame(window->Window(), &QQuickWindow::frameSwapped);
        window->Window()->update();
        QVERIFY(frame.wait(TIMEOUT_MS));
        QCOMPARE(window->FindAll("keymapRow").size(), 2);
        QVERIFY(!QJsonDocument::fromVariant(rows).toJson().contains(
            internal.toUtf8()));
    }

    // The keys of the list commands that the built manifests of `sessions` and
    // `claude` declare are on the Keys page: a row for the command and the
    // panel the key is for, the key of the window in another row.
    void TheKeysPageListsTheKeysOfTheListCommands() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddBuiltIn(*Daemon_, "sessions"));
        QVERIFY(AddBuiltIn(*Daemon_, "claude"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        // The keys of the rows of the command that are for `when`; null when
        // there is no such row.
        const auto keysFor = [&](const QString& command, const QString& when) {
            for (QQuickItem* row : window->FindAll("keymapRow")) {
                const QVariantMap data = row->property("modelData").toMap();
                if (data.value("command").toString() == command &&
                    data.value("when").toString() == when) {
                    QStringList keys;
                    for (QQuickItem* key : FindAll(row, "keymapKey")) {
                        keys.append(key->property("text").toString());
                    }
                    const QQuickItem* const label =
                        FindAll(row, "keymapCommand").value(0);
                    keys.append(label == nullptr
                                    ? QString()
                                    : label->property("text").toString());
                    return keys;
                }
            }
            return QStringList();
        };
        QTRY_COMPARE_WITH_TIMEOUT(
            keysFor("sessions.next", "sessions.list"),
            (QStringList{"Down", "sessions.next  (sessions.list)"}),
            TIMEOUT_MS);
        // The command id is the only text of the command: metaFont, not
        // smallFont.
        QQuickItem* const commandLabel = window->Find("keymapCommand");
        QVERIFY(commandLabel != nullptr);
        QCOMPARE(commandLabel->property("font").value<QFont>(),
                 window->Singleton->theme()->metaFont());
        // The remove command has the key of the window only, no key of the
        // list; respawn all has no key.
        const QStringList windowKey = keysFor("claude.remove", "");
        QVERIFY(!windowKey.isEmpty());
        QVERIFY(!windowKey.first().isEmpty());
        QVERIFY(keysFor("claude.remove", "sessions.list").isEmpty());
        QVERIFY(keysFor("claude.respawnAll", "sessions.list").isEmpty());
        QVERIFY(keysFor("claude.respawnAll", "")
                    .value(0)
                    .endsWith("claude.respawnAll"));
    }

    // "Add key", the combination pressed in the dialog: one write sets the
    // key and the keys the command had stay (the user's of the file, the
    // plugin's, which the file does not repeat).
    void AKeyIsAddedAndTheFirstStays() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        QVERIFY(window->Find("keyCaptureHint")
                    ->property("text")
                    .toString()
                    .contains("Esc"));
        PressCtrlAlt(*window, Qt::Key_K);

        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            KeysOf(*window, HELLO),
            (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J", "Ctrl+Alt+K"}),
            TIMEOUT_MS);
        // The file: the user's key as it was, the new one for this platform,
        // and nothing of the plugin's.
        const QList<QJsonObject> entries = EntriesOf(HELLO);
        QCOMPARE(entries.size(), 2);
        QVERIFY(entries.contains(
            QJsonObject{{"command", HELLO}, {"key", "Ctrl+Alt+H"}}));
        QVERIFY(entries.contains(OwnEntry(HELLO, "Ctrl+Alt+K")));
        QCOMPARE(KeymapFile().size(), 2);
        // The command of another row is not touched.
        QCOMPARE(KeysOf(*window, OTHER), QStringList{"Ctrl+Alt+O"});
    }

    // The key of a plugin is taken off by a record that takes it off, and the
    // user's own key stays; the row says it is changed.
    void AKeyOfThePluginIsTakenOff() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        // The buttons are in the order of the keys of the table: the plugin's
        // first, the file's after it.
        QQuickItem* row = KeyRow(*window, HELLO);
        QVERIFY(row != nullptr);
        const QList<QQuickItem*> keys = FindAll(row, "keymapKey");
        qsizetype plugins = -1;
        for (qsizetype at = 0; at < keys.size(); ++at) {
            if (keys.at(at)->property("text") == "Ctrl+Alt+J") {
                plugins = at;
            }
        }
        QVERIFY(plugins >= 0);
        ClickInRow(*window, HELLO, "removeKeyButton",
                   static_cast<int>(plugins));

        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+H"}, TIMEOUT_MS);
        QCOMPARE(UnbindsOf("Ctrl+Alt+J"), 1);
        QVERIFY(EntriesOf(HELLO).contains(
            QJsonObject{{"command", HELLO}, {"key", "Ctrl+Alt+H"}}));
        // The key of the plugin's other command is still there.
        QCOMPARE(KeysOf(*window, OTHER), QStringList{"Ctrl+Alt+O"});
        QTRY_VERIFY_WITH_TIMEOUT(
            FindAll(KeyRow(*window, HELLO), "resetKeysButton")
                .first()
                ->isVisible(),
            TIMEOUT_MS);
    }

    // A row whose keys differ from the defaults has the mark, with the words
    // in its tip and in its name for the reader of the screen; a default row
    // has none. The user's key and a default key taken off are both a change.
    void AChangedRowHasTheMark() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        // A user key: HELLO has the user's Ctrl+Alt+H. The keys are read
        // first: before keymap.get the rows hold only the plugin's keys and
        // every row is marked.
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(MarkIsShown(*window, HELLO), TIMEOUT_MS);
        QQuickItem* mark = ButtonOf(*window, HELLO, "keymapChanged");
        QVERIFY(mark);
        // The word, not a glyph; the button of the reset beside it says what
        // it does in its tip and in its name for the reader of the screen.
        QCOMPARE(mark->property("text").toString(), QString("Modified"));
        QQuickItem* reset = ButtonOf(*window, HELLO, "resetKeysButton");
        QVERIFY(reset != nullptr && reset->isVisible());
        QCOMPARE(NameOf(reset), QString("Reset the keys of Hello"));
        QCOMPARE(reset->property("tip").toString(),
                 QString("Reset to default keys"));
        // The word stands right after the title's text, not at the far end of
        // the title's column: the row's own gap of 8 px between them, and up
        // to 4 px for the rounding of the two widths and the placement.
        QQuickItem* title = ButtonOf(*window, HELLO, "keymapTitle");
        QVERIFY(title);
        QVERIFY2(
            mark->mapToScene(QPointF(0, 0)).x() -
                    title->mapToScene(QPointF(title->implicitWidth(), 0)).x() <
                12,
            "the mark is away from the title");
        // A default row: no mark, and the row is not changed (the keys were
        // read above, so OTHER is the default row already).
        QCOMPARE(KeysOf(*window, OTHER), QStringList{"Ctrl+Alt+O"});
        QVERIFY(!MarkIsShown(*window, OTHER));
        VerifyNotChanged(*window, OTHER);

        // A default key taken off: no user key in OTHER to label, the row is
        // changed all the same.
        ClickInRow(*window, OTHER, "removeKeyButton");
        QTRY_VERIFY_WITH_TIMEOUT(KeysOf(*window, OTHER).isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(MarkIsShown(*window, OTHER), TIMEOUT_MS);
        QVERIFY(ButtonOf(*window, OTHER, "resetKeysButton")->isVisible());
    }

    // "Reset to default keys" takes the mark off with the change.
    void TheMarkGoesAfterReset() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(MarkIsShown(*window, HELLO), TIMEOUT_MS);
        ClickInRow(*window, HELLO, "resetKeysButton");
        QTRY_VERIFY_WITH_TIMEOUT(
            !ButtonOf(*window, HELLO, "resetKeysButton")->isVisible(),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!MarkIsShown(*window, HELLO), TIMEOUT_MS);
    }

    // The mark takes no room from the keys and the buttons: their places do
    // not move between a changed row and the same row put back.
    void TheMarkDoesNotShiftKeysAndButtons() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(MarkIsShown(*window, HELLO), TIMEOUT_MS);
        WaitForLeastSize(*window);
        // The default size is above the least; the columns are compared at
        // the least, where the keys column is held by the page.
        ResizeWindow(*window,
                     QSize(MinimumWidth(*window), MinimumHeight(*window)));
        const auto places = [&](const QString& command) {
            QList<QPointF> at;
            for (const char* name :
                 {"keymapKey", "removeKeyButton", "addKeyButton"}) {
                QQuickItem* item = ButtonOf(*window, command, name);
                at.append(item == nullptr ? QPointF()
                                          : InPage(*window, item).topLeft());
            }
            return at;
        };
        // At the least width a row has the control under its text; wait for
        // the layout to get there before the places are read.
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Window()->size(),
            QSize(MinimumWidth(*window), MinimumHeight(*window)), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            KeyRow(*window, HELLO)->property("narrow").toBool() &&
                KeyRow(*window, OTHER)->property("narrow").toBool(),
            TIMEOUT_MS);
        // HELLO and OTHER stand in the same columns, marked or not. OTHER is
        // the default row once its keys are read.
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        const QList<QPointF> marked = places(HELLO);
        const QList<QPointF> plain = places(OTHER);
        QVERIFY(!MarkIsShown(*window, OTHER));
        QCOMPARE(marked.at(0).x(), plain.at(0).x());
        QCOMPARE(marked.at(2).x(), plain.at(2).x());
        // Add key and Reset stand on the same line: the first key's.
        const auto middle = [&](const char* name) {
            QQuickItem* item = ButtonOf(*window, HELLO, name);
            return item->mapToScene(QPointF(0, item->height() / 2)).y();
        };
        QCOMPARE(middle("addKeyButton"), middle("resetKeysButton"));
        // And the same row, once changed and once reset, keeps its Add key
        // (the keys column is as wide as the keys, which Reset changes).
        ClickInRow(*window, HELLO, "resetKeysButton");
        QTRY_VERIFY_WITH_TIMEOUT(!MarkIsShown(*window, HELLO), TIMEOUT_MS);
        QCOMPARE(places(HELLO).at(2).x(), marked.at(2).x());
    }

    // The user's own key is taken off here: no record of a plugin's, and the
    // entry of the file stays for the platform that is not this one.
    void AKeyOfTheFileIsTakenOff() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QQuickItem* row = KeyRow(*window, HELLO);
        QVERIFY(row != nullptr);
        const QList<QQuickItem*> keys = FindAll(row, "keymapKey");
        qsizetype file = -1;
        for (qsizetype at = 0; at < keys.size(); ++at) {
            if (keys.at(at)->property("text") == "Ctrl+Alt+H") {
                file = at;
            }
        }
        QVERIFY(file >= 0);
        ClickInRow(*window, HELLO, "removeKeyButton", static_cast<int>(file));

        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);
        // The entry was one for both platforms; the other keeps its key.
        QCOMPARE(KeymapFile(), QJsonArray{OtherEntry(HELLO, "Ctrl+Alt+H")});
    }

    // Reset: the keys the plugin gives come back and what the user set for the
    // command goes; a command that has not been changed has no Reset.
    void ResetReturnsTheKeysOfThePlugin() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        // The plugin's key is off, the file's key is on.
        QQuickItem* row = KeyRow(*window, HELLO);
        QVERIFY(row != nullptr);
        qsizetype plugins = -1;
        const QList<QQuickItem*> keys = FindAll(row, "keymapKey");
        for (qsizetype at = 0; at < keys.size(); ++at) {
            if (keys.at(at)->property("text") == "Ctrl+Alt+J") {
                plugins = at;
            }
        }
        QVERIFY(plugins >= 0);
        ClickInRow(*window, HELLO, "removeKeyButton",
                   static_cast<int>(plugins));
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+H"}, TIMEOUT_MS);
        // No Reset for what is as the plugin has it.
        QVERIFY(!FindAll(KeyRow(*window, OTHER), "resetKeysButton")
                     .first()
                     ->isVisible());

        ClickInRow(*window, HELLO, "resetKeysButton");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);
        QCOMPARE(KeymapFile().size(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(
            !FindAll(KeyRow(*window, HELLO), "resetKeysButton")
                 .first()
                 ->isVisible(),
            TIMEOUT_MS);
    }

    // Reset acts at once and offers the way back (19-ux.md, "Опасные
    // действия"): a line with Undo, which stays; Undo by the keyboard writes
    // the file as it was before the reset, and the line goes.
    void ResetOffersUndoAndUndoWritesTheFileAsItWas() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QVERIFY(!IsShown(*window, "keysUndoLine"));
        // The plugin's key is off, the file's key is on.
        PressOn(
            *window,
            [&] { return RemoveButtonOf(*window, HELLO, "Ctrl+Alt+J"); },
            Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+H"}, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        const QJsonArray before = KeymapFile();
        QVERIFY(before.size() > 0);
        const QString title = KeyRow(*window, HELLO)
                                  ->property("modelData")
                                  .toMap()["title"]
                                  .toString();
        // Removing a key is not a reset: no line.
        QVERIFY(!IsShown(*window, "keysUndoLine"));

        PressOn(
            *window,
            [&] { return ButtonOf(*window, HELLO, "resetKeysButton"); },
            Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QCOMPARE(KeymapFile().size(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "keysUndoLine"), TIMEOUT_MS);
        QCOMPARE(DialogText(*window, "keysUndoText"),
                 "Keys of " + title + " reset");
        // The keyboard is not lost with the button that went away: it is on
        // "Add key" of the row.
        QTRY_COMPARE_WITH_TIMEOUT(Focused(*window),
                                  ButtonOf(*window, HELLO, "addKeyButton"),
                                  TIMEOUT_MS);
        // The line is where the action was: at the foot of the row that was
        // reset, not at the head of the page.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const QQuickItem* row = KeyRow(*window, HELLO);
                const QQuickItem* line = window->Find("keysUndoLine");
                if (row == nullptr || line == nullptr) {
                    return false;
                }
                // The line is the footer of the row: inside it, at its foot.
                const qreal top = line->mapToScene(QPointF()).y();
                const qreal bottom = top + line->height();
                const qreal rowTop = row->mapToScene(QPointF()).y();
                const qreal rowBottom = rowTop + row->height();
                return line->height() > 0 && top > rowTop &&
                       bottom <= rowBottom && rowBottom - bottom < 24;
            }(),
            TIMEOUT_MS);

        // The user goes to Undo with Tab from where the keyboard is: the
        // next control after "Add key" of the row.
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(Focused(*window),
                                  window->Find("keysUndoButton"), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+H"}, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QCOMPARE(KeymapFile(), before);
        QVERIFY(!IsShown(*window, "keysUndoLine"));
        // The keyboard is not left on the Undo button that went away: it is on
        // "Add key" of the restored row, as after Reset.
        QTRY_COMPARE_WITH_TIMEOUT(Focused(*window),
                                  ButtonOf(*window, HELLO, "addKeyButton"),
                                  TIMEOUT_MS);
    }

    // Reset of a command and Undo write the entries of the file back with the
    // `repeat` they had, though the plugin's key of the command repeats: an
    // entry with `repeat: false` and one with no field alike, for the keys of
    // this platform and for those of the other (a host has one of a pair
    // `{mac}` and `{key, mac: null}` as the other's), and for a key that both
    // platforms have with a different `repeat`. The file is written anew: what
    // is back is the entries, not their order. `after` is the file after Undo
    // on a Mac and on another host; empty is the file as it was.
    void UndoOfResetWritesBackTheRepeatOfTheEntries_data() {
        QTest::addColumn<QJsonArray>("before");
        QTest::addColumn<QString>("pluginKey");
        QTest::addColumn<qsizetype>("keys");
        QTest::addColumn<QJsonArray>("after");
        const auto entry = [](QJsonObject keys, std::optional<bool> repeat) {
            keys.insert("command", "repeater.run");
            if (repeat) {
                keys.insert("repeat", *repeat);
            }
            return keys;
        };
        const QString plugin = "Ctrl+Alt+R";
        QTest::newRow("false")
            << QJsonArray{entry({{"key", "Ctrl+Alt+A"}}, false)} << plugin
            << qsizetype{2} << QJsonArray{};
        QTest::newRow("no field")
            << QJsonArray{entry({{"key", "Ctrl+Alt+A"}}, std::nullopt)}
            << plugin << qsizetype{2} << QJsonArray{};
        QTest::newRow("true")
            << QJsonArray{entry({{"key", "Ctrl+Alt+A"}}, true)} << plugin
            << qsizetype{2} << QJsonArray{};
        QTest::newRow("keys of both platforms, false")
            << QJsonArray{entry({{"mac", "Ctrl+Alt+A"}}, false),
                          entry({{"key", "Ctrl+Alt+B"}, {"mac", QJsonValue()}},
                                false)}
            << plugin << qsizetype{2} << QJsonArray{};
        QTest::newRow("key of the other platform has no field")
            << QJsonArray{entry({{"mac", "Ctrl+Alt+A"}}, false),
                          entry({{"key", "Ctrl+Alt+B"}, {"mac", QJsonValue()}},
                                std::nullopt)}
            << plugin << qsizetype{2} << QJsonArray{};
        QTest::newRow("one key, the platforms differ in repeat")
            << QJsonArray{entry({{"mac", "Ctrl+Alt+A"}}, true),
                          entry({{"key", "Ctrl+Alt+A"}, {"mac", QJsonValue()}},
                                std::nullopt)}
            << plugin << qsizetype{2} << QJsonArray{};
        // The entry is of this host's platform alone: one of the other platform
        // would not change the row here, and Reset would not be offered.
#ifdef Q_OS_MACOS
        const QJsonObject hostOnly{{"mac", "Ctrl+Alt+R"}};
#else
        const QJsonObject hostOnly{{"key", "Ctrl+Alt+R"},
                                   {"mac", QJsonValue()}};
#endif
        QTest::newRow("one key of the plugin, the platforms differ in repeat")
            << QJsonArray{entry(hostOnly, false)} << plugin << qsizetype{1}
            << QJsonArray{};
        QTest::newRow("a key of the plugin and of the user, spelled apart")
            << QJsonArray{entry({{"key", "Ctrl+Shift+="}}, false)} << "Ctrl++"
            << qsizetype{2}  // The two spellings are one key, whose `repeat` is
                             // the user's: both are written with it.
            << QJsonArray{entry({{"key", "Ctrl++"}}, false),
                          entry({{"key", "Ctrl+Shift+="}}, false)};
    }

    static QStringList Normalized(const QJsonArray& file) {
        QStringList entries;
        for (const QJsonValue& value : file) {
            entries.append(
                QString::fromUtf8(QJsonDocument(value.toObject())
                                      .toJson(QJsonDocument::Compact)));
        }
        entries.sort();
        return entries;
    }

    void UndoOfResetWritesBackTheRepeatOfTheEntries() {
        QFETCH(QJsonArray, before);
        QFETCH(QString, pluginKey);
        QFETCH(qsizetype, keys);
        QFETCH(QJsonArray, after);
        const QString repeater = "repeater.run";
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(
            KeymapPath(),
            QJsonDocument(before).toJson(QJsonDocument::Compact) + "\n"));
        QVERIFY(
            WriteFile(Daemon_->PluginsPath() + "/repeater/plugin.json",
                      QStringLiteral(R"({"id": "repeater", "version": "0.1.0",
                "api": "0",
                "contributes": {
                  "commands": [{"id": "repeater.run", "title": "Run"}],
                  "keybindings": [
                    {"command": "repeater.run", "key": "%1",
                     "repeat": true}]}})")
                          .arg(pluginKey)
                          .toUtf8()));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, repeater).size(), keys,
                                  TIMEOUT_MS);

        ClickInRow(*window, repeater, "resetKeysButton");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, repeater),
                                  QStringList{pluginKey}, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QCOMPARE(KeymapFile().size(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "keysUndoLine"), TIMEOUT_MS);

        Click(*window, [&] { return window->Find("keysUndoButton"); });
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, repeater).size(), keys,
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QCOMPARE(Normalized(KeymapFile()),
                 Normalized(after.isEmpty() ? before : after));
    }

    // The line does not fade and the next change of the keys ends it.
    void TheUndoLineOfResetGoesWithTheNextChangeOfTheKeys() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        ClickInRow(*window, HELLO, "resetKeysButton");
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "keysUndoLine"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QVERIFY(IsShown(*window, "keysUndoLine"));
        ClickInRow(*window, HELLO, "removeKeyButton");
        QTRY_VERIFY_WITH_TIMEOUT(!IsShown(*window, "keysUndoLine"), TIMEOUT_MS);
    }

    // The line is announced once for a reset: not again when the rows of the
    // page are made anew (the line is made with its row), and Undo says
    // nothing of it.
    void TheUndoLineIsAnnouncedOncePerReset() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        const QString title = KeyRow(*window, HELLO)
                                  ->property("modelData")
                                  .toMap()["title"]
                                  .toString();
        const Announcements announced;
        ClickInRow(*window, HELLO, "resetKeysButton");
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "keysUndoLine"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        // Only the line is counted: the page also says "Saving the keys…".
        const QString undo = "Keys of " + title + " reset, Undo is available";
        QCOMPARE(announced.CountOf(undo), 1);

        // A new list of the plugins makes the rows of the page anew, the line
        // with them: it is not a second reset.
        QVERIFY(IsShown(*window, "keysUndoLine"));
        QVariantList plugins = window->Object->property("plugins").toList();
        QVERIFY(!plugins.isEmpty());
        QVariantMap first = plugins.first().toMap();
        first.insert("refreshed", true);
        plugins.first() = first;
        QSignalSpy rowsChanged(window->Object.get(), SIGNAL(keyRowsChanged()));
        QVERIFY(window->Object->setProperty("plugins", plugins));
        QCOMPARE(rowsChanged.count(), 1);
        // The rows are made at the next frame.
        QSignalSpy frame(window->Window(), &QQuickWindow::frameSwapped);
        window->Window()->update();
        QVERIFY(frame.wait(TIMEOUT_MS));
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "keysUndoLine"), TIMEOUT_MS);
        QCOMPARE(announced.CountOf(undo), 1);

        // Undo is no reset: the rows are made anew, and nothing is said.
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(Focused(*window),
                                  window->Find("keysUndoButton"), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!IsShown(*window, "keysUndoLine"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QCOMPARE(announced.CountOf(undo), 1);
    }

    // The keyboard stays near the row that was reset, and the line under the
    // row is the only way back: it is brought into view, also when the row is
    // at the bottom of the visible part.
    void TheUndoLineOfResetIsBroughtIntoView() {
        QStringList entries;
        for (const QString key : {"A", "B", "C", "D", "E", "F", "G", "H"}) {
            entries.append(QString(R"({"command": "layout.rotate", )"
                                   R"("key": "Ctrl+Alt+%1"})")
                               .arg(key));
        }
        const QByteArray keymap = ("[" + entries.join(", ") + "]\n").toUtf8();
        auto window = OpenKeysByCategory(keymap);
        QVERIFY(window);
        QQuickItem* scroll = window->Find("settingsScroll");
        QVERIFY(scroll != nullptr);
        window->Window()->setHeight(300);
        QTRY_VERIFY_WITH_TIMEOUT(scroll->height() < 260, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Headings(PageOrder(*window)).size(), 6,
                                  TIMEOUT_MS);
        auto* flickable = scroll->property("contentItem").value<QQuickItem*>();
        QVERIFY(flickable != nullptr);
        const auto view = [&] {
            return scroll->mapRectToScene(
                QRectF(0, 0, scroll->width(), scroll->height()));
        };
        const auto sceneRect = [](QQuickItem* item) {
            return item->mapRectToScene(
                QRectF(0, 0, item->width(), item->height()));
        };
        QTRY_VERIFY_WITH_TIMEOUT(KeyRow(*window, "layout.rotate") != nullptr,
                                 TIMEOUT_MS);
        // The row ends at the bottom edge of the view. The rows keep taking
        // their height while the layout settles, so the position is set again
        // at each try, and the click is made only when the row stands at the
        // edge, with a reset button that is on.
        const auto rowBottom = [&] {
            return KeyRow(*window, "layout.rotate")
                ->mapToItem(
                    flickable->property("contentItem").value<QQuickItem*>(),
                    QPointF(0, KeyRow(*window, "layout.rotate")->height()))
                .y();
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                if (KeyRow(*window, "layout.rotate") == nullptr) {
                    return false;
                }
                flickable->setProperty(
                    "contentY", qMax(0.0, rowBottom() - flickable->height()));
                return qAbs(sceneRect(KeyRow(*window, "layout.rotate"))
                                .bottom() -
                            view().bottom()) <= 1 &&
                       !KeysWriting(*window) &&
                       IsEnabled(*window, "layout.rotate", "resetKeysButton");
            }(),
            TIMEOUT_MS);
        ClickInRow(*window, "layout.rotate", "resetKeysButton");
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "keysUndoLine"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("keysUndoButton") != nullptr &&
                view().contains(sceneRect(window->Find("keysUndoButton"))),
            TIMEOUT_MS);
    }

    // A later plugin that declares a command id of an earlier one, or binds a
    // key to a command it does not own, adds no row and no default key: the
    // command has one row, with the keys of its own plugin, and nothing in it
    // is changed. A key it binds for its own command, which the earlier
    // plugin binds too, is its own row's, shown as held.
    void WhatRoostdIgnoredIsNotOnThePage() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(KeymapPath(), "[]\n"));
        // After the fixture by directory name, so that the fixture owns HELLO.
        QVERIFY(WriteFile(Daemon_->PluginsPath() + "/zzz-later/plugin.json",
                          R"({"id": "zzz-later", "version": "0.1.0", "api": "0",
                "contributes": {
                  "commands": [
                    {"id": "settings-fixture.hello", "title": "Taken"},
                    {"id": "zzz-later.run", "title": "Later"}],
                  "keybindings": [
                    {"command": "settings-fixture.hello", "key": "Ctrl+Alt+K"},
                    {"command": "zzz-later.run", "key": "Ctrl+Alt+J"},
                    {"command": "zzz-later.run", "key": "Ctrl+Alt+Z"}]}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        const QString later = "zzz-later.run";
        // The page is built from one answer: once the row of the later plugin
        // has its key, the rest of the page is what the answer gave.
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, later),
                                  QStringList{"Ctrl+Alt+Z"}, TIMEOUT_MS);
        QCOMPARE(window->FindAll("keymapRow").size(), 3);
        QCOMPARE(KeysOf(*window, HELLO), QStringList{"Ctrl+Alt+J"});
        QCOMPARE(KeysOf(*window, OTHER), QStringList{"Ctrl+Alt+O"});
        QCOMPARE(KeyRow(*window, HELLO)
                     ->property("modelData")
                     .toMap()
                     .value("title"),
                 QString("Hello"));
        QVERIFY(HeldNotes(*window, HELLO).isEmpty());
        QCOMPARE(HeldNotes(*window, later).size(), 1);
        for (const QString& command : {HELLO, OTHER, later}) {
            VerifyNotChanged(*window, command);
        }
    }

    // A key of the plugin's own command that roostd ignores but the window
    // does not take for a key the user took off: a chord that does not parse,
    // a bare key with no `when`. Neither makes the row changed.
    void AKeyThatActsNowhereDoesNotChangeTheRow() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(KeymapPath(), "[]\n"));
        QVERIFY(WriteFile(Daemon_->PluginsPath() + "/zzz-odd/plugin.json",
                          R"({"id": "zzz-odd", "version": "0.1.0", "api": "0",
                "contributes": {
                  "commands": [{"id": "zzz-odd.run", "title": "Odd"}],
                  "keybindings": [
                    {"command": "zzz-odd.run", "key": "Ctrl+Alt+Z"},
                    {"command": "zzz-odd.run", "key": "Ctrl+Bogus"},
                    {"command": "zzz-odd.run", "key": "Q"}]}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        const QString odd = "zzz-odd.run";
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, odd),
                                  QStringList{"Ctrl+Alt+Z"}, TIMEOUT_MS);
        VerifyNotChanged(*window, odd);
    }

    // The Keys page of a window over plugins that fill the categories: the
    // `shell` plugin with commands of three namespaces and one with none of
    // them; a plugin with a name that has a command with a terminal.* id, and
    // one without a name that declares terminal.copy of the shell again. After
    // the fixture and the shell by directory name, so that they own the
    // commands.
    std::unique_ptr<SettingsWindow> OpenKeysByCategory(
        const QByteArray& keymap = "[]\n") {
        KeymapEdited_ = true;
        if (!Daemon_->Stop() || !WriteFile(KeymapPath(), keymap)) {
            return nullptr;
        }
        const QString plugins = Daemon_->PluginsPath();
        if (!WriteFile(
                plugins + "/shell/plugin.json",
                R"({"id": "shell", "name": "Shell", "version": "0.1.0", "api": "0",
                "contributes": {"commands": [
                  {"id": "shell.palette", "title": "Command palette"},
                  {"id": "layout.rotate", "title": "Rotate"},
                  {"id": "terminal.copy", "title": "Copy"},
                  {"id": "shell.about", "title": "About"},
                  {"id": "stray.thing", "title": "Stray"}]}})") ||
            !WriteFile(
                plugins + "/zzz-sessions/plugin.json",
                R"({"id": "zzz-sessions", "name": "Sessions", "version": "0.1.0", "api": "0",
                "contributes": {"commands": [
                  {"id": "terminal.sneaky", "title": "Sneaky"},
                  {"id": "zzz-sessions.list", "title": "List"}]}})") ||
            !WriteFile(plugins + "/zzz-nameless/plugin.json",
                       R"({"id": "zzz-nameless", "version": "0.1.0", "api": "0",
                "contributes": {"commands": [
                  {"id": "terminal.copy", "title": "Taken"},
                  {"id": "zzz-nameless.run", "title": "Run"}]}})") ||
            !StartDaemon()) {
            return nullptr;
        }
        auto window = OpenWindow();
        if (!window) {
            return nullptr;
        }
        Choose(*window, "keys");
        return window;
    }

    // What the page shows, top to bottom: a heading as "# <title>", a row as
    // its command id.
    static QStringList PageOrder(const SettingsWindow& window) {
        QList<std::pair<qreal, QString>> items;
        for (QQuickItem* heading : window.FindAll("keymapCategory")) {
            if (heading->isVisible()) {
                items.append({InPage(window, heading).y(),
                              "# " + heading->property("text").toString()});
            }
        }
        for (QQuickItem* row : window.FindAll("keymapRow")) {
            items.append({InPage(window, row).y(), row->property("modelData")
                                                       .toMap()
                                                       .value("command")
                                                       .toString()});
        }
        std::ranges::sort(items, {}, &std::pair<qreal, QString>::first);
        QStringList order;
        for (const auto& item : items) {
            order.append(item.second);
        }
        return order;
    }

    // The commands under one heading of `order`, empty when it has none.
    static QStringList Under(const QStringList& order, const QString& title) {
        QStringList commands;
        bool inside = false;
        for (const QString& entry : order) {
            if (entry.startsWith("# ")) {
                inside = entry == "# " + title;
            } else if (inside) {
                commands.append(entry);
            }
        }
        return commands;
    }

    // The headings of `order`, in order.
    static QStringList Headings(const QStringList& order) {
        QStringList titles;
        for (const QString& entry : order) {
            if (entry.startsWith("# ")) {
                titles.append(entry.mid(2));
            }
        }
        return titles;
    }

    // The commands of the shell are under the heading of the namespace of
    // their id; one with none of the namespaces is under Window.
    void TheShellCommandsAreUnderTheirNamespace() {
        auto window = OpenKeysByCategory();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(Under(PageOrder(*window), "Terminal"),
                                  QStringList{"terminal.copy"}, TIMEOUT_MS);
        const QStringList order = PageOrder(*window);
        QCOMPARE(Under(order, "Window"),
                 (QStringList{"shell.palette", "shell.about", "stray.thing"}));
        QCOMPARE(Under(order, "Layout"), QStringList{"layout.rotate"});
    }

    // The commands of a plugin are under its name, or its id when it has no
    // name.
    void ThePluginCommandsAreUnderThePluginName() {
        auto window = OpenKeysByCategory();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(
            Under(PageOrder(*window), "Sessions"),
            (QStringList{"terminal.sneaky", "zzz-sessions.list"}), TIMEOUT_MS);
        const QStringList order = PageOrder(*window);
        QCOMPARE(Under(order, "zzz-nameless"), QStringList{"zzz-nameless.run"});
        QCOMPARE(Under(order, FIXTURE), (QStringList{HELLO, OTHER}));
    }

    // A plugin picks its ids freely: terminal.sneaky is not under Terminal.
    void APluginCommandWithATerminalIdIsNotUnderTerminal() {
        auto window = OpenKeysByCategory();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            Under(PageOrder(*window), "Sessions").contains("terminal.sneaky"),
            TIMEOUT_MS);
        QVERIFY(
            !Under(PageOrder(*window), "Terminal").contains("terminal.sneaky"));
    }

    // The shell's categories first, then the plugins' in the order of the
    // plugins (by directory: zzz-nameless is before zzz-sessions), not by
    // title.
    void TheCategoriesAreInTheOrderOfTheShellThenThePlugins() {
        auto window = OpenKeysByCategory();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(
            Headings(PageOrder(*window)),
            (QStringList{"Window", "Layout", "Terminal", FIXTURE,
                         "zzz-nameless", "Sessions"}),
            TIMEOUT_MS);
    }

    // Each heading is one for a screen reader, with its title as the name.
    void EachCategoryHeadingIsAnAccessibleHeading() {
        auto window = OpenKeysByCategory();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(Headings(PageOrder(*window)).size(), 6,
                                  TIMEOUT_MS);
        int headings = 0;
        for (QQuickItem* heading : window->FindAll("keymapCategory")) {
            if (!heading->isVisible()) {
                continue;
            }
            ++headings;
            QAccessibleInterface* item =
                QAccessible::queryAccessibleInterface(heading);
            QVERIFY(item != nullptr);
            QCOMPARE(item->role(), QAccessible::Heading);
            QCOMPARE(item->text(QAccessible::Name),
                     heading->property("text").toString());
        }
        QCOMPARE(headings, 6);
    }

    // A command that two plugins declare is one row, in the category of the
    // plugin roostd gave it to (terminal.copy: the shell's, not the later
    // plugin's).
    void ACommandOfTwoPluginsIsOneRowInOneCategory() {
        auto window = OpenKeysByCategory();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(Headings(PageOrder(*window)).size(), 6,
                                  TIMEOUT_MS);
        const QStringList order = PageOrder(*window);
        QCOMPARE(order.count("terminal.copy"), 1);
        QVERIFY(!Under(order, "zzz-nameless").contains("terminal.copy"));
        QCOMPARE(Under(order, "Terminal"), QStringList{"terminal.copy"});
    }

    // The Keys page over the shell and two plugins that are named "Terminal",
    // one by directory before the shell and one after it: the heading is one,
    // the rows of the shell under it first.
    std::unique_ptr<SettingsWindow> OpenKeysWithTerminalPlugins() {
        KeymapEdited_ = true;
        if (!Daemon_->Stop() || !WriteFile(KeymapPath(), "[]\n")) {
            return nullptr;
        }
        const QString plugins = Daemon_->PluginsPath();
        if (!WriteFile(
                plugins + "/shell/plugin.json",
                R"({"id": "shell", "name": "Shell", "version": "0.1.0", "api": "0",
                "contributes": {"commands": [
                  {"id": "shell.palette", "title": "Command palette"},
                  {"id": "terminal.copy", "title": "Copy"},
                  {"id": "terminal.paste", "title": "Paste"}]}})") ||
            !WriteFile(
                plugins + "/aaa-terminal/plugin.json",
                R"({"id": "aaa-terminal", "name": "Terminal", "version": "0.1.0", "api": "0",
                "contributes": {"commands": [
                  {"id": "aaa-terminal.fontBigger", "title": "Bigger"},
                  {"id": "aaa-terminal.wordLeft", "title": "Word left"}]}})") ||
            !WriteFile(
                plugins + "/zzz-terminal/plugin.json",
                R"({"id": "zzz-terminal", "name": "Terminal", "version": "0.1.0", "api": "0",
                "contributes": {"commands": [
                  {"id": "zzz-terminal.run", "title": "Run"}]}})") ||
            !StartDaemon()) {
            return nullptr;
        }
        auto window = OpenWindow();
        if (!window) {
            return nullptr;
        }
        Choose(*window, "keys");
        return window;
    }

    // Categories with one title are one: a plugin named like a category of the
    // window does not make a second heading. It is where the title first
    // appears, the rows of the shell first, then those of each plugin in
    // their order; a command is still one row.
    void CategoriesWithOneTitleAreOneCategory() {
        auto window = OpenKeysWithTerminalPlugins();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            PageOrder(*window).contains("zzz-terminal.run"), TIMEOUT_MS);
        const QStringList order = PageOrder(*window);
        // Counted, not read through Under(), which glues the same headings.
        QCOMPARE(Headings(order).count("Terminal"), 1);
        const qsizetype heading = order.indexOf("# Terminal");
        QVERIFY(heading >= 0);
        QCOMPARE(order.mid(heading, 6),
                 (QStringList{"# Terminal", "terminal.copy", "terminal.paste",
                              "aaa-terminal.fontBigger",
                              "aaa-terminal.wordLeft", "zzz-terminal.run"}));
        for (const QString& command :
             {"terminal.copy", "terminal.paste", "aaa-terminal.fontBigger",
              "zzz-terminal.run"}) {
            QCOMPARE(order.count(command), 1);
        }
    }

    // A plugin picks the name of its category and the ids of its commands:
    // names and ids that are keys of Object.prototype ("constructor",
    // "toString", "valueOf") are ordinary ones. The page has their headings
    // and rows, and the other categories are as without them.
    void NamesAndIdsOfObjectPrototypeAreOrdinaryOnThePage() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(KeymapPath(), "[]\n"));
        const QString plugins = Daemon_->PluginsPath();
        QVERIFY(WriteFile(
            plugins + "/zzz-ctor/plugin.json",
            R"({"id": "zzz-ctor", "name": "constructor", "version": "0.1.0", "api": "0",
                "contributes": {"commands": [
                  {"id": "constructor", "title": "Ctor"},
                  {"id": "zzz-ctor.run", "title": "Run"}]}})"));
        QVERIFY(WriteFile(
            plugins + "/zzz-string/plugin.json",
            R"({"id": "zzz-string", "name": "toString", "version": "0.1.0", "api": "0",
                "contributes": {"commands": [
                  {"id": "valueOf", "title": "Value"}]}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(
            Headings(PageOrder(*window)),
            (QStringList{FIXTURE, "constructor", "toString"}), TIMEOUT_MS);
        const QStringList order = PageOrder(*window);
        QCOMPARE(Under(order, FIXTURE), (QStringList{HELLO, OTHER}));
        QCOMPARE(Under(order, "constructor"),
                 (QStringList{"constructor", "zzz-ctor.run"}));
        QCOMPARE(Under(order, "toString"), QStringList{"valueOf"});
    }

    // The keyboard goes up into the first row of a category: the heading of
    // the category is in view with the button, not above it.
    void TheKeyboardIntoTheFirstRowOfACategoryShowsItsHeading() {
        auto window = OpenKeysByCategory();
        QVERIFY(window);
        QQuickItem* scroll = window->Find("settingsScroll");
        QVERIFY(scroll != nullptr);
        window->Window()->setHeight(300);
        QTRY_VERIFY_WITH_TIMEOUT(scroll->height() < 260, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Headings(PageOrder(*window)).size(), 6,
                                  TIMEOUT_MS);
        auto* flickable = scroll->property("contentItem").value<QQuickItem*>();
        QVERIFY(flickable != nullptr);
        const auto view = [&] {
            return scroll->mapRectToScene(
                QRectF(0, 0, scroll->width(), scroll->height()));
        };
        // The page rebuilds its rows while it scrolls, so an item is found
        // again each time it is used and never kept across a wait.
        const auto headingOf = [&](const QString& title) -> QQuickItem* {
            for (QQuickItem* item : window->FindAll("keymapCategory")) {
                if (item->isVisible() &&
                    item->property("text").toString() == title) {
                    return item;
                }
            }
            return nullptr;
        };
        const auto addNow = [&] {
            return ButtonOf(*window, "layout.rotate", "addKeyButton");
        };
        const auto sceneRect = [](QQuickItem* item) {
            return item->mapRectToScene(
                QRectF(0, 0, item->width(), item->height()));
        };
        // The end of the page, with the first row of Layout above the view.
        QVERIFY(flickable->setProperty(
            "contentY",
            qMax(0.0, flickable->property("contentHeight").toReal() -
                          flickable->height())));
        QTRY_VERIFY_WITH_TIMEOUT(
            headingOf("Layout") != nullptr && addNow() != nullptr &&
                sceneRect(addNow()).bottom() < view().top(),
            TIMEOUT_MS);
        // Shift+Tab from below arrives so.
        QQuickItem* add = addNow();
        QVERIFY(add != nullptr);
        add->forceActiveFocus(Qt::BacktabFocusReason);
        QCOMPARE(Focused(*window), add);
        QTRY_VERIFY_WITH_TIMEOUT(
            addNow() != nullptr && view().contains(sceneRect(addNow())),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            headingOf("Layout") != nullptr &&
                view().contains(sceneRect(headingOf("Layout"))),
            TIMEOUT_MS);
    }

    // The first row of a category is taller than the view (eight keys, each
    // with its ×), so the heading and the last × do not fit together. The
    // keyboard arrives from below at that ×: it is in view with its ring and
    // the heading is cut, not the other way round.
    void AViewTooShortForTheHeadingKeepsTheControl() {
        QStringList entries;
        // Sixteen: the search field makes the least window, and so the view,
        // higher by a field, and the row must still be taller than the view.
        for (const QString key : {"A", "B", "C", "D", "E", "F", "G", "H", "I",
                                  "J", "K", "L", "M", "N", "O", "P"}) {
            entries.append(QString(R"({"command": "layout.rotate", )"
                                   R"("key": "Ctrl+Alt+%1"})")
                               .arg(key));
        }
        const QByteArray keymap = ("[" + entries.join(", ") + "]\n").toUtf8();
        auto window = OpenKeysByCategory(keymap);
        QVERIFY(window);
        QQuickItem* scroll = window->Find("settingsScroll");
        QVERIFY(scroll != nullptr);
        window->Window()->setHeight(1);
        QTRY_COMPARE_WITH_TIMEOUT(Headings(PageOrder(*window)).size(), 6,
                                  TIMEOUT_MS);
        auto* flickable = scroll->property("contentItem").value<QQuickItem*>();
        QVERIFY(flickable != nullptr);
        const auto view = [&] {
            return scroll->mapRectToScene(
                QRectF(0, 0, scroll->width(), scroll->height()));
        };
        const auto sceneRect = [](QQuickItem* item) {
            return item->mapRectToScene(
                QRectF(0, 0, item->width(), item->height()));
        };
        // The window is one pixel high, so the page rebuilds its rows while
        // it settles and when it scrolls: an item is found again each time it
        // is used and never kept across a wait (a kept one is deleted and
        // then called).
        const auto layoutNow = [&]() -> QQuickItem* {
            QQuickItem* found = nullptr;
            for (QQuickItem* item : window->FindAll("keymapCategory")) {
                if (item->isVisible() &&
                    item->property("text").toString() == "Layout") {
                    found = item;
                }
            }
            return found;
        };
        const auto addNow = [&] {
            return ButtonOf(*window, "layout.rotate", "removeKeyButton", 15);
        };
        QTRY_VERIFY_WITH_TIMEOUT(layoutNow() != nullptr && addNow() != nullptr,
                                 TIMEOUT_MS);
        // The ring is the space of the control that the page leaves around it.
        const qreal ring = window->Object.get()->property("ringSpace").toReal();
        QVERIFY(ring > 0);
        QVERIFY(flickable->setProperty(
            "contentY",
            qMax(0.0, flickable->property("contentHeight").toReal() -
                          flickable->height())));
        QTRY_VERIFY_WITH_TIMEOUT(
            addNow() != nullptr && sceneRect(addNow()).bottom() < view().top(),
            TIMEOUT_MS);
        // Both do not fit: the view is lower than the heading's top to the
        // button's bottom with its ring.
        QQuickItem* layout = layoutNow();
        QQuickItem* add = addNow();
        QVERIFY(layout != nullptr && add != nullptr);
        QVERIFY(view().height() <
                sceneRect(add).bottom() - sceneRect(layout).top() + ring);
        add->forceActiveFocus(Qt::BacktabFocusReason);
        QCOMPARE(Focused(*window), add);
        QTRY_VERIFY_WITH_TIMEOUT(
            addNow() != nullptr &&
                view().top() <= sceneRect(addNow()).top() - ring &&
                sceneRect(addNow()).bottom() + ring <= view().bottom(),
            TIMEOUT_MS);
    }

    // The bar of the page is always on while the page overflows and lies over
    // the right edge of the scroll view: the page, with the ring of its
    // controls, stops before it.
    void ThePageWithItsRingStopsBeforeTheScrollBar() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsShown(*window, "appearancePage") &&
                                     window->Find("settingsPages") != nullptr &&
                                     window->Find("settingsPages")->width() > 0,
                                 TIMEOUT_MS);
        window->Window()->setHeight(1);
        QQuickItem* scroll = window->Find("settingsScroll");
        QQuickItem* pages = window->Find("settingsPages");
        QVERIFY(scroll != nullptr && pages != nullptr);
        auto* flickable = scroll->property("contentItem").value<QQuickItem*>();
        QTRY_VERIFY_WITH_TIMEOUT(
            flickable->property("contentHeight").toReal() > flickable->height(),
            TIMEOUT_MS);
        constexpr qreal barWidth = 6;
        const qreal ring = window->Object.get()->property("ringSpace").toReal();
        const qreal right =
            pages->mapRectToItem(scroll, pages->boundingRect()).right() + ring;
        QVERIFY2(right <= scroll->width() - barWidth,
                 qPrintable(QString::number(right)));
    }

    // The page with its headings, for a person to look at
    // (ROOST_TEST_SNAPSHOTS names the directory; without it nothing is saved).
    void TheKeysPageWithCategoriesIsDrawn() {
        auto window = OpenKeysByCategory();
        QVERIFY(window);
        ResizeWindow(*window, QSize(std::max(MinimumWidth(*window), 900), 900));
        QTRY_COMPARE_WITH_TIMEOUT(Headings(PageOrder(*window)).size(), 6,
                                  TIMEOUT_MS);
        WaitForLeastSize(*window);
        QVERIFY(testing::SaveSnapshot(window->Window(), "keys"));
    }

    // The other half of the bare-key rule: a bare key WITH `when` acts, so
    // the user can take it off, and the row is then changed and has Reset.
    void ABareKeyWithWhenThatTheUserTookOffChangesTheRow() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(
            KeymapPath(),
            R"([{"key": "J", "when": "sessions.list", "command": null}])"
            "\n"));
        QVERIFY(WriteFile(Daemon_->PluginsPath() + "/zzz-when/plugin.json",
                          R"({"id": "zzz-when", "version": "0.1.0", "api": "0",
                "contributes": {
                  "commands": [{"id": "zzz-when.run", "title": "When"}],
                  "keybindings": [
                    {"command": "zzz-when.run", "key": "J",
                     "when": "sessions.list"}]}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        const QString command = "zzz-when.run";
        QTRY_VERIFY_WITH_TIMEOUT(KeyRow(*window, command) != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(KeysOf(*window, command).isEmpty());
        QVERIFY(HeldNotes(*window, command).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(KeyRow(*window, command)
                                     ->property("modelData")
                                     .toMap()
                                     .value("changed")
                                     .toBool(),
                                 TIMEOUT_MS);
        // The button is found again each time: the page may rebuild the row.
        QTRY_VERIFY_WITH_TIMEOUT(
            ButtonOf(*window, command, "resetKeysButton") != nullptr &&
                ButtonOf(*window, command, "resetKeysButton")->isVisible(),
            TIMEOUT_MS);
    }

    // A key that a later contribution binds after an earlier one took it, in
    // another plugin or in the same, loses (the registry's first wins). The
    // user takes the key off the first one: the loser's row has nothing to
    // take off, so it is not changed and has no Reset (roostd would not
    // unbind anything for it), while the first one's row is changed.
    void ALosingContributionDoesNotChangeTheRow() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(KeymapPath(),
                          R"([{"key": "Ctrl+Alt+J", "command": null},)"
                          R"( {"key": "Ctrl+Alt+D", "command": null}])"
                          "\n"));
        // Another plugin, after the fixture, binds the fixture's key.
        QVERIFY(WriteFile(Daemon_->PluginsPath() + "/zzz-later/plugin.json",
                          R"({"id": "zzz-later", "version": "0.1.0", "api": "0",
                "contributes": {
                  "commands": [{"id": "zzz-later.run", "title": "Later"}],
                  "keybindings": [
                    {"command": "zzz-later.run", "key": "Ctrl+Alt+J"},
                    {"command": "zzz-later.run", "key": "Ctrl+Alt+Z"}]}})"));
        // One plugin binds a key twice, to two of its commands.
        QVERIFY(WriteFile(Daemon_->PluginsPath() + "/zzz-twice/plugin.json",
                          R"({"id": "zzz-twice", "version": "0.1.0", "api": "0",
                "contributes": {
                  "commands": [{"id": "zzz-twice.first", "title": "First"},
                               {"id": "zzz-twice.second", "title": "Second"}],
                  "keybindings": [
                    {"command": "zzz-twice.first", "key": "Ctrl+Alt+D"},
                    {"command": "zzz-twice.second", "key": "Ctrl+Alt+D"},
                    {"command": "zzz-twice.second", "key": "Ctrl+Alt+W"}]}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        const QString later = "zzz-later.run";
        const QString first = "zzz-twice.first";
        const QString second = "zzz-twice.second";
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, later),
                                  QStringList{"Ctrl+Alt+Z"}, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, second),
                                  QStringList{"Ctrl+Alt+W"}, TIMEOUT_MS);
        QCOMPARE(KeysOf(*window, HELLO), QStringList{});
        QCOMPARE(KeysOf(*window, first), QStringList{});
        // The rows that lost have nothing taken off.
        VerifyNotChanged(*window, later);
        VerifyNotChanged(*window, second);
        // The first contributors had it taken off: changed, with Reset.
        for (const QString& command : {HELLO, first}) {
            QVERIFY2(KeyRow(*window, command)
                         ->property("modelData")
                         .toMap()
                         .value("changed")
                         .toBool(),
                     qPrintable(command));
            QQuickItem* reset = ButtonOf(*window, command, "resetKeysButton");
            QVERIFY2(reset != nullptr && reset->isVisible(),
                     qPrintable(command));
        }
    }

    // A binding that roostd rejects, whichever field is at fault, is not a
    // key the user took off: both fields must parse (`key` by Linux rules,
    // `mac` by Mac rules), and an error in either one drops the binding on
    // every platform. The window used to read only the field of its own
    // platform. `Y` is a binding that acts, to know the table is in.
    void AKeyThatRoostdRejectsForTheOtherFieldDoesNotChangeTheRow() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(KeymapPath(), "[]\n"));
#ifdef Q_OS_MACOS
        // `key` is not a Linux chord (Cmd works on macOS only), no `mac`.
        const QByteArray onlyKey = R"({"key": "Cmd+Alt+K"})";
        // A fine `mac`, a `key` that does not parse.
        const QByteArray brokenKey =
            R"({"key": "Ctrl+Bogus", "mac": "Cmd+Alt+L"})";
#else
        // A fine `key`, a `mac` that does not parse.
        const QByteArray onlyKey =
            R"({"key": "Ctrl+Alt+K", "mac": "Cmd+Bogus"})";
        // A broken `key`: rejected on any platform.
        const QByteArray brokenKey =
            R"({"key": "Ctrl+Bogus", "mac": "Cmd+Alt+L"})";
#endif
        QVERIFY(
            WriteFile(Daemon_->PluginsPath() + "/zzz-fields/plugin.json",
                      R"({"id": "zzz-fields", "version": "0.1.0", "api": "0",
                "contributes": {
                  "commands": [{"id": "zzz-fields.one", "title": "One"},
                               {"id": "zzz-fields.two", "title": "Two"}],
                  "keybindings": [
                    {"command": "zzz-fields.one", )" +
                          onlyKey.mid(1, onlyKey.size() - 2) + R"(},
                    {"command": "zzz-fields.one", "key": "Ctrl+Alt+Y"},
                    {"command": "zzz-fields.two", )" +
                          brokenKey.mid(1, brokenKey.size() - 2) + R"(},
                    {"command": "zzz-fields.two", "key": "Ctrl+Alt+U"}]}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        const QString one = "zzz-fields.one";
        const QString two = "zzz-fields.two";
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, one),
                                  QStringList{"Ctrl+Alt+Y"}, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, two),
                                  QStringList{"Ctrl+Alt+U"}, TIMEOUT_MS);
        VerifyNotChanged(*window, one);
        VerifyNotChanged(*window, two);
    }

    // The pair is taken by the plugin whose binding roostd keeps, not by one
    // that it rejected: zzz-p's `key` is not a Linux chord (on macOS; a `mac`
    // that does not parse, on Linux), so zzz-q's binding of the same chord is
    // the one in the registry. The user took that chord off: zzz-q is
    // changed, with Reset, and zzz-p is not.
    void ARejectedBindingDoesNotTakeThePairOfALaterOne() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
#ifdef Q_OS_MACOS
        const QByteArray rejected = R"({"key": "Cmd+Alt+K"})";
        const QByteArray kept = R"({"mac": "Cmd+Alt+K"})";
        QVERIFY(WriteFile(KeymapPath(),
                          R"([{"mac": "Cmd+Alt+K", "command": null}])"
                          "\n"));
#else
        const QByteArray rejected =
            R"({"key": "Ctrl+Alt+K", "mac": "Cmd+Bogus"})";
        const QByteArray kept = R"({"key": "Ctrl+Alt+K"})";
        QVERIFY(WriteFile(KeymapPath(),
                          R"([{"key": "Ctrl+Alt+K", "command": null}])"
                          "\n"));
#endif
        QVERIFY(WriteFile(Daemon_->PluginsPath() + "/zzz-p/plugin.json",
                          R"({"id": "zzz-p", "version": "0.1.0", "api": "0",
                "contributes": {
                  "commands": [{"id": "zzz-p.run", "title": "P"}],
                  "keybindings": [
                    {"command": "zzz-p.run", )" +
                              rejected.mid(1, rejected.size() - 2) + R"(},
                    {"command": "zzz-p.run", "key": "Ctrl+Alt+Y"}]}})"));
        QVERIFY(WriteFile(Daemon_->PluginsPath() + "/zzz-q/plugin.json",
                          R"({"id": "zzz-q", "version": "0.1.0", "api": "0",
                "contributes": {
                  "commands": [{"id": "zzz-q.run", "title": "Q"}],
                  "keybindings": [
                    {"command": "zzz-q.run", )" +
                              kept.mid(1, kept.size() - 2) + R"(}]}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        const QString p = "zzz-p.run";
        const QString q = "zzz-q.run";
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, p), QStringList{"Ctrl+Alt+Y"},
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(KeyRow(*window, q) != nullptr, TIMEOUT_MS);
        QVERIFY(KeysOf(*window, q).isEmpty());
        VerifyNotChanged(*window, p);
        QTRY_VERIFY_WITH_TIMEOUT(KeyRow(*window, q)
                                     ->property("modelData")
                                     .toMap()
                                     .value("changed")
                                     .toBool(),
                                 TIMEOUT_MS);
        QQuickItem* reset = ButtonOf(*window, q, "resetKeysButton");
        QVERIFY(reset != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(reset->isVisible(), TIMEOUT_MS);
    }

    // The window of the test gets this size, as a user dragging its edge
    // does; the layout follows at the polish of the next frame. A size below
    // the least one is for the window system to refuse (the offscreen one
    // does not), so the tests ask for sizes from the least one up.
    // The layouts move at the polish of a frame: two frames let a layout and
    // the resize it causes both happen.
    static bool WaitForFrames(const SettingsWindow& window, int count = 2) {
        for (int i = 0; i < count; ++i) {
            QSignalSpy frame(window.Window(), &QQuickWindow::frameSwapped);
            window.Window()->update();
            if (!frame.wait(TIMEOUT_MS)) {
                return false;
            }
        }
        return true;
    }

    static void ResizeWindow(const SettingsWindow& window, const QSize& size) {
        window.Window()->resize(size);
        QTRY_COMPARE_WITH_TIMEOUT(window.Window()->size(), size, TIMEOUT_MS);
    }

    // The rows of the keys are made and the least width has their share (the
    // table comes after the window is shown).
    static void WaitForLeastSize(const SettingsWindow& window) {
        QTRY_VERIFY_WITH_TIMEOUT(
            window.Find("keysPage")->property("leastWidth").toInt() > 0 &&
                MinimumWidth(window) >
                    window.Find("keysPage")->property("leastWidth").toInt(),
            TIMEOUT_MS);
    }

    static int MinimumWidth(const SettingsWindow& window) {
        return window.Window()->minimumWidth();
    }

    static int MinimumHeight(const SettingsWindow& window) {
        return window.Window()->minimumHeight();
    }

    // The rectangle of an item in the page of the keys.
    static QRectF InPage(const SettingsWindow& window, QQuickItem* item) {
        return item->mapRectToItem(window.Find("keysPage"),
                                   QRectF(0, 0, item->width(), item->height()));
    }

    // The x, in the page of the keys, of the leftmost key of a row.
    static qreal FirstKeyX(const SettingsWindow& window, QQuickItem* row) {
        qreal first = std::numeric_limits<qreal>::max();
        for (QQuickItem* key : FindAll(row, "keymapKey")) {
            first = std::min(first, InPage(window, key).x());
        }
        return first;
    }

    // The rows have the same columns: the first key and "Add key" stand at the
    // same x in all of them, whatever their keys and whether Reset is shown.
    // `changed` of the rows is as the test made it.
    static bool RowsAreInColumns(const SettingsWindow& window) {
        const QList<QQuickItem*> rows = window.FindAll("keymapRow");
        if (rows.size() < 2) {
            return false;
        }
        const auto keyed = std::ranges::find_if(rows, [](QQuickItem* row) {
            return !FindAll(row, "keymapKey").isEmpty();
        });
        if (keyed == rows.end()) {
            return false;
        }
        const qreal key = FirstKeyX(window, *keyed);
        const qreal add =
            InPage(window, FindAll(rows.first(), "addKeyButton").first()).x();
        return std::ranges::all_of(rows, [&](QQuickItem* row) {
            // A row without a key has no first one.
            return (FindAll(row, "keymapKey").isEmpty() ||
                    qFuzzyCompare(FirstKeyX(window, row) + 1, key + 1)) &&
                   qFuzzyCompare(
                       InPage(window, FindAll(row, "addKeyButton").first())
                               .x() +
                           1,
                       add + 1);
        });
    }

    // The keys of the commands are in columns: the title of one width, the
    // keys from its end, the buttons at the right. A row with Reset (the file
    // gives HELLO a key) and a row without it (OTHER) are in the same
    // columns, at two widths of the window.
    void TheKeysRowsHaveTheSameColumns() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->FindAll("keymapRow").size() == 2,
                                 TIMEOUT_MS);
        WaitForLeastSize(*window);
        // HELLO shows Reset, OTHER does not.
        QVERIFY(ButtonOf(*window, HELLO, "resetKeysButton")->isVisible());
        QVERIFY(!ButtonOf(*window, OTHER, "resetKeysButton")->isVisible());

        for (const int width : {MinimumWidth(*window), 900}) {
            ResizeWindow(*window, QSize(width, 560));
            QTRY_VERIFY_WITH_TIMEOUT(RowsAreInColumns(*window), TIMEOUT_MS);
            // The keys start after the title column, which is no wider than
            // it was made, and the buttons end at the right of the page.
            const QRectF title =
                InPage(*window,
                       FindAll(KeyRow(*window, HELLO), "keymapTitle").first());
            QVERIFY(FirstKeyX(*window, KeyRow(*window, HELLO)) >=
                    title.right());
        }

        // OTHER has no key left and shows Reset: the same columns still.
        Click(*window,
              [&] { return RemoveButtonOf(*window, OTHER, "Ctrl+Alt+O"); });
        QTRY_VERIFY_WITH_TIMEOUT(KeysOf(*window, OTHER).isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            ButtonOf(*window, OTHER, "resetKeysButton") != nullptr &&
                ButtonOf(*window, OTHER, "resetKeysButton")->isVisible(),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(RowsAreInColumns(*window), TIMEOUT_MS);
    }

    // The place of Reset is kept, and what is not shown is not there: no
    // click, no Tab, no announcement.
    void ResetThatIsNotShownTakesNoInput() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        // The table is in: before it a row is made of the plugins alone.
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->FindAll("keymapRow").size() == 2 &&
                ButtonOf(*window, OTHER, "resetKeysButton") != nullptr,
            TIMEOUT_MS);
        QQuickItem* reset = ButtonOf(*window, OTHER, "resetKeysButton");
        QVERIFY(!reset->isVisible());
        // The room is kept: the slot of the button is as wide as the shown one.
        const QList<QQuickItem*> places =
            FindAll(KeyRow(*window, OTHER), "resetKeysSlot");
        const QList<QQuickItem*> shownPlaces =
            FindAll(KeyRow(*window, HELLO), "resetKeysSlot");
        QVERIFY(places.size() == 1 && shownPlaces.size() == 1);
        QVERIFY(places.first()->isVisible());
        QVERIFY(places.first()->width() > 0);
        QCOMPARE(places.first()->width(), shownPlaces.first()->width());
        QCOMPARE(places.first()->width(),
                 ButtonOf(*window, HELLO, "resetKeysButton")->width());
        // Tab from the "Add key" of the row does not stop on it.
        QQuickItem* add = ButtonOf(*window, OTHER, "addKeyButton");
        QVERIFY(add != nullptr);
        add->forceActiveFocus(Qt::TabFocusReason);
        QCOMPARE(Focused(*window), add);
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        // The page has nothing after the last row: the keyboard goes round to
        // the search field, and from it to the list of the categories, to its
        // current row, not to the Reset.
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(
            Focused(*window) != nullptr &&
                Focused(*window)->objectName() == "categoryItem" &&
                Focused(*window)->property("highlighted").toBool(),
            TIMEOUT_MS);
        QVERIFY(Focused(*window) != reset);
        // A click where it is does nothing: no write starts. The barrier is
        // a real key written after it; the file then is the barrier alone.
        QSignalSpy writing(window->Object.get(), SIGNAL(keysWritingChanged()));
        QTest::mouseClick(
            window->Window(), Qt::LeftButton, Qt::NoModifier,
            places.first()
                ->mapToScene(QPointF(places.first()->width() / 2,
                                     places.first()->height() / 2))
                .toPoint());
        QVERIFY(writing.isEmpty());
        QVERIFY(!KeysWriting(*window));
        KeymapEdited_ = true;
        NothingBeforeTheBarrierWasWritten(*window);
    }

    // A key chip is not cut and does not go under a button: at the least
    // width of the window, in a row with a long key of the user's and Reset,
    // the × of the chip and "Add key" do not meet, and the × takes the click.
    void AKeyChipDoesNotGoUnderTheButtonsAtTheLeastWidth() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        // HELLO has a long key of the user's, and a command with a long name
        // takes Ctrl+Alt+O from OTHER, whose row then says who holds it (a
        // note wider than a key column).
        QVERIFY(WriteFile(
            KeymapPath(),
            QByteArray(
                R"([{"key": "Ctrl+Alt+Shift+Backspace", "command": "settings-fixture.hello"},)"
                R"( {"key": "Ctrl+Alt+O", "command": "long-holder.run"}])"
                "\n")));
        QVERIFY(
            WriteFile(Daemon_->PluginsPath() + "/long-holder/plugin.json",
                      R"({"id": "long-holder", "version": "0.1.0", "api": "0",
                "contributes": {"commands": [{"id": "long-holder.run",
                    "title": "A command whose title is longer than a key, and so is the note of the row that it takes a key from, wider than any keys column"}]}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(
            KeysOf(*window, HELLO),
            (QStringList{"Ctrl+Alt+J", "Ctrl+Alt+Shift+Backspace"}),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HeldNotes(*window, OTHER).size() == 1 &&
                                     HeldNotes(*window, OTHER)
                                         .first()
                                         .startsWith("Ctrl+Alt+O is held by"),
                                 TIMEOUT_MS);
        WaitForLeastSize(*window);
        ResizeWindow(*window,
                     QSize(MinimumWidth(*window), MinimumHeight(*window)));

        QTRY_VERIFY_WITH_TIMEOUT(
            ButtonOf(*window, HELLO, "resetKeysButton") != nullptr &&
                ButtonOf(*window, HELLO, "resetKeysButton")->isVisible(),
            TIMEOUT_MS);
        // Nothing of the row overlaps another thing of it: the chips, the
        // buttons and the title, in the order they are laid out.
        const auto nothingMeets = [&] {
            QQuickItem* row = KeyRow(*window, HELLO);
            QList<QRectF> rects;
            for (const char* name :
                 {"keymapTitle", "keymapChanged", "keymapKey",
                  "removeKeyButton", "addKeyButton", "resetKeysButton"}) {
                for (QQuickItem* item : FindAll(row, name)) {
                    if (item->isVisible() && item->width() > 0) {
                        rects.append(InPage(*window, item));
                    }
                }
            }
            for (qsizetype a = 0; a < rects.size(); ++a) {
                for (qsizetype b = a + 1; b < rects.size(); ++b) {
                    if (rects.at(a).intersects(rects.at(b))) {
                        return false;
                    }
                }
            }
            return rects.size() >= 7;
        };
        QTRY_VERIFY_WITH_TIMEOUT(nothingMeets(), TIMEOUT_MS);
        QQuickItem* remove =
            RemoveButtonOf(*window, HELLO, "Ctrl+Alt+Shift+Backspace");
        QQuickItem* add = ButtonOf(*window, HELLO, "addKeyButton");
        QVERIFY(remove != nullptr && add != nullptr);
        QVERIFY(!InPage(*window, remove).intersects(InPage(*window, add)));
        // The chip is inside the keys column: its × ends before "Add key".
        QVERIFY(InPage(*window, remove).right() <= InPage(*window, add).left());
        // The buttons keep the width they ask for: the room is not found by
        // shrinking them.
        QVERIFY(add->width() >= add->implicitWidth());
        QQuickItem* reset = ButtonOf(*window, HELLO, "resetKeysButton");
        QQuickItem* slot =
            FindAll(KeyRow(*window, HELLO), "resetKeysSlot").first();
        QVERIFY(reset->width() >= reset->implicitWidth());
        QVERIFY(slot->width() >= slot->implicitWidth());

        // The note of OTHER is wider than its keys column, and wraps inside
        // it: it does not run under "Add key".
        const QList<QQuickItem*> notes =
            FindAll(KeyRow(*window, OTHER), "keymapHeld");
        QVERIFY(notes.size() == 1);
        QQuickItem* note = notes.first();
        QQuickItem* otherAdd = ButtonOf(*window, OTHER, "addKeyButton");
        QVERIFY(otherAdd != nullptr);
        // The scene is the one the test means: the note does not fit on a line.
        QVERIFY(note->implicitWidth() > note->parentItem()->width());
        QTRY_VERIFY_WITH_TIMEOUT(note->width() <= note->parentItem()->width() &&
                                     note->property("lineCount").toInt() > 1,
                                 TIMEOUT_MS);
        QVERIFY(!InPage(*window, note).intersects(InPage(*window, otherAdd)));
        QVERIFY(InPage(*window, note).right() <=
                InPage(*window, otherAdd).left());

        Click(*window, [&] {
            return RemoveButtonOf(*window, HELLO, "Ctrl+Alt+Shift+Backspace");
        });
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);
    }

    // A key of a row for any panel that a key of a panel type has too is
    // marked on the row, with the panel and the command that has it there; the
    // rows whose keys nothing shadows have no mark.
    void AKeyShadowedByAPanelKeyIsMarkedOnItsRow() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(
            KeymapPath(),
            QByteArray(
                R"([{"key": "Ctrl+Alt+J", "when": "sessions.list", "command": "settings-fixture.other"}])"
                "\n")));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(
            ShadowNotes(*window, HELLO),
            QStringList{"Ctrl+Alt+J is shadowed in sessions.list by Other"},
            TIMEOUT_MS);
        // OTHER's first row has its own key of the plugin, which nobody
        // shadows; its row for the panel type holds the shadowing key.
        QVERIFY(ShadowNotes(*window, OTHER).isEmpty());
        QQuickItem* note =
            FindAll(KeyRow(*window, HELLO), "keymapShadowed").first();
        QVERIFY(note->isVisible());
    }

    // The keys are compared by what they mean, not as written: Ctrl+Shift+=
    // of a row is shadowed by Ctrl++ of a panel type.
    void AKeyShadowedInAnotherSpellingIsMarked() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(
            KeymapPath(),
            QByteArray(
                R"([{"key": "Ctrl+Shift+=", "command": "settings-fixture.hello"},
                    {"key": "Ctrl++", "when": "terminal.view", "command": "settings-fixture.other"}])"
                "\n")));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(
            ShadowNotes(*window, HELLO),
            QStringList{"Ctrl+Shift+= is shadowed in terminal.view by Other"},
            TIMEOUT_MS);
    }

    // A key of a row that a key of the same command has for a panel type is
    // not shadowed: the command runs either way. Another row's shadow is the
    // barrier that the page has been computed.
    void AKeyOfTheSameCommandInAPanelShadowsNothing() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(
            KeymapPath(),
            QByteArray(
                R"([{"key": "Ctrl+Alt+J", "when": "sessions.list", "command": "settings-fixture.hello"},
                    {"key": "Ctrl+Alt+O", "when": "terminal.view", "command": "settings-fixture.hello"}])"
                "\n")));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(
            ShadowNotes(*window, OTHER),
            QStringList{"Ctrl+Alt+O is shadowed in terminal.view by Hello"},
            TIMEOUT_MS);
        QVERIFY(ShadowNotes(*window, HELLO).isEmpty());
    }

    // The window on the Keys page with the keymap.json of the test. HELLO has
    // its key of the plugin (Ctrl+Alt+J) and those of the file, which takes
    // Reset with it; OTHER has the one of its plugin and no Reset. `keys` are
    // those of HELLO, sorted. Null when the page does not come to be so.
    std::unique_ptr<SettingsWindow> OpenKeysOf(const QByteArray& keymap,
                                               const QStringList& keys) {
        KeymapEdited_ = true;
        if (!Daemon_->Stop()) {
            return nullptr;
        }
        if (!WriteFile(KeymapPath(), keymap) || !StartDaemon()) {
            return nullptr;
        }
        auto window = OpenWindow();
        if (!window) {
            return nullptr;
        }
        Choose(*window, "keys");
        const auto shown = [&] {
            return KeysOf(*window, HELLO) == keys &&
                   window->FindAll("keymapRow").size() == 2 &&
                   ButtonOf(*window, HELLO, "resetKeysButton") != nullptr &&
                   ButtonOf(*window, HELLO, "resetKeysButton")->isVisible() &&
                   ButtonOf(*window, OTHER, "resetKeysButton") != nullptr &&
                   !ButtonOf(*window, OTHER, "resetKeysButton")->isVisible();
        };
        if (!QTest::qWaitFor(shown, TIMEOUT_MS)) {
            return nullptr;
        }
        WaitForLeastSize(*window);
        return window;
    }

    // Ctrl+Shift+= and Ctrl+- besides the key of the plugin.
    std::unique_ptr<SettingsWindow> OpenKeysWithManyKeys() {
        return OpenKeysOf(
            R"([{"key": "Ctrl+Shift+=", "command": "settings-fixture.hello"},)"
            R"( {"key": "Ctrl+-", "command": "settings-fixture.hello"}])"
            "\n",
            {"Ctrl+-", "Ctrl+Alt+J", "Ctrl+Shift+="});
    }

    // The keys of a binding, each in its keycap, in the order they stand.
    static QStringList CapsOf(QQuickItem* key) {
        QStringList caps;
        for (QQuickItem* cap : FindAll(key, "keycap")) {
            caps.append(cap->property("text").toString());
        }
        return caps;
    }

    // The "+" between the keycaps of a binding that are shown.
    static QList<QQuickItem*> PlusesOf(QQuickItem* key) {
        QList<QQuickItem*> shown;
        for (QQuickItem* plus : FindAll(key, "keymapPlus")) {
            if (plus->isVisible()) {
                shown.append(plus);
            }
        }
        return shown;
    }

    // The binding of a row with this text, null when there is none.
    static QQuickItem* KeyOf(const SettingsWindow& window,
                             const QString& command, const QString& chord) {
        for (QQuickItem* key : FindAll(KeyRow(window, command), "keymapKey")) {
            if (key->property("text") == chord) {
                return key;
            }
        }
        return nullptr;
    }

    // Add key ends at the same x in every row, with Reset shown in the row
    // (HELLO) and without it (OTHER): the slot of Reset is the last thing of
    // the row, at the right edge of the page, and Add key stands left of it,
    // clear of the keys.
    void TheButtonsStandAtTheRightEdgeOfThePage() {
        auto window = OpenKeysWithManyKeys();
        QVERIFY(window);
        QQuickItem* page = window->Find("keysPage");
        for (const int width : {MinimumWidth(*window), 1100}) {
            ResizeWindow(*window, QSize(width, 700));
            const auto atTheEdge = [&] {
                QQuickItem* helloAdd = ButtonOf(*window, HELLO, "addKeyButton");
                QQuickItem* otherAdd = ButtonOf(*window, OTHER, "addKeyButton");
                QQuickItem* helloSlot =
                    ButtonOf(*window, HELLO, "resetKeysSlot");
                QQuickItem* otherSlot =
                    ButtonOf(*window, OTHER, "resetKeysSlot");
                if (helloAdd == nullptr || otherAdd == nullptr ||
                    helloSlot == nullptr || otherSlot == nullptr) {
                    return false;
                }
                return InPage(*window, helloAdd).right() <=
                           InPage(*window, helloSlot).left() &&
                       qFuzzyCompare(InPage(*window, helloSlot).x() + 1,
                                     InPage(*window, otherSlot).x() + 1) &&
                       qFuzzyCompare(InPage(*window, helloAdd).x() + 1,
                                     InPage(*window, otherAdd).x() + 1) &&
                       InPage(*window, helloSlot).right() <= page->width();
            };
            QTRY_VERIFY_WITH_TIMEOUT(atTheEdge(), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(RowsAreInColumns(*window), TIMEOUT_MS);

            // Reset is right of Add key and clear of every key of its row.
            QQuickItem* reset = ButtonOf(*window, HELLO, "resetKeysButton");
            QQuickItem* add = ButtonOf(*window, HELLO, "addKeyButton");
            QVERIFY(InPage(*window, add).right() <=
                    InPage(*window, reset).left());
            for (const char* name :
                 {"keymapKey", "keymapChanged", "removeKeyButton"}) {
                for (QQuickItem* item : FindAll(KeyRow(*window, HELLO), name)) {
                    QVERIFY2(!InPage(*window, item)
                                  .intersects(InPage(*window, reset)),
                             name);
                    QVERIFY2(
                        !InPage(*window, item).intersects(InPage(*window, add)),
                        name);
                }
            }
        }

        // With the room the title is not cut: the text has the whole width
        // it needs (and no more, so that the mark of a changed row stands
        // right after it).
        ResizeWindow(*window, QSize(1800, 700));
        QQuickItem* title =
            FindAll(KeyRow(*window, HELLO), "keymapTitle").first();
        QTRY_VERIFY_WITH_TIMEOUT(title->implicitWidth() > 0 &&
                                     std::abs(InPage(*window, title).width() -
                                              title->implicitWidth()) <= 1,
                                 TIMEOUT_MS);
    }

    // Reset that goes away (the keys are as the plugin has them) does not
    // move Add key.
    void ResetGoingAwayDoesNotMoveAddKey() {
        auto window = OpenKeysWithManyKeys();
        QVERIFY(window);
        ResizeWindow(*window,
                     QSize(std::max(MinimumWidth(*window), 1300), 700));
        QQuickItem* page = window->Find("keysPage");
        // The page has the room of the window (the window is 1300 wide, the
        // list of the categories and the margins take the rest).
        QTRY_VERIFY_WITH_TIMEOUT(
            page->width() > 1000 && RowsAreInColumns(*window), TIMEOUT_MS);
        const qreal before =
            InPage(*window, ButtonOf(*window, HELLO, "addKeyButton")).x();
        ClickInRow(*window, HELLO, "resetKeysButton");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            !ButtonOf(*window, HELLO, "resetKeysButton")->isVisible(),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(RowsAreInColumns(*window), TIMEOUT_MS);
        QCOMPARE(InPage(*window, ButtonOf(*window, HELLO, "addKeyButton")).x(),
                 before);
        QVERIFY(
            InPage(*window, ButtonOf(*window, HELLO, "addKeyButton")).right() <=
            InPage(*window, ButtonOf(*window, HELLO, "resetKeysSlot")).left());
    }

    // A binding is a keycap for each of its keys with a "+" between two, the
    // keys "+" and "-" among them; it keeps the text of the whole key, and
    // the button that takes it off is still one for the binding.
    void AKeyIsDrawnAsKeycaps() {
        auto window = OpenKeysWithManyKeys();
        QVERIFY(window);
        const auto capsAre = [&](const QString& chord,
                                 const QStringList& caps) {
            QQuickItem* key = KeyOf(*window, HELLO, chord);
            if (key == nullptr || CapsOf(key) != caps ||
                PlusesOf(key).size() != caps.size() - 1) {
                return false;
            }
            // The plus is between the keycaps, in the order of the key.
            const QList<QQuickItem*> cells = FindAll(key, "keycap");
            const QList<QQuickItem*> pluses = PlusesOf(key);
            for (qsizetype at = 0; at < pluses.size(); ++at) {
                const QRectF plus = InPage(*window, pluses.at(at));
                if (InPage(*window, cells.at(at)).right() > plus.left() ||
                    plus.right() > InPage(*window, cells.at(at + 1)).left()) {
                    return false;
                }
            }
            return key->property("text") == chord;
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            capsAre("Ctrl+Shift+=", {"Ctrl", "Shift", "="}), TIMEOUT_MS);
        QVERIFY(capsAre("Ctrl+-", {"Ctrl", "-"}));
        QVERIFY(capsAre("Ctrl+Alt+J", {"Ctrl", "Alt", "J"}));
        // One mark of the row, and one × for each of the three bindings, not
        // for each keycap.
        qsizetype marks = 0;
        for (QQuickItem* mark :
             FindAll(KeyRow(*window, HELLO), "keymapChanged")) {
            marks += mark->isVisible() ? 1 : 0;
        }
        QCOMPARE(marks, 1);
        QCOMPARE(FindAll(KeyRow(*window, HELLO), "removeKeyButton").size(), 3);

        Click(*window,
              [&] { return RemoveButtonOf(*window, HELLO, "Ctrl+Shift+="); });
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+-", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
    }

    // The key "+" is a keycap of its own, after the "+" that separates.
    void ThePlusKeyIsAKeycap() {
        auto window = OpenKeysOf(
            R"([{"key": "Ctrl++", "command": "settings-fixture.hello"}])"
            "\n",
            {"Ctrl++", "Ctrl+Alt+J"});
        QVERIFY(window);
        QQuickItem* key = KeyOf(*window, HELLO, "Ctrl++");
        QVERIFY(key != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(CapsOf(key), (QStringList{"Ctrl", "+"}),
                                  TIMEOUT_MS);
        QCOMPARE(PlusesOf(key).size(), 1);
        Click(*window,
              [&] { return RemoveButtonOf(*window, HELLO, "Ctrl++"); });
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);
    }

    // The name that a reader of the screen gets for an item.
    static QString NameOf(QQuickItem* item) {
        QAccessibleInterface* face =
            QAccessible::queryAccessibleInterface(item);
        return face == nullptr ? QString() : face->text(QAccessible::Name);
    }

    // "Add key" and Reset are pictures, not words, and keep their names for
    // the reader of the screen and a tip with the words.
    void TheButtonsAreIcons() {
        auto window = OpenKeysWithManyKeys();
        QVERIFY(window);
        for (const QString& command : {HELLO, OTHER}) {
            QQuickItem* add = ButtonOf(*window, command, "addKeyButton");
            QVERIFY(add != nullptr);
            QCOMPARE(add->property("text").toString(), QString());
            QCOMPARE(add->width(), 28.0);
            QCOMPARE(add->height(), 28.0);
            QCOMPARE(add->property("tip").toString(), QString("Add key"));
            QVERIFY(NameOf(add).startsWith("Add a key to "));
            const QList<QQuickItem*> pictures =
                FindAll(add, "addKeyButtonIcon");
            QVERIFY(pictures.size() == 1);
            QTRY_COMPARE_WITH_TIMEOUT(
                pictures.first()->property("status").toInt(), 1, TIMEOUT_MS);
        }
        QQuickItem* reset = ButtonOf(*window, HELLO, "resetKeysButton");
        QCOMPARE(reset->property("text").toString(), QString());
        QCOMPARE(reset->width(), 28.0);
        QCOMPARE(reset->height(), 28.0);
        QCOMPARE(reset->property("tip").toString(),
                 QString("Reset to default keys"));
        QVERIFY(NameOf(reset).startsWith("Reset the keys of "));
        const QList<QQuickItem*> pictures =
            FindAll(reset, "resetKeysButtonIcon");
        QVERIFY(pictures.size() == 1);
        QTRY_COMPARE_WITH_TIMEOUT(pictures.first()->property("status").toInt(),
                                  1, TIMEOUT_MS);
    }

    // The page with keys of the user's and Reset, for a person to look at
    // (ROOST_TEST_SNAPSHOTS names the directory; without it nothing is saved).
    void TheKeysPageIsDrawn() {
        auto window = OpenKeysWithManyKeys();
        QVERIFY(window);
        ResizeWindow(*window, QSize(std::max(MinimumWidth(*window), 900), 420));
        QTRY_VERIFY_WITH_TIMEOUT(RowsAreInColumns(*window), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "keys"));
    }

    // A key of the user's that is wider than every chip raises the least
    // width of the window, and the chip is not under the buttons at it.
    void TheLeastWidthFollowsAKeyAddedLater() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        WaitForLeastSize(*window);
        // The least width of the page, not of the window: with the buttons
        // as small as they are, another page may ask for more.
        const auto leastOfPage = [&] {
            return window->Find("keysPage")->property("leastWidth").toInt();
        };
        const int before = leastOfPage();

        // A long key, made as the user makes it: in the dialog of "Add key".
        QVERIFY(OpenCapture(*window, OTHER));
        QTest::keyClick(window->Window(), Qt::Key_Backspace,
                        CTRL | Qt::AltModifier | Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            KeysOf(*window, OTHER),
            (QStringList{"Ctrl+Alt+O", "Ctrl+Alt+Shift+Backspace"}),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(leastOfPage() > before, TIMEOUT_MS);

        ResizeWindow(*window,
                     QSize(MinimumWidth(*window), MinimumHeight(*window)));
        QTRY_VERIFY_WITH_TIMEOUT(
            RemoveButtonOf(*window, OTHER, "Ctrl+Alt+Shift+Backspace") !=
                    nullptr &&
                ButtonOf(*window, OTHER, "addKeyButton") != nullptr,
            TIMEOUT_MS);
        const auto chipIsClear = [&] {
            QQuickItem* remove =
                RemoveButtonOf(*window, OTHER, "Ctrl+Alt+Shift+Backspace");
            QQuickItem* add = ButtonOf(*window, OTHER, "addKeyButton");
            QQuickItem* reset = ButtonOf(*window, OTHER, "resetKeysButton");
            return remove != nullptr && add != nullptr && reset != nullptr &&
                   add->width() >= add->implicitWidth() &&
                   reset->width() >= reset->implicitWidth() &&
                   InPage(*window, remove).right() <=
                       InPage(*window, add).left() &&
                   InPage(*window, add).right() <=
                       InPage(*window, reset).left();
        };
        QTRY_VERIFY_WITH_TIMEOUT(chipIsClear(), TIMEOUT_MS);
    }

    // The row of a plugin on the Plugins page, null when there is none.
    static QQuickItem* PluginRow(const SettingsWindow& window,
                                 const QString& id) {
        for (QQuickItem* row : window.FindAll("pluginRow")) {
            if (row->property("modelData").toString() == id) {
                return row;
            }
        }
        return nullptr;
    }

    // The switch of a plugin's row, null when there is none.
    static QQuickItem* PluginSwitch(const SettingsWindow& window,
                                    const QString& id) {
        QQuickItem* row = PluginRow(window, id);
        return row == nullptr ? nullptr : FindItem(row, "pluginSwitch");
    }

    // The ids of the rows, in the order shown.
    static QStringList PluginRows(const SettingsWindow& window) {
        QStringList ids;
        for (QQuickItem* row : window.FindAll("pluginRow")) {
            ids.append(row->property("modelData").toString());
        }
        return ids;
    }

    // What the page says about the change that waits for a restart: empty
    // while the note is not shown.
    static QString RestartNote(const SettingsWindow& window) {
        QQuickItem* callout = window.Find("pluginsRestartCallout");
        QQuickItem* note = window.Find("pluginsRestartText");
        return callout != nullptr && callout->isVisible() && note != nullptr
                   ? note->property("text").toString()
                   : QString();
    }

    // What a row says under its switch: empty while the line is not shown.
    static QString RowNote(const SettingsWindow& window, const QString& id) {
        QQuickItem* row = PluginRow(window, id);
        QQuickItem* note =
            row == nullptr ? nullptr : FindItem(row, "pluginNote");
        return note != nullptr && note->isVisible()
                   ? note->property("text").toString()
                   : QString();
    }

    // roostd with `alpha` ("Zulu Tools", on) and `beta` ("Able Beta", off by
    // the file), and the window on the plugins page with both rows.
    std::unique_ptr<SettingsWindow> OpenAlphaAndBeta() {
        if (!Daemon_->Stop()) {
            return nullptr;
        }
        if (!AddPlugin(*Daemon_, "alpha", QString(), {}, QJsonValue::Undefined,
                       "Zulu Tools") ||
            !AddPlugin(*Daemon_, "beta", QString(), {}, QJsonValue::Undefined,
                       "Able Beta") ||
            !WriteFile(Daemon_->ConfigPath() + "/settings.json",
                       R"({"plugins": {"disabled": ["beta"]}})") ||
            !StartDaemon()) {
            return nullptr;
        }
        auto window = OpenWindow();
        if (!window) {
            return nullptr;
        }
        Choose(*window, "plugins");
        return window;
    }

    // roostd again, with plugins `alpha` and `beta` and `shell` (manifests
    // only) next to the fixture, and the document `settings` as given.
    bool RestartWithPlugins(const QByteArray& settings) {
        if (!Daemon_->Stop()) {
            return false;
        }
        for (const QString& id : {"alpha", "beta", "shell"}) {
            if (!AddPlugin(*Daemon_, id, QString(), {})) {
                return false;
            }
        }
        return WriteFile(Daemon_->ConfigPath() + "/settings.json", settings) &&
               StartDaemon();
    }

    // The loaded plugins and the ones that `plugins.disabled` skipped are
    // the rows of the Plugins page, by id, each with its switch: on for the
    // loaded ones, off for the skipped one; an id of no installed plugin
    // has no row.
    void ThePluginsPageListsTheLoadedAndTheSkippedPlugins() {
        QVERIFY(RestartWithPlugins(
            R"({"uiFontSize": 14, "plugins": {"disabled": ["beta", "gone"]}})"));
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_COMPARE_WITH_TIMEOUT(
            PluginRows(*window),
            (QStringList{"alpha", "beta", FIXTURE, "shell"}), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            PluginSwitch(*window, "alpha")->property("checked").toBool() &&
                !PluginSwitch(*window, "beta")->property("checked").toBool() &&
                PluginSwitch(*window, FIXTURE)->property("checked").toBool(),
            TIMEOUT_MS);
        // The running set is the document: nothing waits for a restart.
        QVERIFY(RestartNote(*window).isEmpty());
        QVERIFY(RowNote(*window, "beta").isEmpty());
        QVERIFY(testing::SaveSnapshot(window->Window(), "plugins-page"));
    }

    // A row with only a name (no id under it, no note) is as high as its least:
    // the taller of the title line and the reset slot, and the padding of the
    // row. The switch, the empty help and the empty footer take no more.
    void ANameOnlyPluginRowIsAsHighAsItsLeast() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(!PluginRows(*window).isEmpty(), TIMEOUT_MS);
        int checked = 0;
        for (QQuickItem* row : window->FindAll("pluginRow")) {
            if (!row->isVisible() ||
                !FindItem(row, "pluginId")
                     ->property("text")
                     .toString()
                     .isEmpty() ||
                !FindItem(row, "pluginNote")
                     ->property("text")
                     .toString()
                     .isEmpty()) {
                continue;
            }
            // The least: the taller of the title line and the slot of the reset
            // button (kept while the button is not shown), with the padding.
            const QQuickItem* title = FindItem(row, "pluginName");
            const QQuickItem* slot = FindItem(row, "settingResetSlot");
            QTRY_COMPARE_WITH_TIMEOUT(
                row->height(),
                std::ceil(std::max(title->height(), slot->height()) +
                          2 * row->property("padding").toReal()),
                TIMEOUT_MS);
            ++checked;
        }
        QVERIFY(checked > 0);
    }

    // A row shows the name of the manifest and, under it in the muted style,
    // the id when it differs; a plugin with no name shows the id alone. The
    // rows are sorted by name, a skipped plugin by the name that its manifest
    // has (`disabledNames`).
    void ThePluginsPageShowsTheNamesAndSortsByThem() {
        if (!Daemon_->Stop()) {
            QFAIL("roostd did not stop");
        }
        QVERIFY(AddPlugin(*Daemon_, "alpha", QString(), {},
                          QJsonValue::Undefined, "Zulu Tools"));
        QVERIFY(AddPlugin(*Daemon_, "beta", QString(), {},
                          QJsonValue::Undefined, "Able Beta"));
        QVERIFY(AddPlugin(*Daemon_, "shell", QString(), {},
                          QJsonValue::Undefined, "Shell"));
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"plugins": {"disabled": ["beta"]}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        // By name: "Able Beta" (beta, skipped), the fixture (its id, no name)
        // between "Able" and "Shell", then "Shell", "Zulu Tools".
        QTRY_COMPARE_WITH_TIMEOUT(
            PluginRows(*window),
            (QStringList{"beta", FIXTURE, "shell", "alpha"}), TIMEOUT_MS);

        const auto text = [&](const QString& id, const char* object) {
            QQuickItem* item = FindItem(PluginRow(*window, id), object);
            return item == nullptr ? QString()
                                   : item->property("text").toString();
        };
        const auto shown = [&](const QString& id) {
            QQuickItem* item = FindItem(PluginRow(*window, id), "pluginId");
            return item != nullptr && item->isVisible();
        };
        QCOMPARE(text("alpha", "pluginName"), QString("Zulu Tools"));
        QCOMPARE(text("alpha", "pluginId"), QString("alpha"));
        QVERIFY(shown("alpha"));
        QCOMPARE(text("beta", "pluginName"), QString("Able Beta"));
        QCOMPARE(text("beta", "pluginId"), QString("beta"));
        QVERIFY(shown("beta"));
        // "Shell" differs from "shell" in case only: the id is not said twice.
        QCOMPARE(text("shell", "pluginName"), QString("Shell"));
        QVERIFY(!shown("shell"));
        // No name: the id is the name and is not said twice.
        QCOMPARE(text(FIXTURE, "pluginName"), FIXTURE);
        QVERIFY(!shown(FIXTURE));
        // The muted token of the theme, as the other lines under a row.
        QQuickItem* id = FindItem(PluginRow(*window, "alpha"), "pluginId");
        QCOMPARE(id->property("color").value<QColor>(),
                 window->Singleton->theme()->textMuted());
        QVERIFY(testing::SaveSnapshot(window->Window(), "plugins-names"));
    }

    // A plugin that says `experimental: true` has a muted mark in its row; one
    // that does not has none.
    void APluginRowShowsTheExperimentalMarkOnlyForAnExperimentalPlugin() {
        if (!Daemon_->Stop()) {
            QFAIL("roostd did not stop");
        }
        QVERIFY(AddPlugin(*Daemon_, "alpha", QString(), {},
                          QJsonValue::Undefined, QString(), true));
        QVERIFY(AddPlugin(*Daemon_, "beta", QString(), {}));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(PluginRows(*window).contains("alpha") &&
                                     PluginRows(*window).contains("beta"),
                                 TIMEOUT_MS);
        QQuickItem* mark =
            FindItem(PluginRow(*window, "alpha"), "pluginExperimental");
        QVERIFY(mark != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(mark->isVisible(), TIMEOUT_MS);
        QCOMPARE(mark->property("text").toString(), QString("experimental"));
        QCOMPARE(mark->property("color").value<QColor>(),
                 window->Singleton->theme()->textMuted());
        QQuickItem* none =
            FindItem(PluginRow(*window, "beta"), "pluginExperimental");
        QVERIFY(none != nullptr);
        QVERIFY(!none->isVisible());
        QVERIFY(
            testing::SaveSnapshot(window->Window(), "plugins-experimental"));
    }

    // A plugin that roostd skipped (`plugins.disabled`) keeps the mark: the
    // answer says it in `disabledExperimental`.
    void ADisabledExperimentalPluginKeepsTheMarkInItsRow() {
        if (!Daemon_->Stop()) {
            QFAIL("roostd did not stop");
        }
        QVERIFY(AddPlugin(*Daemon_, "alpha", QString(), {},
                          QJsonValue::Undefined, QString(), true));
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"plugins": {"disabled": ["alpha"]}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(PluginRows(*window).contains("alpha"),
                                 TIMEOUT_MS);
        QQuickItem* mark =
            FindItem(PluginRow(*window, "alpha"), "pluginExperimental");
        QVERIFY(mark != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(mark->isVisible(), TIMEOUT_MS);
    }

    // The page of the built plugin chat (#804): one switch, off without a
    // key, that writes `settings.openInChat` of the plugin's document and
    // follows it from another window. The plugin is experimental, so the side
    // list marks the page.
    void TheChatPageHasTheSwitchThatWritesItsKey() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddBuiltIn(*Daemon_, "chat"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryTitles(*window).contains("Chat"),
                                 TIMEOUT_MS);
        Choose(*window, "plugin:chat");
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("openInChatSwitch") != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* check = window->Find("openInChatSwitch");
        // The name is the title of the row, not a text of the switch.
        QStringList titles;
        for (const QQuickItem* title : window->FindAll("settingTitle")) {
            titles.append(title->property("text").toString());
        }
        QVERIFY(titles.contains("Open sessions in the chat"));
        // No key is the default: the TUI.
        QVERIFY(!check->property("checked").toBool());
        QVERIFY(testing::SaveSnapshot(window->Window(), "off"));

        Click(*window, check);
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("chat"),
            (QJsonObject{{"settings", QJsonObject{{"openInChat", true}}}}),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(check->property("checked").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "on"));
        // Another window hears it, and shows it.
        auto other = OpenWindow();
        QVERIFY(other);
        Choose(*other, "plugin:chat");
        QTRY_VERIFY_WITH_TIMEOUT(other->Find("openInChatSwitch") != nullptr,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            other->Find("openInChatSwitch")->property("checked").toBool(),
            TIMEOUT_MS);

        Click(*window, check);
        QTRY_COMPARE_WITH_TIMEOUT(Document("chat").value("settings").toObject(),
                                  (QJsonObject{{"openInChat", false}}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            !other->Find("openInChatSwitch")->property("checked").toBool(),
            TIMEOUT_MS);
    }

    // The second switch of the page Chat: `settings.expandThoughts`, off
    // without a key, written beside the other key, reset to off, and followed
    // from the document.
    void TheChatPageHasTheSwitchThatExpandsThoughts() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddBuiltIn(*Daemon_, "chat"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryTitles(*window).contains("Chat"),
                                 TIMEOUT_MS);
        Choose(*window, "plugin:chat");
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("expandThoughtsSwitch") != nullptr, TIMEOUT_MS);
        QQuickItem* check = window->Find("expandThoughtsSwitch");
        QQuickItem* reset = window->Find("expandThoughtsReset");
        QVERIFY(reset);
        QVERIFY(!check->property("checked").toBool());
        QVERIFY(!reset->isVisible());

        Click(*window, window->Find("openInChatSwitch"));
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("openInChatSwitch")->property("checked").toBool(),
            TIMEOUT_MS);
        check->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(check->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("chat").value("settings").toObject(),
            (QJsonObject{{"openInChat", true}, {"expandThoughts", true}}),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            check->property("checked").toBool() && reset->isVisible(),
            TIMEOUT_MS);

        Click(*window, reset);
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("chat").value("settings").toObject(),
            (QJsonObject{{"openInChat", true}, {"expandThoughts", false}}),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!check->property("checked").toBool(),
                                 TIMEOUT_MS);
        QCOMPARE(Focused(*window), check);

        // A change of the document from elsewhere is shown.
        const QFuture<rpc::Result> writing = window->Api->Store().Set(
            "chat",
            QJsonObject{{"settings", QJsonObject{{"expandThoughts", true}}}});
        QVERIFY(WaitFor(writing));
        QTRY_VERIFY_WITH_TIMEOUT(check->property("checked").toBool(),
                                 TIMEOUT_MS);
    }

    // The third switch of the page Chat: `settings.claudeStatusLine`, off
    // without a key, written and reset.
    void TheChatPageHasTheSwitchOfClaudeCodesStatusLine() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddBuiltIn(*Daemon_, "chat"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryTitles(*window).contains("Chat"),
                                 TIMEOUT_MS);
        Choose(*window, "plugin:chat");
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("claudeStatusLineSwitch") != nullptr, TIMEOUT_MS);
        QQuickItem* check = window->Find("claudeStatusLineSwitch");
        QQuickItem* reset = window->Find("claudeStatusLineReset");
        QVERIFY(reset);
        QVERIFY(!check->property("checked").toBool());
        QVERIFY(!reset->isVisible());

        check->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(check->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(Document("chat").value("settings").toObject(),
                                  (QJsonObject{{"claudeStatusLine", true}}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            check->property("checked").toBool() && reset->isVisible(),
            TIMEOUT_MS);

        Click(*window, reset);
        QTRY_COMPARE_WITH_TIMEOUT(Document("chat").value("settings").toObject(),
                                  (QJsonObject{{"claudeStatusLine", false}}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!check->property("checked").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "chat_settings"));
    }

    // The reset of a plugin's page: "Modified" shows with the change, the reset
    // brings the default back (the document too), and the keyboard goes to the
    // control of the row when the button had it.
    void TheResetOfAPluginPageReturnsTheDefaultAndTheKeyboard() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddBuiltIn(*Daemon_, "chat"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryTitles(*window).contains("Chat"),
                                 TIMEOUT_MS);
        Choose(*window, "plugin:chat");
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("openInChatSwitch") != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* check = window->Find("openInChatSwitch");
        QQuickItem* reset = window->Find("openInChatReset");
        QVERIFY(reset);
        // The row of the switch: its "Modified" is the one that is shown.
        const auto modifiedShown = [&] {
            for (const QQuickItem* mark : window->FindAll("settingModified")) {
                if (mark->isVisible() &&
                    mark->property("text").toString() == "Modified") {
                    return true;
                }
            }
            return false;
        };
        QVERIFY(!modifiedShown());
        QVERIFY(!reset->isVisible());

        Click(*window, check);
        QTRY_VERIFY_WITH_TIMEOUT(check->property("checked").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(modifiedShown() && reset->isVisible(),
                                 TIMEOUT_MS);

        Click(*window, reset);
        QTRY_VERIFY_WITH_TIMEOUT(!check->property("checked").toBool(),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Document("chat").value("settings").toObject(),
                                  (QJsonObject{{"openInChat", false}}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!modifiedShown() && !reset->isVisible(),
                                 TIMEOUT_MS);
        QCOMPARE(Focused(*window), check);
    }

    // The section "Claude ACP adapter" of the page Chat asks the question of
    // the download that the panel used to ask, and answers with the command
    // setup of the backend.
    void TheChatPageAsksForTheAdapterAndAnswersWithSetup() {
        QVERIFY(StartWithClaude({{"state", "consent"},
                                 {"adapterVersion", "0.117.1"},
                                 {"downloadBytes", 184510405}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(
            AdapterText(*window),
            QString::fromUtf8("Chat reads Claude sessions with the Claude ACP "
                              "adapter. roost downloads it once from GitHub "
                              "(184 MB). The terminal works without it."),
            TIMEOUT_MS);
        // The share of a download changes in place: tabular figures.
        QCOMPARE(window->Find("chatAdapterText")
                     ->property("font")
                     .value<QFont>()
                     .featureValue(QFont::Tag("tnum")),
                 1U);
        QCOMPARE(window->Find("chatAdapterPrimary")->property("text"),
                 QVariant("Download"));
        QCOMPARE(window->Find("chatAdapterDecline")->property("text"),
                 QVariant("Don't Download"));
        QVERIFY(testing::SaveSnapshot(window->Window(), "consent"));

        Click(*window, window->Find("chatAdapterPrimary"));
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "setup").size(), 1, TIMEOUT_MS);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "setup")
                     .last()
                     .value("args")
                     .toObject(),
                 (QJsonObject{{"allow", true}}));
        // The reply of setup frees the next press; the backend sends no event
        // when the runtime did not change.
        BackendBarrier(*window);
        Click(*window, window->Find("chatAdapterDecline"));
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "setup").size(), 2, TIMEOUT_MS);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "setup")
                     .last()
                     .value("args")
                     .toObject(),
                 (QJsonObject{{"allow", false}}));
    }

    // The row "Answer dialogs in the chat" shows what `claude plugin list`
    // says through the backend (dialogPlugin status), and Install and Remove
    // are one click each that run the command and show the state it reads
    // back. Nothing is run before the click.
    void TheChatPageInstallsAndRemovesThePluginOfTheDialogs() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        const auto answer = [this](const QJsonObject& dialogPlugin) {
            return testing::WriteChatAnswers(
                ClaudeDir(),
                {{"runtime",
                  QJsonObject{{"result", QJsonObject{{"state", "ready"}}}}},
                 {"dialogPlugin", QJsonObject{{"result", dialogPlugin}}}});
        };
        QVERIFY(answer({{"state", "absent"}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("chatDialogsAction") != nullptr &&
                window->Find("chatDialogsAction")->isVisible(),
            TIMEOUT_MS);
        QQuickItem* action = window->Find("chatDialogsAction");
        QCOMPARE(action->property("text"), QVariant("Install"));
        QVERIFY(window->Find("chatDialogsText")
                    ->property("text")
                    .toString()
                    .startsWith("Not installed."));
        QVERIFY(window->Find("chatDialogsText")
                    ->property("text")
                    .toString()
                    .contains("already running need a restart"));
        // Only the state was asked for.
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "dialogPlugin").size(), 1);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "dialogPlugin")
                     .last()
                     .value("args")
                     .toObject(),
                 (QJsonObject{{"action", "status"}}));
        QVERIFY(
            testing::SaveSnapshot(window->Window(), "dialogs-not-installed"));

        QVERIFY(answer({{"state", "installed"}}));
        Click(*window, action);
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "dialogPlugin").size(), 2,
            TIMEOUT_MS);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "dialogPlugin")
                     .last()
                     .value("args")
                     .toObject(),
                 (QJsonObject{{"action", "install"}}));
        QTRY_COMPARE_WITH_TIMEOUT(action->property("text"), QVariant("Remove"),
                                  TIMEOUT_MS);
        QVERIFY(window->Find("chatDialogsText")
                    ->property("text")
                    .toString()
                    .startsWith("Installed in Claude Code."));
        QVERIFY(testing::SaveSnapshot(window->Window(), "dialogs-installed"));

        // A step that failed is told, and the state is the one read back.
        QVERIFY(answer({{"state", "installed"},
                        {"problem", "plugin uninstall: no such plugin"}}));
        Click(*window, action);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("chatDialogsError")->isVisible() &&
                window->Find("chatDialogsError")
                    ->property("text")
                    .toString()
                    .contains("no such plugin"),
            TIMEOUT_MS);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "dialogPlugin")
                     .last()
                     .value("args")
                     .toObject(),
                 (QJsonObject{{"action", "remove"}}));
        QCOMPARE(action->property("text"), QVariant("Remove"));
    }

    // The button of the row stays enabled while its action runs, so the
    // keyboard stays on it: Enter shows the step in words, a second Enter is
    // ignored, and the answer finds the keyboard where it was.
    void TheDialogsButtonKeepsTheKeyboardWhileTheActionRuns() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        QTemporaryDir gateDir;
        QVERIFY(gateDir.isValid());
        const QString gate = gateDir.filePath("go");
        const auto answer = [this](const QJsonObject& dialogPlugin) {
            return testing::WriteChatAnswers(
                ClaudeDir(),
                {{"runtime",
                  QJsonObject{{"result", QJsonObject{{"state", "ready"}}}}},
                 {"dialogPlugin", dialogPlugin}});
        };
        QVERIFY(answer({{"result", QJsonObject{{"state", "absent"}}}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        const auto find = [&window] {
            return window->Find("chatDialogsAction");
        };
        QTRY_VERIFY_WITH_TIMEOUT(find() != nullptr && find()->isVisible() &&
                                     find()->property("text") == "Install",
                                 TIMEOUT_MS);
        // The install answers once the test lets it.
        QVERIFY(answer({{"result", QJsonObject{{"state", "installed"}}},
                        {"holdUntilFile", gate}}));
        PressOn(*window, find, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(find()->property("text"),
                                  QVariant(QString::fromUtf8("Installing…")),
                                  TIMEOUT_MS);
        QVERIFY(find()->isEnabled());
        QCOMPARE(Focused(*window), find());
        QTest::keyClick(window->Window(), Qt::Key_Return);

        QFile release(gate);
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_COMPARE_WITH_TIMEOUT(find()->property("text"), QVariant("Remove"),
                                  TIMEOUT_MS);
        // The backend answers in order: the echo is behind a second install, if
        // the second Enter had sent one.
        BackendBarrier(*window);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "dialogPlugin").size(), 2);
        QCOMPARE(Focused(*window), find());
    }

    // Installed, but the helper of its hook is gone (an AppImage of another
    // mount): not "Installed", and the button reinstalls.
    void ThePluginOfTheDialogsWithAMissingHelperNeedsAReinstall() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        QVERIFY(testing::WriteChatAnswers(
            ClaudeDir(),
            {{"runtime",
              QJsonObject{{"result", QJsonObject{{"state", "ready"}}}}},
             {"dialogPlugin",
              QJsonObject{{"result", QJsonObject{{"state", "stale"}}}}}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("chatDialogsAction") != nullptr &&
                window->Find("chatDialogsAction")->isVisible(),
            TIMEOUT_MS);
        QCOMPARE(window->Find("chatDialogsAction")->property("text"),
                 QVariant("Reinstall"));
        const QString text =
            window->Find("chatDialogsText")->property("text").toString();
        QVERIFY(text.startsWith(
            "Installed, but out of date or its helper is gone"));
        QVERIFY(text.contains("for all sessions"));
        QVERIFY(testing::SaveSnapshot(window->Window(), "dialogs-stale"));
        Click(*window, window->Find("chatDialogsAction"));
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "dialogPlugin")
                .last()
                .value("args")
                .toObject(),
            (QJsonObject{{"action", "install"}}), TIMEOUT_MS);
    }

    // The row "Show plan limits ..." says what the backend read from
    // settings.json: off, on, and no status line of the person's own. Only the
    // state was asked for; a click sends install or remove and shows the state
    // that comes back. Nothing here touches a real ~/.claude: the backend is
    // the fixture.
    void TheLimitsRowShowsTheRelayAndTurnsItOnAndOff() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        QVERIFY(AnswerLimits(LimitsResult("off", true)));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("chatLimitsAction") != nullptr &&
                window->Find("chatLimitsAction")->isVisible(),
            TIMEOUT_MS);
        QQuickItem* action = window->Find("chatLimitsAction");
        QCOMPARE(action->property("text"), QVariant("Turn On"));
        QVERIFY(action->isEnabled());
        const QString off = TextOf(*window, "chatLimitsText");
        QVERIFY(off.startsWith("Off. Shows 5-hour and weekly limits"));
        QVERIFY(off.contains("so Claude Code also passes its input to roost"));
        QVERIFY(!off.contains("no status line"));
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "limitsRelay").size(), 1);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "limitsRelay")
                     .last()
                     .value("args")
                     .toObject(),
                 (QJsonObject{{"action", "status"}}));

        QVERIFY(AnswerLimits(LimitsResult("on", true)));
        Click(*window, action);
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "limitsRelay").size(), 2,
            TIMEOUT_MS);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "limitsRelay")
                     .last()
                     .value("args")
                     .toObject(),
                 (QJsonObject{{"action", "install"}}));
        QTRY_COMPARE_WITH_TIMEOUT(action->property("text"),
                                  QVariant("Turn Off"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            TextOf(*window, "chatLimitsText").startsWith("On. Shows"),
            TIMEOUT_MS);

        QVERIFY(AnswerLimits(LimitsResult("off", true)));
        Click(*window, action);
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "limitsRelay").size(), 3,
            TIMEOUT_MS);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "limitsRelay")
                     .last()
                     .value("args")
                     .toObject(),
                 (QJsonObject{{"action", "remove"}}));
        QTRY_COMPARE_WITH_TIMEOUT(action->property("text"), QVariant("Turn On"),
                                  TIMEOUT_MS);
        QVERIFY(!window->Find("chatLimitsError")->isVisible());
    }

    // No status line of the person's own: the text says what turning on costs.
    void TheLimitsRowWarnsThatThereIsNoStatusLineOfTheirOwn() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        QVERIFY(AnswerLimits(LimitsResult("off", false)));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            TextOf(*window, "chatLimitsText")
                .endsWith("Turning this on adds an empty status line, which "
                          "hides some of Claude Code's footer hints."),
            TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "own-line-none-off"));
    }

    // The relay is on over the empty line it made: the text says the line is
    // empty until Turn Off.
    void TheLimitsRowSaysTheEmptyStatusLineIsTheirsWhenOn() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        QVERIFY(AnswerLimits(LimitsResult("on", false)));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            TextOf(*window, "chatLimitsText")
                    .startsWith("On. Shows 5-hour and weekly limits") &&
                TextOf(*window, "chatLimitsText")
                    .endsWith("Claude Code's status line is empty and hides "
                              "some of its footer hints until you turn this "
                              "off."),
            TIMEOUT_MS);
        // An empty line is not one that "looks the same".
        QVERIFY(!TextOf(*window, "chatLimitsText").contains("looks the same"));
        QCOMPARE(window->Find("chatLimitsAction")->property("text"),
                 QVariant("Turn Off"));
        QVERIFY(testing::SaveSnapshot(window->Window(), "own-line-none-on"));
    }

    // A refusal stays in the footer, announced, until the next action; the
    // state does not change, and the button tries again.
    void TheLimitsRowKeepsTheErrorUntilTheNextAction() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        QVERIFY(AnswerLimits(LimitsResult("off", true)));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("chatLimitsAction") != nullptr &&
                window->Find("chatLimitsAction")->isVisible(),
            TIMEOUT_MS);
        QQuickItem* action = window->Find("chatLimitsAction");
        QVERIFY(AnswerLimits(
            LimitsError("settings.json changed while roost was editing it; "
                        "try again")));
        Click(*window, action);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("chatLimitsError")->isVisible() &&
                TextOf(*window, "chatLimitsError")
                    .startsWith("Could not turn on: settings.json changed"),
            TIMEOUT_MS);
        QCOMPARE(action->property("text"), QVariant("Turn On"));
        QVERIFY(action->isEnabled());
        QVERIFY(testing::SaveSnapshot(window->Window(), "error"));

        QVERIFY(AnswerLimits(LimitsResult("on", true)));
        Click(*window, action);
        // The click clears the footer before the call reaches the backend:
        // the answer (the new state) is what says the call was made.
        QTRY_COMPARE_WITH_TIMEOUT(action->property("text"),
                                  QVariant("Turn Off"), TIMEOUT_MS);
        QVERIFY(!window->Find("chatLimitsError")->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "limitsRelay").size(), 3,
            TIMEOUT_MS);
    }

    static QJsonObject LimitsInvalidJson() {
        return {
            {"error",
             QJsonObject{{"code", -32603},
                         {"message",
                          "/h/.claude/settings.json is not "
                          "valid JSON: unterminated object at "
                          "offset 9"},
                         {"data", QJsonObject{{"reason", "invalidJson"}}}}}};
    }

    // settings.json that is not JSON (the backend says so in `data.reason`):
    // the button becomes Check Again and stays enabled; it reads the file
    // again instead of sending Turn On.
    void TheLimitsRowOffersCheckAgainForABrokenSettingsFile() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        QVERIFY(AnswerLimits(LimitsInvalidJson()));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("chatLimitsError") != nullptr &&
                window->Find("chatLimitsError")->isVisible(),
            TIMEOUT_MS);
        QCOMPARE(TextOf(*window, "chatLimitsError"),
                 QString("Could not check the status line: "
                         "/h/.claude/settings.json is not valid JSON: "
                         "unterminated object at offset 9; fix the file, then "
                         "Check Again"));
        QQuickItem* action = window->Find("chatLimitsAction");
        QCOMPARE(action->property("text"), QVariant("Check Again"));
        QVERIFY(action->isEnabled());
        QVERIFY(testing::SaveSnapshot(window->Window(), "broken-light"));
        QVERIFY(AnswerLimits(LimitsResult("off", true)));
        Click(*window, action);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Find("chatLimitsError")->isVisible(),
                                 TIMEOUT_MS);
        QCOMPARE(action->property("text"), QVariant("Turn On"));
        const auto calls = testing::ChatCalls(ClaudeDir(), "limitsRelay");
        QCOMPARE(calls.size(), 2);
        QCOMPARE(calls.last().value("args").toObject(),
                 (QJsonObject{{"action", "status"}}));
    }

    void TheLimitsRowOffersCheckAgainInTheDarkTheme() {
        const QString themeFile = WriteDarkTheme();
        QVERIFY(!themeFile.isEmpty());
        testing::ScopedEnv theme("ROOST_TEST_THEME_FILE", themeFile.toUtf8());
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"theme": "test"})"));
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        QVERIFY(AnswerLimits(LimitsInvalidJson()));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("chatLimitsError") != nullptr &&
                window->Find("chatLimitsError")->isVisible(),
            TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "broken-dark"));
    }

    // A message that only looks like the broken file is not the broken file:
    // the backend's `data.reason` decides.
    void ABrokenFileIsKnownByTheReasonOfTheBackendNotItsText() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        QVERIFY(AnswerLimits(LimitsResult("off", true)));
        auto window = OpenChatPage();
        QVERIFY(window);
        QQuickItem* action = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (action = window->Find("chatLimitsAction")) != nullptr &&
                action->isVisible(),
            TIMEOUT_MS);
        QVERIFY(AnswerLimits(LimitsError("x is not valid JSON: y")));
        Click(*window, action);
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("chatLimitsError")->isVisible(),
                                 TIMEOUT_MS);
        QCOMPARE(TextOf(*window, "chatLimitsError"),
                 QString("Could not turn on: x is not valid JSON: y"));
        QCOMPARE(action->property("text"), QVariant("Turn On"));
    }

    // The file is read each time the page is shown: it is fixed outside (the
    // person ran `/statusline`) and the page does not wait for a reconnect.
    void TheLimitsRowReadsTheFileAgainWhenThePageIsShownAgain() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        QVERIFY(AnswerLimits(LimitsInvalidJson()));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("chatLimitsError") != nullptr &&
                window->Find("chatLimitsError")->isVisible(),
            TIMEOUT_MS);
        QQuickItem* action = window->Find("chatLimitsAction");
        QCOMPARE(action->property("text"), QVariant("Check Again"));
        QVERIFY(AnswerLimits(LimitsResult("off", true)));
        Choose(*window, "appearance");
        Choose(*window, "plugin:chat");
        QTRY_VERIFY_WITH_TIMEOUT(!window->Find("chatLimitsError")->isVisible(),
                                 TIMEOUT_MS);
        QCOMPARE(window->Find("chatLimitsAction")->property("text"),
                 QVariant("Turn On"));
        QVERIFY(window->Find("chatLimitsAction")->isEnabled());
    }

    // The button is not turned off while the action runs (19-ux.md): the
    // word changes, the keyboard stays, a second Enter sends nothing.
    void TheLimitsButtonKeepsTheKeyboardWhileTheActionRuns() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        QVERIFY(AnswerLimits(LimitsResult("off", true)));
        auto window = OpenChatPage();
        QVERIFY(window);
        const auto find = [&] { return window->Find("chatLimitsAction"); };
        QJsonObject slow = LimitsResult("on", true);
        slow.insert("delayMs", 1500);
        QTRY_VERIFY_WITH_TIMEOUT(
            find() != nullptr && find()->isVisible() && find()->width() > 0,
            TIMEOUT_MS);
        QVERIFY(AnswerLimits(slow));
        PressOn(*window, find, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(find()->property("text"),
                                  QVariant(QString::fromUtf8("Turning On…")),
                                  TIMEOUT_MS);
        QVERIFY(find()->isEnabled());
        QCOMPARE(Focused(*window), find());
        QVERIFY(testing::SaveSnapshot(window->Window(), "turning-on"));
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(find()->property("text"),
                                  QVariant("Turn Off"), TIMEOUT_MS);
        QCOMPARE(Focused(*window), find());
        // Turn On, the status of the first show, and nothing for the second
        // Enter.
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "limitsRelay").size(), 2);
    }

    void TheLimitsRowIsDrawnInTheLightTheme() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        DrawLimitsRow("light");
    }

    void TheLimitsRowIsDrawnInTheDarkTheme() {
        const QString themeFile = WriteDarkTheme();
        QVERIFY(!themeFile.isEmpty());
        testing::ScopedEnv theme("ROOST_TEST_THEME_FILE", themeFile.toUtf8());
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"theme": "test"})"));
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        DrawLimitsRow("dark");
    }

    void TheLimitsRowIsDrawnAtAGreatFont() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"uiFontSize": 26})"));
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        DrawLimitsRow("font26");
    }

    void TheDialogsRowIsDrawnInEveryState() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        DrawDialogsRow("light");
    }

    void TheDialogsRowIsDrawnInTheDarkTheme() {
        const QString themeFile = WriteDarkTheme();
        QVERIFY(!themeFile.isEmpty());
        testing::ScopedEnv theme("ROOST_TEST_THEME_FILE", themeFile.toUtf8());
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"theme": "test"})"));
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        DrawDialogsRow("dark");
    }

    // The stale plugin can also be removed: a second button, only in that
    // state.
    void ThePluginOfTheDialogsWithAMissingHelperCanBeRemoved() {
        QVERIFY(StartWithClaude({{"state", "ready"}}));
        QVERIFY(testing::WriteChatAnswers(
            ClaudeDir(),
            {{"runtime",
              QJsonObject{{"result", QJsonObject{{"state", "ready"}}}}},
             {"dialogPlugin",
              QJsonObject{{"result", QJsonObject{{"state", "stale"}}}}}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("chatDialogsRemove") != nullptr &&
                window->Find("chatDialogsRemove")->isVisible(),
            TIMEOUT_MS);
        Click(*window, window->Find("chatDialogsRemove"));
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "dialogPlugin")
                .last()
                .value("args")
                .toObject(),
            (QJsonObject{{"action", "remove"}}), TIMEOUT_MS);
    }

    // The download is in words, as the one of an update: the percent of the
    // bytes that came. Cancel stops it, and the page follows the events.
    void TheChatPageShowsTheDownloadAndCancelsIt() {
        QVERIFY(StartWithClaude({{"state", "installing"},
                                 {"adapterVersion", "0.117.1"},
                                 {"downloadBytes", 1000},
                                 {"receivedBytes", 420}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(
            AdapterText(*window),
            QString::fromUtf8("Downloading Claude ACP adapter 0.117.1… 42%"),
            TIMEOUT_MS);
        // Download stays, as the word for what runs; Cancel is beside it.
        QCOMPARE(window->Find("chatAdapterPrimary")->property("text"),
                 QVariant(QString::fromUtf8("Downloading…")));
        QCOMPARE(window->Find("chatAdapterCancel")->property("text"),
                 QVariant("Cancel"));
        QVERIFY(window->Find("chatAdapterCancel")->isVisible());
        QVERIFY(!window->Find("chatAdapterDecline")->isVisible());
        QVERIFY(testing::SaveSnapshot(window->Window(), "installing"));
        PublishRuntime(*window, {{"state", "installing"},
                                 {"adapterVersion", "0.117.1"},
                                 {"downloadBytes", 1000},
                                 {"receivedBytes", 800}});
        QTRY_COMPARE_WITH_TIMEOUT(
            AdapterText(*window),
            QString::fromUtf8("Downloading Claude ACP adapter 0.117.1… 80%"),
            TIMEOUT_MS);

        // A press on the word of the download is not a Cancel.
        Click(*window, window->Find("chatAdapterPrimary"));
        BackendBarrier(*window);
        QVERIFY(testing::ChatCalls(ClaudeDir(), "setup").isEmpty());
        Click(*window, window->Find("chatAdapterCancel"));
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "setup").size(), 1, TIMEOUT_MS);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "setup")
                     .first()
                     .value("args")
                     .toObject(),
                 (QJsonObject{{"allow", false}}));
        // The backend turns it into declined: the way back is Download.
        PublishRuntime(*window, {{"state", "declined"}});
        QTRY_COMPARE_WITH_TIMEOUT(
            AdapterText(*window),
            QString("Not downloaded: the chat of Claude sessions is off. The "
                    "terminal works as before."),
            TIMEOUT_MS);
        QCOMPARE(window->Find("chatAdapterPrimary")->property("text"),
                 QVariant("Download"));
    }

    // A failure of the download is in the text and announced at once; Retry is
    // setup again, and a setup that fails says why under the buttons.
    void TheChatPageRetriesAFailureWithSetup() {
        QVERIFY(StartWithClaude(
            {{"state", "installing"}, {"adapterVersion", "0.117.1"}},
            QJsonObject{{"error", QJsonObject{{"code", -32603},
                                              {"message", "disk full"}}}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Downloading"),
                                 TIMEOUT_MS);
        const Announcements announced;
        PublishRuntime(*window,
                       {{"state", "failed"}, {"problem", "sha256 mismatch"}});
        const QString text = "Chat could not start: sha256 mismatch";
        QTRY_COMPARE_WITH_TIMEOUT(AdapterText(*window), text, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(text), TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(text),
                 QAccessible::AnnouncementPoliteness::Assertive);
        QCOMPARE(window->Find("chatAdapterPrimary")->property("text"),
                 QVariant("Retry"));
        QVERIFY(testing::SaveSnapshot(window->Window(), "failed"));

        Click(*window, window->Find("chatAdapterPrimary"));
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "setup").size(), 1, TIMEOUT_MS);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "setup")
                     .first()
                     .value("args")
                     .toObject(),
                 (QJsonObject{{"allow", true}}));
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("chatAdapterError")->isVisible() &&
                window->Find("chatAdapterError")
                    ->property("text")
                    .toString()
                    .contains("disk full"),
            TIMEOUT_MS);
        const QString error =
            window->Find("chatAdapterError")->property("text").toString();
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(error), TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(error),
                 QAccessible::AnnouncementPoliteness::Assertive);
    }

    // A Retry that fails at once leaves the runtime in `failed`: the backend
    // sends no event, so the reply of setup alone frees the next Retry.
    void ARetryThatChangesNothingDoesNotBlockTheNextOne() {
        QVERIFY(StartWithClaude(
            {{"state", "failed"}, {"problem", "pin unreadable"}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(
            AdapterText(*window),
            QString("Chat could not start: pin unreadable"), TIMEOUT_MS);
        Click(*window, window->Find("chatAdapterPrimary"));
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "setup").size(), 1, TIMEOUT_MS);
        // The reply is here, and the fixture sent no runtime event.
        BackendBarrier(*window);
        Click(*window, window->Find("chatAdapterPrimary"));
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "setup").size(), 2, TIMEOUT_MS);
    }

    // The pages are made at the first show of the window, and a read of the
    // runtime may start a download: it waits for the page to be shown.
    void ThePageReadsTheRuntimeOnlyWhenShown() {
        QVERIFY(StartWithClaude({{"state", "declined"}}));
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryTitles(*window).contains("Chat"),
                                 TIMEOUT_MS);
        QCOMPARE(ShownKey(*window), QString("appearance"));
        BackendBarrier(*window);
        QVERIFY(testing::ChatCalls(ClaudeDir(), "runtime").isEmpty());

        Choose(*window, "plugin:chat");
        QTRY_VERIFY_WITH_TIMEOUT(
            AdapterText(*window).startsWith("Not downloaded"), TIMEOUT_MS);
        // Another category and back: the page holds what it has.
        Choose(*window, "appearance");
        Choose(*window, "plugin:chat");
        BackendBarrier(*window);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "runtime").size(), 1);
    }

    // shell.settings {plugin: "chat"}, as "Open Settings" of the panel runs
    // it: the keyboard is where the window puts it, on the list, and Tab goes
    // on to the button of the section.
    void ShellSettingsWithTheChatPluginLeavesTheKeyboardOnTheList() {
        QVERIFY(StartWithClaude({{"state", "consent"}}));
        auto window = OpenWindow(false);
        QVERIFY(window);
        QVERIFY(OpenAt(*window, QVariantMap{{"plugin", "chat"}}));
        QVERIFY(IsOnScreen(*window));
        VerifyHighlight(*window, "plugin:chat");
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Chat reads"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListHasKeyboard(*window), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(
            Focused(*window), window->Find("chatAdapterPrimary"), TIMEOUT_MS);
    }

    // Cancel goes with the download: the keyboard goes to the switch first,
    // and the window stays the active one.
    void TheEndOfTheDownloadMovesTheKeyboardFromCancelToTheSwitch() {
        QVERIFY(StartWithClaude({{"state", "installing"},
                                 {"adapterVersion", "0.117.1"},
                                 {"downloadBytes", 1000},
                                 {"receivedBytes", 420}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Downloading"),
                                 TIMEOUT_MS);
        QQuickItem* cancel = window->Find("chatAdapterCancel");
        cancel->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(cancel->hasActiveFocus(), TIMEOUT_MS);
        PublishRuntime(*window,
                       {{"state", "ready"}, {"adapterVersion", "0.117.1"}});
        QTRY_COMPARE_WITH_TIMEOUT(Focused(*window),
                                  window->Find("openInChatSwitch"), TIMEOUT_MS);
        QCOMPARE(QGuiApplication::focusWindow(), window->Window());
        QCOMPARE(AdapterText(*window),
                 QString("Claude ACP adapter 0.117.1 is installed."));
        QVERIFY(!window->Find("chatAdapterPrimary")->isVisible());
    }

    // The person is in another window while the download ends: the keyboard
    // of this one was on Cancel, and Cancel goes. The window is not activated
    // for it, and when it is, the keyboard is on the switch.
    void TheEndOfTheDownloadInAnInactiveWindowMovesTheKeyboardToTheSwitch() {
        QVERIFY(StartWithClaude({{"state", "installing"},
                                 {"adapterVersion", "0.117.1"},
                                 {"downloadBytes", 1000},
                                 {"receivedBytes", 420}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Downloading"),
                                 TIMEOUT_MS);
        QQuickItem* cancel = window->Find("chatAdapterCancel");
        cancel->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(cancel->hasActiveFocus(), TIMEOUT_MS);
        QQuickWindow other;
        ActivateAnother(*window, other);

        PublishRuntime(*window,
                       {{"state", "ready"}, {"adapterVersion", "0.117.1"}});
        QTRY_COMPARE_WITH_TIMEOUT(
            AdapterText(*window),
            QString("Claude ACP adapter 0.117.1 is installed."), TIMEOUT_MS);
        // The other window is still the one with the keyboard.
        QCOMPARE(QGuiApplication::focusWindow(), &other);
        Reactivate(*window);
        QTRY_COMPARE_WITH_TIMEOUT(Focused(*window),
                                  window->Find("openInChatSwitch"), TIMEOUT_MS);
    }

    // The same for Don't Download, with the question ending in `ready` (an
    // install by another window): the keyboard goes past Download to the
    // switch.
    void TheEndOfTheQuestionInAnInactiveWindowMovesTheKeyboardToTheSwitch() {
        QVERIFY(StartWithClaude({{"state", "consent"}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Chat reads"),
                                 TIMEOUT_MS);
        QQuickItem* decline = window->Find("chatAdapterDecline");
        decline->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(decline->hasActiveFocus(), TIMEOUT_MS);
        QQuickWindow other;
        ActivateAnother(*window, other);

        PublishRuntime(*window, {{"state", "ready"}});
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).contains("installed"),
                                 TIMEOUT_MS);
        QCOMPARE(QGuiApplication::focusWindow(), &other);
        Reactivate(*window);
        QTRY_COMPARE_WITH_TIMEOUT(Focused(*window),
                                  window->Find("openInChatSwitch"), TIMEOUT_MS);
    }

    // The keyboard was on Cancel once and is on the list now, in a window that
    // is not the active one: the end of the download leaves it on the list.
    void TheEndOfTheDownloadInAnInactiveWindowLeavesTheListItsKeyboard() {
        QVERIFY(StartWithClaude(
            {{"state", "installing"}, {"adapterVersion", "0.117.1"}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Downloading"),
                                 TIMEOUT_MS);
        window->Find("chatAdapterCancel")->forceActiveFocus(Qt::TabFocusReason);
        window->Find("categoryList")->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(ListHasKeyboard(*window), TIMEOUT_MS);
        QQuickWindow other;
        ActivateAnother(*window, other);

        PublishRuntime(*window,
                       {{"state", "ready"}, {"adapterVersion", "0.117.1"}});
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).contains("installed"),
                                 TIMEOUT_MS);
        Reactivate(*window);
        QTRY_VERIFY_WITH_TIMEOUT(ListHasKeyboard(*window), TIMEOUT_MS);
    }

    // Enter twice on Download is one answer, and the button does not become a
    // Cancel under the second Enter: not before the event of the download and
    // not after it. Cancel is one Tab away. As the real backend does, setup
    // publishes the event of the download before its reply, so the second
    // Enter, whenever it comes, finds the answer in flight or the button
    // already Downloading.
    void ADoubleEnterOnDownloadIsOneAnswerAndNeverACancel() {
        QVERIFY(StartWithClaude(
            {{"state", "consent"}},
            {{"publish",
              QJsonObject{
                  {"name", "claude.chat.runtime"},
                  {"payload", QJsonObject{{"state", "installing"}}}}}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Chat reads"),
                                 TIMEOUT_MS);
        QQuickItem* download = window->Find("chatAdapterPrimary");
        download->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(download->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(
            testing::ChatCalls(ClaudeDir(), "setup").size(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Downloading"),
                                 TIMEOUT_MS);
        QCOMPARE(Focused(*window), download);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        BackendBarrier(*window);
        const QList<QJsonObject> calls =
            testing::ChatCalls(ClaudeDir(), "setup");
        QCOMPARE(calls.size(), 1);
        QCOMPARE(calls.first().value("args").toObject(),
                 (QJsonObject{{"allow", true}}));
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(
            Focused(*window), window->Find("chatAdapterCancel"), TIMEOUT_MS);
    }

    // Don't Download from the keyboard: the keyboard goes to the switch, where
    // Enter does nothing, so the second Enter is neither a second refusal nor
    // a download. As the real backend does, setup publishes `declined` before
    // its reply; the barrier is behind that reply (the backend answers in
    // order), so the second Enter surely comes after it, when the press is
    // free again.
    void ADoubleEnterOnDontDownloadIsOneRefusal() {
        QVERIFY(StartWithClaude(
            {{"state", "consent"}},
            {{"publish",
              QJsonObject{{"name", "claude.chat.runtime"},
                          {"payload", QJsonObject{{"state", "declined"}}}}}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Chat reads"),
                                 TIMEOUT_MS);
        QQuickItem* decline = window->Find("chatAdapterDecline");
        decline->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(decline->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Not"),
                                 TIMEOUT_MS);
        BackendBarrier(*window);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        BackendBarrier(*window);
        const QList<QJsonObject> calls =
            testing::ChatCalls(ClaudeDir(), "setup");
        QCOMPARE(calls.size(), 1);
        QCOMPARE(calls.first().value("args").toObject(),
                 (QJsonObject{{"allow", false}}));
        QVERIFY(
            !window->Find("openInChatSwitch")->property("checked").toBool());
        QCOMPARE(Focused(*window), window->Find("openInChatSwitch"));
    }

    // Cancel of the download from the keyboard: the same, the keyboard goes to
    // the switch and the second Enter does not start the download again.
    void ADoubleEnterOnCancelIsOneRefusal() {
        QVERIFY(StartWithClaude(
            {{"state", "installing"}, {"adapterVersion", "0.117.1"}},
            {{"publish",
              QJsonObject{{"name", "claude.chat.runtime"},
                          {"payload", QJsonObject{{"state", "declined"}}}}}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Downloading"),
                                 TIMEOUT_MS);
        QQuickItem* cancel = window->Find("chatAdapterCancel");
        cancel->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(cancel->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Not"),
                                 TIMEOUT_MS);
        BackendBarrier(*window);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        BackendBarrier(*window);
        const QList<QJsonObject> calls =
            testing::ChatCalls(ClaudeDir(), "setup");
        QCOMPARE(calls.size(), 1);
        QCOMPARE(calls.first().value("args").toObject(),
                 (QJsonObject{{"allow", false}}));
        QVERIFY(
            !window->Find("openInChatSwitch")->property("checked").toBool());
        QCOMPARE(Focused(*window), window->Find("openInChatSwitch"));
    }

    // The backend of claude starts again (session.adapterStarted of claude):
    // the page reads the runtime anew and shows what it is now.
    void TheChatPageReadsTheRuntimeAgainWhenTheAdapterStarts() {
        QVERIFY(StartWithClaude({{"state", "consent"}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Chat reads"),
                                 TIMEOUT_MS);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "runtime").size(), 1);
        QVERIFY(testing::WriteChatAnswers(
            ClaudeDir(),
            {{"runtime",
              QJsonObject{{"result", QJsonObject{{"state", "declined"}}}}}}));
        // The backend goes down, and roostd starts it again.
        window->Api->Commands().Run("fixture.crash", QJsonValue());
        QTRY_VERIFY_WITH_TIMEOUT(
            AdapterText(*window).startsWith("Not downloaded"), 30000);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "runtime").size(), 2);
    }

    // The connection comes back: the page reads again, and does not keep what
    // it had before roostd went away.
    void TheChatPageReadsTheRuntimeAgainAfterAReconnect() {
        QVERIFY(StartWithClaude({{"state", "consent"}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Chat reads"),
                                 TIMEOUT_MS);
        QVERIFY(Daemon_->Stop());
        QTRY_VERIFY_WITH_TIMEOUT(!window->Singleton->connected(), TIMEOUT_MS);
        QVERIFY(testing::WriteChatAnswers(
            ClaudeDir(),
            {{"runtime",
              QJsonObject{{"result", QJsonObject{{"state", "declined"}}}}}}));
        QVERIFY(StartDaemon());
        QTRY_VERIFY_WITH_TIMEOUT(
            AdapterText(*window).startsWith("Not downloaded"), 30000);
    }

    void TheEndOfTheDownloadDoesNotMoveAKeyboardThatIsElsewhere() {
        QVERIFY(StartWithClaude(
            {{"state", "installing"}, {"adapterVersion", "0.117.1"}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QTRY_VERIFY_WITH_TIMEOUT(AdapterText(*window).startsWith("Downloading"),
                                 TIMEOUT_MS);
        const Announcements announced;
        window->Find("categoryList")->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(ListHasKeyboard(*window), TIMEOUT_MS);
        PublishRuntime(*window,
                       {{"state", "ready"}, {"adapterVersion", "0.117.1"}});
        // The page has the event, and the list still has the keyboard.
        QTRY_COMPARE_WITH_TIMEOUT(
            AdapterText(*window),
            QString("Claude ACP adapter 0.117.1 is installed."), TIMEOUT_MS);
        QVERIFY(ListHasKeyboard(*window));
        QTRY_VERIFY_WITH_TIMEOUT(
            announced.Texts().contains("Claude ACP adapter installed"),
            TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf("Claude ACP adapter installed"),
                 QAccessible::AnnouncementPoliteness::Polite);
    }

    // The download is the backend's, not the window's: the page follows the
    // events while it is closed, and shows the percent when it opens again,
    // with no new read.
    void AClosedWindowFollowsTheDownload() {
        QVERIFY(StartWithClaude({{"state", "installing"},
                                 {"adapterVersion", "0.117.1"},
                                 {"downloadBytes", 1000},
                                 {"receivedBytes", 200}}));
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(
            AdapterText(*window),
            QString::fromUtf8("Downloading Claude ACP adapter 0.117.1… 20%"),
            TIMEOUT_MS);
        window->Window()->close();
        QTRY_VERIFY_WITH_TIMEOUT(!window->Window()->isVisible(), TIMEOUT_MS);
        PublishRuntime(*window, {{"state", "installing"},
                                 {"adapterVersion", "0.117.1"},
                                 {"downloadBytes", 1000},
                                 {"receivedBytes", 800}});
        BackendBarrier(*window);
        QVERIFY(OpenAt(*window, QVariantMap{{"plugin", "chat"}}));
        QTRY_COMPARE_WITH_TIMEOUT(
            AdapterText(*window),
            QString::fromUtf8("Downloading Claude ACP adapter 0.117.1… 80%"),
            TIMEOUT_MS);
        QCOMPARE(testing::ChatCalls(ClaudeDir(), "runtime").size(), 1);
    }

    // No plugin claude: the command is refused, and the page is the switch.
    void NoClaudePluginNoSection() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddBuiltIn(*Daemon_, "chat"));
        QVERIFY(StartDaemon());
        auto window = OpenChatPage();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("openInChatSwitch") != nullptr,
                                 TIMEOUT_MS);
        // The refusal of the page's read is answered before this one's, on
        // the same connection.
        const QFuture<rpc::Result> run =
            window->Api->Commands().Run("claude.chat.runtime", QJsonObject{});
        QVERIFY(WaitFor(run));
        QVERIFY(!run.result().has_value());
        QVERIFY(AdapterText(*window).isEmpty());
        QVERIFY(!window->Find("chatAdapterSection")->isVisible());
        Click(*window, window->Find("openInChatSwitch"));
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("chat"),
            (QJsonObject{{"settings", QJsonObject{{"openInChat", true}}}}),
            TIMEOUT_MS);
    }

    // The page of an experimental plugin has the mark in the side list.
    void TheSideListMarksTheSettingsPageOfAnExperimentalPlugin() {
        if (!Daemon_->Stop()) {
            QFAIL("roostd did not stop");
        }
        QVERIFY(AddPlugin(*Daemon_, "gamma", "qml/Settings.qml",
                          {{"qml/Settings.qml", FIXTURE_PAGE}},
                          QJsonValue::Undefined, QString(), true));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryTitles(*window).contains("gamma"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(CategoryTitles(*window).contains(FIXTURE),
                                 TIMEOUT_MS);
        // The mark is a muted word at the right of the row, not a part of the
        // name; the row of a finished plugin has none.
        // The flag comes with the list of the plugins, a moment after the
        // names.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (QQuickItem* row : window->FindAll("categoryItem")) {
                    QQuickItem* mark = FindItem(row, "categoryExperimental");
                    if (row->property("text").toString() == "gamma" &&
                        mark != nullptr && mark->isVisible()) {
                        return true;
                    }
                }
                return false;
            }(),
            TIMEOUT_MS);
        for (QQuickItem* row : window->FindAll("categoryItem")) {
            const QString name = row->property("text").toString();
            QQuickItem* mark = FindItem(row, "categoryExperimental");
            QVERIFY(mark != nullptr);
            QCOMPARE(mark->isVisible(), name == "gamma");
        }
    }

    // A switch writes `plugins.disabled`: the whole array in one patch, with
    // the other ids (an uninstalled one too) in their order and every id once.
    // A second window sees it.
    void APluginSwitchWritesTheKeyAndAnotherWindowSeesIt() {
        QVERIFY(RestartWithPlugins(
            R"({"uiFontSize": 14, "plugins": {"disabled": ["beta", "gone"]}})"));
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "alpha") != nullptr,
                                 TIMEOUT_MS);
        // At the least width (665) the note "alpha turns off when roostd
        // restarts", shown under the list after the first switch, wraps to
        // many lines and puts the next switch at the bottom edge of the page:
        // the page scrolls, but Click presses the middle of the switch, which
        // is then the last visible line. A taller and wider window keeps the
        // switches in sight.
        ResizeWindow(*window, QSize(std::max(MinimumWidth(*window), 900), 900));
        const auto disabled = [&] {
            return Document("settings")
                .value("plugins")
                .toObject()
                .value("disabled")
                .toArray();
        };

        Click(*window, [&] { return PluginSwitch(*window, "alpha"); });
        QTRY_COMPARE_WITH_TIMEOUT(
            disabled(), (QJsonArray{"beta", "gone", "alpha"}), TIMEOUT_MS);
        QCOMPARE(Document("settings").value("uiFontSize"), QJsonValue(14));
        QVERIFY(!PluginSwitch(*window, "alpha")->property("checked").toBool());
        auto other = OpenWindow();
        QVERIFY(other);
        QTRY_VERIFY_WITH_TIMEOUT(other->Object->property("settingsDocument")
                                         .toMap()
                                         .value("plugins")
                                         .toMap()
                                         .value("disabled")
                                         .toList()
                                         .size() == 3,
                                 TIMEOUT_MS);
        Choose(*other, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(
            PluginSwitch(*other, "alpha") != nullptr &&
                !PluginSwitch(*other, "alpha")->property("checked").toBool(),
            TIMEOUT_MS);

        Click(*window, [&] { return PluginSwitch(*window, "beta"); });
        QTRY_COMPARE_WITH_TIMEOUT(disabled(), (QJsonArray{"gone", "alpha"}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            PluginSwitch(*other, "beta")->property("checked").toBool(),
            TIMEOUT_MS);
    }

    // The last id that goes takes the key and the object with it; an id the
    // array holds twice is held once after a write.
    void TheLastPluginOnTakesTheKeyAway() {
        QVERIFY(RestartWithPlugins(R"({"uiFontSize": 14})"));
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "alpha") != nullptr,
                                 TIMEOUT_MS);
        Click(*window, [&] { return PluginSwitch(*window, "alpha"); });
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings"),
            (QJsonObject{
                {"uiFontSize", 14},
                {"plugins", QJsonObject{{"disabled", QJsonArray{"alpha"}}}}}),
            TIMEOUT_MS);
        Click(*window, [&] { return PluginSwitch(*window, "alpha"); });
        QTRY_COMPARE_WITH_TIMEOUT(Document("settings"),
                                  (QJsonObject{{"uiFontSize", 14}}),
                                  TIMEOUT_MS);
        // The file is written before the answer comes: the restart waits for
        // it, so that this window holds no click across the restart.
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Object->property("disabledWriteOpen").toBool() &&
                window->Object->property("pendingDisabled").isNull(),
            TIMEOUT_MS);

        QVERIFY(RestartWithPlugins(
            R"({"plugins": {"disabled": ["alpha", "beta", "alpha"]}})"));
        auto twice = OpenWindow();
        QVERIFY(twice);
        Choose(*twice, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*twice, "beta") != nullptr,
                                 TIMEOUT_MS);
        Click(*twice, [&] { return PluginSwitch(*twice, "beta"); });
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings"),
            (QJsonObject{
                {"plugins", QJsonObject{{"disabled", QJsonArray{"alpha"}}}}}),
            TIMEOUT_MS);
    }

    // The answer of `plugins.list` can come before the document `settings`:
    // the page then has neither rows nor note, and the function of the switch
    // writes nothing, until the document is known (a write from the empty
    // default would replace the stored ids). The window is not opened, so
    // the document is not read; the list is given as roostd answers it.
    void NothingIsWrittenOrShownBeforeTheDocumentIsRead() {
        QVERIFY(RestartWithPlugins(
            R"({"uiFontSize": 14, "plugins": {"disabled": ["beta", "gone"]}})"));
        auto window = OpenWindow(false);
        QVERIFY(window);
        QVERIFY(window->Object->setProperty(
            "plugins", QVariantList{QVariantMap{{"id", "alpha"}},
                                    QVariantMap{{"id", "shell"}}}));
        QVERIFY(
            window->Object->setProperty("pluginsSkipped", QStringList{"beta"}));
        QVERIFY(!window->Object->property("documentKnown").toBool());
        QVERIFY(window->Object->property("pluginIds").toList().isEmpty());
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "setPluginOn",
                                          Q_ARG(QVariant, "alpha"),
                                          Q_ARG(QVariant, false)));

        // The window reads the document; the barrier is its answer.
        QVERIFY(OpenAt(*window, QVariant()));
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Object->property("documentKnown").toBool(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            PluginRows(*window),
            (QStringList{"alpha", "beta", FIXTURE, "shell"}), TIMEOUT_MS);
        QCOMPARE(Document("settings")
                     .value("plugins")
                     .toObject()
                     .value("disabled")
                     .toArray(),
                 (QJsonArray{"beta", "gone"}));
        QVERIFY(RestartNote(*window).isEmpty());
    }

    // The connection goes while the window is open: the document it holds is
    // not known any more until the new connection has read it, so the page has
    // no rows and a switch writes nothing; the stored ids are what they were.
    void NothingIsWrittenOrShownBetweenTheConnectionsAndTheNewRead() {
        QVERIFY(RestartWithPlugins(
            R"({"uiFontSize": 14, "plugins": {"disabled": ["beta", "gone"]}})"));
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Object->property("documentKnown").toBool(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            PluginRows(*window),
            (QStringList{"alpha", "beta", FIXTURE, "shell"}), TIMEOUT_MS);

        QVERIFY(Daemon_->Stop());
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Object->property("documentKnown").toBool(), TIMEOUT_MS);
        QVERIFY(window->Object->property("pluginIds").toList().isEmpty());
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "setPluginOn",
                                          Q_ARG(QVariant, "alpha"),
                                          Q_ARG(QVariant, false)));

        QVERIFY(StartDaemon());
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Object->property("documentKnown").toBool(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            PluginRows(*window),
            (QStringList{"alpha", "beta", FIXTURE, "shell"}), TIMEOUT_MS);
        QCOMPARE(Document("settings")
                     .value("plugins")
                     .toObject()
                     .value("disabled")
                     .toArray(),
                 (QJsonArray{"beta", "gone"}));
    }

    // The note that a change waits for a restart shows while the running set
    // is not the document, names the plugins that differ, and goes when the
    // switches are back; after the restart the running set is the document.
    void TheRestartNoteShowsWhileTheRunningSetDiffers() {
        QVERIFY(RestartWithPlugins(R"({"plugins": {"disabled": ["beta"]}})"));
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "alpha") != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(RestartNote(*window).isEmpty());

        Click(*window, [&] { return PluginSwitch(*window, "alpha"); });
        QTRY_COMPARE_WITH_TIMEOUT(
            RestartNote(*window),
            QString("alpha turns off when roostd restarts."), TIMEOUT_MS);
        QCOMPARE(RowNote(*window, "alpha"),
                 QString("Goes off when roostd restarts."));
        QVERIFY(RowNote(*window, FIXTURE).isEmpty());

        Click(*window, [&] { return PluginSwitch(*window, "beta"); });
        QTRY_COMPARE_WITH_TIMEOUT(
            RestartNote(*window),
            QString("alpha turns off and beta turns on when roostd restarts."),
            TIMEOUT_MS);
        QCOMPARE(RowNote(*window, "beta"),
                 QString("Comes on when roostd restarts."));
        QVERIFY(testing::SaveSnapshot(window->Window(), "restart-note"));

        Click(*window, [&] { return PluginSwitch(*window, "alpha"); });
        QTRY_COMPARE_WITH_TIMEOUT(
            RestartNote(*window),
            QString("beta turns on when roostd restarts."), TIMEOUT_MS);
        QVERIFY(RowNote(*window, "alpha").isEmpty());
        Click(*window, [&] { return PluginSwitch(*window, "beta"); });
        QTRY_VERIFY_WITH_TIMEOUT(RestartNote(*window).isEmpty(), TIMEOUT_MS);
        QVERIFY(RowNote(*window, "beta").isEmpty());
        // The note goes by what the user wants (`pendingDisabled`), so it is
        // empty before the writes are answered: the next click waits for the
        // last write to be answered (the file is `["beta"]` from the start, so
        // it alone does not tell), or it lands on a write that is still out.
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Object->property("disabledWriteOpen").toBool() &&
                window->Object->property("pendingDisabled").isNull(),
            TIMEOUT_MS);
        QCOMPARE(
            Document("settings").value("plugins").toObject().value("disabled"),
            QJsonValue(QJsonArray{"beta"}));

        // Off again, and roostd restarted: it runs what the document says.
        Click(*window, [&] { return PluginSwitch(*window, "alpha"); });
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("plugins").toObject().value("disabled"),
            QJsonValue(QJsonArray{"beta", "alpha"}), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!RestartNote(*window).isEmpty(), TIMEOUT_MS);
        window.reset();
        QVERIFY(Daemon_->Stop());
        QVERIFY(StartDaemon());
        auto restarted = OpenWindow();
        QVERIFY(restarted);
        Choose(*restarted, "plugins");
        QTRY_COMPARE_WITH_TIMEOUT(
            PluginRows(*restarted),
            (QStringList{"alpha", "beta", FIXTURE, "shell"}), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            !PluginSwitch(*restarted, "alpha")->property("checked").toBool(),
            TIMEOUT_MS);
        QVERIFY(RestartNote(*restarted).isEmpty());
        QVERIFY(RowNote(*restarted, "alpha").isEmpty());
    }

    // The note names the plugins by the name of their manifest, as the rows
    // do, not by id.
    void TheRestartNoteNamesThePluginsByName() {
        if (!Daemon_->Stop()) {
            QFAIL("roostd did not stop");
        }
        QVERIFY(AddPlugin(*Daemon_, "alpha", QString(), {},
                          QJsonValue::Undefined, "Zulu Tools"));
        QVERIFY(AddPlugin(*Daemon_, "beta", QString(), {},
                          QJsonValue::Undefined, "Able Beta"));
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"plugins": {"disabled": ["beta"]}})"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "alpha") != nullptr &&
                                     PluginSwitch(*window, "beta") != nullptr,
                                 TIMEOUT_MS);
        Click(*window, [&] { return PluginSwitch(*window, "alpha"); });
        Click(*window, [&] { return PluginSwitch(*window, "beta"); });
        QTRY_COMPARE_WITH_TIMEOUT(
            RestartNote(*window),
            QString("Zulu Tools turns off and Able Beta turns on when roostd "
                    "restarts."),
            TIMEOUT_MS);
    }

    // Two switches in one turn of the event loop: the store.changed of the
    // first cannot have come before the second, so the second is built on what
    // the window has written, not on the document it holds. Without it the
    // second write replaces the first. The rows and the note go by what is
    // written too: after each document that comes (the first one, with only
    // the first write in it, among them) they show both switches.
    void TwoSwitchesBeforeTheFirstIsHeardBackBothStay() {
        auto window = OpenAlphaAndBeta();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "alpha") != nullptr &&
                                     PluginSwitch(*window, "beta") != nullptr,
                                 TIMEOUT_MS);
        struct Seen {
            bool Alpha;
            bool Beta;
            QString Note;
        };
        QList<Seen> seen;
        // The switch of alpha changes when a document is shown, after the
        // row of beta (the rows go by name): what is shown is looked at then,
        // not after the later document.
        QVERIFY(PluginRows(*window).indexOf("beta") <
                PluginRows(*window).indexOf("alpha"));
        OnSignal record([&] {
            seen.append(
                {PluginSwitch(*window, "alpha")->property("checked").toBool(),
                 PluginSwitch(*window, "beta")->property("checked").toBool(),
                 RestartNote(*window)});
        });
        QVERIFY(QObject::connect(PluginSwitch(*window, "alpha"),
                                 SIGNAL(checkedChanged()), &record, SLOT(Run()),
                                 Qt::DirectConnection));
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "setPluginOn",
                                          Q_ARG(QVariant, "alpha"),
                                          Q_ARG(QVariant, false)));
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "setPluginOn",
                                          Q_ARG(QVariant, "beta"),
                                          Q_ARG(QVariant, true)));
        const QString both =
            "Zulu Tools turns off and Able Beta turns on when roostd restarts.";
        QTRY_COMPARE_WITH_TIMEOUT(RestartNote(*window), both, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("plugins").toObject().value("disabled"),
            QJsonValue(QJsonArray{"alpha"}), TIMEOUT_MS);
        // The window showed both switches when the first document came.
        QVERIFY(!seen.isEmpty());
        for (const Seen& one : seen) {
            QVERIFY(!one.Alpha);
            QVERIFY(one.Beta);
            QCOMPARE(one.Note, both);
        }
        // Heard back: a later switch is built on the document again.
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "setPluginOn",
                                          Q_ARG(QVariant, "alpha"),
                                          Q_ARG(QVariant, true)));
        QTRY_COMPARE_WITH_TIMEOUT(
            RestartNote(*window),
            QString("Able Beta turns on when roostd restarts."), TIMEOUT_MS);
    }

    // Clicks while a write of `plugins.disabled` is out are coalesced: one
    // write in flight, then one more with the last list wanted. Four clicks in
    // one turn make two writes, so the window hears two documents (a write per
    // click would be four), and the switches and the note never go by a
    // document that is not the one wanted.
    void OnlyOneDisabledWriteIsInFlightAndClicksAreCoalesced() {
        auto window = OpenAlphaAndBeta();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "alpha") != nullptr &&
                                     PluginSwitch(*window, "beta") != nullptr,
                                 TIMEOUT_MS);
        QSignalSpy heard(window->Object.get(),
                         SIGNAL(settingsDocumentChanged()));
        const auto click = [&](const char* id, bool on) {
            return QMetaObject::invokeMethod(window->Object.get(),
                                             "setPluginOn", Q_ARG(QVariant, id),
                                             Q_ARG(QVariant, on));
        };
        QVERIFY(click("alpha", false));
        QVERIFY(click("beta", true));
        QVERIFY(click("alpha", true));
        QVERIFY(click("alpha", false));
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("plugins").toObject().value("disabled"),
            QJsonValue(QJsonArray{"alpha"}), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Object->property("disabledWriteOpen").toBool(),
            TIMEOUT_MS);
        QCOMPARE(heard.size(), 2);
        QVERIFY(window->Object->property("pendingDisabled").isNull());
    }

    // A write that fails while the user clicked again: the last list wanted
    // is written (the one that the failed write was part of is not kept) and
    // the document ends with it.
    void AFailedWriteWithANewClickWritesTheNewList() {
        auto window = OpenAlphaAndBeta();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "alpha") != nullptr &&
                                     PluginSwitch(*window, "beta") != nullptr,
                                 TIMEOUT_MS);
        const QString huge(HUGE_ID_SIZE, u'x');
        const auto click = [&](const QString& id, bool on) {
            return QMetaObject::invokeMethod(window->Object.get(),
                                             "setPluginOn", Q_ARG(QVariant, id),
                                             Q_ARG(QVariant, on));
        };
        // The first write does not fit a frame; before it is answered the
        // user takes that back and switches alpha.
        QVERIFY(click(huge, false));
        QVERIFY(window->Object->property("disabledWriteOpen").toBool());
        QVERIFY(click(huge, true));
        QVERIFY(click("alpha", false));
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("plugins").toObject().value("disabled"),
            (QJsonValue(QJsonArray{"beta", "alpha"})), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Object->property("disabledWriteOpen").toBool(),
            TIMEOUT_MS);
        QVERIFY(!PluginSwitch(*window, "alpha")->property("checked").toBool());
        QVERIFY(window->Object->property("pendingDisabled").isNull());
    }

    // A write that fails with no click after it: the switches go back to the
    // document, nothing stays held, and the next click is built on the
    // document (it does not bring back what failed).
    void AFailedWriteLeavesTheDocumentTheTruth() {
        auto window = OpenAlphaAndBeta();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "alpha") != nullptr &&
                                     PluginSwitch(*window, "beta") != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(
            window->Object.get(), "setPluginOn",
            Q_ARG(QVariant, QString(HUGE_ID_SIZE, u'x')),
            Q_ARG(QVariant, false)));
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Object->property("error").toString().isEmpty(),
            TIMEOUT_MS);
        QVERIFY(!window->Object->property("disabledWriteOpen").toBool());
        QVERIFY(window->Object->property("pendingDisabled").isNull());
        QCOMPARE(window->Object->property("effectiveDisabled")
                     .value<QJSValue>()
                     .toVariant()
                     .toStringList(),
                 QStringList{"beta"});
        QVERIFY(PluginSwitch(*window, "alpha")->property("checked").toBool());
        QVERIFY(RestartNote(*window).isEmpty());
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "setPluginOn",
                                          Q_ARG(QVariant, "alpha"),
                                          Q_ARG(QVariant, false)));
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("plugins").toObject().value("disabled"),
            (QJsonValue(QJsonArray{"beta", "alpha"})), TIMEOUT_MS);
    }

    // roostd goes with a write not answered: a click is not lost. The window
    // reads the new connection's document, sees that it is not the list wanted
    // and writes the list again; nothing of the old write stays held.
    void AClickWhoseWriteWasOpenWhenRoostdWentIsWrittenAgain() {
        auto window = OpenAlphaAndBeta();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "alpha") != nullptr &&
                                     PluginSwitch(*window, "beta") != nullptr,
                                 TIMEOUT_MS);
        // roostd is stopped, so that the write is open when it goes (signals
        // of the test's own child).
        const auto pid = static_cast<pid_t>(Daemon_->ProcessId());
        QVERIFY(pid > 0);
        const auto resume = qScopeGuard([pid] { ::kill(pid, SIGCONT); });
        QCOMPARE(::kill(pid, SIGSTOP), 0);
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "setPluginOn",
                                          Q_ARG(QVariant, "alpha"),
                                          Q_ARG(QVariant, false)));
        QVERIFY(window->Object->property("disabledWriteOpen").toBool());
        QCOMPARE(::kill(pid, SIGKILL), 0);
        QVERIFY(Daemon_->Stop());
        QVERIFY(StartDaemon());
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("plugins").toObject().value("disabled"),
            (QJsonValue(QJsonArray{"beta", "alpha"})), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Object->property("disabledWriteOpen").toBool() &&
                window->Object->property("pendingDisabled").isNull() &&
                PluginSwitch(*window, "alpha") != nullptr &&
                !PluginSwitch(*window, "alpha")->property("checked").toBool(),
            TIMEOUT_MS);
        // The write chain is free again: the next click goes out.
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "setPluginOn",
                                          Q_ARG(QVariant, "beta"),
                                          Q_ARG(QVariant, true)));
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("plugins").toObject().value("disabled"),
            (QJsonValue(QJsonArray{"alpha"})), TIMEOUT_MS);
    }

    // roostd stored the write and went before it answered: the answer that
    // the connection loss gives is of the old connection, so it shows no
    // error, and the read finds the list stored. (The store is made by hand
    // while roostd is down: the same file that the write would have made.)
    void AWriteStoredBeforeRoostdWentShowsNoError() {
        auto window = OpenAlphaAndBeta();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "alpha") != nullptr &&
                                     PluginSwitch(*window, "beta") != nullptr,
                                 TIMEOUT_MS);
        const auto pid = static_cast<pid_t>(Daemon_->ProcessId());
        QVERIFY(pid > 0);
        const auto resume = qScopeGuard([pid] { ::kill(pid, SIGCONT); });
        QCOMPARE(::kill(pid, SIGSTOP), 0);
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "setPluginOn",
                                          Q_ARG(QVariant, "alpha"),
                                          Q_ARG(QVariant, false)));
        QVERIFY(window->Object->property("disabledWriteOpen").toBool());
        QCOMPARE(::kill(pid, SIGKILL), 0);
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"plugins": {"disabled": ["beta", "alpha"]}})"));
        QVERIFY(StartDaemon());
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Object->property("disabledWriteOpen").toBool() &&
                window->Object->property("pendingDisabled").isNull() &&
                window->Object->property("documentKnown").toBool() &&
                PluginSwitch(*window, "alpha") != nullptr &&
                !PluginSwitch(*window, "alpha")->property("checked").toBool(),
            TIMEOUT_MS);
        QCOMPARE(window->Object->property("error").toString(), QString());
        QCOMPARE(
            Document("settings").value("plugins").toObject().value("disabled"),
            (QJsonValue(QJsonArray{"beta", "alpha"})));
    }

    // roostd stored the write, answered it and went. The answer reaches the
    // window after the read of the loss (it takes more hops of the GUI queue
    // than `Disconnected`), and it still says the list is stored: the click is
    // not written again over what changed while roostd was down (by hand
    // here: beta on).
    void AWriteAnsweredBeforeRoostdWentIsNotWrittenAgain() {
        auto window = OpenAlphaAndBeta();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "alpha") != nullptr &&
                                     PluginSwitch(*window, "beta") != nullptr,
                                 TIMEOUT_MS);
        // Set in the IO thread after the queued `Disconnected` of the Api is
        // posted (that connection is made first): the answer, read from the
        // socket before the loss, is in the GUI queue before it.
        std::atomic<bool> lost = false;
        const QMetaObject::Connection watch = QObject::connect(
            &window->Api->Io(), &IoThread::Disconnected, &window->Api->Io(),
            [&lost] { lost = true; }, Qt::DirectConnection);
        const auto unwatch = qScopeGuard([&] { QObject::disconnect(watch); });
        // The GUI thread runs no event from the click until both are queued.
        const auto blockUntil = [](const std::function<bool()>& done) {
            const QDeadlineTimer deadline(TIMEOUT_MS);
            while (!done() && !deadline.hasExpired()) {
                QThread::msleep(5);
            }
            return done();
        };
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "setPluginOn",
                                          Q_ARG(QVariant, "alpha"),
                                          Q_ARG(QVariant, false)));
        QVERIFY(blockUntil([&] {
            return Document("settings")
                       .value("plugins")
                       .toObject()
                       .value("disabled") == QJsonArray{"beta", "alpha"};
        }));
        QVERIFY(Daemon_->Stop());
        QVERIFY(blockUntil([&] { return lost.load(); }));
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"plugins": {"disabled": ["alpha"]}})"));
        QVERIFY(StartDaemon());
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Object->property("documentKnown").toBool() &&
                !window->Object->property("disabledWriteOpen").toBool() &&
                window->Object->property("pendingDisabled").isNull(),
            TIMEOUT_MS);
        QCOMPARE(
            Document("settings"),
            (QJsonObject{
                {"plugins", QJsonObject{{"disabled", QJsonArray{"alpha"}}}}}));
        QTRY_VERIFY_WITH_TIMEOUT(
            PluginSwitch(*window, "beta") != nullptr &&
                PluginSwitch(*window, "beta")->property("checked").toBool() &&
                !PluginSwitch(*window, "alpha")->property("checked").toBool(),
            TIMEOUT_MS);
    }

    // A family picked while the write is open when roostd goes, and not stored:
    // the answer of the old connection still drops the picked family, so the
    // box shows what is stored, and no error.
    void AFamilyNotStoredWhenRoostdWentIsNotShownAsSaved() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* box = window->Find("terminalFamilyBox");
        QVERIFY(box != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            box->width() > 0 && box->height() > 0 &&
                window->Object->property("documentKnown").toBool(),
            TIMEOUT_MS);
        const QString family = InstalledMonospaceFamilies().value(0);
        if (family.isEmpty()) {
            QSKIP("no monospace family");
        }
        const QVariant before = box->property("currentText");
        QVERIFY(before.toString() != family);
        const auto pid = static_cast<pid_t>(Daemon_->ProcessId());
        QVERIFY(pid > 0);
        const auto resume = qScopeGuard([pid] { ::kill(pid, SIGCONT); });
        QCOMPARE(::kill(pid, SIGSTOP), 0);
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "commitFamily",
                                          Q_ARG(QVariant, family)));
        QCOMPARE(window->Object->property("pendingFamily").toString(), family);
        QCOMPARE(::kill(pid, SIGKILL), 0);
        QVERIFY(Daemon_->Stop());
        QVERIFY(StartDaemon());
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Object->property("documentKnown").toBool() &&
                !window->Object->property("pendingFamily").isValid(),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentText"), before,
                                  TIMEOUT_MS);
        QCOMPARE(window->Object->property("error").toString(), QString());
        QVERIFY(!Document("settings").contains("terminalFont"));
    }

    // roostd restarted with the window open: the window reads `plugins.list`
    // again at the new connection, so the note that the change waits for a
    // restart goes without the window being opened again.
    void TheRestartNoteGoesWhenRoostdRestartsWithTheWindowOpen() {
        QVERIFY(RestartWithPlugins("{}"));
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "alpha") != nullptr,
                                 TIMEOUT_MS);
        Click(*window, [&] { return PluginSwitch(*window, "alpha"); });
        QTRY_COMPARE_WITH_TIMEOUT(
            RestartNote(*window),
            QString("alpha turns off when roostd restarts."), TIMEOUT_MS);
        // The file is written before roostd goes.
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("plugins").toObject().value("disabled"),
            QJsonValue(QJsonArray{"alpha"}), TIMEOUT_MS);

        // The same directories: roostd skips alpha now.
        QVERIFY(Daemon_->Stop());
        QVERIFY(StartDaemon());
        QTRY_VERIFY_WITH_TIMEOUT(RestartNote(*window).isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(RowNote(*window, "alpha").isEmpty() &&
                                     PluginSwitch(*window, "alpha") != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(!PluginSwitch(*window, "alpha")->property("checked").toBool());
    }

    // The plugin that the window cannot work without (`shell`, the commands
    // of the window itself) is shown on, its switch unavailable, with the
    // reason; neither a click nor the function that the switch calls writes it.
    // One that a hand edit has switched off already can be switched on.
    void AnIndispensablePluginCannotBeSwitchedOff() {
        QVERIFY(RestartWithPlugins("{}"));
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*window, "shell") != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* required = PluginSwitch(*window, "shell");
        QTRY_VERIFY_WITH_TIMEOUT(
            required->property("checked").toBool() && !required->isEnabled(),
            TIMEOUT_MS);
        QCOMPARE(RowNote(*window, "shell"),
                 QString("Required: the keys and the command palette of this "
                         "window come from it."));
        QVERIFY(PluginSwitch(*window, "alpha")->isEnabled());

        // Drawn as a FormButton that is not available: `controlBackground`,
        // a `textMuted` knob at the right (it is on), no opacity.
        const Theme* theme = window->Singleton->theme();
        const auto color = [](const QQuickItem* item) {
            return item->property("color").value<QColor>();
        };
        QQuickItem* track = FindItem(required, "switchTrack");
        QQuickItem* knob = FindItem(required, "switchKnob");
        QVERIFY(track != nullptr && knob != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(color(track), theme->controlBackground(),
                                  TIMEOUT_MS);
        QCOMPARE(color(knob), theme->textMuted());
        // The track keeps its edge on the surface: a 1 px `line` border.
        const auto edge = [](const QQuickItem* item) {
            return item->property("border").value<QObject*>();
        };
        QCOMPARE(edge(track)->property("width").toReal(), 1.0);
        QCOMPARE(edge(track)->property("color").value<QColor>(), theme->line());
        QCOMPARE(track->opacity(), 1.0);
        QCOMPARE(knob->x(), track->width() - knob->width() - 2);
        QQuickItem* usable =
            FindItem(PluginSwitch(*window, "alpha"), "switchTrack");
        QVERIFY(usable != nullptr);
        QCOMPARE(color(usable), theme->primary());
        QCOMPARE(edge(usable)->property("width").toReal(), 0.0);
        QVERIFY(testing::SaveSnapshot(window->Window(), "plugins-required"));

        Click(*window, required);
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "setPluginOn",
                                          Q_ARG(QVariant, "shell"),
                                          Q_ARG(QVariant, false)));
        // A write that is heard after this one would be heard before it.
        QVERIFY(window->Edit("uiSizeField", "15"));
        QTRY_COMPARE_WITH_TIMEOUT(Document("settings"),
                                  (QJsonObject{{"uiFontSize", 15}}),
                                  TIMEOUT_MS);
        QVERIFY(required->property("checked").toBool());
        QVERIFY(RestartNote(*window).isEmpty());

        QVERIFY(RestartWithPlugins(R"({"plugins": {"disabled": ["shell"]}})"));
        auto edited = OpenWindow();
        QVERIFY(edited);
        Choose(*edited, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(PluginSwitch(*edited, "shell") != nullptr,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            !PluginSwitch(*edited, "shell")->property("checked").toBool() &&
                PluginSwitch(*edited, "shell")->isEnabled(),
            TIMEOUT_MS);
        Click(*edited, [&] { return PluginSwitch(*edited, "shell"); });
        QTRY_COMPARE_WITH_TIMEOUT(Document("settings"), QJsonObject(),
                                  TIMEOUT_MS);
    }

    // A required plugin switched on locks its switch. The keyboard goes to the
    // list of the categories only when the switch had it: a switch that is
    // toggled while the keyboard is elsewhere leaves it there.
    void ALockingSwitchTakesTheKeyboardOnlyWhenItHadIt() {
        QVERIFY(RestartWithPlugins(R"({"plugins": {"disabled": ["shell"]}})"));
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(
            PluginSwitch(*window, "shell") != nullptr &&
                PluginSwitch(*window, "alpha") != nullptr &&
                PluginSwitch(*window, "shell")->isEnabled(),
            TIMEOUT_MS);
        QQuickItem* shell = PluginSwitch(*window, "shell");
        QQuickItem* alpha = PluginSwitch(*window, "alpha");
        alpha->forceActiveFocus(Qt::TabFocusReason);
        QCOMPARE(Focused(*window), alpha);
        // The switch is toggled by what is not the keyboard on it.
        shell->setProperty("checked", true);
        QVERIFY(QMetaObject::invokeMethod(shell, "toggled"));
        QTRY_VERIFY_WITH_TIMEOUT(!shell->isEnabled(), TIMEOUT_MS);
        QSignalSpy frame(window->Window(), &QQuickWindow::frameSwapped);
        window->Window()->update();
        QVERIFY(frame.wait(TIMEOUT_MS));
        QCOMPARE(Focused(*window), alpha);
    }

    // The keyboard: the switch of a plugin is reached by Tab, has the ring of
    // the focus around its track, and Space switches it, as the other switch.
    void APluginSwitchWorksFromTheKeyboard() {
        QVERIFY(RestartWithPlugins("{}"));
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugins");
        QTRY_VERIFY_WITH_TIMEOUT(
            PluginSwitch(*window, "alpha") != nullptr &&
                PluginSwitch(*window, "alpha")->width() > 0,
            TIMEOUT_MS);
        QQuickItem* alpha = PluginSwitch(*window, "alpha");
        alpha->forceActiveFocus(Qt::TabFocusReason);
        QCOMPARE(Focused(*window), alpha);
        QQuickItem* ring = FindItem(alpha, "switchRing");
        QVERIFY(ring != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(ring->isVisible(), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "plugins-focused"));
        QTest::keyClick(window->Window(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("plugins").toObject().value("disabled"),
            QJsonValue(QJsonArray{"alpha"}), TIMEOUT_MS);
        QVERIFY(!alpha->property("checked").toBool());
        // The keyboard stays on the switch: the rows are not made anew.
        QCOMPARE(Focused(*window), alpha);
    }

    // The window is no smaller than its layout: it has a least size, and a
    // window made smaller than that (the default one is) is brought up to it.
    // At the least size no name of a category is cut and the page is in sight.
    void TheWindowHasALeastSizeThatShowsTheCategoriesAndThePage() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(MinimumWidth(*window) > 0);
        QVERIFY(MinimumHeight(*window) > 0);
        WaitForLeastSize(*window);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Window()->width() >= MinimumWidth(*window) &&
                window->Window()->height() >= MinimumHeight(*window),
            TIMEOUT_MS);
        // The page asks for its title and a row of a form, whatever the list
        // of the categories asks for, and the window is no smaller than the
        // larger of the two, with the margins.
        QQuickItem* firstBox = window->Find("terminalFamilyBox");
        QVERIFY(firstBox != nullptr);
        const qreal pageLeast =
            window->Object->property("pageLeastHeight").toReal();
        QVERIFY(pageLeast > firstBox->implicitHeight());
        const qreal contentMargin =
            window->Object->property("contentMargin").toReal();
        QVERIFY(MinimumHeight(*window) >= pageLeast + 2 * contentMargin);
        QQuickItem* categories = window->Find("categoryList");
        QVERIFY(categories != nullptr);
        QVERIFY(MinimumHeight(*window) >=
                categories->implicitHeight() + 2 * contentMargin);
        ResizeWindow(*window,
                     QSize(MinimumWidth(*window), MinimumHeight(*window)));
        const QStringList keys{"appearance", "keys", "updates", "plugins",
                               "plugin:" + FIXTURE};
        for (const QString& key : keys) {
            Choose(*window, key);
            QTRY_COMPARE_WITH_TIMEOUT(window->FindAll("categoryItem").size(),
                                      static_cast<qsizetype>(keys.size()),
                                      TIMEOUT_MS);
            for (QQuickItem* row : window->FindAll("categoryItem")) {
                QQuickItem* text = FindItem(row, "categoryTitle");
                QVERIFY(text != nullptr);
                QTRY_VERIFY_WITH_TIMEOUT(text->width() > 0, TIMEOUT_MS);
                QVERIFY2(!text->property("truncated").toBool(),
                         qPrintable(row->property("text").toString()));
            }
            // The page of the category is shown, with a width, inside the
            // window.
            const QString page = key == "appearance" ? "appearancePage"
                                 : key == "keys"     ? "keysPage"
                                 : key == "updates"  ? "updatesPage"
                                 : key == "plugins"  ? "pluginsPage"
                                                     : "pluginSettings";
            QQuickItem* shown = nullptr;
            QTRY_VERIFY2_WITH_TIMEOUT(
                [&] {
                    shown = nullptr;
                    for (QQuickItem* candidate : window->FindAll(page)) {
                        if (candidate->isVisible()) {
                            shown = candidate;
                        }
                    }
                    return shown != nullptr;
                }(),
                qPrintable(page), TIMEOUT_MS);
            const auto inWindow = [&] {
                const QRectF at = shown->mapRectToScene(
                    QRectF(0, 0, shown->width(), shown->height()));
                return shown->width() > 0 && at.left() >= 0 &&
                       at.right() <= window->Window()->width();
            };
            QTRY_VERIFY2_WITH_TIMEOUT(inWindow(), qPrintable(page), TIMEOUT_MS);
            // The page is in sight vertically too, with a height, and its
            // first control is in the part that shows.
            QQuickItem* scroll = window->Find("settingsScroll");
            QVERIFY(scroll != nullptr);
            const auto areaOf = [&] {
                return scroll->mapRectToScene(
                    QRectF(0, 0, scroll->width(), scroll->height()));
            };
            QTRY_VERIFY2_WITH_TIMEOUT(
                areaOf().height() > 0 && areaOf().top() >= 0 &&
                    areaOf().bottom() <= window->Window()->height(),
                qPrintable(page), TIMEOUT_MS);
            const QString first = key == "appearance" ? "terminalFamilyBox"
                                  : key == "keys"     ? "openKeymapButton"
                                  : key == "updates"  ? "updatesCheckSwitch"
                                  : key == "plugins"  ? "pluginSwitch"
                                                      : "fixtureField";
            // The first control may be a delegate of a list that roostd fills
            // (the Plugins page) or a slot that loads: wait for it, then take
            // it. On macOS the Keys page starts with the group of Option as
            // Alt.
            QQuickItem* control = nullptr;
            QTRY_VERIFY2_WITH_TIMEOUT(
                [&] {
                    control = window->Find(first);
                    if (key == "keys" &&
                        window->Find("optionAsAltBox") != nullptr &&
                        window->Find("optionAsAltBox")->isVisible()) {
                        control = window->Find("optionAsAltBox");
                    }
                    return control != nullptr;
                }(),
                qPrintable(first), TIMEOUT_MS);
            QTRY_VERIFY2_WITH_TIMEOUT(
                [&] {
                    const QRectF at = control->mapRectToScene(
                        QRectF(0, 0, control->width(), control->height()));
                    return control->height() > 0 &&
                           at.top() >= areaOf().top() &&
                           at.bottom() <= areaOf().bottom();
                }(),
                qPrintable(first), TIMEOUT_MS);
            // The least size does not change with the page that is shown.
            QCOMPARE(window->Window()->size(),
                     QSize(MinimumWidth(*window), MinimumHeight(*window)));
        }
    }

    // The least height follows the text above the first control of the Keys
    // page, not only the Appearance page: at a UI font that wraps the help
    // more, the button of the page is still inside the visible part at the
    // least size.
    void TheLeastHeightKeepsTheFirstControlOfKeysInSightWithALargeFont() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(window->Edit("uiSizeField", "30"));
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Singleton->theme()->uiFont().pointSizeF(), 30.0,
            TIMEOUT_MS);
        WaitForLeastSize(*window);
        Choose(*window, "keys");
        ResizeWindow(*window,
                     QSize(MinimumWidth(*window), MinimumHeight(*window)));
        QQuickItem* scroll = window->Find("settingsScroll");
        // On macOS the Keys page starts with the group of Option as Alt.
        QQuickItem* control = window->Find("openKeymapButton");
        if (window->Find("optionAsAltBox") != nullptr &&
            window->Find("optionAsAltBox")->isVisible()) {
            control = window->Find("optionAsAltBox");
        }
        QVERIFY(scroll != nullptr && control != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Window()->height() >= MinimumHeight(*window) &&
                control->isVisible() && control->height() > 0,
            TIMEOUT_MS);
        // The least height may grow as the page is laid out: ask again, at
        // the least height.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const QRectF at = control->mapRectToScene(
                    QRectF(0, 0, control->width(), control->height()));
                const QRectF area = scroll->mapRectToScene(
                    QRectF(0, 0, scroll->width(), scroll->height()));
                // The area has its size at the least height, not the one from
                // before.
                return window->Window()->height() == MinimumHeight(*window) &&
                       area.bottom() <= window->Window()->height() &&
                       at.top() >= area.top() && at.bottom() <= area.bottom();
            }(),
            TIMEOUT_MS);
    }

    // The list and the page are told apart by a line of `line`, 1 px wide,
    // the inner height of the card, between the right edge of the list and the
    // page, which starts the padding of a panel after it. The text of a
    // category stands nearer the edge of the window than with the margins of a
    // card in a window (windowMargin, panelPadding) and its row.
    void ALineSeparatesTheCategoriesFromThePageAndTheMarginsAreSmall() {
        auto window = OpenWindow();
        QVERIFY(window);
        WaitForLeastSize(*window);
        const auto sceneRect = [](const QQuickItem* item) {
            return item->mapRectToScene(
                QRectF(0, 0, item->width(), item->height()));
        };
        // The sizes of the table in design.md §18, not read back
        // from the window.
        constexpr qreal border = 1;
        constexpr qreal cardMargin = 8;
        constexpr qreal listInset = 4;
        const qreal categoryPadding =
            window->Object->property("categoryPadding").toReal();
        const qreal oldTextLeft =
            Theme::windowMargin() + Theme::panelPadding() + categoryPadding;
        QQuickItem* card = window->Find("settingsCard");
        QQuickItem* separator = window->Find("categorySeparator");
        QQuickItem* list = window->Find("categoryList");
        QQuickItem* scroll = window->Find("settingsScroll");
        QVERIFY(card != nullptr && separator != nullptr && list != nullptr &&
                scroll != nullptr);
        const QStringList keys{"appearance", "keys", "updates", "plugins",
                               "plugin:" + FIXTURE};
        for (const QString& key : keys) {
            Choose(*window, key);
            QTRY_COMPARE_WITH_TIMEOUT(window->FindAll("categoryItem").size(),
                                      static_cast<qsizetype>(keys.size()),
                                      TIMEOUT_MS);
            const QRectF cardAt = sceneRect(card);
            QTRY_VERIFY2_WITH_TIMEOUT(sceneRect(separator).width() == 1 &&
                                          sceneRect(scroll).width() > 0,
                                      qPrintable(key), TIMEOUT_MS);
            const QRectF lineAt = sceneRect(separator);
            QCOMPARE(separator->property("color").value<QColor>(),
                     window->Singleton->theme()->line());
            QCOMPARE(lineAt.top(), cardAt.top() + border);
            QCOMPARE(lineAt.bottom(), cardAt.bottom() - border);
            QCOMPARE(sceneRect(list).right() + listInset, lineAt.left());
            QCOMPARE(sceneRect(scroll).left(),
                     lineAt.right() + Theme::panelPadding());
        }
        // The text of a category, and the ring of the first row inside the
        // window, inside the card.
        const QList<QQuickItem*> rows = window->FindAll("categoryItem");
        QVERIFY(!rows.isEmpty());
        for (QQuickItem* row : rows) {
            auto* text = row->property("contentItem").value<QQuickItem*>();
            QVERIFY(text != nullptr);
            QCOMPARE(sceneRect(text).left(),
                     cardMargin + border + listInset + categoryPadding);
            QVERIFY(sceneRect(text).left() < oldTextLeft);
        }
        QCOMPARE(sceneRect(list).left(), cardMargin + border + listInset);
        QQuickItem* first = rows.first();
        for (QQuickItem* row : rows) {
            if (sceneRect(row).top() < sceneRect(first).top()) {
                first = row;
            }
        }
        // The ring of the first row, with the row chosen and the list focused.
        Choose(*window, keys.first());
        window->Window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window->Window()));
        list->forceActiveFocus();
        QTRY_VERIFY(list->hasActiveFocus());
        auto* background = first->property("background").value<QQuickItem*>();
        QVERIFY(background != nullptr);
        QQuickItem* ringItem = background->findChild<QQuickItem*>("focusRing");
        QVERIFY(ringItem != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(ringItem->isVisible(), TIMEOUT_MS);
        QVERIFY(ringItem->property("border")
                    .value<QObject*>()
                    ->property("width")
                    .toReal() > 0);
        const QRectF ring = sceneRect(ringItem);
        const QRectF inner =
            sceneRect(card).adjusted(border, border, -border, -border);
        QVERIFY(inner.contains(ring));
        QCOMPARE(sceneRect(card).left(), cardMargin);
        QVERIFY(QRectF(QPointF(0, 0), QSizeF(window->Window()->size()))
                    .contains(ring));
    }

    // A page of a plugin that declares a least width keeps it; one that
    // declares nothing (the fixture's) does not raise the least size.
    void APluginPageKeepsItsLeastWidthAndASilentOneAsksForNone() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddPlugin(*Daemon_, "wide-fixture", "qml/Settings.qml",
                          {{"qml/Settings.qml", R"(
import QtQuick
import QtQuick.Layouts
Item {
    property string pluginId
    implicitHeight: 20
    Layout.minimumWidth: 1200
}
)"}}));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            CategoryTitles(*window).contains("wide-fixture"), TIMEOUT_MS);
        WaitForLeastSize(*window);
        Choose(*window, "plugin:wide-fixture");
        QTRY_VERIFY_WITH_TIMEOUT(MinimumWidth(*window) > 1200, TIMEOUT_MS);
        Choose(*window, "plugin:" + FIXTURE);
        QTRY_VERIFY_WITH_TIMEOUT(MinimumWidth(*window) < 1200, TIMEOUT_MS);
    }

    // The least size follows the font of the window.
    void TheLeastSizeGrowsWithTheFontOfTheWindow() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_VERIFY_WITH_TIMEOUT(window->FindAll("keymapRow").size() == 2,
                                 TIMEOUT_MS);
        const int before = MinimumWidth(*window);
        Choose(*window, "appearance");
        QVERIFY(window->Edit("uiSizeField", "24"));
        QTRY_COMPARE_WITH_TIMEOUT(window->Document().value("uiFontSize"),
                                  QJsonValue(24), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(MinimumWidth(*window) > before, TIMEOUT_MS);
    }

    // The capture area has a frame like a field of a form: `line` while the
    // keyboard is elsewhere, the ring of `focus` (which replaces the frame)
    // while the area has it.
    void TheCaptureAreaShowsTheRingWhileItHasTheKeyboard() {
        // Tab as on a Mac with Full Keyboard Access off (issue 736).
        const roost::testing::ScopedTabFocusTextControls textControlsOnly;
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        const Theme* theme = window->Singleton->theme();
        QQuickItem* frame = window->Find("keyCaptureFrame");
        QVERIFY(frame != nullptr);
        const auto border = [&](const char* name) {
            return QQmlProperty(frame, name).read();
        };
        QTRY_COMPARE_WITH_TIMEOUT(border("border.width").toInt(),
                                  theme->cursorRingWidth(), TIMEOUT_MS);
        QCOMPARE(border("border.color").value<QColor>(), theme->focus());
        // Shift+Tab from the area reaches Cancel too, and Tab comes back.
        QTest::keyClick(window->Window(), Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("keyCaptureCancel")->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("keyCapture")->hasActiveFocus(),
                                 TIMEOUT_MS);
        // Tab leaves the area for a button: the frame is the hairline again.
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("keyCaptureCancel")->hasActiveFocus(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(border("border.width").toInt(), 1,
                                  TIMEOUT_MS);
        QCOMPARE(border("border.color").value<QColor>(),
                 theme->controlBorder());
        // And back: Shift+Tab from the button returns to the area.
        QTest::keyClick(window->Window(), Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("keyCapture")->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    // The handle of the scroll bar of the page is a token (`textMuted`
    // through the palette of the window), not the `mid` of the default
    // palette of Fusion.
    void TheScrollBarHandleOfThePageIsAToken() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* scroll = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (scroll = window->Find("settingsScroll")) != nullptr, TIMEOUT_MS);
        QQuickItem* bar = nullptr;
        for (QQuickItem* child : scroll->childItems()) {
            if (QByteArray(child->metaObject()->className())
                    .contains("ScrollBar")) {
                bar = child;
            }
        }
        QVERIFY(bar != nullptr);
        auto* handle = bar->property("contentItem").value<QObject*>();
        QVERIFY(handle != nullptr);
        QCOMPARE(QQmlProperty(handle, "color").read().value<QColor>(),
                 window->Singleton->theme()->textMuted());
    }

    // The page does not fit at the size the window opens with: its bar shows
    // at the right edge, the height of the view, not as a dot at (0, 0).
    void TheBarOfThePageShowsAtTheRightEdge() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* scroll = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (scroll = window->Find("settingsScroll")) != nullptr, TIMEOUT_MS);
        QQuickItem* bar = nullptr;
        for (QQuickItem* child : scroll->childItems()) {
            if (QByteArray(child->metaObject()->className())
                    .contains("ScrollBar") &&
                child->property("vertical").toBool()) {
                bar = child;
            }
        }
        QVERIFY(bar != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(bar->property("size").toReal() < 1,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible(), TIMEOUT_MS);
        QCOMPARE(bar->x(), scroll->width() - bar->width());
        QCOMPARE(bar->height(), scroll->property("availableHeight").toReal());
    }

    // The width of the capture dialog is the value of the table of sizes
    // (design.md §18, "Радиусы и размеры").
    void TheDialogTakesTheSizeOfTheTable() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        QCOMPARE(CaptureDialog(*window)->property("width").toInt(), 420);
    }

    // Escape leaves the dialog and writes nothing: the file is as it was and
    // the keys are the same.
    void EscapeCancelsTheCapture() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        QVERIFY(DialogIsOpen(*window));
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QCOMPARE(KeysOf(*window, HELLO),
                 (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}));
        NothingBeforeTheBarrierWasWritten(*window);
    }

    // A key that another command holds is warned of with its name; Cancel
    // writes nothing.
    void ACommandThatWouldLoseAKeyIsNamedAndCancelWritesNothing() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        PressCtrlAlt(*window, Qt::Key_O);

        QTRY_COMPARE_WITH_TIMEOUT(
            DialogText(*window, "keyConflict"),
            QString("Ctrl+Alt+O is bound to Other; it will lose this key"),
            TIMEOUT_MS);
        QVERIFY(DialogIsOpen(*window));
        QVERIFY(window->Find("keyConflictConfirm")->isVisible());
        // The keyboard is on Cancel, with the ring of the focus.
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("keyCaptureCancel")->property("visualFocus").toBool(),
            TIMEOUT_MS);
        // The main button names the action (19-ux.md), not "Confirm".
        QCOMPARE(
            window->Find("keyConflictConfirm")->property("text").toString(),
            QString("Move key"));
        QCOMPARE(KeysOf(*window, OTHER), QStringList{"Ctrl+Alt+O"});

        ClickInDialog(*window, "keyCaptureCancel");
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QCOMPARE(KeysOf(*window, OTHER), QStringList{"Ctrl+Alt+O"});
        QCOMPARE(KeysOf(*window, HELLO),
                 (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}));
        QCOMPARE(HoldersOf(*window, "Ctrl+Alt+O"), 1);
        NothingBeforeTheBarrierWasWritten(*window);
    }

    // Confirm: the command has the key and the other gives it up in the table;
    // the key is on one command only.
    void ConfirmingTheWarningMovesAKeyOfAPlugin() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        PressCtrlAlt(*window, Qt::Key_O);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogText(*window, "keyConflict").isEmpty(),
                                 TIMEOUT_MS);
        ClickInDialog(*window, "keyConflictConfirm");

        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            KeysOf(*window, HELLO),
            (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J", "Ctrl+Alt+O"}),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER), QStringList{},
                                  TIMEOUT_MS);
        QCOMPARE(HoldersOf(*window, "Ctrl+Alt+O"), 1);
        // The file says it as well: this command has the entry of the key. The
        // other has no record that takes it off: by then an entry of this
        // command holds the key, and roostd does not write a removal for a key
        // that another command's entry holds (it cannot tell the loser from a
        // command whose key is only shadowed).
        QVERIFY(EntriesOf(HELLO).contains(OwnEntry(HELLO, "Ctrl+Alt+O")));
        QCOMPARE(UnbindsOf("Ctrl+Alt+O"), 0);
        QVERIFY(EntriesOf(OTHER).isEmpty());
    }

    // The second call of the move (the key of a plugin the other gave up)
    // changes no file: roostd answers {changed: false}, no table follows, and
    // the window does not wait for one. The timeout is far above the test's
    // wait, so only that answer can close the dialog in time.
    void ConfirmingTheMoveOfAPluginKeyDoesNotWaitForATableThatDoesNotCome() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QVERIFY(
            window->Object->setProperty("keysWriteTimeout", 10 * TIMEOUT_MS));
        QVERIFY(OpenCapture(*window, HELLO));
        PressCtrlAlt(*window, Qt::Key_O);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogText(*window, "keyConflict").isEmpty(),
                                 TIMEOUT_MS);
        ClickInDialog(*window, "keyConflictConfirm");

        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QVERIFY(!KeysWriting(*window));
        QVERIFY(window->Object->property("keysError").toString().isEmpty());
        QCOMPARE(HoldersOf(*window, "Ctrl+Alt+O"), 1);
    }

    // "Move key" is off while the write runs, and a disabled item drops the
    // keyboard to the window: a press of the keyboard on it gives the
    // keyboard to Cancel before that (19-ux.md, "Фокус"). The keyboard is
    // read at the moment the dialog turns busy.
    void MoveKeyByTheKeyboardGivesTheKeyboardToCancelWhileItWrites() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        PressCtrlAlt(*window, Qt::Key_O);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogText(*window, "keyConflict").isEmpty(),
                                 TIMEOUT_MS);

        QObject* dialog = CaptureDialog(*window);
        QVERIFY(dialog != nullptr);
        QStringList heldWhenBusy;
        OnSignal record([&] {
            if (dialog->property("busy").toBool()) {
                const QQuickItem* held = window->Window()->activeFocusItem();
                heldWhenBusy.append(held == nullptr ? QString("none")
                                                    : held->objectName());
            }
        });
        QObject::connect(dialog, SIGNAL(busyChanged()), &record, SLOT(Run()));
        PressOn(
            *window, [&] { return window->Find("keyConflictConfirm"); },
            Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QVERIFY(!heldWhenBusy.isEmpty());
        QCOMPARE(heldWhenBusy.first(), QString("keyCaptureCancel"));
    }

    // The same with a key that the user's file gave to the other command: its
    // entry is gone from the file, and the table has the key on one command.
    void ConfirmingTheWarningMovesAKeyOfTheFile() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, OTHER));
        PressCtrlAlt(*window, Qt::Key_H);
        QTRY_COMPARE_WITH_TIMEOUT(
            DialogText(*window, "keyConflict"),
            QString("Ctrl+Alt+H is bound to Hello; it will lose this key"),
            TIMEOUT_MS);
        ClickInDialog(*window, "keyConflictConfirm");

        // Both writes are done when the dialog, which waits for the second,
        // has closed.
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+O"}),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);
        QCOMPARE(HoldersOf(*window, "Ctrl+Alt+H"), 1);
        // The entry of the user was one for both platforms: the other keeps
        // its key on the command that had it.
        QCOMPARE(EntriesOf(HELLO),
                 QList<QJsonObject>{OtherEntry(HELLO, "Ctrl+Alt+H")});
        QCOMPARE(EntriesOf(OTHER).size(), 1);
        QVERIFY(EntriesOf(OTHER).contains(OwnEntry(OTHER, "Ctrl+Alt+H")));
    }

    // A key that a command has needs no write: it is said so in the dialog.
    void AKeyThatTheCommandHasIsSaidSo() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        PressCtrlAlt(*window, Qt::Key_J);
        QTRY_COMPARE_WITH_TIMEOUT(
            DialogText(*window, "keyProblem"),
            QString("Ctrl+Alt+J is already a key of Hello"), TIMEOUT_MS);
        QVERIFY(DialogIsOpen(*window));
        QVERIFY(DialogText(*window, "keyConflict").isEmpty());
    }

    void AKeyThatDoesNotParseIsRefusedWithTheReason_data() {
        QTest::addColumn<int>("key");
        QTest::addColumn<int>("modifiers");
        QTest::addColumn<QString>("reason");
        // No Ctrl, Alt or Cmd and no panel type: it would take the text typed
        // into any panel.
        QTest::newRow("a bare letter") << int(Qt::Key_X) << int(Qt::NoModifier)
                                       << "has no Cmd, Ctrl or Alt";
        // A letter of another script is no key of the table.
        QTest::newRow("a letter of another script")
            << 0x0416 << int(CTRL | Qt::AltModifier) << "Ctrl+Alt+\u0416";
    }

    // The refusal of roostd is shown in the dialog, which stays open for
    // another key; nothing is written.
    void AKeyThatDoesNotParseIsRefusedWithTheReason() {
        QFETCH(int, key);
        QFETCH(int, modifiers);
        QFETCH(QString, reason);
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        QTest::keyClick(
            window->Window(), static_cast<Qt::Key>(key),
            Qt::KeyboardModifiers::fromInt(static_cast<unsigned>(modifiers)));

        QTRY_VERIFY_WITH_TIMEOUT(
            DialogText(*window, "keyProblem").contains(reason), TIMEOUT_MS);
        QVERIFY(DialogIsOpen(*window));
        QCOMPARE(KeysOf(*window, HELLO),
                 (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}));
        // The dialog still takes keys: the next one is set.
        PressCtrlAlt(*window, Qt::Key_K);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        KeymapEdited_ = true;
        QTRY_COMPARE_WITH_TIMEOUT(
            KeysOf(*window, HELLO),
            (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J", "Ctrl+Alt+K"}),
            TIMEOUT_MS);
        QVERIFY(DialogText(*window, "keyProblem").isEmpty());
    }

    // The file is shared by a Mac and a Linux machine: what the command has on
    // the platform that the window is not on is sent as it is, so that a key
    // set here does not take a key away there.
    void TheKeysOfTheOtherPlatformStay() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(KeymapPath(),
                          R"([
  {"key": "Ctrl+Alt+L", "mac": "Cmd+Alt+L", "command": "settings-fixture.hello"},
  {"key": "Ctrl+Alt+P", "mac": null, "command": "settings-fixture.hello"}
])"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QStringList mine =
            ON_MAC ? QStringList{"Cmd+Alt+L", "Ctrl+Alt+J"}
                   : QStringList{"Ctrl+Alt+J", "Ctrl+Alt+L", "Ctrl+Alt+P"};
        mine.sort();
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO), mine, TIMEOUT_MS);

        QVERIFY(OpenCapture(*window, HELLO));
        PressCtrlAlt(*window, Qt::Key_K);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        mine.append("Ctrl+Alt+K");
        mine.sort();
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO), mine, TIMEOUT_MS);

        // The other platform's table, as roostd resolves it: it has what it
        // had, and not the key set here.
        const QFuture<rpc::Result> other =
            window->Api->Keymap().GetOtherPlatform();
        QVERIFY(WaitFor(other));
        QVERIFY(other.result());
        QStringList theirs;
        for (const QJsonValue& value :
             other.result()->toObject().value("bindings").toArray()) {
            const QJsonObject binding = value.toObject();
            if (binding.value("command") == HELLO) {
                theirs.append(binding.value("key").toString());
            }
        }
        theirs.sort();
        QStringList expected =
            ON_MAC ? QStringList{"Ctrl+Alt+J", "Ctrl+Alt+L", "Ctrl+Alt+P"}
                   : QStringList{"Cmd+Alt+L", "Ctrl+Alt+J"};
        expected.sort();
        QCOMPARE(theirs, expected);
    }

    // The window waits for the table that follows a write before it takes the
    // next action on the keys: a second "x" while the first is not in the
    // table is not taken (the controls are off, and the window says it is
    // saving), so neither is lost; the second goes when the first is in.
    void TwoRemovalsInARowDoNotUndoEachOther() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        // The buttons are found after each wait (the rows are made anew when
        // a table arrives), and not used across one.
        Click(*window,
              [&] { return RemoveButtonOf(*window, HELLO, "Ctrl+Alt+H"); });
        // The table is 100 ms behind the write at the least, and the event
        // loop has not run since the click.
        QVERIFY(KeysWriting(*window));
        QVERIFY(IsShown(*window, "keysStatus"));
        QQuickItem* removePlugin = RemoveButtonOf(*window, HELLO, "Ctrl+Alt+J");
        QVERIFY(removePlugin != nullptr && !removePlugin->isEnabled());
        QVERIFY(!IsEnabled(*window, HELLO, "addKeyButton"));
        // A second click on the button that is off, with no wait between
        // finding it and the click: it is not taken.
        QTest::mouseClick(window->Window(), Qt::LeftButton, Qt::NoModifier,
                          removePlugin
                              ->mapToScene(QPointF(removePlugin->width() / 2,
                                                   removePlugin->height() / 2))
                              .toPoint());

        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QVERIFY(!IsShown(*window, "keysStatus"));
        // The second click was not taken, and the first was not undone.
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);
        QCOMPARE(UnbindsOf("Ctrl+Alt+J"), 0);

        // The same click now, with the table in: both are taken off.
        QVERIFY(IsRemoveEnabled(*window, HELLO, "Ctrl+Alt+J"));
        Click(*window,
              [&] { return RemoveButtonOf(*window, HELLO, "Ctrl+Alt+J"); });
        QTRY_VERIFY_WITH_TIMEOUT(
            KeysOf(*window, HELLO).isEmpty() && !KeysWriting(*window),
            TIMEOUT_MS);
        QCOMPARE(UnbindsOf("Ctrl+Alt+J"), 1);
        QVERIFY(EntriesOf(HELLO).contains(OtherEntry(HELLO, "Ctrl+Alt+H")));
        QCOMPARE(EntriesOf(HELLO).size(), 1);
    }

    // The same in the capture dialog: a chord pressed while the write of the
    // one before is not in the table is not taken, and the dialog says it is
    // saving; the first chord is not lost.
    void TwoChordsInARowDoNotLoseTheFirst() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        PressCtrlAlt(*window, Qt::Key_K);
        QVERIFY(KeysWriting(*window));
        QVERIFY(DialogIsOpen(*window));
        QCOMPARE(DialogText(*window, "keyCaptureHint"),
                 QString("Saving the key…"));
        PressCtrlAlt(*window, Qt::Key_L);

        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            KeysOf(*window, HELLO),
            (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J", "Ctrl+Alt+K"}),
            TIMEOUT_MS);
        QVERIFY(EntriesOf(HELLO).contains(OwnEntry(HELLO, "Ctrl+Alt+K")));
        QCOMPARE(EntriesOf(HELLO).size(), 2);
        // Nothing of the dropped chord is left in the dialog.
        QVERIFY(DialogText(*window, "keyProblem").isEmpty());
    }

    // The warning of a key is made from the table of the moment it is shown;
    // the set that Confirm writes is made from the table of the moment it is
    // confirmed: a key that another window, or a hand edit, gave the command
    // meanwhile is kept.
    void AChangeOfTheFileWhileTheDialogIsOpenIsNotOverwrittenByConfirm() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        PressCtrlAlt(*window, Qt::Key_O);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogText(*window, "keyConflict").isEmpty(),
                                 TIMEOUT_MS);

        QVERIFY(WriteFile(
            KeymapPath(),
            R"([{"key": "Ctrl+Alt+H", "command": "settings-fixture.hello"},
 {"key": "Ctrl+Alt+M", "command": "settings-fixture.hello"}])"));
        QTRY_COMPARE_WITH_TIMEOUT(
            KeysOf(*window, HELLO),
            (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J", "Ctrl+Alt+M"}),
            TIMEOUT_MS);
        ClickInDialog(*window, "keyConflictConfirm");

        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J",
                                               "Ctrl+Alt+M", "Ctrl+Alt+O"}),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER), QStringList{},
                                  TIMEOUT_MS);
        QVERIFY(EntriesOf(HELLO).contains(
            QJsonObject{{"command", HELLO}, {"key", "Ctrl+Alt+M"}}));
    }

    // The command got the key meanwhile (by the file): there is nothing to
    // take from another, no write is made, and the dialog says so.
    void AKeyThatTheCommandGotWhileTheWarningIsShownIsNotWritten() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, OTHER));
        PressCtrlAlt(*window, Qt::Key_H);
        QTRY_COMPARE_WITH_TIMEOUT(
            DialogText(*window, "keyConflict"),
            QString("Ctrl+Alt+H is bound to Hello; it will lose this key"),
            TIMEOUT_MS);
        const QByteArray edited =
            R"([{"key": "Ctrl+Alt+H", "command": "settings-fixture.other"}])";
        QVERIFY(WriteFile(KeymapPath(), edited));
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+O"}),
                                  TIMEOUT_MS);
        ClickInDialog(*window, "keyConflictConfirm");
        QTRY_COMPARE_WITH_TIMEOUT(
            DialogText(*window, "keyProblem"),
            QString("Ctrl+Alt+H is already a key of Other"), TIMEOUT_MS);
        QVERIFY(DialogText(*window, "keyConflict").isEmpty());
        QVERIFY(DialogIsOpen(*window));
        QVERIFY(!KeysWriting(*window));
        QCOMPARE(KeymapBytes(), edited);
        // The file is the test's own edit now: cleanup() compares it with the
        // one the test began with.
        KeymapEdited_ = true;
    }

    // Another command holds the key by the time of Confirm: the user is
    // warned of that one, not asked to confirm what was shown, and nothing is
    // written. The plugin `second` is loaded first and holds the key of its
    // own command Other; the file then gives the key to the Other of the
    // fixture.
    void AKeyThatChangedHandsWhileTheWarningIsShownIsWarnedOfAgain() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddPlugin(*Daemon_, "second", "", {}));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        const QString second = "second.other";
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, second),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        PressCtrlAlt(*window, Qt::Key_O);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogText(*window, "keyConflict").isEmpty(),
                                 TIMEOUT_MS);
        QCOMPARE(window->Object->property("held").toMap().value("command"),
                 QVariant(second));
        const QByteArray edited =
            R"([{"key": "Ctrl+Alt+O", "command": "settings-fixture.other"}])";
        QVERIFY(WriteFile(KeymapPath(), edited));
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, second), QStringList{},
                                  TIMEOUT_MS);
        ClickInDialog(*window, "keyConflictConfirm");
        QCOMPARE(window->Object->property("held").toMap().value("command"),
                 QVariant(OTHER));
        QVERIFY(!KeysWriting(*window));
        QVERIFY(DialogIsOpen(*window));
        QVERIFY(!DialogText(*window, "keyConflict").isEmpty());
        QCOMPARE(KeymapBytes(), edited);
        // Cancel writes nothing: what follows it, the barrier, is the only
        // write that the file has.
        ClickInDialog(*window, "keyCaptureCancel");
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        NothingBeforeTheBarrierWasWritten(
            *window, QJsonDocument::fromJson(edited).array());
    }

    // The plugin gives J to Hello, a line of the file gives it to Other. The
    // user adds K to Hello and has not touched J: the window sends the set it
    // sees, [K], and roostd does not unbind J for Hello (a `command: null`
    // entry would keep J from Hello for good). J stays on Other; when the line
    // of Other goes, J is Hello's again.
    void AKeyOfThePluginThatAnEntryOfAnotherCommandHoldsIsNotUnbound() {
        KeymapEdited_ = true;
        const QByteArray edited =
            R"([{"key": "Ctrl+Alt+J", "command": "settings-fixture.other"}])";
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QVERIFY(WriteFile(KeymapPath(), edited));
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  (QStringList{"Ctrl+Alt+J", "Ctrl+Alt+O"}),
                                  TIMEOUT_MS);
        QVERIFY(!KeysOf(*window, HELLO).contains("Ctrl+Alt+J"));

        QVERIFY(OpenCapture(*window, HELLO));
        PressCtrlAlt(*window, Qt::Key_K);
        QTRY_VERIFY_WITH_TIMEOUT(
            KeysOf(*window, HELLO).contains("Ctrl+Alt+K") &&
                !KeysWriting(*window),
            TIMEOUT_MS);
        QCOMPARE(UnbindsOf("Ctrl+Alt+J"), 0);
        // J is still Other's: the user did not take it.
        QVERIFY(!KeysOf(*window, HELLO).contains("Ctrl+Alt+J"));
        QVERIFY(KeysOf(*window, OTHER).contains("Ctrl+Alt+J"));

        // The line of Other goes: J comes back to Hello.
        QVERIFY(WriteFile(
            KeymapPath(),
            R"([{"key": "Ctrl+Alt+K", "command": "settings-fixture.hello"}])"));
        QTRY_VERIFY_WITH_TIMEOUT(KeysOf(*window, HELLO).contains("Ctrl+Alt+J"),
                                 TIMEOUT_MS);
        QVERIFY(!KeysOf(*window, OTHER).contains("Ctrl+Alt+J"));
    }

    // A write that changes nothing is answered and has no table after it:
    // the controls do not stay off for it. The wait is long until the answer
    // is there (a slow roostd cannot make it time out), and short after it:
    // nothing is expected to come then, so the short wait is only how long
    // the test gives the table that does not come.
    void AWriteThatChangesNothingEndsByTheTimeout() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QVERIFY(
            window->Object->setProperty("keysWriteTimeout", 10 * TIMEOUT_MS));
        // Reset of a command that has nothing of the user's: roostd answers
        // and writes nothing, so it publishes no table.
        const QVariant row = QVariantMap{{"command", OTHER}, {"when", ""}};
        QVERIFY(QMetaObject::invokeMethod(window->Object.get(), "resetKeys",
                                          Q_ARG(QVariant, row)));
        QVERIFY(KeysWriting(*window));
        QVERIFY(IsShown(*window, "keysStatus"));
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Object->property("keysAnswered").toBool(), TIMEOUT_MS);
        QVERIFY(KeysWriting(*window));
        QVERIFY(window->Object->setProperty("keysWriteTimeout", 300));
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QVERIFY(!IsShown(*window, "keysStatus"));
        QVERIFY(IsEnabled(*window, OTHER, "removeKeyButton"));
        QVERIFY(window->Object->property("keysError").toString().isEmpty());
        QCOMPARE(KeysOf(*window, OTHER), QStringList{"Ctrl+Alt+O"});
    }

    // After a change of the keys the table makes the rows anew, and the button
    // that had the keyboard is gone (it was off during the write, besides): the
    // keyboard goes back to the row that the user was in, by key presses, as
    // Tab and Space do it. "Add key": back on its button of the row.
    void TheKeyboardIsOnAddKeyOfTheRowAfterAKeyIsAdded() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        PressOn(
            *window, [&] { return ButtonOf(*window, HELLO, "addKeyButton"); },
            Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("keyCapture") != nullptr &&
                window->Find("keyCapture")->hasActiveFocus(),
            TIMEOUT_MS);
        PressCtrlAlt(*window, Qt::Key_K);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            KeysOf(*window, HELLO),
            (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J", "Ctrl+Alt+K"}),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Focused(*window) != nullptr &&
                Focused(*window) == ButtonOf(*window, HELLO, "addKeyButton"),
            TIMEOUT_MS);
    }

    // "×": on the × of the next key of the row, else on its "Add key".
    void TheKeyboardGoesToTheNextKeyAfterAKeyIsTakenOff() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        // The plugin's key first, the file's after it.
        QCOMPARE(KeysInOrder(*window, HELLO),
                 (QStringList{"Ctrl+Alt+J", "Ctrl+Alt+H"}));
        PressOn(
            *window,
            [&] { return RemoveButtonOf(*window, HELLO, "Ctrl+Alt+J"); },
            Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+H"}, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Focused(*window) != nullptr &&
                Focused(*window) ==
                    RemoveButtonOf(*window, HELLO, "Ctrl+Alt+H"),
            TIMEOUT_MS);

        // The last key of the row: nothing is next, so "Add key".
        PressOn(
            *window,
            [&] { return RemoveButtonOf(*window, HELLO, "Ctrl+Alt+H"); },
            Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO), QStringList{},
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Focused(*window) != nullptr &&
                Focused(*window) == ButtonOf(*window, HELLO, "addKeyButton"),
            TIMEOUT_MS);
    }

    // "Reset": on the "Add key" of the row.
    void TheKeyboardIsOnAddKeyOfTheRowAfterReset() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        PressOn(
            *window,
            [&] { return ButtonOf(*window, HELLO, "resetKeysButton"); },
            Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Focused(*window) != nullptr &&
                Focused(*window) == ButtonOf(*window, HELLO, "addKeyButton"),
            TIMEOUT_MS);
    }

    // A user who goes on to another control while the write is under way
    // keeps the keyboard there: it is not taken back.
    void TheKeyboardIsNotTakenFromAControlTheUserWentTo() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        PressOn(
            *window,
            [&] { return RemoveButtonOf(*window, HELLO, "Ctrl+Alt+J"); },
            Qt::Key_Space);
        QVERIFY(KeysWriting(*window));
        QQuickItem* theme = window->Find("uiFamilyBox");
        QVERIFY(theme != nullptr);
        theme->forceActiveFocus(Qt::TabFocusReason);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+H"}, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QCOMPARE(Focused(*window), theme);
    }

    // A key of the plugins that another command's entry of the file holds is
    // not a change that Reset of this row can undo (the entry is the other
    // command's): the row has no Reset, and says who holds the key. The row
    // that has the entry does, and its Reset gives the key back.
    void AKeyThatAnotherCommandsEntryHoldsIsSaidAndHasNoReset() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(
            KeymapPath(),
            R"([{"key": "Ctrl+Alt+O", "command": "settings-fixture.hello"}])"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+J", "Ctrl+Alt+O"}),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(HeldNotes(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O is held by Hello"},
                                  TIMEOUT_MS);
        QCOMPARE(KeysOf(*window, OTHER), QStringList{});
        QVERIFY(HeldNotes(*window, HELLO).isEmpty());
        QQuickItem* otherReset = ButtonOf(*window, OTHER, "resetKeysButton");
        QVERIFY(otherReset != nullptr && !otherReset->isVisible());
        QQuickItem* helloReset = ButtonOf(*window, HELLO, "resetKeysButton");
        QVERIFY(helloReset != nullptr && helloReset->isVisible());

        // Reset of the row that has the entry takes it out of the file, and
        // the key is the other command's again.
        ClickInRow(*window, HELLO, "resetKeysButton");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!KeysWriting(*window), TIMEOUT_MS);
        QCOMPARE(KeymapFile().size(), 0);
        QVERIFY(HeldNotes(*window, OTHER).isEmpty());
        QVERIFY(!ButtonOf(*window, OTHER, "resetKeysButton")->isVisible());
        QVERIFY(!ButtonOf(*window, HELLO, "resetKeysButton")->isVisible());
    }

    // The wait for the answer ran out, and the answer comes after it: the
    // write was made, so "roostd did not answer" is wrong and goes, and the
    // table that follows is taken. roostd is stopped for the wait (a signal
    // of the test's own child, not a kill) and goes on afterwards.
    void ALateAnswerAfterTheTimeoutIsTheTruth() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}),
                                  TIMEOUT_MS);
        const auto pid = static_cast<pid_t>(Daemon_->ProcessId());
        QVERIFY(pid > 0);
        const auto resume = qScopeGuard([pid] { ::kill(pid, SIGCONT); });
        QVERIFY(window->Object->setProperty("keysWriteTimeout", 300));
        QCOMPARE(::kill(pid, SIGSTOP), 0);
        Click(*window,
              [&] { return RemoveButtonOf(*window, HELLO, "Ctrl+Alt+H"); });
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Object->property("keysError").toString(),
            QString("roostd did not answer the change of the keys"),
            TIMEOUT_MS);
        QVERIFY(!KeysWriting(*window));
        QCOMPARE(KeysOf(*window, HELLO),
                 (QStringList{"Ctrl+Alt+H", "Ctrl+Alt+J"}));

        QCOMPARE(::kill(pid, SIGCONT), 0);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Object->property("keysError").toString().isEmpty(),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);
        QVERIFY(!KeysWriting(*window));
        QVERIFY(!IsShown(*window, "keysError"));
    }

    // The error under the keys is announced when it appears, as the warning
    // of the dialog is.
    void TheErrorOfTheKeysIsAnnounced() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        QVERIFY(WriteFile(KeymapPath(), "[ not json"));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);
        const Announcements announced;
        Click(*window,
              [&] { return RemoveButtonOf(*window, HELLO, "Ctrl+Alt+J"); });
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "keysError"), TIMEOUT_MS);
        const QString text =
            window->Find("keysError")->property("text").toString();
        QVERIFY2(text.contains("keymap.json is not JSON"), qPrintable(text));
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(text), TIMEOUT_MS);
    }

    // A file that is not JSON is left as it is, and the window says so where
    // the user looks: under the keys, and in the dialog that was asked.
    void AFileThatIsNoJsonIsLeftAsItIsAndTheWindowSaysSo() {
        KeymapEdited_ = true;
        QVERIFY(Daemon_->Stop());
        const QByteArray broken =
            "[{\"key\": \"Ctrl+Alt+H\", \"command\": "
            "\"settings-fixture.hello\"";
        QVERIFY(WriteFile(KeymapPath(), broken));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        // The file is ignored: what the plugin gives is what the table has.
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, HELLO),
                                  QStringList{"Ctrl+Alt+J"}, TIMEOUT_MS);

        Click(*window,
              [&] { return RemoveButtonOf(*window, HELLO, "Ctrl+Alt+J"); });
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "keysError"), TIMEOUT_MS);
        QQuickItem* error = window->Find("keysError");
        QString text = error->property("text").toString();
        QVERIFY2(text.contains("keymap.json is not JSON (") &&
                     text.contains("), it is left as it is"),
                 qPrintable(text));
        QCOMPARE(KeymapBytes(), broken);
        QVERIFY(!KeysWriting(*window));

        // The dialog says the same, and stays for another key.
        QVERIFY(window->Object->setProperty("keysError", ""));
        QVERIFY(OpenCapture(*window, HELLO));
        PressCtrlAlt(*window, Qt::Key_K);
        QTRY_VERIFY_WITH_TIMEOUT(
            DialogText(*window, "keyProblem").contains("it is left as it is"),
            TIMEOUT_MS);
        QVERIFY(DialogIsOpen(*window));
        QCOMPARE(KeymapBytes(), broken);
        // After the dialog is closed the text is still under the keys.
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QVERIFY(IsShown(*window, "keysError"));
        QVERIFY(
            error->property("text").toString().contains("it is left as it is"));
        QCOMPARE(KeymapBytes(), broken);
    }

    // The first write of a Confirm succeeds and the second fails (the file
    // is broken between them): the dialog stays and says which command could
    // not give the key up, and the keys section keeps the text.
    void AFailureOfTheSecondWriteOfAConfirmIsSaid() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, HELLO));
        PressCtrlAlt(*window, Qt::Key_O);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogText(*window, "keyConflict").isEmpty(),
                                 TIMEOUT_MS);

        // At the answer of the first write, before the table that follows it
        // and before the second write is made: the file is garbage.
        const QByteArray broken = "[ not json";
        bool broke = false;
        OnSignal hook([&] {
            if (!broke && window->Object->property("keysAnswered").toBool()) {
                broke = true;
                WriteFile(KeymapPath(), broken);
            }
        });
        QVERIFY(QObject::connect(window->Object.get(),
                                 SIGNAL(keysAnsweredChanged()), &hook,
                                 SLOT(Run()), Qt::DirectConnection));
        ClickInDialog(*window, "keyConflictConfirm");

        QTRY_VERIFY_WITH_TIMEOUT(
            DialogText(*window, "keyProblem").contains("could not give it up"),
            TIMEOUT_MS);
        QVERIFY(broke);
        const QString problem = DialogText(*window, "keyProblem");
        QVERIFY2(problem.contains("Hello has Ctrl+Alt+O now, but Other") &&
                     problem.contains("keymap.json is not JSON"),
                 qPrintable(problem));
        QVERIFY(DialogIsOpen(*window));
        QVERIFY(DialogText(*window, "keyConflict").isEmpty());
        QCOMPARE(KeymapBytes(), broken);
        QVERIFY(!KeysWriting(*window));
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QVERIFY(IsShown(*window, "keysError"));
        QCOMPARE(window->Find("keysError")->property("text").toString(),
                 problem);
    }

    // The warning is an alert for the assistive technology, and is announced
    // when it appears; the buttons of the dialog are reached by Tab (it is
    // no key to capture) and the way back is Shift+Tab.
    void TheWarningIsAnAlertAndTabReachesTheButtons() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QStringList announced;
        static QStringList* sink = nullptr;
        sink = &announced;
        const QAccessible::UpdateHandler previous =
            QAccessible::installUpdateHandler([](QAccessibleEvent* event) {
                if (event->type() == QAccessible::Announcement &&
                    sink != nullptr) {
                    sink->append(
                        static_cast<QAccessibleAnnouncementEvent*>(event)
                            ->message());
                }
            });
        const auto restore = qScopeGuard([&] {
            QAccessible::installUpdateHandler(previous);
            sink = nullptr;
        });

        QVERIFY(OpenCapture(*window, HELLO));
        // Tab goes on from the capture area to the buttons, and back.
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("keyCaptureCancel")->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Tab, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("keyCapture")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(DialogIsOpen(*window));

        PressCtrlAlt(*window, Qt::Key_O);
        const QString warning =
            "Ctrl+Alt+O is bound to Other; it will lose this key";
        QTRY_COMPARE_WITH_TIMEOUT(DialogText(*window, "keyConflict"), warning,
                                  TIMEOUT_MS);
        QCOMPARE(announced, QStringList{warning});
        QAccessibleInterface* alert =
            QAccessible::queryAccessibleInterface(window->Find("keyConflict"));
        QVERIFY(alert != nullptr);
        QCOMPARE(alert->role(), QAccessible::AlertMessage);
        QCOMPARE(alert->text(QAccessible::Name), warning);
    }

    // A plugin's page that calls the settings window's key helper (reached as
    // Window.window) is a plugin's call, whichever command it names: the
    // helpers are the window's own, and a plugin sets its commands' keys with
    // Roost.call.
    void APluginPageCannotUseTheKeyHelpersOfTheWindow() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddPlugin(*Daemon_, "second", "", {}));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugin:" + FIXTURE);
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("fixtureField") != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* page = window->Find("fixtureField")->parentItem();
        QVERIFY(page != nullptr);

        for (const QString& command : {QString("second.hello"), OTHER}) {
            QVERIFY(page->setProperty("answer", ""));
            QVERIFY(QMetaObject::invokeMethod(page, "viaWindow",
                                              Q_ARG(QVariant, command)));
            QTRY_VERIFY_WITH_TIMEOUT(
                !page->property("answer").toString().isEmpty(), TIMEOUT_MS);
            const QString answer = page->property("answer").toString();
            QVERIFY2(answer.contains("settings window itself") &&
                         answer.contains(FIXTURE),
                     qPrintable(command + ": " + answer));
        }
        // A request after the ones that were refused is answered by roostd,
        // so what they would have written is in the file by now.
        const QFuture<rpc::Result> barrier =
            window->Api->Keymap().GetOtherPlatform();
        QVERIFY(WaitFor(barrier));
        QCOMPARE(KeymapBytes(), KEYMAP);
        QVERIFY(!KeysWriting(*window));
    }

    // QML of a plugin that no panel made, a singleton of its own module, is
    // the plugin's by its file: it may set the keys of its own commands, and
    // not another's. The singleton calls by a timer, with no page below it on
    // the stack.
    void ASingletonOfAPluginIsThePlugin() {
        QVERIFY(Daemon_->Stop());
        const QByteArray singleton = R"(
pragma Singleton
import QtQuick
import Roost.Api
QtObject {
    property string foreign: ""
    property string own: ""
    property Timer timer: Timer {
        interval: 1
        running: true
        onTriggered: {
            Roost.call("keymap.resetCommand", {command: "settings-fixture.hello"},
                       error => { foreign = error ? "refused" : "ok" })
            Roost.call("keymap.resetCommand", {command: "sing.hello"},
                       error => { own = error ? "refused" : "ok" })
        }
    }
}
)";
        const QByteArray page = R"(
import QtQuick
import SingModule 1.0
Item {
    objectName: "singPage"
    property string pluginId
    property string foreign: Sing.foreign
    property string own: Sing.own
}
)";
        QVERIFY(AddPlugin(*Daemon_, "sing", "qml/Page.qml",
                          {{"qml/Page.qml", page},
                           {"qml/SingModule/qmldir",
                            "module SingModule\nsingleton Sing 1.0 Sing.qml\n"},
                           {"qml/SingModule/Sing.qml", singleton}},
                          QJsonObject{{"qmlImportPath", "qml"}}));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("singPage") != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* sing = window->Find("singPage");
        QTRY_VERIFY_WITH_TIMEOUT(
            !sing->property("foreign").toString().isEmpty() &&
                !sing->property("own").toString().isEmpty(),
            TIMEOUT_MS);
        QCOMPARE(sing->property("foreign").toString(), QString("refused"));
        QCOMPARE(sing->property("own").toString(), QString("ok"));
        QCOMPARE(KeymapBytes(), KEYMAP);
    }

    // The page of a plugin is a plugin's code: through the loader it calls
    // with the id of its plugin, and may set the keys of its own commands
    // only. The window itself sets any (the tests above).
    void APluginPageSetsItsOwnKeysOnly() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddPlugin(*Daemon_, "second", "", {}));
        QVERIFY(StartDaemon());
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "plugin:" + FIXTURE);
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("fixtureField") != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* page = window->Find("fixtureField")->parentItem();
        QVERIFY(page != nullptr);
        QCOMPARE(page->property("pluginId").toString(), FIXTURE);

        QVERIFY(QMetaObject::invokeMethod(page, "setKeys",
                                          Q_ARG(QVariant, "second.hello")));
        QTRY_VERIFY_WITH_TIMEOUT(!page->property("answer").toString().isEmpty(),
                                 TIMEOUT_MS);
        const QString refusal = page->property("answer").toString();
        QVERIFY2(refusal.contains("second.hello") && refusal.contains(FIXTURE),
                 qPrintable(refusal));
        QCOMPARE(KeymapFile(), QJsonDocument::fromJson(KEYMAP).array());

        QVERIFY(page->setProperty("answer", ""));
        QVERIFY(
            QMetaObject::invokeMethod(page, "setKeys", Q_ARG(QVariant, OTHER)));
        KeymapEdited_ = true;
        QTRY_COMPARE_WITH_TIMEOUT(page->property("answer").toString(),
                                  QString("ok"), TIMEOUT_MS);
        QVERIFY(EntriesOf(OTHER).contains(
            QJsonObject{{"command", OTHER}, {"key", "Ctrl+Alt+Y"}}));
        QCOMPARE(KeymapFile().size(), 2);
    }

    // The key pressed in the dialog is the dialog's: the matcher of the window,
    // which runs the command that a key is bound to, stands aside.
    void ThePressedKeyDoesNotRunItsCommand() {
        auto window = OpenWindow();
        QVERIFY(window);
        Choose(*window, "keys");
        QTRY_VERIFY_WITH_TIMEOUT(window->Api->Keymap().IsLoaded(), TIMEOUT_MS);
        int ran = 0;
        QObject owner;
        QVERIFY(window->Api->Commands().Register(
            HELLO, &owner, [&ran](const QJsonValue&) -> rpc::Result {
                ++ran;
                return QJsonValue();
            }));
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        QTRY_COMPARE_WITH_TIMEOUT(KeysOf(*window, OTHER),
                                  QStringList{"Ctrl+Alt+O"}, TIMEOUT_MS);
        QVERIFY(OpenCapture(*window, OTHER));
        // Ctrl+Alt+J is bound to Hello, which has a handler here.
        PressCtrlAlt(*window, Qt::Key_J);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogText(*window, "keyConflict").isEmpty(),
                                 TIMEOUT_MS);
        QCOMPARE(ran, 0);
        // The control: outside of the dialog the same key runs the command.
        ClickInDialog(*window, "keyCaptureCancel");
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        window->Find("settingsScroll")->forceActiveFocus();
        PressCtrlAlt(*window, Qt::Key_J);
        QTRY_COMPARE_WITH_TIMEOUT(ran, 1, TIMEOUT_MS);
    }

    // The close key of the window is a Shortcut that Qt tries before the
    // matcher: with the same key bound to a command in keymap.json the window
    // closes and the command does not run (the matcher does not take the
    // shortcut override of a key in this window).
    void TheCloseKeyClosesTheWindowThoughTheTableHasIt() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        Choose(*window, "keys");
        QTRY_VERIFY_WITH_TIMEOUT(window->Api->Keymap().IsLoaded(), TIMEOUT_MS);
        int ran = 0;
        QObject owner;
        QVERIFY(window->Api->Commands().Register(
            HELLO, &owner, [&ran](const QJsonValue&) -> rpc::Result {
                ++ran;
                return QJsonValue();
            }));
        const QByteArray keymap =
            QJsonDocument(
                QJsonArray{QJsonObject{
                    {"key", "Ctrl+W"}, {"mac", "Cmd+W"}, {"command", HELLO}}})
                .toJson();
        QVERIFY(WriteFile(KeymapPath(), keymap));
        QTRY_VERIFY_WITH_TIMEOUT(
            KeysOf(*window, HELLO).contains(ON_MAC ? "Cmd+W" : "Ctrl+W"),
            TIMEOUT_MS);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        window->Find("settingsScroll")->forceActiveFocus();
        QTest::keyClick(window->Window(), Qt::Key_W, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Window()->isVisible(), TIMEOUT_MS);
        QCOMPARE(ran, 0);
    }

    // Main.qml: the command shell.settings, the toolbar button (the menu item
    // on macOS) show the one window, and again the same one.
    void TheCommandAndTheButtonOpenTheOneWindow() {
        api::Api api;
        QQmlApplicationEngine engine;
        auto* singleton =
            engine.singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(singleton != nullptr);
        singleton->setApi(api);
        engine.loadFromModule("Roost.Shell", "Main");
        QVERIFY(!engine.rootObjects().isEmpty());
        auto* main = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        QVERIFY(main != nullptr);
        auto* settings = main->findChild<QQuickWindow*>("settingsWindow");
        QVERIFY(settings != nullptr);
        settings->setProperty("opensFiles", false);
        QVERIFY(!settings->isVisible());

        const QFuture<rpc::Result> run = api.Commands().Run("shell.settings");
        QVERIFY(WaitFor(run));
        QVERIFY2(run.result(), qPrintable(Why(run.result())));
        QVERIFY(settings->isVisible());

        settings->hide();
#ifdef Q_OS_MACOS
        QObject* item = main->findChild<QObject*>("settingsMenuItem");
        QVERIFY(item != nullptr);
        QCOMPARE(item->property("text").toString(),
                 QString::fromUtf8("Settings…"));
        QVERIFY(QMetaObject::invokeMethod(item, "triggered"));
#else
        auto* button = main->findChild<QQuickItem*>("settingsButton");
        QVERIFY(button != nullptr);
        QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
#endif
        QVERIFY(settings->isVisible());
        // Open again while it is shown: the same window.
        QVERIFY(QMetaObject::invokeMethod(main, "openSettings",
                                          Q_ARG(QVariant, QVariant())));
        QCOMPARE(main->findChildren<QQuickWindow*>("settingsWindow").size(), 1);
        QVERIFY(settings->isVisible());
    }

    // The reset slot keeps the control where it is: a value that changes
    // shows the button in its slot, and the field neither narrows nor moves
    // (the controls of all the rows end on one line).
    void TheResetSlotKeepsTheControlInPlaceWhenAValueChanges() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* terminal = nullptr;
        QQuickItem* ui = nullptr;
        QQuickItem* reset = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (terminal = window->Find("terminalSizeField")) != nullptr &&
                (ui = window->Find("uiSizeField")) != nullptr &&
                (reset = window->Find("terminalSizeReset")) != nullptr &&
                terminal->width() > 0 && ui->width() > 0,
            TIMEOUT_MS);
        const auto place = [](QQuickItem* item) {
            return item->mapToScene(QPointF(0, 0));
        };
        // Two rows, two fields: they end on one line (the layout of the page
        // has settled: the rows are wide, not narrow, and the fields are at
        // the right).
        QTRY_VERIFY_WITH_TIMEOUT(
            place(terminal).x() + terminal->width() ==
                    place(ui).x() + ui->width() &&
                place(terminal).x() > window->Window()->width() / 2,
            TIMEOUT_MS);
        const QPointF before = place(terminal);
        const qreal width = terminal->width();
        QVERIFY(!reset->isVisible());

        QVERIFY(window->Edit("terminalSizeField", "27.5"));
        QTRY_VERIFY_WITH_TIMEOUT(reset->isVisible(), TIMEOUT_MS);
        QCOMPARE(place(terminal), before);
        QCOMPARE(terminal->width(), width);
        // The button stands in the slot at the right of the field.
        QVERIFY(place(reset).x() >= before.x() + width);
    }

    // A changed row says "Modified" (in words, not by the button alone), and
    // the word goes with the reset.
    void ModifiedAppearsWithTheValueAndGoesWithTheReset() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* row = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (row = window->Find("terminalSizeRow")) != nullptr &&
                row->width() > 0,
            TIMEOUT_MS);
        QQuickItem* word = FindItem(row, "settingModified");
        QQuickItem* reset = window->Find("terminalSizeReset");
        QVERIFY(word != nullptr && reset != nullptr);
        QVERIFY(!word->isVisible());
        QCOMPARE(word->property("text").toString(), QString("Modified"));

        QVERIFY(window->Edit("terminalSizeField", "27.5"));
        QTRY_VERIFY_WITH_TIMEOUT(word->isVisible() && reset->isVisible(),
                                 TIMEOUT_MS);
        Click(*window, reset);
        QTRY_VERIFY_WITH_TIMEOUT(!word->isVisible() && !reset->isVisible(),
                                 TIMEOUT_MS);
    }

    // The Plugins page says "Loading…" until the document is read, and then
    // the rows take its place.
    void ThePluginsPageSaysLoadingUntilTheDocumentIsRead() {
        auto window = OpenWindow(false);
        QVERIFY(window);
        Choose(*window, "plugins");
        QQuickItem* loading = window->Find("pluginsLoading");
        QVERIFY(loading != nullptr);
        QVERIFY(!window->Object->property("documentKnown").toBool());
        QVERIFY(loading->isVisible());
        QCOMPARE(loading->property("text").toString(),
                 QString("Loading\u2026"));
        QVERIFY(OpenAt(*window, QVariant()));
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Object->property("documentKnown").toBool() &&
                !loading->isVisible() && !PluginRows(*window).isEmpty(),
            TIMEOUT_MS);
    }

    // The window made with no size of its own is no smaller than its least
    // size on any page: a default below it sets nothing.
    void TheDefaultSizeIsNotBelowTheLeastSize() {
        auto window = OpenWindow(false);
        QVERIFY(window);
        const int width = window->Object->property("width").toInt();
        const int height = window->Object->property("height").toInt();
        QVERIFY(OpenAt(*window, QVariant()));
        WaitForLeastSize(*window);
        int leastWidth = 0;
        int leastHeight = 0;
        for (const QString& key :
             {QString("appearance"), QString("keys"), QString("updates"),
              QString("plugins"), "plugin:" + FIXTURE}) {
            Choose(*window, key);
            QTRY_VERIFY_WITH_TIMEOUT(
                window->Find("keysPage")->property("leastWidth").toInt() > 0,
                TIMEOUT_MS);
            leastWidth = std::max(leastWidth, MinimumWidth(*window));
            leastHeight = std::max(leastHeight, MinimumHeight(*window));
        }
        QVERIFY2(width >= leastWidth,
                 qPrintable(QString("%1 < %2").arg(width).arg(leastWidth)));
        QVERIFY2(height >= leastHeight,
                 qPrintable(QString("%1 < %2").arg(height).arg(leastHeight)));
    }

    // An empty size field says which size is in force, from the theme and not
    // from a literal; a stored size is the text and has a Reset.
    void TheSizeFieldsSayTheSizeInForce() {
        auto window = OpenWindow();
        QVERIFY(window);
        const Theme* theme = window->Singleton->theme();
        const auto sizeText = [](const QFont& font) {
            return Theme::sizeText(font);
        };
        QQuickItem* terminal = window->Find("terminalSizeField");
        QQuickItem* ui = window->Find("uiSizeField");
        QQuickItem* reset = window->Find("terminalSizeReset");
        QVERIFY(terminal != nullptr && ui != nullptr && reset != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(
            terminal->property("placeholderText"),
            QVariant("default: " + sizeText(theme->defaultTerminalFont())),
            TIMEOUT_MS);
        QCOMPARE(ui->property("placeholderText"),
                 QVariant("default: " + sizeText(theme->defaultUiFont())));
        QVERIFY(!reset->isVisible());

        // A size that no system font has by default.
        QVERIFY(window->Edit("terminalSizeField", "27.5"));
        QTRY_COMPARE_WITH_TIMEOUT(theme->terminalFont().pointSizeF(), 27.5,
                                  TIMEOUT_MS);
        QCOMPARE(terminal->property("text"), QVariant("27.5"));
        QTRY_VERIFY_WITH_TIMEOUT(reset->isVisible(), TIMEOUT_MS);
        QCOMPARE(ui->property("placeholderText"),
                 QVariant("default: " + sizeText(theme->defaultUiFont())));

        // Reset is the empty field: the key goes.
        Click(*window, reset);
        QTRY_VERIFY_WITH_TIMEOUT(!Document("settings").contains("terminalFont"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(terminal->property("text"), QVariant(""),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!reset->isVisible(), TIMEOUT_MS);
        QCOMPARE(
            terminal->property("placeholderText"),
            QVariant("default: " + sizeText(theme->defaultTerminalFont())));
    }

    // A size is said as the font has it: points without a trailing ".0", and
    // pixels, with "px", when the font has no point size. The QML side cannot
    // tell them apart (it has both for any font), so the text is made in C++.
    void ASizeIsSaidInPointsOrPixels() {
        QFont points;
        points.setPointSizeF(13);
        QCOMPARE(Theme::sizeText(points), QString("13 pt"));
        points.setPointSizeF(13.5);
        QCOMPARE(Theme::sizeText(points), QString("13.5 pt"));
        QFont pixels;
        pixels.setPixelSize(17);
        QCOMPARE(Theme::sizeText(pixels), QString("17 px"));

        // QML calls it by its name.
        auto window = OpenWindow();
        QVERIFY(window);
        QString text;
        QVERIFY(QMetaObject::invokeMethod(
            window->Singleton->theme(), "sizeText", Q_RETURN_ARG(QString, text),
            Q_ARG(QFont, pixels)));
        QCOMPARE(text, QString("17 px"));
    }

    // A family that is not installed stays in the box with its reason, and
    // the first entry is the font that the terminals use.
    void ANotInstalledFamilyKeepsItsTextAndTheFirstEntryIsTheFontInForce() {
        auto window = OpenWindow();
        QVERIFY(window);
        const Theme* theme = window->Singleton->theme();
        const QString missing = "Roost No Such Family";
        QQuickItem* family = window->Find("terminalFamilyBox");
        QQuickItem* problems = window->Find("terminalFontProblems");
        QVERIFY(family != nullptr && problems != nullptr);
        QVERIFY(window->TypeFamily(missing));
        QTRY_VERIFY_WITH_TIMEOUT(problems->isVisible(), TIMEOUT_MS);
        QVERIFY(problems->property("text").toString().contains(missing));
        QTRY_COMPARE_WITH_TIMEOUT(family->property("currentText"),
                                  QVariant(missing + " (not installed)"),
                                  TIMEOUT_MS);
        QVERIFY(theme->terminalFont().family() != missing);
        // The first entry is still the default, not the stored name.
        QCOMPARE(family->property("model").toStringList().first(),
                 DefaultFamilyEntry(*theme));
        QVERIFY(window->Find("terminalFamilyReset")->isVisible());
    }

    // The list of the family box: the default first, then the installed
    // monospace families; it is made when the box opens, not before.
    void TheFamilyListHasTheDefaultFirstThenTheInstalledMonospaceFamilies() {
        auto window = OpenWindow();
        QVERIFY(window);
        const Theme* theme = window->Singleton->theme();
        QQuickItem* box = window->Find("terminalFamilyBox");
        QVERIFY(box != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(box->width() > 0 && box->height() > 0,
                                 TIMEOUT_MS);
        // The CI image has one monospace family: the rows are the default and
        // as many of the installed ones as there are, up to two.
        const QStringList installed = InstalledMonospaceFamilies();
        if (installed.isEmpty()) {
            QSKIP("no fixed-pitch font is installed");
        }
        const qsizetype shown = std::min<qsizetype>(2, installed.size());
        // Closed: the default only, and the box shows it.
        QCOMPARE(box->property("count"), QVariant(1));
        QCOMPARE(box->property("currentText"),
                 QVariant(DefaultFamilyEntry(*theme)));

        QCOMPARE(testing::OpenedRowTexts(window->Window(), box,
                                         static_cast<int>(1 + shown),
                                         TIMEOUT_MS, true),
                 (QStringList{DefaultFamilyEntry(*theme)} +
                  installed.mid(0, shown)));
        QCOMPARE(box->property("count"), QVariant(1 + installed.size()));
        QCOMPARE(box->property("model").toStringList().mid(1), installed);
        QVERIFY(testing::SaveSnapshot(window->Window(), "family-list"));
    }

    // A family picked from the list is one `store.patch` of the one key.
    void PickingAFamilyWritesOneKey() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* box = window->Find("terminalFamilyBox");
        QVERIFY(box != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(box->width() > 0 && box->height() > 0,
                                 TIMEOUT_MS);
        QCOMPARE(
            testing::OpenedRowTexts(window->Window(), box, 1, TIMEOUT_MS, true)
                .size(),
            1);
        const QString family = InstalledMonospaceFamilies().at(0);

        api::Api other;
        QSignalSpy connected(&other, &api::Api::Connected);
        other.Connect(Daemon_->SocketPath());
        QVERIFY(connected.wait(TIMEOUT_MS) || !connected.isEmpty());
        const QFuture<rpc::Result> read = other.Store().Get("settings");
        QVERIFY(WaitFor(read));
        QSignalSpy changed(&other.Store(), &api::StoreService::Changed);

        QVERIFY(QMetaObject::invokeMethod(box, "activated", Q_ARG(int, 1)));
        QTRY_VERIFY_WITH_TIMEOUT(!changed.isEmpty(), TIMEOUT_MS);
        QCOMPARE(
            changed.first().at(1).toJsonObject(),
            (QJsonObject{{"terminalFont", QJsonObject{{"family", family}}}}));
        // The next write of the window is a barrier: nothing came in between.
        QVERIFY(window->Edit("uiSizeField", "14"));
        QTRY_COMPARE_WITH_TIMEOUT(changed.size(), 2, TIMEOUT_MS);
        QCOMPARE(changed.at(1).at(1).toJsonObject().value("uiFontSize"),
                 QJsonValue(14));
        QCOMPARE(Document("settings").value("terminalFont").toObject(),
                 (QJsonObject{{"family", family}}));
        // The list is still open (the signal was sent by hand): the box shows
        // the family when it closes.
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentText"),
                                  QVariant(family), TIMEOUT_MS);
    }

    // The first entry is the default: it removes the key, and the size stays.
    void TheFirstEntryOfTheFamilyListRemovesTheKey() {
        auto window = OpenWindow();
        QVERIFY(window);
        const Theme* theme = window->Singleton->theme();
        QQuickItem* box = window->Find("terminalFamilyBox");
        QVERIFY(box != nullptr);
        const QString installed = InstalledMonospaceFamilies().at(0);
        QVERIFY(window->Edit("terminalSizeField", "15"));
        QVERIFY(window->TypeFamily(installed));
        // The window's own copy, exactly: a count of keys is also true of a
        // copy that has not heard the last write yet.
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Document().value("terminalFont").toObject(),
            (QJsonObject{{"family", installed}, {"size", 15}}), TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(box, "activated", Q_ARG(int, 0)));
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("terminalFont").toObject(),
            (QJsonObject{{"size", 15}}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Document().value("terminalFont").toObject(),
            (QJsonObject{{"size", 15}}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentText"),
                                  QVariant(DefaultFamilyEntry(*theme)),
                                  TIMEOUT_MS);
        // The default entry as typed text does the same.
        QVERIFY(window->TypeFamily(installed));
        // The window's own copy, exactly: a count of keys is also true of a
        // copy that has not heard the last write yet.
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Document().value("terminalFont").toObject(),
            (QJsonObject{{"family", installed}, {"size", 15}}), TIMEOUT_MS);
        QVERIFY(window->TypeFamily(DefaultFamilyEntry(*theme)));
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("terminalFont").toObject(),
            (QJsonObject{{"size", 15}}), TIMEOUT_MS);
    }

    // A stored family that the list does not have is shown, marked, and an
    // installed one is shown as itself: the box never shows another entry.
    void AStoredFamilyIsShownAndAMissingOneIsMarked() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* box = window->Find("terminalFamilyBox");
        QVERIFY(box != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(box->width() > 0 && box->height() > 0,
                                 TIMEOUT_MS);
        const QString installed = InstalledMonospaceFamilies().at(0);
        const QString missing = "Roost No Such Family";

        QVERIFY(PatchSettings(
            *window, {{"terminalFont", QJsonObject{{"family", installed}}}}));
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentText"),
                                  QVariant(installed), TIMEOUT_MS);
        QVERIFY(PatchSettings(
            *window, {{"terminalFont", QJsonObject{{"family", missing}}}}));
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentText"),
                                  QVariant(missing + " (not installed)"),
                                  TIMEOUT_MS);
        // The list has it, after the default, and the box is on it.
        QCOMPARE(box->property("model").toStringList().mid(0, 2),
                 (QStringList{DefaultFamilyEntry(*window->Singleton->theme()),
                              missing + " (not installed)"}));
        QCOMPARE(box->property("currentIndex"), QVariant(1));
        // Enter on the marked text keeps the stored name, not the mark.
        QVERIFY(window->TypeFamily(missing + " (not installed)"));
        QVERIFY(PatchSettings(*window, {{"uiFontSize", 14}}));
        QTRY_COMPARE_WITH_TIMEOUT(window->Document().value("uiFontSize"),
                                  QJsonValue(14), TIMEOUT_MS);
        QCOMPARE(Document("settings").value("terminalFont").toObject(),
                 (QJsonObject{{"family", missing}}));
    }

    // Clicking a row of the opened list is one patch, although the box says
    // both `activated` and `editingFinished` of it.
    void ClickingARowOfTheListWritesOnePatch() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* box = window->Find("terminalFamilyBox");
        QVERIFY(box != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(box->width() > 0 && box->height() > 0,
                                 TIMEOUT_MS);
        const QString family = InstalledMonospaceFamilies().at(0);
        auto other = Listen();
        QVERIFY(other);
        QSignalSpy changed(&other->Store(), &api::StoreService::Changed);

        QCOMPARE(
            testing::OpenedRowTexts(window->Window(), box, 2, TIMEOUT_MS, true)
                .size(),
            2);
        QVERIFY(testing::ClickOpenedRow(window->Window(), box, 1));
        // This Qt says only `activated` of a click. A box that also says
        // `editingFinished` before roostd has answered must not write twice.
        QVERIFY(QMetaObject::invokeMethod(
            box->property("contentItem").value<QQuickItem*>(),
            "editingFinished"));
        QTRY_COMPARE_WITH_TIMEOUT(Document("settings").value("terminalFont"),
                                  QJsonValue(QJsonObject{{"family", family}}),
                                  TIMEOUT_MS);
        // The focus leaves the box: the same value is not written again.
        QCOMPARE(WritesBeforeBarrier(*window, changed, 14), 1);
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentText"),
                                  QVariant(family), TIMEOUT_MS);
    }

    // A name typed and Enter: one patch, also when the name is a row of the
    // list (the box then says `activated` and `editingFinished`).
    void TypingANameAndEnterWritesOnePatch_data() {
        QTest::addColumn<bool>("row");
        QTest::newRow("a name") << false;
        QTest::newRow("a row of the list") << true;
    }

    void TypingANameAndEnterWritesOnePatch() {
        QFETCH(bool, row);
        auto window = OpenWindow();
        QVERIFY(window);
        const QString family = row ? InstalledMonospaceFamilies().at(0)
                                   : QStringLiteral("Roost No Such Family");
        auto other = Listen();
        QVERIFY(other);
        QSignalSpy changed(&other->Store(), &api::StoreService::Changed);
        QQuickItem* box = FocusFamilyText(*window);
        QVERIFY(box != nullptr);

        TypeText(window->Window(), family);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        // Both signals of the box for one Enter, if it says both.
        QVERIFY(QMetaObject::invokeMethod(
            box->property("contentItem").value<QQuickItem*>(),
            "editingFinished"));
        QTRY_COMPARE_WITH_TIMEOUT(Document("settings").value("terminalFont"),
                                  QJsonValue(QJsonObject{{"family", family}}),
                                  TIMEOUT_MS);
        QCOMPARE(WritesBeforeBarrier(*window, changed, 14), 1);
    }

    // A name typed and Tab (the focus leaves the box): one patch.
    void TypingANameAndTabWritesOnePatch() {
        auto window = OpenWindow();
        QVERIFY(window);
        const QString family = QStringLiteral("Roost No Such Family");
        auto other = Listen();
        QVERIFY(other);
        QSignalSpy changed(&other->Store(), &api::StoreService::Changed);
        QQuickItem* box = FocusFamilyText(*window);
        QVERIFY(box != nullptr);
        auto* input = box->property("contentItem").value<QQuickItem*>();

        TypeText(window->Window(), family);
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(!input->hasActiveFocus(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Document("settings").value("terminalFont"),
                                  QJsonValue(QJsonObject{{"family", family}}),
                                  TIMEOUT_MS);
        QCOMPARE(WritesBeforeBarrier(*window, changed, 14), 1);
    }

    // Escape in the text: the text goes back to the shown value and nothing is
    // written, also when the box is left after it.
    void EscapeInTheFamilyTextWritesNothingAndRestoresTheValue() {
        auto window = OpenWindow();
        QVERIFY(window);
        const Theme* theme = window->Singleton->theme();
        auto other = Listen();
        QVERIFY(other);
        QSignalSpy changed(&other->Store(), &api::StoreService::Changed);
        QQuickItem* box = FocusFamilyText(*window);
        QVERIFY(box != nullptr);
        auto* input = box->property("contentItem").value<QQuickItem*>();

        TypeText(window->Window(), "Roost No Such Family");
        QCOMPARE(input->property("text"), QVariant("Roost No Such Family"));
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text"),
                                  QVariant(DefaultFamilyEntry(*theme)),
                                  TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(!input->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(WritesBeforeBarrier(*window, changed, 14), 0);
        QVERIFY(!Document("settings").contains("terminalFont"));
        QCOMPARE(box->property("currentText"),
                 QVariant(DefaultFamilyEntry(*theme)));
    }

    // The close key of the platform (StandardKey.Close): Cmd+W on macOS, where
    // Qt's Control is Command, and Ctrl+W on Linux.
    void TheCloseKeyClosesTheWindow() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QTest::keyClick(window->Window(), Qt::Key_W, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Window()->isVisible(), TIMEOUT_MS);
    }

    // From a control of a page too: the focus is not on the list.
    void TheCloseKeyClosesTheWindowFromAControlOfAPage() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QQuickItem* field = window->Find("uiSizeField");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->width() > 0, TIMEOUT_MS);
        field->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_W, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Window()->isVisible(), TIMEOUT_MS);
    }

    // In the capture dialog every key is the answer of the user, Cmd+W (Ctrl+W)
    // too: it is the key of the command, and the window stays.
    void TheCloseKeyInTheCaptureDialogIsTheKeyThatIsCaptured() {
        KeymapEdited_ = true;
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        Choose(*window, "keys");
        QVERIFY(OpenCapture(*window, HELLO));
        QTest::keyClick(window->Window(), Qt::Key_W, Qt::ControlModifier);
        const QString chord = ON_MAC ? "Cmd+W" : "Ctrl+W";
        QTRY_VERIFY_WITH_TIMEOUT(KeysOf(*window, HELLO).contains(chord),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QVERIFY(window->Window()->isVisible());
    }

    // The focus is on the list of categories when the window opens, and no
    // control uses Escape there.
    void EscapeWithNothingUsingItClosesTheWindow() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QTRY_VERIFY_WITH_TIMEOUT(ListHasKeyboard(*window), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Window()->isVisible(), TIMEOUT_MS);
    }

    // A text field that keeps no Escape of its own: the key comes up to the
    // window.
    void EscapeInATextFieldWithoutAnEditToRevertClosesTheWindow() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QQuickItem* field = window->Find("uiSizeField");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->width() > 0, TIMEOUT_MS);
        field->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Window()->isVisible(), TIMEOUT_MS);
    }

    // Escape in an open list closes the list and not the window.
    void EscapeInAnOpenListClosesOnlyTheList() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QQuickItem* box = window->Find("terminalFamilyBox");
        QVERIFY(box != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(box->width() > 0 && box->height() > 0,
                                 TIMEOUT_MS);
        QCOMPARE(
            testing::OpenedRowTexts(window->Window(), box, 1, TIMEOUT_MS, true)
                .size(),
            1);
        auto* popup = box->property("popup").value<QObject*>();
        QVERIFY(popup != nullptr);
        QVERIFY(popup->property("opened").toBool());

        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        // The key is delivered at once: what it closed is closed by now.
        QVERIFY(window->Window()->isVisible());
    }

    // Escape in the text of the family box with an edit: the text goes back
    // and the window stays; the Escape after that has nothing to revert.
    void EscapeInTheFamilyTextRevertsAndKeepsTheWindow() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        const Theme* theme = window->Singleton->theme();
        QQuickItem* box = FocusFamilyText(*window);
        QVERIFY(box != nullptr);
        auto* input = box->property("contentItem").value<QQuickItem*>();

        TypeText(window->Window(), "Roost No Such Family");
        QCOMPARE(input->property("text"), QVariant("Roost No Such Family"));
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(input->property("text"),
                                  QVariant(DefaultFamilyEntry(*theme)),
                                  TIMEOUT_MS);
        QVERIFY(window->Window()->isVisible());
    }

    // Escape in the capture dialog declines the key and closes the dialog
    // only; the window stays, and the next Escape closes it.
    void EscapeInTheCaptureDialogClosesOnlyTheDialog() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        Choose(*window, "keys");
        QVERIFY(OpenCapture(*window, HELLO));
        QVERIFY(DialogIsOpen(*window));

        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        QVERIFY(window->Window()->isVisible());

        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Window()->isVisible(), TIMEOUT_MS);
    }

    // A size that is typed and not confirmed is written when the window
    // closes, as if Return was pressed.
    void EscapeWritesTheSizeThatIsBeingTyped() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QQuickItem* field = window->Find("uiSizeField");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->width() > 0, TIMEOUT_MS);
        field->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
        TypeText(window->Window(), "14");
        QCOMPARE(field->property("text"), QVariant("14"));
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Window()->isVisible(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Document("settings"),
                                  (QJsonObject{{"uiFontSize", 14}}),
                                  TIMEOUT_MS);
    }

    // The same by the close key, for another of the three fields built so.
    void TheCloseKeyWritesTheTerminalSizeThatIsBeingTyped() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QQuickItem* field = window->Find("terminalSizeField");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->width() > 0, TIMEOUT_MS);
        field->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
        TypeText(window->Window(), "15");
        QTest::keyClick(window->Window(), Qt::Key_W, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Window()->isVisible(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("terminalFont").toObject(),
            (QJsonObject{{"size", 15}}), TIMEOUT_MS);
    }

    // A text the field rejects is not written, as on Return.
    void ClosingDoesNotWriteASizeTheFieldRejects() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(IsOnScreen(*window));
        QQuickItem* field = window->Find("uiSizeField");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->width() > 0, TIMEOUT_MS);
        field->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
        TypeText(window->Window(), "big");
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Window()->isVisible(), TIMEOUT_MS);
        // A barrier: the write that follows is heard, and by then a write of
        // the rejected text would have been.
        QVERIFY(window->Edit("terminalSizeField", "15"));
        QTRY_VERIFY_WITH_TIMEOUT(Document("settings").contains("terminalFont"),
                                 TIMEOUT_MS);
        QVERIFY(!Document("settings").contains("uiFontSize"));
    }

    // macOS: a title and a close button, no minimize, zoom or full-screen
    // button; with CustomizeWindowHint and no WindowFullscreenButtonHint Qt
    // sets FullScreenAuxiliary, and the window opens over a full-screen main
    // window. Linux keeps the flags of a plain window.
    void TheFlagsOfTheWindowAreThoseOfThePlatform() {
        auto window = OpenWindow(false);
        QVERIFY(window);
        const Qt::WindowFlags flags = window->Window()->flags();
        if (ON_MAC) {
            QVERIFY(flags.testFlag(Qt::Window));
            QVERIFY(flags.testFlag(Qt::CustomizeWindowHint));
            QVERIFY(flags.testFlag(Qt::WindowTitleHint));
            QVERIFY(flags.testFlag(Qt::WindowCloseButtonHint));
            QVERIFY(!flags.testFlag(Qt::WindowMinimizeButtonHint));
            QVERIFY(!flags.testFlag(Qt::WindowMaximizeButtonHint));
            QVERIFY(!flags.testFlag(Qt::WindowFullscreenButtonHint));
        } else {
            QCOMPARE(flags, Qt::WindowFlags(Qt::Window));
        }
    }

    // A document that changes while the list is open does not touch the
    // list: it stays open with its rows. When it closes the box shows the new
    // value.
    void TheDocumentChangesUnderAnOpenListAndTheBoxShowsItAfterwards() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* box = window->Find("terminalFamilyBox");
        QVERIFY(box != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(box->width() > 0 && box->height() > 0,
                                 TIMEOUT_MS);
        const QStringList installed = InstalledMonospaceFamilies();
        const int count = static_cast<int>(1 + installed.size());
        const QStringList rows = testing::OpenedRowTexts(
            window->Window(), box, std::min(count, 2), TIMEOUT_MS, true);
        QVERIFY(!rows.isEmpty());
        const QStringList model = box->property("model").toStringList();
        auto* popup = box->property("popup").value<QObject*>();
        QVERIFY(popup != nullptr);

        // Another program writes a family that is not in the list.
        const QString missing = "Roost No Such Family";
        QVERIFY(PatchSettings(
            *window, {{"terminalFont", QJsonObject{{"family", missing}}}}));
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Document().value("terminalFont").toObject(),
            (QJsonObject{{"family", missing}}), TIMEOUT_MS);
        // The document has come: the list is open, its rows are the same.
        QVERIFY(popup->property("visible").toBool());
        QCOMPARE(box->property("model").toStringList(), model);
        QCOMPARE(box->property("count"), QVariant(count));

        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentText"),
                                  QVariant(missing + " (not installed)"),
                                  TIMEOUT_MS);
    }

    // A family of only spaces is no family: the default entry, not a missing
    // name.
    void AFamilyOfSpacesIsTheDefaultEntry() {
        auto window = OpenWindow();
        QVERIFY(window);
        const Theme* theme = window->Singleton->theme();
        QQuickItem* box = window->Find("terminalFamilyBox");
        QVERIFY(box != nullptr);
        QVERIFY(PatchSettings(
            *window, {{"terminalFont", QJsonObject{{"family", "   "}}}}));
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Document().value("terminalFont").toObject(),
            (QJsonObject{{"family", "   "}}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentText"),
                                  QVariant(DefaultFamilyEntry(*theme)),
                                  TIMEOUT_MS);
        QCOMPARE(box->property("currentIndex"), QVariant(0));
        QCOMPARE(box->property("count"), QVariant(1));
    }

    // The two presets of the focus ring show their colour, taken from the
    // theme; Custom has its field instead.
    void TheFocusPresetsShowTheirColour() {
        auto window = OpenWindow();
        QVERIFY(window);
        const Theme* theme = window->Singleton->theme();
        QQuickItem* colour = window->Find("focusPresetColor");
        QQuickItem* box = window->Find("focusPresetBox");
        QQuickItem* reset = window->Find("focusColorReset");
        QVERIFY(colour != nullptr && box != nullptr && reset != nullptr);
        QVERIFY(colour->isVisible());
        QCOMPARE(colour->property("text"), QVariant(theme->focusBaseText()));
        QCOMPARE(theme->focusBaseText(), QString("#225fc2"));
        QVERIFY(!reset->isVisible());

        QVERIFY(QMetaObject::invokeMethod(box, "activated", Q_ARG(int, 1)));
        QTRY_COMPARE_WITH_TIMEOUT(colour->property("text"), QVariant("#1b2430"),
                                  TIMEOUT_MS);
        QCOMPARE(theme->focusContrastText(), QString("#1b2430"));
        // The ring has the colour, and Base is still the theme's own.
        QCOMPARE(theme->focus().name(), QString("#1b2430"));
        QCOMPARE(theme->focusBaseText(), QString("#225fc2"));
        QTRY_VERIFY_WITH_TIMEOUT(reset->isVisible(), TIMEOUT_MS);

        QVERIFY(QMetaObject::invokeMethod(box, "activated", Q_ARG(int, 2)));
        QTRY_VERIFY_WITH_TIMEOUT(!colour->isVisible(), TIMEOUT_MS);
        Click(*window, reset);
        QTRY_VERIFY_WITH_TIMEOUT(!Document("settings").contains("focusColor"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(colour->isVisible(), TIMEOUT_MS);
        QCOMPARE(colour->property("text"), QVariant("#225fc2"));
    }

    // The placeholder of an emptied field is the default, not the stored
    // value that is in force until the emptied field is left.
    void TheHintIsTheDefaultWhileTheKeyIsStored() {
        auto window = OpenWindow();
        QVERIFY(window);
        const Theme* theme = window->Singleton->theme();
        QQuickItem* terminal = window->Find("terminalSizeField");
        QQuickItem* ui = window->Find("uiSizeField");
        QQuickItem* family = window->Find("terminalFamilyBox");
        QVERIFY(terminal != nullptr && ui != nullptr && family != nullptr);
        // Sizes and a family that no system has by default.
        QVERIFY(window->Edit("terminalSizeField", "27.5"));
        QVERIFY(window->Edit("uiSizeField", "23.5"));
        QVERIFY(window->TypeFamily("Courier"));
        QTRY_COMPARE_WITH_TIMEOUT(theme->terminalFont().pointSizeF(), 27.5,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(theme->uiFont().pointSizeF(), 23.5,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Document().value("terminalFont").toObject().size(), 2,
            TIMEOUT_MS);
        // The fields are emptied, not yet left: the keys are still stored.
        QVERIFY(terminal->setProperty("text", ""));
        QVERIFY(ui->setProperty("text", ""));
        QCOMPARE(terminal->property("placeholderText"),
                 QVariant("default: " +
                          Theme::sizeText(theme->defaultTerminalFont())));
        QCOMPARE(
            ui->property("placeholderText"),
            QVariant("default: " + Theme::sizeText(theme->defaultUiFont())));
        // The first entry of the family box is the default, not the stored
        // name.
        QCOMPARE(family->property("model").toStringList().first(),
                 DefaultFamilyEntry(*theme));
        QVERIFY(theme->defaultTerminalFont().pointSizeF() != 27.5);
        QVERIFY(theme->defaultUiFont().pointSizeF() != 23.5);
    }

    // The window font box: System first, then Same as terminal. Picking an
    // entry is one write of `uiFont.family`, the box and the window follow it
    // (the box is drawn in the window font), Reset takes the key off.
    void TheWindowFontBoxWritesTheFamilyAndResetTakesItOff() {
        auto window = OpenWindow();
        QVERIFY(window);
        const Theme* theme = window->Singleton->theme();
        QQuickItem* box = window->Find("uiFamilyBox");
        QQuickItem* reset = window->Find("uiFamilyReset");
        QVERIFY(box != nullptr && reset != nullptr);
        const QString mono = InstalledMonospaceFamilies().value(0);
        if (mono.isEmpty() || mono == theme->uiFont().family()) {
            QSKIP("no monospace family other than the window font");
        }
        QCOMPARE(
            box->property("model").toStringList().mid(0, 2),
            (QStringList{"System (" + theme->defaultUiFont().family() + ")",
                         "Same as terminal"}));
        QCOMPARE(box->property("currentIndex"), QVariant(0));
        QVERIFY(!reset->isVisible());

        QVERIFY(window->TypeFamily(mono));
        QVERIFY(QMetaObject::invokeMethod(box, "activated", Q_ARG(int, 1)));

        QTRY_COMPARE_WITH_TIMEOUT(window->Document().value("uiFont").toObject(),
                                  (QJsonObject{{"family", "@terminal"}}),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentIndex"), QVariant(1),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(theme->uiFont().family(), mono, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(box->property("font").value<QFont>().family(),
                                  mono, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(reset->isVisible(), TIMEOUT_MS);

        Click(*window, reset);

        QTRY_VERIFY_WITH_TIMEOUT(!window->Document().contains("uiFont"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentIndex"), QVariant(0),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(theme->uiFont().family(),
                                  theme->defaultUiFont().family(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!reset->isVisible(), TIMEOUT_MS);
    }

    // A stored window font family is marked "(not installed)" by the check the
    // theme takes a family by: a family in another case is taken (no mark, no
    // problem, no "In use" line), a missing one is marked and the page says
    // the problem and the font in use.
    void TheWindowFontBoxMarksAFamilyAsTheThemeTakesIt() {
        auto window = OpenWindow();
        QVERIFY(window);
        const Theme* theme = window->Singleton->theme();
        QQuickItem* box = window->Find("uiFamilyBox");
        QQuickItem* problems = window->Find("uiFontProblems");
        QQuickItem* inUse = window->Find("uiFamilyInUse");
        QVERIFY(box != nullptr && problems != nullptr && inUse != nullptr);
        QString installed;
        for (const QString& family : QFontDatabase::families()) {
            if (!family.startsWith(u'.') && QFontDatabase::hasFamily(family)) {
                installed = family;
                break;
            }
        }
        QString otherCase = installed.toUpper();
        if (otherCase == installed) {
            otherCase = installed.toLower();
        }
        if (installed.isEmpty() || otherCase == installed) {
            QSKIP("no installed family with letters of two cases");
        }
        QVERIFY(Theme::hasFontFamily(otherCase));
        QVERIFY(!Theme::fontFamilies().contains(otherCase));

        QVERIFY(PatchSettings(
            *window, {{"uiFont", QJsonObject{{"family", otherCase}}}}));
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentText"),
                                  QVariant(otherCase), TIMEOUT_MS);
        // The theme keeps the name as written.
        QTRY_COMPARE_WITH_TIMEOUT(theme->uiFont().family(), otherCase,
                                  TIMEOUT_MS);
        QVERIFY(!problems->isVisible());
        QVERIFY(!inUse->isVisible());

        const QString missing = "Roost No Such Family";
        QVERIFY(PatchSettings(*window,
                              {{"uiFont", QJsonObject{{"family", missing}}}}));
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentText"),
                                  QVariant(missing + " (not installed)"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(problems->isVisible(), TIMEOUT_MS);
        QVERIFY(problems->property("text").toString().contains(missing));
        QTRY_VERIFY_WITH_TIMEOUT(inUse->isVisible(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(inUse->property("text"),
                                  QVariant(InUseText(theme->uiFont())),
                                  TIMEOUT_MS);
        QCOMPARE(theme->uiFont().family(), theme->defaultUiFont().family());

        QVERIFY(PatchSettings(
            *window, {{"uiFont", QJsonObject{{"family", installed}}}}));
        QTRY_COMPARE_WITH_TIMEOUT(box->property("currentText"),
                                  QVariant(installed), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!problems->isVisible(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!inUse->isVisible(), TIMEOUT_MS);
    }

    // Reset of the family removes the family and leaves the size.
    void ResetOfTheFamilyKeepsTheSize() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(window->Edit("terminalSizeField", "15"));
        QVERIFY(window->TypeFamily("Courier"));
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("terminalFont").toObject(),
            (QJsonObject{{"family", "Courier"}, {"size", 15}}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Document().value("terminalFont").toObject().size(), 2,
            TIMEOUT_MS);
        QQuickItem* reset = window->Find("terminalFamilyReset");
        QVERIFY(reset != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(reset->isVisible(), TIMEOUT_MS);
        Click(*window, reset);
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("terminalFont").toObject(),
            (QJsonObject{{"size", 15}}), TIMEOUT_MS);
        // The file is written before the window hears of it: wait for the
        // field, not only for the file.
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Find("terminalFamilyBox")->property("currentIndex"),
            QVariant(0), TIMEOUT_MS);
    }

    // The history of shells: the field writes a whole number, an empty one
    // takes the key out, text that is no number is not written, and a number
    // out of bounds is written with the problem under the row.
    void TheShellScrollbackRowWritesItsKey() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* reset = window->Find("shellScrollbackLinesReset");
        QQuickItem* problems = window->Find("shellScrollbackLinesProblems");
        QVERIFY(reset != nullptr && problems != nullptr);
        QVERIFY(!reset->isVisible());
        QVERIFY(!problems->isVisible());

        QVERIFY(window->Edit("shellScrollbackLinesField", "5000"));
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("shellScrollbackLines"),
            QJsonValue(5000), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(reset->isVisible(), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "row"));

        // Not a number: the field goes back to the document's.
        QVERIFY(window->Edit("shellScrollbackLinesField", "lots"));
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Find("shellScrollbackLinesField")->property("text"),
            QVariant("5000"), TIMEOUT_MS);

        QVERIFY(window->Edit("shellScrollbackLinesField", "100001"));
        QTRY_VERIFY_WITH_TIMEOUT(problems->isVisible(), TIMEOUT_MS);
        QVERIFY(problems->property("text").toString().contains(
            "shellScrollbackLines"));
        QVERIFY(testing::SaveSnapshot(window->Window(), "row-problem"));

        QVERIFY(window->Edit("shellScrollbackLinesField", ""));
        QTRY_VERIFY_WITH_TIMEOUT(
            !Document("settings").contains("shellScrollbackLines"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!problems->isVisible(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!reset->isVisible(), TIMEOUT_MS);
    }

    // Shell integration: no key is off; the switch writes true and then false,
    // and shows what the document has.
    void TheShellIntegrationSwitchWritesItsKey() {
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* integration = window->Find("shellIntegrationSwitch");
        QVERIFY(integration != nullptr);
        QVERIFY(!integration->property("checked").toBool());
        Click(*window, integration);
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("shellIntegration"), QJsonValue(true),
            TIMEOUT_MS);
        Click(*window, integration);
        QTRY_COMPARE_WITH_TIMEOUT(
            Document("settings").value("shellIntegration"), QJsonValue(false),
            TIMEOUT_MS);
        QVERIFY(
            PatchSettings(*window, QJsonObject{{"shellIntegration", true}}));
        QTRY_VERIFY_WITH_TIMEOUT(integration->property("checked").toBool(),
                                 TIMEOUT_MS);
    }

    // The window's own copy of an open shell follows the setting: roostd does
    // not send the new limit, so only the window's wiring cuts the copy.
    void TheShellScrollbackRowCutsTheHistoryOfAnOpenShell() {
        auto window = OpenWindow();
        QVERIFY(window);
        IoThread& io = window->Api->Io();
        const QString done = Daemon_->ConfigPath() + "/printed";
        // An explicit command, never $SHELL.
        const QFuture<rpc::Result> spawning = io.Request(
            "shell.spawn",
            QJsonObject{{"command", QJsonArray{"/bin/sh", "-c",
                                               "seq 1 50000; echo > '" + done +
                                                   "'; exec cat"}}});
        QVERIFY(
            QTest::qWaitFor([&] { return spawning.isFinished(); }, TIMEOUT_MS));
        QVERIFY(spawning.result());
        const QString id = spawning.result()->toObject().value("id").toString();
        QVERIFY(
            QTest::qWaitFor([&] { return QFile::exists(done); }, TIMEOUT_MS));
        const QFuture<OpenResult> opening = io.Open("shell", id, 80, 24);
        QVERIFY(
            QTest::qWaitFor([&] { return opening.isFinished(); }, TIMEOUT_MS));
        QVERIFY(opening.result());
        const auto session = opening.result()->Session;
        const auto rows = [&] {
            const auto lock = session->Lock();
            return session->ScrollbackRows(lock);
        };
        // The default of 10,000 lines, from roostd's snapshot.
        QCOMPARE_GT(rows(), 9000U);
        QVERIFY(window->Edit("shellScrollbackLinesField", "2000"));
        QTRY_VERIFY_WITH_TIMEOUT(rows() < 3000U, TIMEOUT_MS);
    }

    // A terminalFont that is no object is stored: both rows of the font
    // have Reset, and it removes the whole key.
    void AFontThatIsNoObjectCanBeReset_data() {
        QTest::addColumn<QString>("reset");
        QTest::newRow("family") << "terminalFamilyReset";
        QTest::newRow("size") << "terminalSizeReset";
    }

    void AFontThatIsNoObjectCanBeReset() {
        QFETCH(QString, reset);
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* family = window->Find("terminalFamilyReset");
        QQuickItem* size = window->Find("terminalSizeReset");
        QVERIFY(family != nullptr && size != nullptr);
        QVERIFY(!family->isVisible() && !size->isVisible());
        QVERIFY(PatchSettings(*window, {{"terminalFont", "big"}}));
        QTRY_VERIFY_WITH_TIMEOUT(family->isVisible() && size->isVisible(),
                                 TIMEOUT_MS);
        Click(*window, window->Find(reset));
        QTRY_VERIFY_WITH_TIMEOUT(!Document("settings").contains("terminalFont"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!family->isVisible() && !size->isVisible(),
                                 TIMEOUT_MS);
    }

    // A focusColor that is stored in any form has Reset: a wrong type, and an
    // object that has a colour but no preset.
    void AFocusColorInAnyFormCanBeReset_data() {
        QTest::addColumn<QJsonValue>("stored");
        QTest::newRow("not an object") << QJsonValue("red");
        QTest::newRow("a colour without a preset")
            << QJsonValue(QJsonObject{{"custom", "#112233"}});
    }

    void AFocusColorInAnyFormCanBeReset() {
        QFETCH(QJsonValue, stored);
        auto window = OpenWindow();
        QVERIFY(window);
        QQuickItem* reset = window->Find("focusColorReset");
        QVERIFY(reset != nullptr);
        QVERIFY(!reset->isVisible());
        QVERIFY(PatchSettings(*window, {{"focusColor", stored}}));
        QTRY_VERIFY_WITH_TIMEOUT(reset->isVisible(), TIMEOUT_MS);
        Click(*window, reset);
        QTRY_VERIFY_WITH_TIMEOUT(!Document("settings").contains("focusColor"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!reset->isVisible(), TIMEOUT_MS);
    }

    // Reset hides when the setting is back at its default. A key press on it
    // leaves the keyboard in the field or the box of its row, not nowhere
    // (19-ux.md, "Фокус").
    void ResetByTheKeyboardLeavesTheKeyboardInItsRow_data() {
        QTest::addColumn<QString>("reset");
        QTest::addColumn<QString>("target");
        QTest::addColumn<QJsonObject>("stored");
        QTest::newRow("terminal family")
            << "terminalFamilyReset" << "terminalFamilyBox"
            << QJsonObject{
                   {"terminalFont", QJsonObject{{"family", "Courier"}}}};
        QTest::newRow("terminal size")
            << "terminalSizeReset" << "terminalSizeField"
            << QJsonObject{{"terminalFont", QJsonObject{{"size", 15}}}};
        QTest::newRow("interface family") << "uiFamilyReset" << "uiFamilyBox"
                                          << QJsonObject{{"uiFont", "Courier"}};
        QTest::newRow("interface size") << "uiSizeReset" << "uiSizeField"
                                        << QJsonObject{{"uiFontSize", 14}};
        QTest::newRow("focus color") << "focusColorReset" << "focusPresetBox"
                                     << QJsonObject{{"focusColor", "red"}};
        QTest::newRow("shell scrollback")
            << "shellScrollbackLinesReset" << "shellScrollbackLinesField"
            << QJsonObject{{"shellScrollbackLines", 5000}};
    }

    void ResetByTheKeyboardLeavesTheKeyboardInItsRow() {
        QFETCH(QString, reset);
        QFETCH(QString, target);
        QFETCH(QJsonObject, stored);
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(PatchSettings(*window, stored));
        QQuickItem* button = window->Find(reset);
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(button->isVisible(), TIMEOUT_MS);
        PressOn(*window, [&] { return window->Find(reset); }, Qt::Key_Space);
        // The key is done when the button is gone: the keyboard is where the
        // row has it, the field itself or its inner text.
        QTRY_VERIFY_WITH_TIMEOUT(!button->isVisible(), TIMEOUT_MS);
        const QQuickItem* row = window->Find(target);
        QVERIFY(row != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Focused(*window) != nullptr &&
                                     (Focused(*window) == row ||
                                      row->isAncestorOf(Focused(*window))),
                                 TIMEOUT_MS);
    }

    // A click that gave the button the keyboard (a press focuses it where the
    // platform says so) leaves it in the row as well: the button hides, and the
    // keyboard would be nowhere.
    void ResetByAClickThatFocusedItLeavesTheKeyboardInItsRow() {
        auto window = OpenWindow();
        QVERIFY(window);
        QVERIFY(PatchSettings(*window,
                              {{"terminalFont", QJsonObject{{"size", 15}}}}));
        QQuickItem* button = window->Find("terminalSizeReset");
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(button->isVisible() && button->width() > 0,
                                 TIMEOUT_MS);
        button->forceActiveFocus(Qt::MouseFocusReason);
        QCOMPARE(Focused(*window), button);
        QSignalSpy frame(window->Window(), &QQuickWindow::frameSwapped);
        window->Window()->update();
        QVERIFY(frame.wait(TIMEOUT_MS));
        QTest::mouseClick(
            window->Window(), Qt::LeftButton, Qt::NoModifier,
            button
                ->mapToScene(QPointF(button->width() / 2, button->height() / 2))
                .toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(!button->isVisible(), TIMEOUT_MS);
        const QQuickItem* field = window->Find("terminalSizeField");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Focused(*window) != nullptr &&
                                     (Focused(*window) == field ||
                                      field->isAncestorOf(Focused(*window))),
                                 TIMEOUT_MS);
    }

    // A stored value that is not applied: the font in force is named under
    // the field, and the line goes when the value is put right.
    void TheFontInUseIsSaidWhileAStoredValueIsNotApplied() {
        auto window = OpenWindow();
        QVERIFY(window);
        const Theme* theme = window->Singleton->theme();
        QQuickItem* terminal = window->Find("terminalFontInUse");
        QQuickItem* ui = window->Find("uiFontInUse");
        QVERIFY(terminal != nullptr && ui != nullptr);
        QVERIFY(!terminal->isVisible() && !ui->isVisible());

        // A family that is not installed: the system font is in use.
        const QString missing = "Roost No Such Family";
        QVERIFY(window->TypeFamily(missing));
        QTRY_VERIFY_WITH_TIMEOUT(terminal->isVisible(), TIMEOUT_MS);
        QCOMPARE(terminal->property("text"),
                 QVariant(InUseText(theme->terminalFont())));
        QVERIFY(theme->terminalFont().family() != missing);
        QVERIFY(terminal->property("text").toString().contains(
            theme->defaultTerminalFont().family()));
        QVERIFY(window->TypeFamily(""));
        QTRY_VERIFY_WITH_TIMEOUT(!terminal->isVisible(), TIMEOUT_MS);

        // A size out of range: the default size is in use.
        QVERIFY(window->Edit("terminalSizeField", "500"));
        QTRY_VERIFY_WITH_TIMEOUT(terminal->isVisible(), TIMEOUT_MS);
        QCOMPARE(terminal->property("text"),
                 QVariant(InUseText(theme->terminalFont())));
        QCOMPARE(theme->terminalFont().pointSizeF(),
                 theme->defaultTerminalFont().pointSizeF());
        QVERIFY(window->Edit("terminalSizeField", "15"));
        QTRY_VERIFY_WITH_TIMEOUT(!terminal->isVisible(), TIMEOUT_MS);

        QVERIFY(window->Edit("uiSizeField", "500"));
        QTRY_VERIFY_WITH_TIMEOUT(ui->isVisible(), TIMEOUT_MS);
        QCOMPARE(ui->property("text"), QVariant(InUseText(theme->uiFont())));
        QCOMPARE(theme->uiFont().pointSizeF(),
                 theme->defaultUiFont().pointSizeF());
        QVERIFY(window->Edit("uiSizeField", "14"));
        QTRY_VERIFY_WITH_TIMEOUT(!ui->isVisible(), TIMEOUT_MS);
        QCOMPARE(ui->property("text"), QVariant(InUseText(theme->uiFont())));
    }

    // The key of the search is a command of the keymap: it puts the keyboard
    // in the field from anywhere in the window, and the words typed there
    // show the rows of every page that have them, not only the chosen page.
    void TheSearchKeyAndTypingFindTheBuiltInRowsOfAnyPage() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        Choose(*window, "updates");
        window->Find("categoryList")->forceActiveFocus(Qt::TabFocusReason);

        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "font");

        // Updates is the chosen page and has no such row; Appearance has them.
        QTRY_VERIFY_WITH_TIMEOUT(Searching(*window) &&
                                     OnForm(*window, "appearancePage") &&
                                     !OnForm(*window, "updatesPage"),
                                 TIMEOUT_MS);
        const QList<QQuickItem*> rows =
            SettingsRowsOf(window->Find("appearancePage"));
        int found = 0;
        for (QQuickItem* row : rows) {
            const bool expected = RowText(row).contains("font");
            QCOMPARE(row->property("found").toBool(), expected);
            if (expected) {
                ++found;
                continue;
            }
            // A row that is not found takes no room.
            QCOMPARE(row->implicitHeight(), 0.0);
            // (A row in a group that is not shown is not laid out: the
            // group is collapsed by the size of its card.)
            QQuickItem* group = row->parentItem();
            while (group != nullptr && !group->property("shown").isValid()) {
                group = group->parentItem();
            }
            if (row->isVisible() &&
                (group == nullptr || group->property("shown").toBool())) {
                QTRY_COMPARE_WITH_TIMEOUT(row->height(), 0.0, TIMEOUT_MS);
            }
        }
        QVERIFY(found >= 2 && found < rows.size());
        QTRY_COMPARE_WITH_TIMEOUT(CountOf(*window, "Appearance"), found,
                                  TIMEOUT_MS);
        QCOMPARE(CountOf(*window, "Updates"), -1);
        QVERIFY(IsMuted(*window, "Updates"));
        QVERIFY(!IsMuted(*window, "Appearance"));
    }

    // A row of a plugin's page needs no schema: it is found by the words of
    // its title, help and keywords that it reports, and its page is shown with
    // the others.
    void APluginRowIsFoundByItsKeywords() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);

        TypeText(window->Window(), "zebra");

        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "gadgetField") &&
                                     !OnForm(*window, "appearancePage"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(CountOf(*window, "Gadget"), 1, TIMEOUT_MS);
        QVERIFY(window->Find("gadgetRow")->property("found").toBool());
        QVERIFY(IsMuted(*window, "Appearance"));
        QVERIFY(IsMuted(*window, "Keys"));
        QCOMPARE(CountOf(*window, "Appearance"), -1);

        // The title is as well found by its own words.
        for (int i = 0; i < 5; ++i) {
            QTest::keyClick(window->Window(), Qt::Key_Backspace);
        }
        TypeText(window->Window(), "calibration");
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("gadgetRow")->property("found").toBool() &&
                CountOf(*window, "Gadget") == 1,
            TIMEOUT_MS);
    }

    // The commands of Keys are found by name and by key. One button opens
    // Keys on them: the query is gone, the page shows these commands only,
    // and "Show all" brings the others back.
    void TheCommandsOfKeysAreFoundAndTheButtonOpensKeysOnThem() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);

        // By name: the command "Hello" of each of the two fixture plugins.
        TypeText(window->Window(), "hello");
        QTRY_COMPARE_WITH_TIMEOUT(window->FindAll("keysResultLine").size(), 2,
                                  TIMEOUT_MS);
        QVERIFY(IsShown(*window, "keysResults"));
        for (const QQuickItem* line : window->FindAll("keysResultLine")) {
            QVERIFY(line->property("text").toString().contains("Hello"));
        }
        QCOMPARE(CountOf(*window, "Keys"), 2);
        QCOMPARE(window->Find("keysShowButton")->property("text").toString(),
                 QString("Show 2 in Keys"));

        // By key: "Ctrl+Alt+O" is the key of "Other" of the first plugin
        // (the second plugin's same key is not bound: the first one holds it).
        for (int i = 0; i < 5; ++i) {
            QTest::keyClick(window->Window(), Qt::Key_Backspace);
        }
        TypeText(window->Window(), "alt+o");
        QTRY_COMPARE_WITH_TIMEOUT(window->FindAll("keysResultLine").size(), 1,
                                  TIMEOUT_MS);
        for (const QQuickItem* line : window->FindAll("keysResultLine")) {
            QVERIFY(line->property("text").toString().contains("Other"));
        }

        // Enter on the commands: Keys, filtered, the query cleared.
        for (int i = 0; i < 5; ++i) {
            QTest::keyClick(window->Window(), Qt::Key_Backspace);
        }
        TypeText(window->Window(), "hello");
        QTRY_VERIFY_WITH_TIMEOUT(
            ActiveResultTitle(*window).isEmpty() &&
                window->Object->property("activeResult").value<QObject*>() ==
                    window->Find("keysResults"),
            TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(ShownKey(*window), QString("keys"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Searching(*window) &&
                                     IsShown(*window, "keysFilterLine") &&
                                     window->FindAll("keymapRow").size() == 2,
                                 TIMEOUT_MS);
        QCOMPARE(window->Object->property("keysFilter").toString(),
                 QString("hello"));
        for (const QQuickItem* row : window->FindAll("keymapRow")) {
            QCOMPARE(row->property("title").toString(), QString("Hello"));
        }
        QCOMPARE(window->Find("settingsSearch")->property("text").toString(),
                 QString());
        // The keyboard is in the page, on the first row.
        QTRY_VERIFY_WITH_TIMEOUT(
            Focused(*window) != nullptr &&
                window->Find("keymapRow")->isAncestorOf(Focused(*window)),
            TIMEOUT_MS);

        // The page shows the commands only: the file's group is not there.
        QVERIFY(!IsShown(*window, "openKeymapButton"));

        Click(*window, window->Find("keysFilterClear"));
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "openKeymapButton") &&
                                     !IsShown(*window, "keysFilterLine") &&
                                     window->FindAll("keymapRow").size() > 2,
                                 TIMEOUT_MS);
    }

    // Up and Down of the field walk the results, Enter takes the keyboard to
    // the control of the one that the cursor is on.
    void UpAndDownWalkTheResultsAndEnterGoesToTheControl() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "font");

        // The first result is under the cursor at once.
        QTRY_COMPARE_WITH_TIMEOUT(ActiveResultTitle(*window),
                                  QString("Terminal font"), TIMEOUT_MS);
        // Up at the first one stays on it.
        QTest::keyClick(window->Window(), Qt::Key_Up);
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(ActiveResultTitle(*window),
                                  QString("Terminal font size"), TIMEOUT_MS);

        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(
            Focused(*window) != nullptr &&
                Focused(*window)->objectName() == "terminalSizeField",
            TIMEOUT_MS);

        // Back to the field by the key, and up: the first row, whose control
        // is the box of the family.
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Up);
        QTRY_COMPARE_WITH_TIMEOUT(ActiveResultTitle(*window),
                                  QString("Terminal font"), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Enter);
        QQuickItem* box = window->Find("terminalFamilyBox");
        QVERIFY(box != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            box->hasActiveFocus() || box->isAncestorOf(Focused(*window)),
            TIMEOUT_MS);
    }

    // Escape takes the query away, wherever the keyboard is; a second one
    // closes the window.
    void EscapeClearsTheQueryAndASecondOneClosesTheWindow() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        Choose(*window, "updates");
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "font");
        QTRY_VERIFY_WITH_TIMEOUT(Searching(*window), TIMEOUT_MS);

        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!Searching(*window) &&
                                     OnForm(*window, "updatesPage") &&
                                     !OnForm(*window, "appearancePage"),
                                 TIMEOUT_MS);
        QCOMPARE(window->Find("settingsSearch")->property("text").toString(),
                 QString());
        QVERIFY(window->Window()->isVisible());
        QVERIFY(SearchHasKeyboard(*window));
        QCOMPARE(CountOf(*window, "Appearance"), -1);

        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Window()->isVisible(), TIMEOUT_MS);

        // From a control of a page the same Escape takes the query: the
        // keyboard does not end up nowhere.
        OpenAt(*window, QVariant());
        QVERIFY(IsOnScreen(*window));
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "zebra");
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "gadgetField"), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(
            Focused(*window) != nullptr &&
                Focused(*window)->objectName() == "gadgetField",
            TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!Searching(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Focused(*window) != nullptr && Focused(*window)->isVisible() &&
                Focused(*window) != window->Window()->contentItem(),
            TIMEOUT_MS);
        QVERIFY(window->Window()->isVisible());
    }

    // A query that finds nothing says so, with the query; what is found is
    // counted aloud for a reader of the screen.
    void TheEmptyStateAndTheCountAreSaid() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        const Announcements announced;

        TypeText(window->Window(), "font");
        QTRY_VERIFY_WITH_TIMEOUT(CountOf(*window, "Appearance") > 0,
                                 TIMEOUT_MS);
        int total = 0;
        for (const QString& title :
             {"Appearance", "Keys", "Updates", "Plugins", "Gadget"}) {
            total += std::max(0, CountOf(*window, title));
        }
        QVERIFY(total >= 2);
        const QString count = QString("%1 settings found").arg(total);
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(count), TIMEOUT_MS);
        QVERIFY(!IsShown(*window, "searchEmpty"));

        TypeText(window->Window(), "zzz");
        const QString none = "No settings match \"fontzzz\"";
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "searchEmpty"), TIMEOUT_MS);
        QCOMPARE(window->Find("searchEmpty")->property("text").toString(),
                 none);
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(none), TIMEOUT_MS);
        // The page collapses at the next polish of the layout, after the
        // empty state is shown.
        QTRY_VERIFY_WITH_TIMEOUT(!OnForm(*window, "appearancePage"),
                                 TIMEOUT_MS);
        for (const QString& title :
             {"Appearance", "Keys", "Updates", "Plugins", "Gadget"}) {
            QVERIFY2(IsMuted(*window, title), qPrintable(title));
        }
    }

    // A match is on the colour of the token `searchMatch`, in the title and in
    // the help; the name that a reader of the screen hears has no markup.
    void TheMatchesAreMarkedWithTheSearchMatchToken() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "font");

        QQuickItem* row = window->Find("terminalSizeRow");
        QVERIFY(row != nullptr);
        const QString color = window->Singleton->theme()
                                  ->property("searchMatch")
                                  .value<QColor>()
                                  .name();
        QQuickItem* title = FindAll(row, "settingTitle").first();
        QTRY_COMPARE_WITH_TIMEOUT(
            title->property("text").toString(),
            QString("Terminal <span style=\"background-color:%1\">font</span> "
                    "size")
                .arg(color),
            TIMEOUT_MS);
        QCOMPARE(row->property("title").toString(),
                 QString("Terminal font size"));
        // The help has no "font": no mark in it.
        QQuickItem* help = FindAll(row, "settingHelp").first();
        QVERIFY(!help->property("text").toString().contains("<span"));
        // Without a query the text is plain again.
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(title->property("text").toString(),
                                  QString("Terminal font size"), TIMEOUT_MS);
    }

    // At a large font the field, the counts and the names of the categories
    // keep to the list: nothing is cut or on another.
    void TheSearchFitsTheListAtALargeFont() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        QVERIFY(window->Edit("uiSizeField", "26"));
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Singleton->theme()->uiFont().pointSizeF(), 26.0,
            TIMEOUT_MS);
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "font");
        QTRY_VERIFY_WITH_TIMEOUT(CountOf(*window, "Appearance") > 0,
                                 TIMEOUT_MS);
        QVERIFY(WaitForFrames(*window));

        const QQuickItem* field = window->Find("settingsSearch");
        const QQuickItem* list = window->Find("categoryList");
        const QFontMetricsF metrics(field->property("font").value<QFont>());
        QVERIFY(field->height() >= metrics.height());
        const auto sceneLeft = [](const QQuickItem* item) {
            return item->mapToScene(QPointF(0, 0)).x();
        };
        QVERIFY(sceneLeft(field) >= sceneLeft(list));
        QVERIFY(sceneLeft(field) + field->width() <=
                sceneLeft(list) + list->width() + 0.5);
        for (QQuickItem* row : window->FindAll("categoryItem")) {
            const auto counts = FindAll(row, "categoryCount");
            if (counts.isEmpty() || !counts.first()->isVisible()) {
                continue;
            }
            const QQuickItem* count = counts.first();
            const QQuickItem* name = FindAll(row, "categoryTitle").first();
            QVERIFY2(sceneLeft(count) + count->width() <=
                         sceneLeft(row) + row->width(),
                     qPrintable(row->property("text").toString()));
            QVERIFY2(sceneLeft(name) + name->width() <= sceneLeft(count) + 0.5,
                     qPrintable(row->property("text").toString()));
        }
    }

    // A row or a group that its author hides with `visible` is no result:
    // not found, not counted, not under the cursor. The theme row of a build
    // with one theme is the case of the page; a group of a plugin the other.
    void ARowTheAuthorHidesIsNotAResult() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        QQuickItem* theme = window->Find("themeRow");
        QVERIFY(theme != nullptr);
        QVERIFY(!theme->isVisible());
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "colors");
        QTRY_VERIFY_WITH_TIMEOUT(Searching(*window), TIMEOUT_MS);
        // No other row of the page has the word: nothing is found, the cursor
        // is nowhere, and the page says so.
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "searchEmpty"), TIMEOUT_MS);
        QVERIFY(!theme->property("found").toBool());
        QCOMPARE(CountOf(*window, "Appearance"), -1);
        QVERIFY(window->Object->property("activeResult").value<QObject*>() ==
                nullptr);
        // Its group draws nothing, no heading over an empty card.
        for (QQuickItem* up = theme->parentItem(); up != nullptr;
             up = up->parentItem()) {
            if (up->property("cardTop").isValid()) {
                QVERIFY(!up->property("shown").toBool());
                break;
            }
        }

        // A hidden row, and a row of a hidden group, of a plugin's page.
        for (int i = 0; i < 6; ++i) {
            QTest::keyClick(window->Window(), Qt::Key_Backspace);
        }
        TypeText(window->Window(), "owl");
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "searchEmpty"), TIMEOUT_MS);
        QVERIFY(!window->Find("hiddenRow")->property("found").toBool());
        QVERIFY(!window->Find("hiddenInGroup")->property("found").toBool());
        QCOMPARE(CountOf(*window, "Gadget"), -1);

        // The page that was collapsed comes back with a query it has.
        for (int i = 0; i < 3; ++i) {
            QTest::keyClick(window->Window(), Qt::Key_Backspace);
        }
        TypeText(window->Window(), "zebra");
        QTRY_COMPARE_WITH_TIMEOUT(CountOf(*window, "Gadget"), 1, TIMEOUT_MS);
        QVERIFY(!IsShown(*window, "searchEmpty"));
    }

    // Keys opened from the search hides the group of the file; a new query
    // takes that filter away and finds it.
    void ANewQueryAfterShowInKeysFindsTheKeymapFile() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "keymap.json");
        QTRY_COMPARE_WITH_TIMEOUT(CountOf(*window, "Keys"), 1, TIMEOUT_MS);
        for (int i = 0; i < 11; ++i) {
            QTest::keyClick(window->Window(), Qt::Key_Backspace);
        }
        TypeText(window->Window(), "hello");
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Object->property("activeResult").value<QObject*>() ==
                window->Find("keysResults"),
            TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "keysFilterLine"),
                                 TIMEOUT_MS);
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "keymap.json");
        QTRY_COMPARE_WITH_TIMEOUT(CountOf(*window, "Keys"), 1, TIMEOUT_MS);
        QVERIFY(!IsShown(*window, "keysFilterLine"));
    }

    // "Show all" takes its own line away: the keyboard that it had goes to a
    // place that is shown.
    void ShowAllLeavesTheKeyboardOnAShownItem() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "hello");
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Object->property("activeResult").value<QObject*>() ==
                window->Find("keysResults"),
            TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "keysFilterLine"),
                                 TIMEOUT_MS);
        QQuickItem* clear = window->Find("keysFilterClear");
        QVERIFY(clear != nullptr);
        clear->forceActiveFocus(Qt::TabFocusReason);
        QTRY_COMPARE_WITH_TIMEOUT(Focused(*window), clear, TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!IsShown(*window, "keysFilterLine"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Focused(*window) != nullptr && Focused(*window) != clear &&
                Focused(*window)->isVisible() &&
                Focused(*window) != window->Window()->contentItem(),
            TIMEOUT_MS);
    }

    // Enter on the commands of Keys never lands on a control that a second
    // Enter would do harm with: the × of a key. It is "Add key", and a second
    // Enter opens the dialog that Escape closes; the file stays as it is.
    void EnterOnTheKeysResultDoesNotRemoveAKey() {
        KeymapEdited_ = true;
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "hello");
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Object->property("activeResult").value<QObject*>() ==
                window->Find("keysResults"),
            TIMEOUT_MS);
        const QJsonArray before = KeymapFile();
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(
            Focused(*window) != nullptr &&
                Focused(*window)->objectName() == "addKeyButton",
            TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(DialogIsOpen(*window), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!DialogIsOpen(*window), TIMEOUT_MS);
        NothingBeforeTheBarrierWasWritten(*window, before);
    }

    // Only the item with the keyboard has the ring: the cursor of the result
    // is a fill, and a category with nothing found does not look chosen.
    void TheResultCursorHasNoRingAndAMutedCategoryIsNotChosen() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "zebra");
        QTRY_COMPARE_WITH_TIMEOUT(CountOf(*window, "Gadget"), 1, TIMEOUT_MS);
        const QColor selected =
            window->Singleton->theme()->selectedBackground();
        QQuickItem* cursor =
            window->Find("gadgetRow")->findChild<QQuickItem*>("settingCursor");
        QVERIFY(cursor != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(cursor->isVisible(), TIMEOUT_MS);
        QCOMPARE(cursor->property("color").value<QColor>(), selected);

        // Appearance is the chosen one, and has nothing for the query.
        QQuickItem* row = CategoryRow(*window, "Appearance");
        QVERIFY(row != nullptr);
        QVERIFY(IsMuted(*window, "Appearance"));
        QVERIFY(row->property("highlighted").toBool());
        QVERIFY(row->property("background")
                    .value<QQuickItem*>()
                    ->property("color")
                    .value<QColor>() != selected);
    }

    // A click on the category that is chosen already, with a query, scrolls
    // to its page: the page is on the form with the others.
    void AClickOnTheChosenCategoryScrollsToItsPage() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "e");
        QTRY_VERIFY_WITH_TIMEOUT(
            CountOf(*window, "Appearance") > 0 && CountOf(*window, "Keys") > 0,
            TIMEOUT_MS);
        QQuickItem* flick = window->Find("settingsScroll")
                                ->property("contentItem")
                                .value<QQuickItem*>();
        QVERIFY(flick != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            flick->property("contentHeight").toDouble() > flick->height() + 300,
            TIMEOUT_MS);
        QCOMPARE(ShownKey(*window), QString("appearance"));
        flick->setProperty("contentY", 300.0);
        QCOMPARE(flick->property("contentY").toDouble(), 300.0);
        const QQuickItem* appearance = CategoryRow(*window, "Appearance");
        QTest::mouseClick(window->Window(), Qt::LeftButton, Qt::NoModifier,
                          appearance
                              ->mapToScene(QPointF(appearance->width() / 2,
                                                   appearance->height() / 2))
                              .toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(flick->property("contentY").toDouble(), 0.0,
                                  TIMEOUT_MS);
    }

    // The control of a row may be in its footer: Enter goes there.
    void EnterOnARowWithTheControlInTheFooterGoesToIt() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "yak");
        QTRY_COMPARE_WITH_TIMEOUT(ActiveResultTitle(*window),
                                  QString("Under the row"), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Focused(*window), window->Find("footerField"),
                                  TIMEOUT_MS);
    }

    // The search drawn, for a person to look at (ROOST_TEST_SNAPSHOTS names
    // the directory; without it nothing is saved): the query "font" over the
    // pages, the empty state, Keys filtered; light and dark; the default font
    // and 26 pt.
    void TheSearchIsDrawn() {
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddBuiltIn(*Daemon_, "terminal"));
        QVERIFY(AddBuiltIn(*Daemon_, "notifications"));
        QVERIFY(AddBuiltIn(*Daemon_, "keepawake"));
        const auto shots = [this](const QString& prefix) {
            auto window = OpenForSearch();
            QVERIFY(window);
            window->Window()->resize(900, 800);
            KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
            PressSearchKey(*window);
            QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
            TypeText(window->Window(), "font");
            QTRY_VERIFY_WITH_TIMEOUT(CountOf(*window, "Appearance") > 0 &&
                                         IsShown(*window, "keysResults"),
                                     TIMEOUT_MS);
            QVERIFY(WaitForFrames(*window));
            QVERIFY(testing::SaveSnapshot(window->Window(), prefix + "-font"));

            QVERIFY(window->Edit("uiSizeField", "26"));
            QTRY_COMPARE_WITH_TIMEOUT(
                window->Singleton->theme()->uiFont().pointSizeF(), 26.0,
                TIMEOUT_MS);
            QVERIFY(WaitForFrames(*window));
            QVERIFY(
                testing::SaveSnapshot(window->Window(), prefix + "-font-26"));
            QVERIFY(window->Edit("uiSizeField", ""));
            QTRY_VERIFY_WITH_TIMEOUT(
                window->Singleton->theme()->uiFont().pointSizeF() < 20.0,
                TIMEOUT_MS);

            // A row that its author hides is no result: the page says so.
            for (int i = 0; i < 4; ++i) {
                QTest::keyClick(window->Window(), Qt::Key_Backspace);
            }
            TypeText(window->Window(), "colors");
            QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "searchEmpty"),
                                     TIMEOUT_MS);
            QVERIFY(WaitForFrames(*window));
            QVERIFY(
                testing::SaveSnapshot(window->Window(), prefix + "-colors"));
            for (int i = 0; i < 6; ++i) {
                QTest::keyClick(window->Window(), Qt::Key_Backspace);
            }
            TypeText(window->Window(), "font");
            QTRY_VERIFY_WITH_TIMEOUT(CountOf(*window, "Appearance") > 0,
                                     TIMEOUT_MS);

            QTest::keyClick(window->Window(), Qt::Key_Down, Qt::NoModifier);
            TypeText(window->Window(), "zzz");
            QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "searchEmpty"),
                                     TIMEOUT_MS);
            QVERIFY(WaitForFrames(*window));
            QVERIFY(testing::SaveSnapshot(window->Window(), prefix + "-empty"));
            for (int i = 0; i < 7; ++i) {
                QTest::keyClick(window->Window(), Qt::Key_Backspace);
            }
            TypeText(window->Window(), "font");
            QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "keysShowButton"),
                                     TIMEOUT_MS);
            // Down to the commands of Keys, the last result.
            for (int i = 0;
                 i < 60 &&
                 window->Object->property("activeResult").value<QObject*>() !=
                     window->Find("keysResults");
                 ++i) {
                QTest::keyClick(window->Window(), Qt::Key_Down);
            }
            QTest::keyClick(window->Window(), Qt::Key_Return);
            QTRY_VERIFY_WITH_TIMEOUT(
                IsShown(*window, "keysFilterLine") &&
                    !window->FindAll("keymapRow").isEmpty(),
                TIMEOUT_MS);
            QVERIFY(WaitForFrames(*window));
            QVERIFY(testing::SaveSnapshot(window->Window(), prefix + "-keys"));
        };
        QVERIFY(StartForSearch());
        shots("light");
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Daemon_->Stop());
        const QString themeFile = WriteDarkTheme();
        QVERIFY(!themeFile.isEmpty());
        testing::ScopedEnv theme("ROOST_TEST_THEME_FILE", themeFile.toUtf8());
        QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                          R"({"theme": "test"})"));
        QVERIFY(StartDaemon());
        shots("dark");
    }

    // A group that the query collapsed is found again by the next query: the
    // text is cut back after an empty result.
    void AGroupCollapsedByTheQueryIsFoundAgainAfterBackspace() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "font");
        QTRY_VERIFY_WITH_TIMEOUT(CountOf(*window, "Appearance") > 0,
                                 TIMEOUT_MS);
        const int before = CountOf(*window, "Appearance");
        TypeText(window->Window(), "zz");
        QTRY_VERIFY_WITH_TIMEOUT(IsShown(*window, "searchEmpty"), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Backspace);
        QTest::keyClick(window->Window(), Qt::Key_Backspace);
        QTRY_COMPARE_WITH_TIMEOUT(CountOf(*window, "Appearance"), before,
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!IsShown(*window, "searchEmpty"), TIMEOUT_MS);
    }

    // The search key selects the text; a new query typed over it finds what a
    // fresh one finds, in a group that the old query collapsed.
    void AQueryTypedOverASelectedOneFindsWhatAFreshOneFinds() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "scrollback");
        QTRY_VERIFY_WITH_TIMEOUT(CountOf(*window, "Appearance") > 0,
                                 TIMEOUT_MS);
        const int fresh = CountOf(*window, "Appearance");
        QTest::keyClick(window->Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!Searching(*window), TIMEOUT_MS);
        TypeText(window->Window(), "zebra");
        QTRY_COMPARE_WITH_TIMEOUT(CountOf(*window, "Gadget"), 1, TIMEOUT_MS);
        PressSearchKey(*window);
        TypeText(window->Window(), "scrollback");
        QTRY_COMPARE_WITH_TIMEOUT(CountOf(*window, "Appearance"), fresh,
                                  TIMEOUT_MS);
    }

    // What a query collapsed is not in the tree of accessibility: not a
    // heading of a page, not a field of a plugin page outside a row.
    void WhatTheQueryCollapsedIsInvisibleToAccessibility() {
        QVERIFY(StartForSearch());
        auto window = OpenForSearch();
        QVERIFY(window);
        KeyMatcher matcher(window->Api->Keymap(), window->Api->Commands());
        PressSearchKey(*window);
        QTRY_VERIFY_WITH_TIMEOUT(SearchHasKeyboard(*window), TIMEOUT_MS);
        TypeText(window->Window(), "zebra");
        QTRY_COMPARE_WITH_TIMEOUT(CountOf(*window, "Gadget"), 1, TIMEOUT_MS);
        QVERIFY(WaitForFrames(*window));
        QAccessibleInterface* root =
            QAccessible::queryAccessibleInterface(window->Window());
        QVERIFY(root != nullptr);
        QStringList seen;
        QList<QAccessibleInterface*> todo{root};
        while (!todo.isEmpty()) {
            QAccessibleInterface* iface = todo.takeFirst();
            for (int i = 0; i < iface->childCount(); ++i) {
                if (QAccessibleInterface* child = iface->child(i)) {
                    todo.append(child);
                }
            }
            auto* item = qobject_cast<QQuickItem*>(iface->object());
            if (item == nullptr || iface->state().invisible) {
                continue;
            }
            // A plugin's own item outside a row (the field of the fixture) is
            // not ours to hide: its page is `visible`, which its rows read.
            if (item->objectName() == "fixtureField") {
                continue;
            }
            for (QQuickItem* up = item; up != nullptr; up = up->parentItem()) {
                const QString name = up->objectName();
                if (name.endsWith("Page") || name == "pluginSettings") {
                    if (!up->isVisible() || up->height() <= 0) {
                        seen << name + ": " + iface->text(QAccessible::Name) +
                                    " " + item->metaObject()->className() +
                                    " " + item->objectName() + " role " +
                                    QString::number(iface->role());
                    }
                    break;
                }
            }
        }
        QVERIFY2(seen.isEmpty(), qPrintable(seen.join(", ")));
    }
};

QTEST_MAIN(SettingsWindowTest)
#include "settings_window_test.moc"
