// The settings page of the notifications plugin (plugins/notifications/qml/
// NotificationsSettings.qml, the category "Notifications" of the settings
// window): the real roostd with the real plugin (its page and its backend), the
// real window and its page, key presses and clicks. What the page writes is
// read back from the document of the plugin through the socket, and the
// commands of the user are small bash lines that write into the directory of
// the test. The real settings of the user are never read: ROOST_CONFIG is the
// directory of roostd's own temporary tree.

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/theme.hpp"
#include "roost/controls_style.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/settings_pages.hpp"

using namespace roost;
using namespace roost::api_test;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

const QString PLUGIN = QStringLiteral("notifications");
const QString CATEGORY = QStringLiteral("plugin:notifications");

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

QJsonArray Events(const QStringList& names) {
    QJsonArray events;
    for (const QString& name : names) {
        events.append(name);
    }
    return events;
}

}  // namespace

// One window of roost: its own Api (a connection to roostd), engine, loader and
// the settings window with its pages.
struct NotificationsWindow {
    std::unique_ptr<api::Api> Api = std::make_unique<api::Api>();
    std::unique_ptr<QQmlEngine> Engine = std::make_unique<QQmlEngine>();
    RoostSingleton* Singleton = nullptr;
    roost::sdk_host::NativePlugins Natives{*Api};
    std::unique_ptr<PluginLoader> Loader;
    std::unique_ptr<QObject> Object;
    std::unique_ptr<SettingsPages> Pages;

    ~NotificationsWindow() {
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
        return ::FindAll(Window()->contentItem(), name);
    }
};

