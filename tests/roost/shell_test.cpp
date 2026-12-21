// The window's shell: Main.qml of module Roost.Shell with its two panel slots,
// the PluginLoader and the Shell controller over the real roostd (plugins with
// fixture QML panels), and a server that refuses hello. What the user sees is
// read from the QML objects: the properties of the slots and the root, the
// placeholder, the banner and the strip.

#include <QDir>
#include <QFile>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>
#include <optional>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "core/version.hpp"
#include "helpers/announcements.hpp"
#include "helpers/refusing_server.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "helpers/warning_filter.hpp"
#include "helpers/window_teardown.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/theme.hpp"
#include "roost/controls_style.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/shell.hpp"

using namespace roost;
using namespace roost::api_test;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

const QString LIST = "sessions.list";
const QString TERMINAL = "terminal.view";

// A list panel: `tag` tells the version of the file, `selected` is its output.
QByteArray ListPanel(const QString& tag = "v1") {
    return QStringLiteral(R"(
import QtQuick
Item {
    property string tag: "%1"
    property var selected: null
}
)")
        .arg(tag)
        .toUtf8();
}

// A list panel whose output is not initialised: it reads as undefined.
const QByteArray UNSET_LIST_PANEL = R"(
import QtQuick
Item {
    property var selected
}
)";

const QByteArray TERMINAL_PANEL = R"(
import QtQuick
Item {
    property var session: null
}
)";

// Two outputs of the same type.
const QByteArray TWO_OUTPUTS_PANEL = R"(
import QtQuick
Item {
    property var first: null
    property var second: null
}
)";

// The dark theme for the pictures: the test theme lays these tokens over the
// default ones.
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

// A panel that has none of the properties its manifest declares.
const QByteArray BARE_PANEL = "import QtQuick\nItem {}\n";

const QByteArray BROKEN_PANEL = "import QtQuick\nItem {{\n";

QJsonObject Panel(const QString& id, const QString& qml,
                  const QJsonObject& inputs = {},
                  const QJsonObject& outputs = {}) {
    return {{"id", id}, {"qml", qml}, {"inputs", inputs}, {"outputs", outputs}};
}

QJsonObject ListEntry(const QJsonObject& outputs = {
                          {"selected", "SessionRef"}}) {
    return Panel("list", "list.qml", {}, outputs);
}

QJsonObject TerminalEntry(const QJsonObject& inputs = {
                              {"session", "SessionRef"}}) {
    return Panel("view", "terminal.qml", inputs);
}

QVariantMap Ref(const QString& agent, const QString& id) {
    return {{"agent", agent}, {"id", id}};
}

// A var property as C++ reads it, whichever way it was written.
QVariantMap AsMap(const QVariant& value) {
    if (value.metaType() == QMetaType::fromType<QJSValue>()) {
        return value.value<QJSValue>().toVariant().toMap();
    }
    return value.toMap();
}

}  // namespace

class ShellTest : public QObject {
    Q_OBJECT

private:
    // Plugins first (Daemon_->AddQmlPlugin), then this. Starts roostd unless
    // `socketPath` is given: then the window connects there instead.
    bool Boot(const QString& socketPath = {}) {
        if (!Daemon_->IsValid()) {
            return false;
        }
        if (socketPath.isEmpty() && !Daemon_->Start(ROOSTD_PATH)) {
            return false;
        }
        Api_ = std::make_unique<api::Api>();
        Engine_ = std::make_unique<QQmlApplicationEngine>();
        Singleton_ =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        if (Singleton_ == nullptr) {
            return false;
        }
        Singleton_->setApi(*Api_);
        const QString socket =
            socketPath.isEmpty() ? Daemon_->SocketPath() : socketPath;
        Socket_ = socket;
        Api_->Connect(socket);
        Engine_->loadFromModule("Roost.Shell", "Main");
        if (Engine_->rootObjects().isEmpty()) {
            return false;
        }
        Natives_ = std::make_unique<roost::sdk_host::NativePlugins>(*Api_);
        Loader_ = std::make_unique<PluginLoader>(*Engine_, Api_->Plugins(),
                                                 *Singleton_, *Natives_);
        Shell_ = std::make_unique<Shell>(*Engine_->rootObjects().first(),
                                         *Loader_, *Api_, socket);
        return true;
    }

    // Boots with the two panels of the plugins given.
    bool BootPlugins(const QJsonObject& list, const QByteArray& listQml,
                     const QJsonObject& terminal,
                     const QByteArray& terminalQml) {
        return Daemon_->AddQmlPlugin("sessions", {list},
                                     {{"list.qml", listQml}}) &&
               Daemon_->AddQmlPlugin("terminal", {terminal},
                                     {{"terminal.qml", terminalQml}}) &&
               Boot();
    }

    QObject* Root() { return Engine_->rootObjects().first(); }

    QQuickItem* Slot(const QString& type) {
        for (auto* item : Root()->findChildren<QQuickItem*>("panelSlot")) {
            if (item->property("panelType").toString() == type) {
                return item;
            }
        }
        return nullptr;
    }

    QQuickItem* PanelOf(const QString& type) {
        QQuickItem* slot = Slot(type);
        return slot == nullptr ? nullptr
                               : slot->property("panel").value<QQuickItem*>();
    }

    // The slot that holds the panel: the panel sits in the body under the
    // slot's header, not directly in the slot.
    static QQuickItem* SlotHolding(QQuickItem* panel) {
        while (panel != nullptr && panel->objectName() != "panelSlot") {
            panel = panel->parentItem();
        }
        return panel;
    }

    QString ErrorOf(const QString& type) {
        return Slot(type)->property("error").toString();
    }

    QQuickItem* Placeholder(const QString& type) {
        return Slot(type)->findChild<QQuickItem*>("placeholderText");
    }

    QString Connection() { return Root()->property("connection").toString(); }

    QStringList Problems() {
        return Root()->property("problems").toStringList();
    }

    bool HasProblem(const QString& part) {
        return std::ranges::any_of(
            Problems(), [&](const QString& p) { return p.contains(part); });
    }

    // What the strip lists: the problems of roostd, of the keymap and of the
    // fonts.
    QStringList ShownProblems() {
        return Root()->property("shownProblems").toStringList();
    }

    bool StripHas(const QString& part) {
        return std::ranges::any_of(ShownProblems(), [&](const QString& p) {
            return p.contains(part);
        });
    }

