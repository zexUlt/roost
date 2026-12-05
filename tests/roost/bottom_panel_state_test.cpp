// The state of the bottom area in `layout.json` (design.md §6, §8):
// the optional key `bottomPanel: {open, panel, height}`, written by its own
// `store.patch` when the area opens, closes or switches panel and at the end of
// a divider drag, read once at the start. The real window (Main.qml), the real
// loader and roost::BottomPanels against the real roostd; fixture plugins
// contribute the panels, a status item calls Roost.bottomPanel as a plugin
// would. ROOST_CONFIG is roostd's own temporary tree, so the real settings of
// the user are never read. The pure reading of the key is the first cases.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

#include <csignal>
#include <functional>
#include <memory>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "helpers/counting_proxy.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/window_teardown.hpp"
#include "qml_api/bottom_panel.hpp"
#include "qml_api/roost_singleton.hpp"
#include "roost/bottom_panels.hpp"
#include "roost/controls_style.hpp"
#include "roost/layout_model.hpp"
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

const QByteArray PANEL_QML = R"(
import QtQuick
Item {
    property bool shown: false
}
)";

// What a plugin does to open the area: a status item that calls the API.
const QByteArray DRIVER_QML = R"(
import QtQuick
import Roost.Api
Item {
    objectName: "driver"
    implicitWidth: 10
    function open(id) { Roost.bottomPanel.open(id); }
    function close() { Roost.bottomPanel.close(); }
}
)";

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

QJsonObject Entry(const QString& id) {
    return {{"id", id}, {"qml", "qml/p.qml"}, {"title", id}};
}

}  // namespace

// One window of roost over a roostd: its own Api, engine, loader and the
// controller of the bottom area.
struct StateWindow {
    std::unique_ptr<api::Api> Api = std::make_unique<api::Api>();
    std::unique_ptr<QQmlApplicationEngine> Engine =
        std::make_unique<QQmlApplicationEngine>();
    RoostSingleton* Singleton = nullptr;
    std::unique_ptr<roost::sdk_host::NativePlugins> Natives;
    std::unique_ptr<PluginLoader> Loader;
    std::unique_ptr<StatusItems> Items;
    std::unique_ptr<BottomPanels> Panels;

    ~StateWindow() {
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
    QString Current() const { return Singleton->bottomPanel()->current(); }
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
    // The area is shown with the panel `fullId` in its body.
    bool Shows(const QString& fullId) const {
        QQuickItem* area = Area();
        return area != nullptr && area->isVisible() && Current() == fullId &&
               area->property("panel").toMap().value("fullId").toString() ==
                   fullId &&
               area->height() > 0;
    }
    double Dragged() const {
        return Area()->property("draggedHeight").toDouble();
    }
    QPoint HandleCenter() const {
        QQuickItem* handle = FindByName(Area(), "bottomPanelHandle");
        return handle
            ->mapToScene(QPointF(handle->width() / 2, handle->height() / 2))
            .toPoint();
    }
    // A drag of the divider from where it is to the y of the window, in steps:
    // the press and the moves, and then the release.
    void DragBegin(int y) const {
        QQuickWindow* quick = Window();
        const QPoint from = HandleCenter();
        QTest::mouseMove(quick, from);
        QTest::mousePress(quick, Qt::LeftButton, Qt::NoModifier, from);
        const int steps = 4;
        for (int i = 1; i <= steps; ++i) {
            QTest::mouseMove(
                quick, QPoint(from.x(), from.y() + (y - from.y()) * i / steps));
        }
    }
    void DragEnd(int y) const {
        QTest::mouseRelease(Window(), Qt::LeftButton, Qt::NoModifier,
                            QPoint(HandleCenter().x(), y));
    }
    void DragTo(int y) const {
        DragBegin(y);
        DragEnd(y);
    }
};

class BottomPanelStateTest : public QObject {
    Q_OBJECT

private:
    std::unique_ptr<testing::RoostdProcess> Daemon_;
    std::unique_ptr<testing::ScopedEnv> Config_;
    int Probes_ = 0;

    QString LayoutPath() const {
        return Daemon_->ConfigPath() + "/layout.json";
    }

    // The plugin `tools` with the panels `log` and `out`, and the driver.
    bool AddPlugins(const QStringList& panels = {"log", "out"},
                    const QString& id = "tools") {
        QJsonArray entries;
        for (const QString& panel : panels) {
            entries.append(Entry(panel));
        }
        const QJsonObject manifest{
            {"id", id},
            {"version", "0.1.0"},
            {"api", "0"},
            {"contributes", QJsonObject{{"bottomPanels", entries}}}};
        return WriteFile(Daemon_->PluginsPath() + '/' + id + "/qml/p.qml",
                         PANEL_QML) &&
               WriteFile(Daemon_->PluginsPath() + '/' + id + "/plugin.json",
                         QJsonDocument(manifest).toJson());
    }

    bool AddDriver() {
        const QJsonObject manifest{
            {"id", "driver"},
            {"version", "0.1.0"},
            {"api", "0"},
            {"contributes",
             QJsonObject{
                 {"statusItems", QJsonArray{QJsonObject{
                                     {"id", "d"}, {"qml", "qml/d.qml"}}}}}}};
        return WriteFile(Daemon_->PluginsPath() + "/driver/qml/d.qml",
                         DRIVER_QML) &&
               WriteFile(Daemon_->PluginsPath() + "/driver/plugin.json",
                         QJsonDocument(manifest).toJson());
    }

    // A layout document written before roostd starts.
    bool Seed(const QJsonObject& document) {
        QSaveFile file(LayoutPath());
        return QDir().mkpath(QFileInfo(LayoutPath()).absolutePath()) &&
               file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(document).toJson()) > 0 &&
               file.commit();
    }

    // What roostd keeps in layout.json.
    QJsonObject Stored() const {
        QFile file(LayoutPath());
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        return QJsonDocument::fromJson(file.readAll()).object();
    }