class NotificationsSettingsTest : public QObject {
    Q_OBJECT

private:
    // A window against roostd, on the category of the plugin; null if it could
    // not be made.
    std::unique_ptr<NotificationsWindow> OpenWindow() {
        auto window = std::make_unique<NotificationsWindow>();
        QSignalSpy connected(window->Api.get(), &api::Api::Connected);
        window->Singleton = window->Engine->singletonInstance<RoostSingleton*>(
            "Roost.Api", "Roost");
        if (window->Singleton == nullptr) {
            return nullptr;
        }
        window->Singleton->setApi(*window->Api);
        window->Api->Connect(Daemon_->SocketPath());
        if (connected.isEmpty() && !connected.wait(TIMEOUT_MS)) {
            return nullptr;
        }
        if (!QTest::qWaitFor([&] { return window->Api->Plugins().IsLoaded(); },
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
        const QVariant target = QVariantMap{{"plugin", PLUGIN}};
        if (!QMetaObject::invokeMethod(window->Object.get(), "open",
                                       Q_ARG(QVariant, target))) {
            return nullptr;
        }
        return window;
    }

    static QStringList CategoryTitles(const NotificationsWindow& window) {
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

    // The page is there, shown and laid out.
    static bool PageIsReady(const NotificationsWindow& window) {
        const QQuickItem* page = window.Find("pluginSettings");
        const QQuickItem* add = window.Find("addCommand");
        return page != nullptr && page->isVisible() && add != nullptr &&
               add->width() > 0 && add->height() > 0;
    }

    static QQuickItem* Focused(const NotificationsWindow& window) {
        return window.Window()->activeFocusItem();
    }

    static QString FocusedName(const NotificationsWindow& window) {
        const QQuickItem* focused = Focused(window);
        return focused == nullptr ? QString() : focused->objectName();
    }

    // The rows of the commands, top to bottom.
    static QList<QQuickItem*> Rows(const NotificationsWindow& window) {
        QList<QQuickItem*> rows = window.FindAll("commandRow");
        std::ranges::sort(rows, [](const QQuickItem* a, const QQuickItem* b) {
            return a->mapToScene(QPointF()).y() < b->mapToScene(QPointF()).y();
        });
        return rows;
    }

    // The control of the name in the row at `index`, null for none.
    static QQuickItem* InRow(const NotificationsWindow& window, int index,
                             const QString& name) {
        const QList<QQuickItem*> rows = Rows(window);
        return index < rows.size() ? FindItem(rows.at(index), name) : nullptr;
    }

    // What a user does to a control: reaches it (Tab, which scrolls the page to
    // it) and clicks its middle. `find` is called again after each wait: a
    // document that arrives makes rows anew.
    static void Click(const NotificationsWindow& window,
                      const std::function<QQuickItem*()>& find) {
        QTRY_VERIFY_WITH_TIMEOUT(
            find() != nullptr && find()->isVisible() && find()->isEnabled() &&
                find()->width() > 0 && find()->height() > 0,
            TIMEOUT_MS);
        // A document that has just arrived moves its rows at the polish of the
        // next frame: a click before it lands where the control was.
        QSignalSpy frame(window.Window(), &QQuickWindow::frameSwapped);
        window.Window()->update();
        QVERIFY(frame.wait(TIMEOUT_MS));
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
        QTRY_VERIFY_WITH_TIMEOUT(
            scroll
                ->mapRectToScene(
                    QRectF(0, 0, scroll->width(), scroll->height()))
                .contains(middle()),
            TIMEOUT_MS);
        QTest::mouseClick(window.Window(), Qt::LeftButton, Qt::NoModifier,
                          middle().toPoint());
    }

    static void ClickNamed(const NotificationsWindow& window,
                           const QString& name) {
        Click(window, [&] { return window.Find(name); });
    }

    static void ClickInRow(const NotificationsWindow& window, int index,
                           const QString& name) {
        Click(window, [&] { return InRow(window, index, name); });
    }

    static void TypeText(QQuickWindow* window, const QString& text) {
        for (const QChar ch : text) {
            QTest::keyClick(window, ch.toLatin1());
        }
    }

    // The document of the plugin as roostd has it, read through the socket.
    QJsonObject Document() const {
        const QFuture<rpc::Result> read = Reader_->Store().Get(PLUGIN);
        if (!WaitFor(read) || !read.result()) {
            return {};
        }
        return read.result()->toObject().value("document").toObject();
    }

    QJsonObject Settings() const {
        return Document().value("settings").toObject();
    }

    // What another program, or a hand edit, writes to the document.
    bool Patch(const QJsonObject& patch) const {
        const QFuture<rpc::Result> writing =
            Reader_->Store().Patch(PLUGIN, patch);
        return WaitFor(writing) && writing.result();
    }

    bool PutCommands(const QJsonArray& commands) const {
        return Patch({{"settings", QJsonObject{{"commands", commands}}}});
    }

    QString Path(const QString& name) const { return Work_->filePath(name); }

    // The text of a command of the user that writes a file of the test.
    QString WriteFile(const QString& name) const {
        return QStringLiteral("echo written > '%1'").arg(Path(name));
    }

    // The page has shown `count` commands.
    static bool ShowsRows(const NotificationsWindow& window, int count) {
        const QList<QQuickItem*> rows = Rows(window);
        return rows.size() == count &&
               std::ranges::all_of(rows, [](const QQuickItem* row) {
                   return row->width() > 0 && row->height() > 0;
               });
    }

    static QString TextIn(const NotificationsWindow& window, int index,
                          const QString& name) {
        const QQuickItem* item = InRow(window, index, name);
        return item == nullptr ? QString() : item->property("text").toString();
    }

    // The window on the page, the commands that the user has already; `shown`
    // is how many rows it makes of them (all, unless some are no commands).
    std::unique_ptr<NotificationsWindow> OpenWithCommands(
        const QJsonArray& commands, int shown = -1) {
        if (!commands.isEmpty() && !PutCommands(commands)) {
            return nullptr;
        }
        auto window = OpenWindow();
        if (window == nullptr ||
            !QTest::qWaitFor([&] { return PageIsReady(*window); },
                             TIMEOUT_MS) ||
            !QTest::qWaitFor(
                [&] {
                    return ShowsRows(
                        *window,
                        shown >= 0 ? shown : static_cast<int>(commands.size()));
                },
                TIMEOUT_MS)) {
            return nullptr;
        }
        return window;
    }

    // The programs of the native commands, each in bin/ of the test directory:
    // it writes its arguments, one a line, to <name>.args and its stdin to
    // <name>.stdin.
    bool MakeStubs() const {
        const QString bin = Work_->filePath("bin");
        if (!QDir().mkpath(bin)) {
            return false;
        }
        for (const QString& name :
             {"osascript", "notify-send", "afplay", "canberra-gtk-play"}) {
            QFile file(bin + "/" + name);
            if (!file.open(QIODevice::WriteOnly)) {
                return false;
            }
            file.write(QStringLiteral(
                           "#!/bin/bash\nprintf '%s\\n' \"$@\" > '%1.args'\n"
                           "cat > '%1.stdin'\n")
                           .arg(Work_->filePath(name))
                           .toUtf8());
            if (!file.setPermissions(QFileDevice::ReadOwner |
                                     QFileDevice::WriteOwner |
                                     QFileDevice::ExeOwner)) {
                return false;
            }
        }
        return true;
    }

    // What a stub was given, empty until it has run.
    QStringList StubArgs(const QString& name) const {
        QFile file(Path(name + ".args"));
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        return QString::fromUtf8(file.readAll()).split('\n');
    }

    // The user chooses what Add command adds (`kind` is "banner", "sound" or
    // "custom") and clicks it.
    static void AddKind(const NotificationsWindow& window,
                        const QString& kind) {
        ClickNamed(window, "addKind" + kind);
        ClickNamed(window, "addCommand");
    }

    // The user adds a row with an empty command.
    static void AddCustom(const NotificationsWindow& window) {
        AddKind(window, "custom");
    }

    // The banner of this platform: the command that the field shows as its
    // placeholder and that "Native banner" adds.
    static QString PlatformBanner() {
#ifdef Q_OS_MACOS
        return QStringLiteral(
            "osascript -e 'on run argv' -e 'display notification (item 1 of "
            "argv) with title (item 2 of argv)' -e 'end run' "
            "\"$ROOST_MESSAGE\" \"$ROOST_SESSION_TITLE\"");
#else
        return QStringLiteral("notify-send -- \"$ROOST_MESSAGE\"");
#endif
    }

    // The sound of this platform: what "Native sound" adds.
    static QString PlatformSound() {
#ifdef Q_OS_MACOS
        return QStringLiteral("afplay /System/Library/Sounds/Glass.aiff");
#else
        return QStringLiteral("canberra-gtk-play -i message");
#endif
    }

    // What the field of a "Custom" command shows while it is empty.
    static QString WebhookExample() {
        return QStringLiteral(
            "curl -sS -m 5 -X POST -H 'Content-Type: application/json' --fail "
            "--data-binary @- https://example.com/hook");
    }

private slots:
    void initTestCase() { roost::SelectControlsStyle(); }

    void init() {
        // The backend gets the environment of roostd: only what the fixture
        // sets of ROOST_* reaches it, whatever the runner has.
        Scrubbed_.clear();
        ScrubbedNames_.clear();
        for (const QString& name :
             QProcessEnvironment::systemEnvironment().keys()) {
            if (name.startsWith("ROOST_") && name != "ROOST_TEST_SNAPSHOTS") {
                ScrubbedNames_.append(name.toUtf8());
            }
        }
        for (const QByteArray& name : ScrubbedNames_) {
            Scrubbed_.push_back(std::make_unique<testing::ScopedEnv>(
                name.constData(), std::nullopt));
        }
        Work_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Work_->isValid());
        Daemon_ = std::make_unique<testing::RoostdProcess>();
        QVERIFY(Daemon_->IsValid());
        Config_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_CONFIG", Daemon_->ConfigPath().toUtf8());
        QVERIFY(QDir().mkpath(Daemon_->PluginsPath()));
        QVERIFY(QFile::link(NOTIFICATIONS_PLUGIN_DIR,
                            Daemon_->PluginsPath() + "/notifications"));
        // The programs that the native commands of the page run are stubs that
        // write what they were given: the examples run for real, and nothing
        // shows a banner, plays a sound or reaches the network.
        QVERIFY(MakeStubs());
        Path_ = std::make_unique<testing::ScopedEnv>(
            "PATH",
            (Work_->filePath("bin") + ":" + qEnvironmentVariable("PATH"))
                .toUtf8());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        Reader_ = std::make_unique<api::Api>();
        QSignalSpy connected(Reader_.get(), &api::Api::Connected);
        Reader_->Connect(Daemon_->SocketPath());
        QVERIFY(connected.wait(TIMEOUT_MS) || !connected.isEmpty());
        // The backend has started and read its document when it answers a
        // command: Test is then not refused for a backend that is not there.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const QFuture<rpc::Result> ran = Reader_->Commands().Run(
                    "notifications.test", QJsonObject{});
                return WaitFor(ran) && ran.result();
            }(),
            TIMEOUT_MS);
    }

    void cleanup() {
        Reader_.reset();
        Daemon_.reset();
        Path_.reset();
        Config_.reset();
        Work_.reset();
        Scrubbed_.clear();
    }

    // The category is in the list, after the built-in ones, and the page shows
    // what the backend takes for an empty document.
    void TheCategoryShowsTheDefaultsOfAnEmptyDocument() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(
            CategoryTitles(*window),
            (QStringList{"Appearance", "Keys", "Updates", "Notifications"}),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        QCOMPARE(window->Object->property("shownKey").toString(), CATEGORY);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("desktopSwitch")->property("checked").toBool(),
            TIMEOUT_MS);
        QVERIFY(window->Find("blockedSwitch")->property("checked").toBool());
        QVERIFY(!window->Find("doneSwitch")->property("checked").toBool());
        QVERIFY(window->Find("failedSwitch")->property("checked").toBool());
        QVERIFY(Rows(*window).isEmpty());
        // Nothing is written by looking.
        QVERIFY(Document().isEmpty());
    }

    // The switches write the key that was changed, and keep the rest.
    void TheSwitchesWriteTheDocument() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        ClickNamed(*window, "desktopSwitch");
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("desktop"),
                                  QJsonValue(false), TIMEOUT_MS);
        ClickNamed(*window, "doneSwitch");
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("events").toArray(),
                                  Events({"blocked", "done", "failed"}),
                                  TIMEOUT_MS);
        // The key on the switch that has the keyboard toggles it too.
        window->Find("blockedSwitch")->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window->Window(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("events").toArray(),
                                  Events({"done", "failed"}), TIMEOUT_MS);
        QCOMPARE(Settings().value("desktop"), QJsonValue(false));
    }

    // Add command makes a row with a free name and the keyboard on its name;
    // the name and the command are typed, Enter writes each; Remove takes the
    // command out.
    void AddACommandTypeItAndRemoveIt() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        AddCustom(*window);
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 0, "commandName"), QString("command 1"));
        QTRY_COMPARE_WITH_TIMEOUT(Focused(*window),
                                  InRow(*window, 0, "commandName"), TIMEOUT_MS);
        // A second one is "command 2".
        AddCustom(*window);
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 2), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 1, "commandName"), QString("command 2"));
        ClickInRow(*window, 1, "commandRemove");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);

        // The name has the keyboard and is all selected: typing replaces it.
        InRow(*window, 0, "commandName")->forceActiveFocus(Qt::TabFocusReason);
        QMetaObject::invokeMethod(InRow(*window, 0, "commandName"),
                                  "selectAll");
        TypeText(window->Window(), "phone");
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QCOMPARE(FocusedName(*window), QString("commandRun"));
        TypeText(window->Window(), "echo hi");
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(
            Settings().value("commands").toArray(),
            (QJsonArray{
                QJsonObject{{"name", "phone"},
                            {"run", "echo hi"},
                            {"events", Events({"blocked", "done", "failed"})},
                            {"enabled", true}}}),
            TIMEOUT_MS);

        ClickInRow(*window, 0, "commandRemove");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 0), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("commands").toArray(),
                                  QJsonArray{}, TIMEOUT_MS);
        // The keyboard is not lost with the row.
        QCOMPARE(FocusedName(*window), QString("addCommand"));
    }

    // The checkboxes of the events and the switch of a command are written with
    // the whole list; a command that stores no events shows all three.
    void TheEventsAndTheSwitchOfACommandAreWritten() {
        auto window =
            OpenWithCommands({QJsonObject{{"name", "all"}, {"run", "true"}},
                              QJsonObject{{"name", "one"},
                                          {"run", "true"},
                                          {"events", Events({"done"})},
                                          {"enabled", false}}});
        QVERIFY(window);
        for (const QString& name : {"commandBlocked", "commandDone",
                                    "commandFailed", "commandEnabled"}) {
            QVERIFY(InRow(*window, 0, name)->property("checked").toBool());
        }
        QVERIFY(
            !InRow(*window, 1, "commandBlocked")->property("checked").toBool());
        QVERIFY(InRow(*window, 1, "commandDone")->property("checked").toBool());
        QVERIFY(
            !InRow(*window, 1, "commandEnabled")->property("checked").toBool());
        ClickInRow(*window, 0, "commandFailed");
        ClickInRow(*window, 1, "commandEnabled");
        QTRY_COMPARE_WITH_TIMEOUT(
            Settings().value("commands").toArray(),
            (QJsonArray{QJsonObject{{"name", "all"},
                                    {"run", "true"},
                                    {"events", Events({"blocked", "done"})},
                                    {"enabled", true}},
                        QJsonObject{{"name", "one"},
                                    {"run", "true"},
                                    {"events", Events({"done"})},
                                    {"enabled", true}}}),
            TIMEOUT_MS);
    }

    // Test runs the command and the row shows how it went: the exit code, and
    // the stderr of a command that failed.
    void TestRunsTheCommandAndShowsTheResult() {
        auto window = OpenWithCommands(
            {QJsonObject{{"name", "touch"}, {"run", WriteFile("made")}},
             QJsonObject{{"name", "fail"}, {"run", "echo oops >&2; exit 3"}}});
        QVERIFY(window);
        QVERIFY(TextIn(*window, 0, "commandResult").isEmpty());

        ClickInRow(*window, 0, "commandTest");
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(Path("made")), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            QRegularExpression(QStringLiteral(R"(^exit 0 · \d\d:\d\d$)"))
                .match(TextIn(*window, 0, "commandResult"))
                .hasMatch(),
            TIMEOUT_MS);
        // The button is back for another run.
        QTRY_VERIFY_WITH_TIMEOUT(InRow(*window, 0, "commandTest")->isEnabled(),
                                 TIMEOUT_MS);

        ClickInRow(*window, 1, "commandTest");
        QTRY_VERIFY_WITH_TIMEOUT(
            QRegularExpression(QStringLiteral(R"(^exit 3 · \d\d:\d\d$)"))
                .match(TextIn(*window, 1, "commandResult"))
                .hasMatch(),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextIn(*window, 1, "commandStderr"),
                                  QString("oops"), TIMEOUT_MS);
        // The other row has its own result.
        QVERIFY(TextIn(*window, 0, "commandResult").startsWith("exit 0"));
    }

    // A command that a signal killed shows how it ended: no exit code.
    void ACommandKilledBySignalShowsAsCrashed() {
        auto window = OpenWithCommands(
            {QJsonObject{{"name", "broken"}, {"run", "kill -9 $$"}}});
        QVERIFY(window);
        ClickInRow(*window, 0, "commandTest");
        QTRY_VERIFY_WITH_TIMEOUT(
            QRegularExpression(QStringLiteral(R"(^crashed · \d\d:\d\d$)"))
                .match(TextIn(*window, 0, "commandResult"))
                .hasMatch(),
            TIMEOUT_MS);
    }

    // A name that another command has, or an empty one, is refused with the
    // reason; the old name stays and nothing is written.
    void ADuplicateOrEmptyNameIsRefused() {
        const QJsonArray commands{
            QJsonObject{{"name", "first"}, {"run", "true"}},
            QJsonObject{{"name", "second"}, {"run", "true"}}};
        auto window = OpenWithCommands(commands);
        QVERIFY(window);
        const QJsonArray before = Settings().value("commands").toArray();

        QQuickItem* name = InRow(*window, 1, "commandName");
        name->forceActiveFocus(Qt::TabFocusReason);
        QMetaObject::invokeMethod(name, "selectAll");
        TypeText(window->Window(), "first");
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(
            TextIn(*window, 1, "commandProblem"),
            QString("A command named \"first\" exists already."), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 1, "commandName"), QString("second"));

        QMetaObject::invokeMethod(name, "selectAll");
        QTest::keyClick(window->Window(), Qt::Key_Delete);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(TextIn(*window, 1, "commandProblem"),
                                  QString("The name is empty."), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 1, "commandName"), QString("second"));

        // The barrier: the write of a switch comes after whatever the refused
        // edits would have written.
        ClickNamed(*window, "desktopSwitch");
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("desktop"),
                                  QJsonValue(false), TIMEOUT_MS);
        QCOMPARE(Settings().value("commands").toArray(), before);
        // A good name takes the message away.
        name->forceActiveFocus(Qt::TabFocusReason);
        QMetaObject::invokeMethod(name, "selectAll");
        TypeText(window->Window(), "third");
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(TextIn(*window, 1, "commandProblem").isEmpty(),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Settings()
                                      .value("commands")
                                      .toArray()
                                      .at(1)
                                      .toObject()
                                      .value("name"),
                                  QJsonValue("third"), TIMEOUT_MS);
    }

    // A second writer changes the document while a field is being edited: the
    // page takes the change and the typed text stays.
    void AnotherWriterDoesNotTakeTheTextOfAFieldBeingEdited() {
        auto window =
            OpenWithCommands({QJsonObject{{"name", "one"}, {"run", "true"}},
                              QJsonObject{{"name", "two"}, {"run", "true"}}});
        QVERIFY(window);
        QQuickItem* run = InRow(*window, 0, "commandRun");
        run->forceActiveFocus(Qt::TabFocusReason);
        QMetaObject::invokeMethod(run, "selectAll");
        TypeText(window->Window(), "mine");

        QVERIFY(PutCommands({QJsonObject{{"name", "one"}, {"run", "theirs"}},
                             QJsonObject{{"name", "two"}, {"run", "theirs"}}}));
        QTRY_COMPARE_WITH_TIMEOUT(TextIn(*window, 1, "commandRun"),
                                  QString("theirs"), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 0, "commandRun"), QString("mine"));
        QCOMPARE(Focused(*window), run);
    }

    // A field that has the keyboard but was not typed in follows the document;
    // when the keyboard leaves it, it does not write its old text over what
    // another writer put there.
    void AFocusedFieldThatWasNotEditedFollowsTheDocument() {
        auto window =
            OpenWithCommands({QJsonObject{{"name", "one"}, {"run", "before"}}});
        QVERIFY(window);
        QQuickItem* run = InRow(*window, 0, "commandRun");
        run->forceActiveFocus(Qt::TabFocusReason);

        QVERIFY(PutCommands({QJsonObject{{"name", "one"}, {"run", "theirs"}}}));
        QTRY_COMPARE_WITH_TIMEOUT(TextIn(*window, 0, "commandRun"),
                                  QString("theirs"), TIMEOUT_MS);
        QCOMPARE(Focused(*window), run);

        // The keyboard leaves the field, which is not an edit.
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QVERIFY(Focused(*window) != run);
        // The barrier: a write of a switch is after whatever the field wrote.
        ClickNamed(*window, "desktopSwitch");
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("desktop"),
                                  QJsonValue(false), TIMEOUT_MS);
        QCOMPARE(Settings()
                     .value("commands")
                     .toArray()
                     .at(0)
                     .toObject()
                     .value("run"),
                 QJsonValue("theirs"));
    }

    // A row is its command: when another writer removes the first command, the
    // row of the second stays the second, with the text typed in it, and the
    // end of that edit writes to the second command.
    void RowsKeepTheirCommandWhenAnotherWriterRemovesAnother() {
        const QJsonObject first{{"name", "first"}, {"run", "true"}};
        const QJsonObject second{{"name", "second"}, {"run", "true"}};
        auto window = OpenWithCommands({first, second});
        QVERIFY(window);
        QQuickItem* run = InRow(*window, 1, "commandRun");
        run->forceActiveFocus(Qt::TabFocusReason);
        QMetaObject::invokeMethod(run, "selectAll");
        TypeText(window->Window(), "mine");

        QVERIFY(PutCommands({second}));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 0, "commandName"), QString("second"));
        QCOMPARE(TextIn(*window, 0, "commandRun"), QString("mine"));
        QCOMPARE(Focused(*window), InRow(*window, 0, "commandRun"));

        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(
            Settings().value("commands").toArray(),
            (QJsonArray{
                QJsonObject{{"name", "second"},
                            {"run", "mine"},
                            {"events", Events({"blocked", "done", "failed"})},
                            {"enabled", true}}}),
            TIMEOUT_MS);

        // A command that another writer adds gets its row, in its place.
        QVERIFY(
            PutCommands({QJsonObject{{"name", "zero"}, {"run", "true"}},
                         QJsonObject{{"name", "second"}, {"run", "mine"}}}));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 2), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TextIn(*window, 0, "commandName"),
                                  QString("zero"), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 1, "commandRun"), QString("mine"));
    }

    // A row that was added is on the page only: nothing is written before it
    // has a command, then the command is written with its name and events.
    void ACommandIsWrittenWhenItHasACommand() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        AddCustom(*window);
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 0, "commandUnsaved"),
                 QString("Not saved until it has a command"));
        QVERIFY(!InRow(*window, 0, "commandTest")->isEnabled());

        // The name is edited and an event is switched off: still not written.
        QCOMPARE(FocusedName(*window), QString("commandName"));
        TypeText(window->Window(), "phone");
        QTest::keyClick(window->Window(), Qt::Key_Return);
        ClickInRow(*window, 0, "commandDone");
        // The barrier: a write of a switch is after whatever they would write.
        ClickNamed(*window, "desktopSwitch");
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("desktop"),
                                  QJsonValue(false), TIMEOUT_MS);
        QVERIFY(!Settings().contains("commands"));

        InRow(*window, 0, "commandRun")->forceActiveFocus(Qt::TabFocusReason);
        TypeText(window->Window(), "echo hi");
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(
            Settings().value("commands").toArray(),
            (QJsonArray{QJsonObject{{"name", "phone"},
                                    {"run", "echo hi"},
                                    {"events", Events({"blocked", "failed"})},
                                    {"enabled", true}}}),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            TextIn(*window, 0, "commandUnsaved").isEmpty() &&
                InRow(*window, 0, "commandTest")->isEnabled(),
            TIMEOUT_MS);

        // A row that never had a command is removed without a write.
        AddCustom(*window);
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 2), TIMEOUT_MS);
        ClickInRow(*window, 1, "commandRemove");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);
        QCOMPARE(Settings().value("commands").toArray().size(), 1);
    }

    // Test pressed right after the command was typed runs it: the backend knows
    // the command by the time the button is back.
    void TestRightAfterTheCommandWasTypedRunsIt() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        AddCustom(*window);
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);
        InRow(*window, 0, "commandRun")->forceActiveFocus(Qt::TabFocusReason);
        TypeText(window->Window(), WriteFile("fresh"));
        QTest::keyClick(window->Window(), Qt::Key_Return);
        ClickInRow(*window, 0, "commandTest");
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(Path("fresh")), TIMEOUT_MS);
        QVERIFY(TextIn(*window, 0, "commandTestError").isEmpty());
    }

    // What the page does not understand stays in the document: the keys of a
    // command, the events it does not know, the items that are no commands.
    void WhatThePageDoesNotKnowIsKept() {
        auto window = OpenWithCommands(
            {QJsonObject{{"name", "mine"},
                         {"run", "true"},
                         {"events", Events({"done", "bogus"})},
                         {"extra", QJsonObject{{"keep", 5}}}},
             QJsonValue(7), QJsonObject{{"name", "other"}, {"run", "true"}},
             QJsonValue(QStringLiteral("text"))},
            2);
        QVERIFY(window);
        ClickInRow(*window, 0, "commandEnabled");
        QTRY_COMPARE_WITH_TIMEOUT(Settings()
                                      .value("commands")
                                      .toArray()
                                      .at(0)
                                      .toObject()
                                      .value("enabled"),
                                  QJsonValue(false), TIMEOUT_MS);
        const QJsonArray commands = Settings().value("commands").toArray();
        QCOMPARE(commands.size(), 4);
        QCOMPARE(commands.at(0).toObject(),
                 (QJsonObject{{"name", "mine"},
                              {"run", "true"},
                              {"events", Events({"done", "bogus"})},
                              {"enabled", false},
                              {"extra", QJsonObject{{"keep", 5}}}}));
        QCOMPARE(commands.at(1), QJsonValue(7));
        QCOMPARE(commands.at(2).toObject().value("name"), QJsonValue("other"));
        QCOMPARE(commands.at(3), QJsonValue(QStringLiteral("text")));
    }

    // Return on a button of the page clicks it once, not twice.
    void ReturnOnAButtonClicksItOnce() {
        auto window = OpenWithCommands({QJsonObject{
            {"name", "loud"}, {"run", "printf 'a\nb\nc\nd\ne\n' >&2"}}});
        QVERIFY(window);
        // "Show all" toggles: twice would leave it as it was.
        ClickInRow(*window, 0, "commandTest");
        QTRY_VERIFY_WITH_TIMEOUT(
            InRow(*window, 0, "commandStderrToggle") != nullptr &&
                InRow(*window, 0, "commandStderrToggle")->isVisible(),
            TIMEOUT_MS);
        InRow(*window, 0, "commandStderrToggle")
            ->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QCOMPARE(TextIn(*window, 0, "commandStderrToggle"),
                 QString("Show less"));
        QTest::keyClick(window->Window(), Qt::Key_Enter);
        QCOMPARE(TextIn(*window, 0, "commandStderrToggle"),
                 QString("Show all"));

        // Add command adds one row.
        window->Find("addCommand")->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QCOMPARE(Rows(*window).size(), 2);
    }

    // After Remove the keyboard goes to the name of the row that took its
    // place, to the previous one for the last, to Add command for none.
    void RemoveMovesTheKeyboardToANeighbourRow() {
        auto window =
            OpenWithCommands({QJsonObject{{"name", "a"}, {"run", "true"}},
                              QJsonObject{{"name", "b"}, {"run", "true"}},
                              QJsonObject{{"name", "c"}, {"run", "true"}}});
        QVERIFY(window);
        ClickInRow(*window, 1, "commandRemove");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 2), TIMEOUT_MS);
        QCOMPARE(Focused(*window), InRow(*window, 1, "commandName"));
        QCOMPARE(TextIn(*window, 1, "commandName"), QString("c"));
        ClickInRow(*window, 1, "commandRemove");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);
        QCOMPARE(Focused(*window), InRow(*window, 0, "commandName"));
    }

    // Tab goes through every control of a row, in reading order, and on to the
    // choice of what to add and the button below.
    void TabReachesTheControlsOfACommandRow() {
        auto window =
            OpenWithCommands({QJsonObject{{"name", "one"}, {"run", "true"}}});
        QVERIFY(window);
        InRow(*window, 0, "commandName")->forceActiveFocus(Qt::TabFocusReason);
        QStringList seen{FocusedName(*window)};
        for (int i = 0; i < 9; ++i) {
            QTest::keyClick(window->Window(), Qt::Key_Tab);
            seen.append(FocusedName(*window));
        }
        QCOMPARE(seen,
                 (QStringList{"commandName", "commandRun", "commandBlocked",
                              "commandDone", "commandFailed", "commandEnabled",
                              "commandTest", "commandRemove", "addKindbanner",
                              "addCommand"}));
        // Shift+Tab goes back the same way.
        QTest::keyClick(window->Window(), Qt::Key_Tab, Qt::ShiftModifier);
        QCOMPARE(FocusedName(*window), QString("addKindbanner"));
    }

    // The list under the help names the variables that the backend sets: a
    // command that prints its environment shows its ROOST_* names but the
    // three of roostd, and each is on the page, none is on it that the backend
    // does not set.
    void TheVariablesOnThePageAreTheOnesTheBackendSets() {
        auto window = OpenWithCommands({QJsonObject{
            {"name", "env"}, {"run", "env > '" + Path("env") + "'"}}});
        QVERIFY(window);
        ClickInRow(*window, 0, "commandTest");
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(Path("env")), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            QRegularExpression(QStringLiteral(R"(^exit 0 )"))
                .match(TextIn(*window, 0, "commandResult"))
                .hasMatch(),
            TIMEOUT_MS);
        QFile file(Path("env"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        // What roostd gives every backend is not of the contract of a
        // command: the socket, the folder of the plugins and the config.
        const QSet<QString> notOfTheContract{
            "ROOST_SOCKET", "ROOST_PLUGINS_PATH", "ROOST_CONFIG"};
        QSet<QString> set;
        for (const QByteArray& line : file.readAll().split('\n')) {
            const QString name =
                QString::fromUtf8(line.left(line.indexOf('=')));
            if (name.startsWith("ROOST_") && !notOfTheContract.contains(name)) {
                set.insert(name);
            }
        }
        QVERIFY(set.contains("ROOST_MESSAGE"));

        QSet<QString> listed;
        for (const QQuickItem* item : window->FindAll("variableName")) {
            listed.insert(item->property("text").toString());
        }
        QCOMPARE(listed, set);
        QCOMPARE(window->FindAll("variableName").size(), set.size());
    }

    // The variables are folded until asked for, and the fold is reached and
    // opened with the keyboard.
    void TheListOfVariablesUnfoldsFromTheKeyboard() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        QVERIFY(!window->Find("variablesList")->isVisible());
        QVERIFY(window->Find("variablesSafety")->isVisible());

        // Tab from the last switch of the events comes to the fold.
        window->Find("failedSwitch")->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QCOMPARE(FocusedName(*window), QString("variablesToggle"));
        QTest::keyClick(window->Window(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("variablesList")->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(window->Find("variablesJson")->isVisible());
        QCOMPARE(FocusedName(*window), QString("variablesToggle"));
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Find("variablesList")->isVisible(),
                                 TIMEOUT_MS);
    }

    // The field of a command that has no text shows the banner of the platform;
    // the field of a custom one that was added shows the webhook.
    void TheFieldOfACommandShowsItsPlaceholder() {
        auto window = OpenWithCommands({QJsonObject{{"name", "mine"}}});
        QVERIFY(window);
        QCOMPARE(InRow(*window, 0, "commandRun")
                     ->property("placeholderText")
                     .toString(),
                 PlatformBanner());
        AddCustom(*window);
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 2), TIMEOUT_MS);
        QCOMPARE(InRow(*window, 1, "commandRun")
                     ->property("placeholderText")
                     .toString(),
                 WebhookExample());
        QCOMPARE(InRow(*window, 0, "commandRun")
                     ->property("placeholderText")
                     .toString(),
                 PlatformBanner());
    }

    // The names of the variables stand in a column as wide as its widest name
    // in its font, not as a number of pixels.
    void TheColumnOfTheNamesIsAsWideAsTheWidestName() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        ClickNamed(*window, "variablesToggle");
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("variablesList")->isVisible(),
                                 TIMEOUT_MS);
        const QList<QQuickItem*> names = window->FindAll("variableName");
        QVERIFY(!names.isEmpty());
        double widest = 0;
        for (const QQuickItem* item : names) {
            widest =
                std::max(widest, item->property("contentWidth").toDouble());
        }
        QVERIFY(widest > 0);
        for (const QQuickItem* item : names) {
            QTRY_COMPARE_WITH_TIMEOUT(item->width(), std::ceil(widest),
                                      TIMEOUT_MS);
        }
    }

    // What to add is a group of radio buttons: the first is chosen, arrows move
    // the choice and the keyboard with it, Space chooses the one that has the
    // keyboard, Tab enters on the chosen one and leaves the group.
    void TheChoiceOfWhatToAddIsARadioGroup() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        const auto chosen = [&] {
            QStringList keys;
            for (const char* key : {"banner", "sound", "custom"}) {
                if (window->Find(QString("addKind") + key)
                        ->property("selected")
                        .toBool()) {
                    keys.append(key);
                }
            }
            return keys;
        };
        QCOMPARE(chosen(), QStringList{"banner"});
        QCOMPARE(window->Find("addKindbanner")->property("text").toString(),
                 QString("Native banner"));
        QCOMPARE(window->Find("addKindsound")->property("text").toString(),
                 QString("Native sound"));
        QCOMPARE(window->Find("addKindcustom")->property("text").toString(),
                 QString("Custom"));

        window->Find("addKindbanner")->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window->Window(), Qt::Key_Right);
        QCOMPARE(chosen(), QStringList{"sound"});
        QCOMPARE(FocusedName(*window), QString("addKindsound"));
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QCOMPARE(chosen(), QStringList{"custom"});
        QCOMPARE(FocusedName(*window), QString("addKindcustom"));
        // The ends wrap.
        QTest::keyClick(window->Window(), Qt::Key_Right);
        QCOMPARE(chosen(), QStringList{"banner"});
        QTest::keyClick(window->Window(), Qt::Key_Left);
        QCOMPARE(chosen(), QStringList{"custom"});
        QTest::keyClick(window->Window(), Qt::Key_Up);
        QCOMPARE(chosen(), QStringList{"sound"});

        // Tab leaves the group at once: to the button, and Shift+Tab comes back
        // to the chosen one, not to a neighbour.
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QCOMPARE(FocusedName(*window), QString("addCommand"));
        QTest::keyClick(window->Window(), Qt::Key_Tab, Qt::ShiftModifier);
        QCOMPARE(FocusedName(*window), QString("addKindsound"));

        // Space chooses the one that has the keyboard.
        window->Find("addKindcustom")->forceActiveFocus(Qt::TabFocusReason);
        QCOMPARE(chosen(), QStringList{"sound"});
        QTest::keyClick(window->Window(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(chosen(), QStringList{"custom"}, TIMEOUT_MS);

        // A click chooses too, and nothing is added by choosing.
        ClickNamed(*window, "addKindbanner");
        QCOMPARE(chosen(), QStringList{"banner"});
        QCOMPARE(Rows(*window).size(), 0);
    }

    // Each choice adds its row: the command of the platform for a native one,
    // that is written when the field is left; an empty one for "Custom", that
    // is not written before it has a command. A name that is taken gets a
    // number.
    void EachChoiceAddsItsRow() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        QVERIFY(Patch({{"settings", QJsonObject{{"desktop", true}}}}));

        // Native banner is chosen at the start.
        ClickNamed(*window, "addCommand");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 0, "commandName"), QString("banner"));
        QCOMPARE(TextIn(*window, 0, "commandRun"), PlatformBanner());
        QCOMPARE(FocusedName(*window), QString("commandRun"));
        // Not written yet: the row is as typed and not finished.
        QCOMPARE(TextIn(*window, 0, "commandUnsaved"),
                 QString("Saved when you leave the field"));
        QVERIFY(!InRow(*window, 0, "commandTest")->isEnabled());
        QVERIFY(!Settings().contains("commands"));
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(
            Settings().value("commands").toArray(),
            (QJsonArray{
                QJsonObject{{"name", "banner"},
                            {"run", PlatformBanner()},
                            {"events", Events({"blocked", "done", "failed"})},
                            {"enabled", true}}}),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(TextIn(*window, 0, "commandUnsaved").isEmpty(),
                                 TIMEOUT_MS);

        AddKind(*window, "sound");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 2), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 1, "commandName"), QString("sound"));
        QCOMPARE(TextIn(*window, 1, "commandRun"), PlatformSound());
        QCOMPARE(FocusedName(*window), QString("commandRun"));
        // Leaving by Tab writes too.
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("commands").toArray().size(),
                                  2, TIMEOUT_MS);
        QCOMPARE(Settings()
                     .value("commands")
                     .toArray()
                     .at(1)
                     .toObject()
                     .value("run")
                     .toString(),
                 PlatformSound());

        // The name of a banner that is there is followed by a number.
        AddKind(*window, "banner");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 3), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 2, "commandName"), QString("banner 2"));
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("commands").toArray().size(),
                                  3, TIMEOUT_MS);

        // Custom: an empty row with the webhook as the hint, the keyboard on
        // the name, nothing written.
        AddKind(*window, "custom");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 4), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 3, "commandName"), QString("command 1"));
        QCOMPARE(TextIn(*window, 3, "commandRun"), QString());
        QCOMPARE(InRow(*window, 3, "commandRun")
                     ->property("placeholderText")
                     .toString(),
                 WebhookExample());
        QCOMPARE(FocusedName(*window), QString("commandName"));
        QCOMPARE(TextIn(*window, 3, "commandUnsaved"),
                 QString("Not saved until it has a command"));
        QVERIFY(!InRow(*window, 3, "commandTest")->isEnabled());
        QVERIFY(Patch({{"settings", QJsonObject{{"desktop", false}}}}));
        QCOMPARE(Settings().value("commands").toArray().size(), 3);
    }

    // Test on the rows that the native choices made runs the command of the
    // platform (its programs are the stubs of the test directory), with the
    // message of a test in the variables and the JSON on stdin.
    void TestRunsTheNativeCommands() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        for (const int i : {0, 1}) {
            AddKind(*window, i == 0 ? "banner" : "sound");
            QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, i + 1), TIMEOUT_MS);
            QTest::keyClick(window->Window(), Qt::Key_Return);
            QTRY_COMPARE_WITH_TIMEOUT(
                Settings().value("commands").toArray().size(), i + 1,
                TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(
                InRow(*window, i, "commandTest")->isEnabled(), TIMEOUT_MS);
        }
