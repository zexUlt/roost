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
#include <QQmlProperty>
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
#include "helpers/announcements.hpp"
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
using roost::testing::Announcements;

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

    // The players of the sound of the platform: stubs that do nothing.
    bool PutPlayers() const {
        const QString bin = Path("bin");
        if (!QDir().mkpath(bin)) {
            return false;
        }
        for (const QString& player : {"afplay", "canberra-gtk-play"}) {
            QFile file(bin + "/" + player);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
                file.write("#!/bin/sh\nexit 0\n") < 0 ||
                !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                                     QFile::ExeOwner)) {
                return false;
            }
        }
        return true;
    }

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

    // The line with Undo is on the page and shown: false while there is no
    // such item (the page makes it only for a command that was removed).
    static bool UndoLineShown(const NotificationsWindow& window) {
        const QQuickItem* line = window.Find("commandUndoLine");
        return line != nullptr && line->isVisible();
    }

    // The line with Undo is laid out between the cards of the rows `above`
    // and `below` (-1: no card on that side).
    static bool UndoLineBetween(const NotificationsWindow& window, int above,
                                int below) {
        const QQuickItem* line = window.Find("commandUndoLine");
        const QList<QQuickItem*> cards = Rows(window);
        if (line == nullptr || above >= cards.size() || below >= cards.size()) {
            return false;
        }
        const qreal top = line->mapToScene(QPointF()).y();
        const qreal bottom = line->mapToScene(QPointF(0, line->height())).y();
        return (above < 0 ||
                top >= cards.at(above)
                           ->mapToScene(QPointF(0, cards.at(above)->height()))
                           .y()) &&
               (below < 0 ||
                bottom <= cards.at(below)->mapToScene(QPointF()).y());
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

    // The banner of this platform: the command that the field of a command
    // shows while it is empty.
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
        // Whatever a case does, a player that is run is a stub.
        QVERIFY(PutPlayers());
        Path_ = std::make_unique<testing::ScopedEnv>(
            "PATH", Path("bin").toUtf8() + ":" + qgetenv("PATH"));
        Daemon_ = std::make_unique<testing::RoostdProcess>();
        QVERIFY(Daemon_->IsValid());
        Config_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_CONFIG", Daemon_->ConfigPath().toUtf8());
        QVERIFY(QDir().mkpath(Daemon_->PluginsPath()));
        QVERIFY(QFile::link(NOTIFICATIONS_PLUGIN_DIR,
                            Daemon_->PluginsPath() + "/notifications"));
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
        Config_.reset();
        Path_.reset();
        Work_.reset();
        Scrubbed_.clear();
    }

    // The category is in the list, after the built-in ones, and the page shows
    // what the backend takes for an empty document.
    void TheCategoryShowsTheDefaultsOfAnEmptyDocument() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(CategoryTitles(*window),
                                  (QStringList{"Appearance", "Keys", "Updates",
                                               "Plugins", "Notifications"}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        QCOMPARE(window->Object->property("shownKey").toString(), CATEGORY);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("bannerBox")->property("checked").toBool(),
            TIMEOUT_MS);
        // How: the banner and the commands on, the sound off.
        QVERIFY(!window->Find("soundBox")->property("checked").toBool());
        QVERIFY(window->Find("customBox")->property("checked").toBool());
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
        ClickNamed(*window, "bannerBox");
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

    // "How" is three checkboxes in the order of the page; each writes its own
    // key, with one patch: the keys of the document are those that were
    // clicked, one more after each click, and the others stay as they were.
    void TheBoxesOfHowWriteTheirKeysOneByOne() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        ClickNamed(*window, "bannerBox");
        QTRY_COMPARE_WITH_TIMEOUT(Settings(), (QJsonObject{{"desktop", false}}),
                                  TIMEOUT_MS);
        ClickNamed(*window, "soundBox");
        QTRY_COMPARE_WITH_TIMEOUT(
            Settings(), (QJsonObject{{"desktop", false}, {"sound", true}}),
            TIMEOUT_MS);
        // The key on the box that has the keyboard toggles it too.
        window->Find("customBox")->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window->Window(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(
            Settings(),
            (QJsonObject{
                {"desktop", false}, {"sound", true}, {"custom", false}}),
            TIMEOUT_MS);
        // And back: the boxes are as the document is.
        ClickNamed(*window, "bannerBox");
        ClickNamed(*window, "soundBox");
        QTRY_COMPARE_WITH_TIMEOUT(
            Settings(),
            (QJsonObject{
                {"desktop", true}, {"sound", false}, {"custom", false}}),
            TIMEOUT_MS);
        QVERIFY(window->Find("bannerBox")->property("checked").toBool());
        QVERIFY(!window->Find("soundBox")->property("checked").toBool());
        QVERIFY(!window->Find("customBox")->property("checked").toBool());
    }

    // The boxes follow what another writer puts in the document.
    void TheBoxesFollowTheDocument() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        QVERIFY(Patch({{"settings", QJsonObject{{"desktop", false},
                                                {"sound", true},
                                                {"custom", false}}}}));
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Find("bannerBox")->property("checked").toBool() &&
                window->Find("soundBox")->property("checked").toBool() &&
                !window->Find("customBox")->property("checked").toBool(),
            TIMEOUT_MS);
        // A value that is no boolean is the default.
        QVERIFY(Patch({{"settings", QJsonObject{{"desktop", "no"},
                                                {"sound", "yes"},
                                                {"custom", 0}}}}));
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("bannerBox")->property("checked").toBool() &&
                !window->Find("soundBox")->property("checked").toBool() &&
                window->Find("customBox")->property("checked").toBool(),
            TIMEOUT_MS);
    }

    // The boxes are stacked, one under the other, with their left edge where
    // the switches of the events have theirs.
    void TheBoxesOfHowAreStackedAndAlignedWithTheSwitches() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        const auto left = [&](const QString& name) {
            QQuickItem* item = window->Find(name);
            const auto* indicator =
                item == nullptr
                    ? nullptr
                    : item->property("indicator").value<QQuickItem*>();
            return indicator == nullptr ? -1.0
                                        : indicator->mapToScene(QPointF()).x();
        };
        const auto top = [&](const QString& name) {
            QQuickItem* item = window->Find(name);
            return item == nullptr ? -1.0 : item->mapToScene(QPointF()).y();
        };
        QVERIFY(left("blockedSwitch") > 0);
        for (const QString name : {"bannerBox", "soundBox", "customBox"}) {
            QCOMPARE(left(name), left("blockedSwitch"));
        }
        QVERIFY(top("failedSwitch") < top("bannerBox"));
        QVERIFY(top("bannerBox") < top("soundBox"));
        QVERIFY(top("soundBox") < top("customBox"));
        QVERIFY(top("customBox") < top("addCommand"));
    }

    // Tab goes through the page in reading order: the events, the three boxes
    // of "How", the fold of the variables.
    void TabGoesFromTheEventsThroughTheBoxesToTheVariables() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        window->Find("blockedSwitch")->forceActiveFocus(Qt::TabFocusReason);
        QStringList seen{FocusedName(*window)};
        for (int i = 0; i < 6; ++i) {
            QTest::keyClick(window->Window(), Qt::Key_Tab);
            seen.append(FocusedName(*window));
        }
        QCOMPARE(seen, (QStringList{"blockedSwitch", "doneSwitch",
                                    "failedSwitch", "bannerBox", "soundBox",
                                    "customBox", "variablesToggle"}));
    }

    // The fold of the variables is a link: the keyboard on it draws the ring
    // of `focus` outside it with a gap of 2 px (as a button does), not a border
    // of its own.
    void TheLinkHasTheRingOfTheFocusOutsideIt() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        window->Find("customBox")->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(window->Window(), Qt::Key_Tab);
        QQuickItem* link = window->Find("variablesToggle");
        QVERIFY(link != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(link->hasActiveFocus(), TIMEOUT_MS);
        const Theme* theme = window->Singleton->theme();
        auto* ring = link->findChild<QQuickItem*>("focusRing");
        QVERIFY(ring != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(ring->isVisible(), TIMEOUT_MS);
        QCOMPARE(QQmlProperty(ring, "border.width").read().toInt(),
                 theme->cursorRingWidth());
        QCOMPARE(QQmlProperty(ring, "border.color").read().value<QColor>(),
                 theme->focus());
        const QRectF inner =
            link->mapRectToScene(QRectF(0, 0, link->width(), link->height()));
        const QRectF outer =
            ring->mapRectToScene(QRectF(0, 0, ring->width(), ring->height()));
        const qreal grow = 2 + theme->cursorRingWidth();
        QCOMPARE(outer, inner.adjusted(-grow, -grow, grow, grow));
    }

    // The list of the commands and "Add command" are below the boxes while
    // "Custom commands" is checked, and gone while it is not; the commands
    // stay in the document, and come back as they were.
    void TheCommandListShowsOnlyWhileCustomIsChecked() {
        auto window = OpenWithCommands(
            {QJsonObject{{"name", "one"}, {"run", WriteFile("one")}},
             QJsonObject{{"name", "two"}, {"run", WriteFile("two")}}});
        QVERIFY(window);
        const auto top = [&](const QString& name) {
            return window->Find(name)->mapToScene(QPointF()).y();
        };
        const QStringList block{"commandsHeading", "commandsHelp",
                                "variablesToggle", "variablesSafety",
                                "addCommand"};
        for (const QString& name : block) {
            QVERIFY2(window->Find(name)->isVisible(), qPrintable(name));
            QVERIFY2(top(name) > top("customBox"), qPrintable(name));
        }
        for (const QQuickItem* row : Rows(*window)) {
            QVERIFY(row->isVisible());
            QVERIFY(row->mapToScene(QPointF()).y() > top("customBox"));
        }
        QVERIFY(top("addCommand") > top("customBox"));

        ClickNamed(*window, "customBox");
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("custom"), QJsonValue(false),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Find("addCommand")->isVisible(),
                                 TIMEOUT_MS);
        for (const QString& name : block) {
            QVERIFY2(!window->Find(name)->isVisible(), qPrintable(name));
        }
        // The "How" group stays.
        QVERIFY(window->Find("bannerBox")->isVisible());
        QVERIFY(window->Find("customBox")->isVisible());
        QCOMPARE(window->FindAll("commandRow").size(), 2);
        for (const QQuickItem* row : window->FindAll("commandRow")) {
            QVERIFY(!row->isVisible());
        }
        QCOMPARE(Settings().value("commands").toArray().size(), 2);

        ClickNamed(*window, "customBox");
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("custom"), QJsonValue(true),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("addCommand")->isVisible() &&
                window->Find("commandsHeading")->isVisible() &&
                ShowsRows(*window, 2),
            TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 0, "commandName"), QString("one"));
        QCOMPARE(TextIn(*window, 1, "commandName"), QString("two"));
    }

    // A document that has "custom": false opens with the list hidden.
    void ADocumentWithCustomOffOpensWithNoList() {
        QVERIFY(Patch(
            {{"settings", QJsonObject{{"custom", false},
                                      {"commands", QJsonArray{QJsonObject{
                                                       {"name", "one"},
                                                       {"run", "true"}}}}}}}));
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("customBox") != nullptr &&
                window->Find("customBox")->isVisible() &&
                window->Find("customBox")->width() > 0 &&
                !window->Find("customBox")->property("checked").toBool() &&
                window->Find("addCommand") != nullptr &&
                window->FindAll("commandRow").size() == 1,
            TIMEOUT_MS);
        for (const QString name :
             {"addCommand", "commandsHeading", "commandsHelp",
              "variablesToggle", "variablesSafety"}) {
            QVERIFY2(!window->Find(name)->isVisible(), qPrintable(name));
        }
        QVERIFY(!window->FindAll("commandRow").first()->isVisible());
    }

    // "Add command" puts the new row under the others.
    void ANewCommandRowIsAtTheBottomOfTheList() {
        auto window = OpenWithCommands(
            {QJsonObject{{"name", "one"}, {"run", WriteFile("one")}},
             QJsonObject{{"name", "two"}, {"run", WriteFile("two")}}});
        QVERIFY(window);
        ClickNamed(*window, "addCommand");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 3), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 0, "commandName"), QString("one"));
        QCOMPARE(TextIn(*window, 1, "commandName"), QString("two"));
        QCOMPARE(TextIn(*window, 2, "commandName"), QString("command 1"));
        // Written, it stays at the bottom, in the page and in the document.
        QTRY_COMPARE_WITH_TIMEOUT(FocusedName(*window), QString("commandName"),
                                  TIMEOUT_MS);
        InRow(*window, 2, "commandRun")->forceActiveFocus(Qt::TabFocusReason);
        TypeText(window->Window(), "true");
        QTest::keyClick(window->Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("commands").toArray().size(),
                                  3, TIMEOUT_MS);
        QCOMPARE(Settings()
                     .value("commands")
                     .toArray()
                     .at(2)
                     .toObject()
                     .value("name"),
                 QJsonValue("command 1"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 3), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 2, "commandName"), QString("command 1"));
    }

    // Add command makes a row with a free name and the keyboard on its name;
    // the name and the command are typed, Enter writes each; Remove takes the
    // command out.
    void AddACommandTypeItAndRemoveIt() {
        auto window = OpenWindow();
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        ClickNamed(*window, "addCommand");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 0, "commandName"), QString("command 1"));
        QTRY_COMPARE_WITH_TIMEOUT(Focused(*window),
                                  InRow(*window, 0, "commandName"), TIMEOUT_MS);
        // A second one is "command 2".
        ClickNamed(*window, "addCommand");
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

    // A label stands nearer its own box than the next one: the gap to the next
    // box is at least twice the gap inside one.
    void TheGapBetweenEventBoxesIsWiderThanInsideOne() {
        auto window =
            OpenWithCommands({QJsonObject{{"name", "all"}, {"run", "true"}}});
        QVERIFY(window);
        QQuickItem* blocked = InRow(*window, 0, "commandBlocked");
        QQuickItem* done = InRow(*window, 0, "commandDone");
        QVERIFY(blocked != nullptr && done != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(blocked->width() > 0 && done->width() > 0,
                                 TIMEOUT_MS);
        const auto markOf = [](QQuickItem* box) {
            return box->property("indicator").value<QQuickItem*>();
        };
        const auto* label =
            blocked->property("contentItem").value<QQuickItem*>();
        QVERIFY(label != nullptr);
        const qreal inside =
            label
                ->mapToScene(
                    QPointF(label->property("leftPadding").toReal(), 0))
                .x() -
            markOf(blocked)
                ->mapToScene(QPointF(markOf(blocked)->width(), 0))
                .x();
        const qreal between =
            markOf(done)->mapToScene(QPointF(0, 0)).x() -
            blocked->mapToScene(QPointF(blocked->width(), 0)).x();
        QVERIFY2(
            between >= 2 * inside,
            qPrintable(
                QString("between %1, inside %2").arg(between).arg(inside)));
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
        // What the command wrote is not markup.
        for (const char* name : {"commandProblem", "commandStderr"}) {
            QCOMPARE(InRow(*window, 1, name)->property("textFormat").toInt(),
                     static_cast<int>(Qt::PlainText));
        }
        // The other row has its own result.
        QVERIFY(TextIn(*window, 0, "commandResult").startsWith("exit 0"));
    }

    // Test stays on while the command runs (a disabled button drops the
    // keyboard to the window): the press of the keyboard that starts it
    // leaves the keyboard on the button, and a second press runs nothing.
    void TestKeepsTheKeyboardWhileTheCommandRuns() {
        const QString go = Path("go");
        const QString runs = Path("runs");
        auto window = OpenWithCommands({QJsonObject{
            {"name", "slow"},
            {"run", QStringLiteral("echo started >> '%1.started'; "
                                   "while [ ! -e '%2' ]; do sleep 0.05; done; "
                                   "echo x >> '%3'")
                        .arg(runs, go, runs)}}});
        QVERIFY(window);
        QQuickItem* const test = InRow(*window, 0, "commandTest");
        QVERIFY(test != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(test->isVisible() && test->isEnabled(),
                                 TIMEOUT_MS);
        test->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(test->hasActiveFocus(), TIMEOUT_MS);

        QTest::keyClick(window->Window(), Qt::Key_Space);
        // The command is running: it has written its first line.
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(runs + ".started"), TIMEOUT_MS);
        QVERIFY(test->isEnabled());
        // The button says that the test runs, and keeps the keyboard.
        QTRY_COMPARE_WITH_TIMEOUT(test->property("text").toString(),
                                  QString("Testing\u2026"), TIMEOUT_MS);
        QCOMPARE(window->Window()->activeFocusItem(), test);
        QTest::keyClick(window->Window(), Qt::Key_Space);
        QCOMPARE(window->Window()->activeFocusItem(), test);

        // Let it end: one run, one line, and the result is on the row.
        QFile release(go);
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_VERIFY_WITH_TIMEOUT(
            TextIn(*window, 0, "commandResult").startsWith("exit 0"),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(test->property("text").toString(),
                                  QString("Test"), TIMEOUT_MS);
        QFile made(runs);
        QVERIFY(made.open(QIODevice::ReadOnly));
        QCOMPARE(made.readAll(), QByteArray("x\n"));
        QFile started(runs + ".started");
        QVERIFY(started.open(QIODevice::ReadOnly));
        QCOMPARE(started.readAll(), QByteArray("started\n"));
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
        ClickNamed(*window, "bannerBox");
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

    // The reason of a refused name and the result of a test run are heard
    // when they appear: the keyboard is on the field or the button.
    void TheProblemAndTheResultOfACommandAreAnnounced() {
        auto window = OpenWithCommands(
            {QJsonObject{{"name", "first"}, {"run", "true"}},
             QJsonObject{{"name", "second"}, {"run", "true"}}});
        QVERIFY(window);
        const Announcements announced;

        QQuickItem* name = InRow(*window, 1, "commandName");
        name->forceActiveFocus(Qt::TabFocusReason);
        QMetaObject::invokeMethod(name, "selectAll");
        TypeText(window->Window(), "first");
        QTest::keyClick(window->Window(), Qt::Key_Return);
        const QString problem =
            QString("A command named \"first\" exists already.");
        QTRY_COMPARE_WITH_TIMEOUT(TextIn(*window, 1, "commandProblem"), problem,
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(problem),
                                 TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(problem),
                 QAccessible::AnnouncementPoliteness::Assertive);

        ClickInRow(*window, 0, "commandTest");
        QTRY_VERIFY_WITH_TIMEOUT(
            TextIn(*window, 0, "commandResult").startsWith("exit 0"),
            TIMEOUT_MS);
        const QString result = TextIn(*window, 0, "commandResult");
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(result),
                                 TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(result),
                 QAccessible::AnnouncementPoliteness::Polite);
    }

    // The same refusal again, with the same words, is a refusal again: heard
    // again, though the line did not change.
    void ASecondRefusalOfTheSameNameIsAnnouncedAgain() {
        auto window = OpenWithCommands(
            {QJsonObject{{"name", "first"}, {"run", "true"}},
             QJsonObject{{"name", "second"}, {"run", "true"}}});
        QVERIFY(window);
        const Announcements announced;
        const QString problem =
            QString("A command named \"first\" exists already.");

        for (int attempt = 1; attempt <= 2; ++attempt) {
            QQuickItem* name = InRow(*window, 1, "commandName");
            name->forceActiveFocus(Qt::TabFocusReason);
            QMetaObject::invokeMethod(name, "selectAll");
            TypeText(window->Window(), "first");
            QTest::keyClick(window->Window(), Qt::Key_Return);
            QTRY_COMPARE_WITH_TIMEOUT(TextIn(*window, 1, "commandProblem"),
                                      problem, TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(announced.CountOf(problem), attempt,
                                      TIMEOUT_MS);
        }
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
        ClickNamed(*window, "bannerBox");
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
        ClickNamed(*window, "addCommand");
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
        ClickNamed(*window, "bannerBox");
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
        ClickNamed(*window, "addCommand");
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
        ClickNamed(*window, "addCommand");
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

    // The user is on a control (reached by Tab, which is what gives it the
    // keyboard here) and presses a key.
    static void PressOn(const NotificationsWindow& window,
                        const std::function<QQuickItem*()>& find, Qt::Key key) {
        QTRY_VERIFY_WITH_TIMEOUT(find() != nullptr && find()->isVisible() &&
                                     find()->isEnabled() && find()->width() > 0,
                                 TIMEOUT_MS);
        find()->forceActiveFocus(Qt::TabFocusReason);
        QCOMPARE(Focused(window), find());
        QTest::keyClick(window.Window(), key);
    }

    static QJsonObject Command(const QString& name, const QString& run) {
        return QJsonObject{{"name", name},
                           {"run", run},
                           {"events", Events({"blocked", "done"})},
                           {"enabled", true},
                           {"keptByThePage", name}};
    }

    // Remove acts at once and offers the way back (19-ux.md, "Опасные
    // действия"): a line under the list with Undo, the keyboard on the row that
    // took the place; Undo by the keyboard puts the command back in its place
    // with every field it had, the ones the page does not know included.
    void RemoveActsAtOnceAndUndoPutsTheCommandBack() {
        const QJsonArray commands{Command("a", "true"), Command("b", "echo b"),
                                  Command("c", "true")};
        auto window = OpenWithCommands(commands);
        QVERIFY(window);
        QVERIFY(!UndoLineShown(*window));

        PressOn(
            *window, [&] { return InRow(*window, 1, "commandRemove"); },
            Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 2), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Settings().value("commands").toArray(),
            (QJsonArray{Command("a", "true"), Command("c", "true")}),
            TIMEOUT_MS);
        QVERIFY(UndoLineShown(*window));
        QVERIFY(window->Find("commandUndoText") != nullptr);
        QCOMPARE(window->Find("commandUndoText")->property("text").toString(),
                 QString("Command \"b\" removed"));
        QCOMPARE(Focused(*window), InRow(*window, 1, "commandName"));
        QCOMPARE(TextIn(*window, 1, "commandName"), QString("c"));

        // The line is where the command was: between the row above it and
        // the row that took its place, not under the list.
        QTRY_VERIFY_WITH_TIMEOUT(UndoLineBetween(*window, 0, 1), TIMEOUT_MS);

        // The keyboard is on the row that took the place; Undo is the control
        // before it: the user reaches it with Shift+Tab.
        QTest::keyClick(window->Window(), Qt::Key_Tab, Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(Focused(*window), window->Find("commandUndo"),
                                  TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 3), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("commands").toArray(),
                                  commands, TIMEOUT_MS);
        QCOMPARE(TextIn(*window, 1, "commandName"), QString("b"));
        QCOMPARE(TextIn(*window, 1, "commandRun"), QString("echo b"));
        QVERIFY(!UndoLineShown(*window));
        QCOMPARE(Focused(*window), InRow(*window, 1, "commandName"));
    }

    // The line does not fade, and the next change of the page ends it: a
    // command that was added meanwhile would meet the restored one by name.
    void TheUndoLineStaysUntilTheNextChange() {
        auto window =
            OpenWithCommands({Command("a", "true"), Command("b", "true")});
        QVERIFY(window);
        ClickInRow(*window, 0, "commandRemove");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);
        QVERIFY(UndoLineShown(*window));
        ClickInRow(*window, 0, "commandBlocked");
        QTRY_VERIFY_WITH_TIMEOUT(!UndoLineShown(*window), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("commands").toArray().size(),
                                  1, TIMEOUT_MS);
    }

    // The line is announced once for a removal: not again when the rows are
    // made anew (the line is made with its row), and Undo says nothing of it.
    void TheUndoLineIsAnnouncedOncePerRemoval() {
        auto window = OpenWithCommands(
            {Command("a", "true"), Command("b", "true"), Command("c", "true")});
        QVERIFY(window);
        const Announcements announced;
        ClickInRow(*window, 1, "commandRemove");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 2), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(UndoLineShown(*window), TIMEOUT_MS);
        // Only the line is counted: the window may say other things meanwhile
        // (a result of the update check that comes late, on Linux).
        const QString undo = "Command \"b\" removed, Undo is available";
        QVERIFY2(announced.CountOf(undo) == 1,
                 qPrintable(announced.Texts().join(QStringLiteral(" | "))));

        ClickNamed(*window, "commandUndo");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 3), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!UndoLineShown(*window), TIMEOUT_MS);
        QVERIFY2(announced.CountOf(undo) == 1,
                 qPrintable(announced.Texts().join(QStringLiteral(" | "))));
    }

    // The keyboard goes to the row above the removed one, and the line under
    // that row is the only way back: it is brought into view, also when the
    // row is taller than the view (the whole stderr of a run is shown) and
    // its bottom is below the visible part.
    void TheUndoLineIsBroughtIntoView() {
        auto window = OpenWithCommands(
            {QJsonObject{{"name", "loud"},
                         {"run",
                          "i=0; while [ $i -lt 40 ]; do echo line$i "
                          ">&2; i=$((i+1)); done"}},
             Command("b", "true")});
        QVERIFY(window);
        ClickInRow(*window, 0, "commandTest");
        QTRY_VERIFY_WITH_TIMEOUT(
            InRow(*window, 0, "commandStderrToggle") != nullptr &&
                InRow(*window, 0, "commandStderrToggle")->isVisible(),
            TIMEOUT_MS);
        ClickInRow(*window, 0, "commandStderrToggle");
        QQuickItem* scroll = window->Find("settingsScroll");
        QVERIFY(scroll != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            Rows(*window).at(0)->height() > scroll->height(), TIMEOUT_MS);
        ClickInRow(*window, 1, "commandRemove");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(UndoLineShown(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Find("commandUndo") != nullptr &&
                scroll
                    ->mapRectToScene(
                        QRectF(0, 0, scroll->width(), scroll->height()))
                    .contains(
                        window->Find("commandUndo")
                            ->mapRectToScene(QRectF(
                                0, 0, window->Find("commandUndo")->width(),
                                window->Find("commandUndo")->height()))),
            TIMEOUT_MS);
    }

    // The first command's line is above the list, the last one's under it.
    void TheUndoLineIsWhereTheFirstAndTheLastCommandWere() {
        auto window = OpenWithCommands(
            {Command("a", "true"), Command("b", "true"), Command("c", "true")});
        QVERIFY(window);
        ClickInRow(*window, 0, "commandRemove");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 2), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(UndoLineShown(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(UndoLineBetween(*window, -1, 0), TIMEOUT_MS);
        // The next change ends it; the last command goes now.
        ClickInRow(*window, 1, "commandRemove");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(UndoLineShown(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(UndoLineBetween(*window, 0, -1), TIMEOUT_MS);
    }

    // A change of the commands that this page did not write ends the offer:
    // Undo would put the removed command back by its name over the change, or
    // beside a command that took the name.
    void TheUndoLineGoesWhenAnotherWriterChangesTheCommands() {
        auto window = OpenWithCommands(
            {Command("a", "true"), Command("b", "true"), Command("c", "true")});
        QVERIFY(window);
        ClickInRow(*window, 1, "commandRemove");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 2), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Settings().value("commands").toArray().size(),
                                  2, TIMEOUT_MS);
        // The page's own write and its answer do not end it.
        QTRY_VERIFY_WITH_TIMEOUT(UndoLineShown(*window), TIMEOUT_MS);
        QJsonArray changed = Settings().value("commands").toArray();
        changed.append(Command("b", "echo other"));
        QVERIFY(PutCommands(changed));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 3), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!UndoLineShown(*window), TIMEOUT_MS);
        QCOMPARE(Settings().value("commands").toArray(), changed);
    }

    // A row with no command typed holds nothing to give back: no line.
    void ARowThatHoldsNothingIsRemovedWithoutAnOffer() {
        auto window = OpenWithCommands({});
        QVERIFY(window);
        QTRY_VERIFY_WITH_TIMEOUT(PageIsReady(*window), TIMEOUT_MS);
        ClickNamed(*window, "addCommand");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 1), TIMEOUT_MS);
        ClickInRow(*window, 0, "commandRemove");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 0), TIMEOUT_MS);
        QVERIFY(!UndoLineShown(*window));
    }

    // Tab goes through every control of a row, in reading order, and on to the
    // button below.
    void TabReachesTheControlsOfACommandRow() {
        auto window =
            OpenWithCommands({QJsonObject{{"name", "one"}, {"run", "true"}}});
        QVERIFY(window);
        InRow(*window, 0, "commandName")->forceActiveFocus(Qt::TabFocusReason);
        QStringList seen{FocusedName(*window)};
        for (int i = 0; i < 8; ++i) {
            QTest::keyClick(window->Window(), Qt::Key_Tab);
            seen.append(FocusedName(*window));
        }
        QCOMPARE(seen,
                 (QStringList{"commandName", "commandRun", "commandBlocked",
                              "commandDone", "commandFailed", "commandEnabled",
                              "commandTest", "commandRemove", "addCommand"}));
        // Shift+Tab goes back the same way.
        QTest::keyClick(window->Window(), Qt::Key_Tab, Qt::ShiftModifier);
        QCOMPARE(FocusedName(*window), QString("commandRemove"));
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

        // Tab from the last box of "How" comes to the fold.
        window->Find("customBox")->forceActiveFocus(Qt::TabFocusReason);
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

    // The field of a command that has no text shows the banner of the platform,
    // in a row of the document and in one that was added.
    void TheFieldOfACommandShowsItsPlaceholder() {
        auto window = OpenWithCommands({QJsonObject{{"name", "mine"}}});
        QVERIFY(window);
        QCOMPARE(InRow(*window, 0, "commandRun")
                     ->property("placeholderText")
                     .toString(),
                 PlatformBanner());
        ClickNamed(*window, "addCommand");
        QTRY_VERIFY_WITH_TIMEOUT(ShowsRows(*window, 2), TIMEOUT_MS);
        QCOMPARE(InRow(*window, 1, "commandRun")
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