    QJsonObject StoredState() const {
        return Stored().value("bottomPanel").toObject();
    }

    // A window against the running roostd, made as in main(): the window, the
    // loader and the controller are made while the connection is not up, so
    // that the state is read when `Api::Connected` says it is. `before` runs
    // just before the controller is made (what it connects to a signal of the
    // Api or the loader is called before the controller's own slot); `settle`
    // waits for the connection, the list of plugins and the status item, else
    // the window is returned as main() has it at that point.
    std::unique_ptr<StateWindow> OpenWindow(
        const std::function<void(StateWindow&)>& before = {},
        bool settle = true, const QString& socket = {}) {
        auto window = std::make_unique<StateWindow>();
        QSignalSpy connected(window->Api.get(), &api::Api::Connected);
        window->Singleton = window->Engine->singletonInstance<RoostSingleton*>(
            "Roost.Api", "Roost");
        if (window->Singleton == nullptr) {
            return nullptr;
        }
        window->Singleton->setApi(*window->Api);
        window->Engine->loadFromModule("Roost.Shell", "Main");
        if (window->Engine->rootObjects().isEmpty() ||
            window->Window() == nullptr) {
            return nullptr;
        }
        window->Natives =
            std::make_unique<roost::sdk_host::NativePlugins>(*window->Api);
        window->Loader = std::make_unique<PluginLoader>(
            *window->Engine, window->Api->Plugins(), *window->Singleton,
            *window->Natives);
        window->Items =
            std::make_unique<StatusItems>(*window->Root(), *window->Loader);
        if (before) {
            before(*window);
        }
        window->Panels = std::make_unique<BottomPanels>(
            *window->Root(), *window->Loader, *window->Singleton->bottomPanel(),
            *window->Api);
        // The point of the order: nothing of roostd is there yet.
        if (window->Api->IsConnected() || window->Api->Plugins().IsLoaded() ||
            !connected.isEmpty()) {
            return nullptr;
        }
        // main() starts the connection before the controller is made, and
        // it is up later (the controller reads on `Api::Connected`); a local
        // socket may connect at once on Linux, so the test starts it here,
        // after the controller, for the state to come by the same signal on
        // every system.
        window->Api->Connect(socket.isEmpty() ? Daemon_->SocketPath() : socket);
        if (!settle) {
            return window;
        }
        if (!QTest::qWaitForWindowExposed(window->Window()) ||
            !(!connected.isEmpty() || connected.wait(TIMEOUT_MS)) ||
            !QTest::qWaitFor(
                [&] {
                    return window->Api->Plugins().IsLoaded() &&
                           window->Driver() != nullptr;
                },
                TIMEOUT_MS)) {
            return nullptr;
        }
        return window;
    }

    // A write of the window's own is the last thing roostd has handled when
    // this returns: the store answers requests and publishes events in the
    // order it handled them, so what the window had asked for earlier (the
    // read of the state and what it did) is done.
    bool Barrier(StateWindow& window) {
        const int probe = ++Probes_;
        // The events are published for a document that is warm: after a
        // reconnect it is until it is read again.
        if (!WaitFor(window.Api->Store().Get("layout"))) {
            return false;
        }
        QSignalSpy spy(&window.Api->Store(), &api::StoreService::Changed);
        window.Api->Store().Patch("layout", QJsonObject{{"probe", probe}});
        return QTest::qWaitFor(
            [&] {
                for (const auto& call : spy) {
                    if (call.at(0).toString() == "layout" &&
                        call.at(1).toJsonObject().value("probe").toInt() ==
                            probe) {
                        return true;
                    }
                }
                return false;
            },
            TIMEOUT_MS);
    }

    // The events `store.changed` of the layout so far.
    static QList<QJsonObject> Documents(const QSignalSpy& spy) {
        QList<QJsonObject> documents;
        for (const auto& call : spy) {
            if (call.at(0).toString() == "layout") {
                documents.append(call.at(1).toJsonObject());
            }
        }
        return documents;
    }

    // The documents as text, for the message of a failed check on their count.
    static QByteArray WrittenDocuments(const QList<QJsonObject>& documents) {
        QByteArray text = QByteArray::number(documents.size()) + " written:";
        for (const QJsonObject& document : documents) {
            text +=
                '\n' + QJsonDocument(document).toJson(QJsonDocument::Compact);
        }
        return text;
    }

    // roostd goes and comes back, as a restart of roost and roostd.
    bool RestartDaemon() {
        return Daemon_->Stop() && Daemon_->Start(ROOSTD_PATH);
    }

    // The window is closed, roostd restarted, a new window opened.
    std::unique_ptr<StateWindow> Restart(std::unique_ptr<StateWindow> window) {
        window.reset();
        return RestartDaemon() ? OpenWindow() : nullptr;
    }

    // The area open on tools.log with a drag of the divider that is done and
    // written: the height a drag that is cancelled goes back to. Returns that
    // height, or a negative number if the setup failed.
    double OpenOnLogWithADraggedHeight(StateWindow& window) {
        if (!window.Call("open", "tools.log") ||
            !QTest::qWaitFor([&] { return window.Shows("tools.log"); },
                             TIMEOUT_MS)) {
            return -1;
        }
        QQuickItem* area = window.Area();
        if (!QTest::qWaitFor(
                [&] {
                    return area->height() ==
                           area->property("defaultAreaHeight").toDouble();
                },
                TIMEOUT_MS)) {
            return -1;
        }
        window.DragTo(window.HandleCenter().y() - 30);
        const double kept = window.Dragged();
        // Written, so that what a cancelled drag does is the only thing the
        // window has left to write.
        if (kept <= 0 ||
            !QTest::qWaitFor(
                [&] {
                    return StoredState().value("height").toDouble() == kept;
                },
                TIMEOUT_MS) ||
            !Barrier(window)) {
            return -1;
        }
        return kept;
    }

