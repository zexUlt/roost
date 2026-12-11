// The status bar at the bottom of the window (StatusBar.qml, design.md §6) and
// the manifest key `contributes.statusItems`: fixture plugins in the plugins
// directory of the real roostd, the real window (Main.qml), the real loader
// and roost::StatusItems. An item is shown in the bar with its `pluginId`, in
// the order of align, order, plugin id and item id; the bar holds only its own
// button without items; an entry that does not hold or an item that cannot be
// loaded is a problem of the loader and the others still show; an item goes
// with its plugin. ROOST_CONFIG is roostd's own temporary tree, so the real
// settings of the user are never read.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTest>

#include <memory>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "helpers/window_teardown.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/theme.hpp"
#include "roost/controls_style.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/status_items.hpp"

using namespace roost;
using namespace roost::api_test;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

bool WriteFile(const QString& path, const QByteArray& content) {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) &&
           file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           file.write(content) == content.size();
}

// An item that has its `pluginId` set and is named by `tag`.
QByteArray ItemQml(const QString& tag) {
    return QStringLiteral(R"(
import QtQuick
import QtQuick.Controls
Item {
    property string pluginId
    objectName: "item-%1"
    implicitWidth: label.implicitWidth
    Label {
        id: label
        anchors.verticalCenter: parent.verticalCenter
        text: "%1"
    }
}
)")
        .arg(tag)
        .toUtf8();
}

// An item 20 wide whose red child is 400 wide: what it draws beyond its place
// must not show.
const QByteArray WIDE_QML = R"(
import QtQuick
Item {
    property string pluginId
    objectName: "item-wide-it"
    implicitWidth: 20
    Rectangle {
        objectName: "red"
        color: "#ff0000"
        width: 400
        height: parent.height
    }
}
)";

// A file that does not compile.
const QByteArray BROKEN_QML = "import QtQuick\nItem { nonsense }\n";

// A file that compiles and whose root is no Item.
const QByteArray NOT_AN_ITEM_QML = "import QtQml\nQtObject {}\n";

QJsonObject Entry(const QString& id, const QString& qml,
                  const QJsonValue& align = QJsonValue::Undefined,
                  const QJsonValue& order = QJsonValue::Undefined) {
    QJsonObject entry{{"id", id}, {"qml", qml}};
    if (!align.isUndefined()) {
        entry.insert("align", align);
    }
    if (!order.isUndefined()) {
        entry.insert("order", order);
    }
    return entry;
}

// The file of an item that `ItemQml` makes, by the plugin and the item.
QString FileOf(const QString& item) { return "qml/" + item + ".qml"; }

QString TagOf(const QString& plugin, const QString& item) {
    return plugin + u'-' + item;
}

QQuickItem* FindByName(QQuickItem* root, const QString& name) {
    if (root->objectName() == name) {
        return root;
    }
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* found = FindByName(child, name)) {
            return found;
        }
    }
    return nullptr;
}

}  // namespace

// One window of roost over a roostd: its own Api, engine, loader and the
// controller of the status items.
struct StatusWindow {
    std::unique_ptr<api::Api> Api = std::make_unique<api::Api>();
    std::unique_ptr<QQmlApplicationEngine> Engine =
        std::make_unique<QQmlApplicationEngine>();
    RoostSingleton* Singleton = nullptr;
    std::unique_ptr<roost::sdk_host::NativePlugins> Natives;
    std::unique_ptr<PluginLoader> Loader;
    std::unique_ptr<StatusItems> Items;

    ~StatusWindow() {
        // As main() does: the controller and the loader before the engine.
        Items.reset();
        Loader.reset();
        Natives.reset();
        testing::QuiesceWindows(Engine->rootObjects());
        Engine.reset();
        Api.reset();
    }

    QObject* Root() const { return Engine->rootObjects().first(); }
    QQuickWindow* Window() const { return qobject_cast<QQuickWindow*>(Root()); }
    QQuickItem* Bar() const {
        return Root()->findChild<QQuickItem*>("statusBar");
    }
    QQuickItem* Item(const QString& plugin, const QString& item) const {
        return FindByName(Window()->contentItem(),
                          "item-" + TagOf(plugin, item));
    }
};

