// The bottom area of the window (BottomPanelArea.qml, design.md §6), the
// manifest key `contributes.bottomPanels` and `Roost.bottomPanel`: fixture
// plugins in the plugins directory of the real roostd, the real window
// (Main.qml), the real loader and roost::BottomPanels. QML opens, closes and
// toggles through a fixture status item that calls Roost.bottomPanel, as a
// plugin would. The area is hidden by default; a panel is made at its first
// open and kept; `shown` follows open and close; an unknown id opens nothing;
// an entry that does not hold or a panel that cannot be made is a problem and
// the others still work; a panel goes with its plugin; the minimum height of
// the window grows with the area; the divider is clamped at both ends.
// ROOST_CONFIG is roostd's own temporary tree, so the real settings of the
// user are never read.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTest>
#include <QtMath>

#include <memory>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "helpers/window_teardown.hpp"
#include "qml_api/bottom_panel.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/theme.hpp"
#include "roost/bottom_panels.hpp"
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

// A panel named by `tag`, with `pluginId` and `shown`; `trail` is the history
// of `shown`: T for each time it became true, F for each time false.
QByteArray PanelQml(const QString& tag) {
    return QStringLiteral(R"(
import QtQuick
import QtQuick.Controls
import Roost.Api
Item {
    property string pluginId
    property bool shown: false
    property string trail: ""
    objectName: "panel-%1"
    onShownChanged: trail += shown ? "T" : "F"
    ListView {
        anchors.fill: parent
        clip: true
        model: 60
        delegate: Label {
            required property int index
            text: "%1 line " + index
            color: Roost.theme.text
        }
    }
}
)")
        .arg(tag)
        .toUtf8();
}

// A panel without a `shown`.
QByteArray PlainPanelQml(const QString& tag) {
    return QStringLiteral(R"(
import QtQuick
Item {
    objectName: "panel-%1"
}
)")
        .arg(tag)
        .toUtf8();
}

// A panel whose red child reaches 60 px above it, over the header of the area:
// the area must cut it.
const QByteArray WIDE_QML = R"(
import QtQuick
Item {
    objectName: "panel-wide-p"
    Rectangle {
        objectName: "red"
        color: "#ff0000"
        x: 0
        y: -60
        width: 4000
        height: 400
    }
}
)";

// What a plugin does to open the area: a status item that calls the API.
const QByteArray DRIVER_QML = R"(
import QtQuick
import Roost.Api
Item {
    objectName: "driver"
    implicitWidth: 10
    readonly property string current: Roost.bottomPanel.current
    function open(id) { Roost.bottomPanel.open(id); }
    function close() { Roost.bottomPanel.close(); }
    function toggle(id) { Roost.bottomPanel.toggle(id); }
}
)";

// A panel with a field that can take the keyboard.
const QByteArray FIELD_QML = R"(
import QtQuick
import QtQuick.Controls
Item {
    objectName: "panel-field-p"
    TextField {
        objectName: "panelField"
        anchors.left: parent.left
        anchors.right: parent.right
    }
}
)";

// A file that does not compile.
const QByteArray BROKEN_QML = "import QtQuick\nItem { nonsense }\n";

// A file that compiles and whose root is no Item.
const QByteArray NOT_AN_ITEM_QML = "import QtQml\nQtObject {}\n";

QJsonObject Entry(const QString& id, const QString& qml,
                  const QJsonValue& title = QJsonValue::Undefined) {
    QJsonObject entry{{"id", id}, {"qml", qml}};
    if (!title.isUndefined()) {
        entry.insert("title", title);
    }
    return entry;
}

// The file of a panel that `PanelQml` makes, by its id.
QString FileOf(const QString& panel) { return "qml/" + panel + ".qml"; }

QString TagOf(const QString& plugin, const QString& panel) {
    return plugin + u'-' + panel;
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

// How a plugin gets the area opened: its own panel list and its files.
struct PluginSpec {
    QString Id;
    QJsonValue BottomPanels = QJsonValue::Undefined;
    // The panels whose file `PanelQml` writes, by id.
    QStringList Panels;
};

}  // namespace

// One window of roost over a roostd: its own Api, engine, loader and the
// controller of the bottom area.
struct BottomWindow {
    std::unique_ptr<api::Api> Api = std::make_unique<api::Api>();
    std::unique_ptr<QQmlApplicationEngine> Engine =
        std::make_unique<QQmlApplicationEngine>();
    RoostSingleton* Singleton = nullptr;
    std::unique_ptr<roost::sdk_host::NativePlugins> Natives;
    std::unique_ptr<PluginLoader> Loader;
    std::unique_ptr<StatusItems> Items;
    std::unique_ptr<BottomPanels> Panels;

    ~BottomWindow() {
        // As main() does: the controllers and the loader before the engine.
        Panels.reset();
        Items.reset();
        Loader.reset();
        Natives.reset();
        testing::QuiesceWindows(Engine->rootObjects());
        Engine.reset();
        Api.reset();
    }

    QObject* Root() const { return Engine->rootObjects().first(); }
    QQuickWindow* Window() const { return qobject_cast<QQuickWindow*>(Root()); }
    QQuickItem* Area() const {
        return Root()->findChild<QQuickItem*>("bottomPanelArea");
    }
    QQuickItem* Layout() const {
        return Root()->findChild<QQuickItem*>("layoutView");
    }
    QQuickItem* Panel(const QString& plugin, const QString& panel) const {
        return FindByName(Window()->contentItem(),
                          "panel-" + TagOf(plugin, panel));
    }
    QString Current() const { return Singleton->bottomPanel()->current(); }
    // The QML of a plugin calls the API, as it would.
    QQuickItem* Driver() const {
        return FindByName(Window()->contentItem(), "driver");
    }
    bool Call(const char* method, const QString& id = QString()) const {
        QQuickItem* driver = Driver();
        if (driver == nullptr) {
            return false;
        }
        if (id.isNull()) {
            return QMetaObject::invokeMethod(driver, method);
        }
        return QMetaObject::invokeMethod(driver, method, Q_ARG(QVariant, id));
    }
    double MinimumHeight() const {
        return Root()->property("minimumHeight").toDouble();
    }
};

