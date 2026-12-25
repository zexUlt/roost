// The panel, the status item and the key of the log plugin (plugins/logs:
// LogPanel.qml, LogStatus.qml, the manifest): the real built plugin and its
// module RoostLogs loaded from its directory, the real window (Main.qml), the
// real loader, the controllers of the status bar and of the bottom area and the
// real roostd, over log files in a temporary directory (ROOST_SOCKET names a
// socket there, so Roost.logs.directory is that directory). Nothing here
// touches the log of the user. QML warnings fail every case.

#include <QAbstractListModel>
#include <QDir>
#include <QFile>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQmlIncubator>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStringListModel>
#include <QTemporaryDir>
#include <QTest>
#include <QWheelEvent>

#include <map>
#include <memory>
#include <optional>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "core/log_handler.hpp"
#include "core/log_sink.hpp"
#include "helpers/combo_popup.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "helpers/warning_filter.hpp"
#include "helpers/window_teardown.hpp"
#include "qml_api/bottom_panel.hpp"
#include "qml_api/logs.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/theme.hpp"
#include "roost/bottom_panels.hpp"
#include "roost/controls_style.hpp"
#include "roost/key_matcher.hpp"
#include "roost/palette_model.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/status_items.hpp"

using namespace roost;
using namespace roost::api_test;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

const QString PANEL = QStringLiteral("logs.log");

// The tokens of a dark theme, for the pictures.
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
    "promptBackground": "#1c2f4d", "controlBorder": "#6b7a89",
    "divider": "#2b3540", "stateWorking": "#6fcf8a",
    "primaryText": "#ffffff", "terminalBackground": "#11161c",
    "terminalForeground": "#d6dde4"
})";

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

void FindAllByName(QQuickItem* root, const QString& name,
                   QList<QQuickItem*>* found) {
    if (root->objectName() == name) {
        found->append(root);
    }
    for (QQuickItem* child : root->childItems()) {
        FindAllByName(child, name, found);
    }
}

// A line of the format of the log, `n` seconds past noon.
QByteArray Line(int n, QChar level, const QString& category,
                const QString& text) {
    return QStringLiteral("2025-10-09T%1:%2:%3.000 pid=1 %4 %5: %6\n")
        .arg(12 + n / 3600, 2, 10, QLatin1Char('0'))
        .arg(n / 60 % 60, 2, 10, QLatin1Char('0'))
        .arg(n % 60, 2, 10, QLatin1Char('0'))
        .arg(level)
        .arg(category)
        .arg(text)
        .toUtf8();
}

bool Append(const QString& path, const QByteArray& content) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Append) &&
           file.write(content) == content.size();
}

// Counts the key presses that reach an item, not those of the modifiers that
// QTest::keyClick sends first.
class PressCounter : public QObject {
public:
    int Presses = 0;

protected:
    bool eventFilter(QObject* /*watched*/, QEvent* event) override {
        if (event->type() != QEvent::KeyPress) {
            return false;
        }
        switch (static_cast<QKeyEvent*>(event)->key()) {
            case Qt::Key_Control:
            case Qt::Key_Meta:
            case Qt::Key_Shift:
            case Qt::Key_Alt:
                break;
            default:
                ++Presses;
        }
        return false;
    }
};

// An incubation controller that never incubates: whatever the engine makes
// asynchronously stays in the making.
class StalledController : public QQmlIncubationController {
public:
    int InMaking() const { return incubatingObjectCount(); }
};

}  // namespace

// One window of roost over the real roostd, with the plugin logs.
struct LogWindow {
    std::unique_ptr<api::Api> Api = std::make_unique<api::Api>();
    std::unique_ptr<QQmlApplicationEngine> Engine =
        std::make_unique<QQmlApplicationEngine>();
    RoostSingleton* Singleton = nullptr;
    std::unique_ptr<roost::sdk_host::NativePlugins> Natives;
    std::unique_ptr<PluginLoader> Loader;
    std::unique_ptr<StatusItems> Items;
    std::unique_ptr<BottomPanels> Panels;
    std::unique_ptr<KeyMatcher> Keys;

    ~LogWindow() {
        // As main() does: the controllers and the loader before the engine.
        Keys.reset();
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
    // The root of the panel instance, null while the area is closed.
    QQuickItem* Panel() const {
        const QVariant current = Root()->property("bottomPanelCurrent");
        return current.toMap().value("item").value<QQuickItem*>();
    }
    QQuickItem* Find(const QString& name) const {
        return FindByName(Window()->contentItem(), name);
    }
    QObject* Model() const {
        return Panel() == nullptr
                   ? nullptr
                   : Panel()->property("logModel").value<QObject*>();
    }
    QQuickItem* List() const { return Find("logList"); }
    // The numbers of the status item, errors first.
    QStringList Numbers() const {
        QList<QQuickItem*> labels;
        FindAllByName(Window()->contentItem(), "logStatusNumber", &labels);
        QStringList numbers;
        for (QQuickItem* label : labels) {
            numbers.append(label->property("text").toString());
        }
        return numbers;
    }
    // The line with `marker` that the list has made, or null.
    QQuickItem* LineWith(const QString& marker) const {
        QList<QQuickItem*> lines;
        FindAllByName(Window()->contentItem(), "logLine", &lines);
        for (QQuickItem* line : lines) {
            if (line->property("text").toString().contains(marker)) {
                return line;
            }
        }
        return nullptr;
    }
    // Whether the line with `marker` is inside the visible area of the list: a
    // delegate that exists (LineWith) may be outside it, in the cache buffer.
    bool LineIsVisible(const QString& marker) const {
        const QQuickItem* line = LineWith(marker);
        if (line == nullptr) {
            return false;
        }
        const QQuickItem* list = List();
        const QRectF rect = list->mapRectFromItem(
            line, QRectF(0, 0, line->width(), line->height()));
        return QRectF(0, 0, list->width(), list->height())
            .contains(rect.center());
    }
};

class LogPanelTest : public QObject {
    Q_OBJECT

private:
    QString RoostLog() const { return Logs_->filePath("roost.log"); }
    QString RoostdLog() const { return Logs_->filePath("roostd.log"); }

    // The built plugin is where roostd and the window look for plugins.
    bool LinkPlugin() {
        return QFile::link(QStringLiteral(LOGS_PLUGIN_DIR),
                           Daemon_->PluginsPath() + "/logs");
    }

    // A window against the running roostd, with the plugin loaded.
    std::unique_ptr<LogWindow> OpenWindow() {
        auto window = std::make_unique<LogWindow>();
        QSignalSpy connected(window->Api.get(), &api::Api::Connected);
        window->Singleton = window->Engine->singletonInstance<RoostSingleton*>(
            "Roost.Api", "Roost");
        if (window->Singleton == nullptr) {
            return nullptr;
        }
        // The counter of the handler is the process's: what earlier cases
        // logged is not this window's.
        window->Singleton->logs()->markSeen();
        window->Singleton->setApi(*window->Api);
        window->Api->Connect(Daemon_->SocketPath());
        if (connected.isEmpty() && !connected.wait(TIMEOUT_MS)) {
            return nullptr;
        }
        if (!QTest::qWaitFor(
                [&] {
                    return window->Api->Plugins().IsLoaded() &&
                           window->Api->Keymap().IsLoaded();
                },
                TIMEOUT_MS)) {
            return nullptr;
        }
        window->Engine->loadFromModule("Roost.Shell", "Main");
        if (window->Engine->rootObjects().isEmpty() ||
            window->Window() == nullptr) {
            return nullptr;
        }
        window->Window()->resize(1000, 800);
        if (!QTest::qWaitForWindowExposed(window->Window())) {
            return nullptr;
        }
        window->Natives =
            std::make_unique<roost::sdk_host::NativePlugins>(*window->Api);
        window->Loader = std::make_unique<PluginLoader>(
            *window->Engine, window->Api->Plugins(), *window->Singleton,
            *window->Natives);
        window->Items =
            std::make_unique<StatusItems>(*window->Root(), *window->Loader);
        window->Panels = std::make_unique<BottomPanels>(
            *window->Root(), *window->Loader, *window->Singleton->bottomPanel(),
            *window->Api);
        window->Keys = std::make_unique<KeyMatcher>(window->Api->Keymap(),
                                                    window->Api->Commands());
        return window;
    }

    // The panel open, tall enough for its lines, and its lines read.
    bool OpenPanel(LogWindow& window) {
        window.Singleton->bottomPanel()->open(PANEL);
        if (window.Current() != PANEL || window.Area() == nullptr) {
            return false;
        }
        window.Area()->setProperty("draggedHeight", 500);
        return QTest::qWaitFor(
            [&] {
                return window.Model() != nullptr &&
                       window.Model()->property("loaded").toBool() &&
                       window.List() != nullptr;
            },
            TIMEOUT_MS);
    }

    // Waits for one drawn frame: what the panel did before is on screen.
    static bool Frame(LogWindow& window) {
        QSignalSpy swapped(window.Window(), &QQuickWindow::frameSwapped);
        window.Window()->update();
        return swapped.wait(TIMEOUT_MS) || !swapped.isEmpty();
    }

    // The list's own numbers.
    static double ContentY(const LogWindow& window) {
        return window.List()->property("contentY").toDouble();
    }
    // The last row is at the bottom edge of the list, from the Flickable's own
    // numbers.
    static bool AtEnd(const LogWindow& window) {
        const QQuickItem* list = window.List();
        return list->property("contentY").toDouble() + list->height() >=
               list->property("contentHeight").toDouble() +
                   list->property("originY").toDouble() - 1;
    }
    static int Total(const LogWindow& window) {
        return window.Model()->property("total").toInt();
    }
    static quint64 BytesRead(const LogWindow& window) {
        return window.Model()->property("bytesRead").toULongLong();
    }
    static int Rows(const LogWindow& window) {
        return qobject_cast<QAbstractListModel*>(window.Model())->rowCount();
    }

    // The user flicks the list (positive: the content goes down, the view
    // up), and it comes to rest.
    static bool Flick(LogWindow& window, double velocity) {
        if (!QMetaObject::invokeMethod(window.List(), "flick", Q_ARG(double, 0),
                                       Q_ARG(double, velocity))) {
            return false;
        }
        return QTest::qWaitFor(
            [&] { return !window.List()->property("moving").toBool(); },
            TIMEOUT_MS);
    }

    // The row that the list shows at its top edge, -1 if none.
    static int TopRow(const LogWindow& window) {
        int top = -1;
        if (!QMetaObject::invokeMethod(window.List(), "indexAt",
                                       Q_RETURN_ARG(int, top), Q_ARG(double, 0),
                                       Q_ARG(double, ContentY(window) + 1))) {
            return -1;
        }
        return top;
    }

    // The text of that row.
    static QString TopText(const LogWindow& window) {
        const int top = TopRow(window);
        if (top < 0) {
            return {};
        }
        auto* model = qobject_cast<QAbstractListModel*>(window.Model());
        return model->data(model->index(top, 0), Qt::UserRole + 5).toString();
    }

    // 400 short lines with a long one, that ends with "END-MARK", at `longAt`.
    bool WriteLongAndShort(int longAt) {
        QByteArray lines;
        for (int n = 0; n < 400; ++n) {
            QString text = QStringLiteral("row %1").arg(n);
            if (n == longAt) {
                text += QStringLiteral(" long").repeated(120) + " END-MARK";
            }
            lines += Line(n, 'I', "load", text);
        }
        return Append(RoostLog(), lines);
    }