    // A window made as main() makes it, in which `choose` is the user's choice
    // made as soon as the loader has the panels: before the state is read (the
    // answer of the read comes after the list of plugins, it was asked for
    // later) and before its height applies.
    std::unique_ptr<StateWindow> OpenWindowChoosingBeforeTheRead(
        const std::function<void(BottomPanel&)>& choose) {
        // The slot lives as long as the window, the function does not.
        const auto chosen = std::make_shared<bool>(false);
        const auto stateWasNotThere = std::make_shared<bool>(false);
        auto window = OpenWindow([&](StateWindow& made) {
            StateWindow* raw = &made;
            QObject::connect(
                made.Loader.get(), &PluginLoader::BottomPanelsChanged,
                made.Api.get(), [chosen, stateWasNotThere, choose, raw] {
                    if (*chosen || raw->Panels == nullptr ||
                        !raw->Panels->Ids().contains("tools.out")) {
                        return;
                    }
                    *chosen = true;
                    *stateWasNotThere = raw->Dragged() < 0;
                    choose(*raw->Singleton->bottomPanel());
                });
        });
        if (window == nullptr || !*chosen || !*stateWasNotThere) {
            return nullptr;
        }
        return window;
    }

    // Stops the roostd that this test started: a request sent after this is
    // not answered. roostd sleeps in its event loop, so the signal takes it at
    // once (as in AReadThatFailedIsAskedAgainAtTheNextConnection).
    static bool StopDaemonProcess(qint64 pid) {
        return ::kill(static_cast<pid_t>(pid), SIGSTOP) == 0;
    }

    // SIGCONT for a roostd that this test stopped, as long as it is the one it
    // started: a pid that was killed and reaped may be another process's now.
    void ResumeDaemonProcess(qint64 pid) {
        if (Daemon_ != nullptr && Daemon_->IsRunning() &&
            Daemon_->ProcessId() == pid) {
            ::kill(static_cast<pid_t>(pid), SIGCONT);
        }
    }

private slots:
    void initTestCase() { roost::SelectControlsStyle(); }

    void init() {
        Probes_ = 0;
        Daemon_ = std::make_unique<testing::RoostdProcess>();
        QVERIFY(Daemon_->IsValid());
        Config_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_CONFIG", Daemon_->ConfigPath().toUtf8());
    }

    void cleanup() {
        Daemon_.reset();
        Config_.reset();
    }

    void ParseReadsTheKeyAndNothingElse_data() {
        QTest::addColumn<QJsonValue>("document");
        QTest::addColumn<bool>("open");
        QTest::addColumn<QString>("panel");
        QTest::addColumn<double>("height");
        QTest::addColumn<int>("problems");

        const auto with = [](const QJsonValue& value) {
            return QJsonValue(
                QJsonObject{{"version", 1}, {"bottomPanel", value}});
        };
        QTest::newRow("no document")
            << QJsonValue() << false << QString() << -1.0 << 0;
        QTest::newRow("an old document without the key")
            << QJsonValue(QJsonObject{{"version", 1}, {"root", QJsonObject{}}})
            << false << QString() << -1.0 << 0;
        QTest::newRow("open on a panel at a height")
            << with(QJsonObject{
                   {"open", true}, {"panel", "tools.log"}, {"height", 240.5}})
            << true << "tools.log" << 240.5 << 0;
        QTest::newRow("closed keeps the panel and the height")
            << with(QJsonObject{
                   {"open", false}, {"panel", "tools.log"}, {"height", 200}})
            << false << "tools.log" << 200.0 << 0;
        QTest::newRow("no height until a drag")
            << with(QJsonObject{{"open", true}, {"panel", "tools.log"}}) << true
            << "tools.log" << -1.0 << 0;
        QTest::newRow("null is none") << with(QJsonValue(QJsonValue::Null))
                                      << false << QString() << -1.0 << 0;
        QTest::newRow("not an object")
            << with("open") << false << QString() << -1.0 << 1;
        QTest::newRow("open of another type")
            << with(QJsonObject{{"open", "yes"}, {"panel", "tools.log"}})
            << false << "tools.log" << -1.0 << 1;
        QTest::newRow("open with no panel") << with(QJsonObject{{"open", true}})
                                            << false << QString() << -1.0 << 1;
        QTest::newRow("open with a panel of another type")
            << with(QJsonObject{{"open", true}, {"panel", 5}}) << false
            << QString() << -1.0 << 1;
        QTest::newRow("an empty panel")
            << with(QJsonObject{{"open", true}, {"panel", ""}}) << false
            << QString() << -1.0 << 1;
        QTest::newRow("a height that is not positive")
            << with(QJsonObject{
                   {"open", true}, {"panel", "tools.log"}, {"height", 0}})
            << true << "tools.log" << -1.0 << 1;
        QTest::newRow("a height of another type")
            << with(QJsonObject{
                   {"open", true}, {"panel", "tools.log"}, {"height", "tall"}})
            << true << "tools.log" << -1.0 << 1;
        QTest::newRow("every field wrong")
            << with(QJsonObject{{"open", 1}, {"panel", false}, {"height", -3}})
            << false << QString() << -1.0 << 3;
    }

    void ParseReadsTheKeyAndNothingElse() {
        QFETCH(const QJsonValue, document);
        QFETCH(const bool, open);
        QFETCH(const QString, panel);
        QFETCH(const double, height);
        QFETCH(const int, problems);
        const BottomPanelState state = ParseBottomPanel(document);
        QVERIFY(state.Writable);
        QCOMPARE(state.Open, open);
        QCOMPARE(state.Panel, panel);
        QCOMPARE(state.Height.value_or(-1.0), height);
        QCOMPARE(state.Problems.size(), problems);
    }