#ifdef Q_OS_MACOS
        const QString banner = "osascript";
        const QString sound = "afplay";
#else
        const QString banner = "notify-send";
        const QString sound = "canberra-gtk-play";
#endif
        ClickInRow(*window, 0, "commandTest");
        QTRY_VERIFY_WITH_TIMEOUT(!StubArgs(banner).isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            TextIn(*window, 0, "commandResult").startsWith("exit 0"),
            TIMEOUT_MS);
        ClickInRow(*window, 1, "commandTest");
        QTRY_VERIFY_WITH_TIMEOUT(!StubArgs(sound).isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            TextIn(*window, 1, "commandResult").startsWith("exit 0"),
            TIMEOUT_MS);
        const QString message = QStringLiteral("Test notification from roost");
#ifdef Q_OS_MACOS
        const QStringList mac = StubArgs("osascript");
        QCOMPARE(mac.size(), 9);
        QCOMPARE(mac.at(6), message);
        QCOMPARE(StubArgs("afplay"),
                 (QStringList{"/System/Library/Sounds/Glass.aiff", QString()}));
#else
        QCOMPARE(StubArgs("notify-send"),
                 (QStringList{"--", message, QString()}));
        QCOMPARE(StubArgs("canberra-gtk-play"),
                 (QStringList{"-i", "message", QString()}));