class StatusBarTest : public QObject {
    Q_OBJECT

private:
    // A plugin whose manifest has `statusItems` as given (nothing when
    // undefined) and the file of each item in `items`, by its id.
    bool AddPlugin(const QString& id, const QJsonValue& statusItems,
                   const QStringList& items = {}) {
        QJsonObject contributes;
        if (!statusItems.isUndefined()) {
            contributes.insert("statusItems", statusItems);
        }
        for (const QString& item : items) {
            if (!WriteFile(
                    Daemon_->PluginsPath() + u'/' + id + u'/' + FileOf(item),
                    ItemQml(TagOf(id, item)))) {
                return false;
            }
        }
        const QJsonObject manifest{{"id", id},
                                   {"version", "0.1.0"},
                                   {"api", "0"},
                                   {"contributes", contributes}};
        return WriteFile(Daemon_->PluginsPath() + u'/' + id + "/plugin.json",
                         QJsonDocument(manifest).toJson());
    }

    // A window against the running roostd, with the loader made after the
    // list of plugins is there and the items made by its constructor.
    std::unique_ptr<StatusWindow> OpenWindow() {
        auto window = std::make_unique<StatusWindow>();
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
        window->Engine->loadFromModule("Roost.Shell", "Main");
        if (window->Engine->rootObjects().isEmpty() ||
            window->Window() == nullptr ||
            !QTest::qWaitForWindowExposed(window->Window())) {
            return nullptr;
        }
        window->Natives =
            std::make_unique<roost::sdk_host::NativePlugins>(*window->Api);
        window->Loader = std::make_unique<PluginLoader>(
            *window->Engine, window->Api->Plugins(), *window->Singleton,
            *window->Natives);
        window->Items =
            std::make_unique<StatusItems>(*window->Root(), *window->Loader);
        return window;
    }

    // A warning of the loader, for each problem the test expects.
    static void ExpectWarnings(int count) {
        for (int i = 0; i < count; ++i) {
            QTest::ignoreMessage(
                QtWarningMsg,
                QRegularExpression("^roost: plugin [a-z-]+, panel .*"));
        }
    }

    // The problems as "<plugin> <panel>: <message>", for a failure to read.
    static QStringList ProblemsOf(const PluginLoader& loader) {
        QStringList lines;
        for (const auto& problem : loader.Problems()) {
            lines.append(problem.Plugin + u' ' + problem.Panel + u": " +
                         problem.Message);
        }
        return lines;
    }

    // The problem of the plugin for the panel name, with `part` in its text.
    static bool HasProblem(const PluginLoader& loader, const QString& plugin,
                           const QString& panel, const QString& part) {
        for (const auto& problem : loader.Problems()) {
            if (problem.Plugin == plugin && problem.Panel == panel &&
                problem.Message.contains(part)) {
                return true;
            }
        }
        return false;
    }

    // The x of the item in the bar.
    static qreal XIn(const StatusWindow& window, const QString& plugin,
                     const QString& item) {
        return window.Item(plugin, item)
            ->mapToItem(window.Bar(), QPointF(0, 0))
            .x();
    }

    std::unique_ptr<testing::RoostdProcess> Daemon_;
    std::unique_ptr<testing::ScopedEnv> Config_;

private slots:
    void initTestCase() { roost::SelectControlsStyle(); }

    void init() {
        Daemon_ = std::make_unique<testing::RoostdProcess>();
        QVERIFY(Daemon_->IsValid());
        Config_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_CONFIG", Daemon_->ConfigPath().toUtf8());
    }

    void cleanup() {
        Daemon_.reset();
        Config_.reset();
    }