    // A document of another version is not read and not to be written.
    void ADocumentOfAnotherVersionIsNotWritable() {
        const BottomPanelState state = ParseBottomPanel(QJsonObject{
            {"version", 2},
            {"bottomPanel", QJsonObject{{"open", true}, {"panel", "a.b"}}}});
        QVERIFY(!state.Writable);
        QVERIFY(!state.Open);
        QVERIFY(HasOnlyBottomPanel(QJsonObject{{"bottomPanel", 1}}));
        QVERIFY(!HasOnlyBottomPanel(QJsonObject{}));
        QVERIFY(!HasOnlyBottomPanel(
            QJsonObject{{"bottomPanel", 1}, {"version", 1}}));
    }

    // Open on a panel, switch, drag, switch back; roostd and the window go and
    // come back: the area is open on the same panel at the same height.
    void TheOpenPanelAndTheDraggedHeightSurviveARestart() {
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QSignalSpy changed(&window->Api->Store(), &api::StoreService::Changed);
        QVERIFY(Barrier(*window));

        QVERIFY(window->Call("open", "tools.log"));
        QVERIFY(window->Call("open", "tools.out"));
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.out"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{{"open", true}, {"panel", "tools.out"}}), TIMEOUT_MS);

        // The drag: four moves and one write, with the height of the area.
        QQuickItem* area = window->Area();
        QTRY_COMPARE_WITH_TIMEOUT(
            area->height(), area->property("defaultAreaHeight").toDouble(),
            TIMEOUT_MS);
        const double before = area->height();
        window->DragTo(window->HandleCenter().y() - 40);
        QTRY_COMPARE_WITH_TIMEOUT(area->height(), before + 40, TIMEOUT_MS);
        const double dragged = area->height();
        QTRY_COMPARE_WITH_TIMEOUT(StoredState().value("height").toDouble(),
                                  dragged, TIMEOUT_MS);

        // The barrier: a write per move would be among the events before the
        // one of the next switch.
        QVERIFY(window->Call("open", "tools.log"));
        QTRY_COMPARE_WITH_TIMEOUT(StoredState().value("panel").toString(),
                                  QString("tools.log"), TIMEOUT_MS);
        // roostd writes the file before it sends the change: the barrier
        // takes the change of the switch in before the count.
        QVERIFY(Barrier(*window));
        const QList<QJsonObject> documents = Documents(changed);
        // The probe, two opens, the drag, the switch, the second probe.
        QCOMPARE(documents.size(), 6);
        QVERIFY(
            !documents[2].value("bottomPanel").toObject().contains("height"));
        QCOMPARE(
            documents[3].value("bottomPanel").toObject(),
            (QJsonObject{
                {"open", true}, {"panel", "tools.out"}, {"height", dragged}}));
        QCOMPARE(
            documents[4].value("bottomPanel").toObject(),
            (QJsonObject{
                {"open", true}, {"panel", "tools.log"}, {"height", dragged}}));

        window = Restart(std::move(window));
        QVERIFY(window != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.log"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(window->Area()->height(), dragged,
                                  TIMEOUT_MS);
        QCOMPARE(window->Dragged(), dragged);
        // The restore itself writes nothing: the state is what it was.
        QVERIFY(Barrier(*window));
        QCOMPARE(StoredState(), (QJsonObject{{"open", true},
                                             {"panel", "tools.log"},
                                             {"height", dragged}}));
    }

