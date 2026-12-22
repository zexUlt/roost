// Editing the layout: split, tabs, close, links. The first half is the pure
// edits of layout_commands.hpp on trees (no window); the second half is the
// real window against a real roostd: each command changes the layout and the
// document that roostd keeps exactly once, the link editor offers only ports
// of the type of the input, closing leaves no dangling link and never the last
// panel, and an edited layout comes back after a restart.

#include <QAccessible>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QQmlExtensionPlugin>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QWindow>

#include <functional>
#include <memory>
#include <optional>

#include "helpers/combo_popup.hpp"
#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "roost/layout_commands.hpp"
#include "terminal/session_pane.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

LayoutKnownPanels Known() {
    return {
        {"sessions.list",
         {.Inputs = {}, .Outputs = {{"selected", "SessionRef"}}}},
        {"terminal.view",
         {.Inputs = {{"session", "SessionRef"}}, .Outputs = {}}},
        {"terminal.shell", {.Inputs = {}, .Outputs = {}}},
        {"probe.gauge",
         {.Inputs = {},
          .Outputs = {{"level", "Level"}, {"picked", "SessionRef"}}}},
        {"probe.meter", {.Inputs = {{"level", "Level"}}, .Outputs = {}}},
        {"probe.mixer",
         {.Inputs = {{"session", "SessionRef"}, {"level", "Level"}},
          .Outputs = {{"mixed", "SessionRef"}}}},
    };
}

// The panel types with the chat of the plugin chat.
LayoutKnownPanels KnownWithChat() {
    LayoutKnownPanels known = Known();
    known.insert("chat.view", {.Inputs = {{"session", "SessionRef"}},
                               .Outputs = {},
                               .Companion = true});
    known.insert("artifacts.view", {.Inputs = {{"session", "SessionRef"}},
                                    .Outputs = {},
                                    .Companion = true});
    return known;
}

LayoutNode Leaf(const QString& instance, const QString& panel,
                const QMap<QString, LayoutLink>& links = {}) {
    LayoutNode node;
    node.Instance = instance;
    node.Panel = panel;
    node.Links = links;
    return node;
}

LayoutLink From(const QString& from, const QString& output) {
    return {.From = from, .Output = output, .Problem = {}};
}

LayoutNode Split(bool horizontal, std::vector<LayoutNode> children,
                 std::vector<LayoutSize> sizes) {
    LayoutNode node;
    node.Kind = ELayoutNodeKind::Split;
    node.Horizontal = horizontal;
    node.Children = std::move(children);
    node.Sizes = std::move(sizes);
    return node;
}

LayoutNode Tabs(std::vector<LayoutNode> children, int active) {
    LayoutNode node;
    node.Kind = ELayoutNodeKind::Tabs;
    node.Children = std::move(children);
    node.Active = active;
    return node;
}

Layout Tree(LayoutNode root) { return {.Root = std::move(root)}; }

// The leaves of a tree, in document order, as "instance" strings.
QStringList Instances(const LayoutNode& node) {
    if (node.Kind == ELayoutNodeKind::Leaf) {
        return {node.Instance};
    }
    QStringList all;
    for (const LayoutNode& child : node.Children) {
        all.append(Instances(child));
    }
    return all;
}

const LayoutNode& Leaf(const Layout& layout, const QString& instance) {
    const LayoutNode* leaf = FindLeaf(layout.Root, instance);
    if (leaf == nullptr) {
        qFatal("no leaf %s in the tree", qPrintable(instance));
    }
    return *leaf;
}

// The window's own default shape: list and terminal side by side.
Layout ListAndTerminal() {
    return Tree(Split(true,
                      {Leaf("list", "sessions.list"),
                       Leaf("terminal", "terminal.view",
                            {{"session", From("list", "selected")}})},
                      {LayoutSize::Px(320), LayoutSize::Rest()}));
}

// What a stored layout is read as: no problem, and the same tree.
void VerifyReadsBack(const Layout& layout) {
    const LayoutParseResult parsed = ParseLayout(LayoutToJson(layout), Known());
    QVERIFY2(parsed.Problems.isEmpty(), qPrintable(parsed.Problems.join("; ")));
    QCOMPARE(parsed.Tree, layout);
}

}  // namespace

class LayoutEditTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

    // The events `store.changed` of the layout document the window has had
    // since the spy was made: each is one write of roostd.
    static int Writes(const QSignalSpy& spy) {
        int count = 0;
        for (const auto& call : spy) {
            if (call.at(0).toString() == QLatin1String("layout")) {
                ++count;
            }
        }
        return count;
    }

    void Focus(const QString& instance) {
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(instance) != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* slot = SlotByInstance(instance);
        slot->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(slot->hasActiveFocus(), TIMEOUT_MS);
    }

    // Runs the command of the window with the keyboard in `instance`, and
    // checks that roostd wrote the layout once, and that what it keeps is the
    // layout the window shows.
    void RunWritesOnce(const QString& instance, const QString& command,
                       const QJsonValue& args = QJsonValue::Undefined) {
        WritesOnce(instance, [&] { RunLayoutCommand(command, args); });
    }

    template <typename TAction>
    void WritesOnce(const QString& instance, TAction action) {
        Focus(instance);
        WaitForStoreEvents();
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        action();
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        // No second write follows.
        WaitForStoreEvents();
        QCOMPARE(Writes(spy), 1);
        QCOMPARE(StoredLayout(), LayoutToJson(Shell_->CurrentLayout()));
    }

    // "Split with…" of the open panel menu is on and has the two items (right,
    // down) of every panel type of the menu.
    void VerifySplitWithIsFull() {
        QObject* menu = Root()->findChild<QObject*>("panelMenu");
        QObject* submenu = Root()->findChild<QObject*>("menuSplitWith");
        QVERIFY(menu != nullptr && submenu != nullptr);
        QVERIFY(submenu->property("enabled").toBool());
        const int types = static_cast<int>(
            menu->property("panelTypes").toStringList().size());
        QVERIFY(types > 0);
        QTRY_COMPARE_WITH_TIMEOUT(submenu->property("count").toInt(), types * 2,
                                  TIMEOUT_MS);
    }

    // Splits `instance` with the keyboard in it, and checks the one write as
    // RunWritesOnce does.
    void SplitWritesOnce(const QString& instance, bool right,
                         const QString& panel = QString()) {
        WritesOnce(instance, [&] { SplitFocused(right, panel); });
    }

    // Splits `instance` with the keyboard in it, and waits for nothing.
    void SplitLocal(const QString& instance, bool right) {
        Focus(instance);
        SplitFocused(right);
    }

    bool HasProblem(const QString& part) {
        for (const QString& problem : Problems()) {
            if (problem.contains(part)) {
                return true;
            }
        }
        return false;
    }

    static QQuickItem* InItems(QQuickItem* item, const QString& name) {
        if (item->objectName() == name) {
            return item;
        }
        for (QQuickItem* child : item->childItems()) {
            if (QQuickItem* found = InItems(child, name)) {
                return found;
            }
        }
        return nullptr;
    }

    // An item of the window by objectName, also in the content of a dialog,
    // which hangs on the overlay of the window and not on the item tree.
    QQuickItem* Named(const QString& name) {
        if (QQuickItem* found = InItems(Window()->contentItem(), name)) {
            return found;
        }
        return Root()->findChild<QQuickItem*>(name);
    }

    // A popup or a dialog is not an item.
    QObject* Popup(const QString& name) {
        return Root()->findChild<QObject*>(name);
    }

    // The labels a combo box of the link editor offers.
    QStringList Offered(const QString& input) {
        QQuickItem* box = Named("linkInput_" + input);
        QStringList labels;
        if (box == nullptr) {
            return labels;
        }
        const int count = box->property("count").toInt();
        for (int i = 0; i < count; ++i) {
            QString label;
            QMetaObject::invokeMethod(
                box, "textAt", Q_RETURN_ARG(QString, label), Q_ARG(int, i));
            labels.append(label);
        }
        return labels;
    }

    // The user picks the entry of the combo box.
    void Choose(const QString& input, const QString& label) {
        QQuickItem* box = Named("linkInput_" + input);
        QVERIFY(box != nullptr);
        const QStringList offered = Offered(input);
        const int index = static_cast<int>(offered.indexOf(label));
        QVERIFY2(index >= 0, qPrintable(offered.join(", ")));
        QVERIFY(box->setProperty("currentIndex", index));
        QVERIFY(QMetaObject::invokeMethod(box, "activated", Q_ARG(int, index)));
    }

    // The user opens the combo box with the mouse and clicks its entry.
    void ChooseWithTheMouse(const QString& input, int index) {
        QQuickItem* box = Named("linkInput_" + input);
        QVERIFY(box != nullptr);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          CenterOf(box));
        // The choice rebuilds the box: the popup may go away with it.
        QPointer<QObject> popup = box->property("popup").value<QObject*>();
        QVERIFY(!popup.isNull());
        QTRY_VERIFY_WITH_TIMEOUT(popup->property("opened").toBool(),
                                 TIMEOUT_MS);
        QQuickItem* entry = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                auto* list =
                    popup->property("contentItem").value<QQuickItem*>();
                if (list == nullptr) {
                    return false;
                }
                QMetaObject::invokeMethod(list, "itemAtIndex",
                                          Q_RETURN_ARG(QQuickItem*, entry),
                                          Q_ARG(int, index));
                return entry != nullptr;
            }(),
            TIMEOUT_MS);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          CenterOf(entry));
        QTRY_VERIFY_WITH_TIMEOUT(
            popup.isNull() || !popup->property("visible").toBool(), TIMEOUT_MS);
    }

    static QPoint CenterOf(QQuickItem* item) {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
            .toPoint();
    }

    // The button of the footer of the link editor with the text.
    QQuickItem* FooterButton(const QString& text) {
        auto* footer =
            Popup("linkEditor")->property("footer").value<QQuickItem*>();
        std::function<QQuickItem*(QQuickItem*)> find =
            [&](QQuickItem* item) -> QQuickItem* {
            if (item == nullptr) {
                return nullptr;
            }
            if (item->property("text").toString() == text &&
                item->metaObject()->indexOfProperty("down") >= 0) {
                return item;
            }
            for (QQuickItem* child : item->childItems()) {
                if (QQuickItem* found = find(child)) {
                    return found;
                }
            }
            return nullptr;
        };
        return find(footer);
    }

    // The run of the command by a caller outside of the window (the handler
    // that `commands.run` of the dispatcher reaches is CommandService::Run, as
    // here) is refused for the open popup: the answer is the error of the
    // handler with the reason.
    void VerifyRefused(const QString& command) {
        QVERIFY2(Api_->Commands().HasLocal(command), qPrintable(command));
        auto answer = Api_->Commands().Run(command);
        QVERIFY2(answer.isFinished(), qPrintable(command));
        const rpc::Result result = answer.result();
        QVERIFY2(!result.has_value(), qPrintable(command));
        QCOMPARE(result.error().Message,
                 QStringLiteral("the handler of %1 threw: Error: a dialog or "
                                "menu is open: close it first")
                     .arg(command));
    }

    // Another window in front: this one is not active and has no item with
    // the keyboard, as when the user is in another application.
    void ActivateAnotherWindow(std::unique_ptr<QWindow>& other) {
        other = std::make_unique<QWindow>();
        other->resize(100, 100);
        other->show();
        QVERIFY(QTest::qWaitForWindowExposed(other.get()));
        other->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(other.get()));
        QTRY_VERIFY_WITH_TIMEOUT(!Window()->isActive(), TIMEOUT_MS);
        QVERIFY(Window()->activeFocusItem() == nullptr);
    }

    // The link editor with the box of the session input in the keyboard.
    void OpenEditorOnTheBox() {
        Focus("terminal");
        Api_->Commands().Run("layout.editLinks");
        QTRY_VERIFY_WITH_TIMEOUT(
            Popup("linkEditor") != nullptr &&
                Popup("linkEditor")->property("visible").toBool(),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Offered("session").size(), 2, TIMEOUT_MS);
        QQuickItem* box = Named("linkInput_session");
        QVERIFY(box != nullptr);
        box->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(box->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "link-editor"));
    }

    // The key that moves the box of the session input to the other entry.
    Qt::Key KeyToTheOtherEntry() {
        return Named("linkInput_session")->property("currentIndex").toInt() == 0
                   ? Qt::Key_Down
                   : Qt::Key_Up;
    }

    // A plugin of the case with two more panel types: `gauge` gives a Level
    // and a SessionRef, `meter` takes a Level. It says it is experimental
    // unless `experimental` is false.
    void WriteProbePlugin(bool experimental = true) {
        const QString dir = Dir_->filePath("plugins/probe");
        QVERIFY(QDir().mkpath(dir));
        const auto write = [&dir](const char* name, const QByteArray& text) {
            QFile file(dir + "/" + name);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write(text) > 0);
        };
        write("plugin.json", QByteArray(R"({
  "id": "probe", "version": "0.1.0", "api": "0",
  "experimental": )") + (experimental ? "true" : "false") +
                                 R"(,
  "contributes": {"panels": [
    {"id": "gauge", "qml": "Gauge.qml", "inputs": {},
     "outputs": {"level": "Level", "picked": "SessionRef"}},
    {"id": "meter", "title": "Level meter", "qml": "Meter.qml",
     "inputs": {"level": "Level"},
     "outputs": {}}]}})");
        write("Gauge.qml", R"(import QtQuick
Item { property var level: 3; property var picked: null })");
        write("Meter.qml", R"(import QtQuick
Item { property var level: null })");
    }

    // A plugin with one panel type whose id is long: its items of "Split
    // with…" are wider than the least width of a menu.
    static constexpr const char* LONG_PANEL =
        "probe-long.a-panel-type-with-a-very-long-name";

    void WriteLongPlugin() {
        const QString dir = Dir_->filePath("plugins/probe-long");
        QVERIFY(QDir().mkpath(dir));
        const auto write = [&dir](const char* name, const QByteArray& text) {
            QFile file(dir + "/" + name);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write(text) > 0);
        };
        write("plugin.json", R"({
  "id": "probe-long", "version": "0.1.0", "api": "0",
  "contributes": {"panels": [
    {"id": "a-panel-type-with-a-very-long-name", "qml": "Long.qml",
     "inputs": {}, "outputs": {}}]}})");
        write("Long.qml", "import QtQuick\nItem {}\n");
    }

    // A plugin whose panel titles are hard for a menu row: markup, two lines,
    // and one that is long.
    static constexpr const char* LONG_TITLE =
        "A panel type whose title is long enough to make the menu wide";

    void WriteTitlesPlugin() {
        const QString dir = Dir_->filePath("plugins/titles");
        QVERIFY(QDir().mkpath(dir));
        QFile file(dir + "/plugin.json");
        QVERIFY(file.open(QIODevice::WriteOnly));
        const auto panel = [](const char* id, const QString& title) {
            return QJsonObject{{"id", id},
                               {"title", title},
                               {"qml", "P.qml"},
                               {"inputs", QJsonObject{}},
                               {"outputs", QJsonObject{}}};
        };
        QJsonArray panels;
        panels.append(panel("markup", "<b>x</b>"));
        panels.append(panel("lines", "Two\nlines"));
        panels.append(panel("long", LONG_TITLE));
        const QByteArray manifest =
            QJsonDocument(
                QJsonObject{{"id", "titles"},
                            {"version", "0.1.0"},
                            {"api", "0"},
                            {"contributes", QJsonObject{{"panels", panels}}}})
                .toJson();
        QVERIFY(file.write(manifest) > 0);
        file.close();
        QFile qml(dir + "/P.qml");
        QVERIFY(qml.open(QIODevice::WriteOnly));
        QVERIFY(qml.write("import QtQuick\nItem {}\n") > 0);
    }