    // keymap.json of the daemon's own config directory (a temporary one).
    bool WriteKeymap(const QByteArray& text) {
        if (!QDir().mkpath(Daemon_->ConfigPath())) {
            return false;
        }
        // Replaced at once: roostd may read the file between a truncation and
        // the write and publish "it is not JSON" for a moment.
        QSaveFile file(Daemon_->ConfigPath() + "/keymap.json");
        return file.open(QIODevice::WriteOnly) &&
               file.write(text) == text.size() && file.commit();
    }

    // A plugin with one command bound to `key`, no panels, no backend.
    bool AddKeyPlugin(const QString& id, const QString& key) {
        const QDir directory(Daemon_->PluginsPath() + '/' + id);
        if (!directory.mkpath(".")) {
            return false;
        }
        const QString command = id + ".run";
        const QJsonObject manifest{
            {"id", id},
            {"version", "1"},
            {"api", "0"},
            {"contributes",
             QJsonObject{
                 {"commands",
                  QJsonArray{QJsonObject{{"id", command}, {"title", "Run"}}}},
                 {"keybindings", QJsonArray{QJsonObject{{"command", command},
                                                        {"key", key}}}}}}};
        QSaveFile file(directory.filePath("plugin.json"));
        return file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(manifest).toJson()) > 0 &&
               file.commit();
    }

    // A window over the plugins of the other tests whose daemon starts with
    // `keymap` as keymap.json.
    bool BootWithKeymap(const QByteArray& keymap) {
        return WriteKeymap(keymap) &&
               BootPlugins(ListEntry(), ListPanel(), TerminalEntry(),
                           TERMINAL_PANEL);
    }

    bool BothPanelsShown() {
        return PanelOf(LIST) != nullptr && PanelOf(TERMINAL) != nullptr;
    }

    // Whether roostd has loaded the plugins and the slots have settled.
    bool Settled() {
        return Connection() == "connected" && Api_->Plugins().IsLoaded() &&
               ErrorOf(LIST) != "waiting for roostd" &&
               ErrorOf(TERMINAL) != "waiting for roostd";
    }

    std::unique_ptr<roost::testing::RoostdProcess> Daemon_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    RoostSingleton* Singleton_ = nullptr;
    std::unique_ptr<roost::sdk_host::NativePlugins> Natives_;
    std::unique_ptr<PluginLoader> Loader_;
    std::unique_ptr<Shell> Shell_;
    QString Socket_;