    void TheClosedStateSurvivesARestart() {
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        QVERIFY(window->Call("open", "tools.log"));
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.log"), TIMEOUT_MS);
        QVERIFY(window->Call("close"));
        QTRY_VERIFY_WITH_TIMEOUT(!window->Area()->isVisible(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(StoredState().value("open").toBool(true),
                                  false, TIMEOUT_MS);

        window = Restart(std::move(window));
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        QCOMPARE(window->Current(), QString());
        QVERIFY(!window->Area()->isVisible());
        QVERIFY(!window->Root()->property("bottomPanelCurrent").isValid() ||
                window->Root()->property("bottomPanelCurrent").isNull());
        QCOMPARE(window->Dragged(), -1.0);
        QVERIFY(!StoredState().value("open").toBool(true));
    }

    // A document of before: no key, other state of the window in it. The area
    // is closed at the default height, nothing is said, and the first write
    // keeps the rest of the document.
    void AnOldDocumentWithoutTheKeyReadsAsClosed() {
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        const QJsonObject old{
            {"version", 1},
            {"root", LayoutToJson(DefaultLayout()).value("root")},
            {"listsHidden", true}};
        QVERIFY(Seed(old));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        QCOMPARE(window->Current(), QString());
        QVERIFY(!window->Area()->isVisible());
        QCOMPARE(window->Dragged(), -1.0);

        QVERIFY(window->Call("open", "tools.out"));
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.out"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{{"open", true}, {"panel", "tools.out"}}), TIMEOUT_MS);
        const QJsonObject now = Stored();
        QCOMPARE(now.value("version"), old.value("version"));
        QCOMPARE(now.value("root"), old.value("root"));
        QCOMPARE(now.value("listsHidden"), QJsonValue(true));
    }

    void AMalformedValueIsIgnoredWithAWarning_data() {
        QTest::addColumn<QJsonValue>("value");
        QTest::addColumn<QStringList>("warnings");
        QTest::addColumn<double>("dragged");

        QTest::newRow("not an object")
            << QJsonValue("open")
            << QStringList{"bottomPanel: must be an object"} << -1.0;
        QTest::newRow("every field wrong")
            << QJsonValue(
                   QJsonObject{{"open", "yes"}, {"panel", 5}, {"height", -3}})
            << QStringList{"bottomPanel\\.open: ", "bottomPanel\\.panel: ",
                           "bottomPanel\\.height: "}
            << -1.0;
        QTest::newRow("open with no panel")
            << QJsonValue(QJsonObject{{"open", true}, {"height", 200}})
            << QStringList{"bottomPanel: open with no panel"} << 200.0;
    }

    void AMalformedValueIsIgnoredWithAWarning() {
        QFETCH(const QJsonValue, value);
        QFETCH(const QStringList, warnings);
        QFETCH(const double, dragged);
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(Seed(QJsonObject{{"version", 1}, {"bottomPanel", value}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        for (const QString& warning : warnings) {
            QTest::ignoreMessage(
                QtWarningMsg, QRegularExpression("^roost: layout: " + warning));
        }
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        QCOMPARE(window->Current(), QString());
        QVERIFY(!window->Area()->isVisible());
        // A height that is fine applies; a bad one does not.
        QCOMPARE(window->Dragged(), dragged);

        // The window works, and what it writes next is a good value.
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(window->Call("open", "tools.log"));
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.log"), TIMEOUT_MS);
        QJsonObject good{{"open", true}, {"panel", "tools.log"}};
        if (dragged > 0) {
            good.insert("height", dragged);
        }
        QTRY_COMPARE_WITH_TIMEOUT(StoredState(), good, TIMEOUT_MS);
    }

    // The stored panel waits for the first list of plugins and no longer: its
    // plugin is not there, the area stays closed, and a plugin that comes later
    // (here with roostd started again) does not open the area by itself. The
    // stored state is not touched.
    void ThePanelOfAPluginThatLoadsLaterDoesNotOpenTheAreaByItself() {
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        const QJsonObject state{
            {"open", true}, {"panel", "late.log"}, {"height", 230}};
        QVERIFY(Seed(QJsonObject{{"version", 1}, {"bottomPanel", state}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        QCOMPARE(window->Current(), QString());
        QVERIFY(!window->Area()->isVisible());
        // The height applies before the panel is there; the state is not
        // touched.
        QCOMPARE(window->Dragged(), 230.0);
        QCOMPARE(StoredState(), state);

        QSignalSpy reconnected(window->Api.get(), &api::Api::Connected);
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddPlugins({"log"}, "late"));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(reconnected.count() > 0 || reconnected.wait(TIMEOUT_MS));
        QTRY_VERIFY_WITH_TIMEOUT(window->Panels->Ids().contains("late.log"),
                                 TIMEOUT_MS);
        // The state is read again after the connection is back; what the
        // window did with it is done when the barrier answers.
        QVERIFY(Barrier(*window));
        QCOMPARE(window->Current(), QString());
        QVERIFY(!window->Area()->isVisible());
        QCOMPARE(StoredState(), state);
    }

    // The user opened a panel before the stored state came: the stored one
    // does not take the area from them, its height applies, and the choice is
    // what is written. The window is made as main() makes it, so the state
    // is read when the connection is up; the user's open is made when the
    // loader has the panels, and the answer of the read comes after the list
    // of plugins (it was asked for later).
    void AChoiceMadeBeforeTheStoredStateArrivesIsNotTakenAway() {
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(
            Seed(QJsonObject{{"version", 1},
                             {"bottomPanel", QJsonObject{{"open", true},
                                                         {"panel", "tools.log"},
                                                         {"height", 230}}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindowChoosingBeforeTheRead(
            [](BottomPanel& panel) { panel.open("tools.out"); });
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.out"), TIMEOUT_MS);
        QCOMPARE(window->Current(), QString("tools.out"));
        QCOMPARE(window->Dragged(), 230.0);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{
                {"open", true}, {"panel", "tools.out"}, {"height", 230}}),
            TIMEOUT_MS);
    }

    // The user opened a panel and closed the area again before the stored state
    // came: the area is closed when the answer comes, and that is a choice as
    // much as an open one, so the stored panel does not open over it, and the
    // close is what is written (the panel the key had is kept).
    void ACloseMadeBeforeTheStoredStateArrivesIsNotTakenAway() {
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(
            Seed(QJsonObject{{"version", 1},
                             {"bottomPanel", QJsonObject{{"open", true},
                                                         {"panel", "tools.log"},
                                                         {"height", 230}}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindowChoosingBeforeTheRead([](BottomPanel& panel) {
            panel.open("tools.out");
            panel.close();
        });
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        QCOMPARE(window->Current(), QString());
        QVERIFY(!window->Area()->isVisible());
        QCOMPARE(window->Dragged(), 230.0);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{
                {"open", false}, {"panel", "tools.log"}, {"height", 230}}),
            TIMEOUT_MS);
        // And it stays so: nothing opens the area later.
        QVERIFY(Barrier(*window));
        QCOMPARE(window->Current(), QString());
    }

    // roostd goes while the read of the state is in flight (it is stopped, so
    // that the request is not answered, and killed): the read failed, and it
    // is asked again when the connection is back, so that the state applies
    // and the writes are possible.
    void AReadThatFailedIsAskedAgainAtTheNextConnection() {
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(
            Seed(QJsonObject{{"version", 1},
                             {"bottomPanel", QJsonObject{{"open", true},
                                                         {"panel", "tools.out"},
                                                         {"height", 230}}}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        const auto pid = static_cast<pid_t>(Daemon_->ProcessId());
        QVERIFY(pid > 0);
        // If the test fails while roostd is stopped, it is let go; once it is
        // killed and reaped the pid is not touched.
        const auto resume =
            qScopeGuard([this, pid] { ResumeDaemonProcess(pid); });
        bool stopped = false;
        // Before the controller's own slot: roostd is stopped before the
        // request of the state is sent.
        auto window = OpenWindow(
            [&](StateWindow& made) {
                QObject::connect(
                    made.Api.get(), &api::Api::Connected, made.Api.get(),
                    [&, pid] { stopped = ::kill(pid, SIGSTOP) == 0; });
            },
            false);
        QVERIFY(window != nullptr);
        QSignalSpy lost(window->Api.get(), &api::Api::Disconnected);
        QSignalSpy back(window->Api.get(), &api::Api::Connected);
        QTRY_VERIFY_WITH_TIMEOUT(stopped, TIMEOUT_MS);
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("^roost: the state of the bottom panel could "
                               "not be read"));
        QCOMPARE(::kill(pid, SIGKILL), 0);
        QVERIFY(Daemon_->Stop());
        QVERIFY(lost.wait(TIMEOUT_MS) || lost.count() > 0);
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(back.count() > 0 || back.wait(TIMEOUT_MS));
        QVERIFY(QTest::qWaitForWindowExposed(window->Window()));
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.out"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(window->Area()->height(), 230.0, TIMEOUT_MS);

        // The writes are possible: a switch is written.
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QTRY_VERIFY_WITH_TIMEOUT(window->Driver() != nullptr, TIMEOUT_MS);
        QVERIFY(window->Call("open", "tools.log"));
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{
                {"open", true}, {"panel", "tools.log"}, {"height", 230}}),
            TIMEOUT_MS);
    }

    // The user changes the area while roostd is away: it is not written then,
    // and when roostd is back, the choice is written after the state is read
    // (the stored one is not applied over it), the area stays as the user left
    // it.
    void AChoiceMadeWhileRoostdIsAwayIsWrittenWhenItIsBack() {
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        QVERIFY(window->Call("open", "tools.log"));
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{{"open", true}, {"panel", "tools.log"}}), TIMEOUT_MS);

        // Closed while it is away.
        {
            QSignalSpy lost(window->Api.get(), &api::Api::Disconnected);
            QSignalSpy back(window->Api.get(), &api::Api::Connected);
            QVERIFY(Daemon_->Stop());
            QVERIFY(lost.wait(TIMEOUT_MS) || lost.count() > 0);
            QVERIFY(window->Call("close"));
            QTRY_VERIFY_WITH_TIMEOUT(!window->Area()->isVisible(), TIMEOUT_MS);
            QVERIFY(Daemon_->Start(ROOSTD_PATH));
            QVERIFY(back.count() > 0 || back.wait(TIMEOUT_MS));
            QTRY_COMPARE_WITH_TIMEOUT(StoredState().value("open").toBool(true),
                                      false, TIMEOUT_MS);
            QVERIFY(Barrier(*window));
            QCOMPARE(window->Current(), QString());
            QVERIFY(!window->Area()->isVisible());
        }
        // Another panel, opened while it is away.
        {
            QSignalSpy lost(window->Api.get(), &api::Api::Disconnected);
            QSignalSpy back(window->Api.get(), &api::Api::Connected);
            QVERIFY(Daemon_->Stop());
            QVERIFY(lost.wait(TIMEOUT_MS) || lost.count() > 0);
            QVERIFY(window->Call("open", "tools.out"));
            QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.out"), TIMEOUT_MS);
            QVERIFY(Daemon_->Start(ROOSTD_PATH));
            QVERIFY(back.count() > 0 || back.wait(TIMEOUT_MS));
            QTRY_COMPARE_WITH_TIMEOUT(
                StoredState(),
                (QJsonObject{{"open", true}, {"panel", "tools.out"}}),
                TIMEOUT_MS);
            QVERIFY(Barrier(*window));
            QCOMPARE(window->Current(), QString("tools.out"));
        }
        // Back to normal: the next switch is written as it is.
        QVERIFY(window->Call("open", "tools.log"));
        QTRY_COMPARE_WITH_TIMEOUT(StoredState().value("panel").toString(),
                                  QString("tools.log"), TIMEOUT_MS);
    }

    // The user's patch is in flight when roostd dies (it is stopped, so that it
    // does not answer, and killed): the choice is not written, so it is the
    // choice that is written again when roostd is back, not the stored state
    // that is applied over it.
    void AChoiceWhoseAnswerNeverCameIsWrittenAtTheNextConnection() {
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        const qint64 pid = Daemon_->ProcessId();
        QVERIFY(pid > 0);
        const auto resume =
            qScopeGuard([this, pid] { ResumeDaemonProcess(pid); });
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        // The state is read and writable, and nothing is stored for the area.
        QVERIFY(Barrier(*window));
        QVERIFY(StoredState().isEmpty());
        QVERIFY(StopDaemonProcess(pid));
        QSignalSpy lost(window->Api.get(), &api::Api::Disconnected);
        QSignalSpy back(window->Api.get(), &api::Api::Connected);

        QVERIFY(window->Call("open", "tools.log"));
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.log"), TIMEOUT_MS);
        // The patch went to a roostd that does not handle it.
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("^roost: the state of the bottom panel was not "
                               "saved"));
        QCOMPARE(::kill(static_cast<pid_t>(pid), SIGKILL), 0);
        QVERIFY(Daemon_->Stop());
        QVERIFY(lost.wait(TIMEOUT_MS) || lost.count() > 0);
        QVERIFY(StoredState().isEmpty());

        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(back.count() > 0 || back.wait(TIMEOUT_MS));
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{{"open", true}, {"panel", "tools.log"}}), TIMEOUT_MS);
        QCOMPARE(window->Current(), QString("tools.log"));
    }

    // Two choices are in flight, roostd answers the first one when the second
    // has arrived, and the second is never answered (the connection goes with
    // it): the answer to the first patch does not clear the choice, the last
    // choice is written again when the connection is back. The proxy answers
    // as the test says; roostd has written both patches by then, so another
    // writer changes the panel in the store, and the write that follows the
    // reconnect is the one that puts the last choice back.
    void TheAnswerToAnEarlierPatchDoesNotClearALaterChoice() {
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        testing::CountingProxy proxy(
            QFileInfo(Daemon_->SocketPath()).absolutePath() + "/proxy.sock",
            Daemon_->SocketPath());
        QVERIFY(proxy.Listen());
        api::Api other;
        QSignalSpy otherConnected(&other, &api::Api::Connected);
        other.Connect(Daemon_->SocketPath());
        QVERIFY(otherConnected.count() > 0 || otherConnected.wait(TIMEOUT_MS));
        auto window = OpenWindow({}, true, proxy.Path());
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));

        proxy.HoldAnswers("store.patch");
        QVERIFY(window->Call("open", "tools.log"));
        QVERIFY(window->Call("open", "tools.out"));
        // Both patches are handled by roostd (in the order they were sent).
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{{"open", true}, {"panel", "tools.out"}}), TIMEOUT_MS);
        QVERIFY(WaitFor(other.Store().Patch(
            "layout", QJsonObject{{"bottomPanel",
                                   QJsonObject{{"panel", "other.log"}}}})));
        QTRY_COMPARE_WITH_TIMEOUT(StoredState().value("panel").toString(),
                                  QString("other.log"), TIMEOUT_MS);

        QSignalSpy lost(window->Api.get(), &api::Api::Disconnected);
        QSignalSpy back(window->Api.get(), &api::Api::Connected);
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("^roost: the state of the bottom panel was not "
                               "saved"));
        // The answer to the first patch is the only one that gets through; what
        // the proxy writes comes before the end of the connection.
        proxy.ReleaseFirstHeld();
        proxy.DropClients();
        QVERIFY(lost.count() > 0 || lost.wait(TIMEOUT_MS));
        QVERIFY(back.count() > 0 || back.wait(TIMEOUT_MS));
        QTRY_COMPARE_WITH_TIMEOUT(StoredState().value("panel").toString(),
                                  QString("tools.out"), TIMEOUT_MS);
        QCOMPARE(window->Current(), QString("tools.out"));
    }

    // The area is closed by its plugin in the middle of a drag of the divider
    // (the plugin is loaded again, the area closes and opens again): the drag
    // is canceled, the area is at the height it had before the drag, and that
    // is not a choice of the user: nothing is written until the user makes
    // one, and then it is the height from before the drag that is.
    //
    // The plugin's close comes inside ResetQuietly, where nothing is written
    // with or without the guard in OnDragFinished; the guard is held by
    // TheUserClosingTheAreaInTheMiddleOfADragWritesTheCloseOnce.
    void APluginThatClosesTheAreaInTheMiddleOfADragCancelsItAndWritesNothing() {
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        const double kept = OpenOnLogWithADraggedHeight(*window);
        QVERIFY(kept > 0);
        QSignalSpy changed(&window->Api->Store(), &api::StoreService::Changed);

        // Down: the area has room to give, not to take.
        const int y = window->HandleCenter().y() + 30;
        window->DragBegin(y);
        QTRY_VERIFY_WITH_TIMEOUT(window->Dragged() < kept, TIMEOUT_MS);
        QSignalSpy canceled(window->Area(), SIGNAL(dragFinished()));
        window->Loader->Reload("tools");
        window->DragEnd(y);
        // The drag did end by the area going: the signal is the one the
        // controller answers.
        QCOMPARE(canceled.count(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.log"), TIMEOUT_MS);
        QCOMPARE(window->Dragged(), kept);
        QTRY_COMPARE_WITH_TIMEOUT(window->Area()->height(), kept, TIMEOUT_MS);
        QVERIFY(Barrier(*window));
        // The barrier's own write is the only one.
        QCOMPARE(Documents(changed).size(), 1);
        QCOMPARE(StoredState(), (QJsonObject{{"open", true},
                                             {"panel", "tools.log"},
                                             {"height", kept}}));

        // The user's next choice writes the height from before the drag.
        QVERIFY(window->Call("open", "tools.out"));
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{
                {"open", true}, {"panel", "tools.out"}, {"height", kept}}),
            TIMEOUT_MS);
    }

    // The first drag (no stored height, the area is at the default one) is
    // cancelled by the plugin that closes the area: the area goes back to the
    // default height, not to the one the drag reached, and the next choice of
    // the user writes no height.
    void ACancelledFirstDragLeavesTheDefaultHeight() {
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        QVERIFY(window->Call("open", "tools.log"));
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.log"), TIMEOUT_MS);
        QQuickItem* area = window->Area();
        const double normal = area->property("defaultAreaHeight").toDouble();
        QTRY_COMPARE_WITH_TIMEOUT(area->height(), normal, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{{"open", true}, {"panel", "tools.log"}}), TIMEOUT_MS);
        // roostd writes the file before it sends the change: the barrier takes
        // the change of the open in, so that it is not counted below.
        QVERIFY(Barrier(*window));
        QCOMPARE(window->Dragged(), -1.0);
        QSignalSpy changed(&window->Api->Store(), &api::StoreService::Changed);

        const int y = window->HandleCenter().y() + 30;
        window->DragBegin(y);
        QTRY_VERIFY_WITH_TIMEOUT(window->Dragged() >= 0, TIMEOUT_MS);
        QSignalSpy canceled(area, SIGNAL(dragFinished()));
        window->Loader->Reload("tools");
        window->DragEnd(y);
        QCOMPARE(canceled.count(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.log"), TIMEOUT_MS);
        QCOMPARE(window->Dragged(), -1.0);
        QTRY_COMPARE_WITH_TIMEOUT(window->Area()->height(), normal, TIMEOUT_MS);
        QVERIFY(Barrier(*window));
        // The barrier's own write is the only one.
        const QList<QJsonObject> documents = Documents(changed);
        QVERIFY2(documents.size() == 1, WrittenDocuments(documents));

        // The user's next choice writes no height.
        QVERIFY(window->Call("open", "tools.out"));
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{{"open", true}, {"panel", "tools.out"}}), TIMEOUT_MS);
    }