private slots:
    void init() {
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }

    void cleanup() {
        Teardown();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
    }

    // ---- the pure edits ---------------------------------------------------

    // "Split with… Shell": the state of the new leaf is what the split was
    // given, and it is written and read back.
    void SplitKeepsTheStateOfTheNewLeaf() {
        const QJsonObject state{{"cwd", "/work/here"}};
        const LayoutEdit edit = SplitPanel(ListAndTerminal(), "terminal", true,
                                           "terminal.shell", Known(), state);
        QVERIFY2(edit.Refused.isEmpty(), qPrintable(edit.Refused));
        QCOMPARE(Leaf(edit.Tree, "terminal.shell-2").State, state);
        QVERIFY(Leaf(edit.Tree, "terminal").State.isEmpty());
        VerifyReadsBack(edit.Tree);
        const QJsonObject written = LayoutToJson(edit.Tree);
        QVERIFY(written.value("root")
                    .toObject()
                    .value("children")
                    .toArray()
                    .at(2)
                    .toObject()
                    .value("state")
                    .isObject());
        // A panel of another type takes no state from a split.
        const LayoutEdit other = SplitPanel(ListAndTerminal(), "terminal", true,
                                            "terminal.view", Known(), state);
        QVERIFY2(other.Refused.isEmpty(), qPrintable(other.Refused));
        QVERIFY(Leaf(other.Tree, "terminal-2").State.isEmpty());
        // No state, no key: the leaves of other types stay as they were.
        const LayoutEdit plain =
            SplitPanel(ListAndTerminal(), "terminal", true, {}, Known());
        QVERIFY(!LayoutToJson(plain.Tree)
                     .value("root")
                     .toObject()
                     .value("children")
                     .toArray()
                     .at(2)
                     .toObject()
                     .contains("state"));
        // A state that is not an object is dropped with a line in the problems.
        QJsonObject document = written;
        QJsonObject root = document.value("root").toObject();
        QJsonArray children = root.value("children").toArray();
        QJsonObject shell = children.at(2).toObject();
        shell.insert("state", "/work/here");
        children.replace(2, shell);
        root.insert("children", children);
        document.insert("root", root);
        const LayoutParseResult parsed = ParseLayout(document, Known());
        QVERIFY(Leaf(parsed.Tree, "terminal.shell-2").State.isEmpty());
        QVERIFY(parsed.Problems.join("; ").contains("state"));
    }

    void SplitMakesANewInstanceOfTheTypeWithNoLinks() {
        const LayoutEdit edit =
            SplitPanel(ListAndTerminal(), "terminal", true, {}, Known());
        QVERIFY2(edit.Refused.isEmpty(), qPrintable(edit.Refused));
        QVERIFY(edit.Changed);
        // The new half is after the source, in the same split; the list keeps
        // its width and both halves share the rest.
        QCOMPARE(Instances(edit.Tree.Root),
                 (QStringList{"list", "terminal", "terminal-2"}));
        QCOMPARE(edit.Tree.Root.Sizes,
                 (std::vector{LayoutSize::Px(320), LayoutSize::Rest(),
                              LayoutSize::Rest()}));
        const LayoutNode& added = Leaf(edit.Tree, "terminal-2");
        QCOMPARE(added.Panel, QString("terminal.view"));
        // The new half is not fed: a copy of the links of the source would
        // take its session. The source keeps its links.
        QVERIFY(added.Links.isEmpty());
        // The source is what it was, and the focus stays on it.
        QCOMPARE(Leaf(edit.Tree, "terminal"),
                 Leaf(ListAndTerminal(), "terminal"));
        QCOMPARE(edit.Focus, QString("terminal"));
        VerifyReadsBack(edit.Tree);
    }

    void SplitAcrossTheDirectionOfTheParentWrapsTheSource() {
        const LayoutEdit edit =
            SplitPanel(ListAndTerminal(), "terminal", false, {}, Known());
        QVERIFY(edit.Refused.isEmpty());
        QCOMPARE(edit.Tree.Root.Children.size(), size_t{2});
        const LayoutNode& wrapped = edit.Tree.Root.Children[1];
        QCOMPARE(wrapped.Kind, ELayoutNodeKind::Split);
        QVERIFY(!wrapped.Horizontal);
        QCOMPARE(Instances(wrapped), (QStringList{"terminal", "terminal-2"}));
        QCOMPARE(wrapped.Sizes,
                 (std::vector{LayoutSize::Rest(), LayoutSize::Rest()}));
        // The place of the source in its parent is unchanged.
        QCOMPARE(edit.Tree.Root.Sizes, ListAndTerminal().Root.Sizes);
        VerifyReadsBack(edit.Tree);
    }

    void SplitOfTheOnlyPanelAndOfATabMakesASplitThere() {
        const LayoutEdit alone = SplitPanel(Tree(Leaf("list", "sessions.list")),
                                            "list", false, {}, Known());
        QVERIFY(alone.Refused.isEmpty());
        QCOMPARE(alone.Tree.Root.Kind, ELayoutNodeKind::Split);
        QVERIFY(!alone.Tree.Root.Horizontal);
        QCOMPARE(Instances(alone.Tree.Root), (QStringList{"list", "list-2"}));

        const Layout stack = Tree(Tabs(
            {Leaf("list", "sessions.list"), Leaf("gauge", "probe.gauge")}, 1));
        const LayoutEdit inTab = SplitPanel(stack, "gauge", true, {}, Known());
        QVERIFY(inTab.Refused.isEmpty());
        QCOMPARE(inTab.Tree.Root.Kind, ELayoutNodeKind::Tabs);
        QCOMPARE(inTab.Tree.Root.Active, 1);
        QCOMPARE(inTab.Tree.Root.Children[1].Kind, ELayoutNodeKind::Split);
        QCOMPARE(Instances(inTab.Tree.Root.Children[1]),
                 (QStringList{"gauge", "gauge-2"}));
    }

    void SplitWithAnotherTypeIsFedLikeTheSource() {
        const Layout before = Tree(Split(
            true,
            {Leaf("list", "sessions.list"), Leaf("gauge", "probe.gauge"),
             Leaf("terminal", "terminal.view",
                  {{"session", From("list", "selected")}})},
            {LayoutSize::Rest(), LayoutSize::Rest(), LayoutSize::Rest()}));
        // A mixer takes `session` as the terminal does and is fed like it.
        const LayoutEdit mixer =
            SplitPanel(before, "terminal", true, "probe.mixer", Known());
        QVERIFY2(mixer.Refused.isEmpty(), qPrintable(mixer.Refused));
        QCOMPARE(Leaf(mixer.Tree, "probe.mixer-2").Panel,
                 QString("probe.mixer"));
        QCOMPARE(
            Leaf(mixer.Tree, "probe.mixer-2").Links,
            (QMap<QString, LayoutLink>{{"session", From("list", "selected")}}));
        QCOMPARE(Leaf(mixer.Tree, "terminal"), Leaf(before, "terminal"));
        // An unknown type is refused and the tree is as it was.
        const LayoutEdit unknown =
            SplitPanel(before, "terminal", true, "no.such", Known());
        QVERIFY(!unknown.Refused.isEmpty());
        QVERIFY(!unknown.Changed);
        QCOMPARE(unknown.Tree, before);
    }

    // ---- the chat beside the terminal ---------------------------------------

    // "Split with… Chat" feeds the chat as the source is fed: by its link, or
    // by the source itself when that is a list.
    void ASplitWithAChatFeedsItLikeTheSource() {
        const LayoutEdit ofTerminal = SplitPanel(
            ListAndTerminal(), "terminal", true, "chat.view", KnownWithChat());
        QVERIFY2(ofTerminal.Refused.isEmpty(), qPrintable(ofTerminal.Refused));
        QCOMPARE(
            Leaf(ofTerminal.Tree, "chat.view-2").Links,
            (QMap<QString, LayoutLink>{{"session", From("list", "selected")}}));
        // The source is a list: the chat takes its `selected`.
        const LayoutEdit ofList = SplitPanel(ListAndTerminal(), "list", true,
                                             "chat.view", KnownWithChat());
        QVERIFY2(ofList.Refused.isEmpty(), qPrintable(ofList.Refused));
        QCOMPARE(
            Leaf(ofList.Tree, "chat.view-2").Links,
            (QMap<QString, LayoutLink>{{"session", From("list", "selected")}}));
        // A source with no session to give leaves the chat unfed.
        const LayoutEdit ofGauge =
            SplitPanel(Tree(Leaf("gauge", "probe.meter")), "gauge", true,
                       "chat.view", KnownWithChat());
        QVERIFY(Leaf(ofGauge.Tree, "chat.view-2").Links.isEmpty());
    }

    void OpenChatSplitsAChatOffTheTerminalAndFeedsItLikeTheTerminal() {
        const LayoutEdit edit =
            OpenChat(ListAndTerminal(), "terminal", KnownWithChat());
        QVERIFY2(edit.Refused.isEmpty(), qPrintable(edit.Refused));
        QCOMPARE(Instances(edit.Tree.Root),
                 (QStringList{"list", "terminal", "chat.view-2"}));
        QCOMPARE(Leaf(edit.Tree, "chat.view-2").Links,
                 Leaf(edit.Tree, "terminal").Links);
        QCOMPARE(edit.Focus, QString("chat.view-2"));
        QVERIFY(edit.Changed);
    }

    // A terminal split off a chat (or any panel with the session) follows the
    // feed of the source; a terminal split off a terminal does not (below).
    void ASplitWithATerminalFeedsItLikeTheSource() {
        const Layout withChat =
            Tree(Split(true,
                       {Leaf("list", "sessions.list"),
                        Leaf("chat.view", "chat.view",
                             {{"session", From("list", "selected")}})},
                       {LayoutSize::Px(320), LayoutSize::Rest()}));
        const LayoutEdit ofChat = SplitPanel(withChat, "chat.view", true,
                                             "terminal.view", KnownWithChat());
        QVERIFY2(ofChat.Refused.isEmpty(), qPrintable(ofChat.Refused));
        QCOMPARE(
            Leaf(ofChat.Tree, "terminal.view-2").Links,
            (QMap<QString, LayoutLink>{{"session", From("list", "selected")}}));
        // The source is a list: the terminal takes its `selected`.
        const LayoutEdit ofList = SplitPanel(ListAndTerminal(), "list", true,
                                             "terminal.view", Known());
        QCOMPARE(
            Leaf(ofList.Tree, "terminal.view-2").Links,
            (QMap<QString, LayoutLink>{{"session", From("list", "selected")}}));
    }

    // Any companion panel is fed like the source, not the chat alone.
    void ASplitWithArtifactsFeedsThemLikeTheSource() {
        const LayoutEdit edit = SplitPanel(ListAndTerminal(), "terminal", true,
                                           "artifacts.view", KnownWithChat());
        QVERIFY2(edit.Refused.isEmpty(), qPrintable(edit.Refused));
        QCOMPARE(
            Leaf(edit.Tree, "artifacts.view-2").Links,
            (QMap<QString, LayoutLink>{{"session", From("list", "selected")}}));
    }

    // The chat goes beside the terminal, not beside another companion that
    // the list feeds before it.
    void OpenChatSkipsACompanionThatTheListFeeds() {
        const Layout layout = Tree(Split(
            true,
            {Leaf("list", "sessions.list"),
             Leaf("artifacts", "artifacts.view",
                  {{"session", From("list", "selected")}}),
             Leaf("terminal", "terminal.view",
                  {{"session", From("list", "selected")}})},
            {LayoutSize::Rest(), LayoutSize::Rest(), LayoutSize::Rest()}));
        const LayoutEdit edit = OpenChat(layout, "list", KnownWithChat());
        QVERIFY2(edit.Refused.isEmpty(), qPrintable(edit.Refused));
        QCOMPARE(Instances(edit.Tree.Root),
                 (QStringList{"list", "artifacts", "terminal", "chat.view-2"}));
    }

    void OpenChatIsRefusedWithNoChatPanelOrNoSession() {
        const LayoutEdit noChat =
            OpenChat(ListAndTerminal(), "terminal", Known());
        QVERIFY(noChat.Refused.contains("chat.view"));
        QVERIFY(!noChat.Changed);
        QCOMPARE(noChat.Tree, ListAndTerminal());
        const Layout noSession = Tree(Split(
            true, {Leaf("list", "sessions.list"), Leaf("gauge", "probe.gauge")},
            {LayoutSize::Px(320), LayoutSize::Rest()}));
        const LayoutEdit none = OpenChat(noSession, "list", KnownWithChat());
        QVERIFY(none.Refused.contains("no panel shows a session"));
        QVERIFY(!none.Changed);
        QCOMPARE(none.Tree, noSession);
    }

    // The keyboard is in a list: the chat goes beside the terminal that this
    // very list feeds, not beside the first panel with a session.
    void OpenChatFromAListGoesBesideThePanelThatListFeeds() {
        const Layout two =
            Tree(Split(true,
                       {Leaf("list", "sessions.list"),
                        Leaf("terminal", "terminal.view",
                             {{"session", From("list", "selected")}}),
                        Leaf("list-2", "sessions.list"),
                        Leaf("terminal-2", "terminal.view",
                             {{"session", From("list-2", "selected")}})},
                       {LayoutSize::Rest(), LayoutSize::Rest(),
                        LayoutSize::Rest(), LayoutSize::Rest()}));
        const LayoutEdit edit = OpenChat(two, "list-2", KnownWithChat());
        QVERIFY2(edit.Refused.isEmpty(), qPrintable(edit.Refused));
        QCOMPARE(Instances(edit.Tree.Root),
                 (QStringList{"list", "terminal", "list-2", "terminal-2",
                              "chat.view-2"}));
        QCOMPARE(Leaf(edit.Tree, "chat.view-2").Links,
                 (QMap<QString, LayoutLink>{
                     {"session", From("list-2", "selected")}}));
        QCOMPARE(edit.Focus, QString("chat.view-2"));
    }

    // The chat of that session lies on a tab that is not shown: it comes up
    // and takes the keyboard, the layout changes by the tab only.
    void OpenChatShowsAChatThatLiesOnAHiddenTab() {
        const Layout stacked =
            Tree(Split(true,
                       {Leaf("list", "sessions.list"),
                        Tabs({Leaf("terminal", "terminal.view",
                                   {{"session", From("list", "selected")}}),
                              Leaf("chat.view", "chat.view",
                                   {{"session", From("list", "selected")}})},
                             0)},
                       {LayoutSize::Px(320), LayoutSize::Rest()}));
        const LayoutEdit edit = OpenChat(stacked, "terminal", KnownWithChat());
        QVERIFY2(edit.Refused.isEmpty(), qPrintable(edit.Refused));
        QVERIFY(edit.Changed);
        QCOMPARE(edit.Tree.Root.Children[1].Active, 1);
        QCOMPARE(Instances(edit.Tree.Root), Instances(stacked.Root));
        QCOMPARE(edit.Focus, QString("chat.view"));
        // Shown already: nothing changes, the keyboard still goes to it.
        const LayoutEdit again =
            OpenChat(edit.Tree, "terminal", KnownWithChat());
        QVERIFY(!again.Changed);
        QCOMPARE(again.Focus, QString("chat.view"));
    }

    void SplitOfAPlaceholderLeafDoesNothingWithoutAType() {
        const Layout before = Tree(Split(
            true, {Leaf("list", "sessions.list"), Leaf("stub", QString())},
            {LayoutSize::Rest(), LayoutSize::Rest()}));
        const LayoutEdit edit = SplitPanel(before, "stub", true, {}, Known());
        QVERIFY(edit.Refused.contains("no panel type"));
        QVERIFY(!edit.Changed);
        QCOMPARE(edit.Tree, before);
        // The type the user chose is the one to split with.
        const LayoutEdit chosen =
            SplitPanel(before, "stub", true, "sessions.list", Known());
        QVERIFY2(chosen.Refused.isEmpty(), qPrintable(chosen.Refused));
        QCOMPARE(Leaf(chosen.Tree, "sessions.list-2").Panel,
                 QString("sessions.list"));
    }

    void SplitGivesAnIdNoLeafHas() {
        const Layout layout = Tree(Split(
            true,
            {Leaf("terminal", "terminal.view"),
             Leaf("terminal-2", "terminal.view"),
             Leaf("terminal-3", "terminal.view")},
            {LayoutSize::Rest(), LayoutSize::Rest(), LayoutSize::Rest()}));
        const LayoutEdit edit =
            SplitPanel(layout, "terminal", true, {}, Known());
        QCOMPARE(Instances(edit.Tree.Root),
                 (QStringList{"terminal", "terminal-4", "terminal-2",
                              "terminal-3"}));
        QVERIFY(
            !SplitPanel(layout, "nobody", true, {}, Known()).Refused.isEmpty());
    }

    void IntoTabsMergesWithTheNextSiblingOrThePreviousOne() {
        const Layout layout = ListAndTerminal();
        const LayoutEdit first = MoveIntoTabs(layout, "list");
        QVERIFY2(first.Refused.isEmpty(), qPrintable(first.Refused));
        // The split had two children: the stack is the whole layout, the
        // moved panel is the shown one.
        QCOMPARE(first.Tree.Root.Kind, ELayoutNodeKind::Tabs);
        QCOMPARE(Instances(first.Tree.Root), (QStringList{"list", "terminal"}));
        QCOMPARE(first.Tree.Root.Active, 0);
        QCOMPARE(first.Focus, QString("list"));
        // The last panel goes with the previous one.
        const LayoutEdit last = MoveIntoTabs(layout, "terminal");
        QCOMPARE(last.Tree.Root.Kind, ELayoutNodeKind::Tabs);
        QCOMPARE(Instances(last.Tree.Root), (QStringList{"list", "terminal"}));
        QCOMPARE(last.Tree.Root.Active, 1);
        // The links are untouched.
        QCOMPARE(Leaf(last.Tree, "terminal").Links,
                 Leaf(layout, "terminal").Links);
        VerifyReadsBack(first.Tree);
        VerifyReadsBack(last.Tree);
    }

    void IntoTabsInAWiderSplitKeepsTheOthersAndJoinsAStack() {
        const Layout layout = Tree(Split(
            true,
            {Leaf("a", "sessions.list"), Leaf("b", "terminal.view"),
             Leaf("c", "terminal.view")},
            {LayoutSize::Px(300), LayoutSize::Px(200), LayoutSize::Rest()}));
        const LayoutEdit ab = MoveIntoTabs(layout, "a");
        QCOMPARE(ab.Tree.Root.Kind, ELayoutNodeKind::Split);
        QCOMPARE(ab.Tree.Root.Children.size(), size_t{2});
        QCOMPARE(Instances(ab.Tree.Root.Children[0]), (QStringList{"a", "b"}));
        QCOMPARE(ab.Tree.Root.Children[0].Active, 0);
        // The stack is as wide as the wider of the two.
        QCOMPARE(ab.Tree.Root.Sizes,
                 (std::vector{LayoutSize::Px(300), LayoutSize::Rest()}));
        // `c` next to the stack joins it, after its tabs, and is shown.
        const LayoutEdit join = MoveIntoTabs(ab.Tree, "c");
        QCOMPARE(join.Tree.Root.Kind, ELayoutNodeKind::Tabs);
        QCOMPARE(Instances(join.Tree.Root), (QStringList{"a", "b", "c"}));
        QCOMPARE(join.Tree.Root.Active, 2);
        // A stack that is the next sibling takes the panel first.
        const LayoutEdit before = MoveIntoTabs(
            Tree(Split(
                true,
                {Leaf("x", "terminal.view"),
                 Tabs({Leaf("y", "terminal.view"), Leaf("z", "terminal.view")},
                      1)},
                {LayoutSize::Rest(), LayoutSize::Rest()})),
            "x");
        QCOMPARE(Instances(before.Tree.Root), (QStringList{"x", "y", "z"}));
        QCOMPARE(before.Tree.Root.Active, 0);
    }

    void IntoTabsIsRefusedWithNothingToMergeWith() {
        const Layout alone = Tree(Leaf("list", "sessions.list"));
        const LayoutEdit one = MoveIntoTabs(alone, "list");
        QVERIFY(!one.Refused.isEmpty());
        QVERIFY(!one.Changed);
        QCOMPARE(one.Tree, alone);

        const Layout stack = Tree(
            Tabs({Leaf("a", "sessions.list"), Leaf("b", "terminal.view")}, 0));
        const LayoutEdit inStack = MoveIntoTabs(stack, "a");
        QVERIFY(inStack.Refused.contains("in tabs already"));
        QCOMPARE(inStack.Tree, stack);
    }

    void OutOfTabsPutsThePanelBackAsASiblingOfTheStack() {
        const Layout layout = Tree(
            Split(true,
                  {Leaf("list", "sessions.list"),
                   Tabs({Leaf("a", "terminal.view"), Leaf("b", "terminal.view"),
                         Leaf("c", "terminal.view")},
                        1)},
                  {LayoutSize::Px(320), LayoutSize::Rest()}));
        const LayoutEdit edit = MoveOutOfTabs(layout, "b");
        QVERIFY2(edit.Refused.isEmpty(), qPrintable(edit.Refused));
        QCOMPARE(edit.Tree.Root.Children.size(), size_t{3});
        QCOMPARE(Instances(edit.Tree.Root.Children[1]),
                 (QStringList{"a", "c"}));
        QCOMPARE(edit.Tree.Root.Children[2].Instance, QString("b"));
        QCOMPARE(edit.Tree.Root.Sizes,
                 (std::vector{LayoutSize::Px(320), LayoutSize::Rest(),
                              LayoutSize::Rest()}));
        // The tab that was shown is gone: the one after it is shown.
        QCOMPARE(edit.Tree.Root.Children[1].Active, 1);
        QCOMPARE(edit.Focus, QString("b"));
        VerifyReadsBack(edit.Tree);

        // A stack of two is no stack once one is out; the first tab goes
        // before the stack, the second after it.
        const Layout stack = Tree(
            Tabs({Leaf("a", "sessions.list"), Leaf("b", "terminal.view")}, 0));
        const LayoutEdit two = MoveOutOfTabs(stack, "a");
        QCOMPARE(two.Tree.Root.Kind, ELayoutNodeKind::Split);
        QCOMPARE(Instances(two.Tree.Root), (QStringList{"a", "b"}));
        QCOMPARE(two.Tree.Root.Children[0].Kind, ELayoutNodeKind::Leaf);
        QCOMPARE(two.Tree.Root.Children[1].Kind, ELayoutNodeKind::Leaf);
        VerifyReadsBack(two.Tree);
        QCOMPARE(Instances(MoveOutOfTabs(stack, "b").Tree.Root),
                 (QStringList{"a", "b"}));

        // The first tab of a stack in a split goes before the stack.
        const LayoutEdit first = MoveOutOfTabs(layout, "a");
        QCOMPARE(first.Tree.Root.Children[0].Instance, QString("list"));
        QCOMPARE(first.Tree.Root.Children[1].Instance, QString("a"));
        QCOMPARE(Instances(first.Tree.Root.Children[2]),
                 (QStringList{"b", "c"}));
    }

    void OutOfTabsIsRefusedOutsideTabs() {
        const Layout layout = ListAndTerminal();
        const LayoutEdit edit = MoveOutOfTabs(layout, "list");
        QVERIFY(edit.Refused.contains("not in tabs"));
        QVERIFY(!edit.Changed);
        QCOMPARE(edit.Tree, layout);
        QVERIFY(!MoveOutOfTabs(Tree(Leaf("a", "sessions.list")), "a")
                     .Refused.isEmpty());
    }

    void IntoTabsThenOutOfTabsGivesTheSplitBack() {
        const Layout layout = Tree(Split(
            true,
            {Leaf("a", "sessions.list"), Leaf("b", "terminal.view"),
             Leaf("c", "terminal.view")},
            {LayoutSize::Rest(), LayoutSize::Rest(), LayoutSize::Rest()}));
        const LayoutEdit in = MoveIntoTabs(layout, "b");
        const LayoutEdit out = MoveOutOfTabs(in.Tree, "b");
        QVERIFY(out.Refused.isEmpty());
        // `b` went into tabs with `c` as the first tab; out, it is before the
        // stack, which is `c` alone and so no stack.
        QCOMPARE(Instances(out.Tree.Root), (QStringList{"a", "b", "c"}));
        QCOMPARE(out.Tree.Root.Kind, ELayoutNodeKind::Split);
        QCOMPARE(out.Tree.Root.Children.size(), size_t{3});

        // The default layout: the list and the terminal keep their places
        // whichever of them goes into tabs and out again.
        for (const QString& instance : QStringList{"list", "terminal"}) {
            const LayoutEdit into = MoveIntoTabs(ListAndTerminal(), instance);
            const LayoutEdit back = MoveOutOfTabs(into.Tree, instance);
            QVERIFY2(back.Refused.isEmpty(), qPrintable(back.Refused));
            QCOMPARE(back.Tree.Root.Kind, ELayoutNodeKind::Split);
            QCOMPARE(Instances(back.Tree.Root),
                     (QStringList{"list", "terminal"}));
        }
    }

    void CloseRemovesThePanelItsLinksAndTheSingleChildSplit() {
        const Layout layout =
            Tree(Split(true,
                       {Leaf("list", "sessions.list"),
                        Split(false,
                              {Leaf("t1", "terminal.view",
                                    {{"session", From("list", "selected")}}),
                               Leaf("t2", "terminal.view",
                                    {{"session", From("list", "selected")}})},
                              {LayoutSize::Rest(), LayoutSize::Rest()})},
                       {LayoutSize::Px(320), LayoutSize::Rest()}));
        const LayoutEdit edit = ClosePanel(layout, "t1");
        QVERIFY2(edit.Refused.isEmpty(), qPrintable(edit.Refused));
        // The inner split has one child left: it is that child.
        QCOMPARE(edit.Tree.Root.Children.size(), size_t{2});
        QCOMPARE(edit.Tree.Root.Children[1].Kind, ELayoutNodeKind::Leaf);
        QCOMPARE(edit.Tree.Root.Children[1].Instance, QString("t2"));
        QCOMPARE(edit.Focus, QString("t2"));
        VerifyReadsBack(edit.Tree);

        // The list goes: the links that came from it go, the terminal that
        // was its neighbour takes the keyboard.
        const LayoutEdit list = ClosePanel(edit.Tree, "list");
        QCOMPARE(list.Tree.Root.Kind, ELayoutNodeKind::Leaf);
        QCOMPARE(list.Tree.Root.Instance, QString("t2"));
        QVERIFY(list.Tree.Root.Links.isEmpty());
        QCOMPARE(list.Focus, QString("t2"));
    }

    void CloseKeepsAChildThatTakesTheRest() {
        const Layout layout = Tree(Split(
            true,
            {Leaf("a", "sessions.list"), Leaf("b", "terminal.view"),
             Leaf("c", "terminal.view")},
            {LayoutSize::Px(200), LayoutSize::Px(300), LayoutSize::Rest()}));
        const LayoutEdit edit = ClosePanel(layout, "c");
        QCOMPARE(Instances(edit.Tree.Root), (QStringList{"a", "b"}));
        QCOMPARE(edit.Tree.Root.Sizes,
                 (std::vector{LayoutSize::Px(200), LayoutSize::Rest()}));
        // Sizes of a split that still has one are not touched.
        const LayoutEdit first = ClosePanel(layout, "a");
        QCOMPARE(first.Tree.Root.Sizes,
                 (std::vector{LayoutSize::Px(300), LayoutSize::Rest()}));
    }

    void CloseInATabStackShowsTheNextTab() {
        const Layout layout = Tree(
            Split(true,
                  {Leaf("list", "sessions.list"),
                   Tabs({Leaf("a", "terminal.view"), Leaf("b", "terminal.view"),
                         Leaf("c", "terminal.view")},
                        1)},
                  {LayoutSize::Px(320), LayoutSize::Rest()}));
        const LayoutEdit edit = ClosePanel(layout, "b");
        QCOMPARE(Instances(edit.Tree.Root.Children[1]),
                 (QStringList{"a", "c"}));
        QCOMPARE(edit.Tree.Root.Children[1].Active, 1);
        QCOMPARE(edit.Focus, QString("c"));
        // Closing a tab before the shown one keeps the shown one shown.
        const LayoutEdit before = ClosePanel(
            Tree(Tabs({Leaf("a", "terminal.view"), Leaf("b", "terminal.view"),
                       Leaf("c", "terminal.view")},
                      2)),
            "a");
        QCOMPARE(before.Tree.Root.Active, 1);
        QCOMPARE(before.Tree.Root
                     .Children[static_cast<size_t>(before.Tree.Root.Active)]
                     .Instance,
                 QString("c"));
    }

    void CloseGivesTheKeyboardToTheNeighbourBeforeIt() {
        const Layout layout = Tree(Split(
            true,
            {Leaf("a", "sessions.list"), Leaf("b", "terminal.view"),
             Leaf("c", "terminal.view")},
            {LayoutSize::Px(200), LayoutSize::Px(200), LayoutSize::Rest()}));
        QCOMPARE(ClosePanel(layout, "b").Focus, QString("a"));
        QCOMPARE(ClosePanel(layout, "c").Focus, QString("b"));
        // The first has none before it: the one after it.
        QCOMPARE(ClosePanel(layout, "a").Focus, QString("b"));
    }

    void CloseOfATabThatIsNotShownGivesTheKeyboardToTheShownOne() {
        const auto stack = [](int active) {
            return Tree(Split(
                true,
                {Leaf("list", "sessions.list"),
                 Tabs({Leaf("a", "terminal.view"), Leaf("b", "terminal.view"),
                       Leaf("c", "terminal.view")},
                      active)},
                {LayoutSize::Px(320), LayoutSize::Rest()}));
        };
        // `a` is shown; `c`, the last, goes: the neighbour by index is `b`,
        // which is a hidden page.
        const LayoutEdit last = ClosePanel(stack(0), "c");
        QCOMPARE(last.Focus, QString("a"));
        QCOMPARE(last.Tree.Root.Children[1].Active, 0);
        // `c` is shown and `a` goes: `c` stays the shown one.
        const LayoutEdit first = ClosePanel(stack(2), "a");
        QCOMPARE(first.Focus, QString("c"));
        // `b` is shown and `a` goes.
        QCOMPARE(ClosePanel(stack(1), "a").Focus, QString("b"));
        // A stack that has one tab left is that tab.
        const LayoutEdit pair = ClosePanel(
            Tree(Split(
                true,
                {Leaf("list", "sessions.list"),
                 Tabs({Leaf("a", "terminal.view"), Leaf("b", "terminal.view")},
                      0)},
                {LayoutSize::Px(320), LayoutSize::Rest()})),
            "b");
        QCOMPARE(pair.Focus, QString("a"));
    }

    void TheShownTabStaysShownWhenAnotherTabLeavesTheStack() {
        // Four tabs, `c` shown: the index of `c` drops by one with `a` gone,
        // and a clamp to the last tab would not save it.
        const auto stack = [] {
            return Tree(Split(
                true,
                {Leaf("list", "sessions.list"),
                 Tabs({Leaf("a", "terminal.view"), Leaf("b", "terminal.view"),
                       Leaf("c", "terminal.view"), Leaf("d", "terminal.view")},
                      2)},
                {LayoutSize::Px(320), LayoutSize::Rest()}));
        };
        const LayoutEdit out = MoveOutOfTabs(stack(), "a");
        QVERIFY2(out.Refused.isEmpty(), qPrintable(out.Refused));
        // `a` was the first tab: it is before the stack.
        QCOMPARE(out.Tree.Root.Children[1].Instance, QString("a"));
        const LayoutNode& left = out.Tree.Root.Children[2];
        QCOMPARE(Instances(left), (QStringList{"b", "c", "d"}));
        QCOMPARE(left.Active, 1);
        QCOMPARE(left.Children[static_cast<size_t>(left.Active)].Instance,
                 QString("c"));

        const LayoutEdit closed = ClosePanel(stack(), "a");
        const LayoutNode& rest = closed.Tree.Root.Children[1];
        QCOMPARE(Instances(rest), (QStringList{"b", "c", "d"}));
        QCOMPARE(rest.Active, 1);
        QCOMPARE(rest.Children[static_cast<size_t>(rest.Active)].Instance,
                 QString("c"));
    }

    void TheLastPanelCannotBeClosed() {
        const Layout alone = Tree(Leaf("list", "sessions.list"));
        const LayoutEdit edit = ClosePanel(alone, "list");
        QVERIFY(edit.Refused.contains("last panel"));
        QVERIFY(!edit.Changed);
        QCOMPARE(edit.Tree, alone);
        QVERIFY(!ClosePanel(ListAndTerminal(), "nobody").Refused.isEmpty());
    }

    void ALinkIsSetOnlyBetweenPortsOfTheSameType() {
        const Layout layout = Tree(Split(
            true,
            {Leaf("list", "sessions.list"), Leaf("gauge", "probe.gauge"),
             Leaf("meter", "probe.meter"), Leaf("terminal", "terminal.view")},
            {LayoutSize::Rest(), LayoutSize::Rest(), LayoutSize::Rest(),
             LayoutSize::Rest()}));
        const LayoutEdit level =
            SetLink(layout, "meter", "level", "gauge", "level", Known());
        QVERIFY2(level.Refused.isEmpty(), qPrintable(level.Refused));
        QVERIFY(level.Changed);
        QCOMPARE(Leaf(level.Tree, "meter").Links.value("level"),
                 From("gauge", "level"));
        // Another type, no such port, a panel that is not there, itself.
        for (const LayoutEdit& refused : {
                 SetLink(layout, "meter", "level", "gauge", "picked", Known()),
                 SetLink(layout, "terminal", "session", "gauge", "level",
                         Known()),
                 SetLink(layout, "terminal", "nothing", "list", "selected",
                         Known()),
                 SetLink(layout, "terminal", "session", "list", "nothing",
                         Known()),
                 SetLink(layout, "terminal", "session", "nobody", "selected",
                         Known()),
                 SetLink(layout, "gauge", "level", "gauge", "level", Known()),
             }) {
            QVERIFY(!refused.Refused.isEmpty());
            QVERIFY(!refused.Changed);
            QCOMPARE(refused.Tree, layout);
        }
        // The same link again is no change.
        const LayoutEdit again =
            SetLink(level.Tree, "meter", "level", "gauge", "level", Known());
        QVERIFY(again.Refused.isEmpty());
        QVERIFY(!again.Changed);
        // Taking it away.
        const LayoutEdit removed = RemoveLink(level.Tree, "meter", "level");
        QVERIFY(removed.Changed);
        QVERIFY(Leaf(removed.Tree, "meter").Links.isEmpty());
        QCOMPARE(removed.Tree, layout);
        VerifyReadsBack(level.Tree);
    }

    void ALinkThatMakesARingIsRefused() {
        // The mixer feeds the terminal; feeding the mixer from the terminal
        // is impossible (the terminal has no output), so use two mixers.
        const Layout layout = Tree(Split(
            true,
            {Leaf("m1", "probe.mixer"),
             Leaf("m2", "probe.mixer", {{"session", From("m1", "mixed")}})},
            {LayoutSize::Rest(), LayoutSize::Rest()}));
        const LayoutEdit ring =
            SetLink(layout, "m1", "session", "m2", "mixed", Known());
        QVERIFY(ring.Refused.contains("ring"));
        QCOMPARE(ring.Tree, layout);
        // The editor does not offer it.
        const auto choices = LinkChoices(layout, "m1", Known());
        for (const LayoutInputChoices& input : choices) {
            QVERIFY(input.Choices.empty());
        }
    }

    void TheChoicesOfAnInputAreTheOutputsOfItsType() {
        const Layout layout = Tree(
            Split(true,
                  {Leaf("list", "sessions.list"), Leaf("gauge", "probe.gauge"),
                   Leaf("meter", "probe.meter"),
                   Leaf("terminal", "terminal.view",
                        {{"session", From("list", "selected")}})},
                  {LayoutSize::Rest(), LayoutSize::Rest(), LayoutSize::Rest(),
                   LayoutSize::Rest()}));
        const auto terminal = LinkChoices(layout, "terminal", Known());
        QCOMPARE(terminal.size(), size_t{1});
        QCOMPARE(terminal[0].Input, QString("session"));
        QCOMPARE(terminal[0].Type, QString("SessionRef"));
        QCOMPARE(terminal[0].Current.value().From, QString("list"));
        // `gauge.level` is a Level: not an offer for a SessionRef.
        QCOMPARE(terminal[0].Choices,
                 (std::vector<LayoutLinkChoice>{{"list", "selected"},
                                                {"gauge", "picked"}}));
        const auto meter = LinkChoices(layout, "meter", Known());
        QCOMPARE(meter.size(), size_t{1});
        QVERIFY(!meter[0].Current.has_value());
        QCOMPARE(meter[0].Choices,
                 (std::vector<LayoutLinkChoice>{{"gauge", "level"}}));
        // A list has no input; a leaf that is not there has nothing.
        QVERIFY(LinkChoices(layout, "list", Known()).empty());
        QVERIFY(LinkChoices(layout, "nobody", Known()).empty());
    }

    // ---- the window ---------------------------------------------------------

    void EachCommandWritesTheLayoutOnce() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        const QString id = IdIn("list", 1);
        OpenIdIn("list", "terminal", id);

        SplitWritesOnce("terminal", true);
        Layout now = Shell_->CurrentLayout();
        QCOMPARE(Instances(now.Root),
                 (QStringList{"list", "terminal", "terminal-2"}));
        // The new terminal is a panel of the window, fed by nothing: it
        // does not take the session from the source.
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("terminal-2") != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(PanelByInstance("terminal-2")
                    ->property("session")
                    .toMap()
                    .isEmpty());
        // The source keeps its session and shows it.
        QVERIFY(!TerminalOf("terminal")->superseded());
        QCOMPARE(TerminalOf("terminal")->status(), QString("open"));
        QCOMPARE(
            TerminalOf("terminal")->property("session").toMap().value("id"),
            QVariant(id));
        QCOMPARE(SlotCount(), 3);

        SplitWritesOnce("terminal-2", false);
        now = Shell_->CurrentLayout();
        QCOMPARE(Instances(now.Root),
                 (QStringList{"list", "terminal", "terminal-2", "terminal-3"}));
        QCOMPARE(now.Root.Children[2].Kind, ELayoutNodeKind::Split);

        RunWritesOnce("terminal-3", "layout.intoTabs");
        now = Shell_->CurrentLayout();
        QCOMPARE(now.Root.Children[2].Kind, ELayoutNodeKind::Tabs);
        QCOMPARE(now.Root.Children[2].Active, 1);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal-3")->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(!SlotByInstance("terminal-2")->isVisible());

        RunWritesOnce("terminal-3", "layout.outOfTabs");
        now = Shell_->CurrentLayout();
        QCOMPARE(now.Root.Children[2].Kind, ELayoutNodeKind::Leaf);
        QCOMPARE(Instances(now.Root),
                 (QStringList{"list", "terminal", "terminal-2", "terminal-3"}));
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal-3")->isVisible(),
                                 TIMEOUT_MS);

        RunWritesOnce("terminal-3", "layout.close");
        now = Shell_->CurrentLayout();
        QCOMPARE(Instances(now.Root),
                 (QStringList{"list", "terminal", "terminal-2"}));
        QTRY_COMPARE_WITH_TIMEOUT(SlotCount(), 3, TIMEOUT_MS);
        QVERIFY(PanelByInstance("terminal-3") == nullptr);
        QVERIFY(Problems().isEmpty());
    }

    void TheKeyboardFollowsTheEdit() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        SplitWritesOnce("terminal", true);
        // The source keeps the keyboard through the rebuild of the view.
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        // Closing gives it to the neighbour; the commands act on the panel
        // that had the keyboard last when none has it.
        Focus("terminal-2");
        RunWritesOnce("terminal-2", "layout.close");
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    void ACommandActsOnTheLastFocusedPanelWhenNoneHasTheKeyboard() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        Focus("terminal");
        // The keyboard leaves the panels, as it does for the palette.
        SlotByInstance("terminal")->setFocus(false);
        QTRY_VERIFY_WITH_TIMEOUT(!SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        SplitFocused(false);
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QCOMPARE(Instances(Shell_->CurrentLayout().Root),
                 (QStringList{"list", "terminal", "terminal-2"}));
        QCOMPARE(Shell_->CurrentLayout().Root.Children[1].Kind,
                 ELayoutNodeKind::Split);
    }

    void SplitWithAnotherTypeTakesTheTypeFromTheArguments() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        SplitWritesOnce("terminal", false, "sessions.list");
        const Layout now = Shell_->CurrentLayout();
        QCOMPARE(Leaf(now, "sessions.list-2").Panel, QString("sessions.list"));
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("sessions.list-2") != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(Leaf(now, "sessions.list-2").Links.isEmpty());
    }

    void TheLinkEditorOffersOnlyPortsOfTheTypeOfTheInput() {
        FailOnWarnings();
        WriteProbePlugin();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        QTRY_VERIFY_WITH_TIMEOUT(Loader_->Info("probe.gauge").has_value(),
                                 TIMEOUT_MS);
        Shell_->SetLayout(Tree(
            Split(true,
                  {Leaf("list", "sessions.list"), Leaf("gauge", "probe.gauge"),
                   Leaf("meter", "probe.meter"),
                   Leaf("terminal", "terminal.view",
                        {{"session", From("list", "selected")}})},
                  {LayoutSize::Px(320), LayoutSize::Rest(), LayoutSize::Rest(),
                   LayoutSize::Rest()})));
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("meter") != nullptr &&
                                     PanelByInstance("gauge") != nullptr &&
                                     PanelByInstance("terminal") != nullptr,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredLayout(), LayoutToJson(Shell_->CurrentLayout()), TIMEOUT_MS);
        WaitForStoreEvents();

        // The terminal: SessionRef outputs, and not the Level of the gauge.
        Focus("terminal");
        Api_->Commands().Run("layout.editLinks");
        QTRY_VERIFY_WITH_TIMEOUT(
            Popup("linkEditor") != nullptr &&
                Popup("linkEditor")->property("visible").toBool(),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Offered("session"),
            (QStringList{"none", "list.selected", "gauge.picked"}), TIMEOUT_MS);
        // The current link is the chosen entry.
        QCOMPARE(Named("linkInput_session")->property("currentIndex").toInt(),
                 1);

        // Choose another source: one write, and the panel follows the link.
        {
            QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
            Choose("session", "gauge.picked");
            QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
            WaitForStoreEvents();
            QCOMPARE(Writes(spy), 1);
        }
        QCOMPARE(Leaf(Shell_->CurrentLayout(), "terminal")
                     .Links.value("session")
                     .From,
                 QString("gauge"));
        QCOMPARE(StoredLayout(), LayoutToJson(Shell_->CurrentLayout()));
        QTRY_COMPARE_WITH_TIMEOUT(
            Named("linkInput_session")->property("currentIndex").toInt(), 2,
            TIMEOUT_MS);
        // The gauge's `picked` is null, so the terminal has no session now.
        QTRY_VERIFY_WITH_TIMEOUT(
            PanelByInstance("terminal")->property("session").isNull() ||
                !PanelByInstance("terminal")->property("session").isValid() ||
                PanelByInstance("terminal")
                    ->property("session")
                    .toMap()
                    .isEmpty(),
            TIMEOUT_MS);

        // The meter: a Level, from the gauge only.
        Focus("meter");
        Api_->Commands().Run("layout.editLinks");
        QTRY_COMPARE_WITH_TIMEOUT(
            Offered("level"), (QStringList{"none", "gauge.level"}), TIMEOUT_MS);
        {
            QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
            Choose("level", "gauge.level");
            QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
            WaitForStoreEvents();
            QCOMPARE(Writes(spy), 1);
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            PanelByInstance("meter")->property("level").toInt(), 3, TIMEOUT_MS);
        // "none" takes the link away, again in one write.
        {
            QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
            Choose("level", "none");
            QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
            WaitForStoreEvents();
            QCOMPARE(Writes(spy), 1);
        }
        QVERIFY(Leaf(Shell_->CurrentLayout(), "meter").Links.isEmpty());
        QCOMPARE(StoredLayout(), LayoutToJson(Shell_->CurrentLayout()));
        QVERIFY(Problems().isEmpty());
    }

    // The width of the dialog and the column of the labels are the values of
    // the table of sizes (design.md §18, "Радиусы и размеры").
    void TheLinkEditorTakesTheSizesOfTheTable() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        Focus("terminal");
        Api_->Commands().Run("layout.editLinks");
        QTRY_VERIFY_WITH_TIMEOUT(
            Popup("linkEditor") != nullptr &&
                Popup("linkEditor")->property("visible").toBool(),
            TIMEOUT_MS);
        QCOMPARE(Popup("linkEditor")->property("width").toInt(), 480);
        // The keyboard is on Close, with the ring of the focus.
        QTRY_VERIFY_WITH_TIMEOUT(
            FooterButton("Close") != nullptr &&
                FooterButton("Close")->property("visualFocus").toBool() &&
                Window()->activeFocusItem() == FooterButton("Close"),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Named("linkInputLabel") != nullptr,
                                 TIMEOUT_MS);
        QCOMPARE(Named("linkInputLabel")->width(), 140.0);
    }

    void TheLinkEditorKeepsTheKeyboardAfterAChoice() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        const auto openEditor = [this] {
            Focus("terminal");
            Api_->Commands().Run("layout.editLinks");
            QTRY_VERIFY_WITH_TIMEOUT(
                Popup("linkEditor") != nullptr &&
                    Popup("linkEditor")->property("visible").toBool(),
                TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(Offered("session").size(), 2, TIMEOUT_MS);
        };
        const auto editorIsOpen = [this] {
            return Popup("linkEditor")->property("visible").toBool();
        };

        // Escape, after the link was changed with the mouse: the layout is
        // rebuilt, and the keyboard stays in the dialog.
        openEditor();
        ChooseWithTheMouse("session", 0);
        QTRY_VERIFY_WITH_TIMEOUT(
            Leaf(Shell_->CurrentLayout(), "terminal").Links.isEmpty(),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Named("linkInput_session") != nullptr &&
                Named("linkInput_session")->hasActiveFocus(),
            TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!editorIsOpen(), TIMEOUT_MS);
        // The keyboard is back where it was.
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);

        // The Close button, after the link was changed again.
        openEditor();
        ChooseWithTheMouse("session", 1);
        QTRY_VERIFY_WITH_TIMEOUT(
            !Leaf(Shell_->CurrentLayout(), "terminal").Links.isEmpty(),
            TIMEOUT_MS);
        QQuickItem* button = FooterButton("Close");
        QVERIFY(button != nullptr);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          CenterOf(button));
        QTRY_VERIFY_WITH_TIMEOUT(!editorIsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(Problems().isEmpty());
    }

    // A layout command run under a modal dialog is refused with the reason
    // and writes nothing (the keys are blocked there, a run from outside is
    // not); the dialog's own action still works, and the command works again
    // once the dialog is closed.
    void ALayoutCommandIsRefusedWhileTheLinkEditorIsOpen() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        OpenEditorOnTheBox();
        if (QTest::currentTestFailed()) {
            return;
        }
        const Layout before = Shell_->CurrentLayout();
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        for (const QString command :
             {"layout.rotate", "layout.close", "layout.reset"}) {
            QVERIFY(Api_->Commands().HasLocal(command));
            auto answer = Api_->Commands().Run(command);
            QVERIFY(answer.isFinished());
            const rpc::Result result = answer.result();
            QVERIFY2(!result.has_value(), qPrintable(command));
            QCOMPARE(result.error().Message,
                     QStringLiteral("the handler of %1 threw: Error: a dialog "
                                    "or menu is open: close it first")
                         .arg(command));
        }
        WaitForStoreEvents();
        QCOMPARE(Writes(spy), 0);
        QCOMPARE(Shell_->CurrentLayout(), before);

        // The dialog's own action works after the refused commands.
        ChooseWithTheMouse("session", 0);
        QTRY_VERIFY_WITH_TIMEOUT(
            Leaf(Shell_->CurrentLayout(), "terminal").Links.isEmpty(),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);

        // Closed, the dialog lets the command through.
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(
            !Popup("linkEditor")->property("visible").toBool(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        SplitWritesOnce("terminal", true);
        QCOMPARE(Instances(Shell_->CurrentLayout().Root),
                 (QStringList{"list", "terminal", "terminal-2"}));
    }

    // The window is not active (the user is in another application, the usual
    // case of a run from outside): no item has the keyboard, and the dialog is
    // open all the same. The refusal does not depend on the focus.
    void
    ALayoutCommandIsRefusedWhileTheLinkEditorIsOpenAndTheWindowIsNotActive() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        OpenEditorOnTheBox();
        if (QTest::currentTestFailed()) {
            return;
        }
        std::unique_ptr<QWindow> other;
        ActivateAnotherWindow(other);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Popup("linkEditor")->property("visible").toBool());
        const Layout before = Shell_->CurrentLayout();
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        VerifyRefused("layout.rotate");
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForStoreEvents();
        QCOMPARE(Writes(spy), 0);
        QCOMPARE(Shell_->CurrentLayout(), before);
    }

    // The commands that move the keyboard take it out of the dialog: they are
    // refused too, and the dialog keeps it for the next command.
    void TheLinkEditorKeepsTheKeyboardFromTheLayoutCommands() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        OpenEditorOnTheBox();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* box = Named("linkInput_session");
        QVERIFY(box != nullptr);
        const Layout before = Shell_->CurrentLayout();
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        VerifyRefused("layout.focusNext");
        VerifyRefused("layout.rotate");
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForStoreEvents();
        QVERIFY(box->hasActiveFocus());
        QVERIFY(Popup("linkEditor")->property("visible").toBool());
        QCOMPARE(Writes(spy), 0);
        QCOMPARE(Shell_->CurrentLayout(), before);
    }

    // Choosing a tab by a command writes the layout (the store keeps the
    // chosen tab): refused under a dialog, and it works once the dialog is
    // closed.
    void ATabCommandIsRefusedWhileADialogIsOpen() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        SplitWritesOnce("terminal", true);
        SplitWritesOnce("terminal-2", false);
        RunWritesOnce("terminal-3", "layout.intoTabs");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal-3")->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(!SlotByInstance("terminal-2")->isVisible());
        Focus("terminal-3");
        Api_->Commands().Run("layout.editLinks");
        QTRY_VERIFY_WITH_TIMEOUT(
            Popup("linkEditor") != nullptr &&
                Popup("linkEditor")->property("visible").toBool(),
            TIMEOUT_MS);
        const Layout before = Shell_->CurrentLayout();
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        VerifyRefused("layout.nextTab");
        VerifyRefused("layout.previousTab");
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForStoreEvents();
        QCOMPARE(Writes(spy), 0);
        QCOMPARE(Shell_->CurrentLayout(), before);
        QVERIFY(SlotByInstance("terminal-3")->isVisible());
        QVERIFY(!SlotByInstance("terminal-2")->isVisible());

        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(
            !Popup("linkEditor")->property("visible").toBool(), TIMEOUT_MS);
        RunWritesOnce("terminal-3", "layout.nextTab");
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal-2")->isVisible(),
                                 TIMEOUT_MS);
    }

    // The other commands the check guards: each is refused under the link
    // editor, nothing is written. The commands that edit run while the window
    // is not active (a run from outside); the commands that move the keyboard
    // run in the active window, where the dialog must keep the keyboard.
    void AGuardedCommandIsRefusedWhileTheLinkEditorIsOpen_data() {
        QTest::addColumn<QString>("command");
        QTest::addColumn<bool>("windowIsActive");
        for (const char* command :
             {"layout.swap", "layout.tabLeft", "layout.undo",
              "layout.toggleLists", "layout.editLinks"}) {
            QTest::newRow(command) << QString::fromLatin1(command) << false;
        }
        for (const char* command : {"layout.focusLeft", "layout.focusUp",
                                    "layout.previousTab", "shell.focusList"}) {
            QTest::newRow(command) << QString::fromLatin1(command) << true;
        }
    }

    void AGuardedCommandIsRefusedWhileTheLinkEditorIsOpen() {
        QFETCH(QString, command);
        QFETCH(bool, windowIsActive);
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        OpenEditorOnTheBox();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* box = Named("linkInput_session");
        QVERIFY(box != nullptr);
        std::unique_ptr<QWindow> other;
        if (!windowIsActive) {
            ActivateAnotherWindow(other);
            if (QTest::currentTestFailed()) {
                return;
            }
        }
        const Layout before = Shell_->CurrentLayout();
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        VerifyRefused(command);
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForStoreEvents();
        QCOMPARE(Writes(spy), 0);
        QCOMPARE(Shell_->CurrentLayout(), before);
        QVERIFY(Popup("linkEditor")->property("visible").toBool());
        if (windowIsActive) {
            QVERIFY(box->hasActiveFocus());
        }
    }

    // The menu of a panel is no modal popup, but it edits the panel it was
    // opened on: a layout command is refused while it is open too.
    void ALayoutCommandIsRefusedWhileThePanelMenuIsOpen() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        QQuickItem* slot = SlotByInstance("terminal");
        QTest::mouseClick(Window(), Qt::RightButton, Qt::NoModifier,
                          CenterOf(slot));
        QObject* menu = Root()->findChild<QObject*>("panelMenu");
        QVERIFY(menu != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(!menu->property("modal").toBool());
        std::unique_ptr<QWindow> other;
        ActivateAnotherWindow(other);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(menu->property("visible").toBool());
        const Layout before = Shell_->CurrentLayout();
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        VerifyRefused("layout.rotate");
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForStoreEvents();
        QCOMPARE(Writes(spy), 0);
        QCOMPARE(Shell_->CurrentLayout(), before);

        // Back in the window, the menu is closed by its own key.
        Window()->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(Window()));
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        SplitWritesOnce("terminal", true);
    }

    // The box of an input is named for assistive technology by the label
    // beside it: the input and its type.
    void TheBoxOfAnInputIsNamedByItsLabel() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        OpenEditorOnTheBox();
        if (QTest::currentTestFailed()) {
            return;
        }

        QQuickItem* box = Named("linkInput_session");
        QAccessibleInterface* accessible =
            QAccessible::queryAccessibleInterface(box);
        QVERIFY(accessible != nullptr);
        QCOMPARE(accessible->text(QAccessible::Name),
                 QString("session (SessionRef)"));
    }

    void TheLinkEditorKeepsTheKeyboardAfterAChoiceByKeyboard() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        const auto editorIsOpen = [this] {
            return Popup("linkEditor")->property("visible").toBool();
        };
        const auto linked = [this] {
            return !Leaf(Shell_->CurrentLayout(), "terminal").Links.isEmpty();
        };

        // The closed box: an arrow key changes the entry. The model change
        // deletes the box inside its own `activated`.
        OpenEditorOnTheBox();
        QVERIFY(!QTest::currentTestFailed());
        const bool wasLinked = linked();
        QTest::keyClick(Window(), KeyToTheOtherEntry());
        QTRY_VERIFY_WITH_TIMEOUT(linked() != wasLinked, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Named("linkInput_session") != nullptr &&
                Named("linkInput_session")->hasActiveFocus(),
            TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!editorIsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);

        // The open popup: Space opens it, Down and Return choose.
        OpenEditorOnTheBox();
        QVERIFY(!QTest::currentTestFailed());
        const bool linkedBefore = linked();
        const Qt::Key key = KeyToTheOtherEntry();
        QTest::keyClick(Window(), Qt::Key_Space);
        QObject* popup =
            Named("linkInput_session")->property("popup").value<QObject*>();
        QTRY_VERIFY_WITH_TIMEOUT(popup->property("opened").toBool(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), key);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(linked() != linkedBefore, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Named("linkInput_session") != nullptr &&
                Named("linkInput_session")->hasActiveFocus(),
            TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!editorIsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(Problems().isEmpty());
    }

    void TabMovesTheKeyboardOnInsideTheLinkEditor() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        OpenEditorOnTheBox();
        QVERIFY(!QTest::currentTestFailed());
        auto* dialog = Popup("linkEditor");
        auto* content = dialog->property("contentItem").value<QQuickItem*>();
        auto* footer = dialog->property("footer").value<QQuickItem*>();
        const auto inside = [&](QQuickItem* item) {
            return item != nullptr &&
                   (item == content || content->isAncestorOf(item) ||
                    item == footer || footer->isAncestorOf(item));
        };
        QQuickItem* box = Named("linkInput_session");
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(!box->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(inside(Window()->activeFocusItem()));
        QVERIFY(Window()->activeFocusItem() != box);
        QVERIFY(Popup("linkEditor")->property("visible").toBool());
    }

    void ClosingAPanelRemovesTheLinksThatCameFromIt() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        OpenIdIn("list", "terminal", IdIn("list", 0));
        RunWritesOnce("list", "layout.close");
        const Layout now = Shell_->CurrentLayout();
        QCOMPARE(now.Root.Kind, ELayoutNodeKind::Leaf);
        QCOMPARE(now.Root.Instance, QString("terminal"));
        QVERIFY(now.Root.Links.isEmpty());
        // The document has no link to the closed panel either.
        const QJsonObject stored = StoredLayout().value("root").toObject();
        QCOMPARE(stored.value("instance").toString(), QString("terminal"));
        QVERIFY(stored.value("links").toObject().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(SlotCount(), 1, TIMEOUT_MS);
        QVERIFY(PanelByInstance("list") == nullptr);
        // The terminal lost its session and says nothing is linked.
        QTRY_VERIFY_WITH_TIMEOUT(
            PanelByInstance("terminal")->property("session").toMap().isEmpty(),
            TIMEOUT_MS);
        QVERIFY(Problems().isEmpty());
    }

    void EditsOfAnUnwritableLayoutAreAppliedAndSaidNotToBeSaved() {
        FailOnWarnings();
        // A document of a version this roost does not know is not overwritten.
        QJsonObject newer = LayoutToJson(ListAndTerminal());
        newer.insert("version", 99);
        QVERIFY(QDir().mkpath(Dir_->filePath("config")));
        const QString path = Dir_->filePath("config/layout.json");
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write(QJsonDocument(newer).toJson()) > 0);
        }
        const QByteArray stored = ReadFile(path);
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        SplitLocal("terminal", true);
        // The edit is in the window, and the strip says it is not kept.
        QTRY_COMPARE_WITH_TIMEOUT(
            Instances(Shell_->CurrentLayout().Root),
            (QStringList{"list", "terminal", "terminal-2"}), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasProblem("not writable"), TIMEOUT_MS);
        WaitForStoreEvents();
        QCOMPARE(ReadFile(path), stored);
    }

    void AFailedWriteIsInTheStripUntilTheNextWriteThatWorks() {
        // No FailOnWarnings: the shell warns of the write that failed.
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        SplitWritesOnce("terminal", true);
        QVERIFY(Problems().isEmpty());

        // roostd cannot write into its config directory.
        const QString config = Dir_->filePath("config");
        const auto open = QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                          QFileDevice::ExeOwner;
        const auto closed = QFileDevice::ReadOwner | QFileDevice::ExeOwner;
        QVERIFY(QFile::setPermissions(config, closed));
        const auto restore = qScopeGuard(
            [&config, open] { QFile::setPermissions(config, open); });
        {
            QFile probe(config + "/probe");
            if (probe.open(QIODevice::WriteOnly)) {
                QSKIP("the directory is writable whatever its mode here");
            }
        }
        Focus("terminal-2");
        SplitFocused(false);
        QTRY_VERIFY_WITH_TIMEOUT(HasProblem("not saved"), TIMEOUT_MS);
        // The window has the edit.
        QCOMPARE(Instances(Shell_->CurrentLayout().Root),
                 (QStringList{"list", "terminal", "terminal-2", "terminal-3"}));

        // The next write that works clears it.
        QVERIFY(QFile::setPermissions(config, open));
        Focus("terminal-3");
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        SplitFocused(true);
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!HasProblem("not saved"), TIMEOUT_MS);
        QCOMPARE(StoredLayout(), LayoutToJson(Shell_->CurrentLayout()));
    }

    void ThereAreNoLinksToEditOnAPanelWithoutInputs() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        // The command does nothing: no dialog, no problem, no write.
        Focus("list");
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        Api_->Commands().Run("layout.editLinks");
        WaitForStoreEvents();
        QObject* editor = Popup("linkEditor");
        QVERIFY(editor == nullptr || !editor->property("visible").toBool());
        QVERIFY(Problems().isEmpty());
        QCOMPARE(Writes(spy), 0);

        // The menu item is off for the list and on for the terminal.
        const auto menuOn = [this](const QString& instance) {
            QQuickItem* slot = SlotByInstance(instance);
            QTest::mouseClick(
                Window(), Qt::RightButton, Qt::NoModifier,
                slot->mapToScene(QPointF(slot->width() / 2, 40)).toPoint());
            QObject* popup = Root()->findChild<QObject*>("panelMenu");
            QTRY_VERIFY_WITH_TIMEOUT(
                popup != nullptr && popup->property("visible").toBool() &&
                    popup->property("instance") == instance,
                TIMEOUT_MS);
        };
        menuOn("list");
        VerifySplitWithIsFull();
        QVERIFY(!Root()->findChild<QQuickItem*>("menuEditLinks")->isEnabled());
    }

    void TheRightButtonBelongsToATerminalThatTracksTheMouse() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        OpenIdIn("list", "terminal", IdIn("list", 1));
        // The program in the terminal turns on mouse tracking (1000h).
        const auto* pane = TerminalOf("terminal")->findChild<SessionPane*>();
        QVERIFY(pane != nullptr);
        {
            const auto session = pane->Session();
            const auto lock = session->Lock();
            session->Write(lock, "\x1b[?1000h");
        }
        QQuickItem* slot = SlotByInstance("terminal");
        const QPoint at =
            slot->mapToScene(QPointF(slot->width() / 2, slot->height() / 2))
                .toPoint();
        QObject* popup = Root()->findChild<QObject*>("panelMenu");
        QVERIFY(popup != nullptr);

        // The program owns the button: no menu.
        QTest::mouseClick(Window(), Qt::RightButton, Qt::NoModifier, at);
        QTest::qWait(400);
        QVERIFY(!popup->property("visible").toBool());

        // Shift takes it back for roost.
        QTest::mouseClick(Window(), Qt::RightButton, Qt::ShiftModifier, at);
        QTRY_VERIFY_WITH_TIMEOUT(popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        QCOMPARE(popup->property("instance").toString(), QString("terminal"));
    }

    void TheLastPanelStaysAndTheStripSaysWhy() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        RunWritesOnce("list", "layout.close");
        Focus("terminal");
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        Api_->Commands().Run("layout.close");
        QTRY_VERIFY_WITH_TIMEOUT(HasProblem("last panel"), TIMEOUT_MS);
        WaitForStoreEvents();
        QCOMPARE(Writes(spy), 0);
        QCOMPARE(Shell_->CurrentLayout().Root.Instance, QString("terminal"));
        QCOMPARE(SlotCount(), 1);
        QCOMPARE(StoredLayout(), LayoutToJson(Shell_->CurrentLayout()));
        // The next edit that works clears the reason.
        SplitFocused(true);
        QTRY_VERIFY_WITH_TIMEOUT(!HasProblem("last panel"), TIMEOUT_MS);
    }

    // The plugins are there before the window makes its shell, as in a window
    // whose QML took long to load: the panel types still reach the menu.
    void TheMenuOfAWindowThatWasSlowToStartHasThePanelTypes() {
        FailOnWarnings();
        PluginsFirst_ = true;
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        QVERIFY(Root()
                    ->property("listPanelTypes")
                    .toStringList()
                    .contains(QStringLiteral("sessions.list")));
        QQuickItem* slot = SlotByInstance("terminal");
        const QPoint at =
            slot->mapToScene(QPointF(slot->width() / 2, slot->height() / 2))
                .toPoint();
        QTest::mouseClick(Window(), Qt::RightButton, Qt::NoModifier, at);
        QObject* popup = Root()->findChild<QObject*>("panelMenu");
        QVERIFY(popup != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        const auto item = [this](const char* name) {
            return Root()->findChild<QQuickItem*>(name);
        };
        QVERIFY(item("menuSplitWith_terminal.view_down")->isEnabled());
        QVERIFY(item("menuEditLinks")->isEnabled());
    }

    void ARightClickOnAPanelOpensItsMenu() {
        FailOnWarnings();
        WriteProbePlugin();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        // On the terminal: its session is not open and it does not track the
        // mouse, so the right button is the menu's.
        QQuickItem* slot = SlotByInstance("terminal");
        const QPoint at =
            slot->mapToScene(QPointF(slot->width() / 2, slot->height() / 2))
                .toPoint();
        QTest::mouseClick(Window(), Qt::RightButton, Qt::NoModifier, at);
        QObject* popup = Root()->findChild<QObject*>("panelMenu");
        QVERIFY(popup != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        QCOMPARE(popup->property("instance").toString(), QString("terminal"));
        const auto item = [this](const char* name) {
            return Root()->findChild<QQuickItem*>(name);
        };
        VerifySplitWithIsFull();
        QVERIFY(item("menuClose")->isEnabled());
        // In a split, not in tabs: "into tabs" yes, "out of tabs" no.
        QVERIFY(item("menuIntoTabs")->isEnabled());
        QVERIFY(!item("menuOutOfTabs")->isEnabled());
        QVERIFY(item("menuEditLinks")->isEnabled());
        // "Split with…" has the panel types of the plugins.
        QVERIFY(Root()->findChild<QObject*>(
                    "menuSplitWith_sessions.list_right") != nullptr);
        QVERIFY(Root()->findChild<QObject*>(
                    "menuSplitWith_terminal.view_down") != nullptr);
        // The mark of an experimental plugin: the manifest of the probe says
        // `experimental`, roostd lists it, the loader keeps it and the shell
        // hands the panel types to the menu. Shown for those, hidden for the
        // rest.
        const auto marked = [this](const char* row) {
            QObject* menuRow = Root()->findChild<QObject*>(row);
            auto* content =
                menuRow == nullptr
                    ? nullptr
                    : menuRow->property("contentItem").value<QQuickItem*>();
            QQuickItem* mark =
                content == nullptr
                    ? nullptr
                    : content->findChild<QQuickItem*>("menuRowNote");
            if (mark == nullptr) {
                qWarning("no menuRowNote in %s", row);
            }
            return mark != nullptr && mark->isVisible() &&
                   mark->property("text").toString() == "experimental";
        };
        // The marks are in the rows of the submenu: open it.
        QVERIFY(QMetaObject::invokeMethod(
            Root()->findChild<QObject*>("menuSplitWith"), "open"));
        QTRY_VERIFY_WITH_TIMEOUT(Root()
                                     ->findChild<QObject*>("menuSplitWith")
                                     ->property("visible")
                                     .toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(marked("menuSplitWith_probe.gauge_down"),
                                 TIMEOUT_MS);
        QVERIFY(marked("menuSplitWith_probe.meter_right"));
        QVERIFY(!marked("menuSplitWith_terminal.view_down"));
        QVERIFY(!marked("menuSplitWith_sessions.list_right"));
        // The flag goes from the manifest: after plugins.reload the window
        // loads the plugin again and the mark goes.
        WriteProbePlugin(false);
        const QFuture<rpc::Result> reloaded = Api_->Plugins().Reload();
        QVERIFY(
            QTest::qWaitFor([&] { return reloaded.isFinished(); }, TIMEOUT_MS));
        QVERIFY(reloaded.result().has_value());
        // The row is there, without the mark (not a row that went for a
        // moment).
        QTRY_VERIFY_WITH_TIMEOUT(
            Root()->findChild<QObject*>("menuSplitWith_probe.gauge_down") !=
                    nullptr &&
                !marked("menuSplitWith_probe.gauge_down"),
            TIMEOUT_MS);

        // The item is clicked in the window: one write.
        QQuickItem* down = item("menuSplitWith_terminal.view_down");
        const QPoint itemAt =
            down->mapToScene(QPointF(down->width() / 2, down->height() / 2))
                .toPoint();
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier, itemAt);
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QCOMPARE(Instances(Shell_->CurrentLayout().Root),
                 (QStringList{"list", "terminal", "terminal-2"}));
        QCOMPARE(Shell_->CurrentLayout().Root.Children[1].Kind,
                 ELayoutNodeKind::Split);
    }

    // The rows of the list of a combo box of the link editor carry the labels
    // of the entries (the objects of its model, read by `textRole`).
    void TheListOfALinkComboShowsTheLabelsOfItsEntries() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        Focus("terminal");
        Api_->Commands().Run("layout.editLinks");
        QTRY_VERIFY_WITH_TIMEOUT(
            Popup("linkEditor") != nullptr &&
                Popup("linkEditor")->property("visible").toBool(),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Offered("session").size(), 2, TIMEOUT_MS);
        const QStringList labels = Offered("session");
        QVERIFY(!labels.contains(QString()));
        QQuickItem* box = Named("linkInput_session");
        QVERIFY(box != nullptr);
        QCOMPARE(OpenedRowTexts(Window(), box, 2, TIMEOUT_MS), labels);
        QVERIFY(SaveSnapshot(Window(), "link-list"));
    }

    // An item of "Split with…" with a long panel type is not cut: the menu is
    // as wide as its widest item needs.
    void TheSplitWithMenuIsWideEnoughForALongPanelType() {
        FailOnWarnings();
        WriteLongPlugin();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        QTRY_VERIFY_WITH_TIMEOUT(Loader_->Info(LONG_PANEL).has_value(),
                                 TIMEOUT_MS);
        QQuickItem* slot = SlotByInstance("terminal");
        QVERIFY(slot != nullptr);
        QTest::mouseClick(
            Window(), Qt::RightButton, Qt::NoModifier,
            slot->mapToScene(QPointF(slot->width() / 2, slot->height() / 2))
                .toPoint());
        QObject* panelMenu = Root()->findChild<QObject*>("panelMenu");
        QVERIFY(panelMenu != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(panelMenu->property("visible").toBool(),
                                 TIMEOUT_MS);
        // The user points at "Split with…": the row of the menu whose submenu
        // it is.
        QObject* submenu = Root()->findChild<QObject*>("menuSplitWith");
        QVERIFY(submenu != nullptr);
        QQuickItem* row = nullptr;
        for (int i = 0; row == nullptr; ++i) {
            QQuickItem* candidate = nullptr;
            QVERIFY(QMetaObject::invokeMethod(
                panelMenu, "itemAt", Q_RETURN_ARG(QQuickItem*, candidate),
                Q_ARG(int, i)));
            QVERIFY(candidate != nullptr);
            if (candidate->property("subMenu").value<QObject*>() == submenu) {
                row = candidate;
            }
        }
        QTest::mouseClick(
            Window(), Qt::LeftButton, Qt::NoModifier,
            row->mapToScene(QPointF(row->width() / 2, row->height() / 2))
                .toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(submenu->property("visible").toBool(),
                                 TIMEOUT_MS);
        for (const char* side : {"_right", "_down"}) {
            const QString name =
                "menuSplitWith_" + QString::fromLatin1(LONG_PANEL) + side;
            QQuickItem* item = Root()->findChild<QQuickItem*>(name);
            QVERIFY2(item != nullptr, qPrintable(name));
            auto* text = item->property("contentItem").value<QQuickItem*>();
            QVERIFY(text != nullptr);
            QTRY_VERIFY_WITH_TIMEOUT(text->width() > 0, TIMEOUT_MS);
            QVERIFY2(!text->property("truncated").toBool(), qPrintable(name));
        }
        QVERIFY(SaveSnapshot(Window(), "split-with"));
    }

    // The rows of "Split with…" are the names that the panels declare in their
    // manifests (`title`, the name of the panel type), the id of a panel that
    // declares none. The header shows another thing: `panelTitle`, the name of
    // the instance.
    void TheSplitWithMenuNamesThePanels() {
        FailOnWarnings();
        WriteProbePlugin();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        QTRY_VERIFY_WITH_TIMEOUT(Loader_->Info("probe.meter").has_value(),
                                 TIMEOUT_MS);
        QQuickItem* slot = SlotByInstance("terminal");
        QVERIFY(slot != nullptr);
        QTest::mouseClick(
            Window(), Qt::RightButton, Qt::NoModifier,
            slot->mapToScene(QPointF(slot->width() / 2, slot->height() / 2))
                .toPoint());
        QObject* panelMenu = Root()->findChild<QObject*>("panelMenu");
        QVERIFY(panelMenu != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(panelMenu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(
            Root()->findChild<QObject*>("menuSplitWith"), "open"));
        const auto text = [this](const char* row) {
            QObject* item = Root()->findChild<QObject*>(row);
            return item == nullptr ? QString("<no row>")
                                   : item->property("text").toString();
        };
        QTRY_COMPARE_WITH_TIMEOUT(text("menuSplitWith_terminal.view_right"),
                                  QString("Right: Terminal"), TIMEOUT_MS);
        QCOMPARE(text("menuSplitWith_terminal.view_down"),
                 QString("Down: Terminal"));
        QCOMPARE(text("menuSplitWith_terminal.shell_right"),
                 QString("Right: Shell"));
        QCOMPARE(text("menuSplitWith_sessions.list_right"),
                 QString("Right: Sessions"));
        QCOMPARE(text("menuSplitWith_artifacts.view_down"),
                 QString("Down: Files"));
        QCOMPARE(text("menuSplitWith_chat.view_right"), QString("Right: Chat"));
        // The probe names one of its panels; the other falls back to its id.
        QCOMPARE(text("menuSplitWith_probe.meter_right"),
                 QString("Right: Level meter"));
        QCOMPARE(text("menuSplitWith_probe.gauge_down"),
                 QString("Down: probe.gauge"));
        // The picture is of a drawn frame: the rows have been laid out.
        QSignalSpy swapped(Window(), &QQuickWindow::frameSwapped);
        QTRY_VERIFY_WITH_TIMEOUT((Window()->update(), swapped.count() >= 2),
                                 TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "names"));
    }

    // The width that the rows of the menu need: the widest of them from its
    // Text items (their implicit widths are known at once, unlike the one of
    // the layout of the row), the paddings of a row and of the menu.
    static qreal WidthTheRowsNeed(QObject* menu) {
        qreal widest = 0;
        const int count = menu->property("count").toInt();
        for (int i = 0; i < count; ++i) {
            QQuickItem* row = nullptr;
            QMetaObject::invokeMethod(
                menu, "itemAt", Q_RETURN_ARG(QQuickItem*, row), Q_ARG(int, i));
            auto* content =
                row == nullptr
                    ? nullptr
                    : row->property("contentItem").value<QQuickItem*>();
            if (content == nullptr) {
                continue;
            }
            qreal width = row->property("leftPadding").toReal() +
                          row->property("rightPadding").toReal();
            bool first = true;
            for (const QQuickItem* text : content->childItems()) {
                if (text->isVisible()) {
                    width += text->implicitWidth() + (first ? 0 : 8);
                    first = false;
                }
            }
            widest = std::max(widest, width);
        }
        return widest + menu->property("leftPadding").toReal() +
               menu->property("rightPadding").toReal();
    }

    // #977: "Split with…" opens as wide as its longest row (an id, a note)
    // needs, in the place it keeps: it does not widen and jump left a moment
    // after it opens, and no row is cut with an ellipsis.
    void TheSplitWithMenuOpensWideEnoughForEveryRow() {
        FailOnWarnings();
        WriteProbePlugin();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        QTRY_VERIFY_WITH_TIMEOUT(Loader_->Info("probe.meter").has_value(),
                                 TIMEOUT_MS);
        QQuickItem* slot = SlotByInstance("terminal");
        QVERIFY(slot != nullptr);
        QTest::mouseClick(
            Window(), Qt::RightButton, Qt::NoModifier,
            slot->mapToScene(QPointF(slot->width() / 2, slot->height() / 2))
                .toPoint());
        QObject* panelMenu = Root()->findChild<QObject*>("panelMenu");
        QObject* submenu = Root()->findChild<QObject*>("menuSplitWith");
        QVERIFY(panelMenu != nullptr);
        QVERIFY(submenu != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(panelMenu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(submenu, "open"));
        QTRY_VERIFY_WITH_TIMEOUT(submenu->property("opened").toBool(),
                                 TIMEOUT_MS);
        const qreal needed = WidthTheRowsNeed(submenu);
        QVERIFY(needed >
                180);  // the case is one where the least width is short
        const qreal width = submenu->property("width").toReal();
        const qreal x = submenu->property("x").toReal();
        QVERIFY2(width >= needed,
                 qPrintable(QString("%1 < %2").arg(width).arg(needed)));
        // A frame later and then some more: the same size in the same place.
        QSignalSpy swapped(Window(), &QQuickWindow::frameSwapped);
        QTRY_VERIFY_WITH_TIMEOUT((Window()->update(), swapped.count() >= 3),
                                 TIMEOUT_MS);
        QCOMPARE(submenu->property("width").toReal(), width);
        QCOMPARE(submenu->property("x").toReal(), x);
        QVERIFY(submenu->property("width").toReal() >=
                WidthTheRowsNeed(submenu));
        // And no row text is cut by a hair: an elided text shows less than it
        // asks for (`truncated` stays false for the width of a layout that
        // gave it exactly its implicit width less a rounding error).
        const int count = submenu->property("count").toInt();
        for (int i = 0; i < count; ++i) {
            QQuickItem* row = nullptr;
            QVERIFY(QMetaObject::invokeMethod(submenu, "itemAt",
                                              Q_RETURN_ARG(QQuickItem*, row),
                                              Q_ARG(int, i)));
            auto* content =
                row == nullptr
                    ? nullptr
                    : row->property("contentItem").value<QQuickItem*>();
            if (content == nullptr || content->childItems().isEmpty()) {
                continue;
            }
            const QQuickItem* text = content->childItems().first();
            QVERIFY2(
                text->property("contentWidth").toReal() >=
                    text->implicitWidth() - 0.5,
                qPrintable(
                    text->property("text").toString() + ": " +
                    QString::number(text->property("contentWidth").toReal()) +
                    " < " + QString::number(text->implicitWidth())));
        }
    }

    // The title comes from a manifest of any plugin: it is text, not markup,
    // and one line. A long one widens the menu within the window.
    void ATitleFromAManifestIsShownAsPlainOneLineText() {
        FailOnWarnings();
        WriteTitlesPlugin();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        QTRY_VERIFY_WITH_TIMEOUT(Loader_->Info("titles.long").has_value(),
                                 TIMEOUT_MS);
        QQuickItem* slot = SlotByInstance("terminal");
        QVERIFY(slot != nullptr);
        QTest::mouseClick(
            Window(), Qt::RightButton, Qt::NoModifier,
            slot->mapToScene(QPointF(slot->width() / 2, slot->height() / 2))
                .toPoint());
        QObject* panelMenu = Root()->findChild<QObject*>("panelMenu");
        QObject* submenu = Root()->findChild<QObject*>("menuSplitWith");
        QVERIFY(panelMenu != nullptr);
        QVERIFY(submenu != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(panelMenu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(submenu, "open"));
        QTRY_VERIFY_WITH_TIMEOUT(submenu->property("opened").toBool(),
                                 TIMEOUT_MS);
        const auto label = [this](const char* name) -> QQuickItem* {
            auto* row = Root()->findChild<QQuickItem*>(name);
            auto* content =
                row == nullptr
                    ? nullptr
                    : row->property("contentItem").value<QQuickItem*>();
            return content == nullptr || content->childItems().isEmpty()
                       ? nullptr
                       : content->childItems().first();
        };
        QQuickItem* markup = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (markup = label("menuSplitWith_titles.markup_right")) != nullptr,
            TIMEOUT_MS);
        if (markup == nullptr) {
            return;
        }
        // The tags are shown, not applied: the text is not read as rich text.
        QCOMPARE(markup->property("text").toString(),
                 QString("Right: <b>x</b>"));
        QCOMPARE(markup->property("textFormat").toInt(),
                 static_cast<int>(Qt::PlainText));
        QQuickItem* lines = label("menuSplitWith_titles.lines_right");
        QVERIFY(lines != nullptr);
        QCOMPARE(lines->property("text").toString(),
                 QString("Right: Two lines"));
        QTRY_COMPARE_WITH_TIMEOUT(lines->property("lineCount").toInt(), 1,
                                  TIMEOUT_MS);
        QQuickItem* longRow = label("menuSplitWith_titles.long_right");
        QVERIFY(longRow != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(!longRow->property("truncated").toBool(),
                                 TIMEOUT_MS);
        // The card of the menu, in the window.
        auto* card = submenu->property("background").value<QQuickItem*>();
        QVERIFY(card != nullptr);
        const QRectF inWindow(card->mapToScene(QPointF(0, 0)), card->size());
        QVERIFY2(
            QRectF(QPointF(0, 0), QSizeF(Window()->size())).contains(inWindow),
            qPrintable(QString("menu %1,%2 %3x%4 outside the window")
                           .arg(inWindow.x())
                           .arg(inWindow.y())
                           .arg(inWindow.width())
                           .arg(inWindow.height())));
        QSignalSpy swapped(Window(), &QQuickWindow::frameSwapped);
        QTRY_VERIFY_WITH_TIMEOUT((Window()->update(), swapped.count() >= 2),
                                 TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "long-title"));
    }

    void TheMenuOfTheLastPanelCannotClose() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        RunWritesOnce("list", "layout.close");
        QQuickItem* slot = SlotByInstance("terminal");
        QTRY_VERIFY_WITH_TIMEOUT(slot != nullptr, TIMEOUT_MS);
        QTest::mouseClick(Window(), Qt::RightButton, Qt::NoModifier,
                          slot->mapToScene(QPointF(40, 40)).toPoint());
        QObject* popup = Root()->findChild<QObject*>("panelMenu");
        QTRY_VERIFY_WITH_TIMEOUT(popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(!Root()->findChild<QQuickItem*>("menuClose")->isEnabled());
        QVERIFY(!Root()->findChild<QQuickItem*>("menuIntoTabs")->isEnabled());
    }

    void AnEditedLayoutSurvivesARestartOfTheWindowAndRoostd() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        SplitWritesOnce("terminal", true);
        SplitWritesOnce("terminal-2", false);
        RunWritesOnce("terminal-3", "layout.intoTabs");
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("terminal-3") != nullptr,
                                 TIMEOUT_MS);
        const Layout before = Shell_->CurrentLayout();
        QCOMPARE(before.Root.Children[2].Kind, ELayoutNodeKind::Tabs);

        CloseWindow();
        StopDaemon();
        QVERIFY(StartDaemon());
        OpenWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(Shell_->CurrentLayout(), before, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SlotCount(), 4, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("terminal-3") != nullptr &&
                                     PanelByInstance("terminal-2") != nullptr,
                                 TIMEOUT_MS);
        // The tab that was shown is shown, the other one is not.
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal-3")->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(!SlotByInstance("terminal-2")->isVisible());
        QVERIFY(Problems().isEmpty());
        // And it is still editable: take the panel out of the tabs again.
        RunWritesOnce("terminal-3", "layout.outOfTabs");
        QCOMPARE(Instances(Shell_->CurrentLayout().Root),
                 (QStringList{"list", "terminal", "terminal-2", "terminal-3"}));
        QCOMPARE(Shell_->CurrentLayout().Root.Children[2].Kind,
                 ELayoutNodeKind::Leaf);
    }
};

QTEST_MAIN(LayoutEditTest)
#include "layout_edit_test.moc"