#endif
        QFile body(Path(banner + ".stdin"));
        QVERIFY(body.open(QIODevice::ReadOnly));
        const QJsonObject json =
            QJsonDocument::fromJson(body.readAll()).object();
        QCOMPARE(json.value("event").toString(), QString("test"));
        QCOMPARE(json.value("message").toString(), message);
    }

    // Pictures of the page for a person to look at, with ROOST_TEST_SNAPSHOTS
    // set to a directory: in the light theme and in a dark one, a command that
    // has run and failed on show.
    void SnapshotsOfThePage() {
        auto window = OpenWithCommands(
            {QJsonObject{{"name", "phone"},
                         {"run", "echo \"$ROOST_MESSAGE\""},
                         {"events", Events({"blocked", "failed"})}},
             QJsonObject{{"name", "broken"},
                         {"run", "echo 'no such device' >&2; exit 3"}}});
        QVERIFY(window);
        ClickInRow(*window, 0, "commandTest");
        ClickInRow(*window, 1, "commandTest");
        QTRY_VERIFY_WITH_TIMEOUT(
            TextIn(*window, 0, "commandResult").startsWith("exit 0") &&
                TextIn(*window, 1, "commandResult").startsWith("exit 3"),
            TIMEOUT_MS);
        window->Window()->resize(900, 760);
        QVERIFY(testing::SaveSnapshot(window->Window(), "light"));
        QVERIFY(window->Singleton->theme()->load(DarkTheme()));
        QVERIFY(testing::SaveSnapshot(window->Window(), "dark"));
    }