    // The user closes the area while the divider is held: the close is the
    // choice and is written once, with the height from before the drag; the
    // cancel of the drag that comes with it writes nothing of its own.
    void TheUserClosingTheAreaInTheMiddleOfADragWritesTheCloseOnce() {
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        const double kept = OpenOnLogWithADraggedHeight(*window);
        QVERIFY(kept > 0);
        QSignalSpy changed(&window->Api->Store(), &api::StoreService::Changed);

        const int y = window->HandleCenter().y() + 30;
        window->DragBegin(y);
        QTRY_VERIFY_WITH_TIMEOUT(window->Dragged() < kept, TIMEOUT_MS);
        QSignalSpy canceled(window->Area(), SIGNAL(dragFinished()));
        QVERIFY(window->Call("close"));
        QTRY_VERIFY_WITH_TIMEOUT(!window->Area()->isVisible(), TIMEOUT_MS);
        window->DragEnd(y);
        QCOMPARE(canceled.count(), 1);
        QCOMPARE(window->Dragged(), kept);
        QTRY_COMPARE_WITH_TIMEOUT(StoredState().value("open").toBool(true),
                                  false, TIMEOUT_MS);
        QVERIFY(Barrier(*window));
        // The close and the barrier's own write.
        const QList<QJsonObject> documents = Documents(changed);
        QCOMPARE(documents.size(), 2);
        QCOMPARE(
            documents[0].value("bottomPanel").toObject(),
            (QJsonObject{
                {"open", false}, {"panel", "tools.log"}, {"height", kept}}));
    }