    static double Number(const QQuickItem* item, const char* name) {
        return item->property(name).toDouble();
    }
    static bool Wrapped(const LogWindow& window) {
        return window.Panel()->property("wrap").toBool();
    }
    static bool Following(const LogWindow& window) {
        return window.Panel()->property("following").toBool();
    }
    // The end of the list is on screen and no queued scroll is left.
    static bool Settled(const LogWindow& window) {
        return AtEnd(window) && !window.List()->property("pinQueued").toBool();
    }
    static bool StoredWrap(const LogWindow& window, bool value) {
        const auto document = window.Api->Store().Cached("logs");
        return document &&
               (*document)["view"].toObject()["wrap"] == QJsonValue(value);
    }
    // A wheel turn over the middle of the list.
    static void Wheel(LogWindow& window, QPoint angle,
                      Qt::KeyboardModifiers mods) {
        const QQuickItem* list = window.List();
        const QPointF at =
            list->mapToScene(QPointF(list->width() / 2, list->height() / 2));
        QWheelEvent event(at, window.Window()->mapToGlobal(at), QPoint(), angle,
                          Qt::NoButton, mods, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(window.Window(), &event);
    }

    // The delegate of row `index`, null while the list has not made it.
    static QQuickItem* RowItem(const LogWindow& window, int index) {
        QQuickItem* item = nullptr;
        QMetaObject::invokeMethod(window.List(), "itemAtIndex",
                                  Q_RETURN_ARG(QQuickItem*, item),
                                  Q_ARG(int, index));
        return item;
    }
    // Where the view is by the delegates, not by the estimates of the list
    // (contentHeight, originY): empty while the last row ends at the bottom
    // edge and rows reach the top one, else what is wrong.
    static QString NotAtTheEnd(const LogWindow& window) {
        const QQuickItem* list = window.List();
        const int count = list->property("count").toInt();
        const QQuickItem* last = RowItem(window, count - 1);
        if (last == nullptr) {
            return QStringLiteral("no last row, top row %1 of %2")
                .arg(TopRow(window))
                .arg(count);
        }
        const double bottom =
            list->mapRectFromItem(last, QRectF(0, 0, 1, last->height()))
                .bottom();
        if (qAbs(bottom - list->height()) > 1 || TopRow(window) < 0) {
            return QStringLiteral("last row ends at %1 of %2, top row %3")
                .arg(bottom)
                .arg(list->height())
                .arg(TopRow(window));
        }
        return {};
    }
    // The same for the other end: the first row starts at the top edge.
    static bool AtTheStart(const LogWindow& window) {
        const QQuickItem* first = RowItem(window, 0);
        return first != nullptr &&
               qAbs(window.List()
                        ->mapRectFromItem(first, QRectF(0, 0, 1, 1))
                        .top()) <= 1;
    }

    // The click of a person on an item.
    static void Click(LogWindow& window, QQuickItem* item) {
        const QPointF center =
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
        QTest::mouseClick(window.Window(), Qt::LeftButton, Qt::NoModifier,
                          center.toPoint());
    }

    // A press of the key J with Control (Command on macOS: Qt names it
    // Control on both).
    static void PressJ(LogWindow& window) {
        QTest::keyClick(window.Window(), Qt::Key_J, Qt::ControlModifier);
    }

    // Letters typed on the keyboard, to whatever has it.
    static void Type(LogWindow& window, const char* text) {
        for (const char* letter = text; *letter != '\0'; ++letter) {
            QTest::keyClick(window.Window(), *letter);
        }
    }

    // The key of the panel (macOS) or, where there is none, the command the
    // key runs: either way the panel is toggled once the call returns.
    static bool Toggle(LogWindow& window) {
#ifdef Q_OS_MACOS
        PressJ(window);
        return true;
#else
        const QFuture<rpc::Result> run =
            window.Api->Commands().Run("logs.togglePanel");
        return WaitFor(run);
#endif
    }

    // A terminal in a slot of the layout, as the shell makes it: the slot is
    // the focus scope that the layout gives the keyboard to. The terminal is
    // the test's and outlives the slot.
    struct LayoutTerminal {
        std::unique_ptr<QQuickItem> Item;
        PressCounter Presses;
    };
    using LayoutTerminals = std::map<QString, std::unique_ptr<LayoutTerminal>>;

    static QQuickItem* SlotOf(const LogWindow& window,
                              const QString& instance) {
        QList<QQuickItem*> found;
        FindAllByName(window.Window()->contentItem(), "panelSlot", &found);
        for (QQuickItem* slot : found) {
            if (slot->property("instanceId").toString() == instance) {
                return slot;
            }
        }
        return nullptr;
    }

    static QQuickItem* View(const LogWindow& window) {
        return window.Root()->findChild<QQuickItem*>("layoutView");
    }

    // The layout is the panels `instances` side by side (one leaf for one),
    // each with a terminal from `terminals` (made when it is not there), and
    // the layout has made their slots.
    static bool ShowLayout(LogWindow& window, LayoutTerminals& terminals,
                           const QStringList& instances) {
        if (!QTest::qWaitForWindowActive(window.Window())) {
            return false;
        }
        QVariantList leaves;
        for (const QString& instance : instances) {
            if (terminals.find(instance) == terminals.end()) {
                QQmlComponent component(window.Engine.get());
                component.setData(
                    "import QtQuick\nimport Roost.Api\n"
                    "TerminalItem { width: 100; height: 100 }",
                    QUrl());
                auto made = std::make_unique<LayoutTerminal>();
                made->Item.reset(qobject_cast<QQuickItem*>(component.create()));
                if (made->Item == nullptr) {
                    return false;
                }
                made->Item->installEventFilter(&made->Presses);
                terminals[instance] = std::move(made);
            }
            leaves.append(QVariantMap{
                {"kind", "leaf"}, {"instance", instance}, {"panel", "none"}});
        }
        window.Root()->setProperty(
            "layoutTree",
            instances.size() == 1
                ? leaves.first()
                : QVariant(QVariantMap{{"kind", "split"},
                                       {"horizontal", true},
                                       {"children", leaves},
                                       {"sizes", QVariantList{0, 0}}}));
        for (const QString& instance : instances) {
            if (!QTest::qWaitFor(
                    [&] { return SlotOf(window, instance) != nullptr; },
                    TIMEOUT_MS)) {
                return false;
            }
            SlotOf(window, instance)
                ->setProperty("panel", QVariant::fromValue(
                                           terminals[instance]->Item.get()));
        }
        return true;
    }

    // The layout gives the keyboard to the panel `instance`, and its terminal
    // has it.
    static bool GiveKeyboard(LogWindow& window,
                             const LayoutTerminals& terminals,
                             const QString& instance) {
        QQuickItem* view = View(window);
        if (view == nullptr ||
            !QMetaObject::invokeMethod(view, "focusInstance",
                                       Q_ARG(QVariant, instance))) {
            return false;
        }
        return QTest::qWaitFor(
            [&] {
                return terminals.at(instance)->Item->hasActiveFocus() &&
                       view->property("lastFocused").toString() == instance;
            },
            TIMEOUT_MS);
    }

    // The keyboard is in `item` or under it.
    static bool KeyboardIn(const LogWindow& window, const QQuickItem* item) {
        for (const QQuickItem* focus = window.Window()->activeFocusItem();
             focus != nullptr; focus = focus->parentItem()) {
            if (focus == item) {
                return true;
            }
        }
        return false;
    }

    // The panel open, and the keyboard in its text filter, which a person
    // clicked.
    static bool OpenWithTheKeyboardInTheFilter(LogWindow& window) {
        if (!Toggle(window) ||
            !QTest::qWaitFor(
                [&] {
                    return window.Current() == PANEL &&
                           window.Model() != nullptr &&
                           window.Model()->property("loaded").toBool() &&
                           InPlace(window, window.Find("logTextFilter"));
                },
                TIMEOUT_MS)) {
            return false;
        }
        QQuickItem* filter = window.Find("logTextFilter");
        Click(window, filter);
        return QTest::qWaitFor([&] { return KeyboardIn(window, filter); },
                               TIMEOUT_MS);
    }

    // `item` is laid out in the open area: it has its size and is under the
    // header of the area, where a click on it lands.
    static bool InPlace(const LogWindow& window, const QQuickItem* item) {
        const QQuickItem* area = window.Area();
        return item != nullptr && item->isVisible() && item->width() > 200 &&
               item->mapToScene(QPointF(0, 0)).y() >=
                   area->mapToScene(QPointF(0, 0)).y() &&
               area->height() > 0;
    }

    // A control of the filters: the user gives it the keyboard and moves to the
    // entry at `index` with the arrow keys, as a person does with a list that
    // is closed.
    static bool Choose(LogWindow& window, const QString& name, int index) {
        QQuickItem* box = window.Find(name);
        if (box == nullptr) {
            return false;
        }
        box->forceActiveFocus();
        if (!QTest::qWaitFor([&] { return box->hasActiveFocus(); },
                             TIMEOUT_MS)) {
            return false;
        }
        for (int guard = 0; guard < 20; ++guard) {
            const int current = box->property("currentIndex").toInt();
            if (current == index) {
                return true;
            }
            QTest::keyClick(window.Window(),
                            current < index ? Qt::Key_Down : Qt::Key_Up);
        }
        return false;
    }

    std::unique_ptr<testing::RoostdProcess> Daemon_;
    std::unique_ptr<QTemporaryDir> Logs_;
    std::unique_ptr<testing::ScopedEnv> Socket_;
    std::unique_ptr<testing::ScopedEnv> Config_;
    std::unique_ptr<testing::ScopedEnv> PluginsPath_;
    // The handler that the counting one is under, in the one process.
    static inline QtMessageHandler PREVIOUS_HANDLER = nullptr;

    // The keys of the list, sent with `mods` (the keypad modifier is what
    // macOS adds to the arrows, Home and End).
    void ScrollByTheKeys(Qt::KeyboardModifiers mods) {
        QByteArray lines;
        for (int n = 0; n < 400; ++n) {
            lines += Line(n, 'I', "load", QStringLiteral("row %1").arg(n));
        }
        QVERIFY(Append(RoostLog(), lines));
        LayoutTerminals terminals;
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(ShowLayout(*window, terminals, {"term"}));
        QVERIFY(GiveKeyboard(*window, terminals, "term"));
        QVERIFY(Toggle(*window));
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), PANEL, TIMEOUT_MS);
        window->Area()->setProperty("draggedHeight", 500);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Model() != nullptr &&
                window->Model()->property("loaded").toBool() &&
                window->List() != nullptr,
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 400, TIMEOUT_MS);
        // The area gets its height from the layout after the panel is loaded,
        // and the list is as tall as the area: the end of the list and a page
        // are measured once that has settled, not while the list is short.
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Area()->height(),
            window->Area()->property("wantedHeight").toDouble(), TIMEOUT_MS);
        // The list that is following the end scrolls to it after a change of
        // its height; that scroll is queued, and a key that comes before it is
        // undone by it.
        QTRY_VERIFY_WITH_TIMEOUT(
            AtEnd(*window) && ContentY(*window) > 0 &&
                !window->List()->property("pinQueued").toBool(),
            TIMEOUT_MS);

        window->List()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(window->List()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(window->Panel()->property("following").toBool());

        const double atTheEnd = ContentY(*window);
        const double pageHeight = window->List()->height();
        QTest::keyClick(window->Window(), Qt::Key_PageUp, mods);
        QTRY_VERIFY_WITH_TIMEOUT(ContentY(*window) < atTheEnd, TIMEOUT_MS);
        QVERIFY(!window->Panel()->property("following").toBool());
        QVERIFY(!AtEnd(*window));
        QVERIFY(atTheEnd - ContentY(*window) >= window->List()->height() - 1);

        // PageDown from the middle moves by about the height of the list.
        QTest::keyClick(window->Window(), Qt::Key_PageUp, mods);
        QTRY_VERIFY_WITH_TIMEOUT(
            ContentY(*window) < atTheEnd - 1.5 * pageHeight, TIMEOUT_MS);
        const double inTheMiddle = ContentY(*window);
        QTest::keyClick(window->Window(), Qt::Key_PageDown, mods);
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(ContentY(*window) - (inTheMiddle + pageHeight)) <= 1,
            TIMEOUT_MS);

        const double pagedTo = ContentY(*window);
        QTest::keyClick(window->Window(), Qt::Key_Down, mods);
        QTRY_VERIFY_WITH_TIMEOUT(ContentY(*window) > pagedTo, TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_Up, mods);
        QTRY_COMPARE_WITH_TIMEOUT(ContentY(*window), pagedTo, TIMEOUT_MS);

        QTest::keyClick(window->Window(), Qt::Key_Home, mods);
        QTRY_COMPARE_WITH_TIMEOUT(
            ContentY(*window), window->List()->property("originY").toDouble(),
            TIMEOUT_MS);
        QVERIFY(!window->Panel()->property("following").toBool());

        QTest::keyClick(window->Window(), Qt::Key_End, mods);
        QTRY_VERIFY_WITH_TIMEOUT(AtEnd(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Panel()->property("following").toBool(), TIMEOUT_MS);
        // PageDown at the end stays at the end.
        QTest::keyClick(window->Window(), Qt::Key_PageDown, mods);
        QVERIFY(Frame(*window));
        QVERIFY(AtEnd(*window));
    }