private:
    // The tokens that a dark theme sets over the default one.
    static QJsonObject DarkTheme() {
        return {{"windowBackground", "#14181d"},
                {"windowText", "#e6ebf0"},
                {"controlBackground", "#1a2027"},
                {"inputBackground", "#10141a"},
                {"panelBackground", "#1b2128"},
                {"text", "#e6ebf0"},
                {"textStrong", "#ffffff"},
                {"textSecondary", "#a9b6c4"},
                {"textMuted", "#97a5b5"},
                {"selection", "#2c4a7a"},
                {"warning", "#f0b45a"},
                {"error", "#ff8a8f"},
                {"canvas", "#14181d"},
                {"surface", "#1b2128"},
                {"line", "#2f3944"},
                {"selectedBackground", "#22324d"},
                {"focus", "#7fb0ff"},
                {"primary", "#4f86e6"},
                {"primaryHover", "#6a9aee"},
                {"hoverBackground", "#232b34"},
                {"primaryText", "#0b1220"}};
    }

    std::unique_ptr<QTemporaryDir> Work_;
    std::unique_ptr<testing::RoostdProcess> Daemon_;
    std::unique_ptr<testing::ScopedEnv> Config_;
    std::unique_ptr<testing::ScopedEnv> Path_;
    QByteArrayList ScrubbedNames_;
    std::vector<std::unique_ptr<testing::ScopedEnv>> Scrubbed_;
    std::unique_ptr<api::Api> Reader_;
};

QTEST_MAIN(NotificationsSettingsTest)
#include "notifications_settings_test.moc"