    // The end of a drag writes the height only, and only while the area is
    // open: the signal of a drag that ends with the area closed writes nothing.
    // What is written is told by the patch's own effect: the rest of the key
    // is changed in the store first, and a patch that carried more than the
    // height would put the area's open and panel over it.
    void TheEndOfADragWritesOnlyTheHeightOfAnOpenArea() {
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        QVERIFY(window->Call("open", "tools.log"));
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{{"open", true}, {"panel", "tools.log"}}), TIMEOUT_MS);
        // Another panel in the store, as if another writer had been there.
        window->Api->Store().Patch(
            "layout",
            QJsonObject{{"bottomPanel", QJsonObject{{"panel", "other.log"}}}});
        QTRY_COMPARE_WITH_TIMEOUT(StoredState().value("panel").toString(),
                                  QString("other.log"), TIMEOUT_MS);
        QSignalSpy changed(&window->Api->Store(), &api::StoreService::Changed);
        window->Area()->setProperty("draggedHeight", 250);
        QVERIFY(QMetaObject::invokeMethod(window->Area(), "dragFinished"));
        QTRY_COMPARE_WITH_TIMEOUT(StoredState().value("height").toDouble(),
                                  250.0, TIMEOUT_MS);
        QCOMPARE(StoredState(),
                 (QJsonObject{
                     {"open", true}, {"panel", "other.log"}, {"height", 250}}));

        // The area is closed now.
        QVERIFY(window->Call("close"));
        QTRY_COMPARE_WITH_TIMEOUT(StoredState().value("open").toBool(true),
                                  false, TIMEOUT_MS);
        // roostd writes the file before it sends the change: the barrier
        // takes the change of the close in before the count.
        QVERIFY(Barrier(*window));
        const qsizetype written = Documents(changed).size();
        QVERIFY(QMetaObject::invokeMethod(window->Area(), "dragFinished"));
        QVERIFY(Barrier(*window));
        // The barrier's own write is the one more document.
        QCOMPARE(Documents(changed).size(), written + 1);
    }

    // A panel that never appears leaves the area closed and the stored state
    // alone; the user opening another panel is a choice that replaces it, and
    // the stored panel does not take the area from them if it comes later.
    void APanelThatNeverAppearsLeavesTheAreaClosedAndTheStateAlone() {
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        const QJsonObject state{
            {"open", true}, {"panel", "gone.log"}, {"height", 230}};
        QVERIFY(Seed(QJsonObject{{"version", 1}, {"bottomPanel", state}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        QCOMPARE(window->Current(), QString());
        QVERIFY(!window->Area()->isVisible());
        QCOMPARE(StoredState(), state);

        QVERIFY(window->Call("open", "tools.out"));
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.out"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{
                {"open", true}, {"panel", "tools.out"}, {"height", 230}}),
            TIMEOUT_MS);

        // The plugin of the old state comes: the area stays on the user's
        // panel.
        QSignalSpy changed(&window->Api->Plugins(),
                           &api::PluginService::Changed);
        QSignalSpy reconnected(window->Api.get(), &api::Api::Connected);
        QVERIFY(Daemon_->Stop());
        QVERIFY(AddPlugins({"log"}, "gone"));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QVERIFY(changed.wait(TIMEOUT_MS * 2) || changed.count() > 0);
        QVERIFY(reconnected.count() > 0 || reconnected.wait(TIMEOUT_MS));
        QTRY_VERIFY_WITH_TIMEOUT(window->Panels->Ids().contains("gone.log"),
                                 TIMEOUT_MS);
        QCOMPARE(window->Current(), QString("tools.out"));
    }

    // roostd is gone: the area still opens, closes and drags, nothing is
    // written, nothing is said; what is stored stays as it was.
    void WithoutRoostdNothingIsWrittenAndNothingBreaks() {
        QVERIFY(AddPlugins());
        QVERIFY(AddDriver());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(Barrier(*window));
        QVERIFY(window->Call("open", "tools.log"));
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.log"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredState(),
            (QJsonObject{{"open", true}, {"panel", "tools.log"}}), TIMEOUT_MS);

        QSignalSpy lost(window->Api.get(), &api::Api::Disconnected);
        QVERIFY(Daemon_->Stop());
        QVERIFY(lost.wait(TIMEOUT_MS) || lost.count() > 0);
        QTest::failOnWarning(QRegularExpression("^roost:"));
        QVERIFY(window->Call("open", "tools.out"));
        QTRY_VERIFY_WITH_TIMEOUT(window->Shows("tools.out"), TIMEOUT_MS);
        window->DragTo(window->HandleCenter().y() - 20);
        QVERIFY(window->Call("close"));
        QTRY_VERIFY_WITH_TIMEOUT(!window->Area()->isVisible(), TIMEOUT_MS);
        QCOMPARE(StoredState(),
                 (QJsonObject{{"open", true}, {"panel", "tools.log"}}));
    }
};

QTEST_MAIN(BottomPanelStateTest)
#include "bottom_panel_state_test.moc"