    // The item is in the bar, the last row of the window, with the id of its
    // plugin in `pluginId`; the bar is as wide as the window, `surface`, with a
    // `line` on top, and a line of text high.
    void AnItemIsShownInTheBarWithItsPluginId() {
        QVERIFY(AddPlugin("clock", QJsonArray{Entry("time", FileOf("time"))},
                          {"time"}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QQuickItem* bar = window->Bar();
        QVERIFY(bar != nullptr);
        QVERIFY(bar->isVisible());
        QQuickItem* item = window->Item("clock", "time");
        QVERIFY(item != nullptr);
        QCOMPARE(item->property("pluginId").toString(), QString("clock"));
        QVERIFY(item->isVisible());
        QVERIFY(bar->isAncestorOf(item));
        QCOMPARE(window->Items->Ids(), QStringList{"clock/time"});

        QQuickItem* content = window->Window()->contentItem();
        // The last row: its bottom edge is the bottom edge of the window.
        QTRY_COMPARE_WITH_TIMEOUT(
            bar->mapToItem(content, QPointF(0, bar->height())).y(),
            content->height(), TIMEOUT_MS);
        QCOMPARE(bar->width(), content->width());
        QVERIFY(bar->height() > 1 && bar->height() < 48);
        QCOMPARE(bar->property("color").value<QColor>(),
                 window->Singleton->theme()->surface());
        QQuickItem* line = FindByName(bar, "statusBarLine");
        QVERIFY(line != nullptr);
        QCOMPARE(line->property("color").value<QColor>(),
                 window->Singleton->theme()->line());
        QCOMPARE(line->mapToItem(bar, QPointF(0, 0)).y(), 0.0);
        QCOMPARE(line->height(), 1.0);
        QVERIFY(Problems(*window).isEmpty());
    }

    // Left before right; inside a side by `order`, then plugin id, then item
    // id, whatever the order of the manifests.
    void ItemsAreOrderedByAlignThenOrderThenPluginThenId() {
        QVERIFY(AddPlugin("p-b",
                          QJsonArray{Entry("z", FileOf("z")),
                                     Entry("a", FileOf("a"), "right"),
                                     Entry("l2", FileOf("l2"), "left", 2)},
                          {"z", "a", "l2"}));
        QVERIFY(
            AddPlugin("p-a",
                      QJsonArray{Entry("r", FileOf("r"), "right", 0),
                                 Entry("l1", FileOf("l1"), "left", 1),
                                 Entry("first", FileOf("first"), "right", -5)},
                      {"r", "l1", "first"}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        const QStringList expected{"p-a/l1", "p-b/l2", "p-a/first",
                                   "p-a/r",  "p-b/a",  "p-b/z"};
        QCOMPARE(window->Items->Ids(), expected);
        for (const QString& id : expected) {
            const QStringList parts = id.split(u'/');
            QTRY_VERIFY_WITH_TIMEOUT(
                window->Item(parts[0], parts[1]) != nullptr &&
                    window->Item(parts[0], parts[1])->width() > 0,
                TIMEOUT_MS);
        }
        // On the screen in the same order: the left side from the left edge,
        // the right side ends at the right edge, and the sides do not meet.
        QStringList lefts{"p-a/l1", "p-b/l2"};
        QStringList rights{"p-a/first", "p-a/r", "p-b/a", "p-b/z"};
        const auto xOf = [&](const QString& id) {
            const QStringList parts = id.split(u'/');
            return XIn(*window, parts[0], parts[1]);
        };
        const auto inOrder = [&] {
            for (qsizetype i = 1; i < lefts.size(); ++i) {
                if (xOf(lefts[i - 1]) >= xOf(lefts[i])) {
                    return false;
                }
            }
            for (qsizetype i = 1; i < rights.size(); ++i) {
                if (xOf(rights[i - 1]) >= xOf(rights[i])) {
                    return false;
                }
            }
            return xOf(lefts.last()) < xOf(rights.first());
        };
        QTRY_VERIFY_WITH_TIMEOUT(inOrder(), TIMEOUT_MS);
        const QStringList lastParts = rights.last().split(u'/');
        const QQuickItem* last = window->Item(lastParts[0], lastParts[1]);
        QTRY_VERIFY_WITH_TIMEOUT(
            xOf(lefts.first()) < 16 && xOf(rights.last()) + last->width() >
                                           window->Bar()->width() - 16,
            TIMEOUT_MS);
        QVERIFY(Problems(*window).isEmpty());
        QVERIFY(testing::SaveSnapshot(window->Window(), "two-sides"));
    }

    void TheBarWithoutItemsHoldsTheShellButtonOnly() {
        QVERIFY(AddPlugin("plain", QJsonValue::Undefined));
        QVERIFY(AddPlugin("empty", QJsonArray{}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QVERIFY(window->Loader->PluginDirectories().contains("plain"));
        QVERIFY(window->Loader->PluginDirectories().contains("empty"));
        QQuickItem* bar = window->Bar();
        QVERIFY(bar != nullptr);
        QVERIFY(bar->isVisible());
        QVERIFY(bar->findChild<QQuickItem*>("shellStatusButton") != nullptr);
        QVERIFY(bar->findChild<QQuickItem*>("statusItemHost") == nullptr);
        QVERIFY(window->Items->Ids().isEmpty());
        QVERIFY(Problems(*window).isEmpty());
    }

    // Each entry that does not hold is a problem named after its id, and the
    // entries that do hold are shown.
    void ABadEntryIsAProblemAndTheGoodOnesShow() {
        QJsonArray entries{
            Entry("bad-align", FileOf("good"), "middle"),
            QJsonObject{{"id", "no-qml"}},
            Entry("outside", "../outside.qml"),
            Entry("bad-order", FileOf("good"), "left", 1.5),
            Entry("dotted.id", FileOf("good")),
            QJsonValue("a string"),
            Entry("twice", FileOf("good")),
            Entry("twice", FileOf("good")),
            Entry("no-file", FileOf("nothing")),
            Entry("good", FileOf("good"), "left"),
            QJsonObject{{"id", 7}, {"qml", FileOf("good")}},
            Entry("Capitals", FileOf("good")),
            QJsonObject{{"id", "qml-number"}, {"qml", 7}},
            Entry("absolute", "/etc/hosts"),
            Entry("align-number", FileOf("good"), 3),
            Entry("order-string", FileOf("good"), "left", "1"),
            Entry("order-far", FileOf("good"), "left", 2e9),
        };
        QVERIFY(AddPlugin("plug", entries, {"good"}));
        QVERIFY(AddPlugin("scalar", QJsonObject{{"id", "x"}}));
        ExpectWarnings(16);
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        const PluginLoader& loader = *window->Loader;
        const QStringList problems = ProblemsOf(loader);
        QCOMPARE(problems.size(), 16);
        QVERIFY2(HasProblem(loader, "plug", "(status)", "\"id\" must be"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status) Capitals", "lowercase"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status) qml-number",
                            "\"qml\" must be a non-empty string"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status) absolute", "inside the"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status) align-number", "align"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status) order-string", "integer"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status) order-far",
                            "between -1000000000 and 1000000000"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status) bad-align", "align"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status) no-qml", "qml"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status) outside", "inside the"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status) bad-order", "order"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status) dotted.id", "name"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status)", "must be an object"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "plug", "(status) twice", "twice"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(
            HasProblem(loader, "plug", "(status) no-file", "does not exist"),
            qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "scalar", "(status)", "array"),
                 qPrintable(problems.join('\n')));
        // The first `twice` and `good` are shown; the rest are not.
        QCOMPARE(window->Items->Ids(),
                 (QStringList{"plug/good", "plug/twice"}));
        QVERIFY(window->Bar()->isVisible());
    }

    // A file that does not compile fails at the load, a root that is no Item
    // when the item is made; the other items show and the window works.
    void AnItemThatCannotBeLoadedIsAProblemAndTheOthersShow() {
        QVERIFY(AddPlugin("mixed",
                          QJsonArray{Entry("broken", FileOf("broken")),
                                     Entry("no-item", FileOf("no-item")),
                                     Entry("fine", FileOf("fine"), "left")},
                          {"fine"}));
        const QString directory = Daemon_->PluginsPath() + "/mixed/";
        QVERIFY(WriteFile(directory + FileOf("broken"), BROKEN_QML));
        QVERIFY(WriteFile(directory + FileOf("no-item"), NOT_AN_ITEM_QML));
        QVERIFY(
            AddPlugin("other", QJsonArray{Entry("ok", FileOf("ok"))}, {"ok"}));
        ExpectWarnings(2);
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        const PluginLoader& loader = *window->Loader;
        const QStringList problems = ProblemsOf(loader);
        QCOMPARE(problems.size(), 2);
        QVERIFY2(HasProblem(loader, "mixed", "(status) broken", ""),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "mixed", "(status) no-item", "Item"),
                 qPrintable(problems.join('\n')));
        QCOMPARE(window->Items->Ids(), (QStringList{"mixed/fine", "other/ok"}));
        QVERIFY(window->Item("mixed", "fine") != nullptr);
        QVERIFY(window->Item("other", "ok") != nullptr);
        QVERIFY(window->Bar()->isVisible());
        QVERIFY(window->Window()->isVisible());
    }