class BottomPanelTest : public QObject {
    Q_OBJECT

private:
    // A plugin with `bottomPanels` as given (nothing when undefined) and the
    // file of each panel in `Panels`, by its id.
    bool AddPlugin(const PluginSpec& spec) {
        QJsonObject contributes;
        if (!spec.BottomPanels.isUndefined()) {
            contributes.insert("bottomPanels", spec.BottomPanels);
        }
        for (const QString& panel : spec.Panels) {
            if (!WriteFile(Daemon_->PluginsPath() + u'/' + spec.Id + u'/' +
                               FileOf(panel),
                           PanelQml(TagOf(spec.Id, panel)))) {
                return false;
            }
        }
        const QJsonObject manifest{{"id", spec.Id},
                                   {"version", "0.1.0"},
                                   {"api", "0"},
                                   {"contributes", contributes}};
        return WriteFile(
            Daemon_->PluginsPath() + u'/' + spec.Id + "/plugin.json",
            QJsonDocument(manifest).toJson());
    }

    // The plugin that calls Roost.bottomPanel from a status item.
    bool AddDriver() {
        const QJsonObject contributes{
            {"statusItems",
             QJsonArray{QJsonObject{{"id", "d"}, {"qml", "qml/d.qml"}}}}};
        const QJsonObject manifest{{"id", "driver"},
                                   {"version", "0.1.0"},
                                   {"api", "0"},
                                   {"contributes", contributes}};
        return WriteFile(Daemon_->PluginsPath() + "/driver/qml/d.qml",
                         DRIVER_QML) &&
               WriteFile(Daemon_->PluginsPath() + "/driver/plugin.json",
                         QJsonDocument(manifest).toJson());
    }