private slots:
    void initTestCase() {
        roost::SelectControlsStyle();
        InstallLogMessagePattern();
        InstallLogCounting();
        // The offscreen platform warns when the minimum size of the window
        // changes (it has no window manager), and the font database warns once:
        // WarningFilter() lets them pass and they are no records of roost. They
        // are kept from the counter (the handler under test), or the numbers of
        // the status item would depend on the machine and on when the area
        // resized the window.
        PREVIOUS_HANDLER = qInstallMessageHandler(
            [](QtMsgType type, const QMessageLogContext& context,
               const QString& message) {
                if (!testing::WarningFilter().match(message).hasMatch()) {
                    return;
                }
                PREVIOUS_HANDLER(type, context, message);
            });
    }

    void cleanupTestCase() { qInstallMessageHandler(PREVIOUS_HANDLER); }

    void init() {
        // Any warning of the window, of the plugin's QML or of its module
        // fails the case (a case that logs on purpose says so).
        QTest::failOnWarning(testing::WarningFilter());
        Daemon_ = std::make_unique<testing::RoostdProcess>();
        QVERIFY(Daemon_->IsValid());
        Logs_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Logs_->isValid());
        // The directory of the socket is the log directory of the window.
        Socket_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_SOCKET", Logs_->filePath("window.sock").toUtf8());
        Config_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_CONFIG", Daemon_->ConfigPath().toUtf8());
        PluginsPath_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_PLUGINS_PATH", Daemon_->PluginsPath().toUtf8());
        QVERIFY(QDir().mkpath(Daemon_->PluginsPath()));
        QVERIFY(LinkPlugin());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
    }

    void cleanup() {
        Daemon_.reset();
        Socket_.reset();
        Config_.reset();
        PluginsPath_.reset();
        Logs_.reset();
    }

    // The manifest is read as it stands: the panel and the item are the
    // plugin's, made without a problem, and the window has no more of them.
    void ThePanelAndTheItemComeFromThePlugin() {
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QCOMPARE(window->Items->Ids(), QStringList{"logs/counts"});
        QCOMPARE(window->Panels->Ids(), QStringList{PANEL});
        QVERIFY(window->Loader->Problems().isEmpty());
        // Closed by default: no panel, no room.
        QVERIFY(window->Current().isEmpty());
        QVERIFY(!window->Area()->isVisible());
        QCOMPARE(window->Numbers(), (QStringList{"0", "0"}));
    }

    // D and I are `textMuted`, W is `warning`, C and F are `error`, and a line
    // with no level (a raw line of a backend in roostd.log) is `text`.
    void TheLinesHaveTheColoursOfTheTokens() {
        QVERIFY(Append(RoostLog(), Line(1, 'D', "cat", "m-debug") +
                                       Line(2, 'I', "cat", "m-info") +
                                       Line(3, 'W', "cat", "m-warn") +
                                       Line(4, 'C', "cat", "m-crit") +
                                       Line(5, 'F', "cat", "m-fatal")));
        QVERIFY(Append(RoostdLog(), "m-raw line of a backend\n"));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_VERIFY_WITH_TIMEOUT(Total(*window) == 6, TIMEOUT_MS);
        const Theme& theme = *window->Singleton->theme();
        // The tokens differ, or the check would not tell them apart.
        QVERIFY(theme.textMuted() != theme.text());
        QVERIFY(theme.warning() != theme.error());
        QVERIFY(theme.warning() != theme.text());

        const auto colorOf = [&](const QString& marker) {
            QQuickItem* line = nullptr;
            [&] {
                QTRY_VERIFY_WITH_TIMEOUT(
                    (line = window->LineWith(marker)) != nullptr, TIMEOUT_MS);
            }();
            return line == nullptr ? QColor()
                                   : line->property("color").value<QColor>();
        };
        QCOMPARE(colorOf("m-debug"), theme.textMuted());
        QCOMPARE(colorOf("m-info"), theme.textMuted());
        QCOMPARE(colorOf("m-warn"), theme.warning());
        QCOMPARE(colorOf("m-crit"), theme.error());
        QCOMPARE(colorOf("m-fatal"), theme.error());
        QCOMPARE(colorOf("m-raw"), theme.text());
        // The list is in the font of the terminal.
        QCOMPARE(window->LineWith("m-warn")->property("font").value<QFont>(),
                 theme.terminalFont());
    }

    // The item shows the numbers of Roost.logs in the colours of the tokens
    // (`textMuted` at zero), and a click on it opens the panel, and closes it.
    void TheStatusItemShowsTheCountsAndAClickTogglesThePanel() {
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QQuickItem* button = window->Find("logStatusButton");
        QVERIFY(button != nullptr);
        const Theme& theme = *window->Singleton->theme();
        QList<QQuickItem*> numbers;
        FindAllByName(window->Window()->contentItem(), "logStatusNumber",
                      &numbers);
        QCOMPARE(numbers.size(), 2);
        QCOMPARE(numbers[0]->property("color").value<QColor>(),
                 theme.textMuted());
        // The counts change in place: tabular figures, so the item does not
        // jump.
        for (const QQuickItem* number : numbers) {
            QCOMPARE(number->property("font").value<QFont>().featureValue(
                         QFont::Tag("tnum")),
                     1U);
        }

        QTest::ignoreMessage(QtWarningMsg, "a warning for the item");
        qWarning("a warning for the item");
        QTest::ignoreMessage(QtCriticalMsg, "an error for the item");
        qCritical("an error for the item");
        QTest::ignoreMessage(QtCriticalMsg, "another error for the item");
        qCritical("another error for the item");
        QTRY_COMPARE_WITH_TIMEOUT(window->Numbers(), (QStringList{"2", "1"}),
                                  TIMEOUT_MS);
        QCOMPARE(numbers[0]->property("color").value<QColor>(), theme.error());
        QCOMPARE(numbers[1]->property("color").value<QColor>(),
                 theme.warning());

        QVERIFY(window->Current().isEmpty());
        Click(*window, button);
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), PANEL, TIMEOUT_MS);
        Click(*window, button);
        QTRY_VERIFY_WITH_TIMEOUT(window->Current().isEmpty(), TIMEOUT_MS);
    }

    // Opening the panel marks the counts seen: the item goes to 0 and 0. What
    // comes while the panel is open is counted again from zero (and is not
    // marked: only the opening does).
    void OpeningThePanelMarksTheCountsSeen() {
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QTest::ignoreMessage(QtWarningMsg, "a warning before the panel");
        qWarning("a warning before the panel");
        QTest::ignoreMessage(QtCriticalMsg, "an error before the panel");
        qCritical("an error before the panel");
        QTRY_COMPARE_WITH_TIMEOUT(window->Numbers(), (QStringList{"1", "1"}),
                                  TIMEOUT_MS);

        QVERIFY(OpenPanel(*window));
        QCOMPARE(window->Singleton->logs()->warnings(), 0);
        QCOMPARE(window->Singleton->logs()->errors(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(window->Numbers(), (QStringList{"0", "0"}),
                                  TIMEOUT_MS);

        QTest::ignoreMessage(QtWarningMsg, "a warning while it is open");
        qWarning("a warning while it is open");
        QTRY_COMPARE_WITH_TIMEOUT(window->Numbers(), (QStringList{"0", "1"}),
                                  TIMEOUT_MS);

        // Closed and opened again: seen again.
        window->Singleton->bottomPanel()->close();
        QVERIFY(window->Current().isEmpty());
        QTest::ignoreMessage(QtWarningMsg, "a warning while it is closed");
        qWarning("a warning while it is closed");
        QTRY_COMPARE_WITH_TIMEOUT(window->Numbers(), (QStringList{"0", "2"}),
                                  TIMEOUT_MS);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(window->Numbers(), (QStringList{"0", "0"}),
                                  TIMEOUT_MS);
    }

    // logs.togglePanel is in the palette, with `Cmd+J` on macOS and no key on
    // Linux (Ctrl+J is LF in the terminal); the key and the command run the
    // same handler.
    void TheCommandIsInThePaletteAndTheKeyIsMacOnly() {
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        PaletteModel palette;
        palette.SetApi(window->Api.get());
        QTRY_VERIFY_WITH_TIMEOUT(palette.rowOf("logs.togglePanel") >= 0,
                                 TIMEOUT_MS);
        const int row = palette.rowOf("logs.togglePanel");
        QCOMPARE(palette.data(palette.index(row, 0), PaletteModel::PluginRole)
                     .toString(),
                 QStringLiteral("logs"));
#ifdef Q_OS_MACOS
        QCOMPARE(palette.data(palette.index(row, 0), PaletteModel::KeyRole)
                     .toString(),
                 QStringLiteral("Cmd+J"));
#else
        QCOMPARE(palette.data(palette.index(row, 0), PaletteModel::KeyRole)
                     .toString(),
                 QString());
#endif

        // The command as the palette runs it.
        const QFuture<rpc::Result> run =
            window->Api->Commands().Run("logs.togglePanel");
        QVERIFY(WaitFor(run));
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), PANEL, TIMEOUT_MS);
        const QFuture<rpc::Result> again =
            window->Api->Commands().Run("logs.togglePanel");
        QVERIFY(WaitFor(again));
        QTRY_VERIFY_WITH_TIMEOUT(window->Current().isEmpty(), TIMEOUT_MS);

        // The key.
        PressJ(*window);
#ifdef Q_OS_MACOS
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), PANEL, TIMEOUT_MS);
        PressJ(*window);
        QTRY_VERIFY_WITH_TIMEOUT(window->Current().isEmpty(), TIMEOUT_MS);