private slots:
    // The style of the window, as main() selects it, before the first engine.
    void initTestCase() { roost::SelectControlsStyle(); }

    void init() { Daemon_ = std::make_unique<roost::testing::RoostdProcess>(); }

    void cleanup() {
        // The shell before the loader, the loader before the engine.
        Shell_.reset();
        Loader_.reset();
        Natives_.reset();
        // The window stops rendering before it is destroyed.
        roost::testing::QuiesceWindows(Engine_ ? Engine_->rootObjects()
                                               : QObjectList{});
        Engine_.reset();
        Singleton_ = nullptr;
        Api_.reset();
        Daemon_.reset();
    }

    void WithoutRoostdTheSlotsWaitAndTheWindowIsDisconnected() {
        QVERIFY(Boot(Daemon_->SocketPath()));
        QCOMPARE(Connection(), QString("connecting"));
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("disconnected"),
                                  TIMEOUT_MS);
        QVERIFY(!Root()->property("connectionMessage").toString().isEmpty());
        for (const QString& type : {LIST, TERMINAL}) {
            QVERIFY(Slot(type) != nullptr);
            QVERIFY(PanelOf(type) == nullptr);
            QCOMPARE(ErrorOf(type), QString("waiting for roostd"));
            QVERIFY(Placeholder(type)->isVisible());
            QCOMPARE(Placeholder(type)->property("text").toString(),
                     QString("waiting for roostd"));
            // The header keeps its place, with no title and no buttons, even
            // with its menu open (the buttons show on that).
            QQuickItem* const header = HeaderOf(Slot(type));
            if (header == nullptr) {
                QFAIL("no header");
                return;
            }
            QVERIFY(header->isVisible());
            QVERIFY(header->height() > 0);
            QVERIFY(TitleIn(header).isEmpty());
            QVERIFY(Slot(type)->setProperty("headerMenuOpen", true));
            for (const char* name : {"panelClose", "panelMenuButton"}) {
                auto* const button = header->findChild<QQuickItem*>(name);
                if (button == nullptr) {
                    QFAIL("no button");
                    return;
                }
                QVERIFY(!button->isVisible());
            }
        }
        auto* banner = Root()->findChild<QQuickItem*>("connectionBanner");
        QVERIFY(banner != nullptr);
        QVERIFY(banner->isVisible());
        QVERIFY(Problems().isEmpty());
        QVERIFY(roost::testing::SaveSnapshot(
            qobject_cast<QQuickWindow*>(Root()), "waiting"));
    }

    void TheListSelectionReachesTheTerminalAndSurvivesAReloadOfTheList() {
        QTest::failOnWarning(roost::testing::WarningFilter());
        QVERIFY(BootPlugins(ListEntry(), ListPanel(), TerminalEntry(),
                            TERMINAL_PANEL));
        QTRY_VERIFY_WITH_TIMEOUT(BothPanelsShown(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("connected"),
                                  TIMEOUT_MS);
        QVERIFY(Problems().isEmpty());
        auto* banner = Root()->findChild<QQuickItem*>("connectionBanner");
        QVERIFY(!banner->isVisible());

        QQuickItem* list = PanelOf(LIST);
        QQuickItem* terminal = PanelOf(TERMINAL);
        QCOMPARE(SlotHolding(list), Slot(LIST));
        QCOMPARE(SlotHolding(terminal), Slot(TERMINAL));
        QVERIFY(!Placeholder(LIST)->isVisible());
        QCOMPARE(Slot(LIST)->property("linkOutput").toString(),
                 QString("selected"));
        QCOMPARE(Slot(TERMINAL)->property("linkInput").toString(),
                 QString("session"));

        QVERIFY(list->setProperty("selected", Ref("a", "s1")));
        QTRY_COMPARE_WITH_TIMEOUT(AsMap(terminal->property("session")),
                                  Ref("a", "s1"), TIMEOUT_MS);
        QVERIFY(list->setProperty("selected", Ref("a", "s2")));
        QTRY_COMPARE_WITH_TIMEOUT(AsMap(terminal->property("session")),
                                  Ref("a", "s2"), TIMEOUT_MS);

        // The list plugin gets a new version and roostd restarts: the window
        // reconnects, the loader reloads the plugin and the slot gets the new
        // panel, linked again.
        QPointer<QQuickItem> oldList = list;
        QVERIFY(Daemon_->Stop());
        QVERIFY(Daemon_->AddQmlPlugin("sessions", {ListEntry()},
                                      {{"list.qml", ListPanel("v2")}},
                                      "0.2.0"));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QTRY_VERIFY_WITH_TIMEOUT(
            PanelOf(LIST) != nullptr &&
                PanelOf(LIST)->property("tag").toString() == "v2",
            TIMEOUT_MS * 2);
        QVERIFY(oldList.isNull());
        // The terminal panel was not touched.
        QCOMPARE(PanelOf(TERMINAL), terminal);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("connected"),
                                  TIMEOUT_MS);
        QVERIFY(!banner->isVisible());
        QVERIFY(PanelOf(LIST)->setProperty("selected", Ref("b", "s9")));
        QTRY_COMPARE_WITH_TIMEOUT(AsMap(terminal->property("session")),
                                  Ref("b", "s9"), TIMEOUT_MS);
    }

    void ABrokenTerminalShowsItsErrorAndRoostdsProblemsAreInTheStrip() {
        QTest::failOnWarning(roost::testing::WarningFilter());
        // The loader's own report of the broken file is expected.
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("plugin terminal, panel terminal.view: "));
        // A plugin whose manifest is not JSON: roostd reports it.
        QVERIFY(QDir().mkpath(Daemon_->PluginsPath() + "/broken-manifest"));
        QFile manifest(Daemon_->PluginsPath() + "/broken-manifest/plugin.json");
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        QVERIFY(manifest.write("{ not json") > 0);
        manifest.close();

        QVERIFY(BootPlugins(ListEntry(), ListPanel(), TerminalEntry(),
                            BROKEN_PANEL));
        QTRY_VERIFY_WITH_TIMEOUT(Settled() && PanelOf(LIST) != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(PanelOf(TERMINAL) == nullptr);
        const QString error = ErrorOf(TERMINAL);
        QVERIFY2(error.contains("terminal.qml"), qPrintable(error));
        QVERIFY(Placeholder(TERMINAL)->isVisible());
        QCOMPARE(Placeholder(TERMINAL)->property("text").toString(), error);
        QVERIFY(
            HasProblem("panel terminal.view of plugin terminal is ignored: "));
        // roostd's problems come in their own answer, after the panels.
        QTRY_VERIFY_WITH_TIMEOUT(HasProblem("broken-manifest"), TIMEOUT_MS);
        QVERIFY(!HasProblem("plugin sessions"));
        auto* strip = Root()->findChild<QQuickItem*>("problemsStrip");
        QVERIFY(strip->isVisible());
        // Not linked: the terminal has no panel, and the selection warns
        // about nothing (failOnWarning).
        QVERIFY(PanelOf(LIST)->setProperty("selected", Ref("a", "s1")));
        QTest::qWait(100);
        QVERIFY(PanelOf(TERMINAL) == nullptr);
        QVERIFY(Slot(TERMINAL)->property("panel").value<QQuickItem*>() ==
                nullptr);
    }

    void AKeymapThatIsNotJsonIsInTheStrip() {
        QTest::failOnWarning(roost::testing::WarningFilter());
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("roost: keymap.json is ignored: it is not "
                               "JSON: "));
        QVERIFY(BootWithKeymap("not json at all"));
        QTRY_VERIFY_WITH_TIMEOUT(
            StripHas("keymap.json is ignored: it is not JSON: "), TIMEOUT_MS);
        QVERIFY(Root()->findChild<QQuickItem*>("problemsStrip")->isVisible());
    }

    void AKeymapEntryWithAnUnknownCommandIsInTheStrip() {
        QTest::failOnWarning(roost::testing::WarningFilter());
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("roost: keymap.json entry 0 is ignored: no "
                               "plugin has the command nope.nothing"));
        QVERIFY(
            BootWithKeymap(R"([{"key": "Ctrl+Shift+7", "mac": "Cmd+Shift+7",)"
                           R"( "command": "nope.nothing"}])"));
        QTRY_VERIFY_WITH_TIMEOUT(
            StripHas("keymap.json entry 0 is ignored: no plugin has the "
                     "command nope.nothing"),
            TIMEOUT_MS);
    }

    // The scroll bar is always on while the list overflows, and lies over it:
    // the text of a row stops before the bar.
    void TheTextOfAProblemStopsBeforeTheScrollBar() {
        QTest::failOnWarning(roost::testing::WarningFilter());
        QVERIFY(BootWithKeymap("[]"));
        QStringList many;
        for (int i = 0; i < 12; ++i) {
            many << QString("problem %1 with a text long enough to be elided")
                        .arg(i);
        }
        QVERIFY(Root()->setProperty("problems", many));
        auto* list = Root()->findChild<QQuickItem*>("problemsList");
        QVERIFY(list != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            list->property("contentHeight").toReal() > list->height(),
            TIMEOUT_MS);
        QQuickItem* label = nullptr;
        for (auto* item :
             list->property("contentItem").value<QQuickItem*>()->childItems()) {
            if (item->property("text").toString().startsWith("problem 0")) {
                label = item;
            }
        }
        QVERIFY(label != nullptr);
        constexpr qreal barWidth = 6;
        QVERIFY2(label->width() <= list->width() - barWidth,
                 qPrintable(QString::number(label->width())));
    }

    // A problem text that Qt::mightBeRichText takes for HTML would lose its
    // tags in a Label with the default AutoText: the strip shows it as written.
    void AProblemThatLooksLikeHtmlIsShownAsWritten() {
        QTest::failOnWarning(roost::testing::WarningFilter());
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("roost: keymap.json entry 0 is ignored: no "
                               "plugin has the command"));
        QVERIFY(
            BootWithKeymap(R"([{"key": "Ctrl+Shift+7", "mac": "Cmd+Shift+7",)"
                           R"( "command": "<b>x</b> &lt;i&gt;"}])"));
        const QString shown = "<b>x</b> &lt;i&gt;";
        QTRY_VERIFY_WITH_TIMEOUT(StripHas(shown), TIMEOUT_MS);
        auto* strip = Root()->findChild<QQuickItem*>("problemsStrip");
        QVERIFY(strip != nullptr);
        QQuickItem* label = nullptr;
        // The delegates are visual children of the list's content item.
        const auto find = [&](auto&& self, QQuickItem* parent) -> QQuickItem* {
            for (auto* item : parent->childItems()) {
                if (item->property("text").toString().contains(shown)) {
                    return item;
                }
                if (auto* found = self(self, item)) {
                    return found;
                }
            }
            return nullptr;
        };
        QTRY_VERIFY_WITH_TIMEOUT((label = find(find, strip)) != nullptr,
                                 TIMEOUT_MS);
        QCOMPARE(label->property("textFormat").toInt(),
                 static_cast<int>(Qt::PlainText));
    }

    void FixingKeymapJsonTakesItsProblemsOutOfTheStrip() {
        QTest::failOnWarning(roost::testing::WarningFilter());
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("roost: keymap.json is ignored: it is not "
                               "JSON: "));
        QVERIFY(BootWithKeymap("not json at all"));
        QTRY_VERIFY_WITH_TIMEOUT(StripHas("keymap.json is ignored"),
                                 TIMEOUT_MS);
        // The file changes while the window runs: roostd rereads it and
        // publishes keymap.changed.
        QVERIFY(WriteKeymap("[]"));
        QTRY_VERIFY_WITH_TIMEOUT(!StripHas("keymap.json"), TIMEOUT_MS);
        QVERIFY(
            Singleton_->property("keymapProblems").toStringList().isEmpty());
    }

    // roostd's plugin problems hold the conflict, and so does the keymap
    // table: the strip shows it once.
    void AKeyConflictOfPluginsIsInTheStripOnce() {
        QTest::failOnWarning(roost::testing::WarningFilter());
        QVERIFY(AddKeyPlugin("pa", "Ctrl+Alt+K"));
        QVERIFY(AddKeyPlugin("pb", "Ctrl+Alt+K"));
        QVERIFY(BootPlugins(ListEntry(), ListPanel(), TerminalEntry(),
                            TERMINAL_PANEL));
        const QString conflict = "of plugin pb is ignored: plugin pa binds it";
        QTRY_VERIFY_WITH_TIMEOUT(StripHas(conflict), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Singleton_->property("keymapProblems")
                                         .toStringList()
                                         .filter(conflict)
                                         .size() == 1,
                                 TIMEOUT_MS);
        // roostd's plugin problems come in their own answer, maybe after the
        // keymap table, and the strip shows the conflict from the keymap
        // table alone until then. Once both lists have it, the strip has it
        // once.
        QTRY_VERIFY_WITH_TIMEOUT(HasProblem(conflict), TIMEOUT_MS);
        QCOMPARE(ShownProblems().filter(conflict).size(), 1);
    }

    // A problem of keymap.json that stays when another one goes or comes is
    // not written to the log again.
    void AProblemOfKeymapJsonIsLoggedOnceWhileItStays() {
        QTest::failOnWarning(roost::testing::WarningFilter());
        for (const char* entry : {"0", "1"}) {
            QTest::ignoreMessage(
                QtWarningMsg,
                QRegularExpression(
                    QStringLiteral("roost: keymap.json entry %1 is ignored: "
                                   "no plugin has the command nope.nothing")
                        .arg(entry)));
        }
        QVERIFY(
            BootWithKeymap(R"([{"key": "Ctrl+Shift+7", "mac": "Cmd+Shift+7",)"
                           R"( "command": "nope.nothing"},)"
                           R"( {"key": "Ctrl+Shift+8", "mac": "Cmd+Shift+8",)"
                           R"( "command": "nope.nothing"}])"));
        QTRY_VERIFY_WITH_TIMEOUT(StripHas("keymap.json entry 1 is ignored"),
                                 TIMEOUT_MS);
        QVERIFY(StripHas("keymap.json entry 0 is ignored"));
        // Entry 0 is fixed; entry 1 stays and is not logged again.
        QVERIFY(WriteKeymap(
            R"([{"key": "Ctrl+Shift+7", "mac": "Cmd+Shift+7", "command": null},)"
            R"( {"key": "Ctrl+Shift+8", "mac": "Cmd+Shift+8",)"
            R"( "command": "nope.nothing"}])"));
        QTRY_VERIFY_WITH_TIMEOUT(!StripHas("keymap.json entry 0"), TIMEOUT_MS);
        QVERIFY(StripHas("keymap.json entry 1 is ignored"));
        // Let a late duplicate come through before the case ends.
        QTest::qWait(300);
    }

    void ATypeNobodyOffersIsNamedInThePlaceholder() {
        QVERIFY(Daemon_->AddQmlPlugin("sessions", {ListEntry()},
                                      {{"list.qml", ListPanel()}}));
        QVERIFY(Boot());
        QTRY_VERIFY_WITH_TIMEOUT(Settled() && PanelOf(LIST) != nullptr,
                                 TIMEOUT_MS);
        QCOMPARE(ErrorOf(TERMINAL), QString("no panel terminal.view"));
        QCOMPARE(Placeholder(TERMINAL)->property("text").toString(),
                 QString("no panel terminal.view"));
    }

    // The header of the slot (PanelHeader), with the title it shows.
    static QQuickItem* HeaderOf(QQuickItem* slot) {
        return slot == nullptr ? nullptr
                               : slot->findChild<QQuickItem*>("panelHeader");
    }

    static QString TitleIn(QQuickItem* header) {
        QQuickItem* const title =
            header == nullptr
                ? nullptr
                : header->findChild<QQuickItem*>("panelHeaderTitle");
        return title == nullptr ? QString()
                                : title->property("text").toString();
    }

    // A panel with no `panelTitle` (a bare Item, no inputs declared) has the
    // header all the same: the instance id for a title, and the close button;
    // so has the placeholder of a panel that is not there. The body starts
    // under it.
    void APanelWithoutATitleHasTheHeaderWithTheInstanceId_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void APanelWithoutATitleHasTheHeaderWithTheInstanceId() {
        QFETCH(bool, dark);
        std::optional<roost::testing::ScopedEnv> themeFile;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        if (dark) {
            QFile file(dir.filePath("dark-theme.json"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(DARK_THEME);
            file.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              dir.filePath("dark-theme.json").toUtf8());
        }
        // The list is the bare panel, with no input and no output declared
        // (no links button, no problem of a link); the terminal is absent.
        QVERIFY(Daemon_->AddQmlPlugin("sessions", {ListEntry(QJsonObject())},
                                      {{"list.qml", BARE_PANEL}}));
        QVERIFY(Boot());
        QTRY_VERIFY_WITH_TIMEOUT(Settled() && PanelOf(LIST) != nullptr,
                                 TIMEOUT_MS);
        if (dark) {
            QCOMPARE(Singleton_->theme()->follow({{"theme", "test"}}),
                     QString("test"));
        }
        QQuickItem* const slot = Slot(LIST);
        const QString instance = slot->property("instanceId").toString();
        QVERIFY(!instance.isEmpty());
        QVERIFY(PanelOf(LIST)->property("panelTitle").toString().isEmpty());
        QQuickItem* const header = HeaderOf(slot);
        if (header == nullptr) {
            QFAIL("no header");
            return;
        }
        QVERIFY(header->isVisible());
        QVERIFY(header->height() >= 76);
        QCOMPARE(TitleIn(header), instance);
        QVERIFY(header->findChild<QQuickItem*>("panelClose") != nullptr);
        // No inputs declared: no links button.
        QVERIFY(!header->findChild<QQuickItem*>("panelLinks")->isVisible());
        QVERIFY(Problems().isEmpty());
        QCOMPARE(PanelOf(LIST)->mapToItem(slot, QPointF(0, 0)).y(),
                 header->height());
        QVERIFY(roost::testing::SaveSnapshot(
            qobject_cast<QQuickWindow*>(Root()), dark ? "dark" : "light"));
    }

    // At a large font the placeholder keeps the header whole and its text
    // under it.
    void ThePlaceholderAtALargeFontStaysUnderTheHeader() {
        QVERIFY(Daemon_->AddQmlPlugin("sessions", {ListEntry()},
                                      {{"list.qml", ListPanel()}}));
        QVERIFY(Boot());
        QTRY_VERIFY_WITH_TIMEOUT(Settled() && PanelOf(LIST) != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* const slot = Slot(TERMINAL);
        QQuickItem* const header = HeaderOf(slot);
        QVERIFY(header != nullptr);
        QQuickItem* const text = Placeholder(TERMINAL);
        const QFont before = text->property("font").value<QFont>();
        Singleton_->theme()->followFonts({{"uiFontSize", 26}});
        QTRY_VERIFY_WITH_TIMEOUT(
            text->property("font").value<QFont>() != before, TIMEOUT_MS);
        QCOMPARE(TitleIn(header), slot->property("instanceId").toString());
        QVERIFY(text->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(
            text->mapToItem(slot, QPointF(0, 0)).y() >= header->height(),
            TIMEOUT_MS);
        QVERIFY(text->mapRectToItem(slot,
                                    QRectF(0, 0, text->width(), text->height()))
                    .bottom() <= slot->height());
        QVERIFY(roost::testing::SaveSnapshot(
            qobject_cast<QQuickWindow*>(Root()), "uiFontSize-26"));
    }

    // An empty `panelTitle` is no title: the instance id shows.
    void AnEmptyPanelTitleShowsTheInstanceId() {
        QVERIFY(BootPlugins(
            ListEntry(), ListPanel(), TerminalEntry(QJsonObject()),
            "import QtQuick\nItem { property string panelTitle: \"\" }\n"));
        QTRY_VERIFY_WITH_TIMEOUT(BothPanelsShown(), TIMEOUT_MS);
        QQuickItem* const slot = Slot(TERMINAL);
        const QString instance = slot->property("instanceId").toString();
        QVERIFY(!instance.isEmpty());
        QCOMPARE(TitleIn(HeaderOf(slot)), instance);
    }

    void ThePlaceholderHasTheHeaderWithTheInstanceId() {
        QVERIFY(Daemon_->AddQmlPlugin("sessions", {ListEntry()},
                                      {{"list.qml", ListPanel()}}));
        QVERIFY(Boot());
        QTRY_VERIFY_WITH_TIMEOUT(Settled() && PanelOf(LIST) != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* const slot = Slot(TERMINAL);
        QVERIFY(slot != nullptr && PanelOf(TERMINAL) == nullptr);
        const QString instance = slot->property("instanceId").toString();
        QVERIFY(!instance.isEmpty());
        QQuickItem* const header = HeaderOf(slot);
        QVERIFY(header != nullptr && header->isVisible());
        QCOMPARE(TitleIn(header), instance);
        QVERIFY(header->findChild<QQuickItem*>("panelClose") != nullptr);
        // Not the wait for roostd: the buttons show with the menu open.
        QVERIFY(slot->setProperty("headerMenuOpen", true));
        QTRY_VERIFY_WITH_TIMEOUT(
            header->findChild<QQuickItem*>("panelClose")->isVisible(),
            TIMEOUT_MS);
        // The text of the placeholder is under the header.
        QVERIFY(Placeholder(TERMINAL)->mapToItem(slot, QPointF(0, 0)).y() >=
                header->height());
        QVERIFY(roost::testing::SaveSnapshot(
            qobject_cast<QQuickWindow*>(Root()), "placeholder"));
    }

    void ADeclaredInputTheRootLacksIsAProblemAndTheLinkIsOff() {
        QVERIFY(BootPlugins(ListEntry(), ListPanel(),
                            TerminalEntry({{"session", "SessionRef"}}),
                            BARE_PANEL));
        QTRY_VERIFY_WITH_TIMEOUT(BothPanelsShown(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            HasProblem("declared input \"session\" of panel terminal.view of "
                       "plugin terminal is ignored: "),
            TIMEOUT_MS);
        QVERIFY(Slot(TERMINAL)->property("linkInput").toString().isEmpty());
        QVERIFY(!Placeholder(TERMINAL)->isVisible());
        // Nothing to write to: the selection goes nowhere, nothing breaks.
        QVERIFY(PanelOf(LIST)->setProperty("selected", Ref("a", "s1")));
        QTest::qWait(100);
        QVERIFY(PanelOf(TERMINAL)->property("session").isNull() ||
                !PanelOf(TERMINAL)->property("session").isValid());
    }

    void AMissingInputOfAnotherTypeLeavesTheLinkOn() {
        QVERIFY(BootPlugins(
            ListEntry(), ListPanel(),
            TerminalEntry({{"session", "SessionRef"}, {"volume", "Number"}}),
            TERMINAL_PANEL));
        QTRY_VERIFY_WITH_TIMEOUT(BothPanelsShown(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasProblem("declared input \"volume\""),
                                 TIMEOUT_MS);
        QCOMPARE(Slot(TERMINAL)->property("linkInput").toString(),
                 QString("session"));
        QVERIFY(PanelOf(LIST)->setProperty("selected", Ref("a", "s1")));
        QTRY_COMPARE_WITH_TIMEOUT(AsMap(PanelOf(TERMINAL)->property("session")),
                                  Ref("a", "s1"), TIMEOUT_MS);
    }

    void TwoSessionRefOutputsSwitchTheLinkOffWithAProblem() {
        QVERIFY(BootPlugins(
            ListEntry({{"first", "SessionRef"}, {"second", "SessionRef"}}),
            TWO_OUTPUTS_PANEL, TerminalEntry(), TERMINAL_PANEL));
        QTRY_VERIFY_WITH_TIMEOUT(BothPanelsShown(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasProblem("sessions.list declares 2 output"),
                                 TIMEOUT_MS);
        QVERIFY(Slot(LIST)->property("linkOutput").toString().isEmpty());
        // The terminal keeps what it has: nothing is written to its input.
        QVERIFY(PanelOf(TERMINAL)->setProperty("session", Ref("x", "kept")));
        QVERIFY(PanelOf(LIST)->setProperty("first", Ref("a", "s1")));
        QTest::qWait(100);
        QCOMPARE(AsMap(PanelOf(TERMINAL)->property("session")),
                 Ref("x", "kept"));
    }

    void AListWithoutASessionRefOutputIsAProblemToo() {
        QVERIFY(BootPlugins(ListEntry({}), ListPanel(), TerminalEntry(),
                            TERMINAL_PANEL));
        QTRY_VERIFY_WITH_TIMEOUT(BothPanelsShown(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasProblem("sessions.list declares no output"),
                                 TIMEOUT_MS);
        QVERIFY(Slot(LIST)->property("linkOutput").toString().isEmpty());
    }

    void WhenRoostdStopsThePanelsStayAndTheBannerAppears() {
        QVERIFY(BootPlugins(ListEntry(), ListPanel(), TerminalEntry(),
                            TERMINAL_PANEL));
        QTRY_VERIFY_WITH_TIMEOUT(BothPanelsShown(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("connected"),
                                  TIMEOUT_MS);
        QQuickItem* list = PanelOf(LIST);
        QQuickItem* terminal = PanelOf(TERMINAL);
        auto* banner = Root()->findChild<QQuickItem*>("connectionBanner");
        QVERIFY(!banner->isVisible());

        QVERIFY(Daemon_->Stop());
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("disconnected"),
                                  TIMEOUT_MS);
        QVERIFY(banner->isVisible());
        QCOMPARE(PanelOf(LIST), list);
        QCOMPARE(PanelOf(TERMINAL), terminal);
        QVERIFY(!Placeholder(LIST)->isVisible());
        // The link still works on what is shown.
        QVERIFY(list->setProperty("selected", Ref("a", "s3")));
        QTRY_COMPARE_WITH_TIMEOUT(AsMap(terminal->property("session")),
                                  Ref("a", "s3"), TIMEOUT_MS);
    }

    void ARefusedHelloShowsTheVersionsAndRetryAsksAgain() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        roost::testing::RefusingServer server;
        QVERIFY(server.Listen(dir.filePath("old.sock")));
        QVERIFY(Boot(dir.filePath("old.sock")));
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("refused"), TIMEOUT_MS);
        const QString message =
            Root()->property("connectionMessage").toString();
        QVERIFY2(
            message.contains("protocol 0") &&
                message.contains(roost::testing::RefusingServer::GHOSTTY_VT) &&
                message.contains(QString::fromStdString(GhosttyVtVersion())) &&
                message.contains("Restart roostd"),
            qPrintable(message));
        auto* retry = Root()->findChild<QQuickItem*>("retryButton");
        QVERIFY(retry != nullptr);
        QVERIFY(retry->isVisible());
        QCOMPARE(PanelOf(LIST), nullptr);
        for (const QString& type : {LIST, TERMINAL}) {
            QCOMPARE(ErrorOf(type), QString("roostd refused the connection"));
            QCOMPARE(Placeholder(type)->property("text").toString(),
                     QString("roostd refused the connection"));
        }
        // The Disconnected that follows a refusal does not hide it.
        QTest::qWait(300);
        QCOMPARE(Connection(), QString("refused"));
        QCOMPARE(server.Hellos(), 1);

        QVERIFY(QMetaObject::invokeMethod(Root(), "retryRequested"));
        QTRY_COMPARE_WITH_TIMEOUT(server.Hellos(), 2, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("refused"), TIMEOUT_MS);
        // The button itself.
        QVERIFY(QMetaObject::invokeMethod(retry, "clicked"));
        QTRY_COMPARE_WITH_TIMEOUT(server.Hellos(), 3, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("refused"), TIMEOUT_MS);
    }

    void AnUninitialisedListOutputGivesTheTerminalNullNotUndefined() {
        QVERIFY(BootPlugins(ListEntry(), UNSET_LIST_PANEL, TerminalEntry(),
                            TERMINAL_PANEL));
        QTRY_VERIFY_WITH_TIMEOUT(BothPanelsShown(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Slot(TERMINAL)->property("linkInput").toString(),
            QString("session"), TIMEOUT_MS);
        QQuickItem* terminal = PanelOf(TERMINAL);
        // The list's own value is undefined.
        QVERIFY(!PanelOf(LIST)->property("selected").isValid() ||
                PanelOf(LIST)->property("selected").isNull());
        QQmlExpression strictNull(Engine_->rootContext(), terminal,
                                  "session === null");
        QTRY_VERIFY_WITH_TIMEOUT(strictNull.evaluate().toBool(), TIMEOUT_MS);
        QVERIFY(!strictNull.hasError());
        // Not the C++ undefined either.
        const QVariant session = terminal->property("session");
        QVERIFY(session.isValid());
    }

    void TheSlotsPanelIsAlreadyNullWhenThePanelIsAboutToBeDestroyed() {
        QVERIFY(BootPlugins(ListEntry(), ListPanel(), TerminalEntry(),
                            TERMINAL_PANEL));
        QTRY_VERIFY_WITH_TIMEOUT(BothPanelsShown(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("connected"),
                                  TIMEOUT_MS);
        // Connected after the Shell: its slot ran first.
        int delivered = 0;
        bool slotPanelWasNull = false;
        // The context dies with this function: the teardown in cleanup emits
        // the signal again, after these locals are gone.
        QObject scope;
        connect(
            Loader_.get(), &PluginLoader::PanelAboutToBeDestroyed, &scope,
            [&](QQuickItem* panel) {
                if (panel->property("tag").isValid()) {
                    ++delivered;
                    slotPanelWasNull =
                        Slot(LIST)->property("panel").value<QQuickItem*>() ==
                        nullptr;
                }
            },
            Qt::DirectConnection);
        QVERIFY(Daemon_->Stop());
        QVERIFY(Daemon_->AddQmlPlugin("sessions", {ListEntry()},
                                      {{"list.qml", ListPanel("v2")}},
                                      "0.2.0"));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QTRY_VERIFY_WITH_TIMEOUT(
            PanelOf(LIST) != nullptr &&
                PanelOf(LIST)->property("tag").toString() == "v2",
            TIMEOUT_MS * 2);
        QCOMPARE(delivered, 1);
        QVERIFY(slotPanelWasNull);
    }

    void ARemovedPluginsSlotGetsThePlaceholderAndItsLinkProblemGoes() {
        // Two outputs: a link problem in the strip while the plugin lives.
        QVERIFY(BootPlugins(
            ListEntry({{"first", "SessionRef"}, {"second", "SessionRef"}}),
            TWO_OUTPUTS_PANEL, TerminalEntry(), TERMINAL_PANEL));
        QTRY_VERIFY_WITH_TIMEOUT(BothPanelsShown(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasProblem("sessions.list declares 2 output"),
                                 TIMEOUT_MS);

        QVERIFY(Daemon_->Stop());
        QVERIFY(QDir(Daemon_->PluginsPath() + "/sessions").removeRecursively());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QTRY_VERIFY_WITH_TIMEOUT(PanelOf(LIST) == nullptr && Settled(),
                                 TIMEOUT_MS * 2);
        QCOMPARE(ErrorOf(LIST), QString("no panel sessions.list"));
        QVERIFY(Placeholder(LIST)->isVisible());
        QCOMPARE(Placeholder(LIST)->property("text").toString(),
                 QString("no panel sessions.list"));
        QVERIFY(Slot(LIST)->property("linkOutput").toString().isEmpty());
        QVERIFY(Slot(LIST)->property("linkInput").toString().isEmpty());
        QVERIFY(!HasProblem("sessions.list declares"));
        // The terminal stays, and its link is off for want of the list.
        QVERIFY(PanelOf(TERMINAL) != nullptr);
    }

    void ADisabledPluginsSlotSaysSoInThePlaceholder() {
        // `sessions` is installed and the settings disable it, with no
        // replacement: roostd leaves it out and names it, and the window
        // tells the user why the slot is empty.
        QVERIFY(QDir().mkpath(Daemon_->ConfigPath()));
        QSaveFile settings(Daemon_->ConfigPath() + "/settings.json");
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write(R"({"plugins": {"disabled": ["sessions"]}})");
        QVERIFY(settings.commit());
        QVERIFY(BootPlugins(ListEntry(), ListPanel(), TerminalEntry(),
                            TERMINAL_PANEL));
        const QString why = QString(
            "no panel sessions.list: plugin sessions is disabled (settings "
            "plugins.disabled; see README \"Configuration\")");
        QTRY_COMPARE_WITH_TIMEOUT(ErrorOf(LIST), why, TIMEOUT_MS * 2);
        QVERIFY(PanelOf(LIST) == nullptr);
        QVERIFY(Placeholder(LIST)->isVisible());
        QCOMPARE(Placeholder(LIST)->property("text").toString(), why);
        QCOMPARE(Api_->Plugins().Plugins().value("disabled").toArray(),
                 QJsonArray{"sessions"});
        // The line is in the slot, not in the strip of problems as well.
        QVERIFY(!HasProblem("no panel sessions.list"));
        QTRY_VERIFY_WITH_TIMEOUT(PanelOf(TERMINAL) != nullptr, TIMEOUT_MS);
    }

    void TheBannerTellsConnectingAndDisconnectedAndRetryIsOnlyForRefused() {
        QVERIFY(Boot(Daemon_->SocketPath()));
        auto* banner = Root()->findChild<QQuickItem*>("connectionBanner");
        auto* text = Root()->findChild<QQuickItem*>("connectionText");
        auto* retry = Root()->findChild<QQuickItem*>("retryButton");
        QVERIFY(banner != nullptr && text != nullptr && retry != nullptr);
        QCOMPARE(Connection(), QString("connecting"));
        QVERIFY(banner->isVisible());
        QCOMPARE(text->property("text").toString(),
                 QString("Connecting to roostd…"));
        QVERIFY(!retry->isVisible());

        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("disconnected"),
                                  TIMEOUT_MS);
        QVERIFY(banner->isVisible());
        const QString disconnected = text->property("text").toString();
        QVERIFY2(
            disconnected.startsWith("Disconnected from roostd, reconnecting."),
            qPrintable(disconnected));
        QVERIFY(disconnected.size() >
                QString("Disconnected from roostd, reconnecting.").size());
        QVERIFY(!retry->isVisible());
    }

    // The banner is heard when it says something new: the loss of roostd
    // politely, a refusal at once.
    void TheBannerIsAnnouncedWhenItChanges() {
        const roost::testing::Announcements announced;
        QVERIFY(Boot(Daemon_->SocketPath()));
        auto* text = Root()->findChild<QQuickItem*>("connectionText");
        QVERIFY(text != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("disconnected"),
                                  TIMEOUT_MS);
        const QString disconnected = text->property("text").toString();
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(disconnected),
                                 TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(disconnected),
                 QAccessible::AnnouncementPoliteness::Polite);
    }

    // What the banner says when the window is made is read from the screen,
    // not announced; the change after it is.
    void TheBannerOfTheStartIsNotAnnounced() {
        const roost::testing::Announcements announced;
        QVERIFY(Boot(Daemon_->SocketPath()));
        auto* text = Root()->findChild<QQuickItem*>("connectionText");
        QVERIFY(text != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("disconnected"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            announced.Texts().contains(text->property("text").toString()),
            TIMEOUT_MS);

        QVERIFY(!announced.Texts().contains("Connecting to roostd…"));
    }

    // One text twice in a list of the strip is said once.
    void AProblemTwiceInOneListIsAnnouncedOnce() {
        const roost::testing::Announcements announced;
        QVERIFY(Boot(Daemon_->SocketPath()));
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("disconnected"),
                                  TIMEOUT_MS);
        const QString first = "Test problem one";

        QVERIFY(Root()->setProperty("problems", QStringList{first, first}));

        QVERIFY(StripHas(first));
        QCOMPARE(announced.CountOf(first), 1);
    }

    // The list of the strip is built again at each change and goes empty for
    // a moment when roostd reconnects: a text that was announced is not said
    // again when it is back, for the life of the window; a new text is.
    void AProblemThatIsBackAfterAGapIsNotAnnouncedAgain() {
        const roost::testing::Announcements announced;
        QVERIFY(Boot(Daemon_->SocketPath()));
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("disconnected"),
                                  TIMEOUT_MS);
        const QString first = "Test problem one";
        const QString second = "Test problem two";
        QVERIFY(Root()->setProperty("problems", QStringList{first}));
        QCOMPARE(announced.CountOf(first), 1);

        QVERIFY(Root()->setProperty("problems", QStringList{}));
        QVERIFY(!StripHas(first));
        QVERIFY(Root()->setProperty("problems", QStringList{first}));
        QVERIFY(StripHas(first));
        QCOMPARE(announced.CountOf(first), 1);

        QVERIFY(Root()->setProperty("problems", QStringList{first, second}));
        QCOMPARE(announced.CountOf(second), 1);
        QCOMPARE(announced.CountOf(first), 1);
    }

    void ARefusalIsAnnouncedAtOnce() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        roost::testing::RefusingServer server;
        QVERIFY(server.Listen(dir.filePath("old.sock")));
        const roost::testing::Announcements announced;
        QVERIFY(Boot(dir.filePath("old.sock")));
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("refused"), TIMEOUT_MS);
        const QString refusal = Root()
                                    ->findChild<QQuickItem*>("connectionText")
                                    ->property("text")
                                    .toString();
        QVERIFY(!refusal.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(refusal),
                                 TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(refusal),
                 QAccessible::AnnouncementPoliteness::Assertive);
    }

    // A problem is announced when it enters the strip, once: the strip builds
    // its list again when another problem comes, and the first is not said
    // again. The refusal of a font is one of them.
    void AProblemOfTheStripIsAnnouncedOnce() {
        QTest::failOnWarning(roost::testing::WarningFilter());
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("roost: keymap.json is ignored: it is not "
                               "JSON: "));
        const roost::testing::Announcements announced;
        QVERIFY(BootWithKeymap("not json at all"));
        QTRY_VERIFY_WITH_TIMEOUT(
            StripHas("keymap.json is ignored: it is not JSON: "), TIMEOUT_MS);
        QString keymap;
        for (const QString& problem : ShownProblems()) {
            if (problem.contains("keymap.json is ignored")) {
                keymap = problem;
            }
        }
        QVERIFY(!keymap.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(keymap),
                                 TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(keymap),
                 QAccessible::AnnouncementPoliteness::Assertive);

        const QString font = "Terminal font size was not saved: no room";
        QVERIFY(QMetaObject::invokeMethod(
            Root(), "refuseFont", Q_ARG(QVariant, font),
            Q_ARG(QVariant, Root()->property("terminalFontSize"))));
        QVERIFY(StripHas(font));
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(font), TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(font),
                 QAccessible::AnnouncementPoliteness::Assertive);
        // The list was built again for the font, in the same step.
        QCOMPARE(announced.CountOf(keymap), 1);
    }

    void ARefusalWithoutDataHasNoVersionsAndKeepsTheRestartHint() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        roost::testing::RefusingServer server;
        server.SetOmitData(true);
        QVERIFY(server.Listen(dir.filePath("old.sock")));
        QVERIFY(Boot(dir.filePath("old.sock")));
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("refused"), TIMEOUT_MS);
        const QString message =
            Root()->property("connectionMessage").toString();
        // The versions part is the one Shell appends: "(roostd: protocol ...".
        QVERIFY2(!message.contains("this window"), qPrintable(message));
        QVERIFY2(!message.contains("(roostd: protocol"), qPrintable(message));
        QVERIFY2(message.endsWith(". Restart roostd, then press Retry."),
                 qPrintable(message));
        for (const QString& type : {LIST, TERMINAL}) {
            QCOMPARE(ErrorOf(type), QString("roostd refused the connection"));
        }
    }

    // A window without the slots of the two panel types cannot become ready by
    // waiting: CheckReadiness fails and names both.
    void AWindowWithoutPanelSlotsFailsTheReadinessCheck() {
        QVERIFY(Daemon_->IsValid());
        Api_ = std::make_unique<api::Api>();
        Engine_ = std::make_unique<QQmlApplicationEngine>();
        Singleton_ =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(Singleton_ != nullptr);
        Singleton_->setApi(*Api_);
        Natives_ = std::make_unique<roost::sdk_host::NativePlugins>(*Api_);
        Loader_ = std::make_unique<PluginLoader>(*Engine_, Api_->Plugins(),
                                                 *Singleton_, *Natives_);
        QObject bareRoot;
        Shell_ = std::make_unique<Shell>(bareRoot, *Loader_, *Api_,
                                         Daemon_->SocketPath());
        const Shell::Readiness readiness = Shell_->CheckReadiness();
        QVERIFY(readiness.Failed);
        QVERIFY2(readiness.Reason.contains("the window has no panel "
                                           "sessions.list") &&
                     readiness.Reason.contains("the window has no panel "
                                               "terminal.view"),
                 qPrintable(readiness.Reason));
    }
};

QTEST_MAIN(ShellTest)
#include "shell_test.moc"