    // A window against the running roostd, with the loader made after the list
    // of plugins is there.
    std::unique_ptr<BottomWindow> OpenWindow() {
        auto window = std::make_unique<BottomWindow>();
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
        // The driver of the tests is an item of the status bar.
        window->Items =
            std::make_unique<StatusItems>(*window->Root(), *window->Loader);
        window->Panels = std::make_unique<BottomPanels>(
            *window->Root(), *window->Loader, *window->Singleton->bottomPanel(),
            *window->Api);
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

    // The warning of an open() that opens nothing.
    static void ExpectRefusal(const QString& id, const QString& call = "open") {
        QTest::ignoreMessage(
            QtWarningMsg, QRegularExpression("^roost: Roost\\.bottomPanel\\." +
                                             call + ": no bottom panel \"" +
                                             QRegularExpression::escape(id) +
                                             "\"; nothing is opened$"));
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

    static QString Problems(const BottomWindow& window) {
        return ProblemsOf(*window.Loader).join('\n');
    }

    // The area is shown, with `fullId` as its panel, and the instance of the
    // panel is in its body.
    static bool ShowsPanel(const BottomWindow& window, const QString& plugin,
                           const QString& panel) {
        QQuickItem* area = window.Area();
        QQuickItem* item = window.Panel(plugin, panel);
        QQuickItem* body = FindByName(area, "bottomPanelBody");
        return area != nullptr && area->isVisible() && item != nullptr &&
               body != nullptr && item->parentItem() == body &&
               item->isVisible() && item->width() > 0 && item->height() > 0;
    }

    // The keyboard is in a panel of the layout (a slot of it).
    static bool InLayoutSlot(const QQuickWindow* window) {
        for (QQuickItem* item = window->activeFocusItem(); item != nullptr;
             item = item->parentItem()) {
            if (item->objectName() == "panelSlot") {
                return true;
            }
        }
        return false;
    }

    // A window with the panel "field.p" open and the keyboard in its field,
    // after the layout has a panel that had the keyboard.
    std::unique_ptr<BottomWindow> OpenWithTheKeyboardInTheField(
        QQuickItem*& field) {
        if (!AddPlugin(
                {"field", QJsonArray{Entry("p", FileOf("p"), "Field")}, {}}) ||
            !AddPlugin({"other",
                        QJsonArray{Entry("p", FileOf("p"), "Other")},
                        {"p"}}) ||
            !WriteFile(Daemon_->PluginsPath() + "/field/" + FileOf("p"),
                       FIELD_QML) ||
            !AddDriver() || !Daemon_->Start(ROOSTD_PATH)) {
            return nullptr;
        }
        auto window = OpenWindow();
        if (window == nullptr) {
            return nullptr;
        }
        // One slot in the layout, with no panel in it (roost::Shell, which
        // fills the slots, is not made here): it is a focus scope that takes
        // the keyboard, which is all `returnKeyboard` needs.
        QObject* view = window->Layout();
        window->Root()->setProperty(
            "layoutTree",
            QVariantMap{
                {"kind", "leaf"}, {"instance", "slot"}, {"panel", "none"}});
        if (!QTest::qWaitFor(
                [&] {
                    return view->property("lastFocused").toString() == "slot" &&
                           InLayoutSlot(window->Window());
                },
                TIMEOUT_MS) ||
            !window->Call("open", "field.p") ||
            !QTest::qWaitFor([&] { return ShowsPanel(*window, "field", "p"); },
                             TIMEOUT_MS)) {
            return nullptr;
        }
        field = FindByName(window->Area(), "panelField");
        if (field == nullptr) {
            return nullptr;
        }
        field->forceActiveFocus();
        if (!QTest::qWaitFor([&] { return field->hasActiveFocus(); },
                             TIMEOUT_MS)) {
            return nullptr;
        }
        return window;
    }

    // The point of the divider, in the window.
    static QPoint HandleCenter(const BottomWindow& window) {
        QQuickItem* handle = FindByName(window.Area(), "bottomPanelHandle");
        return handle
            ->mapToScene(QPointF(handle->width() / 2, handle->height() / 2))
            .toPoint();
    }

    // A drag of the divider from where it is to the y of the window, in steps.
    static void DragHandleTo(const BottomWindow& window, int y) {
        QQuickWindow* quick = window.Window();
        const QPoint from = HandleCenter(window);
        QTest::mouseMove(quick, from);
        QTest::mousePress(quick, Qt::LeftButton, Qt::NoModifier, from);
        const int steps = 4;
        for (int i = 1; i <= steps; ++i) {
            QTest::mouseMove(
                quick, QPoint(from.x(), from.y() + (y - from.y()) * i / steps));
        }
        QTest::mouseRelease(quick, Qt::LeftButton, Qt::NoModifier,
                            QPoint(from.x(), y));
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

    // Hidden by default, with no room; Roost.bottomPanel.open from QML shows
    // the panel under the layout, with its title and a close button; toggle of
    // the current one and close() hide the area, toggle of another switches;
    // the close button of the header closes it too.
    void OpenCloseAndToggleFromQml() {
        QVERIFY(AddPlugin({"tools",
                           QJsonArray{Entry("log", FileOf("log"), "Log"),
                                      Entry("out", FileOf("out"), "Output")},
                           {"log", "out"}}));
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QQuickItem* area = window->Area();
        QVERIFY(area != nullptr);
        QVERIFY(window->Driver() != nullptr);
        QCOMPARE(window->Panels->Ids(),
                 (QStringList{"tools.log", "tools.out"}));
        QVERIFY(!area->isVisible());
        QCOMPARE(window->Current(), QString());
        QCOMPARE(window->Driver()->property("current").toString(), QString());
        QVERIFY(window->Root()->property("bottomPanelCurrent").isNull());
        QVERIFY(testing::SaveSnapshot(window->Window(), "closed"));

        QVERIFY(window->Call("open", "tools.log"));
        QCOMPARE(window->Current(), QString("tools.log"));
        QCOMPARE(window->Driver()->property("current").toString(),
                 QString("tools.log"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "log"),
                                 TIMEOUT_MS);
        QCOMPARE(window->Panel("tools", "log")->property("pluginId").toString(),
                 QString("tools"));
        QQuickItem* title = FindByName(area, "bottomPanelTitle");
        QVERIFY(title != nullptr);
        QCOMPARE(title->property("text").toString(), QString("Log"));
        QVERIFY(FindByName(area, "bottomPanelClose") != nullptr);
        // The close mark is the Tabler x, 16 px, with the tip and the name.
        QQuickItem* const x = FindByName(area, "bottomPanelCloseIcon");
        QVERIFY(x != nullptr);
        QCOMPARE(x->width(), 16.0);
        QVERIFY(x->property("paths").toString().contains("M18 6l-12 12"));
        QCOMPARE(
            FindByName(area, "bottomPanelClose")->property("text").toString(),
            QString());
        // Under the layout and above the bottom of the window; as wide as it.
        QQuickItem* content = window->Window()->contentItem();
        QTRY_VERIFY_WITH_TIMEOUT(
            area->mapToItem(content, QPointF(0, 0)).y() >=
                window->Layout()->mapToItem(content, QPointF(0, 0)).y() +
                    window->Layout()->height(),
            TIMEOUT_MS);
        QCOMPARE(area->width(), content->width());
        // The rows below it are the bar of the status items (the driver's).
        QQuickItem* bar = FindByName(content, "statusBar");
        QVERIFY(bar != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(
            area->mapToItem(content, QPointF(0, area->height())).y(),
            bar->mapToItem(content, QPointF(0, 0)).y(), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "open"));

        // Toggle of the current one closes the area; the area is gone and
        // takes no room.
        QVERIFY(window->Call("toggle", "tools.log"));
        QCOMPARE(window->Current(), QString());
        QTRY_VERIFY_WITH_TIMEOUT(!area->isVisible(), TIMEOUT_MS);
        QVERIFY(window->Panel("tools", "log") == nullptr);
        QVERIFY(window->Call("toggle", "tools.log"));
        QCOMPARE(window->Current(), QString("tools.log"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "log"),
                                 TIMEOUT_MS);

        // Another panel takes the place of the current one.
        QVERIFY(window->Call("toggle", "tools.out"));
        QCOMPARE(window->Current(), QString("tools.out"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "out"),
                                 TIMEOUT_MS);
        QVERIFY(window->Panel("tools", "log") == nullptr);
        QCOMPARE(title->property("text").toString(), QString("Output"));
        QVERIFY(window->Call("open", "tools.log"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "log"),
                                 TIMEOUT_MS);

        QVERIFY(window->Call("close"));
        QCOMPARE(window->Current(), QString());
        QTRY_VERIFY_WITH_TIMEOUT(!area->isVisible(), TIMEOUT_MS);
        // Close of a closed area is nothing.
        QVERIFY(window->Call("close"));
        QCOMPARE(window->Current(), QString());

        // The close button of the header.
        QVERIFY(window->Call("open", "tools.out"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "out"),
                                 TIMEOUT_MS);
        QQuickItem* close = FindByName(area, "bottomPanelClose");
        QVERIFY(close != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(close->width() > 0, TIMEOUT_MS);
        const QPoint at =
            close->mapToScene(QPointF(close->width() / 2, close->height() / 2))
                .toPoint();
        QTest::mouseClick(window->Window(), Qt::LeftButton, Qt::NoModifier, at);
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), QString(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!area->isVisible(), TIMEOUT_MS);
        QVERIFY(Problems(*window).isEmpty());
    }

    // The keyboard was in the panel when the area closed (close(), toggle of
    // the current one, the close button): it goes back to the panel of the
    // layout that had it, and the terminal gets keys without a click.
    void TheKeyboardGoesBackToTheLayoutWhenTheAreaCloses_data() {
        QTest::addColumn<QString>("how");
        QTest::newRow("close") << "close";
        QTest::newRow("toggle") << "toggle";
        QTest::newRow("button") << "button";
        QTest::newRow("another-panel") << "another-panel";
    }

    void TheKeyboardGoesBackToTheLayoutWhenTheAreaCloses() {
        QFETCH(const QString, how);
        QQuickItem* field = nullptr;
        auto window = OpenWithTheKeyboardInTheField(field);
        QVERIFY(window != nullptr);
        QVERIFY(!InLayoutSlot(window->Window()));

        if (how == "close") {
            QVERIFY(window->Call("close"));
        } else if (how == "toggle") {
            QVERIFY(window->Call("toggle", "field.p"));
        } else if (how == "button") {
            QQuickItem* close = FindByName(window->Area(), "bottomPanelClose");
            QVERIFY(close != nullptr);
            // A press on the button does not take the keyboard.
            QCOMPARE(close->property("focusPolicy").toInt(),
                     static_cast<int>(Qt::NoFocus));
            const QPoint at = close
                                  ->mapToScene(QPointF(close->width() / 2,
                                                       close->height() / 2))
                                  .toPoint();
            QTest::mouseClick(window->Window(), Qt::LeftButton, Qt::NoModifier,
                              at);
        } else {
            // The panel of another plugin takes the place of this one.
            QVERIFY(window->Call("open", "other.p"));
        }
        if (how == "another-panel") {
            QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "other", "p"),
                                     TIMEOUT_MS);
        } else {
            QTRY_COMPARE_WITH_TIMEOUT(window->Current(), QString(), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(!window->Area()->isVisible(), TIMEOUT_MS);
        }
        QTRY_VERIFY_WITH_TIMEOUT(InLayoutSlot(window->Window()), TIMEOUT_MS);
    }

    // The keyboard is in a panel of the layout when the area closes: it stays
    // where it is.
    void TheKeyboardStaysWhereItIsWhenTheAreaClosesWithoutIt() {
        QQuickItem* field = nullptr;
        auto window = OpenWithTheKeyboardInTheField(field);
        QVERIFY(window != nullptr);
        // Give the keyboard to the panel of the layout, and note which one.
        const QString last =
            window->Layout()->property("lastFocused").toString();
        QVERIFY(QMetaObject::invokeMethod(window->Layout(), "focusInstance",
                                          Q_ARG(QVariant, last)));
        QTRY_VERIFY_WITH_TIMEOUT(InLayoutSlot(window->Window()), TIMEOUT_MS);
        QQuickItem* before = window->Window()->activeFocusItem();
        QVERIFY(before != nullptr);

        QVERIFY(window->Call("close"));
        QTRY_VERIFY_WITH_TIMEOUT(!window->Area()->isVisible(), TIMEOUT_MS);
        // A frame after the close: the loop has run what close() queued (the
        // layout's returnKeyboard is a callLater of the same turn).
        QSignalSpy swapped(window->Window(), &QQuickWindow::frameSwapped);
        window->Window()->update();
        QVERIFY(swapped.wait(TIMEOUT_MS) || !swapped.isEmpty());
        QCOMPARE(window->Window()->activeFocusItem(), before);
    }

    // No instance is made before the panel is opened, and the second open is
    // the same object, closed in between.
    void TheInstanceIsMadeAtTheFirstOpenAndKept() {
        QVERIFY(AddPlugin({"tools",
                           QJsonArray{Entry("log", FileOf("log"), "Log"),
                                      Entry("out", FileOf("out"), "Output")},
                           {"log", "out"}}));
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QVERIFY(window->Panels->Made().isEmpty());
        QVERIFY(window->Panel("tools", "log") == nullptr);
        QVERIFY(window->Panel("tools", "out") == nullptr);

        QVERIFY(window->Call("open", "tools.log"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "log"),
                                 TIMEOUT_MS);
        QCOMPARE(window->Panels->Made(), QStringList{"tools.log"});
        QPointer<QQuickItem> first = window->Panel("tools", "log");
        QVERIFY(!first.isNull());

        QVERIFY(window->Call("close"));
        QTRY_VERIFY_WITH_TIMEOUT(!window->Area()->isVisible(), TIMEOUT_MS);
        // Kept, closed: alive, and the area has let go of it.
        QVERIFY(!first.isNull());
        QCOMPARE(window->Panels->Made(), QStringList{"tools.log"});
        QVERIFY(window->Panel("tools", "log") == nullptr);

        QVERIFY(window->Call("open", "tools.log"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "log"),
                                 TIMEOUT_MS);
        QCOMPARE(window->Panel("tools", "log"), first.data());
        QCOMPARE(window->Panels->Made(), QStringList{"tools.log"});

        // The second panel is made when it is opened, the first is kept.
        QVERIFY(window->Call("open", "tools.out"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "out"),
                                 TIMEOUT_MS);
        QCOMPARE(window->Panels->Made(),
                 (QStringList{"tools.log", "tools.out"}));
        QVERIFY(!first.isNull());
        QVERIFY(Problems(*window).isEmpty());
    }

    // `shown` of the root is true while its panel is the current one: true at
    // the open, false at the close and when another panel takes the place. A
    // root without it is no problem.
    void ShownFollowsOpenAndClose() {
        QVERIFY(AddPlugin({"tools",
                           QJsonArray{Entry("log", FileOf("log"), "Log"),
                                      Entry("out", FileOf("out"), "Output"),
                                      Entry("plain", FileOf("plain"), "Plain")},
                           {"log", "out"}}));
        QVERIFY(WriteFile(Daemon_->PluginsPath() + "/tools/" + FileOf("plain"),
                          PlainPanelQml("tools-plain")));
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QVERIFY(window->Call("open", "tools.log"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "log"),
                                 TIMEOUT_MS);
        QQuickItem* log = window->Panel("tools", "log");
        QCOMPARE(log->property("shown").toBool(), true);
        QCOMPARE(log->property("trail").toString(), QString("T"));

        QVERIFY(window->Call("open", "tools.out"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "out"),
                                 TIMEOUT_MS);
        QQuickItem* out = window->Panel("tools", "out");
        QCOMPARE(log->property("shown").toBool(), false);
        QCOMPARE(log->property("trail").toString(), QString("TF"));
        QCOMPARE(out->property("trail").toString(), QString("T"));

        QVERIFY(window->Call("close"));
        QTRY_VERIFY_WITH_TIMEOUT(!window->Area()->isVisible(), TIMEOUT_MS);
        QCOMPARE(out->property("shown").toBool(), false);
        QCOMPARE(out->property("trail").toString(), QString("TF"));
        QCOMPARE(log->property("trail").toString(), QString("TF"));

        // Open again: true again, with the same instance.
        QVERIFY(window->Call("open", "tools.out"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "out"),
                                 TIMEOUT_MS);
        QCOMPARE(window->Panel("tools", "out"), out);
        QCOMPARE(out->property("trail").toString(), QString("TFT"));

        // A root with no `shown`.
        QVERIFY(window->Call("open", "tools.plain"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "plain"),
                                 TIMEOUT_MS);
        QCOMPARE(out->property("trail").toString(), QString("TFTF"));
        QVERIFY(Problems(*window).isEmpty());
    }

    // An id nobody declares opens nothing, and the log says so; the same for
    // a panel that is open (it stays) and for toggle and an empty id.
    void AnUnknownIdOpensNothing() {
        QVERIFY(AddPlugin({"tools",
                           QJsonArray{Entry("log", FileOf("log"), "Log")},
                           {"log"}}));
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        ExpectRefusal("tools.nothing");
        QVERIFY(window->Call("open", "tools.nothing"));
        QCOMPARE(window->Current(), QString());
        QVERIFY(!window->Area()->isVisible());
        // The name alone is not the full id.
        ExpectRefusal("log", "toggle");
        QVERIFY(window->Call("toggle", "log"));
        QCOMPARE(window->Current(), QString());
        ExpectRefusal("");
        QVERIFY(window->Call("open", ""));
        QCOMPARE(window->Current(), QString());
        QVERIFY(window->Panels->Made().isEmpty());

        QVERIFY(window->Call("open", "tools.log"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "log"),
                                 TIMEOUT_MS);
        ExpectRefusal("tools.nothing");
        QVERIFY(window->Call("open", "tools.nothing"));
        QCOMPARE(window->Current(), QString("tools.log"));
        QVERIFY(ShowsPanel(*window, "tools", "log"));
        QCOMPARE(window->Panel("tools", "log")->property("trail").toString(),
                 QString("T"));
        QVERIFY(Problems(*window).isEmpty());
    }

    // Each entry that does not hold is a problem named after its id, and the
    // entries that do hold are there.
    void ABadEntryIsAProblemAndTheGoodOnesLoad() {
        QJsonArray entries{
            Entry("Capitals", FileOf("good"), "T"),
            Entry("dotted.id", FileOf("good"), "T"),
            QJsonObject{{"id", 7}, {"qml", FileOf("good")}, {"title", "T"}},
            QJsonObject{{"id", "no-qml"}, {"title", "T"}},
            Entry("absolute", "/etc/hosts", "T"),
            Entry("outside", "../outside.qml", "T"),
            Entry("no-title", FileOf("good")),
            Entry("empty-title", FileOf("good"), ""),
            Entry("number-title", FileOf("good"), 7),
            QJsonValue("a string"),
            Entry("twice", FileOf("good"), "First"),
            Entry("twice", FileOf("good"), "Second"),
            Entry("no-file", FileOf("nothing"), "T"),
            Entry("good", FileOf("good"), "Good"),
            QJsonObject{{"id", "qml-number"}, {"qml", 7}, {"title", "T"}},
        };
        QVERIFY(AddPlugin({"plug", entries, {"good"}}));
        QVERIFY(AddPlugin({"scalar", QJsonObject{{"id", "x"}}, {}}));
        QVERIFY(AddDriver());
        ExpectWarnings(14);
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        const PluginLoader& loader = *window->Loader;
        const QStringList problems = ProblemsOf(loader);
        QCOMPARE(problems.size(), 14);
        const auto has = [&](const QString& panel, const QString& part) {
            return HasProblem(loader, "plug", panel, part);
        };
        QVERIFY2(has("(bottom)", "\"id\" must be"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(has("(bottom) Capitals", "lowercase"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(has("(bottom) dotted.id", "name"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(has("(bottom) no-qml", "\"qml\" must be a non-empty string"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(
            has("(bottom) qml-number", "\"qml\" must be a non-empty string"),
            qPrintable(problems.join('\n')));
        QVERIFY2(has("(bottom) absolute", "inside the"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(has("(bottom) outside", "inside the"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(has("(bottom) no-title", "\"title\" must be a non-empty"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(has("(bottom) empty-title", "\"title\" must be a non-empty"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(has("(bottom) number-title", "\"title\" must be a non-empty"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(has("(bottom)", "must be an object"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(has("(bottom) twice", "twice"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(has("(bottom) no-file", "does not exist"),
                 qPrintable(problems.join('\n')));
        QVERIFY2(HasProblem(loader, "scalar", "(bottom)", "array"),
                 qPrintable(problems.join('\n')));
        // The first `twice` and `good` are there; the rest are not.
        QCOMPARE(window->Panels->Ids(),
                 (QStringList{"plug.twice", "plug.good"}));

        QVERIFY(window->Call("open", "plug.twice"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "plug", "good"),
                                 TIMEOUT_MS);
        QQuickItem* title = FindByName(window->Area(), "bottomPanelTitle");
        QVERIFY(title != nullptr);
        QCOMPARE(title->property("text").toString(), QString("First"));
        QVERIFY(window->Call("open", "plug.good"));
        QTRY_COMPARE_WITH_TIMEOUT(title->property("text").toString(),
                                  QString("Good"), TIMEOUT_MS);
    }

    // A file that does not compile fails at the load, a root that is no Item
    // when the panel is made; the other panels work and so does the window.
    void APanelThatCannotBeLoadedIsAProblemAndTheOthersWork() {
        QVERIFY(AddPlugin({"mixed",
                           QJsonArray{Entry("broken", FileOf("broken"), "B"),
                                      Entry("no-item", FileOf("no-item"), "N"),
                                      Entry("fine", FileOf("fine"), "Fine")},
                           {"fine"}}));
        const QString directory = Daemon_->PluginsPath() + "/mixed/";
        QVERIFY(WriteFile(directory + FileOf("broken"), BROKEN_QML));
        QVERIFY(WriteFile(directory + FileOf("no-item"), NOT_AN_ITEM_QML));
        QVERIFY(AddDriver());
        ExpectWarnings(1);
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        PluginLoader& loader = *window->Loader;
        QCOMPARE(ProblemsOf(loader).size(), 1);
        QVERIFY2(HasProblem(loader, "mixed", "(bottom) broken", ""),
                 qPrintable(Problems(*window)));
        // The broken one is not a panel; the other that cannot be made is one
        // until it is opened.
        QCOMPARE(window->Panels->Ids(),
                 (QStringList{"mixed.no-item", "mixed.fine"}));

        // The creation fails: a problem of the loader, then the refusal.
        ExpectWarnings(1);
        ExpectRefusal("mixed.no-item");
        QVERIFY(window->Call("open", "mixed.no-item"));
        QCOMPARE(window->Current(), QString());
        QVERIFY(!window->Area()->isVisible());
        QCOMPARE(ProblemsOf(loader).size(), 2);
        QVERIFY2(HasProblem(loader, "mixed", "(bottom) no-item", "Item"),
                 qPrintable(Problems(*window)));
        // It is disabled until its plugin is loaded again: no second problem.
        QCOMPARE(window->Panels->Ids(), QStringList{"mixed.fine"});
        ExpectRefusal("mixed.no-item");
        QVERIFY(window->Call("open", "mixed.no-item"));
        QCOMPARE(ProblemsOf(loader).size(), 2);

        QVERIFY(window->Call("open", "mixed.fine"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "mixed", "fine"),
                                 TIMEOUT_MS);
        QVERIFY(window->Window()->isVisible());
    }

    void TheAreaClosesWhenItsPluginGoes_data() {
        QTest::addColumn<bool>("removed");
        QTest::newRow("disabled") << false;
        QTest::newRow("removed") << true;
    }

    // A plugin that roostd no longer lists (switched off in the settings, or
    // its directory gone) takes its panels with it: the area closes if the
    // panel was the current one, and the panel of another plugin still opens.
    void TheAreaClosesWhenItsPluginGoes() {
        QFETCH(const bool, removed);
        QVERIFY(AddPlugin(
            {"keep", QJsonArray{Entry("p", FileOf("p"), "Keep")}, {"p"}}));
        QVERIFY(AddPlugin(
            {"drop", QJsonArray{Entry("p", FileOf("p"), "Drop")}, {"p"}}));
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QVERIFY(window->Call("open", "drop.p"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "drop", "p"), TIMEOUT_MS);
        QPointer<QQuickItem> dropped = window->Panel("drop", "p");
        const double minimumOpen = window->MinimumHeight();

        QSignalSpy changed(&window->Api->Plugins(),
                           &api::PluginService::Changed);
        QVERIFY(Daemon_->Stop());
        if (removed) {
            QVERIFY(QDir(Daemon_->PluginsPath() + "/drop").removeRecursively());
        } else {
            const QJsonObject settings{
                {"plugins", QJsonObject{{"disabled", QJsonArray{"drop"}}}}};
            QVERIFY(WriteFile(Daemon_->ConfigPath() + "/settings.json",
                              QJsonDocument(settings).toJson()));
        }
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(changed.wait(TIMEOUT_MS * 2) || changed.count() > 0);

        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), QString(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(dropped.isNull(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!window->Area()->isVisible(), TIMEOUT_MS);
        QCOMPARE(window->Panels->Ids(), QStringList{"keep.p"});
        QVERIFY(window->Panels->Made().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(window->MinimumHeight() < minimumOpen,
                                 TIMEOUT_MS);
        // The id is unknown now.
        ExpectRefusal("drop.p");
        QVERIFY(window->Call("open", "drop.p"));
        QCOMPARE(window->Current(), QString());

        QVERIFY(window->Call("open", "keep.p"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "keep", "p"), TIMEOUT_MS);
        QVERIFY(Problems(*window).isEmpty());
    }

    // The panel of a plugin that is not current goes with its plugin without
    // closing the area.
    void ThePanelOfAnotherPluginGoesAndTheAreaStays() {
        QVERIFY(AddPlugin(
            {"keep", QJsonArray{Entry("p", FileOf("p"), "Keep")}, {"p"}}));
        QVERIFY(AddPlugin(
            {"drop", QJsonArray{Entry("p", FileOf("p"), "Drop")}, {"p"}}));
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QVERIFY(window->Call("open", "drop.p"));
        QVERIFY(window->Call("open", "keep.p"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "keep", "p"), TIMEOUT_MS);
        QPointer<QQuickItem> kept = window->Panel("keep", "p");
        QCOMPARE(window->Panels->Made(), (QStringList{"drop.p", "keep.p"}));

        QSignalSpy changed(&window->Api->Plugins(),
                           &api::PluginService::Changed);
        QVERIFY(Daemon_->Stop());
        QVERIFY(QDir(Daemon_->PluginsPath() + "/drop").removeRecursively());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(changed.wait(TIMEOUT_MS * 2) || changed.count() > 0);

        QTRY_COMPARE_WITH_TIMEOUT(window->Panels->Made(), QStringList{"keep.p"},
                                  TIMEOUT_MS);
        QCOMPARE(window->Current(), QString("keep.p"));
        QCOMPARE(window->Panel("keep", "p"), kept.data());
        QVERIFY(window->Area()->isVisible());
    }

    void ReloadMakesThePanelAgain_data() {
        QTest::addColumn<bool>("wasOpen");
        QTest::newRow("open") << true;
        QTest::newRow("closed") << false;
    }

    // Reload (the developer mode) destroys the panels of the plugin. A panel
    // that was open is opened again at once, with a new instance (so that the
    // edited QML shows); one that was closed is made at its next open. The
    // other plugin keeps its instance.
    void ReloadMakesThePanelAgain() {
        QFETCH(const bool, wasOpen);
        QVERIFY(AddPlugin(
            {"again", QJsonArray{Entry("p", FileOf("p"), "Again")}, {"p"}}));
        QVERIFY(AddPlugin(
            {"still", QJsonArray{Entry("p", FileOf("p"), "Still")}, {"p"}}));
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QVERIFY(window->Call("open", "still.p"));
        QVERIFY(window->Call("open", "again.p"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "again", "p"), TIMEOUT_MS);
        QPointer<QQuickItem> old = window->Panel("again", "p");
        if (!wasOpen) {
            QVERIFY(window->Call("close"));
            QTRY_VERIFY_WITH_TIMEOUT(!window->Area()->isVisible(), TIMEOUT_MS);
        }
        // `still` was made earlier, and its panel was current before `again`.
        QCOMPARE(window->Panels->Made(), (QStringList{"still.p", "again.p"}));

        window->Loader->Reload("again");
        QVERIFY(old.isNull());
        if (wasOpen) {
            QCOMPARE(window->Current(), QString("again.p"));
            QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "again", "p"),
                                     TIMEOUT_MS);
            QCOMPARE(window->Panels->Made(),
                     (QStringList{"still.p", "again.p"}));
            QQuickItem* made = window->Panel("again", "p");
            QCOMPARE(made->property("trail").toString(), QString("T"));
            QCOMPARE(made->property("pluginId").toString(), QString("again"));
        } else {
            QCOMPARE(window->Current(), QString());
            QVERIFY(!window->Area()->isVisible());
            QCOMPARE(window->Panels->Made(), QStringList{"still.p"});
            QVERIFY(window->Call("open", "again.p"));
            QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "again", "p"),
                                     TIMEOUT_MS);
            QCOMPARE(window->Panel("again", "p")->property("trail").toString(),
                     QString("T"));
        }
        // The panel of the other plugin is the one it was.
        QVERIFY(window->Call("open", "still.p"));
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "still", "p"), TIMEOUT_MS);
        QCOMPARE(window->Panels->Made(), (QStringList{"still.p", "again.p"}));
        QVERIFY(Problems(*window).isEmpty());
    }

    // What a panel draws outside its place is cut: its red child reaches over
    // the header, and the header stays as it is.
    void APanelIsCutAtItsPlace() {
        QVERIFY(AddPlugin(
            {"wide", QJsonArray{Entry("p", FileOf("p"), "Wide")}, {}}));
        QVERIFY(WriteFile(Daemon_->PluginsPath() + "/wide/" + FileOf("p"),
                          WIDE_QML));
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QVERIFY(window->Call("open", "wide.p"));
        QQuickItem* area = window->Area();
        QTRY_VERIFY_WITH_TIMEOUT(window->Panel("wide", "p") != nullptr &&
                                     window->Panel("wide", "p")->height() > 10,
                                 TIMEOUT_MS);
        QQuickItem* body = FindByName(area, "bottomPanelBody");
        QVERIFY(body != nullptr);
        QVERIFY(body->clip());
        QQuickItem* header = FindByName(area, "bottomPanelHeader");
        QVERIFY(header != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(
            area->height(), area->property("defaultAreaHeight").toDouble(),
            TIMEOUT_MS);

        QSignalSpy swapped(window->Window(), &QQuickWindow::frameSwapped);
        window->Window()->update();
        QVERIFY(swapped.wait(TIMEOUT_MS) || !swapped.isEmpty());
        QSharedPointer<QQuickItemGrabResult> result = area->grabToImage();
        QVERIFY(!result.isNull());
        bool ready = false;
        connect(result.data(), &QQuickItemGrabResult::ready, this,
                [&ready] { ready = true; });
        QTRY_VERIFY_WITH_TIMEOUT(ready, TIMEOUT_MS);
        const QImage image = result->image();
        const qreal scale = image.width() / area->width();
        // In the header, between its title and its button, and in the body.
        const QPoint inHeader(qRound(area->width() / 2 * scale),
                              qRound((1 + header->height() / 2) * scale));
        const QPoint inBody(qRound(area->width() / 2 * scale),
                            qRound((area->height() - 10) * scale));
        QCOMPARE(image.pixelColor(inBody), QColor("#ff0000"));
        QCOMPARE(image.pixelColor(inHeader),
                 window->Singleton->theme()->surface());
    }

    // The window is no lower than its rows: the area adds its minimum to the
    // minimum of the window while it is open, a few lines of the window font
    // and the header, and gives it back when it closes.
    void TheMinimumHeightOfTheWindowGrowsWhileTheAreaIsOpen() {
        QVERIFY(AddPlugin({"tools",
                           QJsonArray{Entry("log", FileOf("log"), "Log")},
                           {"log"}}));
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        // The bar of the status items (the driver's) is one of the rows: it
        // is there, and drawn once the layout has counted it.
        QQuickItem* bar =
            FindByName(window->Window()->contentItem(), "statusBar");
        QVERIFY(bar != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible() && bar->height() > 1,
                                 TIMEOUT_MS);
        QSignalSpy swapped(window->Window(), &QQuickWindow::frameSwapped);
        window->Window()->update();
        QVERIFY(swapped.wait(TIMEOUT_MS) || !swapped.isEmpty());
        const double closed = window->MinimumHeight();
        QVERIFY(closed > bar->height());
        QVERIFY(window->Call("open", "tools.log"));
        QQuickItem* area = window->Area();
        const double minimum = area->property("minimumAreaHeight").toDouble();
        const double line = area->property("lineHeight").toDouble();
        const double header = area->property("headerHeight").toDouble();
        QVERIFY(line > 0);
        QVERIFY(minimum >= header + 3 * line);
        QTRY_COMPARE_WITH_TIMEOUT(window->MinimumHeight(), closed + minimum,
                                  TIMEOUT_MS);
        QVERIFY(window->Call("close"));
        QTRY_COMPARE_WITH_TIMEOUT(window->MinimumHeight(), closed, TIMEOUT_MS);
        QVERIFY(window->Call("toggle", "tools.log"));
        QTRY_COMPARE_WITH_TIMEOUT(window->MinimumHeight(), closed + minimum,
                                  TIMEOUT_MS);
    }

    // A window made lower than the area and the layout want gives the room back
    // from the area, not from the layout: the layout keeps its minimum, and the
    // area its own.
    void AWindowThatIsLowerTakesTheRoomFromTheArea() {
        QVERIFY(AddPlugin({"tools",
                           QJsonArray{Entry("log", FileOf("log"), "Log")},
                           {"log"}}));
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(window->Call("open", "tools.log"));
        QQuickItem* area = window->Area();
        QQuickItem* layout = window->Layout();
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "log"),
                                 TIMEOUT_MS);
        const double minimum = area->property("minimumAreaHeight").toDouble();
        const double layoutMinimum =
            layout->property("minimumHeight").toDouble();
        const double wanted = area->property("defaultAreaHeight").toDouble();
        QTRY_COMPARE_WITH_TIMEOUT(area->height(), wanted, TIMEOUT_MS);

        // 30 px above the least the window can be: less than the area wants.
        QTRY_VERIFY_WITH_TIMEOUT(window->MinimumHeight() > 0, TIMEOUT_MS);
        const int low = qCeil(window->MinimumHeight()) + 30;
        window->Window()->resize(window->Window()->width(), low);
        QTRY_COMPARE_WITH_TIMEOUT(window->Window()->height(), low, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(area->height() < wanted, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(area->height() >= minimum, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(layout->height() >= layoutMinimum, TIMEOUT_MS);
        QQuickItem* content = window->Window()->contentItem();
        QQuickItem* bar = FindByName(content, "statusBar");
        QVERIFY(bar != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(
            area->mapToItem(content, QPointF(0, area->height())).y(),
            bar->mapToItem(content, QPointF(0, 0)).y(), TIMEOUT_MS);
    }

    // The divider changes the height by what it is dragged; dragged up as far
    // as it goes the layout keeps its minimum, dragged down the area keeps its
    // own; and the drag does not go beyond either while the pointer does.
    void TheDividerDragIsClampedAtBothEnds() {
        QVERIFY(AddPlugin({"tools",
                           QJsonArray{Entry("log", FileOf("log"), "Log")},
                           {"log"}}));
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(window->Call("open", "tools.log"));
        QQuickItem* area = window->Area();
        QQuickItem* layout = window->Layout();
        QTRY_VERIFY_WITH_TIMEOUT(ShowsPanel(*window, "tools", "log"),
                                 TIMEOUT_MS);
        const double minimum = area->property("minimumAreaHeight").toDouble();
        const double layoutMinimum =
            layout->property("minimumHeight").toDouble();
        QTRY_COMPARE_WITH_TIMEOUT(
            area->height(), area->property("defaultAreaHeight").toDouble(),
            TIMEOUT_MS);
        const double layoutBefore = layout->height();
        QVERIFY(area->height() > minimum + 30);

        // Up by 40 px: 40 px higher, and the layout 40 px lower.
        const double before = area->height();
        const int handleY = HandleCenter(*window).y();
        DragHandleTo(*window, handleY - 40);
        QTRY_COMPARE_WITH_TIMEOUT(area->height(), before + 40, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(layout->height(), layoutBefore - 40,
                                  TIMEOUT_MS);

        // Down by 30 px.
        DragHandleTo(*window, HandleCenter(*window).y() + 30);
        QTRY_COMPARE_WITH_TIMEOUT(area->height(), before + 10, TIMEOUT_MS);

        // As far up as the window goes: the layout keeps its minimum.
        DragHandleTo(*window, 0);
        QTRY_COMPARE_WITH_TIMEOUT(layout->height(), layoutMinimum, TIMEOUT_MS);
        const double total = layoutBefore + before;
        QTRY_COMPARE_WITH_TIMEOUT(area->height(), total - layoutMinimum,
                                  TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "dragged-up"));
        // Pulled past the top and let go: the same height, with a drag that
        // starts again from there.
        DragHandleTo(*window, 0);
        QTRY_COMPARE_WITH_TIMEOUT(layout->height(), layoutMinimum, TIMEOUT_MS);

        // As far down as the window goes: the area keeps its minimum.
        DragHandleTo(*window, window->Window()->height() - 1);
        QTRY_COMPARE_WITH_TIMEOUT(area->height(), minimum, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(layout->height(), total - minimum,
                                  TIMEOUT_MS);
        QVERIFY(area->isVisible());
        QVERIFY(ShowsPanel(*window, "tools", "log"));
        // The height stays when the area is closed and opened again.
        QVERIFY(window->Call("close"));
        QTRY_VERIFY_WITH_TIMEOUT(!area->isVisible(), TIMEOUT_MS);
        QVERIFY(window->Call("open", "tools.log"));
        QTRY_COMPARE_WITH_TIMEOUT(area->height(), minimum, TIMEOUT_MS);
        QVERIFY(Problems(*window).isEmpty());
    }
};

QTEST_MAIN(BottomPanelTest)
#include "bottom_panel_test.moc"