#else
        // No key: a barrier (a command that does run) after the press, then
        // the panel is still closed.
        const QFuture<rpc::Result> barrier =
            window->Api->Commands().Run("logs.togglePanel");
        QVERIFY(WaitFor(barrier));
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), PANEL, TIMEOUT_MS);
#endif
    }

    // The four filters over the lines of both files.
    void TheFiltersFilter() {
        QByteArray roost;
        roost += Line(1, 'D', "alpha", "needle debug");
        roost += Line(2, 'I', "alpha", "plain info");
        roost += Line(3, 'W', "beta", "needle warning");
        roost += Line(4, 'C', "beta", "plain error");
        QVERIFY(Append(RoostLog(), roost));
        QVERIFY(Append(RoostdLog(), Line(5, 'W', "gamma", "daemon warning") +
                                        "a raw line of a backend\n"));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Rows(*window), 6, TIMEOUT_MS);
        QCOMPARE(window->Model()->property("categories").toStringList(),
                 (QStringList{"alpha", "beta", "gamma"}));

        // The lowest level: Warning and up (index 3) keeps W and C of both
        // files, and not the raw line.
        QVERIFY(Choose(*window, "logLevelFilter", 3));
        QTRY_COMPARE_WITH_TIMEOUT(Rows(*window), 3, TIMEOUT_MS);
        QCOMPARE(window->Model()->property("minLevel").toString(), "W");

        // The file: roostd.log only.
        QVERIFY(Choose(*window, "logSourceFilter", 2));
        QTRY_COMPARE_WITH_TIMEOUT(Rows(*window), 1, TIMEOUT_MS);
        QCOMPARE(window->Model()->property("source").toString(), "roostd");
        QVERIFY(Choose(*window, "logSourceFilter", 0));
        QTRY_COMPARE_WITH_TIMEOUT(Rows(*window), 3, TIMEOUT_MS);

        // The category: "beta" is the third entry (after "All categories" and
        // "alpha").
        QVERIFY(Choose(*window, "logCategoryFilter", 2));
        QTRY_COMPARE_WITH_TIMEOUT(Rows(*window), 2, TIMEOUT_MS);
        QCOMPARE(window->Model()->property("category").toString(), "beta");

        // The text, typed in the field.
        QQuickItem* field = window->Find("logTextFilter");
        QVERIFY(field != nullptr);
        field->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
        Type(*window, "NEEDLE");
        QTRY_COMPARE_WITH_TIMEOUT(Rows(*window), 1, TIMEOUT_MS);
        QCOMPARE(window->Model()->property("text").toString(), "NEEDLE");
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("needle warning") != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(window->LineWith("plain error") == nullptr);

        // Nothing matches: the panel says so.
        Type(*window, "zzz");
        QTRY_COMPARE_WITH_TIMEOUT(Rows(*window), 0, TIMEOUT_MS);
        QQuickItem* empty = window->Find("logEmpty");
        QVERIFY(empty != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(empty->isVisible(), TIMEOUT_MS);
    }

    // The filters are RoostField and RoostComboBox at the height of a bar: the
    // side padding of a control is 12 and the rows of its list are 34 high
    // (design.md §18, "Радиусы и размеры").
    void TheFiltersHaveThePaddingAndTheRowsOfTheStyle() {
        QVERIFY(Append(RoostLog(), Line(1, 'I', "alpha", "a line")));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("logTextFilter") != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* field = window->Find("logTextFilter");
        QCOMPARE(field->property("leftPadding").toInt(), 12);
        QCOMPARE(field->property("rightPadding").toInt(), 12);
        for (const char* name :
             {"logLevelFilter", "logSourceFilter", "logCategoryFilter"}) {
            QQuickItem* box = window->Find(name);
            QVERIFY(box != nullptr);
            QCOMPARE(box->property("leftPadding").toInt(), 12);
        }
        QQuickItem* box = window->Find("logLevelFilter");
        QCOMPARE(testing::OpenedRowTexts(window->Window(), box, 2, TIMEOUT_MS)
                     .size(),
                 2);
        auto* popup = box->property("popup").value<QObject*>();
        auto* list = popup->property("contentItem").value<QQuickItem*>();
        QVERIFY(list != nullptr);
        for (int i = 0; i < 2; ++i) {
            QQuickItem* row = nullptr;
            QVERIFY(QMetaObject::invokeMethod(list, "itemAtIndex",
                                              Q_RETURN_ARG(QQuickItem*, row),
                                              Q_ARG(int, i)));
            QVERIFY(row != nullptr);
            QCOMPARE(row->height(), 34.0);
            QCOMPARE(row->property("leftPadding").toInt(), 12);
        }
    }

    // The handle of the scroll bar of the list is a token (`textMuted`), not
    // the `mid` of the default palette of Fusion.
    void TheScrollBarHandleIsAToken() {
        QVERIFY(Append(RoostLog(), Line(1, 'I', "alpha", "a line")));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QQuickItem* list = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((list = window->Find("logList")) != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* bar = nullptr;
        for (QQuickItem* child : list->childItems()) {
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

    // The one scroll bar of Roost.Api: width 6, a handle of the token
    // `textMuted`, no focus, there while the lines do not fit and gone when
    // they do.
    void TheListHasTheSharedScrollBar() {
        QByteArray lines;
        for (int n = 0; n < 400; ++n) {
            lines += Line(n, 'I', "load", QStringLiteral("row %1").arg(n));
        }
        QVERIFY(Append(RoostLog(), lines));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 400, TIMEOUT_MS);
        QQuickItem* bar = nullptr;
        for (QQuickItem* child : window->List()->childItems()) {
            if (QByteArray(child->metaObject()->className())
                    .contains("ScrollBar")) {
                bar = child;
            }
        }
        QVERIFY(bar != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(bar->width(), 6.0, TIMEOUT_MS);
        QCOMPARE(bar->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::NoFocus));
        QTRY_COMPARE_WITH_TIMEOUT(bar->property("policy").toInt(), 2,
                                  TIMEOUT_MS);  // AlwaysOn
        QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible(), TIMEOUT_MS);
        auto* handle = bar->property("contentItem").value<QQuickItem*>();
        QVERIFY(handle != nullptr);
        QCOMPARE(handle->width(), 6.0);
        QCOMPARE(handle->property("radius").toReal(), 3.0);
        QCOMPARE(handle->opacity(), 1.0);
        QCOMPARE(QQmlProperty(handle, "color").read().value<QColor>(),
                 window->Singleton->theme()->textMuted());

        // The list is still making delegates while the layout gives the area
        // its height and the queued pin runs; a filter that shrinks the model
        // then cancels a delegate that is being made for a row that is gone
        // (Qt warns "DelegateModel::cancel: index out range", a failure).
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Area()->height(),
            window->Area()->property("wantedHeight").toDouble(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->List()->property("pinQueued").toBool(), TIMEOUT_MS);
        // A filter that leaves a few lines: they fit, the bar is gone.
        QVERIFY(window->Model()->setProperty("text", "row 399"));
        QTRY_COMPARE_WITH_TIMEOUT(Rows(*window), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(bar->property("policy").toInt(), 1,
                                  TIMEOUT_MS);  // AlwaysOff
    }

    // A ListView with a cache buffer makes the delegates beyond its edge
    // asynchronously, and a reset of the model that leaves fewer rows than the
    // index of such a delegate makes it cancel it by that old index:
    // QQuickItemViewPrivate::clear (qquickitemview.cpp) calls
    // QQmlDelegateModel::cancel(requestedIndex), which warns "index out range"
    // against the new count (qqmldelegatemodel.cpp). The controller that never
    // incubates keeps the delegate in the making, so the case does not depend
    // on the speed of the machine. Qt's own ListView, as the panel has it.
private:
    static void ResetListThatMakesDelegatesAhead(int cacheBuffer) {
        QStringList rows;
        for (int n = 0; n < 400; ++n) {
            rows.append(QStringLiteral("row %1").arg(n));
        }
        QStringListModel model(rows);
        StalledController stalled;
        QQmlEngine engine;
        engine.setIncubationController(&stalled);
        engine.rootContext()->setContextProperty("rows", &model);
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            Item {
                property int ahead
                width: 200
                height: 300
                ListView {
                    anchors.fill: parent
                    model: rows
                    reuseItems: true
                    cacheBuffer: parent.ahead
                    delegate: Text {
                        required property string display
                        text: display
                        height: 15
                    }
                }
            })",
                          QUrl());
        std::unique_ptr<QObject> root(
            component.createWithInitialProperties({{"ahead", cacheBuffer}}));
        QVERIFY2(root != nullptr, qPrintable(component.errorString()));
        auto* item = qobject_cast<QQuickItem*>(root.get());
        QQuickWindow window;
        window.resize(200, 300);
        item->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QQuickItem* list = item->childItems().first();
        QTRY_VERIFY_WITH_TIMEOUT(list->property("contentHeight").toDouble() > 0,
                                 TIMEOUT_MS);
        if (cacheBuffer == 0) {
            QCOMPARE(stalled.InMaking(), 0);
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(stalled.InMaking() > 0, TIMEOUT_MS);
            QTest::ignoreMessage(
                QtWarningMsg,
                QRegularExpression("DelegateModel::cancel: index out range"));
        }
        model.setStringList({"row 399"});
        QCOMPARE(list->property("count").toInt(), 1);
    }