    void AnItemGoesWithItsPlugin_data() {
        QTest::addColumn<bool>("removed");
        QTest::newRow("disabled") << false;
        QTest::newRow("removed") << true;
    }

    // A plugin that roostd no longer lists (switched off in the settings, or
    // its directory gone) takes its items with it, and the bar keeps the button
    // of the shell area when none is left.
    void AnItemGoesWithItsPlugin() {
        QFETCH(const bool, removed);
        QVERIFY(
            AddPlugin("keep", QJsonArray{Entry("it", FileOf("it"))}, {"it"}));
        QVERIFY(
            AddPlugin("drop", QJsonArray{Entry("it", FileOf("it"))}, {"it"}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QCOMPARE(window->Items->Ids(), (QStringList{"drop/it", "keep/it"}));
        QPointer<QQuickItem> dropped = window->Item("drop", "it");
        QVERIFY(!dropped.isNull());

        const auto restartWithout = [&](const QStringList& gone) {
            QSignalSpy changed(&window->Api->Plugins(),
                               &api::PluginService::Changed);
            if (!Daemon_->Stop()) {
                return false;
            }
            if (removed) {
                for (const QString& id : gone) {
                    if (!QDir(Daemon_->PluginsPath() + u'/' + id)
                             .removeRecursively()) {
                        return false;
                    }
                }
            } else {
                QJsonArray list;
                for (const QString& id : gone) {
                    list.append(id);
                }
                const QJsonObject settings{
                    {"plugins", QJsonObject{{"disabled", list}}}};
                if (!WriteFile(Daemon_->ConfigPath() + "/settings.json",
                               QJsonDocument(settings).toJson())) {
                    return false;
                }
            }
            return Daemon_->Start(ROOSTD_PATH) &&
                   (changed.wait(TIMEOUT_MS * 2) || changed.count() > 0);
        };

        QVERIFY(restartWithout({"drop"}));
        QTRY_COMPARE_WITH_TIMEOUT(window->Items->Ids(), QStringList{"keep/it"},
                                  TIMEOUT_MS);
        QVERIFY(dropped.isNull());
        QVERIFY(window->Item("keep", "it") != nullptr);
        QVERIFY(window->Item("drop", "it") == nullptr);
        QVERIFY(window->Bar()->isVisible());

        // The window is no lower than its rows: the bar is one of them while
        // it is shown.
        const double barHeight = window->Bar()->height();
        const double minimumWith =
            window->Root()->property("minimumHeight").toDouble();
        QVERIFY(barHeight > 1);

        QPointer<QQuickItem> kept = window->Item("keep", "it");
        QVERIFY(restartWithout({"drop", "keep"}));
        QTRY_VERIFY_WITH_TIMEOUT(window->Items->Ids().isEmpty(), TIMEOUT_MS);
        QVERIFY(kept.isNull());
        // The bar stays: the button of the shell area is its own.
        QVERIFY(window->Bar()->isVisible());
        QCOMPARE(window->Bar()->height(), barHeight);
        QCOMPARE(window->Root()->property("minimumHeight").toDouble(),
                 minimumWith);
    }

    // An item cannot draw beyond its place in the bar: its red child is wider
    // than the item, and the bar to the right of the item stays as it is.
    void AnItemIsCutAtItsPlace() {
        QVERIFY(AddPlugin("wide", QJsonArray{Entry("it", FileOf("it"), "left")},
                          {"it"}));
        QVERIFY(WriteFile(Daemon_->PluginsPath() + "/wide/" + FileOf("it"),
                          WIDE_QML));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QQuickItem* bar = window->Bar();
        QQuickItem* item = window->Item("wide", "it");
        QVERIFY(item != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(item->width(), 20.0, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(bar->width() > 200, TIMEOUT_MS);
        QQuickItem* red = FindByName(item, "red");
        QVERIFY(red != nullptr);
        QCOMPARE(red->width(), 400.0);

        // A picture of the bar after a frame that was drawn with the item.
        QSignalSpy swapped(window->Window(), &QQuickWindow::frameSwapped);
        window->Window()->update();
        QVERIFY(swapped.wait(TIMEOUT_MS) || !swapped.isEmpty());
        QSharedPointer<QQuickItemGrabResult> result = bar->grabToImage();
        QVERIFY(!result.isNull());
        bool ready = false;
        connect(result.data(), &QQuickItemGrabResult::ready, this,
                [&ready] { ready = true; });
        QTRY_VERIFY_WITH_TIMEOUT(ready, TIMEOUT_MS);
        const QImage image = result->image();
        const qreal scale = image.width() / bar->width();
        const qreal y = bar->height() / 2;
        const QPointF itemAt = item->mapToItem(bar, QPointF(10, 0));
        // Inside the item the red shows; right of it, still in the red child's
        // reach, the bar does.
        QCOMPARE(image.pixelColor(
                     QPoint(qRound(itemAt.x() * scale), qRound(y * scale))),
                 QColor("#ff0000"));
        QCOMPARE(image.pixelColor(QPoint(qRound((itemAt.x() + 100) * scale),
                                         qRound(y * scale))),
                 window->Singleton->theme()->surface());
    }

    // Reload (the developer mode) destroys the items of the plugin and makes
    // new ones under the same ids; the other plugins keep theirs.
    void AnItemIsMadeAgainWhenThePluginIsReloaded() {
        QVERIFY(
            AddPlugin("again", QJsonArray{Entry("it", FileOf("it"))}, {"it"}));
        QVERIFY(
            AddPlugin("still", QJsonArray{Entry("it", FileOf("it"))}, {"it"}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        const QStringList ids{"again/it", "still/it"};
        QCOMPARE(window->Items->Ids(), ids);
        QPointer<QQuickItem> old = window->Item("again", "it");
        QPointer<QQuickItem> other = window->Item("still", "it");
        QVERIFY(!old.isNull());
        QVERIFY(!other.isNull());

        window->Loader->Reload("again");
        QTRY_VERIFY_WITH_TIMEOUT(old.isNull(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->Item("again", "it") != nullptr,
                                 TIMEOUT_MS);
        QCOMPARE(window->Items->Ids(), ids);
        QCOMPARE(window->Item("again", "it")->property("pluginId").toString(),
                 QString("again"));
        QCOMPARE(window->Item("still", "it"), other.data());
        QVERIFY(window->Bar()->isVisible());
        QVERIFY(Problems(*window).isEmpty());
    }

    // The root of an item is no Item: the item is one problem and not shown,
    // and a plugin loaded again fails again without an endless refresh. The
    // signal of the loader is counted, and the controller is cut off from it
    // when it comes too often, so that a loop is a failure and not a hang.
    void AnItemThatIsNoItemIsOneProblemAndNoLoopAfterReload() {
        QVERIFY(AddPlugin("noitem",
                          QJsonArray{Entry("no-item", FileOf("no-item"))}));
        QVERIFY(
            WriteFile(Daemon_->PluginsPath() + "/noitem/" + FileOf("no-item"),
                      NOT_AN_ITEM_QML));
        ExpectWarnings(1);
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QCOMPARE(ProblemsOf(*window->Loader).size(), 1);
        QVERIFY(window->Items->Ids().isEmpty());

        int changes = 0;
        connect(window->Loader.get(), &PluginLoader::StatusItemsChanged, this,
                [&] {
                    if (++changes == 20) {
                        disconnect(window->Loader.get(),
                                   &PluginLoader::StatusItemsChanged,
                                   window->Items.get(), nullptr);
                    }
                });
        ExpectWarnings(1);
        window->Loader->Reload("noitem");
        // The barrier: Reload gives the signal once, after the rest.
        QTRY_VERIFY_WITH_TIMEOUT(changes >= 1, TIMEOUT_MS);
        QVERIFY2(changes < 20, "the items are refreshed again and again");
        const QStringList problems = ProblemsOf(*window->Loader);
        QCOMPARE(problems.size(), 1);
        QVERIFY2(
            HasProblem(*window->Loader, "noitem", "(status) no-item", "Item"),
            qPrintable(problems.join('\n')));
        QVERIFY(window->Items->Ids().isEmpty());
        QVERIFY(window->Bar()->findChild<QQuickItem*>("statusItemHost") ==
                nullptr);
    }

private:
    // The problems of the window's loader, for a failure to read.
    static QString Problems(const StatusWindow& window) {
        return ProblemsOf(*window.Loader).join('\n');
    }
};

QTEST_MAIN(StatusBarTest)
#include "status_bar_test.moc"