private slots:
    void AListViewWithACacheBufferWarnsAtAResetThatShrinksTheModel() {
        ResetListThatMakesDelegatesAhead(320);
    }

    void AListViewWithNoCacheBufferHasNoDelegateInTheMakingAtAReset() {
        ResetListThatMakesDelegatesAhead(0);
    }

    void TheListOfThePanelHasNoCacheBuffer() {
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QCOMPARE(window->List()->property("cacheBuffer").toInt(), 0);
    }

    // The bar is always on while the lines do not fit and lies over the right
    // edge of the list: a line stops before it.
    void ALineStopsBeforeTheScrollBar() {
        QByteArray lines;
        for (int n = 0; n < 400; ++n) {
            lines += Line(n, 'I', "load", QStringLiteral("row %1").arg(n));
        }
        QVERIFY(Append(RoostLog(), lines));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 400, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("row 399") != nullptr,
                                 TIMEOUT_MS);
        constexpr qreal barWidth = 6;
        QQuickItem* toggle = window->Find("logWrapSwitch");
        QVERIFY(toggle != nullptr);
        Click(*window, toggle);
        QTRY_VERIFY_WITH_TIMEOUT(Wrapped(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("row 399") != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* line = window->LineWith("row 399");
        QTRY_VERIFY2_WITH_TIMEOUT(
            line->width() <= window->List()->width() - barWidth,
            qPrintable(QString::number(line->width())), TIMEOUT_MS);
    }

    // While the list is not following, "To end" is at its bottom edge: a click
    // goes to the end and follows again, the keyboard stays where it was, the
    // button is not in the Tab order, and End does the same.
    void TheToEndButtonLeadsBackToTheEnd() {
        QByteArray lines;
        for (int n = 0; n < 400; ++n) {
            lines += Line(n, 'I', "load", QStringLiteral("row %1").arg(n));
        }
        QVERIFY(Append(RoostLog(), lines));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 400, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            AtEnd(*window) && ContentY(*window) > 0 &&
                !window->List()->property("pinQueued").toBool(),
            TIMEOUT_MS);
        QQuickItem* button = window->Find("logToEnd");
        QVERIFY(button != nullptr);
        QVERIFY(!button->isVisible());
        QCOMPARE(button->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::NoFocus));
        window->List()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(window->List()->hasActiveFocus(), TIMEOUT_MS);

        // Scrolled up: the button shows.
        QVERIFY(Flick(*window, 800));
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Panel()->property("following").toBool(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(button->isVisible(), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "to-end"));
        QVERIFY(button->x() + button->width() <=
                window->List()->x() + window->List()->width());
        QCOMPARE(button->property("activeFocusOnTab").toBool(), false);
        // The arrow is the Tabler arrow-down, not a font glyph, and the label
        // has no arrow in it.
        QQuickItem* arrow = button->findChild<QQuickItem*>("toEndIcon");
        QVERIFY(arrow != nullptr);
        QVERIFY(arrow->property("paths").toString().contains("M12 5l0 14"));
        QVERIFY(arrow->property("paths").toString().contains("M18 13l-6 6"));
        QCOMPARE(button->property("text").toString(), QString("To end"));

        // A click: the end, following, the list keeps the keyboard.
        Click(*window, button);
        QTRY_VERIFY_WITH_TIMEOUT(AtEnd(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Panel()->property("following").toBool(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!button->isVisible(), TIMEOUT_MS);
        QVERIFY(window->List()->hasActiveFocus());

        // End does the same.
        QVERIFY(Flick(*window, 800));
        QTRY_VERIFY_WITH_TIMEOUT(button->isVisible(), TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_End);
        QTRY_VERIFY_WITH_TIMEOUT(!button->isVisible(), TIMEOUT_MS);
        QVERIFY(AtEnd(*window));
    }

    // The list stays at its end while lines come, stops when the user scrolls
    // up (new lines do not move it), and goes on when the user is at the end
    // again.
    void FollowModeFollowsStopsOnScrollUpAndResumes() {
        QByteArray lines;
        for (int n = 0; n < 400; ++n) {
            lines += Line(n, 'I', "load", QStringLiteral("row %1").arg(n));
        }
        QVERIFY(Append(RoostLog(), lines));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 400, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(AtEnd(*window) && ContentY(*window) > 0,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("row 399") != nullptr,
                                 TIMEOUT_MS);

        // Lines come: the last one is on screen.
        QByteArray more;
        for (int n = 400; n < 450; ++n) {
            more += Line(n, 'I', "load", QStringLiteral("row %1").arg(n));
        }
        QVERIFY(Append(RoostLog(), more));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 450, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(AtEnd(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("row 449") != nullptr,
                                 TIMEOUT_MS);

        // The user scrolls up: the list stops following.
        const double atTheEnd = ContentY(*window);
        QVERIFY(Flick(*window, 800));
        QVERIFY(ContentY(*window) < atTheEnd - 100);
        QVERIFY(!AtEnd(*window));
        const double scrolledTo = ContentY(*window);
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->Panel()->property("following").toBool(), TIMEOUT_MS);

        // Lines come: the list stays where it is. The barrier is the model's
        // own count and then a drawn frame.
        QVERIFY(Append(RoostLog(), Line(500, 'W', "load", "row 500")));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 451, TIMEOUT_MS);
        QVERIFY(Frame(*window));
        QVERIFY(Frame(*window));
        QCOMPARE(ContentY(*window), scrolledTo);
        QVERIFY(!AtEnd(*window));

        // Back to the end by flicking down: it follows again.
        for (int i = 0; i < 5 && !AtEnd(*window); ++i) {
            QVERIFY(Flick(*window, -2500));
        }
        QVERIFY(AtEnd(*window));
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Panel()->property("following").toBool(), TIMEOUT_MS);
        QVERIFY(Append(RoostLog(), Line(501, 'W', "load", "row 501")));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 452, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("row 501") != nullptr,
                                 TIMEOUT_MS);
        // The scroll to the end is queued after the rows.
        QTRY_VERIFY_WITH_TIMEOUT(AtEnd(*window), TIMEOUT_MS);
    }

    // The first show reads every line there is, up to the ring: no first page
    // of 500 and no paging. At the top of the list the panel asks for nothing
    // (a QML warning on a call of a member the model no longer has fails the
    // case), and the reader does no more reading.
    void TheFirstShowHasAllTheLinesAndTheTopAsksForNothing() {
        QByteArray lines;
        for (int n = 0; n < 1500; ++n) {
            lines += Line(n, 'I', "load", QStringLiteral("row %1").arg(n));
        }
        QVERIFY(Append(RoostLog(), lines));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 1500, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(AtEnd(*window) && ContentY(*window) > 0,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("row 1499") != nullptr,
                                 TIMEOUT_MS);
        const quint64 read = BytesRead(*window);
        QVERIFY(read > 0);

        // The list is put near its top (row 100 at the top edge, a few
        // thousand px), and one flick up takes it to the top and ends a
        // movement of the user's (`movementEnded`, which is where the panel
        // decides whether it follows the end). A flick at the very top would
        // not move, and end nothing.
        QVERIFY(window->List()->setProperty("flickDeceleration", 30000));
        QVERIFY(window->List()->setProperty("maximumFlickVelocity", 50000));
        QVERIFY(QMetaObject::invokeMethod(window->List(), "positionViewAtIndex",
                                          Q_ARG(int, 100),
                                          Q_ARG(int, 0 /* Beginning */)));
        QTRY_COMPARE_WITH_TIMEOUT(TopRow(*window), 100, TIMEOUT_MS);
        QVERIFY(Flick(*window, 45000));
        QCOMPARE(TopRow(*window), 0);
        QCOMPARE(TopText(*window), QString("row 0"));
        QVERIFY(Frame(*window));
        QVERIFY(Frame(*window));
        QCOMPARE(Total(*window), 1500);
        QCOMPARE(BytesRead(*window), read);
        QVERIFY(!window->Panel()->property("following").toBool());

        // A line that comes while the list is at the top does not move it.
        const double scrolledTo = ContentY(*window);
        QVERIFY(Append(RoostLog(), Line(1500, 'W', "load", "row 1500")));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 1501, TIMEOUT_MS);
        QVERIFY(Frame(*window));
        QCOMPARE(ContentY(*window), scrolledTo);
        QCOMPARE(TopText(*window), QString("row 0"));
    }

    // A ring filled to the brim on the first show: the list is at its end and
    // follows, and the newest line is on screen.
    void TheFirstShowOfAFullRingFollowsTheEnd() {
        QByteArray roost;
        QByteArray roostd;
        for (int n = 0; n < 24000; ++n) {
            (n % 2 == 0 ? roost : roostd) +=
                Line(n, 'I', "load", QStringLiteral("row %1").arg(n));
        }
        QVERIFY(Append(RoostLog(), roost));
        QVERIFY(Append(RoostdLog(), roostd));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        // The newest 20000 of both files: rows 4000..23999.
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 20000, TIMEOUT_MS);
        QCOMPARE(Rows(*window), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(AtEnd(*window) && ContentY(*window) > 0,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("row 23999") != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(window->Panel()->property("following").toBool());
        QCOMPARE(Rows(*window), 20000);

        // A line comes: the ring drops its oldest, the list stays at the end.
        QVERIFY(Append(RoostLog(), Line(24000, 'W', "load", "row 24000")));
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("row 24000") != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(AtEnd(*window));
        QCOMPARE(Total(*window), 20000);
        QVERIFY(window->Panel()->property("following").toBool());
    }

    // The list gets shorter while it follows (the divider dragged down, the
    // window made smaller): the newest line stays on screen.
    void FollowModeKeepsTheEndWhenTheListGetsShorter() {
        QByteArray lines;
        for (int n = 0; n < 400; ++n) {
            lines += Line(n, 'I', "load", QStringLiteral("row %1").arg(n));
        }
        QVERIFY(Append(RoostLog(), lines));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 400, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(AtEnd(*window) && ContentY(*window) > 0,
                                 TIMEOUT_MS);
        QVERIFY(window->Panel()->property("following").toBool());

        const double before = window->List()->height();
        window->Area()->setProperty("draggedHeight", 250);
        QTRY_VERIFY_WITH_TIMEOUT(window->List()->height() < before - 100,
                                 TIMEOUT_MS);
        QVERIFY(Frame(*window));
        QTRY_VERIFY_WITH_TIMEOUT(AtEnd(*window), TIMEOUT_MS);
        QVERIFY(window->Panel()->property("following").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(window->LineIsVisible("row 399"), TIMEOUT_MS);
    }

    // A line of megabytes (the raw stderr of a backend) is shown cut, so that
    // the delegate does not lay out all of it (the limit is maxLineChars of
    // LogPanel.qml, design.md §9); a short line is shown whole.
    void ALongLineIsShownCut() {
        constexpr qsizetype longBytes = 2 * 1024 * 1024;
        QVERIFY(Append(RoostLog(), Line(1, 'I', "load", "a short line")));
        QVERIFY(Append(RoostdLog(),
                       "long-marker " + QByteArray(longBytes, 'x') + "\n"));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 2, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("long-marker") != nullptr,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("a short line") != nullptr,
                                 TIMEOUT_MS);
        const int limit = window->Panel()->property("maxLineChars").toInt();
        QVERIFY(limit > 0 && limit < 10000);
        // The source and the category come before the text: a few more
        // characters, and the ellipsis.
        const QString shown =
            window->LineWith("long-marker")->property("text").toString();
        QVERIFY2(shown.size() <= limit + 32,
                 qPrintable(QString::number(shown.size())));
        QVERIFY(shown.endsWith(QChar(0x2026)));
        const QString shortLine =
            window->LineWith("a short line")->property("text").toString();
        QVERIFY(!shortLine.endsWith(QChar(0x2026)));
        QVERIFY(Frame(*window));
        QVERIFY(window->Panel()->property("following").toBool());
    }

    // The cut does not split a surrogate pair: an emoji at the limit goes out
    // whole or not at all, never as a lone high surrogate (a placeholder box)
    // before the ellipsis.
    void TheCutDoesNotSplitASurrogatePair() {
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        const int limit = window->Panel()->property("maxLineChars").toInt();
        QVERIFY(limit > 2);
        const QString emoji = QString::fromUtf8("\xF0\x9F\x98\x80");
        const auto shown = [&](const QString& text) {
            QVariant result;
            QMetaObject::invokeMethod(window->Panel(), "shownText",
                                      Q_RETURN_ARG(QVariant, result),
                                      Q_ARG(QVariant, text));
            return result.toString();
        };
        // The high surrogate is the last unit that would be kept: it goes.
        const QString split = shown(QString(limit - 1, u'x') + emoji + "tail");
        QCOMPARE(split, QString(limit - 1, u'x') + QChar(0x2026));
        // The pair fits whole: it stays.
        const QString whole = shown(QString(limit - 2, u'x') + emoji + "tail");
        QCOMPARE(whole, QString(limit - 2, u'x') + emoji + QChar(0x2026));
        // A line within the limit is as it is.
        QCOMPARE(shown(QString(limit - 2, u'x') + emoji),
                 QString(limit - 2, u'x') + emoji);
    }

    // Cmd+J with the keyboard in a terminal (macOS: the key is the command's,
    // and the terminal does not get it; elsewhere there is no key, and the
    // press is the terminal program's).
    void TheKeyTogglesThePanelWhileTheTerminalHasTheKeyboard() {
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QQmlComponent component(window->Engine.get());
        component.setData(
            "import QtQuick\nimport Roost.Api\n"
            "TerminalItem { width: 100; height: 100 }",
            QUrl());
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QQuickItem> terminal(
            qobject_cast<QQuickItem*>(component.create()));
        QVERIFY(terminal != nullptr);
        terminal->setParentItem(window->Window()->contentItem());
        QVERIFY(QTest::qWaitForWindowActive(window->Window()));
        terminal->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(terminal->hasActiveFocus(), TIMEOUT_MS);
        PressCounter presses;
        terminal->installEventFilter(&presses);

        PressJ(*window);
#ifdef Q_OS_MACOS
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), PANEL, TIMEOUT_MS);
        QCOMPARE(presses.Presses, 0);
        // The panel took the keyboard (a probe: the terminal does not keep
        // it). The terminal gets it back, as by a click, and the key still
        // closes the panel.
        QTRY_VERIFY_WITH_TIMEOUT(window->Panel()->hasActiveFocus(), TIMEOUT_MS);
        terminal->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(terminal->hasActiveFocus(), TIMEOUT_MS);
        PressJ(*window);
        QTRY_VERIFY_WITH_TIMEOUT(window->Current().isEmpty(), TIMEOUT_MS);
        QCOMPARE(presses.Presses, 0);
#else
        // No key: a command that does run is the barrier after the press, and
        // the panel is closed before it.
        const QFuture<rpc::Result> barrier =
            window->Api->Commands().Run("logs.togglePanel");
        QVERIFY(WaitFor(barrier));
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), PANEL, TIMEOUT_MS);
#endif
        terminal.reset();
    }

    // A reload of the plugin (the developer mode) makes the item and the panel
    // again: the command is registered again and works, and a panel that was
    // open is open again, with no warning (they fail the case).
    void AReloadOfThePluginRegistersTheCommandAndReopensThePanel() {
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QPointer<QQuickItem> old = window->Panel();
        QVERIFY(old != nullptr);

        window->Loader->Reload("logs");
        QVERIFY(old.isNull());
        QCOMPARE(window->Current(), PANEL);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Panel() != nullptr && window->Model() != nullptr &&
                window->Model()->property("loaded").toBool(),
            TIMEOUT_MS);
        QCOMPARE(window->Items->Ids(), QStringList{"logs/counts"});
        QCOMPARE(window->Panels->Ids(), QStringList{PANEL});
        QVERIFY(window->Loader->Problems().isEmpty());
        QVERIFY(window->Find("logStatusButton") != nullptr);

        // The command of the new item closes the open panel, and opens it.
        const QFuture<rpc::Result> close =
            window->Api->Commands().Run("logs.togglePanel");
        QVERIFY(WaitFor(close));
        QTRY_VERIFY_WITH_TIMEOUT(window->Current().isEmpty(), TIMEOUT_MS);
        const QFuture<rpc::Result> open =
            window->Api->Commands().Run("logs.togglePanel");
        QVERIFY(WaitFor(open));
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), PANEL, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("logList") != nullptr,
                                 TIMEOUT_MS);
    }

    // The panel closes with the keyboard in its text filter: the terminal that
    // had the keyboard before the panel opened has it again, and a typed key
    // reaches it. Closed by the key on macOS, by the command the key runs
    // where there is no key (Linux).
    void ClosingByTheToggleGivesTheKeyboardBackToTheTerminal() {
        // The terminals outlive the window, which takes their slots.
        LayoutTerminals terminals;
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(ShowLayout(*window, terminals, {"term"}));
        QVERIFY(GiveKeyboard(*window, terminals, "term"));
        QQuickItem* terminal = terminals["term"]->Item.get();

        QVERIFY(OpenWithTheKeyboardInTheFilter(*window));
        QVERIFY(!terminal->hasActiveFocus());
        QVERIFY(Toggle(*window));
        QTRY_VERIFY_WITH_TIMEOUT(window->Current().isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(terminal->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(window->Window()->activeFocusItem(), terminal);

        QTest::keyClick(window->Window(), Qt::Key_X);
        QTRY_COMPARE_WITH_TIMEOUT(terminals["term"]->Presses.Presses, 1,
                                  TIMEOUT_MS);
    }

    // The same, closed by a click on the item of the status bar.
    void ClosingByTheStatusItemGivesTheKeyboardBackToTheTerminal() {
        LayoutTerminals terminals;
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(ShowLayout(*window, terminals, {"term"}));
        QVERIFY(GiveKeyboard(*window, terminals, "term"));
        QQuickItem* terminal = terminals["term"]->Item.get();
        QQuickItem* button = window->Find("logStatusButton");
        QVERIFY(button != nullptr);

        QVERIFY(OpenWithTheKeyboardInTheFilter(*window));
        Click(*window, button);
        QTRY_VERIFY_WITH_TIMEOUT(window->Current().isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(terminal->hasActiveFocus(), TIMEOUT_MS);

        QTest::keyClick(window->Window(), Qt::Key_X);
        QTRY_COMPARE_WITH_TIMEOUT(terminals["term"]->Presses.Presses, 1,
                                  TIMEOUT_MS);
    }

    // The keyboard is not in the panel when it closes (it is in an item
    // outside the layout): closing does not move it.
    void ClosingDoesNotMoveTheKeyboardThatIsOutsideThePanel() {
        LayoutTerminals terminals;
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(ShowLayout(*window, terminals, {"term"}));
        QVERIFY(GiveKeyboard(*window, terminals, "term"));
        QQuickItem* terminal = terminals["term"]->Item.get();
        QQuickItem outside;
        outside.setParentItem(window->Window()->contentItem());
        outside.setSize({50, 50});
        outside.setActiveFocusOnTab(true);

        QVERIFY(Toggle(*window));
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), PANEL, TIMEOUT_MS);
        outside.forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(outside.hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(Toggle(*window));
        QTRY_VERIFY_WITH_TIMEOUT(window->Current().isEmpty(), TIMEOUT_MS);
        // A barrier: the loop has run what the close queued (the layout's
        // returnKeyboard is a callLater of the same turn).
        QVERIFY(Frame(*window));
        QVERIFY(outside.hasActiveFocus());
        QVERIFY(!terminal->hasActiveFocus());
    }

    // The terminal that had the keyboard before the panel opened is gone when
    // it closes (its session closed, the layout has the other one only): the
    // keyboard goes to the terminal that the ring is on now.
    void ClosingGivesTheKeyboardToTheCurrentTerminalWhenTheOldOneIsGone() {
        LayoutTerminals terminals;
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(ShowLayout(*window, terminals, {"first", "second"}));
        QVERIFY(GiveKeyboard(*window, terminals, "second"));
        QVERIFY(OpenWithTheKeyboardInTheFilter(*window));
        QQuickItem* filter = window->Find("logTextFilter");

        // The session of "second" closes: the layout is the "first" only,
        // the ring goes to it, and the keyboard stays in the panel.
        QVERIFY(ShowLayout(*window, terminals, {"first"}));
        QTRY_COMPARE_WITH_TIMEOUT(
            View(*window)->property("lastFocused").toString(),
            QStringLiteral("first"), TIMEOUT_MS);
        QVERIFY(KeyboardIn(*window, filter));

        QVERIFY(Toggle(*window));
        QTRY_VERIFY_WITH_TIMEOUT(window->Current().isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(terminals["first"]->Item->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(window->Window(), Qt::Key_X);
        QTRY_COMPARE_WITH_TIMEOUT(terminals["first"]->Presses.Presses, 1,
                                  TIMEOUT_MS);
        QCOMPARE(terminals["second"]->Presses.Presses, 0);
    }

    // The panel opened by its command takes the keyboard: the first filter
    // has it, a letter typed lands there and not in the terminal, and Tab
    // goes on to the list. Where the key is (macOS) it is a real press.
    void TheCommandGivesTheKeyboardToTheFirstFilter() {
        LayoutTerminals terminals;
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(ShowLayout(*window, terminals, {"term"}));
        QVERIFY(GiveKeyboard(*window, terminals, "term"));

        QVERIFY(Toggle(*window));
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), PANEL, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("logLevelFilter") != nullptr,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            KeyboardIn(*window, window->Find("logLevelFilter")), TIMEOUT_MS);
        QVERIFY(!terminals["term"]->Item->hasActiveFocus());

        // A letter picks the entry of the level filter that starts with it
        // ("Debug and up"): it is the filter that has it, and the terminal
        // got no press.
        QTest::keyClick(window->Window(), Qt::Key_D);
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Model()->property("minLevel").toString(), QString("D"),
            TIMEOUT_MS);
        QCOMPARE(terminals["term"]->Presses.Presses, 0);

        // Tab through the other three filters and the switch to the list.
        for (int tab = 0; tab < 5; ++tab) {
            QTest::keyClick(window->Window(), Qt::Key_Tab);
        }
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardIn(*window, window->List()),
                                 TIMEOUT_MS);
        QVERIFY(window->Find("logListRing")->isVisible());
        QCOMPARE(terminals["term"]->Presses.Presses, 0);

        // The toggle again closes the panel and the terminal has the keyboard.
        QVERIFY(Toggle(*window));
        QTRY_VERIFY_WITH_TIMEOUT(window->Current().isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(terminals["term"]->Item->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    // A click on the item of the status bar opens the panel and leaves the
    // keyboard where it is: a press of the pointer does not move it.
    void AClickOnTheStatusItemLeavesTheKeyboardInTheTerminal() {
        LayoutTerminals terminals;
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(ShowLayout(*window, terminals, {"term"}));
        QVERIFY(GiveKeyboard(*window, terminals, "term"));
        QQuickItem* button = window->Find("logStatusButton");
        QVERIFY(button != nullptr);

        Click(*window, button);
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), PANEL, TIMEOUT_MS);
        // The barrier: a frame after the panel is in the area, and the
        // command that goes after the click.
        QTRY_VERIFY_WITH_TIMEOUT(window->Find("logLevelFilter") != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(Frame(*window));
        QVERIFY(terminals["term"]->Item->hasActiveFocus());
    }

    // The list scrolls by the keys: PageUp stops the follow mode and moves the
    // view, Down moves it back by a line, End resumes the follow mode, Home
    // goes to the first line.
    void TheListScrollsByTheKeys() { ScrollByTheKeys(Qt::NoModifier); }

    // On macOS the arrows, Home and End come with the keypad modifier: the
    // list scrolls by them all the same, and its own key navigation does not
    // move the current line to the top.
    void TheListScrollsByTheKeysWithTheKeypadModifier() {
        ScrollByTheKeys(Qt::KeypadModifier);
    }

    // A scroll to the end that is queued while following (the list got
    // shorter, lines came in) does not undo a key scroll that comes before it
    // runs: PageUp ends the follow mode, and the queued pin leaves the view.
    void AQueuedPinDoesNotUndoAKeyScroll() {
        QByteArray lines;
        for (int n = 0; n < 400; ++n) {
            lines += Line(n, 'I', "load", QStringLiteral("row %1").arg(n));
        }
        QVERIFY(Append(RoostLog(), lines));
        LayoutTerminals terminals;
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(ShowLayout(*window, terminals, {"term"}));
        QVERIFY(GiveKeyboard(*window, terminals, "term"));
        QVERIFY(Toggle(*window));
        QTRY_COMPARE_WITH_TIMEOUT(window->Current(), PANEL, TIMEOUT_MS);
        window->Area()->setProperty("draggedHeight", 500);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Model() != nullptr &&
                window->Model()->property("loaded").toBool() &&
                window->List() != nullptr,
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 400, TIMEOUT_MS);
        // The end is measured once the area has its height: a list that grows
        // after the key moves its end up to where the key put the view.
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Area()->height(),
            window->Area()->property("wantedHeight").toDouble(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            AtEnd(*window) && ContentY(*window) > 0 &&
                !window->List()->property("pinQueued").toBool(),
            TIMEOUT_MS);
        window->List()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(window->List()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(window->Panel()->property("following").toBool());

        // The pin is queued, and the key comes before the event loop runs it
        // (no event is processed between the two calls).
        const double atTheEnd = ContentY(*window);
        QVERIFY(QMetaObject::invokeMethod(window->List(), "queuePin"));
        QVERIFY(window->List()->property("pinQueued").toBool());
        QTest::keyClick(window->Window(), Qt::Key_PageUp, Qt::NoModifier);
        QVERIFY(!window->Panel()->property("following").toBool());

        // The pin runs: the view stays where the key put it.
        QTRY_VERIFY_WITH_TIMEOUT(
            !window->List()->property("pinQueued").toBool(), TIMEOUT_MS);
        QVERIFY(Frame(*window));
        QVERIFY(!window->Panel()->property("following").toBool());
        QVERIFY(ContentY(*window) < atTheEnd);
        QVERIFY(!AtEnd(*window));
    }

    // At uiFontSize 26 the filter row is as high as its text, nothing in it
    // is cut, and it stays inside the panel.
    void TheFilterRowAtAGreatFontIsNotCut() {
        QVERIFY(Append(RoostLog(), Line(1, 'I', "roost.plugin.logs",
                                        "the panel is shown")));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        const QFuture<rpc::Result> writing = window->Api->Store().Set(
            QStringLiteral("settings"), QJsonObject{{"uiFontSize", 26}});
        QTRY_VERIFY_WITH_TIMEOUT(writing.isFinished(), TIMEOUT_MS);
        QVERIFY(writing.result());
        const QQuickItem* filters = window->Find("logFilters");
        QVERIFY(filters != nullptr);
        const QQuickItem* level = window->Find("logLevelFilter");
        const QQuickItem* field = window->Find("logTextFilter");
        QVERIFY(level != nullptr && field != nullptr);
        QVERIFY(QTest::qWaitFor(
            [&] {
                return field->property("font").value<QFont>().pointSizeF() > 20;
            },
            TIMEOUT_MS));
        QVERIFY(Frame(*window));
        QVERIFY(testing::SaveSnapshot(window->Window(), "filters-font26"));
        // Each control is as high as its line of text, and none leaves the
        // row of the filters.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (const QQuickItem* control : {level, field}) {
                    const QFontMetricsF metrics(
                        control->property("font").value<QFont>());
                    if (control->height() < metrics.height() ||
                        control->y() + control->height() > filters->height() ||
                        control->x() + control->width() >
                            filters->width() + 0.5) {
                        return false;
                    }
                }
                return true;
            }(),
            TIMEOUT_MS);
        // No text of the row is cut: the choice of a box and the placeholder.
        const auto cut = [&] {
            QStringList found;
            QList<QQuickItem*> todo{window->Find("logFilters")};
            while (!todo.isEmpty()) {
                const QQuickItem* item = todo.takeLast();
                todo.append(item->childItems());
                if (item->isVisible() && item->width() > 0 &&
                    item->metaObject()->indexOfProperty("truncated") >= 0 &&
                    item->property("truncated").toBool()) {
                    found.append(item->property("text").toString());
                }
            }
            return found.join("; ");
        };
        QTRY_VERIFY2_WITH_TIMEOUT(cut().isEmpty(), qPrintable(cut()),
                                  TIMEOUT_MS);
    }

    // Pictures for a person to look at (ROOST_TEST_SNAPSHOTS): the panel open
    // with lines of every level, and the item with counts.
    void ThePanelAndTheItemOnScreen() {
        QByteArray roost;
        roost += Line(1, 'I', "roost.plugin.logs", "the panel is shown");
        roost += Line(2, 'D', "roost.layout", "layout saved");
        roost += Line(3, 'W', "roost.plugin.notifications", "no sound set");
        roost += Line(4, 'I', "roost.session", "session started");
        roost += Line(5, 'C', "roost.plugin.sessions", "the list is broken");
        QVERIFY(Append(RoostLog(), roost));
        QVERIFY(Append(RoostdLog(), Line(6, 'W', "roostd", "slow backend") +
                                        "stderr of a backend, no level\n"));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QTest::ignoreMessage(QtWarningMsg, "a warning on the picture");
        qWarning("a warning on the picture");
        QTest::ignoreMessage(QtCriticalMsg, "an error on the picture");
        qCritical("an error on the picture");
        QTRY_COMPARE_WITH_TIMEOUT(window->Numbers(), (QStringList{"1", "1"}),
                                  TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "closed"));
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Rows(*window), 7, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("slow backend") != nullptr,
                                 TIMEOUT_MS);
        QTest::ignoreMessage(QtWarningMsg, "another warning on the picture");
        qWarning("another warning on the picture");
        QTRY_COMPARE_WITH_TIMEOUT(window->Numbers(), (QStringList{"0", "1"}),
                                  TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "open"));
    }

    // Off (the default) a long line is one row that the list scrolls sideways
    // to its end; on, it takes the rows it needs and nothing scrolls sideways.
    void TheSwitchWrapsLongLines() {
        QVERIFY(WriteLongAndShort(399));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 400, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->LineWith("END-MARK") != nullptr && Settled(*window),
            TIMEOUT_MS);
        QQuickItem* toggle = window->Find("logWrapSwitch");
        QQuickItem* bar = window->Find("logSidewaysBar");
        QQuickItem* list = window->List();
        QVERIFY(toggle != nullptr && bar != nullptr);
        QVERIFY(!Wrapped(*window));
        QVERIFY(!toggle->property("checked").toBool());

        QQuickItem* longLine = window->LineWith("END-MARK");
        const double oneRow = window->LineWith("row 398")->height();
        QCOMPARE(longLine->height(), oneRow);
        QVERIFY(!longLine->property("truncated").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible(), TIMEOUT_MS);
        // The bar is under the list, not over its last line.
        QTRY_VERIFY_WITH_TIMEOUT(bar->y() >= list->y() + list->height(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Settled(*window), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "unwrapped"));

        // Right goes sideways, as far as the end of the longest line, which
        // stops before the vertical bar; the list still follows.
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), TIMEOUT_MS);
        const auto atTheRight = [&] {
            return Number(list, "contentX") + list->width() >=
                   Number(list, "contentWidth") - 1;
        };
        for (int i = 0; i < 500 && !atTheRight(); ++i) {
            QTest::keyClick(window->Window(), Qt::Key_Right);
        }
        QVERIFY(atTheRight());
        const double lineEnd =
            list->mapRectFromItem(longLine, QRectF(0, 0, longLine->width(), 1))
                .right();
        QVERIFY2(lineEnd <= list->width() - 5,
                 qPrintable(QString::number(lineEnd)));
        QVERIFY(Following(*window));
        QVERIFY(testing::SaveSnapshot(window->Window(), "sideways"));
        QTest::keyClick(window->Window(), Qt::Key_Left);
        QVERIFY(!atTheRight());

        // Shift with the wheel goes sideways too, and not up.
        const double x = Number(list, "contentX");
        const double y = ContentY(*window);
        Wheel(*window, QPoint(0, 120), Qt::ShiftModifier);
        // A wheel turn that the list takes moves it over later frames: the end
        // of the movement is the barrier for "it did not go up".
        QTRY_VERIFY_WITH_TIMEOUT(
            Number(list, "contentX") < x && !list->property("moving").toBool(),
            TIMEOUT_MS);
        QVERIFY(Frame(*window));
        QCOMPARE(ContentY(*window), y);

        // A trackpad goes sideways by itself, and lines that come do not take
        // the list back to the left.
        const double shifted = Number(list, "contentX");
        Wheel(*window, QPoint(120, 0), Qt::NoModifier);
        QTRY_VERIFY_WITH_TIMEOUT(Number(list, "contentX") < shifted &&
                                     !list->property("moving").toBool(),
                                 TIMEOUT_MS);
        const double kept = Number(list, "contentX");
        QVERIFY(kept > 0);
        QVERIFY(Append(RoostLog(), Line(500, 'I', "load", "while sideways")));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 401, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->LineWith("while sideways") != nullptr && Settled(*window),
            TIMEOUT_MS);
        QVERIFY(Following(*window));
        QCOMPARE(Number(list, "contentX"), kept);

        Click(*window, toggle);
        QTRY_VERIFY_WITH_TIMEOUT(Wrapped(*window), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            window->LineWith("END-MARK") != nullptr && Settled(*window),
            TIMEOUT_MS);
        longLine = window->LineWith("END-MARK");
        QTRY_VERIFY_WITH_TIMEOUT(longLine->height() >= 3 * oneRow, TIMEOUT_MS);
        QVERIFY(longLine->width() <= list->width());
        QVERIFY(!longLine->property("truncated").toBool());
        QCOMPARE(Number(list, "contentWidth"), list->width());
        QCOMPARE(Number(list, "contentX"), 0.0);
        QVERIFY(!bar->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(Settled(*window), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "wrapped"));
    }

    // Text breaks a row at a line separator as at a new line: not wrapped, a
    // line with one is still one row.
    void ALineSeparatorDoesNotBreakTheRow() {
        QVERIFY(Append(RoostLog(), Line(1, 'I', "load", "plain") +
                                       Line(2, 'I', "load",
                                            QStringLiteral("before") +
                                                QChar(0x2028) + "after")));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("plain") != nullptr &&
                                     window->LineWith("after") != nullptr,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(window->LineWith("after")->height(),
                                  window->LineWith("plain")->height(),
                                  TIMEOUT_MS);
    }

    // The sideways range is of the font the lines are in: a smaller font
    // leaves no empty way to the right.
    void ASmallerFontShortensTheSidewaysRange() {
        QVERIFY(WriteLongAndShort(399));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_VERIFY_WITH_TIMEOUT(
            window->LineWith("END-MARK") != nullptr && Settled(*window),
            TIMEOUT_MS);
        const QQuickItem* list = window->List();
        // The range ends a vertical bar after the longest line.
        const auto spare = [&] {
            const QQuickItem* line = window->LineWith("END-MARK");
            return line == nullptr
                       ? -1.0
                       : Number(list, "contentWidth") - line->width();
        };
        const double bar = spare();
        QVERIFY(bar >= 0 && bar < 30);
        const double wide = Number(list, "contentWidth");
        const QFuture<rpc::Result> writing = window->Api->Store().Set(
            QStringLiteral("settings"),
            QJsonObject{{"terminalFont", QJsonObject{{"size", 8}}}});
        QTRY_VERIFY_WITH_TIMEOUT(writing.isFinished(), TIMEOUT_MS);
        QVERIFY(writing.result());
        QTRY_VERIFY_WITH_TIMEOUT(
            window->LineWith("END-MARK") != nullptr &&
                window->LineWith("END-MARK")->width() < wide - 100,
            TIMEOUT_MS);
        QTRY_VERIFY2_WITH_TIMEOUT(
            qAbs(spare() - bar) <= 1,
            qPrintable(
                QStringLiteral("spare %1, was %2").arg(spare()).arg(bar)),
            TIMEOUT_MS);
    }

    // Pictures of both modes with long and short lines, in ROOST_TEST_SNAPSHOTS
    // for a person to look at.
    void PicturesOfBothModes_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }
    void PicturesOfBothModes() {
        QFETCH(bool, dark);
        std::optional<testing::ScopedEnv> themeFile;
        if (dark) {
            const QString path = Logs_->filePath("dark-theme.json");
            QVERIFY(Append(path, DARK_THEME));
            themeFile.emplace("ROOST_TEST_THEME_FILE", path.toUtf8());
        }
        const QString tail = QStringLiteral(" and more of it").repeated(20);
        QByteArray lines;
        for (int n = 0; n < 40; ++n) {
            lines += Line(n, n % 7 == 3 ? 'W' : 'I', "load",
                          QStringLiteral("row %1").arg(n) +
                              (n % 5 == 2 ? tail : QString()));
        }
        QVERIFY(Append(RoostLog(), lines));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        const QString look = dark ? "dark" : "light";
        if (dark) {
            const QColor before = window->Singleton->theme()->text();
            const QFuture<rpc::Result> writing = window->Api->Store().Set(
                QStringLiteral("settings"), QJsonObject{{"theme", "test"}});
            QTRY_VERIFY_WITH_TIMEOUT(writing.isFinished(), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(
                window->Singleton->theme()->text() != before, TIMEOUT_MS);
        }
        QTRY_VERIFY_WITH_TIMEOUT(
            window->LineWith("row 39") != nullptr && Settled(*window),
            TIMEOUT_MS);
        QQuickItem* toggle = window->Find("logWrapSwitch");
        QVERIFY(toggle != nullptr);
        for (const int width : {1000, 640}) {
            const QString size = width < 1000 ? look + "-narrow" : look;
            window->Window()->resize(width, 800);
            QTRY_VERIFY_WITH_TIMEOUT(window->List()->width() < width,
                                     TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(Settled(*window), TIMEOUT_MS);
            QVERIFY(testing::SaveSnapshot(window->Window(), size));
            window->List()->forceActiveFocus();
            for (int i = 0; i < 4; ++i) {
                QTest::keyClick(window->Window(), Qt::Key_Right);
            }
            QVERIFY(
                testing::SaveSnapshot(window->Window(), size + "-sideways"));
            Click(*window, toggle);
            QTRY_VERIFY_WITH_TIMEOUT(Wrapped(*window) && Settled(*window),
                                     TIMEOUT_MS);
            QVERIFY(testing::SaveSnapshot(window->Window(), size + "-wrapped"));
            Click(*window, toggle);
            QTRY_VERIFY_WITH_TIMEOUT(!Wrapped(*window) && Settled(*window),
                                     TIMEOUT_MS);
        }
    }

    // At the end the list stays at the end, in both modes and across the
    // switch, when lines come.
    void FollowModeHoldsInBothModes() {
        QVERIFY(WriteLongAndShort(395));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 400, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Settled(*window) && ContentY(*window) > 0,
                                 TIMEOUT_MS);
        QQuickItem* toggle = window->Find("logWrapSwitch");
        QVERIFY(toggle != nullptr);
        const QString tail = QStringLiteral(" tail").repeated(80);
        for (int step = 0; step < 3; ++step) {
            const QString marker = QStringLiteral("new %1").arg(step);
            QVERIFY(Append(RoostLog(),
                           Line(500 + step, 'I', "load", marker + tail)));
            QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 401 + step, TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(
                window->LineWith(marker) != nullptr && Settled(*window),
                TIMEOUT_MS);
            QVERIFY(Following(*window));
            Click(*window, toggle);
            QTRY_COMPARE_WITH_TIMEOUT(Wrapped(*window), step % 2 == 0,
                                      TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(Settled(*window), TIMEOUT_MS);
            QVERIFY(Following(*window));
        }
        // A narrower window makes wrapped rows taller: still the end.
        QVERIFY(Wrapped(*window));
        window->Window()->resize(640, 800);
        QTRY_VERIFY_WITH_TIMEOUT(window->List()->width() < 640, TIMEOUT_MS);
        QVERIFY(Frame(*window));
        QTRY_VERIFY_WITH_TIMEOUT(Settled(*window), TIMEOUT_MS);
        QVERIFY(testing::SaveSnapshot(window->Window(), "narrow-wrapped"));
    }

    // Wrapped rows are of different heights and the list only guesses the
    // height of those it has not made: the end and the start are still reached.
    void WrappedRowsOfDifferentHeightsReachBothEnds_data() {
        QTest::addColumn<int>("from");
        QTest::addColumn<int>("to");
        // Rows [from, to) are long; from < 0: every row has its own length.
        QTest::newRow("mixed") << -1 << -1;
        QTest::newRow("long-at-the-end") << 300 << 400;
        QTest::newRow("long-at-the-start") << 0 << 100;
    }
    void WrappedRowsOfDifferentHeightsReachBothEnds() {
        QFETCH(int, from);
        QFETCH(int, to);
        QByteArray lines;
        for (int n = 0; n < 400; ++n) {
            const int words = from < 0              ? n % 5 * 30
                              : n >= from && n < to ? 90
                                                    : 0;
            lines += Line(n, 'I', "load",
                          QStringLiteral("row %1").arg(n) +
                              QStringLiteral(" word").repeated(words));
        }
        QVERIFY(Append(RoostLog(), lines));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 400, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            window->Area()->height(),
            window->Area()->property("wantedHeight").toDouble(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Settled(*window) && ContentY(*window) > 0,
                                 TIMEOUT_MS);
        QQuickItem* toggle = window->Find("logWrapSwitch");
        QQuickItem* toEnd = window->Find("logToEnd");
        QVERIFY(toggle != nullptr && toEnd != nullptr);
        window->List()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(window->List()->hasActiveFocus(), TIMEOUT_MS);
        const auto press = [&](Qt::Key key) {
            QTest::keyClick(window->Window(), key);
        };
#define VERIFY_AT_THE_END()                                        \
    QTRY_VERIFY2_WITH_TIMEOUT(                                     \
        NotAtTheEnd(*window).isEmpty() && Following(*window) &&    \
            !window->List()->property("pinQueued").toBool(),       \
        qPrintable(NotAtTheEnd(*window) +                          \
                   (Following(*window) ? "" : ", not following")), \
        TIMEOUT_MS);                                               \
    QVERIFY(Frame(*window));                                       \
    QVERIFY2(NotAtTheEnd(*window).isEmpty(),                       \
             qPrintable(NotAtTheEnd(*window)));                    \
    QVERIFY(Following(*window))

        // Switched on at the end.
        Click(*window, toggle);
        QTRY_VERIFY_WITH_TIMEOUT(Wrapped(*window), TIMEOUT_MS);
        VERIFY_AT_THE_END();
        window->List()->forceActiveFocus();

        press(Qt::Key_Home);
        QTRY_VERIFY_WITH_TIMEOUT(AtTheStart(*window), TIMEOUT_MS);
        QVERIFY(!Following(*window));
        press(Qt::Key_End);
        VERIFY_AT_THE_END();

        press(Qt::Key_Home);
        QTRY_VERIFY_WITH_TIMEOUT(AtTheStart(*window) && toEnd->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(Frame(*window));
        Click(*window, toEnd);
        VERIFY_AT_THE_END();

        // A page up leaves the end; pages down come back to it and follow.
        window->List()->forceActiveFocus();
        press(Qt::Key_PageUp);
        press(Qt::Key_PageUp);
        QVERIFY(Frame(*window));
        QVERIFY(!Following(*window));
        for (int i = 0; i < 20 && !Following(*window); ++i) {
            press(Qt::Key_PageDown);
            QVERIFY(Frame(*window));
        }
        VERIFY_AT_THE_END();

        // Lines that come keep the end.
        QVERIFY(Append(RoostLog(),
                       Line(500, 'I', "load",
                            "new" + QStringLiteral(" tail").repeated(80))));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 401, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(window->LineWith("new tail") != nullptr,
                                 TIMEOUT_MS);
        VERIFY_AT_THE_END();
#undef VERIFY_AT_THE_END
    }

    // Scrolled up, the row at the top stays there across the switch, and new
    // lines do not move it.
    void TheReadingPlaceStaysAcrossTheSwitch() {
        QByteArray lines;
        for (int n = 0; n < 400; ++n) {
            lines += Line(n, 'I', "load",
                          QStringLiteral("row %1").arg(n) +
                              QStringLiteral(" word").repeated(n % 5 * 30));
        }
        QVERIFY(Append(RoostLog(), lines));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 400, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Settled(*window) && ContentY(*window) > 0,
                                 TIMEOUT_MS);
        window->List()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(window->List()->hasActiveFocus(), TIMEOUT_MS);
        for (int i = 0; i < 4; ++i) {
            QTest::keyClick(window->Window(), Qt::Key_PageUp);
        }
        QVERIFY(Frame(*window));
        const int top = TopRow(*window);
        QVERIFY(top > 0);
        QVERIFY(!Following(*window));
        QQuickItem* toggle = window->Find("logWrapSwitch");
        QVERIFY(toggle != nullptr);
        Click(*window, toggle);
        QTRY_VERIFY_WITH_TIMEOUT(Wrapped(*window), TIMEOUT_MS);
        QVERIFY(Frame(*window));
        QTRY_COMPARE_WITH_TIMEOUT(TopRow(*window), top, TIMEOUT_MS);
        QVERIFY(!Following(*window));

        // Into a row of several lines (every fifth is), a few lines below its
        // start: not wrapped it is one line, and it is still the one at the
        // top.
        window->List()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(window->List()->hasActiveFocus(), TIMEOUT_MS);
        for (int i = 0; i < 50 && TopRow(*window) % 5 != 4; ++i) {
            QTest::keyClick(window->Window(), Qt::Key_Down);
            QVERIFY(Frame(*window));
        }
        const int longRow = TopRow(*window);
        QCOMPARE(longRow % 5, 4);
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QTest::keyClick(window->Window(), Qt::Key_Down);
        QVERIFY(Frame(*window));
        QCOMPARE(TopRow(*window), longRow);
        Click(*window, toggle);
        QTRY_VERIFY_WITH_TIMEOUT(!Wrapped(*window), TIMEOUT_MS);
        QVERIFY(Frame(*window));
        QTRY_COMPARE_WITH_TIMEOUT(TopRow(*window), longRow, TIMEOUT_MS);
        QVERIFY(!Following(*window));
        QVERIFY(Append(RoostLog(), Line(500, 'I', "load", "a new line")));
        QTRY_COMPARE_WITH_TIMEOUT(Total(*window), 401, TIMEOUT_MS);
        QVERIFY(Frame(*window));
        QCOMPARE(TopRow(*window), longRow);
    }

    // The choice is in the store: a new window has it, and can turn it off.
    void TheChoiceOfWrappingSurvivesARestartOfTheWindow() {
        QVERIFY(Append(RoostLog(), Line(1, 'I', "load", "a line")));
        for (const bool wrap : {true, false}) {
            {
                auto window = OpenWindow();
                QVERIFY(window != nullptr);
                QVERIFY(OpenPanel(*window));
                QTRY_VERIFY_WITH_TIMEOUT(
                    window->Panel()->property("storeRead").toBool(),
                    TIMEOUT_MS);
                QCOMPARE(Wrapped(*window), !wrap);
                QQuickItem* toggle = window->Find("logWrapSwitch");
                QVERIFY(toggle != nullptr);
                // By the keyboard: the switch is a stop of Tab.
                QQuickItem* field = window->Find("logTextFilter");
                QVERIFY(field != nullptr);
                QVERIFY(QTest::qWaitForWindowActive(window->Window()));
                field->forceActiveFocus(Qt::TabFocusReason);
                QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
                QTest::keyClick(window->Window(), Qt::Key_Tab);
                QTRY_VERIFY_WITH_TIMEOUT(toggle->hasActiveFocus(), TIMEOUT_MS);
                QTest::keyClick(window->Window(), Qt::Key_Space);
                QTRY_COMPARE_WITH_TIMEOUT(Wrapped(*window), wrap, TIMEOUT_MS);
                QTRY_VERIFY_WITH_TIMEOUT(StoredWrap(*window, wrap), TIMEOUT_MS);
            }
            auto window = OpenWindow();
            QVERIFY(window != nullptr);
            QVERIFY(OpenPanel(*window));
            QTRY_VERIFY_WITH_TIMEOUT(
                window->Panel()->property("storeRead").toBool(), TIMEOUT_MS);
            QCOMPARE(Wrapped(*window), wrap);
            QQuickItem* toggle = window->Find("logWrapSwitch");
            QVERIFY(toggle != nullptr);
            QCOMPARE(toggle->property("checked").toBool(), wrap);
            if (wrap) {
                // Back for the next turn, which starts from the other value.
                Click(*window, toggle);
                QTRY_VERIFY_WITH_TIMEOUT(StoredWrap(*window, false),
                                         TIMEOUT_MS);
                Click(*window, toggle);
                QTRY_VERIFY_WITH_TIMEOUT(StoredWrap(*window, true), TIMEOUT_MS);
            }
        }
    }

    // Without roostd the switch works; the choice is written once the store can
    // be read again.
    void TheSwitchWorksWithoutRoostdAndTheChoiceIsWrittenLater() {
        QVERIFY(Append(RoostLog(), Line(1, 'I', "load", "a line")));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(OpenPanel(*window));
        QTRY_VERIFY_WITH_TIMEOUT(
            window->Panel()->property("storeRead").toBool(), TIMEOUT_MS);
        // The window writes that the panel is open; a write that roostd leaves
        // unanswered is a warning. Answers come in the order of the requests.
        QTRY_VERIFY_WITH_TIMEOUT(window->Api->Store()
                                     .Cached("layout")
                                     .value_or(QJsonObject{})["bottomPanel"]
                                     .toObject()["open"]
                                     .toBool(),
                                 TIMEOUT_MS);
        const auto barrier =
            window->Api->Store().Patch("layout", QJsonObject{{"probe", 1}});
        QTRY_VERIFY_WITH_TIMEOUT(barrier.isFinished(), TIMEOUT_MS);
        QVERIFY(Daemon_->Stop());
        QTRY_VERIFY_WITH_TIMEOUT(!window->Singleton->connected(), TIMEOUT_MS);
        QQuickItem* toggle = window->Find("logWrapSwitch");
        QVERIFY(toggle != nullptr);
        Click(*window, toggle);
        QTRY_VERIFY_WITH_TIMEOUT(Wrapped(*window), TIMEOUT_MS);
        QVERIFY(window->Panel()->property("wrapUnsaved").toBool());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QTRY_VERIFY_WITH_TIMEOUT(StoredWrap(*window, true), TIMEOUT_MS);
        QVERIFY(Wrapped(*window));
    }
};

QTEST_MAIN(LogPanelTest)
#include "log_panel_test.moc"
